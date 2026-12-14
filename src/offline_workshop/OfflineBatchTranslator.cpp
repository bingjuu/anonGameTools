#include "offline_workshop/OfflineBatchTranslator.h"

#include "foundation/SafeFs.h"
#include "llm/GlossaryStore.h"
#include "llm/LlmApi.h"
#include "llm/BatchPromptCodec.h"
#include "llm/EndpointPolicy.h"
#include "json.hpp"
#include "net/BackendSlotPool.h"
#include "net/HttpTransport.h"
#include "net/ResiliencePolicy.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMetaObject>
#include <QNetworkReply>
#include <QStandardPaths>
#include <QThread>

#include <algorithm>
#include <chrono>

namespace workshop {
namespace {

using Json = nlohmann::json;

std::string toUtf8Std(const QString &s)
{
    const QByteArray ba = s.toUtf8();
    return std::string(ba.constData(), size_t(ba.size()));
}

QString fromUtf8Std(const std::string &s)
{
    return QString::fromUtf8(s.data(), int(s.size()));
}

} // namespace

OfflineBatchTranslator::OfflineBatchTranslator(QObject *parent)
    : QObject(parent)
{
}

OfflineBatchTranslator::~OfflineBatchTranslator()
{
    cancel();
}

void OfflineBatchTranslator::setLocalModelApiKeyProvider(std::function<QString()> provider)
{
    std::lock_guard<std::mutex> lk(m_keyMutex);
    m_localApiKeyProvider = std::move(provider);
}

QString OfflineBatchTranslator::progressFilePath() const
{
    return m_progressPath;
}

int OfflineBatchTranslator::failedCount() const
{
    std::lock_guard<std::mutex> lk(m_stateMutex);
    return int(m_failedItems.size());
}

QStringList OfflineBatchTranslator::failedTexts() const
{
    std::lock_guard<std::mutex> lk(m_stateMutex);
    return m_failedItems;
}

QString OfflineBatchTranslator::lookupTranslation(const QString &source) const
{
    const std::string key = toUtf8Std(source);
    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        const auto it = m_translations.find(key);
        if (it != m_translations.end()) {
            return fromUtf8Std(it->second);
        }
    }
    if (m_preDict) {
        QString hit;
        if (m_preDict->lookup(source, hit)) return hit;
    }
    return {};
}

void OfflineBatchTranslator::loadProgressNdjson(const QString &ndjsonPath)
{
    QFile f(ndjsonPath);
    if (!f.open(QIODevice::ReadOnly)) return;
    std::lock_guard<std::mutex> lk(m_stateMutex);
    while (!f.atEnd()) {
        const QByteArray line = f.readLine().trimmed();
        if (line.isEmpty()) continue;
        const auto obj = Json::parse(line.constData(), line.constData() + line.size(), nullptr, false);
        if (obj.is_discarded() || !obj.is_object()) continue;
        const auto kit = obj.find("k");
        const auto vit = obj.find("v");
        if (kit != obj.end() && vit != obj.end() && kit->is_string() && vit->is_string()) {
            const std::string &k = kit->get_ref<const std::string &>();
            const std::string &v = vit->get_ref<const std::string &>();
            if (!k.empty() && !v.empty()) {
                m_translations[k] = v;
            }
        }
    }
}

bool OfflineBatchTranslator::appendBatchToNdjsonLocked(const QVector<QPair<QString, QString>> &pairs)
{
    if (m_progressPath.isEmpty() || pairs.isEmpty()) return true;
    const QFileInfo fi(m_progressPath);
    if (!QDir().mkpath(fi.absolutePath())) return false;

    bool needsLeadingNewline = false;
    if (fi.exists() && fi.size() > 0) {
        QFile check(m_progressPath);
        if (check.open(QIODevice::ReadOnly) && check.seek(check.size() - 1)) {
            char lastCh = '\n';
            if (check.read(&lastCh, 1) == 1 && lastCh != '\n') {
                needsLeadingNewline = true;
            }
        }
    }

    QFile f(m_progressPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) return false;
    QByteArray chunk;
    chunk.reserve(pairs.size() * 96 + (needsLeadingNewline ? 1 : 0));
    if (needsLeadingNewline) chunk.append('\n');
    for (const auto &p : pairs) {
        Json lineObj = {{"k", toUtf8Std(p.first)}, {"v", toUtf8Std(p.second)}};
        const std::string dumped = lineObj.dump();
        chunk.append(dumped.data(), int(dumped.size()));
        chunk.append('\n');
    }
    const bool ok = (f.write(chunk) == chunk.size()) && f.flush();
    f.close();
    return ok;
}

void OfflineBatchTranslator::start(const QString &gameDir,
                                   const QStringList &uniqueTexts,
                                   const AppConfig &cfg,
                                   std::shared_ptr<const MToolDictionary> preDict,
                                   const QString &progressDirOverride)
{
    stopWorkers();

    m_gameDir = gameDir;
    m_uniqueTexts = uniqueTexts;
    m_cfg = cfg;
    m_preDict = std::move(preDict);

    const QString baseDir = progressDirOverride.isEmpty()
        ? (QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/offline_workshop"))
        : progressDirOverride;
    m_progressPath = QDir(baseDir).filePath(MToolTranslationStore::gameDirHash(gameDir) + QStringLiteral(".progress.ndjson"));

    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        m_translations.clear();
        m_failedItems.clear();
    }
    {
        std::lock_guard<std::mutex> lk(m_keyMutex);
        m_keyRing.clear();
        for (const QString &part : cfg.api_key.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            const QString trimmed = part.trimmed();
            if (!trimmed.isEmpty()) m_keyRing.append(trimmed);
        }
        m_keyCursor = 0;
    }

    // Load O(1) NDJSON checkpoint from previous runs
    loadProgressNdjson(m_progressPath);

    QStringList pendingItems;
    int preMatched = 0;
    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        for (const QString &src : uniqueTexts) {
            const std::string key = toUtf8Std(src);
            if (m_preDict) {
                std::string hit;
                if (m_preDict->lookupUtf8(key, hit) && !hit.empty()) {
                    m_translations[key] = std::move(hit);
                    ++preMatched;
                    continue;
                }
            }
            if (m_translations.find(key) != m_translations.end()) {
                ++preMatched;
                continue;
            }
            pendingItems.append(src);
        }
    }

    m_cancelRequested.store(false);
    m_pauseRequested.store(false);
    m_paused.store(false);
    m_totalCount.store(int(uniqueTexts.size()));
    m_preMatchedCount.store(preMatched);
    m_doneCount.store(preMatched);
    m_newlyTranslated.store(0);
    m_startMs.store(QDateTime::currentMSecsSinceEpoch());

    if (pendingItems.isEmpty()) {
        m_running.store(false);
        emitProgressNow();
        QMetaObject::invokeMethod(this, [this]() {
            emit finished(true, QString());
        }, Qt::QueuedConnection);
        return;
    }

    launchWorkerPool(pendingItems);
}

void OfflineBatchTranslator::pause()
{
    if (!m_running.load()) return;
    {
        std::lock_guard<std::mutex> lk(m_sleepMutex);
        m_pauseRequested.store(true);
    }
    m_sleepCv.notify_all();
    stopWorkers();
    bool hasUnfinished = false;
    {
        std::lock_guard<std::mutex> lk(m_queueMutex);
        hasUnfinished = (m_nextBatchIdx < m_batches.size());
    }
    m_paused.store(hasUnfinished);
}

void OfflineBatchTranslator::retryFailed()
{
    if (m_running.load()) return;
    stopWorkers();
    QStringList retryItems;
    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        retryItems = m_failedItems;
        m_failedItems.clear();
    }
    if (retryItems.isEmpty()) return;
    m_cancelRequested.store(false);
    m_pauseRequested.store(false);
    m_paused.store(false);
    m_newlyTranslated.store(0);
    m_startMs.store(QDateTime::currentMSecsSinceEpoch());
    launchWorkerPool(retryItems);
}

void OfflineBatchTranslator::cancel()
{
    {
        std::lock_guard<std::mutex> lk(m_sleepMutex);
        m_cancelRequested.store(true);
    }
    m_sleepCv.notify_all();
    stopWorkers();
    m_paused.store(false);
}

void OfflineBatchTranslator::stopWorkers()
{
    {
        std::lock_guard<std::mutex> lk(m_sleepMutex);
    }
    m_sleepCv.notify_all();
    for (QThread *th : m_workers) {
        if (th) {
            th->wait();
            delete th;
        }
    }
    m_workers.clear();
    m_running.store(false);
}

QStringList OfflineBatchTranslator::snapshotKeyRing(int &startCursorOut)
{
    std::lock_guard<std::mutex> lk(m_keyMutex);
    if (m_keyRing.isEmpty()) {
        startCursorOut = 0;
        return {};
    }
    startCursorOut = m_keyCursor % m_keyRing.size();
    ++m_keyCursor;
    return m_keyRing;
}

void OfflineBatchTranslator::sleepInterruptibleMs(int ms)
{
    if (ms <= 0) return;
    std::unique_lock<std::mutex> lk(m_sleepMutex);
    m_sleepCv.wait_for(lk, std::chrono::milliseconds(ms), [this]() {
        return m_cancelRequested.load() || m_pauseRequested.load();
    });
}

void OfflineBatchTranslator::emitProgressNow()
{
    const int done = m_doneCount.load();
    const int total = m_totalCount.load();
    const int preMatched = m_preMatchedCount.load();
    const int failed = failedCount();
    const qint64 elapsedMs = std::max<qint64>(1, QDateTime::currentMSecsSinceEpoch() - m_startMs.load());
    const double rate = double(m_newlyTranslated.load()) * 1000.0 / double(elapsedMs);
    QMetaObject::invokeMethod(this, [this, done, total, preMatched, failed, rate]() {
        emit progressChanged(done, total, preMatched, failed, rate);
    }, Qt::QueuedConnection);
}

bool OfflineBatchTranslator::requestBatchFromLlm(const QStringList &batch,
                                                 const AppConfig &cfg,
                                                 QStringList &outTranslations,
                                                 QString *errorOut,
                                                 int maxRetriesOverride)
{
    const auto ep = agt::llm_policy::effectiveEndpoint(cfg);
    const bool isLoopback = ep.isBuiltInLocal || agt::net::HttpTransport::isLoopbackUrl(ep.apiAddress);

    QStringList keys;
    int keyCursor = 0;
    if (ep.isBuiltInLocal) {
        std::function<QString()> provider;
        {
            std::lock_guard<std::mutex> lk(m_keyMutex);
            provider = m_localApiKeyProvider;
        }
        if (provider) {
            const QString lk = provider().trimmed();
            if (!lk.isEmpty()) keys.append(lk);
        }
    } else {
        keys = snapshotKeyRing(keyCursor);
    }
    if (keys.isEmpty() && !ep.allowEmptyKey) {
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
    if ((ep.format == llm::ApiFormat::Chat || ep.format == llm::ApiFormat::Responses)
        && (ep.isBuiltInLocal || ep.modelName.contains(QStringLiteral("galtransl"), Qt::CaseInsensitive)
            || ep.modelName.contains(QStringLiteral("sakura"), Qt::CaseInsensitive))) {
        body[QStringLiteral("top_p")] = 0.8;
    }
    const QByteArray bodyBytes = QJsonDocument(body).toJson(QJsonDocument::Compact);

    const QUrl targetUrl = llm::endpointUrl(ep.format, ep.apiAddress, ep.modelName, cfg.stream_enabled);
    const QString epHealthKey = agt::net::EndpointHealthGuard::endpointKeyFromUrl(targetUrl);
    const QString slotKey = agt::net::BackendSlotPool::makeEndpointKey(ep.apiAddress, ep.modelName);

    const auto stopPred = [this]() -> bool {
        return m_cancelRequested.load(std::memory_order_acquire)
            || m_pauseRequested.load(std::memory_order_acquire);
    };

    // Coordinate shared backend permits (reserving at least 1 interactive slot on shared/local backends)
    const int totalSlots = ep.isBuiltInLocal
        ? std::clamp(cfg.max_concurrency, 2, 16)
        : std::clamp(cfg.max_concurrency, 2, 32);
    auto slotPermit = agt::net::BackendSlotPool::globalInstance().acquire(
        slotKey, agt::net::Lane::BatchOffline, totalSlots, /*reservedInteractive=*/1,
        &m_cancelRequested, stopPred);
    if (!slotPermit) {
        if (errorOut) *errorOut = QStringLiteral("Cancelled");
        return false;
    }

    const int maxRetries = (maxRetriesOverride >= 0) ? maxRetriesOverride : std::clamp(cfg.max_retries, 0, 8);
    const int timeoutMs = std::clamp(cfg.timeout_ms, 1000, 120000);

    agt::net::BackoffConfig bcfg;
    bcfg.baseDelayMs = 500;
    bcfg.maxDelayMs = 30000;
    bcfg.maxRetries = maxRetries;
    bcfg.totalBudgetMs = static_cast<qint64>(timeoutMs) * static_cast<qint64>(maxRetries + 1) + 30000;
    agt::net::BackoffEngine backoff(bcfg);

    int keyOffset = 0;
    const int maxKeySwitches = std::max(0, int(keys.size()) - 1);
    QString lastErr;

    // Strict Rule 6: worker-scoped HttpTransport slot (honors configured AppConfig proxy
    // for remote endpoints; forces NoProxy only on loopback).
    agt::net::WorkerHttpSlot httpSlot;

    for (;;) {
        if (stopPred()) {
            if (errorOut) *errorOut = QStringLiteral("Cancelled");
            return false;
        }
        const qint64 remainBudget = backoff.remainingBudgetMs();
        if (bcfg.totalBudgetMs > 0 && remainBudget <= 0) {
            lastErr = QStringLiteral("Request budget exhausted");
            break;
        }

        const QString activeKey = keys.isEmpty()
            ? QString()
            : keys.at((keyCursor + keyOffset) % keys.size());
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
            agt::net::HttpTransport::executeSyncPost(&httpSlot, spec, &m_cancelRequested, stopPred);

        if (resp.cancelled || stopPred()) {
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
        sleepInterruptibleMs(static_cast<int>(std::min<qint64>(delayMs, 60000)));
    }

    if (errorOut) *errorOut = lastErr;
    return false;
}

void OfflineBatchTranslator::launchWorkerPool(const QStringList &pendingItems)
{
    const int batchSize = std::clamp(m_cfg.max_batch_lines, 1, 50);
    const int maxConc = std::clamp(m_cfg.max_concurrency, 1, 32);

    {
        std::lock_guard<std::mutex> lk(m_queueMutex);
        m_batches.clear();
        m_nextBatchIdx = 0;
        for (int i = 0; i < pendingItems.size(); i += batchSize) {
            m_batches.push_back(pendingItems.mid(i, std::min(batchSize, int(pendingItems.size()) - i)));
        }
    }

    const int workerCount = std::min<int>(maxConc, int(m_batches.size()));
    m_running.store(true);
    m_activeWorkers.store(workerCount);
    emitProgressNow();

    m_workers.reserve(size_t(workerCount));
    for (int w = 0; w < workerCount; ++w) {
        QThread *th = QThread::create([this]() {
            while (!m_cancelRequested.load() && !m_pauseRequested.load()) {
                QStringList batch;
                {
                    std::lock_guard<std::mutex> lk(m_queueMutex);
                    if (m_nextBatchIdx >= m_batches.size()) break;
                    batch = m_batches[m_nextBatchIdx++];
                }

                QStringList translated;
                QString err;
                const bool ok = requestBatchFromLlm(batch, m_cfg, translated, &err);
                if (m_cancelRequested.load() || m_pauseRequested.load()) break;

                if (ok && translated.size() == batch.size()) {
                    QVector<QPair<QString, QString>> completedPairs;
                    completedPairs.reserve(batch.size());

                    bool interruptedMidBatch = false;
                    for (int i = 0; i < batch.size(); ++i) {
                        if (m_cancelRequested.load() || m_pauseRequested.load()) {
                            interruptedMidBatch = true;
                            break;
                        }
                        QString finalTr = translated[i];
                        if (!ControlTokenGuard::tokensPreserved(batch[i], finalTr)) {
                            // 1-shot single-item retry on corrupted control tokens (maxRetriesOverride=0 prevents nested retry amplification)
                            QStringList singleRetry;
                            QString retryErr;
                            const bool retryOk = requestBatchFromLlm({batch[i]}, m_cfg, singleRetry, &retryErr, 0);
                            if (m_cancelRequested.load() || m_pauseRequested.load()) {
                                interruptedMidBatch = true;
                                break;
                            }
                            if (retryOk
                                && singleRetry.size() == 1
                                && ControlTokenGuard::tokensPreserved(batch[i], singleRetry[0])) {
                                finalTr = singleRetry[0];
                            } else {
                                if (singleRetry.size() == 1 && !singleRetry[0].isEmpty()) {
                                    finalTr = singleRetry[0];
                                }
                                const QString warn = QStringLiteral("Control token mismatch preserved with warning: %1").arg(batch[i].left(60));
                                QMetaObject::invokeMethod(this, [this, warn]() {
                                    emit warningAdded(warn);
                                }, Qt::QueuedConnection);
                            }
                        }
                        completedPairs.push_back({batch[i], finalTr});
                    }
                    if (interruptedMidBatch) break;

                    {
                        std::lock_guard<std::mutex> lk(m_stateMutex);
                        for (const auto &p : completedPairs) {
                            m_translations[toUtf8Std(p.first)] = toUtf8Std(p.second);
                        }
                    }
                    {
                        std::lock_guard<std::mutex> lk(m_ndjsonMutex);
                        appendBatchToNdjsonLocked(completedPairs);
                    }
                    m_doneCount.fetch_add(int(completedPairs.size()));
                    m_newlyTranslated.fetch_add(int(completedPairs.size()));
                    emitProgressNow();
                } else {
                    {
                        std::lock_guard<std::mutex> lk(m_stateMutex);
                        for (const QString &item : batch) m_failedItems.append(item);
                    }
                    const QString warn = QStringLiteral("Batch failed (%1 item(s)): %2").arg(batch.size()).arg(err);
                    QMetaObject::invokeMethod(this, [this, warn]() {
                        emit warningAdded(warn);
                    }, Qt::QueuedConnection);
                    emitProgressNow();
                }
            }

            if (m_activeWorkers.fetch_sub(1) == 1) {
                const bool cancelled = m_cancelRequested.load();
                const bool paused = m_pauseRequested.load();
                m_running.store(false);
                if (paused) m_paused.store(true);
                const int failed = failedCount();
                const bool success = !cancelled && !paused && failed == 0;
                const QString finErr = cancelled ? QStringLiteral("Cancelled")
                    : paused ? QStringLiteral("Paused")
                    : (failed > 0 ? QStringLiteral("%1 item(s) failed").arg(failed) : QString());
                QMetaObject::invokeMethod(this, [this, success, finErr]() {
                    emit finished(success, finErr);
                }, Qt::QueuedConnection);
            }
        });
        m_workers.push_back(th);
        th->start();
    }
}

std::shared_ptr<MToolDictionary> OfflineBatchTranslator::buildMergedDictionary() const
{
    auto dict = std::make_shared<MToolDictionary>();
    if (m_preDict) {
        dict->reserve(m_preDict->size() + 64);
        m_preDict->forEachEntry([&](const std::string &k, const std::string &v) {
            dict->insertOrUpdate(k, v);
        });
    }
    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        for (const auto &kv : m_translations) {
            if (!kv.first.empty() && !kv.second.empty()) {
                dict->insertOrUpdate(kv.first, kv.second);
            }
        }
    }
    return dict;
}

bool OfflineBatchTranslator::exportManualTransJson(const QString &destPath,
                                                   QString *errorOut,
                                                   int *countOut) const
{
    const auto merged = buildMergedDictionary();
    if (!merged) {
        if (errorOut) *errorOut = QStringLiteral("No dictionary data available");
        return false;
    }

    Json root = Json::object();
    int count = 0;
    merged->forEachEntry([&](const std::string &k, const std::string &v) {
        if (!k.empty() && !v.empty()) {
            root[k] = v;
            ++count;
        }
    });

    const QFileInfo fi(destPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create export directory");
        return false;
    }
    const std::string dumped = root.dump(2);
    if (!agt::fs::writeAtomic(destPath, QByteArray(dumped.data(), qsizetype(dumped.size())), errorOut)) {
        return false;
    }
    if (countOut) *countOut = count;
    return true;
}

} // namespace workshop
