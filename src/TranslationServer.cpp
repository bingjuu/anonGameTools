#include "TranslationServerInternal.h"
#include "MToolTranslationStore.h"
#include "ShutdownDiagnostics.h"
#include "json.hpp"
#include "LogManager.h"

#include <QByteArrayView>
#include <QDateTime>
#include <QElapsedTimer>
#include <QScopeGuard>

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <iterator>
#include <string_view>
#include <vector>

using json = nlohmann::json;

namespace ts_detail {

// 运行日志里的一行状态：language 0 = English，其余 = 简体中文
QString statusLine(int language, const char *color, const QString &english, const QString &chinese)
{
    return QString("<span style='color:%1'><b>%2</b></span>").arg(QLatin1String(color), language == 0 ? english : chinese);
}

} // namespace ts_detail

namespace {

// Sorted strictly non-JIS & non-Big5 (fails shift_jis, cp932, euc_jp, euc_jis_2004, iso2022_jp, big5, cp950) Simplified Chinese codepoints.
// Guarantees zero false positives on Japanese Kanji (e.g. 設定/終了/開始/日本語) and Traditional Chinese (Big5).
constexpr char32_t kNonJisSimplifiedChinese[] = {
    0x4e3a, 0x4e50, 0x4e70, 0x4eec, 0x50a8, 0x51fb, 0x5220, 0x52a1, 0x52a8, 0x5355,
    0x5417, 0x5907, 0x5956, 0x5bf9, 0x5e01, 0x5e27, 0x5e94, 0x5f55, 0x620f, 0x65f6,
    0x663e, 0x6682, 0x6807, 0x6b22, 0x6eda, 0x76d8, 0x7801, 0x7b80, 0x7ea7, 0x7ecf,
    0x7ed9, 0x7edc, 0x7ee7, 0x7eed, 0x8282, 0x89c1, 0x89c9, 0x8ba4, 0x8ba9, 0x8bb0,
    0x8bbe, 0x8bd1, 0x8bd5, 0x8bdd, 0x8bed, 0x8bef, 0x8bf4, 0x8bf7, 0x8bfb, 0x8c01,
    0x8d25, 0x8d26, 0x8d28, 0x8d2d, 0x8f6e, 0x8f7d, 0x8f93, 0x8fc7, 0x8fd8, 0x8fd9,
    0x8fdb, 0x8fde, 0x9009, 0x94bb, 0x9519, 0x952e, 0x952f, 0x9690, 0x9879, 0x9891,
    0x9a8c, 0x9f7f
};

bool isAsciiAlnum(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool isSimplifiedChineseTarget(const QString &toLang)
{
    if (toLang.contains(QStringLiteral("简体中文")))
        return true;
    const QString lower = toLang.trimmed().toLower();
    return lower.contains(QStringLiteral("zh-cn"))
        || lower.contains(QStringLiteral("zh_cn"))
        || lower.contains(QStringLiteral("zh-hans"))
        || lower.contains(QStringLiteral("zh_hans"))
        || lower.contains(QStringLiteral("simplified chinese"));
}

bool isAsciiTechnicalId(std::string_view raw)
{
    if (raw.size() < 3)
        return false;
    bool hasUnderscore = false;
    bool hasAlnumBefore = false;
    bool hasAlnumAfter = false;
    bool hasAnyAlnum = false;
    for (unsigned char c : raw) {
        if (isAsciiAlnum(c)) {
            hasAnyAlnum = true;
            if (hasUnderscore)
                hasAlnumAfter = true;
            continue;
        }
        if (c == '_') {
            if (hasAnyAlnum)
                hasAlnumBefore = true;
            hasUnderscore = true;
            continue;
        }
        if (c == '.' || c == '-')
            continue;
        return false;
    }
    return hasUnderscore && hasAlnumBefore && hasAlnumAfter;
}

bool isNoiseOrFormatOnly(QStringView raw)
{
    const QStringView sv = raw.trimmed();
    if (sv.isEmpty())
        return true;

    // Version pattern: v1.3.3 / V2.0 (requires leading v/V, digits, and at least one '.')
    if (sv.size() >= 4 && (sv[0] == u'v' || sv[0] == u'V') && sv[1] >= u'0' && sv[1] <= u'9') {
        bool hasDot = false;
        bool validVer = true;
        bool prevDot = false;
        for (qsizetype i = 1; i < sv.size(); ++i) {
            const QChar ch = sv[i];
            if (ch == u'.') {
                if (prevDot || i + 1 >= sv.size()) {
                    validVer = false;
                    break;
                }
                hasDot = true;
                prevDot = true;
            } else if (ch >= u'0' && ch <= u'9') {
                prevDot = false;
            } else {
                validVer = false;
                break;
            }
        }
        if (validVer && hasDot)
            return true;
    }

    const qsizetype n = sv.size();
    for (qsizetype i = 0; i < n; ++i) {
        char32_t cp = sv[i].unicode();
        if (QChar::isHighSurrogate(static_cast<char16_t>(cp)) && i + 1 < n
            && QChar::isLowSurrogate(sv[i + 1].unicode())) {
            cp = QChar::surrogateToUcs4(static_cast<char16_t>(cp), sv[i + 1].unicode());
            ++i;
            if (QChar::isSpace(cp) || QChar::isPunct(cp) || QChar::isSymbol(cp) || QChar::isDigit(cp))
                continue;
            return false;
        }
        if (QChar::isSpace(cp) || QChar::isPunct(cp) || QChar::isSymbol(cp) || QChar::isDigit(cp))
            continue;
        if (cp == U'x' || cp == U'X') {
            qsizetype prev = i - 1;
            while (prev >= 0 && sv[prev].isSpace())
                --prev;
            qsizetype next = i + 1;
            while (next < n && sv[next].isSpace())
                ++next;
            if (prev >= 0 && next < n && sv[prev].isDigit() && sv[next].isDigit())
                continue;
        }
        return false;
    }
    return true;
}

bool isTargetSimplifiedChineseOnly(QStringView sv)
{
    bool hasStrictSimplified = false;
    const qsizetype n = sv.size();
    for (qsizetype i = 0; i < n; ++i) {
        char32_t cp = sv[i].unicode();
        if (QChar::isHighSurrogate(static_cast<char16_t>(cp)) && i + 1 < n
            && QChar::isLowSurrogate(sv[i + 1].unicode())) {
            cp = QChar::surrogateToUcs4(static_cast<char16_t>(cp), sv[i + 1].unicode());
            ++i;
        }
        if ((cp >= U'A' && cp <= U'Z') || (cp >= U'a' && cp <= U'z'))
            return false;
        // Hiragana, Katakana, Halfwidth Katakana
        if ((cp >= 0x3040 && cp <= 0x309F) || (cp >= 0x30A0 && cp <= 0x30FF) || (cp >= 0xFF65 && cp <= 0xFF9F))
            return false;
        // Korean Hangul Syllables & Jamo
        if ((cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x3130 && cp <= 0x318F))
            return false;
        if (!hasStrictSimplified
            && std::binary_search(std::begin(kNonJisSimplifiedChinese), std::end(kNonJisSimplifiedChinese), cp)) {
            hasStrictSimplified = true;
        }
    }
    return hasStrictSimplified;
}

bool shouldBypassTranslationUtf8(const std::string &raw, bool targetIsSimplifiedChinese)
{
    if (raw.empty() || isAsciiTechnicalId(raw))
        return true;
    const QString text = QString::fromUtf8(raw.data(), static_cast<qsizetype>(raw.size()));
    if (isNoiseOrFormatOnly(text))
        return true;
    return targetIsSimplifiedChinese && isTargetSimplifiedChineseOnly(text);
}

std::string_view trimAscii(std::string_view sv)
{
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t'))
        sv.remove_prefix(1);
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t'))
        sv.remove_suffix(1);
    return sv;
}

bool asciiEqualsIgnoreCase(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

bool isValidPortNumber(std::string_view portStr)
{
    if (portStr.empty() || portStr.size() > 5)
        return false;
    unsigned int port = 0;
    for (char ch : portStr) {
        if (ch < '0' || ch > '9')
            return false;
        port = port * 10u + static_cast<unsigned int>(ch - '0');
        if (port > 65535u)
            return false;
    }
    return port >= 1u && port <= 65535u;
}

bool isValidLoopbackHostHeader(std::string_view raw)
{
    const std::string_view s = trimAscii(raw);
    if (s.empty())
        return false;
    if (s.front() == '[') {
        const size_t close = s.find(']');
        if (close == std::string_view::npos)
            return false;
        const std::string_view addr = s.substr(1, close - 1);
        if (addr != "::1")
            return false;
        const std::string_view rest = s.substr(close + 1);
        if (rest.empty())
            return true;
        if (rest.front() != ':')
            return false;
        return isValidPortNumber(rest.substr(1));
    }
    if (s.find('[') != std::string_view::npos || s.find(']') != std::string_view::npos)
        return false;
    const size_t colon = s.find(':');
    std::string_view host = s;
    if (colon != std::string_view::npos) {
        if (s.find(':', colon + 1) != std::string_view::npos)
            return false;
        host = s.substr(0, colon);
        if (!isValidPortNumber(s.substr(colon + 1)))
            return false;
    }
    return host == "127.0.0.1" || asciiEqualsIgnoreCase(host, "localhost");
}

bool isJsonContentType(std::string_view raw)
{
    const size_t semi = raw.find(';');
    const std::string_view mediaType = trimAscii(semi == std::string_view::npos ? raw : raw.substr(0, semi));
    return asciiEqualsIgnoreCase(mediaType, "application/json");
}

bool constantTimeEquals(QByteArrayView a, QByteArrayView b)
{
    const qsizetype lenA = a.size();
    const qsizetype lenB = b.size();
    const qsizetype maxLen = std::max(lenA, lenB);
    volatile unsigned char diff = (lenA == lenB) ? 0u : 1u;
    for (qsizetype i = 0; i < maxLen; ++i) {
        const unsigned char ca = (i < lenA) ? static_cast<unsigned char>(a[i]) : 0u;
        const unsigned char cb = (i < lenB) ? static_cast<unsigned char>(b[i]) : 0u;
        diff = static_cast<unsigned char>(diff | (ca ^ cb));
    }
    return diff == 0u;
}

std::atomic<quint64> g_proxyEpoch{1};

class PoolTaskQueue final : public httplib::TaskQueue {
public:
    explicit PoolTaskQueue(size_t maxThreads)
        : m_maxThreads(std::max<size_t>(1, maxThreads))
    {
    }

    ~PoolTaskQueue() override { shutdown(); }

    bool enqueue(std::function<void()> fn) override
    {
        std::unique_lock<std::mutex> lk(m_mutex);
        if (m_shutdown)
            return false;
        m_jobs.push_back(std::move(fn));
        if (m_busy + m_jobs.size() > m_workers.size() && m_workers.size() < m_maxThreads) {
            m_workers.emplace_back([this]() { workerLoop(); });
        }
        lk.unlock();
        m_cv.notify_one();
        return true;
    }

    void shutdown() override
    {
        std::vector<std::thread> toJoin;
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            if (m_shutdown && m_workers.empty())
                return;
            m_shutdown = true;
            toJoin.swap(m_workers);
        }
        m_cv.notify_all();
        for (std::thread &t : toJoin) {
            if (t.joinable())
                t.join();
        }
    }

private:
    void workerLoop()
    {
        // Deterministic stack-scoped lifetime: WorkerHttpSlot is destroyed BEFORE workerLoop() returns.
        ts_detail::WorkerHttpSlot slot;
        ts_detail::setCurrentWorkerHttpSlot(&slot);
        const auto clearSlotPtr = qScopeGuard([]() { ts_detail::setCurrentWorkerHttpSlot(nullptr); });

        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lk(m_mutex);
                m_cv.wait(lk, [this]() { return m_shutdown || !m_jobs.empty(); });
                if (m_shutdown)
                    break;
                job = std::move(m_jobs.front());
                m_jobs.pop_front();
                ++m_busy;
            }
            if (job) {
                try {
                    job();
                } catch (...) {
                }
            }
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                --m_busy;
            }
        }
    }

    size_t m_maxThreads = 1;
    size_t m_busy = 0;
    bool m_shutdown = false;
    std::deque<std::function<void()>> m_jobs;
    std::vector<std::thread> m_workers;
    std::condition_variable m_cv;
    std::mutex m_mutex;
};

} // namespace

void TranslationServer::notifyProxyChanged()
{
    g_proxyEpoch.fetch_add(1, std::memory_order_release);
}

quint64 TranslationServer::proxyEpoch()
{
    return g_proxyEpoch.load(std::memory_order_acquire);
}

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

void TranslationServer::setLocalModelApiKeyProvider(std::function<QString()> provider)
{
    std::lock_guard<std::mutex> hold(m_settingsLock);
    m_localApiKeyProvider = std::move(provider);
}

void TranslationServer::startServer()
{
    // m_listener 仍在 = 上一轮监听意外退出、排队中的收尾尚未执行
    if (m_listening || m_launching || m_tearingDown || m_listener) {
        emit logMessage(ts_detail::statusLine(getConfig().language, "#FF9500", "Translation proxy is still running or stopping; start request ignored.",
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
    emit logMessage(ts_detail::statusLine(cfg.language, "#34C759", QString("Translation proxy listening on port %1").arg(cfg.port),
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

void TranslationServer::stopServer()
{
    if (m_tearingDown || !m_listener) {
        return;
    }
    shutdownDiagnostic(QString("stopServer listening=%1 launching=%2 tearing-down=%3 in-flight=%4")
        .arg(m_listening.load()).arg(m_launching.load()).arg(m_tearingDown.load()).arg(m_inFlight.load()));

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

        emit logMessage(ts_detail::statusLine(getConfig().language, "#FF3B30", "Translation proxy stopped", "翻译代理已停止"));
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
    server.set_payload_max_length(4 * 1024 * 1024);
    server.new_task_queue = [this, threads]
    {
        m_listening = !m_haltRequested.load();
        m_launching = false;
        QMetaObject::invokeMethod(this, [this]()
        {
            if (m_listening && !m_tearingDown)
                emit serverStarted();
        }, Qt::QueuedConnection);
        return new PoolTaskQueue(static_cast<size_t>(threads));
    };

    server.Post("/batch", [this](const httplib::Request &req, httplib::Response &res) {
        // 阻断任意浏览器跨站/DNS Rebinding 调用（全内部桥与测试均不带 Origin 且发 application/json）
        if (req.has_header("Origin")) {
            res.status = 403;
            res.set_content("{\"error\":\"cross-origin-forbidden\"}", "application/json; charset=utf-8");
            return;
        }
        if (req.has_header("Sec-Fetch-Site")) {
            if (req.get_header_value_count("Sec-Fetch-Site") != 1
                || !asciiEqualsIgnoreCase(trimAscii(req.get_header_value("Sec-Fetch-Site")), "none")) {
                res.status = 403;
                res.set_content("{\"error\":\"cross-site-forbidden\"}", "application/json; charset=utf-8");
                return;
            }
        }
        if (req.has_header("Host")) {
            if (req.get_header_value_count("Host") != 1
                || !isValidLoopbackHostHeader(req.get_header_value("Host"))) {
                res.status = 403;
                res.set_content("{\"error\":\"invalid-host\"}", "application/json; charset=utf-8");
                return;
            }
        }
        if (!req.has_header("Content-Type") || !isJsonContentType(req.get_header_value("Content-Type"))) {
            res.status = 415;
            res.set_content("{\"error\":\"unsupported-media-type\"}", "application/json; charset=utf-8");
            return;
        }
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
            const AppConfig cfg = getConfig();
            const bool targetIsSimplifiedChinese = isSimplifiedChineseTarget(cfg.hijack_to_lang);
            json output = input["texts"], pending = json::array();
            std::vector<size_t> positions;
            size_t mtoolHits = 0;
            for (size_t i = 0; i < output.size(); ++i) {
                if (!output[i].is_string()) { res.status = 400; res.set_content("texts must contain strings", "text/plain"); return; }
                const std::string &raw = output[i].get_ref<const std::string &>();
                if (shouldBypassTranslationUtf8(raw, targetIsSimplifiedChinese))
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
            const bool verboseTrace = qEnvironmentVariableIsSet("UNITYTOOLS_TEST_TRACE");
            if (!pending.empty()) {
                if (verboseTrace) {
                    trace(id, 0, QString("Batch input items=%1 mtool-hits=%2 model-items=%3 payload=%4")
                          .arg(output.size()).arg(mtoolHits).arg(pending.size()).arg(QString::fromStdString(input["texts"].dump())));
                } else {
                    trace(id, 0, QString("Batch input items=%1 mtool-hits=%2 model-items=%3")
                          .arg(output.size()).arg(mtoolHits).arg(pending.size()));
                }
                emit workStarted();
                const QString result = performTranslation(QString::fromStdString(pending.dump()), QString::fromStdString(req.remote_addr), int(pending.size()), id);
                emit workFinished(!result.isNull());
                if (result.isNull()) { res.status = 502; res.set_content("Translation request failed; see correlated request log", "text/plain"); return; }
                auto translated = json::parse(result.toStdString());
                for (size_t i = 0; i < positions.size(); ++i) {
                    const std::string orig = pending[i].get<std::string>();
                    output[positions[i]] = translated[i];
                    if (localRecorder && translated[i].is_string()) {
                        const std::string &trans = translated[i].get_ref<const std::string &>();
                        if (!trans.empty() && trans != orig)
                            localRecorder(orig, trans);
                    }
                }
                if (verboseTrace) {
                    trace(id, 0, QString("Batch output items=%1 elapsed=%2ms payload=%3")
                          .arg(output.size()).arg(elapsed.elapsed()).arg(QString::fromStdString(output.dump())));
                } else {
                    trace(id, 0, QString("Batch output items=%1 elapsed=%2ms")
                          .arg(output.size()).arg(elapsed.elapsed()));
                }
            } else if (verboseTrace) {
                trace(id, 0, QString("Batch cache-only items=%1 mtool-hits=%2 elapsed=%3ms")
                      .arg(output.size()).arg(mtoolHits).arg(elapsed.elapsed()));
            }
            res.set_content(json{{"translations", output}}.dump(), "application/json; charset=utf-8");
        } catch (const json::exception &) { res.status = 400; res.set_content("Invalid request JSON", "text/plain"); }
    });
}

void TranslationServer::trace(quint64 id, int attempt, const QString &message)
{
    emit logMessage(QString("[%1] [request=%2 attempt=%3 in-flight=%4] %5")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss.zzz"))
        .arg(id).arg(attempt).arg(m_inFlight.load()).arg(message.toHtmlEscaped().replace("\n", "<br>")));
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
    const QByteArray idUtf8 = sessionId.toUtf8();
    const QByteArray tokenUtf8 = token.toUtf8();
    std::shared_ptr<TranslationSession> matched;
    for (const auto &kv : m_translationSessions) {
        const QByteArray expectedId = kv.first.toUtf8();
        const QByteArray expectedToken = kv.second->token.toUtf8();
        const bool idOk = constantTimeEquals(idUtf8, expectedId);
        const bool tokOk = constantTimeEquals(tokenUtf8, expectedToken);
        if (idOk && tokOk)
            matched = kv.second;
    }
    if (!matched || !matched->open.load())
        return nullptr;
    matched->inFlight.fetch_add(1);
    return matched;
}
