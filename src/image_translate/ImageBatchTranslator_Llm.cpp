#include "image_translate/ImageBatchTranslator.h"
#include "detail/ImageBatchTranslatorInternal.h"

#include "llm/GlossaryStore.h"
#include "llm/LlmApi.h"
#include "llm/ModelCapabilityTable.h"
#include "llm/BatchPromptCodec.h"
#include "llm/EndpointPolicy.h"
#include "net/BackendSlotPool.h"
#include "net/HttpTransport.h"
#include "net/ResiliencePolicy.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <algorithm>
#include <memory>

namespace imgtr {

using namespace batch_detail;

namespace {

QString translationConfigFingerprint(const AppConfig &cfg)
{
    const auto ep = agt::llm_policy::effectiveEndpoint(cfg);
    return ep.apiAddress + QLatin1Char('\0')
           + ep.modelName + QLatin1Char('\0')
           + QString::number(int(ep.format)) + QLatin1Char('\0')
           + cfg.hijack_from_lang + QLatin1Char('\0')
           + cfg.hijack_to_lang + QLatin1Char('\0')
           + cfg.system_prompt + QLatin1Char('\0')
           + (cfg.enable_glossary ? QLatin1Char('1') : QLatin1Char('0'));
}

bool requestLlmBatchSync(const QStringList &batch,
                         const AppConfig &cfg,
                         const QStringList &apiKeys,
                         int keyCursor,
                         const std::atomic<bool> &cancelFlag,
                         const std::function<bool()> &shouldStop,
                         const std::function<void(int)> &sleepFn,
                         QStringList &outTranslations,
                         QString *errorOut,
                         agt::net::WorkerHttpSlot *sharedSlot = nullptr)
{
    const auto ep = agt::llm_policy::effectiveEndpoint(cfg);
    const bool isLoopback = ep.isBuiltInLocal || agt::net::HttpTransport::isLoopbackUrl(ep.apiAddress);
    if (apiKeys.isEmpty() && !ep.allowEmptyKey) {
        if (errorOut) *errorOut = QStringLiteral("No API key configured");
        return false;
    }

    Json inputArr = Json::array();
    for (const QString &s : batch) {
        inputArr.push_back(toUtf8Std(s));
    }
    const QString batchPayload = fromUtf8Std(inputArr.dump());

    QString system;
    const QString glossaryBlock = cfg.enable_glossary ? glossarystore::promptTermsFor(batchPayload) : QString();
    const QJsonArray messages = agt::llm_batch::buildTranslationMessages(cfg, batchPayload, {}, glossaryBlock, &system);
    QJsonObject body = llm::buildBody(ep.format, ep.modelName, system, messages, {}, cfg.temperature, cfg.stream_enabled);
    if (ep.format == llm::ApiFormat::Chat || ep.format == llm::ApiFormat::Responses) {
        const auto caps = llm::ModelCapabilityTable::resolve(ep.modelName);
        if (ep.isBuiltInLocal) {
            body[QStringLiteral("top_p")] = caps.preferredTopP.value_or(0.8);
        } else if (caps.preferredTopP) {
            body[QStringLiteral("top_p")] = *caps.preferredTopP;
        }
    }
    const QByteArray bodyBytes = QJsonDocument(body).toJson(QJsonDocument::Compact);

    const QUrl targetUrl = llm::endpointUrl(ep.format, ep.apiAddress, ep.modelName, cfg.stream_enabled);
    const QString epHealthKey = agt::net::EndpointHealthGuard::endpointKeyFromUrl(targetUrl);
    const QString slotKey = agt::net::BackendSlotPool::makeEndpointKey(ep.apiAddress, ep.modelName);

    const int totalSlots = ep.isBuiltInLocal
        ? std::clamp(cfg.max_concurrency, 2, 16)
        : std::clamp(cfg.max_concurrency, 2, 32);
    auto slotPermit = agt::net::BackendSlotPool::globalInstance().acquire(
        slotKey, agt::net::Lane::BatchOffline, totalSlots, /*reservedInteractive=*/1,
        &cancelFlag, shouldStop);
    if (!slotPermit) {
        if (errorOut) *errorOut = QStringLiteral("Cancelled");
        return false;
    }

    const int maxRetries = std::clamp(cfg.max_retries, 0, 8);
    const int timeoutMs = std::clamp(cfg.timeout_ms, 1000, 120000);
    agt::net::BackoffConfig bcfg;
    bcfg.baseDelayMs = 400;
    bcfg.maxDelayMs = 30000;
    bcfg.maxRetries = maxRetries;
    bcfg.totalBudgetMs = static_cast<qint64>(timeoutMs) * static_cast<qint64>(maxRetries + 1) + 30000;
    agt::net::BackoffEngine backoff(bcfg);

    int keyOffset = 0;
    const int maxKeySwitches = std::max(0, int(apiKeys.size()) - 1);
    QString lastErr;
    agt::net::WorkerHttpSlot localSlot;
    agt::net::WorkerHttpSlot *activeSlot = sharedSlot ? sharedSlot : &localSlot;

    for (;;) {
        if (cancelFlag.load() || (shouldStop && shouldStop())) {
            if (errorOut) *errorOut = QStringLiteral("Cancelled");
            return false;
        }
        const qint64 remainBudget = backoff.remainingBudgetMs();
        if (bcfg.totalBudgetMs > 0 && remainBudget <= 0) {
            lastErr = QStringLiteral("Request budget exhausted");
            break;
        }

        const QString activeKey = apiKeys.isEmpty()
            ? QString()
            : apiKeys.at((keyCursor + keyOffset) % apiKeys.size());
        const bool hasMoreKeys = (keyOffset < maxKeySwitches);

        agt::net::HttpTransport::RequestSpec spec;
        spec.url = targetUrl;
        spec.body = bodyBytes;
        spec.apiFormat = ep.format;
        spec.apiKey = activeKey;
        spec.timeoutMs = (bcfg.totalBudgetMs > 0)
            ? static_cast<int>(std::min<qint64>(timeoutMs, std::max<qint64>(100, remainBudget)))
            : timeoutMs;
        spec.idleGraceMs = 2000;
        spec.streamSse = cfg.stream_enabled;
        spec.forceNoProxy = ep.isBuiltInLocal || isLoopback;
        spec.proxyConfig = &cfg;

        const agt::net::HttpTransport::Response resp =
            agt::net::HttpTransport::executeSyncPost(activeSlot, spec, &cancelFlag, shouldStop);

        if (resp.cancelled || cancelFlag.load() || (shouldStop && shouldStop())) {
            if (errorOut) *errorOut = QStringLiteral("Cancelled");
            return false;
        }

        bool parseOk = false;
        if (!resp.timedOut && resp.qtNetError == int(QNetworkReply::NoError)
            && resp.httpStatus >= 200 && resp.httpStatus < 300) {
            const llm::Result parsed = llm::parse(ep.format, resp.body);
            if (parsed.ok && agt::llm_batch::parseTranslationBatch(parsed, int(batch.size()), &outTranslations)) {
                parseOk = true;
            } else {
                lastErr = QStringLiteral("Invalid batch JSON response");
            }
        } else {
            lastErr = resp.timedOut
                ? QStringLiteral("Request timed out")
                : QStringLiteral("HTTP %1: %2").arg(resp.httpStatus).arg(resp.errorString);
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
            return true;
        }
        if (outcome.decision == agt::net::RetryDecision::SwitchKey && hasMoreKeys) {
            if (bcfg.totalBudgetMs > 0 && backoff.remainingBudgetMs() <= 0) {
                lastErr = QStringLiteral("Request budget exhausted");
                break;
            }
            ++keyOffset;
            continue;
        }
        if (outcome.decision == agt::net::RetryDecision::Stop) {
            break;
        }

        const bool isTransportTransient =
            (outcome.kind == agt::net::HttpFailureKind::TransientHttp
             || outcome.kind == agt::net::HttpFailureKind::Timeout
             || outcome.kind == agt::net::HttpFailureKind::NetworkReset);
        if (isTransportTransient) {
            auto &health = agt::net::EndpointHealthGuard::globalInstance();
            health.recordTransientFailure(epHealthKey);
            if (health.shouldShortCircuitExtraRetries(epHealthKey)) {
                break;
            }
        }

        const qint64 delayMs = backoff.nextDelayMs(outcome.recommendedDelayMs);
        if (delayMs < 0) {
            break;
        }
        if (sleepFn) {
            sleepFn(static_cast<int>(std::min<qint64>(delayMs, 60000)));
        }
    }

    if (errorOut) *errorOut = lastErr;
    return false;
}

} // namespace

void ImageBatchTranslator::refreshTranslationCacheIfConfigChanged(const AppConfig &cfg)
{
    const QString fp = translationConfigFingerprint(cfg);
    std::lock_guard<std::mutex> lk(m_stateMutex);
    if (m_textCacheFingerprint != fp) {
        m_textCache.clear();
        m_textCacheFingerprint = fp;
    }
}

bool ImageBatchTranslator::translateTextsBatch(const QStringList &uniqueTexts,
                                               const AppConfig &cfg,
                                               const std::shared_ptr<const MToolDictionary> &preDict,
                                               std::unordered_map<std::string, std::string> &outMap,
                                               const std::atomic<bool> &cancelFlag,
                                               QString *errorOut,
                                               agt::net::WorkerHttpSlot *sharedSlot)
{
    outMap.clear();
    if (uniqueTexts.isEmpty())
        return true;

    QStringList uncached;
    for (const QString &src : uniqueTexts) {
        const std::string key = toUtf8Std(src);
        if (preDict) {
            std::string hit;
            if (preDict->lookupUtf8(key, hit) && !hit.empty()) {
                outMap[key] = std::move(hit);
                continue;
            }
        }
        {
            std::lock_guard<std::mutex> lk(m_stateMutex);
            const auto it = m_textCache.find(key);
            if (it != m_textCache.end() && !it->second.empty()) {
                outMap[key] = it->second;
                continue;
            }
        }
        uncached.append(src);
    }

    if (uncached.isEmpty())
        return true;

    auto snapshotKeys = [this, &cfg](int &cursorOut) -> QStringList {
        std::lock_guard<std::mutex> lk(m_keyMutex);
        if (m_keyRingSource != cfg.api_key) {
            m_keyRing.clear();
            m_keyCursor = 0;
            m_keyRingSource = cfg.api_key;
            for (const QString &part : cfg.api_key.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                const QString trimmed = part.trimmed();
                if (!trimmed.isEmpty())
                    m_keyRing.append(trimmed);
            }
        }
        if (m_keyRing.isEmpty()) {
            cursorOut = 0;
            return {};
        }
        cursorOut = m_keyCursor % m_keyRing.size();
        ++m_keyCursor;
        return m_keyRing;
    };

    auto shouldStop = [&cancelFlag]() -> bool {
        return cancelFlag.load();
    };
    auto sleepFn = [this, &cancelFlag](int ms) {
        if (ms <= 0)
            return;
        std::unique_lock<std::mutex> lk(m_sleepMutex);
        m_sleepCv.wait_for(lk, std::chrono::milliseconds(ms), [&cancelFlag]() {
            return cancelFlag.load();
        });
    };

    const int batchSize = std::clamp(cfg.max_batch_lines, 1, 50);
    const auto ep = agt::llm_policy::effectiveEndpoint(cfg);

    auto takeLocalKey = [this]() -> QString {
        std::function<QString()> provider;
        {
            std::lock_guard<std::mutex> lk(m_keyMutex);
            provider = m_localApiKeyProvider;
        }
        return provider ? provider().trimmed() : QString();
    };

    for (int i = 0; i < uncached.size(); i += batchSize) {
        if (cancelFlag.load() || shouldStop()) {
            if (errorOut) *errorOut = QStringLiteral("Cancelled");
            return false;
        }
        const QStringList sub = uncached.mid(i, std::min(batchSize, int(uncached.size()) - i));
        QStringList translated;
        QStringList keys;
        int cursor = 0;
        if (ep.isBuiltInLocal) {
            const QString lk = takeLocalKey();
            if (!lk.isEmpty()) keys.append(lk);
        } else {
            keys = snapshotKeys(cursor);
        }
        if (!requestLlmBatchSync(sub, cfg, keys, cursor, cancelFlag, shouldStop, sleepFn, translated, errorOut, sharedSlot))
            return false;
        if (translated.size() != sub.size()) {
            if (errorOut) *errorOut = QStringLiteral("Translation batch count mismatch");
            return false;
        }

        std::lock_guard<std::mutex> lk(m_stateMutex);
        for (int j = 0; j < sub.size(); ++j) {
            const std::string k = toUtf8Std(sub[j]);
            const std::string v = toUtf8Std(translated[j]);
            outMap[k] = v;
            if (!v.empty())
                m_textCache[k] = v;
        }
    }
    return true;
}

} // namespace imgtr
