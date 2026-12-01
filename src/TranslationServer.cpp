#include "TranslationServer.h"
#include "LocalModelServer.h"
#include "MToolTranslationStore.h"
#include "ShutdownDiagnostics.h"
#include "json.hpp"
#include "GlossaryStore.h"
#include "GlossarySeeds.h"
#include "LogManager.h"
#include "LlmApi.h"
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <chrono>

using json = nlohmann::json;

namespace {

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

// 运行日志里的一行状态：language 0 = English，其余 = 简体中文
QString statusLine(int language, const char *color, const QString &english, const QString &chinese)
{
    return QString("<span style='color:%1'><b>%2</b></span>").arg(QLatin1String(color), language == 0 ? english : chinese);
}

// Fast-path ASCII/CJK check: returns true if the UTF-8 string definitely contains
// at least one non-punctuation/non-symbol/non-whitespace character (so regex & UTF-16 conversion can be skipped).
bool hasDefiniteNonPunctuationUtf8(const std::string &s)
{
    const size_t n = s.size();
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
            return true;
        // CJK Unified Ideographs U+4E00..U+9FFF -> UTF-8: E4 B8..BF xx, or E5..E9 xx xx
        if (c >= 0xE5 && c <= 0xE9 && i + 2 < n)
            return true;
        if (c == 0xE4 && i + 2 < n && static_cast<unsigned char>(s[i + 1]) >= 0xB8)
            return true;
    }
    return false;
}

} // namespace

TranslationServer::TranslationServer(QObject *owner) : QObject(owner)
{
    // 无上下文对象的直连：工作线程发出的日志同步进入线程安全的 LogManager
    connect(this, &TranslationServer::logMessage, [](const QString &line) { LogManager::instance().addLog(line); });
}

TranslationServer::~TranslationServer() { stopServer(); joinReaper(); } // 先交出监听器，再等收尾线程结束

void TranslationServer::joinReaper()
{
    if (!m_reaper.joinable())
        return;
    shutdownDiagnostic("waiting for previous teardown thread");
    m_reaper.join();
    shutdownDiagnostic("previous teardown thread finished");
}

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
        glossarystore::setPromptTerms(next.glossary_path, builtinPromptGlossary(next.glossary_prompt_seed));
}

AppConfig TranslationServer::getConfig() const
{
    std::lock_guard<std::mutex> hold(m_settingsLock);
    return m_settings;
}

void TranslationServer::setMToolDictionary(std::shared_ptr<const MToolDictionary> dict)
{
    std::lock_guard<std::mutex> lock(m_mtoolMutex);
    m_mtoolDict = std::move(dict);
}

void TranslationServer::setTranslationRecorder(std::function<void(const std::string &, const std::string &)> recorder)
{
    std::lock_guard<std::mutex> lock(m_mtoolMutex);
    m_translationRecorder = std::move(recorder);
}

void TranslationServer::startServer() {
    // m_listener 仍在 = 上一轮监听意外退出、排队中的收尾尚未执行
    if (m_listening || m_launching || m_tearingDown || m_listener) {
        emit logMessage(statusLine(getConfig().language, "#FF9500", "Translation proxy is still running or stopping; start request ignored.",
                                                                    "翻译代理仍在运行或正在停止，本次启动请求已忽略。"));
        return;
    }
    joinReaper();

    const AppConfig cfg = getConfig();
    auto listener = std::make_unique<httplib::Server>();
    configureServer(*listener, std::clamp(cfg.max_concurrency, 64, 256));
    if (!listener->bind_to_port("127.0.0.1", cfg.port)) {
        emit logMessage(cfg.language == 0 ? QStringLiteral("Translation service failed to bind port %1.").arg(cfg.port)
                                          : QStringLiteral("翻译服务无法绑定端口 %1。").arg(cfg.port));
        emit startFailed();
        return;
    }

    m_listening = false;
    m_haltRequested = false;
    m_launching = true;
    m_listener = std::move(listener);
    emit logMessage(statusLine(cfg.language, "#34C759", QString("Translation proxy listening on port %1").arg(cfg.port),
                                                       QString("翻译代理已就绪，监听端口 %1").arg(cfg.port)));

    m_listenThread = std::thread([this, server = m_listener.get()] {
        const bool clean = server->listen_after_bind();
        m_listening = false;
        m_launching = false;
        if (m_haltRequested)
            return;
        // 不是 stopServer 让它停的：回到对象线程走正常收尾，端口与线程照常回收
        QMetaObject::invokeMethod(this, [this, clean] {
            if (!clean)
                emit logMessage(QStringLiteral("Translation listener exited unexpectedly."));
            stopServer();
        }, Qt::QueuedConnection);
    });
}

void TranslationServer::stopServer() {
    shutdownDiagnostic(QString("stopServer listening=%1 launching=%2 tearing-down=%3 in-flight=%4")
        .arg(m_listening.load()).arg(m_launching.load()).arg(m_tearingDown.load()).arg(m_inFlight.load()));
    if (m_tearingDown || !m_listener) {
        shutdownDiagnostic("stopServer: nothing to stop");
        return;
    }

    m_haltRequested = true; // 在飞请求的等待循环看到它就中断连接
    m_tearingDown = true;
    joinReaper();

    // 监听器与监听线程整体移交收尾线程：UI 线程不等待 httplib 线程池退出
    m_reaper = std::thread([this, server = std::move(m_listener), worker = std::move(m_listenThread)]() mutable {
        QElapsedTimer clock;
        clock.start();
        server->wait_until_ready(); // listen_after_bind() 真正进入之前 stop() 不起作用
        shutdownDiagnostic(QString("teardown: stopping listener after %1ms").arg(clock.elapsed()));
        server->stop();
        if (worker.joinable()) {
            shutdownDiagnostic(QString("teardown: joining listener after %1ms").arg(clock.elapsed()));
            worker.join();
            shutdownDiagnostic(QString("teardown: listener joined after %1ms").arg(clock.elapsed()));
        }
        server.reset();

        emit logMessage(statusLine(getConfig().language, "#FF3B30", "Translation proxy stopped", "翻译代理已停止"));
        m_listening = false;
        m_launching = false;
        m_tearingDown = false;
        shutdownDiagnostic(QString("teardown: serverStopped after %1ms").arg(clock.elapsed()));
        emit serverStopped();
    });
    shutdownDiagnostic("stopServer: teardown handed to background thread");
}

void TranslationServer::configureServer(httplib::Server &server, int threads)
{
    server.set_keep_alive_timeout(1);
    server.new_task_queue = [this, threads]
    {
        m_listening = !m_haltRequested.load();
        m_launching = false;
        QMetaObject::invokeMethod(this, [this]()
        {
            if (m_listening && !m_tearingDown)
                emit serverStarted();
        }, Qt::QueuedConnection);
        return new httplib::ThreadPool(threads);
    };

    server.Post("/batch", [this](const httplib::Request &req, httplib::Response &res) {
        const quint64 id = ++m_requestSequence;
        QElapsedTimer elapsed; elapsed.start();
        // 会话身份头：带身份的游戏请求必须通过该会话的开启闸门；无身份 = anonGameTools 自身/人工路径，不走闸门
        const std::string sessionId = req.get_header_value("X-UnityTools-Translation-Session");
        const std::string sessionToken = req.get_header_value("X-UnityTools-Translation-Token");
        std::shared_ptr<TranslationSession> gate;
        if (!sessionId.empty() || !sessionToken.empty()) {
            // 只在进入时核对；已进入的请求不因之后的关闭/翻转被拒（拒绝会计入 XUAT 失败并毒化会话）
            gate = admitTranslationSession(QString::fromStdString(sessionId), QString::fromStdString(sessionToken));
            if (!gate) {
                trace(id, 0, "Rejected: translation admission closed or identity mismatch");
                res.status = 409;
                res.set_content("{\"error\":\"translation-closed\"}", "application/json; charset=utf-8");
                return;
            }
        }
        const auto releaseGate = qScopeGuard([this, &gate] { if (gate) { std::lock_guard<std::mutex> lock(m_translationSessionMutex); --gate->inFlight; } });
        try {
            auto input = json::parse(req.body);
            if (!input.is_object() || !input.contains("texts") || !input["texts"].is_array() || input["texts"].empty()) {
                res.status = 400; res.set_content("Missing nonempty texts array", "text/plain"); return;
            }
            std::shared_ptr<const MToolDictionary> localDict;
            std::function<void(const std::string &, const std::string &)> localRecorder;
            {
                std::lock_guard<std::mutex> lock(m_mtoolMutex);
                localDict = m_mtoolDict;
                localRecorder = m_translationRecorder;
            }
            json output = input["texts"], pending = json::array();
            std::vector<size_t> positions;
            size_t mtoolHits = 0;
            for (size_t i = 0; i < output.size(); ++i) {
                if (!output[i].is_string()) { res.status=400; res.set_content("texts must contain strings", "text/plain"); return; }
                const std::string &raw = output[i].get_ref<const std::string &>();
                if (raw.empty()) continue;
                if (!hasDefiniteNonPunctuationUtf8(raw)
                    && isPunctuationOnly(QString::fromUtf8(raw.data(), static_cast<qsizetype>(raw.size()))))
                    continue;
                if (localDict) {
                    std::string hit;
                    if (localDict->lookupUtf8(raw, hit)) {
                        output[i] = std::move(hit);
                        ++mtoolHits;
                        continue;
                    }
                }
                positions.push_back(i); pending.push_back(output[i]);
            }
            trace(id, 0, QString("Batch input items=%1 mtool-hits=%2 model-items=%3 payload=%4")
                  .arg(output.size()).arg(mtoolHits).arg(pending.size()).arg(QString::fromStdString(input["texts"].dump())));
            if (!pending.empty()) {
                emit workStarted();
                const QString result=performTranslation(QString::fromStdString(pending.dump()), QString::fromStdString(req.remote_addr), int(pending.size()), id);
                emit workFinished(!result.isNull());
                if (result.isNull()) {res.status=502;res.set_content("Translation request failed; see correlated request log", "text/plain");return;}
                auto translated=json::parse(result.toStdString());
                for(size_t i=0;i<positions.size();++i) {
                    const std::string orig = pending[i].get<std::string>();
                    output[positions[i]]=translated[i];
                    if (localRecorder && translated[i].is_string()) {
                        const std::string &trans = translated[i].get_ref<const std::string &>();
                        if (!trans.empty() && trans != orig)
                            localRecorder(orig, trans);
                    }
                }
            }
            trace(id,0,QString("Batch output items=%1 elapsed=%2ms payload=%3")
                  .arg(output.size()).arg(elapsed.elapsed()).arg(QString::fromStdString(output.dump())));
            res.set_content(json{{"translations",output}}.dump(),"application/json; charset=utf-8");
        } catch(const json::exception &) {res.status=400;res.set_content("Invalid request JSON", "text/plain");}
    });

}

void TranslationServer::trace(quint64 id, int attempt, const QString &message)
{
    emit logMessage(QString("[%1] [request=%2 attempt=%3 in-flight=%4] %5")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss.zzz"))
        .arg(id).arg(attempt).arg(m_inFlight.load()).arg(message.toHtmlEscaped().replace("\n", "<br>")));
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

quint64 TranslationServer::registerTranslationSession(const QString &sessionId, const QString &token, bool enabled)
{
    std::lock_guard<std::mutex> lock(m_translationSessionMutex);
    quint64 epoch = 1;
    const auto existing = m_translationSessions.find(sessionId);
    if (existing != m_translationSessions.end()) {
        epoch = existing->second->epoch.load() + 1;
        m_translationSessions.erase(existing);
    }
    auto session = std::make_shared<TranslationSession>();
    session->sessionId = sessionId;
    session->token = token;
    session->open.store(enabled);
    session->epoch.store(epoch);
    m_translationSessions[sessionId] = session;
    return epoch;
}

bool TranslationServer::setTranslationAdmission(const QString &sessionId, bool enabled)
{
    std::lock_guard<std::mutex> lock(m_translationSessionMutex);
    const auto found = m_translationSessions.find(sessionId);
    if (found == m_translationSessions.end()) return false;
    const auto session = found->second;
    if (session->open.load() != enabled) {
        session->open.store(enabled);
        session->epoch.fetch_add(1); // off/on 翻转计数（状态上报）
    }
    return true;
}

void TranslationServer::removeTranslationSession(const QString &sessionId)
{
    std::lock_guard<std::mutex> lock(m_translationSessionMutex);
    m_translationSessions.erase(sessionId);
}

QJsonObject TranslationServer::translationSessionState(const QString &sessionId) const
{
    std::lock_guard<std::mutex> lock(m_translationSessionMutex);
    const auto found = m_translationSessions.find(sessionId);
    if (found == m_translationSessions.end())
        return {{"state", "unknown"}, {"reason", "session-not-registered"}};
    const auto &session = *found->second;
    return {{"scope", "server"},
            {"actual", session.open.load() ? "on" : "off"},
            {"admission", session.open.load() ? "open" : "closed"},
            {"epoch", QString::number(session.epoch.load())},
            {"draining", session.inFlight.load()}};
}

std::shared_ptr<TranslationServer::TranslationSession> TranslationServer::admitTranslationSession(const QString &sessionId, const QString &token)
{
    std::lock_guard<std::mutex> lock(m_translationSessionMutex);
    const auto found = m_translationSessions.find(sessionId);
    if (found == m_translationSessions.end() || found->second->token != token || !found->second->open.load())
        return nullptr;
    const auto session = found->second;
    session->inFlight.fetch_add(1);
    return session;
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
              "Each element is one item, preserve newlines inside elements. No XML wrappers.";
    *system = prompt;

    QJsonArray messages;
    for (const auto &turn : history) {
        messages.append(QJsonObject{{"role", "user"}, {"content", turn.first}});
        messages.append(QJsonObject{{"role", "assistant"}, {"content", turn.second}});
    }
    messages.append(QJsonObject{{"role", "user"}, {"content", text}});
    return messages;
}

bool TranslationServer::parseBatch(const llm::Result &r, int batchCount, QStringList *out)
{
    // 推理模型：r.text 已去掉最后一个 </think> 及其之前的全部内容（Ruling 17）
    const auto values = json::parse(r.text.toStdString(), nullptr, false);
    if (!values.is_array() || values.size() != size_t(batchCount))
        return false;
    out->clear();
    for (const auto &value : values) {
        if (!value.is_string()) return false;
        out->append(QString::fromStdString(value.get<std::string>()));
    }
    return true;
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
    if (const auto *preset = LocalModelServer::findBuiltInModel(fileName))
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
    const QString key = ep.isBuiltInLocal ? QString() : takeApiKey();
    if (key.isEmpty() && !ep.allowEmptyKey) {
        emit logMessage(statusLine(cfg.language, "#FF3B30", "No API key configured; enter one in Settings.",
                                                            "尚未填写 API 密钥，请在设置中填写。"));
        return QString();
    }

    QList<QPair<QString, QString>> history;
    {
        std::lock_guard<std::mutex> hold(m_turnsLock);
        const Turns &turns = m_turnsByClient[client];
        history.assign(turns.begin(), turns.end());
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

    // 网络对象全部是本函数的栈变量（禁止 thread_local：Windows 线程退出时在 loader 锁内析构
    // QNetworkAccessManager 会卡死）。析构顺序与声明相反：reply → manager → 累加器（reply 的回调引用累加器）
    llm::SseAccumulator stream(ep.format);
    QNetworkAccessManager http;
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
        trace(requestId, attempt, QString("Idle timeout: no bytes for over %1ms, elapsed=%2ms").arg(cfg.timeout_ms + 5000).arg(total.elapsed()));
        return QString();
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError) {
        trace(requestId, attempt, QString("HTTP %1 elapsed=%2ms network-error=%3").arg(status).arg(total.elapsed()).arg(reply->errorString()));
        return QString();
    }
    stream.feed(reply->readAll());
    trace(requestId, attempt, QString("HTTP %1 elapsed=%2ms").arg(status).arg(total.elapsed()));

    try {
        const llm::Result result = llm::parse(ep.format, stream.finish());
        const QJsonValue content = result.message.value("content");
        if (!content.isString()) {
            trace(requestId, attempt, "Response missing string choices[0].message.content");
            return QString();
        }
        trace(requestId, attempt, "Model response: " + content.toString());
        QStringList values;
        if (!parseBatch(result, batchCount, &values)) {
            const auto got = json::parse(result.text.toStdString(), nullptr, false); // 只在失败路径再解析一次，写明收到了什么
            trace(requestId, attempt, QString("Batch is not a JSON array of %1 strings; received %2").arg(batchCount)
                .arg(got.is_array() ? QString("array of %1 items").arg(got.size()) : got.is_discarded() ? QString("invalid JSON") : QString(got.type_name())));
            return QString();
        }
        json normalized = json::array();
        for (const QString &value : values)
            normalized.push_back(value.toStdString());
        const QString translated = QString::fromStdString(normalized.dump());
        {
            std::lock_guard<std::mutex> hold(m_turnsLock);
            Turns &turns = m_turnsByClient[client];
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

void TranslationServer::clearAllContexts() {
    {
        std::lock_guard<std::mutex> hold(m_turnsLock);
        m_turnsByClient.clear();
    }
    // 中性提示不着色：跟随日志视图的 palette 文字色
    emit logMessage("<b>" + (getConfig().language == 0 ? QString("History for every client has been reset.") : QStringLiteral("已清空所有客户端的对话历史。")) + "</b>");
}
