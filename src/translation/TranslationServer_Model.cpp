#include "detail/TranslationServerInternal.h"
#include "json.hpp"
#include "llm/GlossaryStore.h"
#include "llm/GlossarySeeds.h"
#include "llm/LlmApi.h"
#include "llm/ModelCapabilityTable.h"
#include "llm/BatchPromptCodec.h"
#include "llm/EndpointPolicy.h"
#include "net/BackendSlotPool.h"
#include "net/HttpTransport.h"
#include "net/ResiliencePolicy.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QScopeGuard>
#include <QUrl>

#include <algorithm>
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

QString hashHistoryTurns(const QList<QPair<QString, QString>> &history)
{
    if (history.isEmpty())
        return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    for (const auto &turn : history) {
        h.addData(turn.first.toUtf8());
        h.addData(QByteArrayView("\x1e", 1));
        h.addData(turn.second.toUtf8());
        h.addData(QByteArrayView("\x1f", 1));
    }
    return QString::fromLatin1(h.result().toHex());
}

} // namespace

void TranslationServer::updateConfig(const AppConfig &next)
{
    QStringList ring;
    for (const QString &key : next.api_key.split(',', Qt::SkipEmptyParts)) {
        const QString trimmed = key.trimmed();
        if (!trimmed.isEmpty())
            ring << trimmed;
    }
    auto snapshot = std::make_shared<const AppConfig>(next);
    {
        std::lock_guard<std::mutex> hold(m_impl->settingsLock);
        m_impl->settingsSnapshot = std::move(snapshot);
        m_impl->keyRing = std::move(ring);
        m_impl->keyCursor = 0;
    }
    if (next.enable_glossary)
        glossarystore::setPromptTerms(next.glossary_path, ts_detail::builtinPromptGlossary(next.glossary_prompt_seed));
}

AppConfig TranslationServer::getConfig() const
{
    return *getConfigSnapshot();
}

std::shared_ptr<const AppConfig> TranslationServer::getConfigSnapshot() const
{
    std::lock_guard<std::mutex> hold(m_impl->settingsLock);
    return m_impl->settingsSnapshot;
}

bool TranslationServer::isPunctuationOnly(const QString &text)
{
    return agt::llm_batch::isPunctuationOnlyText(text);
}

QJsonArray TranslationServer::buildMessages(const AppConfig &cfg, const QString &text, const QList<QPair<QString, QString>> &history,
                                            const QString &glossaryBlock, QString *system)
{
    return agt::llm_batch::buildTranslationMessages(cfg, text, history, glossaryBlock, system);
}

bool TranslationServer::parseBatch(const llm::Result &r, int batchCount, QStringList *out, bool allowLineFallback)
{
    return agt::llm_batch::parseTranslationBatch(r, batchCount, out, allowLineFallback);
}

bool TranslationServer::isLoopbackUrl(const QString &url)
{
    return agt::llm_policy::isLoopbackHostUrl(url);
}

QString TranslationServer::localModelAlias(const AppConfig &cfg)
{
    return agt::llm_policy::localModelAlias(cfg);
}

TranslationServer::EffectiveEndpoint TranslationServer::effectiveEndpoint(const AppConfig &cfg)
{
    return agt::llm_policy::effectiveEndpoint(cfg);
}

QStringList TranslationServer::snapshotKeyRing(int &startCursorOut)
{
    std::lock_guard<std::mutex> hold(m_impl->settingsLock);
    if (m_impl->keyRing.isEmpty()) {
        startCursorOut = 0;
        return {};
    }
    startCursorOut = m_impl->keyCursor % m_impl->keyRing.size();
    m_impl->keyCursor = (m_impl->keyCursor + 1) % m_impl->keyRing.size();
    return m_impl->keyRing;
}

bool TranslationServer::performTranslationBatch(const std::vector<std::string> &pendingTexts,
                                                const QString &clientIP,
                                                quint64 requestId,
                                                std::vector<std::string> &outTranslated)
{
    outTranslated.clear();
    if (pendingTexts.empty() || m_impl->haltRequested)
        return false;

    const auto cfg = getConfigSnapshot();
    const EffectiveEndpoint ep = effectiveEndpoint(*cfg);
    const bool isLoopback = ep.isBuiltInLocal || isLoopbackUrl(ep.apiAddress);
    const int batchCount = static_cast<int>(pendingTexts.size());

    // Build JSON array payload ONCE and compute allowLineFallback directly on pendingTexts (zero re-parse).
    json inputArr = json::array();
    bool allowLineFallback = (batchCount > 1);
    for (const std::string &s : pendingTexts) {
        inputArr.push_back(s);
        if (allowLineFallback && s.find('\n') != std::string::npos) {
            allowLineFallback = false;
        }
    }
    const std::string batchPayloadUtf8 = inputArr.dump();
    const QString batchQ = QString::fromStdString(batchPayloadUtf8);

    // Snapshot per-client conversation history (O(1) LRU lookup)
    QList<QPair<QString, QString>> history;
    const std::string clientKey = clientIP.toStdString();
    if (cfg->context_num > 0) {
        std::lock_guard<std::mutex> hold(m_impl->turnsLock);
        const auto it = m_impl->turnsByClient.find(clientKey);
        if (it != m_impl->turnsByClient.end()) {
            m_impl->turnLru.splice(m_impl->turnLru.begin(), m_impl->turnLru, it->second);
            it->second->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
            const Impl::Turns &turns = it->second->turns;
            history.assign(turns.begin(), turns.end());
        }
    }

    const QString glossaryBlock = cfg->enable_glossary ? glossarystore::promptTermsFor(batchQ) : QString();
    const QString historyHash = hashHistoryTurns(history);
    const QString configDiscriminator = QStringLiteral("%1|%2|%3|%4|%5")
        .arg(int(ep.format))
        .arg(cfg->hijack_from_lang)
        .arg(cfg->system_prompt)
        .arg(QString::number(cfg->temperature, 'g', 9))
        .arg(cfg->stream_enabled ? 1 : 0);
    const std::string sfKey = agt::net::FairScheduler::makeSingleflightKey(
        ep.apiAddress, ep.modelName, cfg->hijack_to_lang, glossaryBlock, batchPayloadUtf8, historyHash, configDiscriminator);

    auto recordClientTurn = [&](const std::vector<std::string> &translated, bool deduplicateBack) {
        if (cfg->context_num <= 0) {
            return;
        }
        json normalized = json::array();
        for (const std::string &v : translated) {
            normalized.push_back(v);
        }
        const QString translatedJsonQ = QString::fromStdString(normalized.dump());
        constexpr qint64 kClientTurnTtlMs = 30 * 60 * 1000;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        std::lock_guard<std::mutex> hold(m_impl->turnsLock);
        while (!m_impl->turnLru.empty() && (nowMs - m_impl->turnLru.back().lastUsedMs) > kClientTurnTtlMs) {
            m_impl->turnsByClient.erase(m_impl->turnLru.back().client.toStdString());
            m_impl->turnLru.pop_back();
        }
        auto it = m_impl->turnsByClient.find(clientKey);
        if (it == m_impl->turnsByClient.end()) {
            while (m_impl->turnLru.size() >= Impl::kMaxTurnClients) {
                m_impl->turnsByClient.erase(m_impl->turnLru.back().client.toStdString());
                m_impl->turnLru.pop_back();
            }
            m_impl->turnLru.push_front(Impl::ClientTurnEntry{clientIP, Impl::Turns{}, nowMs});
            it = m_impl->turnsByClient.emplace(clientKey, m_impl->turnLru.begin()).first;
        } else {
            m_impl->turnLru.splice(m_impl->turnLru.begin(), m_impl->turnLru, it->second);
            it->second->lastUsedMs = nowMs;
        }
        Impl::Turns &turns = it->second->turns;
        if (deduplicateBack && !turns.empty()
            && turns.back().first == batchQ && turns.back().second == translatedJsonQ) {
            return;
        }
        turns.emplace_back(batchQ, translatedJsonQ);
        while (turns.size() > size_t(cfg->context_num))
            turns.pop_front();
    };

    bool executedAsLeader = false;
    const auto sfResult = m_impl->fairScheduler.executeCoalesced(
        sfKey,
        [&]() -> agt::net::SingleflightResult {
            executedAsLeader = true;
            QString system;
            const QJsonArray messages = buildMessages(*cfg, batchQ, history, glossaryBlock, &system);
            QJsonObject body = llm::buildBody(ep.format, ep.modelName, system, messages, {}, cfg->temperature, cfg->stream_enabled);
            if (ep.format == llm::ApiFormat::Chat || ep.format == llm::ApiFormat::Responses) {
                const auto caps = llm::ModelCapabilityTable::resolve(ep.modelName);
                if (ep.isBuiltInLocal) {
                    body["top_p"] = caps.preferredTopP.value_or(0.8);
                } else if (caps.preferredTopP) {
                    body["top_p"] = *caps.preferredTopP;
                }
            }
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
            const QByteArray payloadBytes = QJsonDocument(body).toJson(QJsonDocument::Compact);
            const QUrl targetUrl = llm::endpointUrl(ep.format, ep.apiAddress, ep.modelName, cfg->stream_enabled);
            const QString epHealthKey = agt::net::EndpointHealthGuard::endpointKeyFromUrl(targetUrl);
            const QString slotKey = agt::net::BackendSlotPool::makeEndpointKey(ep.apiAddress, ep.modelName);

            // Key acquisition (request-local key ring snapshot for 401/403 switching)
            QStringList keys;
            int keyCursor = 0;
            if (ep.isBuiltInLocal) {
                std::function<QString()> provider;
                {
                    std::lock_guard<std::mutex> hold(m_impl->settingsLock);
                    provider = m_impl->localApiKeyProvider;
                }
                if (provider) {
                    const QString lk = provider().trimmed();
                    if (!lk.isEmpty()) keys.append(lk);
                }
            } else {
                keys = snapshotKeyRing(keyCursor);
            }

            if (keys.isEmpty() && !ep.allowEmptyKey) {
                emit logMessage(ts_detail::statusLine(cfg->language, "#FF3B30",
                                                      "No API key configured; enter one in Settings.",
                                                      "尚未填写 API 密钥，请在设置中填写。"));
                return {false, {}, QStringLiteral("no-api-key"), 0};
            }

            // Acquire shared backend slot with InteractiveRealtime priority (reservedInteractive >= 1)
            const int totalSlots = ep.isBuiltInLocal
                ? std::clamp(cfg->max_concurrency, 2, 16)
                : std::clamp(cfg->max_concurrency, 4, 64);
            auto slotPermit = agt::net::BackendSlotPool::globalInstance().acquire(
                slotKey, agt::net::Lane::InteractiveRealtime, totalSlots, /*reservedInteractive=*/1, &m_impl->haltRequested);
            if (!slotPermit) {
                return {false, {}, QStringLiteral("cancelled"), 0};
            }

            // Request-local BackoffEngine (zero cross-request shared state; total real-time budget <= 45s)
            agt::net::BackoffConfig bcfg;
            bcfg.baseDelayMs = 250;
            bcfg.maxDelayMs = 15000;
            bcfg.maxRetries = std::clamp(cfg->max_retries, 0, 10);
            const qint64 testBudgetMs = m_impl->testTotalBudgetMs.load(std::memory_order_acquire);
            bcfg.totalBudgetMs = (testBudgetMs > 0) ? testBudgetMs : 45000;
            agt::net::BackoffEngine backoff(bcfg);

            int keyOffset = 0;
            int attemptSeq = 0;
            const int maxKeySwitches = std::max(0, int(keys.size()) - 1);

            for (;;) {
                if (m_impl->haltRequested)
                    return {false, {}, QStringLiteral("cancelled"), 0};
                const qint64 remainBudget = backoff.remainingBudgetMs();
                if (bcfg.totalBudgetMs > 0 && remainBudget <= 0) {
                    trace(requestId, attemptSeq, "Total real-time translation budget exhausted; stopping");
                    return {false, {}, QStringLiteral("budget-exhausted"), 0};
                }
                ++attemptSeq;

                const QString activeKey = keys.isEmpty()
                    ? QString()
                    : keys.at((keyCursor + keyOffset) % keys.size());
                const bool hasMoreKeys = (keyOffset < maxKeySwitches);

                // Rule 6 strict lifetime: reuse worker-stack WorkerHttpSlot or request-stack fallback via HttpTransport
                ts_detail::WorkerHttpSlot *slot = ts_detail::currentWorkerHttpSlot();

                const int configuredAttemptMs = std::clamp(cfg->timeout_ms, 100, 25000);
                const int attemptTimeoutMs = (bcfg.totalBudgetMs > 0)
                    ? static_cast<int>(std::min<qint64>(configuredAttemptMs, std::max<qint64>(100, remainBudget)))
                    : configuredAttemptMs;

                agt::net::HttpTransport::RequestSpec reqSpec;
                reqSpec.url = targetUrl;
                reqSpec.body = payloadBytes;
                reqSpec.apiFormat = ep.format;
                reqSpec.apiKey = activeKey;
                reqSpec.timeoutMs = attemptTimeoutMs;
                reqSpec.idleGraceMs = 5000;
                reqSpec.streamSse = cfg->stream_enabled;
                reqSpec.forceNoProxy = ep.isBuiltInLocal || isLoopback;
                reqSpec.proxyConfig = cfg.get();

                ++m_impl->inFlight;
                trace(requestId, attemptSeq, "Model request started");
                struct FlightGuard { std::atomic<int> &c; ~FlightGuard() { --c; } } flight{m_impl->inFlight};

                const agt::net::HttpTransport::Response resp =
                    agt::net::HttpTransport::executeSyncPost(slot, reqSpec, &m_impl->haltRequested);

                if (resp.cancelled || m_impl->haltRequested)
                    return {false, {}, QStringLiteral("cancelled"), 0};

                bool parseOk = false;
                QStringList values;
                if (!resp.timedOut && resp.qtNetError == int(QNetworkReply::NoError)
                    && resp.httpStatus >= 200 && resp.httpStatus < 300) {
                    trace(requestId, attemptSeq, QString("HTTP %1 elapsed=%2ms").arg(resp.httpStatus).arg(resp.elapsedMs));
                    const llm::Result parsed = llm::parse(ep.format, resp.body);
                    if (!parsed.ok) {
                        trace(requestId, attemptSeq, "Failed to parse model HTTP response");
                    } else if (!parsed.message.value("content").isString()) {
                        trace(requestId, attemptSeq, "Response missing string choices[0].message.content");
                    } else {
                        trace(requestId, attemptSeq, "Model response: " + parsed.message.value("content").toString());
                        if (parseBatch(parsed, batchCount, &values, allowLineFallback)) {
                            parseOk = true;
                        } else {
                            const auto got = json::parse(parsed.text.toStdString(), nullptr, false);
                            trace(requestId, attemptSeq, QString("Batch is not a JSON array of %1 strings; received %2")
                                .arg(batchCount)
                                .arg(got.is_array() ? QString("array of %1 items").arg(got.size())
                                     : got.is_discarded() ? QString("invalid JSON") : QString(got.type_name())));
                        }
                    }
                } else if (resp.timedOut) {
                    trace(requestId, attemptSeq, QString("Idle timeout: elapsed=%1ms").arg(resp.elapsedMs));
                } else {
                    trace(requestId, attemptSeq, QString("HTTP %1 elapsed=%2ms network-error=%3")
                        .arg(resp.httpStatus).arg(resp.elapsedMs).arg(resp.errorString));
                }

                const agt::net::AttemptOutcome outcome = agt::net::classifyHttpOutcome(
                    resp.httpStatus,
                    resp.qtNetError,
                    resp.timedOut,
                    parseOk,
                    ep.isBuiltInLocal,
                    isLoopback,
                    hasMoreKeys,
                    resp.retryAfterHeader,
                    QDateTime::currentMSecsSinceEpoch(),
                    resp.cancelled,
                    false);

                if (outcome.decision == agt::net::RetryDecision::Succeed) {
                    agt::net::EndpointHealthGuard::globalInstance().recordSuccess(epHealthKey);
                    agt::net::SingleflightResult okRes;
                    okRes.ok = true;
                    okRes.httpStatus = resp.httpStatus;
                    okRes.items.reserve(static_cast<size_t>(values.size()));
                    for (const QString &v : values) {
                        okRes.items.push_back(v.toStdString());
                    }
                    // Commit leader's client turn BEFORE waking coalesced followers so same-IP
                    // followers never write duplicate history entries.
                    recordClientTurn(okRes.items, /*deduplicateBack=*/false);
                    return okRes;
                }

                if (outcome.decision == agt::net::RetryDecision::SwitchKey && hasMoreKeys) {
                    if (bcfg.totalBudgetMs > 0 && backoff.remainingBudgetMs() <= 0) {
                        trace(requestId, attemptSeq, "Total real-time budget exhausted before switching API key; stopping");
                        return {false, {}, QStringLiteral("budget-exhausted"), resp.httpStatus};
                    }
                    ++keyOffset;
                    trace(requestId, attemptSeq, "Auth rejected; switching to next configured API key");
                    continue;
                }

                if (outcome.decision == agt::net::RetryDecision::Stop) {
                    if (outcome.kind == agt::net::HttpFailureKind::PaidApiUnparseableResponse) {
                        trace(requestId, attemptSeq, "External paid API HTTP 200 unparseable; stopping with 0 retries");
                    }
                    return {false, {}, QStringLiteral("stopped"), resp.httpStatus};
                }

                // RetryBackoff path
                const bool isTransportTransient =
                    (outcome.kind == agt::net::HttpFailureKind::TransientHttp
                     || outcome.kind == agt::net::HttpFailureKind::Timeout
                     || outcome.kind == agt::net::HttpFailureKind::NetworkReset);
                if (isTransportTransient) {
                    auto &health = agt::net::EndpointHealthGuard::globalInstance();
                    health.recordTransientFailure(epHealthKey);
                    if (health.shouldShortCircuitExtraRetries(epHealthKey)) {
                        trace(requestId, attemptSeq, "Endpoint health guard short-circuited extra retries");
                        return {false, {}, QStringLiteral("health-short-circuit"), resp.httpStatus};
                    }
                }

                const qint64 delayMs = backoff.nextDelayMs(outcome.recommendedDelayMs);
                if (delayMs < 0) {
                    return {false, {}, QStringLiteral("retries-exhausted"), resp.httpStatus};
                }
                trace(requestId, attemptSeq, QString("Retrying after %1ms Full Jitter backoff").arg(delayMs));
                if (!agt::net::BackoffEngine::sleepInterruptible(delayMs, m_impl->haltRequested)) {
                    return {false, {}, QStringLiteral("cancelled"), 0};
                }
            }
        },
        &m_impl->haltRequested);

    if (!sfResult.ok || sfResult.items.size() != pendingTexts.size())
        return false;

    outTranslated = sfResult.items;

    // Leader already committed its turn before waking followers; followers from the same client
    // deduplicate against turns.back(), while followers from a distinct client still record once.
    if (!executedAsLeader) {
        recordClientTurn(outTranslated, /*deduplicateBack=*/true);
    }

    return true;
}

void TranslationServer::clearAllContexts()
{
    {
        std::lock_guard<std::mutex> hold(m_impl->turnsLock);
        m_impl->turnsByClient.clear();
        m_impl->turnLru.clear();
    }
    emit logMessage("<b>" + (getConfigSnapshot()->language == 0 ? QString("History for every client has been reset.") : QStringLiteral("已清空所有客户端的对话历史。")) + "</b>");
}
