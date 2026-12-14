#pragma once

#include <QHash>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "foundation/ConfigManager.h"
#include "detect/EngineDetector.h"
#include "mtool/MToolTranslationStore.h"
#include "image_translate/GameImageScanner.h"
#include "image_translate/ImageInpainter.h"
#include "image_translate/ImageTranslateTypes.h"

namespace agt::net { struct WorkerHttpSlot; }
class QThread;
class TestComplexityScalingWave5;

namespace imgtr {

enum class ImageJobStatus : uint8_t {
    Pending = 0,
    Translated,
    SkippedLogo,
    SkippedNoText,
    Failed
};

struct ImageJobRecord {
    QString relPath;
    QString sourceSha256;
    qint64 fileSize = 0;
    qint64 mtimeMs = 0;
    int backend = 0;
    bool skipLogos = true;
    ImageJobStatus status = ImageJobStatus::Pending;
    int blockCount = 0;
    QString detail;
    QString stagedPngPath;
};

struct ImageSingleResult {
    bool ok = false;
    ImageJobStatus status = ImageJobStatus::Pending;
    OcrBackendKind usedBackend = OcrBackendKind::WinRtOcr;
    QImage beforeImage;
    QImage afterImage;
    QVector<OcrTextBlock> blocks;
    QString detail;
    QString warning;
    QString error;
    QString stagedPngPath;
};

class ImageBatchTranslator : public QObject
{
    Q_OBJECT
    friend class ::TestComplexityScalingWave5;

public:
    explicit ImageBatchTranslator(QObject *parent = nullptr);
    ~ImageBatchTranslator() override;

    static QString ndjsonPath(const QString &gameDir, const QString &progressDirOverride = {});
    static QString stagedDirPath(const QString &gameDir, const QString &progressDirOverride = {});

    static ImageSingleResult translateSingleImage(const ScannedImageItem &item,
                                                  const QByteArray &rpgMakerKey16,
                                                  const ImageOcrOptions &ocrOpts,
                                                  const AppConfig &cfg,
                                                  const std::shared_ptr<const MToolDictionary> &preDict,
                                                  const std::atomic<bool> &cancelFlag,
                                                  const InpaintOptions &inpaintOpts = {});

    void startScan(const engine::EngineProfile &profile, const QString &customDirOverride = {});
    ImageScanResult lastScanResult() const;

    void startBatch(const ImageScanResult &scan,
                    const ImageOcrOptions &ocrOpts,
                    const AppConfig &cfg,
                    std::shared_ptr<const MToolDictionary> preDict,
                    const QString &progressDirOverride = {},
                    const QStringList &forceRelPaths = {});

    ImageSingleResult translateSingleNow(const ImageScanResult &scan,
                                           const ScannedImageItem &item,
                                           const ImageOcrOptions &ocrOpts,
                                           const AppConfig &cfg,
                                           std::shared_ptr<const MToolDictionary> preDict,
                                           const QString &progressDirOverride = {},
                                           const InpaintOptions &inpaintOpts = {},
                                           const std::atomic<bool> *externalCancelFlag = nullptr);

    void pause();
    void retryFailed();
    void cancel();
    void requestCancelAndWake();

    bool isRunning() const { return m_running.load(); }
    bool isPaused() const { return m_paused.load(); }
    bool isScanning() const { return m_scanning.load(); }

    void setPreDictionary(std::shared_ptr<const MToolDictionary> preDict);
    void setLocalModelApiKeyProvider(std::function<QString()> provider);
    void loadCheckpointOnly(const QString &gameDir, const QString &progressDirOverride = {});

    bool applyStagedToGame(const QString &gameDir,
                           const ImageScanResult &scan,
                           QString *errorOut = nullptr,
                           int *appliedCountOut = nullptr) const;

    ImageJobRecord recordFor(const QString &relPath) const;
    uint64_t recordForLookupsForTest() const { return m_recordForLookups.load(std::memory_order_relaxed); }
    void resetRecordForLookupsForTest() { m_recordForLookups.store(0, std::memory_order_relaxed); }
    QString progressFilePath() const;
    int totalCount() const { return m_totalCount.load(); }
    int doneCount() const { return m_doneCount.load(); }
    int skippedLogoCount() const { return m_skippedLogoCount.load(); }
    int failedCount() const { return m_failedCount.load(); }

signals:
    void scanFinished(bool ok, const QString &error);
    void checkpointSynced();
    void imageUpdated(const QString &relPath, imgtr::ImageJobStatus status);
    void progressChanged(int done, int total, int skippedLogo, int failed);
    void warningAdded(const QString &warning);
    void batchFinished(bool ok, const QString &error);

private:
    void stopScanWorker();
    void stopBatchWorker();
    void loadCheckpointNdjson(const QString &path);
    bool appendRecordToNdjsonLocked(const ImageJobRecord &rec);
    void launchBatchWorker(const QVector<ScannedImageItem> &pendingItems,
                           const QHash<QString, QString> &precomputedShaByRel = {});
    void launchBatchWorkerWithCheckpoint(const ImageScanResult &scan,
                                         const QStringList &forceRelPaths,
                                         const QString &nextNdjson);
    void runBatchWorkerItems(const QVector<ScannedImageItem> &pendingItems,
                             const QHash<QString, QString> &precomputedShaByRel);
    void emitProgressNow();
    bool saveStagedPng(const QString &stagedRoot,
                       const ScannedImageItem &item,
                       const QImage &image,
                       QString &outPath,
                       QString *errorOut);

    void refreshTranslationCacheIfConfigChanged(const AppConfig &cfg);

    ImageSingleResult processItemInternal(const ScannedImageItem &item,
                                            const QByteArray &rpgMakerKey16,
                                            const ImageOcrOptions &ocrOpts,
                                            const AppConfig &cfg,
                                            const std::shared_ptr<const MToolDictionary> &preDict,
                                            const std::atomic<bool> &cancelFlag,
                                            const InpaintOptions &inpaintOpts = {},
                                            agt::net::WorkerHttpSlot *sharedSlot = nullptr);

    bool translateTextsBatch(const QStringList &uniqueTexts,
                             const AppConfig &cfg,
                             const std::shared_ptr<const MToolDictionary> &preDict,
                             std::unordered_map<std::string, std::string> &outMap,
                             const std::atomic<bool> &cancelFlag,
                             QString *errorOut,
                             agt::net::WorkerHttpSlot *sharedSlot = nullptr);

    QString m_gameDir;
    QString m_progressDirOverride;
    QString m_ndjsonPath;
    QString m_stagedDir;

    ImageScanResult m_lastScan;
    ImageScanResult m_batchScan;
    ImageOcrOptions m_batchOcrOpts;
    AppConfig m_batchCfg;
    std::shared_ptr<const MToolDictionary> m_preDict;

    mutable std::mutex m_stateMutex;
    std::unordered_map<std::string, ImageJobRecord> m_records;
    std::unordered_map<std::string, std::string> m_textCache;
    QString m_textCacheFingerprint;

    std::mutex m_ndjsonMutex;
    std::mutex m_keyMutex;
    QStringList m_keyRing;
    QString m_keyRingSource;
    int m_keyCursor = 0;
    std::function<QString()> m_localApiKeyProvider;

    std::mutex m_sleepMutex;
    std::condition_variable m_sleepCv;

    std::mutex m_workerMutex;
    std::atomic<bool> m_scanning{false};
    std::atomic<bool> m_scanCancelRequested{false};
    QThread *m_scanThread = nullptr;

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_paused{false};
    std::atomic<bool> m_cancelRequested{false};
    std::atomic<bool> m_pauseRequested{false};
    QThread *m_batchThread = nullptr;

    std::atomic<int> m_totalCount{0};
    std::atomic<int> m_doneCount{0};
    std::atomic<int> m_skippedLogoCount{0};
    std::atomic<int> m_failedCount{0};
    mutable std::atomic<uint64_t> m_recordForLookups{0};
};

} // namespace imgtr

Q_DECLARE_METATYPE(imgtr::ImageJobStatus)
