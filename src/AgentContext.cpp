#include "AgentContext.h"
#include <QCryptographicHash>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringList>
#include <QVector>
#include <algorithm>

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

int heur(const QString &text)
{
    qint64 ascii = 0, other = 0;
    for (const QChar c : text) (c.unicode() < 128 ? ascii : other) += 1;
    return int((ascii + 3) / 4 + other);
}
int heur(const QJsonObject &message)
{
    if (!message.contains(QStringLiteral("_image")))
        return heur(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact))) + 4;
    QJsonObject withoutImage = message;
    withoutImage.remove(QStringLiteral("_image"));
    return heur(QString::fromUtf8(QJsonDocument(withoutImage).toJson(QJsonDocument::Compact))) + 4 + kVisionImageTokens;
}
int heur(const QJsonArray &messages)
{
    int total = 0;
    for (const auto &value : messages) total += heur(value.toObject());
    return total;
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

int tailStart(const QJsonArray &messages, int minRounds, int retainTokens)
{
    // 从末尾往前累加：够轮数且够 token 后，停在第一个平衡且以 user/assistant 开头的位置；open = [0,i) 的未配对数
    int open = 0, tokens = 0, rounds = 0;
    for (const auto &value : messages) open += openDelta(value.toObject());
    for (int i = int(messages.size()); i > 0; --i) {
        if (tokens >= retainTokens && rounds >= minRounds && open == 0 && startsTurn(messages, i)) return i;
        const QJsonObject message = messages[i - 1].toObject();
        tokens += heur(message);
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

int stripExcessImages(QJsonArray &messages, int keepLatest)
{
    if (keepLatest < 0) keepLatest = 0;
    int seen = 0;
    int reclaimed = 0;
    for (int i = int(messages.size()) - 1; i >= 0; --i) {
        QJsonObject msg = messages[i].toObject();
        if (!msg.contains(QStringLiteral("_image"))) continue;
        if (++seen <= keepLatest) continue;
        const int before = heur(msg);
        msg.remove(QStringLiteral("_image"));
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
        reclaimed += before - heur(msg);
        messages[i] = msg;
    }
    return reclaimed;
}

int maskOld(QJsonArray &messages, int protectFrom, int minReclaim)
{
    const int imageReclaim = stripExcessImages(messages, 2);
    QHash<QString, QJsonObject> calls;
    QVector<QPair<int, QJsonObject>> masked;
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
        const int delta = heur(message) - heur(stubbed);
        if (delta <= 50) continue;
        masked.append({i, stubbed});
        reclaim += delta;
    }
    if (reclaim < minReclaim) return imageReclaim;   // 一次性批量：回收太少不值得让缓存失效（超额图片已剥离）
    for (const auto &entry : masked) messages[entry.first] = entry.second;
    return imageReclaim + reclaim;
}

int chooseCut(const QJsonArray &messages, int protectFrom, int excess)
{
    int open = 0, head = 0;
    for (int c = 1; c <= std::min<int>(protectFrom, int(messages.size())); ++c) {
        const QJsonObject message = messages[c - 1].toObject();
        open += openDelta(message);
        head += heur(message);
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

void replaceHead(QJsonArray &messages, int cut, const QJsonObject &checkpoint)
{
    QJsonArray result{checkpoint};
    for (int i = std::max(cut, 0); i < messages.size(); ++i) result.append(messages[i]);
    messages = result;
}

QByteArray fingerprint(const QJsonArray &messages)
{
    return QCryptographicHash::hash(QJsonDocument(messages).toJson(QJsonDocument::Compact), QCryptographicHash::Sha1);
}
}
