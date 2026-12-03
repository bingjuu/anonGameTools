#include "TranslationServerInternal.h"
#include "LocalModelServer.h"
#include "json.hpp"
#include "GlossaryStore.h"
#include "GlossarySeeds.h"
#include "LlmApi.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <vector>

using json = nlohmann::json;

namespace ts_detail {

namespace {

// Raw non-owning pointer to the worker thread's stack-scoped WorkerHttpSlot.
// No thread_local QNetworkAccessManager destructor ever runs in Windows LdrShutdownThread.
thread_local WorkerHttpSlot *t_workerHttpSlot = nullptr;

// 内置提示词术语：种子键 → 词条映射（只读，注入提示词引导用词）
QMap<QString, QString> builtinPromptGlossary(const QString &seedKey)
{
    const QStringList pairs = seedKey.compare("adult", Qt::CaseInsensitive) == 0 ? glossaryseeds::adult()
                            : seedKey.compare("standard", Qt::CaseInsensitive) == 0 ? glossaryseeds::standard()
                            : seedKey.compare("galgame", Qt::CaseInsensitive) == 0 ? glossaryseeds::galgame()
                            : QStringList(); // 空=无
    QMap<QString, QString> out;
    for (const QString &p : pairs)
        out.insert(p.section('=', 0, 0), p.section('=', 1));
    return out;
}

} // namespace

void setCurrentWorkerHttpSlot(WorkerHttpSlot *slot)
{
    t_workerHttpSlot = slot;
}

WorkerHttpSlot *currentWorkerHttpSlot()
{
    return t_workerHttpSlot;
}

} // namespace ts_detail

namespace {

QString stripCodeFences(const QString &raw)
{
    const QString s = raw.trimmed();
    if (!s.startsWith(QLatin1String("```")))
        return s;
    const qsizetype firstNewline = s.indexOf(QLatin1Char('\n'));
    if (firstNewline < 0) {
        if (s.size() >= 6 && s.endsWith(QLatin1String("```")))
            return s.mid(3, s.size() - 6).trimmed();
        return s;
    }
    const QString trimmedInner = s.mid(firstNewline + 1).trimmed();
    if (trimmedInner.endsWith(QLatin1String("```"))) {
        const qsizetype lastNl = trimmedInner.lastIndexOf(QLatin1Char('\n'));
        if (lastNl < 0 || trimmedInner.mid(lastNl + 1).trimmed() == QLatin1String("```")) {
            QString out = trimmedInner;
            out.chop(3);
            return out.trimmed();
        }
    }
    return s;
}

bool tryParseJsonStringArray(const std::string &utf8, int batchCount, QStringList *out, bool *sawValidJsonArray)
{
    const auto values = json::parse(utf8, nullptr, false);
    if (!values.is_array())
        return false;
    if (sawValidJsonArray)
        *sawValidJsonArray = true;
    if (values.size() != size_t(batchCount))
        return false;
    QStringList parsed;
    parsed.reserve(batchCount);
    for (const auto &value : values) {
        if (!value.is_string())
            return false;
        parsed.append(QString::fromStdString(value.get_ref<const std::string &>()));
    }
    *out = std::move(parsed);
    return true;
}

std::vector<std::string> extractOutermostArraySpans(const std::string &s)
{
    std::vector<std::string> spans;
    int depth = 0;
    size_t start = 0;
    bool inString = false;
    bool escaped = false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char ch = s[i];
        if (depth == 0) {
            if (ch == '[') {
                depth = 1;
                start = i;
                inString = false;
                escaped = false;
            }
            continue;
        }
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                inString = false;
            }
            continue;
        }
        if (ch == '"') {
            inString = true;
        } else if (ch == '[') {
            ++depth;
        } else if (ch == ']') {
            --depth;
            if (depth == 0)
                spans.push_back(s.substr(start, i - start + 1));
        }
    }
    return spans;
}

bool isJsonSyntaxFragment(const QString &raw)
{
    const QString t = raw.trimmed();
    if (t == QLatin1String("[") || t == QLatin1String("]")
        || t == QLatin1String("{") || t == QLatin1String("}")
        || t == QLatin1String("],") || t == QLatin1String("},")
        || t == QLatin1String(",")
        || t.startsWith(QLatin1String("[\""))
        || t.endsWith(QLatin1String("\"]"))
        || t.endsWith(QLatin1String("\","))) {
        return true;
    }
    if (t.startsWith(QLatin1Char('['))) {
        qsizetype i = 1;
        while (i < t.size() && t[i].isSpace()) ++i;
        if (i < t.size() && (t[i] == QLatin1Char('"') || t[i] == QLatin1Char('{'))) {
            return true;
        }
    }
    if (t.endsWith(QLatin1Char(']'))) {
        qsizetype i = t.size() - 2;
        while (i >= 0 && t[i].isSpace()) --i;
        if (i >= 0 && (t[i] == QLatin1Char('"') || t[i] == QLatin1Char('}'))) {
            return true;
        }
    }
    if (t.startsWith(QLatin1Char('{'))) {
        qsizetype i = 1;
        while (i < t.size() && t[i].isSpace()) ++i;
        if (i < t.size() && (t[i] == QLatin1Char('"') || t[i] == QLatin1Char('}') || t[i] == QLatin1Char('['))) {
            return true;
        }
    }
    static const QRegularExpression kJsonKeyColon(QStringLiteral(R"(^"[^"]+"\s*:)"));
    return kJsonKeyColon.match(t).hasMatch();
}

} // namespace

void TranslationServer::updateConfig(const AppConfig &next)
{
    QStringList ring;
    for (const QString &key : next.api_key.split(',', Qt::SkipEmptyParts))
        ring << key.trimmed();
    {
        std::lock_guard<std::mutex> hold(m_settingsLock);
        m_settings = next;
        m_keyRing = ring;
        m_keyCursor = 0;
    }
    if (next.enable_glossary)
        glossarystore::setPromptTerms(next.glossary_path, ts_detail::builtinPromptGlossary(next.glossary_prompt_seed));
}

AppConfig TranslationServer::getConfig() const
{
    std::lock_guard<std::mutex> hold(m_settingsLock);
    return m_settings;
}

bool TranslationServer::isPunctuationOnly(const QString &text)
{
    static const QRegularExpression only(R"(\A[\p{P}\p{S}\s]+\z)");
    return !text.trimmed().isEmpty() && only.match(text).hasMatch();
}

QString TranslationServer::performTranslation(const QString &text, const QString &clientIP, int batchCount, quint64 requestId)
{
    const AppConfig cfg = getConfig();
    for (int attempt = 0; attempt <= cfg.max_retries; ++attempt) {
        if (m_haltRequested) return QString();
        const QString result = askModelOnce(text, clientIP, batchCount, requestId, attempt + 1);
        if (!result.isNull()) return result;
        trace(requestId, attempt + 1, "Protocol failure; retrying if attempts remain");
    }
    return QString();
}

QJsonArray TranslationServer::buildMessages(const AppConfig &cfg, const QString &text, const QList<QPair<QString, QString>> &history,
                                            const QString &glossaryBlock, QString *system)
{
    // Task 2 语言联动：源/目标语言注入系统提示（auto=自动识别）
    // 注意：这里必须直接写中文字面量。历史上 \uXXXX 转义被脚本工具啃成 \nuXXXX，
    // 注入提示词的变成 "换行+u6e90..." 垃圾文本，语言联动静默失效
    const QString source = cfg.hijack_from_lang.compare("auto", Qt::CaseInsensitive) == 0
                               ? QString::fromUtf8("源语言：自动识别。")
                               : QString::fromUtf8("源语言：%1。").arg(cfg.hijack_from_lang);
    QString prompt = cfg.system_prompt
                   + QString::fromUtf8("\n\n【Language】:\n") + source
                   + QString::fromUtf8("目标语言：%1。").arg(cfg.hijack_to_lang) + "\n";

    // 输出约束（用户提示词之后、术语之前）：保护游戏文本里的代码结构，杜绝模型自行添加的内容
    prompt += "\n\n[Output rules]\n"
              "1. When rules compete, keeping markup, {{X}} variables and Z-codes intact comes first, then grammar, then style.\n"
              "2. Answer with the translation itself and nothing else: no commentary, notes, Markdown or code fences.\n"
              "3. Line breaks: keep every real newline of the source, same count, same order, same place.\n"
              "4. Copy verbatim: placeholders written as {{A}}, {{B}} and so on, including the letters between the braces.\n"
              "5. Wrapped text: in Z-codes (Z + two capital letters + Z, e.g. ZABZ...ZABZ) and in tags such as <tag>text</tag>, "
              "reproduce the markers exactly and translate only what sits between them.\n"
              "6. Punctuation: localise it in visible text only; nothing inside a tag changes, and spacing around tags stays as given.\n"
              "7. Every input item is a standalone UI fragment.\n"
              "8. Add nothing the source lacks: no new <size>, <color>, <b>, <i>, [size=...]-style brackets, Z-codes or speaker names; "
              "do not repair or close tags, keep them exactly as they appear.\n"
              "9. Self-check before replying: tags match the source, every {{X}} is still there, no Z-code was introduced.\n";

    if (!glossaryBlock.isEmpty())
        prompt += "\n" + glossaryBlock;
    prompt += "\nBatch output: return ONLY a JSON array of strings in input order. "
              "This JSON array format overrides any earlier plain-text or line-by-line output instruction: "
              "even for a single item, wrap every translated item as a JSON string inside [\"...\"], "
              "preserving newlines inside elements, with no XML wrappers or extra prose.";
    *system = prompt;

    QJsonArray messages;
    for (const auto &turn : history) {
        messages.append(QJsonObject{{"role", "user"}, {"content", turn.first}});
        messages.append(QJsonObject{{"role", "assistant"}, {"content", turn.second}});
    }
    messages.append(QJsonObject{{"role", "user"}, {"content", text}});
    return messages;
}

bool TranslationServer::parseBatch(const llm::Result &r, int batchCount, QStringList *out, bool allowLineFallback)
{
    if (batchCount <= 0 || !out)
        return false;

    // 推理模型：r.text 已去掉最后一个 </think> 及其之前的全部内容（Ruling 17）
    const QString cleaned = stripCodeFences(r.text);
    if (cleaned.isEmpty())
        return false;

    const std::string utf8 = cleaned.toStdString();
    bool sawValidJsonArray = false;
    if (tryParseJsonStringArray(utf8, batchCount, out, &sawValidJsonArray))
        return true;
    if (sawValidJsonArray)
        return false;

    // 若文本中夹杂说明文字，仅当存在唯一最外层合法 JSON 数组且元素全为 string、数量严格匹配时接受
    const std::vector<std::string> spans = extractOutermostArraySpans(utf8);
    std::vector<std::string> validArraySpans;
    for (const std::string &span : spans) {
        const auto parsed = json::parse(span, nullptr, false);
        if (parsed.is_array())
            validArraySpans.push_back(span);
    }
    if (validArraySpans.size() == 1)
        return tryParseJsonStringArray(validArraySpans.front(), batchCount, out, nullptr);
    if (validArraySpans.size() > 1)
        return false;

    if (batchCount == 1) {
        if (isJsonSyntaxFragment(cleaned))
            return false;
        const auto scalar = json::parse(utf8, nullptr, false);
        if (!scalar.is_discarded() && !scalar.is_string())
            return false;
        out->clear();
        if (scalar.is_string()) {
            out->append(QString::fromStdString(scalar.get_ref<const std::string &>()));
        } else {
            out->append(cleaned);
        }
        return true;
    }

    if (allowLineFallback) {
        QString normalized = cleaned;
        normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
        QStringList lines;
        for (const QString &rawLine : normalized.split(QLatin1Char('\n'))) {
            const QString line = rawLine.trimmed();
            if (line.isEmpty())
                continue;
            if (isJsonSyntaxFragment(line))
                return false;
            lines.append(line);
        }
        if (lines.size() == batchCount) {
            *out = std::move(lines);
            return true;
        }
    }

    return false;
}

bool TranslationServer::isLoopbackUrl(const QString &url)
{
    const QString trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QUrl parsed = QUrl::fromUserInput(trimmed);
    if (!parsed.isValid())
        return false;
    QString host = parsed.host().trimmed();
    if (host.startsWith('[') && host.endsWith(']') && host.size() > 2)
        host = host.mid(1, host.size() - 2);
    if (host.isEmpty())
        return false;
    if (host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0)
        return true;
    const QHostAddress addr(host);
    return !addr.isNull() && addr.isLoopback();
}

QString TranslationServer::localModelAlias(const AppConfig &cfg)
{
    const QString fileName = LocalModelServer::normalizeModelFileName(cfg.local_model_path);
    if (const auto *preset = LocalModelServer::findAnyBuiltInModel(fileName))
        return QString::fromUtf8(preset->alias);
    const QString base = QFileInfo(fileName).completeBaseName();
    return base.isEmpty() ? QStringLiteral("local-model") : base;
}

TranslationServer::EffectiveEndpoint TranslationServer::effectiveEndpoint(const AppConfig &cfg)
{
    if (cfg.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) == 0) {
        return {
            QStringLiteral("http://127.0.0.1:%1").arg(cfg.local_model_port),
            llm::ApiFormat::Chat,
            localModelAlias(cfg),
            true,
            true
        };
    }
    return {
        cfg.api_address,
        llm::formatFromKey(cfg.api_format),
        cfg.model_name,
        isLoopbackUrl(cfg.api_address),
        false
    };
}

// 一次模型调用：batch 是 JSON 字符串数组，成功返回等长 JSON 字符串数组，任何失败返回 null QString（由调用方决定是否重试）
QString TranslationServer::askModelOnce(const QString &batch, const QString &client, int batchCount, quint64 requestId, int attempt)
{
    if (m_haltRequested)
        return QString();

    const AppConfig cfg = getConfig();
    const EffectiveEndpoint ep = effectiveEndpoint(cfg);
    QString key;
    if (ep.isBuiltInLocal) {
        std::function<QString()> provider;
        {
            std::lock_guard<std::mutex> hold(m_settingsLock);
            provider = m_localApiKeyProvider;
        }
        if (provider)
            key = provider().trimmed();
    } else {
        key = takeApiKey();
    }
    if (key.isEmpty() && !ep.allowEmptyKey) {
        emit logMessage(ts_detail::statusLine(cfg.language, "#FF3B30", "No API key configured; enter one in Settings.",
                                                                        "尚未填写 API 密钥，请在设置中填写。"));
        return QString();
    }

    QList<QPair<QString, QString>> history;
    const std::string clientKey = client.toStdString();
    if (cfg.context_num > 0) {
        std::lock_guard<std::mutex> hold(m_turnsLock);
        const auto it = m_turnsByClient.find(clientKey);
        if (it != m_turnsByClient.end()) {
            m_turnLru.splice(m_turnLru.begin(), m_turnLru, it->second);
            it->second->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
            const Turns &turns = it->second->turns;
            history.assign(turns.begin(), turns.end());
        }
    }
    QString system;
    const QJsonArray messages = buildMessages(cfg, batch, history,
                                              cfg.enable_glossary ? glossarystore::promptTermsFor(batch) : QString(), &system);

    QJsonObject body = llm::buildBody(ep.format, ep.modelName, system, messages, {}, cfg.temperature, cfg.stream_enabled);
    // Sakura/GalTransl 窄域翻译模型与内置本地模型：官方推荐采样 top_p=0.8，其余模型不受影响。
    // 只放 Chat/Responses 根级：Anthropic 同时带 temperature 与 top_p 会 400，Gemini 根级未知字段会 400
    if ((ep.format == llm::ApiFormat::Chat || ep.format == llm::ApiFormat::Responses)
        && (ep.isBuiltInLocal || ep.modelName.contains("galtransl", Qt::CaseInsensitive) || ep.modelName.contains("sakura", Qt::CaseInsensitive)))
        body["top_p"] = 0.8;
    // 内置本地 llama-server：注入 OpenAI/llama.cpp 标准 JSON Schema 采样约束，锁定定长字符串数组
    if (ep.isBuiltInLocal && ep.format == llm::ApiFormat::Chat && batchCount > 0) {
        body["response_format"] = QJsonObject{
            {QStringLiteral("type"), QStringLiteral("json_schema")},
            {QStringLiteral("json_schema"), QJsonObject{
                {QStringLiteral("name"), QStringLiteral("translation_batch")},
                {QStringLiteral("strict"), true},
                {QStringLiteral("schema"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("array")},
                    {QStringLiteral("minItems"), batchCount},
                    {QStringLiteral("maxItems"), batchCount},
                    {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
                }}
            }}
        };
    }

    // 复用工作线程栈上的 WorkerHttpSlot（线程退出前显式析构，严禁 thread_local QNetworkAccessManager）；
    // 析构顺序仍为：reply → (fallback/slot) manager → 累加器
    llm::SseAccumulator stream(ep.format);
    std::unique_ptr<QNetworkAccessManager> fallbackHttp;
    QNetworkAccessManager *httpPtr = nullptr;
    ts_detail::WorkerHttpSlot *slot = ts_detail::currentWorkerHttpSlot();
    const quint64 curProxyEpoch = proxyEpoch();
    if (slot) {
        if (!slot->nam || slot->proxyEpoch != curProxyEpoch) {
            slot->nam = std::make_unique<QNetworkAccessManager>();
            slot->proxyEpoch = curProxyEpoch;
            slot->idleTimer.start();
        } else if (slot->idleTimer.isValid() && slot->idleTimer.elapsed() > 15000) {
            slot->nam->clearConnectionCache();
        }
        httpPtr = slot->nam.get();
    } else {
        fallbackHttp = std::make_unique<QNetworkAccessManager>();
        httpPtr = fallbackHttp.get();
    }
    QNetworkAccessManager &http = *httpPtr;
    const QNetworkProxy desiredProxy(
        (ep.isBuiltInLocal || isLoopbackUrl(ep.apiAddress))
            ? QNetworkProxy::NoProxy
            : QNetworkProxy::DefaultProxy);
    if (http.proxy() != desiredProxy)
        http.setProxy(desiredProxy);
    const auto updateIdle = qScopeGuard([slot]() {
        if (slot && slot->nam)
            slot->idleTimer.restart();
    });
    QNetworkRequest request(llm::endpointUrl(ep.format, ep.apiAddress, ep.modelName, cfg.stream_enabled));
    llm::applyAuth(ep.format, request, key);
    request.setTransferTimeout(std::chrono::milliseconds(cfg.timeout_ms));
    const std::unique_ptr<QNetworkReply> reply(http.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact)));
    // 回复头先于正文到达：按 Content-Type 决定 SSE 累加或原样保留（Ruling 11：非 SSE 回复按非流式解析）
    QObject::connect(reply.get(), &QNetworkReply::metaDataChanged, [&stream, r = reply.get()] {
        stream.setEventStream(r->header(QNetworkRequest::ContentTypeHeader).toString().contains("text/event-stream", Qt::CaseInsensitive));
    });

    // 等待回复：本线程的事件循环驱动网络；20ms 一次的看门狗负责停服中断与空闲超时
    // （Ruling 10：超时按距上一个字节的空闲时间计，长流式回复只要持续出字就不会被切断）
    QElapsedTimer total, idle;
    total.start();
    idle.start();
    ++m_inFlight;
    trace(requestId, attempt, "Model request started");
    struct Flight { std::atomic<int> &count; ~Flight() { --count; } } flight{m_inFlight};
    bool idleTimeout = false;
    QEventLoop waiting;
    QTimer watchdog;
    watchdog.setInterval(20);
    QObject::connect(reply.get(), &QNetworkReply::readyRead, [&] { stream.feed(reply->readAll()); idle.restart(); });
    QObject::connect(reply.get(), &QNetworkReply::finished, &waiting, &QEventLoop::quit);
    QObject::connect(&watchdog, &QTimer::timeout, [&] {
        if (m_haltRequested) { // 停服：立即放弃连接，不把在飞请求拖到线程池退出之后
            reply->abort();
            http.clearAccessCache();
            http.clearConnectionCache();
        } else if (idle.elapsed() > cfg.timeout_ms + 5000) {
            idleTimeout = true;
            reply->abort();
        }
    });
    watchdog.start();
    if (!reply->isFinished())
        waiting.exec();
    watchdog.stop();

    if (m_haltRequested)
        return QString();
    if (idleTimeout) {
        http.clearConnectionCache();
        trace(requestId, attempt, QString("Idle timeout: no bytes for over %1ms, elapsed=%2ms").arg(cfg.timeout_ms + 5000).arg(total.elapsed()));
        return QString();
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError) {
        if (reply->error() == QNetworkReply::RemoteHostClosedError)
            http.clearConnectionCache();
        trace(requestId, attempt, QString("HTTP %1 elapsed=%2ms network-error=%3").arg(status).arg(total.elapsed()).arg(reply->errorString()));
        return QString();
    }
    stream.feed(reply->readAll());
    trace(requestId, attempt, QString("HTTP %1 elapsed=%2ms").arg(status).arg(total.elapsed()));

    try {
        const llm::Result result = llm::parse(ep.format, stream.finish());
        if (!result.ok) {
            trace(requestId, attempt, "Failed to parse model HTTP response");
            return QString();
        }
        const QJsonValue content = result.message.value("content");
        if (!content.isString()) {
            trace(requestId, attempt, "Response missing string choices[0].message.content");
            return QString();
        }
        trace(requestId, attempt, "Model response: " + content.toString());
        bool allowLineFallback = false;
        if (batchCount > 1) {
            const auto src = json::parse(batch.toStdString(), nullptr, false);
            if (src.is_array() && src.size() == size_t(batchCount)) {
                allowLineFallback = true;
                for (const auto &item : src) {
                    if (!item.is_string() || item.get_ref<const std::string &>().find('\n') != std::string::npos) {
                        allowLineFallback = false;
                        break;
                    }
                }
            }
        }
        QStringList values;
        if (!parseBatch(result, batchCount, &values, allowLineFallback)) {
            const auto got = json::parse(result.text.toStdString(), nullptr, false); // 只在失败路径再解析一次，写明收到了什么
            trace(requestId, attempt, QString("Batch is not a JSON array of %1 strings; received %2").arg(batchCount)
                .arg(got.is_array() ? QString("array of %1 items").arg(got.size()) : got.is_discarded() ? QString("invalid JSON") : QString(got.type_name())));
            return QString();
        }
        json normalized = json::array();
        for (const QString &value : values)
            normalized.push_back(value.toStdString());
        const QString translated = QString::fromStdString(normalized.dump());
        if (cfg.context_num > 0) {
            constexpr qint64 kClientTurnTtlMs = 30 * 60 * 1000;
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            std::lock_guard<std::mutex> hold(m_turnsLock);
            while (!m_turnLru.empty() && (nowMs - m_turnLru.back().lastUsedMs) > kClientTurnTtlMs) {
                m_turnsByClient.erase(m_turnLru.back().client.toStdString());
                m_turnLru.pop_back();
            }
            auto it = m_turnsByClient.find(clientKey);
            if (it == m_turnsByClient.end()) {
                while (m_turnLru.size() >= kMaxTurnClients) {
                    m_turnsByClient.erase(m_turnLru.back().client.toStdString());
                    m_turnLru.pop_back();
                }
                m_turnLru.push_front(ClientTurnEntry{client, Turns{}, nowMs});
                it = m_turnsByClient.emplace(clientKey, m_turnLru.begin()).first;
            } else {
                m_turnLru.splice(m_turnLru.begin(), m_turnLru, it->second);
                it->second->lastUsedMs = nowMs;
            }
            Turns &turns = it->second->turns;
            turns.emplace_back(batch, translated);
            while (turns.size() > size_t(cfg.context_num))
                turns.pop_front();
        }
        return translated;
    } catch (...) {
        trace(requestId, attempt, "Invalid response JSON or batch JSON");
    }
    return QString();
}

QString TranslationServer::takeApiKey()
{
    std::lock_guard<std::mutex> hold(m_settingsLock);
    if (m_keyRing.isEmpty())
        return QString();
    const QString key = m_keyRing.at(m_keyCursor);
    m_keyCursor = (m_keyCursor + 1) % m_keyRing.size();
    return key;
}

void TranslationServer::clearAllContexts()
{
    {
        std::lock_guard<std::mutex> hold(m_turnsLock);
        m_turnsByClient.clear();
        m_turnLru.clear();
    }
    // 中性提示不着色：跟随日志视图的 palette 文字色
    emit logMessage("<b>" + (getConfig().language == 0 ? QString("History for every client has been reset.") : QStringLiteral("已清空所有客户端的对话历史。")) + "</b>");
}
