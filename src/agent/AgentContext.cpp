#include "agent/AgentContext.h"
#include <QCryptographicHash>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringList>
#include <QVector>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <vector>

namespace agentctx {
namespace {
const QString kStubPrefix = QStringLiteral("[earlier result masked] ");
// 一条消息对“未配对调用数”的贡献：assistant 每个调用 +1，每条工具结果 -1（DSH tool-pairing）
int openDelta(const QJsonObject &message)
{
    const QString role = message.value("role").toString();
    return role == "assistant" ? int(message.value("tool_calls").toArray().size()) : role == "tool" ? -1 : 0;
}
bool startsTurn(const QJsonArray &messages, int index)
{
    if (index >= messages.size()) return true;
    const QString role = messages[index].toObject().value("role").toString();
    return role == "user" || role == "assistant";
}
// 按 keys 顺序取顶层标量 "k=v"，每个截到 maxLen，最多 maxCount 个
QString pick(const QJsonObject &object, const QStringList &keys, int maxLen, int maxCount)
{
    QStringList parts;
    for (const QString &key : keys) {
        const QJsonValue value = object.value(key);
        if (parts.size() >= maxCount || value.isObject() || value.isArray() || value.isUndefined()) continue;
        parts << key + '=' + value.toVariant().toString().left(maxLen);
    }
    return parts.join(", ");
}
}

Budget budget(int window)
{
    const qint64 w = window;
    return {window, int(w * 8 / 10), int(w / 2), int(w / 4), int(std::max<qint64>(4096, w / 20))};
}

constexpr int kVisionImageTokens = 1000;

namespace {

void countJsonString(const QString &s, qint64 &ascii, qint64 &other)
{
    ascii += 2; // opening and closing quotes
    const QChar *data = s.constData();
    const qsizetype len = s.size();
    for (qsizetype i = 0; i < len; ++i) {
        const ushort u = data[i].unicode();
        if (u >= 0x20 && u < 0x80) {
            if (u == '"' || u == '\\') ascii += 2;
            else ascii += 1;
        } else if (u < 0x20) {
            if (u == '\b' || u == '\f' || u == '\n' || u == '\r' || u == '\t') ascii += 2;
            else ascii += 6; // \u00xx
        } else {
            other += 1;
        }
    }
}

void countJsonDouble(double d, qint64 &ascii)
{
    if (!std::isfinite(d)) {
        ascii += 4; // null
        return;
    }
    if (d == 0.0) {
        ascii += 1; // 0
        return;
    }
    char buf[64];
    if (std::trunc(d) == d && d >= -9007199254740991.0 && d <= 9007199254740991.0) {
        const auto res = std::to_chars(buf, buf + sizeof(buf), static_cast<qint64>(d));
        ascii += (res.ec == std::errc()) ? (res.ptr - buf) : 1;
        return;
    }
    const auto res = std::to_chars(buf, buf + sizeof(buf), d);
    ascii += (res.ec == std::errc()) ? (res.ptr - buf) : 4;
}

int countValidImageVal(const QString &key, const QJsonValue &v)
{
    int count = 0;
    if (key == QLatin1String("_image")) {
        if (!v.toObject().value(QStringLiteral("base64")).toString().isEmpty())
            ++count;
    } else if (key == QLatin1String("_images")) {
        const QJsonArray arr = v.toArray();
        for (const QJsonValue &elem : arr) {
            if (!elem.toObject().value(QStringLiteral("base64")).toString().isEmpty())
                ++count;
        }
    }
    return count;
}

struct WalkFrame {
    bool isObject = false;
    bool skipRootImages = false;
    bool firstEmitted = true;
    QJsonObject obj;
    QJsonArray arr;
    qsizetype idx = 0;
    qsizetype count = 0;
};

// Direct iterative JSON char-count estimator matching QJsonDocument::toJson(Compact)
// without allocating any QByteArray / QString serialization buffer.
void countJsonObjectIterative(const QJsonObject &root, bool skipRootImages,
                              qint64 &ascii, qint64 &other, int &imageCount)
{
    std::vector<WalkFrame> stack;
    stack.reserve(16);
    {
        WalkFrame f;
        f.isObject = true;
        f.skipRootImages = skipRootImages;
        f.obj = root;
        f.count = root.size();
        stack.push_back(std::move(f));
        ascii += 2; // {}
    }

    auto handleScalarOrPush = [&](const QJsonValue &val) {
        switch (val.type()) {
        case QJsonValue::Null:
        case QJsonValue::Undefined:
            ascii += 4;
            break;
        case QJsonValue::Bool:
            ascii += val.toBool() ? 4 : 5;
            break;
        case QJsonValue::Double:
            countJsonDouble(val.toDouble(), ascii);
            break;
        case QJsonValue::String:
            countJsonString(val.toString(), ascii, other);
            break;
        case QJsonValue::Array: {
            WalkFrame child;
            child.isObject = false;
            child.arr = val.toArray();
            child.count = child.arr.size();
            ascii += 2; // []
            stack.push_back(std::move(child));
            break;
        }
        case QJsonValue::Object: {
            WalkFrame child;
            child.isObject = true;
            child.obj = val.toObject();
            child.count = child.obj.size();
            ascii += 2; // {}
            stack.push_back(std::move(child));
            break;
        }
        }
    };

    while (!stack.empty()) {
        WalkFrame &frame = stack.back();
        if (frame.idx >= frame.count) {
            stack.pop_back();
            continue;
        }
        if (frame.isObject) {
            const auto it = frame.obj.constBegin() + frame.idx;
            ++frame.idx;
            const QString key = it.key();
            const QJsonValue val = it.value();
            if (frame.skipRootImages && (key == QLatin1String("_image") || key == QLatin1String("_images"))) {
                imageCount += countValidImageVal(key, val);
                continue;
            }
            if (!frame.firstEmitted) ascii += 1; // ,
            frame.firstEmitted = false;
            countJsonString(key, ascii, other);
            ascii += 1; // :
            handleScalarOrPush(val);
        } else {
            const QJsonValue val = frame.arr.at(frame.idx);
            ++frame.idx;
            if (!frame.firstEmitted) ascii += 1; // ,
            frame.firstEmitted = false;
            handleScalarOrPush(val);
        }
    }
}

} // namespace

int heur(const QString &text)
{
    qint64 ascii = 0, other = 0;
    for (const QChar c : text) (c.unicode() < 128 ? ascii : other) += 1;
    return int((ascii + 3) / 4 + other);
}
int heurWithStats(const QJsonObject &message, uint64_t *jsonSerializeCallsOut)
{
    if (jsonSerializeCallsOut) *jsonSerializeCallsOut = 0;
    qint64 ascii = 0, other = 0;
    int imageCount = 0;
    countJsonObjectIterative(message, /*skipRootImages=*/true, ascii, other, imageCount);
    return int((ascii + 3) / 4 + other) + 4 + imageCount * kVisionImageTokens;
}
int heur(const QJsonObject &message)
{
    return heurWithStats(message, nullptr);
}
int heur(const QJsonArray &messages)
{
    int total = 0;
    for (const auto &value : messages) total += heur(value.toObject());
    return total;
}

void HeurCache::clear()
{
    perMessage.clear();
    totalTokens = 0;
    computedMessages = 0;
}

void HeurCache::reset(const QJsonArray &messages)
{
    perMessage.clear();
    perMessage.reserve(size_t(messages.size()));
    totalTokens = 0;
    for (const auto &value : messages) {
        const int h = heur(value.toObject());
        perMessage.push_back(h);
        totalTokens += h;
        ++computedMessages;
    }
}

int HeurCache::append(const QJsonObject &message)
{
    const int h = heur(message);
    perMessage.push_back(h);
    totalTokens += h;
    ++computedMessages;
    return h;
}

int HeurCache::updateAt(int index, const QJsonObject &message)
{
    const int h = heur(message);
    ++computedMessages;
    if (index >= 0 && index < int(perMessage.size())) {
        totalTokens += (h - perMessage[size_t(index)]);
        perMessage[size_t(index)] = h;
    }
    return h;
}

void HeurCache::applyReplaceHead(int cut, const QJsonObject &checkpoint)
{
    const int clamped = std::clamp(cut, 0, int(perMessage.size()));
    for (int i = 0; i < clamped; ++i) totalTokens -= perMessage[size_t(i)];
    perMessage.erase(perMessage.begin(), perMessage.begin() + clamped);
    const int cp = heur(checkpoint);
    ++computedMessages;
    perMessage.insert(perMessage.begin(), cp);
    totalTokens += cp;
}

int HeurCache::at(int index) const
{
    return (index >= 0 && index < int(perMessage.size())) ? perMessage[size_t(index)] : 0;
}

int estimate(int anchorUsage, int heurAtAnchor, int heurNow)
{
    return anchorUsage < 0 ? int((qint64(heurNow) * 115 + 99) / 100) : anchorUsage + heurNow - heurAtAnchor;
}

bool balancedAt(const QJsonArray &messages, int index)
{
    int open = 0;
    for (int i = 0; i < index && i < messages.size(); ++i) open += openDelta(messages[i].toObject());
    return open == 0;
}

int tailStart(const QJsonArray &messages, int minRounds, int retainTokens, const HeurCache *cache)
{
    const bool useCache = cache && cache->size() == int(messages.size());
    // 从末尾往前累加：够轮数且够 token 后，停在第一个平衡且以 user/assistant 开头的位置；open = [0,i) 的未配对数
    int open = 0, tokens = 0, rounds = 0;
    for (const auto &value : messages) open += openDelta(value.toObject());
    for (int i = int(messages.size()); i > 0; --i) {
        if (tokens >= retainTokens && rounds >= minRounds && open == 0 && startsTurn(messages, i)) return i;
        const QJsonObject message = messages[i - 1].toObject();
        tokens += useCache ? cache->at(i - 1) : heur(message);
        rounds += message.value("role").toString() == "assistant";
        open -= openDelta(message);
    }
    return 0;
}

QString makeStub(const QJsonObject &assistantCall, const QJsonObject &toolMessage)
{
    static const QRegularExpression id("[0-9a-fA-F]{32}");   // objectId/snapshotId/searchId 等均为 32 位十六进制，按请求过期
    const QJsonObject function = assistantCall.value("function").toObject();
    const QString content = toolMessage.value("content").toString();
    const QString args = pick(QJsonDocument::fromJson(function.value("arguments").toString().toUtf8()).object(),
                              {"query", "type", "name", "member", "path", "text", "cmd", "multiplier"}, 80, 8);
    const QString facts = pick(QJsonDocument::fromJson(content.toUtf8()).object(),
                               {"name", "path", "type", "count", "total", "state", "error", "value", "text", "screenshotOmitted"}, 60, 6);
    const QString status = toolMessage.value("is_error").toBool() ? "error: " + content.section('\n', 0, 0).left(120) : QStringLiteral("ok");
    QString stub = kStubPrefix + QString("%1(%2) -> %3, %4 chars%5. objectIds from this call are expired; re-query if needed.")
        .arg(function.value("name").toString(), args, status, QString::number(content.size()), facts.isEmpty() ? QString() : "; " + facts);
    return stub.replace(id, QStringLiteral("…"));
}

int stripExcessImages(QJsonArray &messages, int keepLatest, HeurCache *cache)
{
    const bool useCache = cache && cache->size() == int(messages.size());
    if (keepLatest < 0) keepLatest = 0;
    int seen = 0;
    int reclaimed = 0;
    for (int i = int(messages.size()) - 1; i >= 0; --i) {
        QJsonObject msg = messages[i].toObject();
        const bool hasSingle = msg.contains(QStringLiteral("_image"));
        const bool hasMany = msg.contains(QStringLiteral("_images"));
        if (!hasSingle && !hasMany) continue;
        if (++seen <= keepLatest) continue;
        const int before = useCache ? cache->at(i) : heur(msg);
        msg.remove(QStringLiteral("_image"));
        msg.remove(QStringLiteral("_images"));
        const QString content = msg.value(QStringLiteral("content")).toString();
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(content.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            QJsonObject obj = doc.object();
            obj[QStringLiteral("screenshotOmitted")] = true;
            msg[QStringLiteral("content")] = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        } else if (!content.contains(QStringLiteral("[earlier screenshot omitted]"))) {
            msg[QStringLiteral("content")] = content + QStringLiteral("\n[earlier screenshot omitted]");
        }
        messages[i] = msg;
        const int after = useCache ? cache->updateAt(i, msg) : heur(msg);
        reclaimed += before - after;
    }
    return reclaimed;
}

int maskOld(QJsonArray &messages, int protectFrom, int minReclaim, HeurCache *cache)
{
    const int imageReclaim = stripExcessImages(messages, 2, cache);
    const bool useCache = cache && cache->size() == int(messages.size());
    QHash<QString, QJsonObject> calls;
    struct MaskedEntry {
        int index;
        QJsonObject msg;
        int newHeur;
    };
    QVector<MaskedEntry> masked;
    int reclaim = 0;
    for (int i = 0; i < std::min<int>(protectFrom, int(messages.size())); ++i) {
        const QJsonObject message = messages[i].toObject();
        if (message.value("role").toString() == "assistant") {
            for (const auto &call : message.value("tool_calls").toArray()) calls.insert(call.toObject().value("id").toString(), call.toObject());
            continue;
        }
        if (message.value("role").toString() != "tool" || message.value("content").toString().startsWith(kStubPrefix)) continue;
        QJsonObject stubbed = message;
        stubbed["content"] = makeStub(calls.value(message.value("tool_call_id").toString()), message);
        const int origH = useCache ? cache->at(i) : heur(message);
        const int stubH = heur(stubbed);
        const int delta = origH - stubH;
        if (delta <= 50) continue;
        masked.append({i, std::move(stubbed), stubH});
        reclaim += delta;
    }
    if (reclaim < minReclaim) return imageReclaim;   // 一次性批量：回收太少不值得让缓存失效（超额图片已剥离）
    for (const auto &entry : masked) {
        messages[entry.index] = entry.msg;
        if (useCache) {
            cache->totalTokens += (entry.newHeur - cache->perMessage[size_t(entry.index)]);
            cache->perMessage[size_t(entry.index)] = entry.newHeur;
            ++cache->computedMessages;
        }
    }
    return imageReclaim + reclaim;
}

int chooseCut(const QJsonArray &messages, int protectFrom, int excess, const HeurCache *cache)
{
    const bool useCache = cache && cache->size() == int(messages.size());
    int open = 0, head = 0;
    for (int c = 1; c <= std::min<int>(protectFrom, int(messages.size())); ++c) {
        const QJsonObject message = messages[c - 1].toObject();
        open += openDelta(message);
        head += useCache ? cache->at(c - 1) : heur(message);
        if (open == 0 && head >= excess && startsTurn(messages, c)) return c;
    }
    return protectFrom;
}

QString summaryInstruction()
{
    return QStringLiteral(
        "Condense the conversation ABOVE into a checkpoint that lets you continue the task without it.\n"
        "Output exactly these sections, terse bullets, '(none)' if empty:\n"
        "## Goal (user's request and later changes; quote corrections exactly)\n"
        "## User constraints & preferences\n"
        "## Done (what was changed in the game/scene, with results)\n"
        "## Current state (objects/components/scenes involved: names, hierarchy paths, type names, key field values)\n"
        "## Errors & fixes (exact error text)\n"
        "## Pending / next step (the single next action)\n"
        "## Reference (exact paths, type/member names, values, file paths)\n"
        "Rules: objectIds/instance ids are already expired — never record them; record names/paths/types instead.\n"
        "If a previous <context-checkpoint> exists, merge it: keep still-true facts, drop stale ones, do not copy it verbatim.\n"
        "Do not call tools. Do not mention this request.");
}

QJsonObject checkpointMessage(const QString &summary)
{
    return {{"role", "user"}, {"content", "<context-checkpoint>\nEarlier conversation condensed. Treat as established background; continue directly; "
                                          "re-query objects (old ids are invalid).\n" + summary + "\n</context-checkpoint>"}};
}

void replaceHead(QJsonArray &messages, int cut, const QJsonObject &checkpoint, HeurCache *cache)
{
    const int prevSize = int(messages.size());
    QJsonArray result{checkpoint};
    for (int i = std::max(cut, 0); i < messages.size(); ++i) result.append(messages[i]);
    messages = result;
    if (cache) {
        if (cache->size() == prevSize) cache->applyReplaceHead(cut, checkpoint);
        else cache->reset(messages);
    }
}

QByteArray fingerprint(const QJsonArray &messages)
{
    return QCryptographicHash::hash(QJsonDocument(messages).toJson(QJsonDocument::Compact), QCryptographicHash::Sha1);
}
}
