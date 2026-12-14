#pragma once

#include "foundation/ConfigManager.h"
#include "offline_workshop/IOfflineTextCodec.h"
#include "mtool/MToolTranslationStore.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class QThread;

namespace workshop {

class OfflineBatchTranslator : public QObject {
    Q_OBJECT

public:
    explicit OfflineBatchTranslator(QObject *parent = nullptr);
    ~OfflineBatchTranslator() override;

    void start(const QString &gameDir,
               const QStringList &uniqueTexts,
               const AppConfig &cfg,
               std::shared_ptr<const MToolDictionary> preDict,
               const QString &progressDirOverride = {});
    void pause();
    void retryFailed();
    void cancel();

    bool isRunning() const { return m_running.load(); }
    bool isPaused() const { return m_paused.load(); }

    QString progressFilePath() const;
    int totalCount() const { return m_totalCount.load(); }
    int doneCount() const { return m_doneCount.load(); }
    int preMatchedCount() const { return m_preMatchedCount.load(); }
    int failedCount() const;
    QStringList failedTexts() const;

    QString lookupTranslation(const QString &source) const;
    void setPreDictionary(std::shared_ptr<const MToolDictionary> preDict) { m_preDict = std::move(preDict); }
    void setLocalModelApiKeyProvider(std::function<QString()> provider);
    bool exportManualTransJson(const QString &destPath,
                               QString *errorOut = nullptr,
                               int *countOut = nullptr) const;
    std::shared_ptr<MToolDictionary> buildMergedDictionary() const;

signals:
    void progressChanged(int done, int total, int preMatched, int failed, double itemsPerSec);
    void warningAdded(const QString &warning);
    void finished(bool ok, const QString &error);

private:
    void stopWorkers();
    void loadProgressNdjson(const QString &ndjsonPath);
    bool appendBatchToNdjsonLocked(const QVector<QPair<QString, QString>> &pairs);
    void launchWorkerPool(const QStringList &pendingItems);
    bool requestBatchFromLlm(const QStringList &batch,
                             const AppConfig &cfg,
                             QStringList &outTranslations,
                             QString *errorOut,
                             int maxRetriesOverride = -1);
    QStringList snapshotKeyRing(int &startCursorOut);
    void sleepInterruptibleMs(int ms);
    void emitProgressNow();

    QString m_gameDir;
    QString m_progressPath;
    AppConfig m_cfg;
    QStringList m_uniqueTexts;
    std::shared_ptr<const MToolDictionary> m_preDict;

    mutable std::mutex m_stateMutex;
    std::unordered_map<std::string, std::string> m_translations;
    QStringList m_failedItems;

    std::mutex m_keyMutex;
    QStringList m_keyRing;
    int m_keyCursor = 0;
    std::function<QString()> m_localApiKeyProvider;

    std::mutex m_ndjsonMutex;
    std::mutex m_queueMutex;
    QVector<QStringList> m_batches;
    int m_nextBatchIdx = 0;

    std::mutex m_sleepMutex;
    std::condition_variable m_sleepCv;

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_paused{false};
    std::atomic<bool> m_cancelRequested{false};
    std::atomic<bool> m_pauseRequested{false};

    std::atomic<int> m_totalCount{0};
    std::atomic<int> m_preMatchedCount{0};
    std::atomic<int> m_doneCount{0};
    std::atomic<int> m_newlyTranslated{0};
    std::atomic<qint64> m_startMs{0};
    std::atomic<int> m_activeWorkers{0};

    std::vector<QThread *> m_workers;
};

} // namespace workshop
