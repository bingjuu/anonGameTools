#include "image_translate/ImageBatchTranslator.h"
#include "detail/ImageBatchTranslatorInternal.h"

#include "image_translate/ImageTextRenderer.h"
#include "net/HttpTransport.h"

#include <QDir>
#include <QFile>
#include <QMetaObject>
#include <QScopeGuard>
#include <QSet>
#include <QThread>

namespace imgtr {

using namespace batch_detail;

ImageBatchTranslator::ImageBatchTranslator(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<imgtr::ImageJobStatus>("imgtr::ImageJobStatus");
}

ImageBatchTranslator::~ImageBatchTranslator()
{
    cancel();
}

QString ImageBatchTranslator::ndjsonPath(const QString &gameDir, const QString &progressDirOverride)
{
    return QDir(resolveBaseDir(progressDirOverride))
        .filePath(MToolTranslationStore::gameDirHash(gameDir) + QStringLiteral(".img.ndjson"));
}

QString ImageBatchTranslator::stagedDirPath(const QString &gameDir, const QString &progressDirOverride)
{
    return QDir(resolveBaseDir(progressDirOverride))
        .filePath(MToolTranslationStore::gameDirHash(gameDir) + QStringLiteral("_staged"));
}

QString ImageBatchTranslator::progressFilePath() const
{
    std::lock_guard<std::mutex> lk(m_stateMutex);
    return m_ndjsonPath;
}

void ImageBatchTranslator::setPreDictionary(std::shared_ptr<const MToolDictionary> preDict)
{
    std::lock_guard<std::mutex> lk(m_stateMutex);
    m_preDict = std::move(preDict);
}

void ImageBatchTranslator::loadCheckpointOnly(const QString &gameDir, const QString &progressDirOverride)
{
    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        m_gameDir = gameDir;
        m_progressDirOverride = progressDirOverride;
        m_ndjsonPath = ndjsonPath(gameDir, progressDirOverride);
        m_stagedDir = stagedDirPath(gameDir, progressDirOverride);
        m_records.clear();
    }
    loadCheckpointNdjson(m_ndjsonPath);
}

ImageJobRecord ImageBatchTranslator::recordFor(const QString &relPath) const
{
    m_recordForLookups.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(m_stateMutex);
    const auto it = m_records.find(toUtf8Std(relPath));
    if (it != m_records.end())
        return it->second;
    return {};
}

ImageScanResult ImageBatchTranslator::lastScanResult() const
{
    std::lock_guard<std::mutex> lk(m_stateMutex);
    return m_lastScan;
}

void ImageBatchTranslator::startScan(const engine::EngineProfile &profile, const QString &customDirOverride)
{
    stopScanWorker();
    m_scanCancelRequested.store(false);
    m_scanning.store(true);

    QThread *t = QThread::create([this, profile, customDirOverride]() {
        const ImageScanResult res = GameImageScanner::scan(profile, customDirOverride, m_scanCancelRequested);
        {
            std::lock_guard<std::mutex> lk(m_stateMutex);
            m_lastScan = res;
        }
        m_scanning.store(false);
        const bool ok = !res.cancelled;
        const QString err = res.cancelled ? QStringLiteral("Scan cancelled") : QString();
        QMetaObject::invokeMethod(this, [this, ok, err]() {
            emit scanFinished(ok, err);
        }, Qt::QueuedConnection);
    });
    {
        std::lock_guard<std::mutex> lk(m_workerMutex);
        m_scanThread = t;
        m_scanThread->start();
    }
}

void ImageBatchTranslator::requestCancelAndWake()
{
    {
        std::lock_guard<std::mutex> lk(m_sleepMutex);
        m_cancelRequested.store(true);
    }
    m_sleepCv.notify_all();
}

void ImageBatchTranslator::setLocalModelApiKeyProvider(std::function<QString()> provider)
{
    std::lock_guard<std::mutex> lk(m_keyMutex);
    m_localApiKeyProvider = std::move(provider);
}

void ImageBatchTranslator::stopScanWorker()
{
    m_scanCancelRequested.store(true);
    m_sleepCv.notify_all();
    QThread *t = nullptr;
    {
        std::lock_guard<std::mutex> lk(m_workerMutex);
        t = m_scanThread;
        m_scanThread = nullptr;
    }
    if (t) {
        t->quit();
        t->wait();
        delete t;
    }
    m_scanning.store(false);
}

void ImageBatchTranslator::stopBatchWorker()
{
    requestCancelAndWake();
    QThread *t = nullptr;
    {
        std::lock_guard<std::mutex> lk(m_workerMutex);
        t = m_batchThread;
        m_batchThread = nullptr;
    }
    if (t) {
        t->quit();
        t->wait();
        delete t;
    }
    m_running.store(false);
}

void ImageBatchTranslator::pause()
{
    bool hasBatchThread = false;
    {
        std::lock_guard<std::mutex> lk(m_workerMutex);
        hasBatchThread = (m_batchThread != nullptr);
    }
    if (!m_running.load() && !hasBatchThread)
        return;
    {
        std::lock_guard<std::mutex> lk(m_sleepMutex);
        m_pauseRequested.store(true);
        m_cancelRequested.store(true);
    }
    m_sleepCv.notify_all();
    stopBatchWorker();
    const bool incomplete = (m_doneCount.load() + m_failedCount.load()) < m_totalCount.load();
    m_paused.store(incomplete);
}

void ImageBatchTranslator::cancel()
{
    m_scanCancelRequested.store(true);
    {
        std::lock_guard<std::mutex> lk(m_sleepMutex);
        m_pauseRequested.store(false);
        m_cancelRequested.store(true);
    }
    m_sleepCv.notify_all();
    stopScanWorker();
    stopBatchWorker();
    m_paused.store(false);
}

void ImageBatchTranslator::loadCheckpointNdjson(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return;
    std::lock_guard<std::mutex> lk(m_stateMutex);
    while (!f.atEnd()) {
        const QByteArray line = f.readLine().trimmed();
        if (line.isEmpty())
            continue;
        const auto obj = Json::parse(line.constData(), line.constData() + line.size(), nullptr, false);
        if (obj.is_discarded() || !obj.is_object())
            continue;

        const auto relIt = obj.find("rel");
        if (relIt == obj.end() || !relIt->is_string())
            continue;
        const std::string &relStd = relIt->get_ref<const std::string &>();
        if (relStd.empty())
            continue;

        ImageJobRecord rec;
        rec.relPath = fromUtf8Std(relStd);
        if (!isSafeRelPath(rec.relPath))
            continue;
        if (auto it = obj.find("sha256"); it != obj.end() && it->is_string())
            rec.sourceSha256 = fromUtf8Std(it->get_ref<const std::string &>());
        if (auto it = obj.find("size"); it != obj.end() && it->is_number_integer())
            rec.fileSize = it->get<qint64>();
        if (auto it = obj.find("mtime"); it != obj.end() && it->is_number_integer())
            rec.mtimeMs = it->get<qint64>();
        if (auto it = obj.find("backend"); it != obj.end() && it->is_number_integer())
            rec.backend = it->get<int>();
        if (auto it = obj.find("skipLogos"); it != obj.end() && it->is_boolean())
            rec.skipLogos = it->get<bool>();
        if (auto it = obj.find("status"); it != obj.end() && it->is_string())
            rec.status = statusFromWire(it->get_ref<const std::string &>());
        if (auto it = obj.find("blocks"); it != obj.end() && it->is_number_integer())
            rec.blockCount = it->get<int>();
        if (auto it = obj.find("detail"); it != obj.end() && it->is_string())
            rec.detail = fromUtf8Std(it->get_ref<const std::string &>());
        if (auto it = obj.find("staged"); it != obj.end() && it->is_string())
            rec.stagedPngPath = fromUtf8Std(it->get_ref<const std::string &>());

        if (!rec.stagedPngPath.isEmpty() && !isSafeStagedFile(m_stagedDir, rec.stagedPngPath)) {
            rec.stagedPngPath.clear();
            if (rec.status == ImageJobStatus::Translated) {
                m_records.erase(relStd);
                continue;
            }
        }
        if (rec.status == ImageJobStatus::Translated && rec.stagedPngPath.isEmpty()) {
            m_records.erase(relStd);
            continue;
        }

        m_records[relStd] = std::move(rec);
    }
}

bool ImageBatchTranslator::appendRecordToNdjsonLocked(const ImageJobRecord &rec)
{
    if (m_ndjsonPath.isEmpty())
        return true;
    bool needsLeadingNewline = false;
    if (!prepareNdjsonAppend(m_ndjsonPath, needsLeadingNewline))
        return false;

    QFile f(m_ndjsonPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append))
        return false;

    const QByteArray line = serializeNdjsonLine(rec, needsLeadingNewline);
    const bool ok = (f.write(line) == line.size()) && f.flush();
    f.close();
    return ok;
}

void ImageBatchTranslator::startBatch(const ImageScanResult &scan,
                                      const ImageOcrOptions &ocrOpts,
                                      const AppConfig &cfg,
                                      std::shared_ptr<const MToolDictionary> preDict,
                                      const QString &progressDirOverride,
                                      const QStringList &forceRelPaths)
{
    stopBatchWorker();
    ImageTextRenderer::warmupFonts();
    refreshTranslationCacheIfConfigChanged(cfg);

    const QString nextNdjson = ndjsonPath(scan.rootDir, progressDirOverride);
    const QString nextStaged = stagedDirPath(scan.rootDir, progressDirOverride);
    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        m_gameDir = scan.rootDir;
        m_progressDirOverride = progressDirOverride;
        m_ndjsonPath = nextNdjson;
        m_stagedDir = nextStaged;
        m_batchScan = scan;
        m_batchOcrOpts = ocrOpts;
        m_batchCfg = cfg;
        m_preDict = std::move(preDict);
        m_records.clear();
    }
    {
        std::lock_guard<std::mutex> lk(m_keyMutex);
        m_keyRing.clear();
        m_keyRingSource.clear();
        m_keyCursor = 0;
    }

    m_cancelRequested.store(false);
    m_pauseRequested.store(false);
    m_paused.store(false);
    m_totalCount.store(int(scan.items.size()));
    m_doneCount.store(0);
    m_skippedLogoCount.store(0);
    m_failedCount.store(0);

    if (scan.items.isEmpty()) {
        m_running.store(false);
        emitProgressNow();
        QMetaObject::invokeMethod(this, [this]() {
            emit checkpointSynced();
            emit batchFinished(true, QString());
        }, Qt::QueuedConnection);
        return;
    }

    launchBatchWorkerWithCheckpoint(scan, forceRelPaths, nextNdjson);
}

void ImageBatchTranslator::retryFailed()
{
    if (m_running.load())
        return;
    stopBatchWorker();

    QVector<ScannedImageItem> failedItems;
    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        for (const ScannedImageItem &item : m_batchScan.items) {
            const auto it = m_records.find(toUtf8Std(item.relPath));
            if (it != m_records.end() && it->second.status == ImageJobStatus::Failed) {
                failedItems.append(item);
            }
        }
    }
    if (failedItems.isEmpty())
        return;

    m_cancelRequested.store(false);
    m_pauseRequested.store(false);
    m_paused.store(false);
    m_failedCount.store(0);
    launchBatchWorker(failedItems);
}

void ImageBatchTranslator::emitProgressNow()
{
    const int done = m_doneCount.load();
    const int total = m_totalCount.load();
    const int skippedLogo = m_skippedLogoCount.load();
    const int failed = m_failedCount.load();
    QMetaObject::invokeMethod(this, [this, done, total, skippedLogo, failed]() {
        emit progressChanged(done, total, skippedLogo, failed);
    }, Qt::QueuedConnection);
}

void ImageBatchTranslator::launchBatchWorkerWithCheckpoint(const ImageScanResult &scan,
                                                           const QStringList &forceRelPaths,
                                                           const QString &nextNdjson)
{
    m_running.store(true);
    emitProgressNow();

    QThread *t = QThread::create([this, scan, forceRelPaths, nextNdjson]() {
        loadCheckpointNdjson(nextNdjson);

        QSet<QString> forceSet;
        for (const QString &r : forceRelPaths)
            forceSet.insert(r);

        ImageOcrOptions ocrOpts;
        QString stagedRoot;
        {
            std::lock_guard<std::mutex> lk(m_stateMutex);
            ocrOpts = m_batchOcrOpts;
            stagedRoot = m_stagedDir;
        }
        const int backendKey = static_cast<int>(ocrOpts.preferredBackend);
        QVector<ScannedImageItem> pendingItems;
        QVector<QPair<ScannedImageItem, ImageJobRecord>> shaCheckItems;
        QHash<QString, QString> precomputedShaByRel;
        int doneInit = 0;
        int skippedLogoInit = 0;

        // Fast in-memory pass: immediately evict forced or metadata-mismatched checkpoint records
        // even if cancel/pause arrives before SHA-256 content verification runs.
        {
            std::lock_guard<std::mutex> lk(m_stateMutex);
            for (const ScannedImageItem &item : scan.items) {
                const std::string key = toUtf8Std(item.relPath);
                if (forceSet.contains(item.relPath)) {
                    m_records.erase(key);
                    pendingItems.append(item);
                    continue;
                }
                const auto it = m_records.find(key);
                if (it != m_records.end()) {
                    const ImageJobRecord &rec = it->second;
                    const bool skipLogoCompatible = (rec.skipLogos == ocrOpts.applyLogoFilter)
                                                    || (rec.status == ImageJobStatus::Translated && !rec.skipLogos && ocrOpts.applyLogoFilter);
                    const bool metaMatch = (rec.fileSize == item.fileSize
                                            && rec.mtimeMs == item.mtimeMs
                                            && rec.backend == backendKey
                                            && skipLogoCompatible);
                    if (metaMatch && rec.status != ImageJobStatus::Pending && rec.status != ImageJobStatus::Failed) {
                        shaCheckItems.append({item, rec});
                        continue;
                    }
                    m_records.erase(it);
                }
                pendingItems.append(item);
            }
        }

        for (const auto &pair : shaCheckItems) {
            if (m_cancelRequested.load() || m_pauseRequested.load())
                break;

            const ScannedImageItem &item = pair.first;
            const ImageJobRecord &rec = pair.second;
            const QString currentSha = !rec.sourceSha256.isEmpty() ? fileSha256Hex(item.absPath) : QString();
            if (!currentSha.isEmpty())
                precomputedShaByRel.insert(item.relPath, currentSha);
            bool contentMatch = !rec.sourceSha256.isEmpty() && (currentSha == rec.sourceSha256);
            if (contentMatch && rec.status == ImageJobStatus::Translated) {
                contentMatch = isSafeStagedFile(stagedRoot, rec.stagedPngPath);
            }
            if (contentMatch) {
                ++doneInit;
                if (rec.status == ImageJobStatus::SkippedLogo)
                    ++skippedLogoInit;
                continue;
            }
            {
                std::lock_guard<std::mutex> lk(m_stateMutex);
                m_records.erase(toUtf8Std(item.relPath));
            }
            pendingItems.append(item);
        }

        m_doneCount.store(doneInit);
        m_skippedLogoCount.store(skippedLogoInit);
        QMetaObject::invokeMethod(this, [this]() {
            emit checkpointSynced();
        }, Qt::QueuedConnection);
        emitProgressNow();

        runBatchWorkerItems(pendingItems, precomputedShaByRel);
    });
    {
        std::lock_guard<std::mutex> lk(m_workerMutex);
        m_batchThread = t;
        m_batchThread->start();
    }
}

void ImageBatchTranslator::launchBatchWorker(const QVector<ScannedImageItem> &pendingItems,
                                             const QHash<QString, QString> &precomputedShaByRel)
{
    m_running.store(true);
    emitProgressNow();

    QThread *t = QThread::create([this, pendingItems, precomputedShaByRel]() {
        runBatchWorkerItems(pendingItems, precomputedShaByRel);
    });
    {
        std::lock_guard<std::mutex> lk(m_workerMutex);
        m_batchThread = t;
        m_batchThread->start();
    }
}

void ImageBatchTranslator::runBatchWorkerItems(const QVector<ScannedImageItem> &pendingItems,
                                               const QHash<QString, QString> &precomputedShaByRel)
{
        const QByteArray key16 = m_batchScan.rpgMakerKey16;
        const ImageOcrOptions ocrOpts = m_batchOcrOpts;
        const AppConfig cfg = m_batchCfg;
        std::shared_ptr<const MToolDictionary> preDict;
        QString stagedRoot;
        QString ndjsonOutPath;
        {
            std::lock_guard<std::mutex> lk(m_stateMutex);
            preDict = m_preDict;
            stagedRoot = m_stagedDir;
            ndjsonOutPath = m_ndjsonPath;
        }

        // Reuse a single worker-thread WorkerHttpSlot (Keep-Alive) and open NDJSON file across the batch.
        agt::net::WorkerHttpSlot batchSlot;
        QFile ndjsonFile;
        bool ndjsonNeedsLeadingNewline = false;
        if (!pendingItems.isEmpty() && !m_cancelRequested.load() && !m_pauseRequested.load() && !ndjsonOutPath.isEmpty()) {
            std::lock_guard<std::mutex> lk(m_ndjsonMutex);
            if (prepareNdjsonAppend(ndjsonOutPath, ndjsonNeedsLeadingNewline)) {
                ndjsonFile.setFileName(ndjsonOutPath);
                if (!ndjsonFile.open(QIODevice::WriteOnly | QIODevice::Append)) {
                    ndjsonFile.setFileName(QString());
                }
            }
        }
        const auto closeNdjson = qScopeGuard([&ndjsonFile]() {
            if (ndjsonFile.isOpen()) {
                ndjsonFile.flush();
                ndjsonFile.close();
            }
        });

        for (const ScannedImageItem &item : pendingItems) {
            if (m_cancelRequested.load() || m_pauseRequested.load())
                break;

            ImageSingleResult res = processItemInternal(item, key16, ocrOpts, cfg, preDict, m_cancelRequested, {}, &batchSlot);
            if (m_cancelRequested.load() || m_pauseRequested.load())
                break;

            if (!res.warning.isEmpty()) {
                const QString warn = QStringLiteral("%1: %2").arg(item.relPath, res.warning);
                QMetaObject::invokeMethod(this, [this, warn]() {
                    emit warningAdded(warn);
                }, Qt::QueuedConnection);
            }

            ImageJobRecord rec;
            rec.relPath = item.relPath;
            const auto shaIt = precomputedShaByRel.constFind(item.relPath);
            rec.sourceSha256 = (shaIt != precomputedShaByRel.constEnd() && !shaIt.value().isEmpty())
                ? shaIt.value()
                : fileSha256Hex(item.absPath);
            rec.fileSize = item.fileSize;
            rec.mtimeMs = item.mtimeMs;
            rec.backend = static_cast<int>(ocrOpts.preferredBackend);
            rec.skipLogos = ocrOpts.applyLogoFilter;
            rec.status = res.status;
            rec.blockCount = int(res.blocks.size());
            rec.detail = res.detail;

            if (res.status == ImageJobStatus::Translated && !res.afterImage.isNull()) {
                QString saveErr;
                if (!saveStagedPng(stagedRoot, item, res.afterImage, rec.stagedPngPath, &saveErr)) {
                    rec.status = ImageJobStatus::Failed;
                    rec.detail = saveErr;
                }
            }

            // Free image buffers immediately to keep RAM strictly O(W * H)
            res.beforeImage = QImage();
            res.afterImage = QImage();

            {
                std::lock_guard<std::mutex> lk(m_stateMutex);
                m_records[toUtf8Std(item.relPath)] = rec;
            }
            {
                std::lock_guard<std::mutex> lk(m_ndjsonMutex);
                if (ndjsonFile.isOpen()) {
                    const QByteArray line = serializeNdjsonLine(rec, ndjsonNeedsLeadingNewline);
                    ndjsonNeedsLeadingNewline = false;
                    if (ndjsonFile.write(line) == line.size())
                        ndjsonFile.flush();
                } else {
                    appendRecordToNdjsonLocked(rec);
                }
            }

            if (rec.status == ImageJobStatus::Failed) {
                m_failedCount.fetch_add(1);
                const QString warn = QStringLiteral("%1 failed: %2").arg(item.relPath, rec.detail);
                QMetaObject::invokeMethod(this, [this, warn]() {
                    emit warningAdded(warn);
                }, Qt::QueuedConnection);
            } else {
                m_doneCount.fetch_add(1);
                if (rec.status == ImageJobStatus::SkippedLogo)
                    m_skippedLogoCount.fetch_add(1);
            }

            const QString rel = item.relPath;
            const ImageJobStatus st = rec.status;
            QMetaObject::invokeMethod(this, [this, rel, st]() {
                emit imageUpdated(rel, st);
            }, Qt::QueuedConnection);
            emitProgressNow();
        }

        const bool paused = m_pauseRequested.load();
        const bool cancelled = !paused && m_cancelRequested.load();
        m_running.store(false);
        if (paused)
            m_paused.store(true);
        const int failed = m_failedCount.load();
        const bool ok = !cancelled && !paused && failed == 0;
        const QString err = paused ? QStringLiteral("Paused")
            : cancelled ? QStringLiteral("Cancelled")
            : (failed > 0 ? QStringLiteral("%1 image(s) failed").arg(failed) : QString());

        QMetaObject::invokeMethod(this, [this, ok, err]() {
            emit batchFinished(ok, err);
        }, Qt::QueuedConnection);
}

} // namespace imgtr
