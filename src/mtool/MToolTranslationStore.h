#pragma once

#include <QFuture>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class MToolDictionary
{
public:
    using EntryList = std::vector<std::pair<std::string, std::string>>;

    void reserve(size_t expectedEntries);
    void insertOrUpdate(const std::string &origUtf8, const std::string &transUtf8);
    bool insertOrUpdateIfChanged(const std::string &origUtf8, const std::string &transUtf8);
    bool lookup(const QString &source, QString &outTranslated) const;
    bool lookupUtf8(const std::string &source, std::string &outTranslated) const;
    size_t size() const;
    EntryList snapshotEntries() const;
    void forEachEntry(const std::function<void(const std::string &, const std::string &)> &fn) const;
    void debugHashStats(double *loadFactorOut, size_t *maxBucketDepthOut) const;
    size_t bucketDepthForUtf8(const std::string &source) const;

private:
    mutable std::shared_mutex m_mutex;
    std::unordered_map<std::string, std::string> m_exact;
    std::unordered_map<std::string, std::string> m_normalized;
};

Q_DECLARE_METATYPE(std::shared_ptr<MToolDictionary>)

struct MToolLoadResult {
    std::shared_ptr<MToolDictionary> dictionary;
    size_t loadedFiles = 0;
    size_t entryCount = 0;
    size_t skippedUntranslated = 0;
    qint64 elapsedMs = 0;
    QString error;
};

class MToolTranslationStore : public QObject
{
    Q_OBJECT

public:
    explicit MToolTranslationStore(QObject *parent = nullptr);
    explicit MToolTranslationStore(const QString &registryPathOverride, QObject *parent = nullptr);
    ~MToolTranslationStore() override;

    static MToolLoadResult loadFiles(const QStringList &jsonPaths, const QString &ndjsonJournalPath = {});
    static QString normalizeGameDir(const QString &gameDir);
    static QString gameDirHash(const QString &gameDir);

    QStringList gameImportFiles(const QString &gameDir) const;
    bool setGameImportFiles(const QString &gameDir, const QStringList &paths, QString *errorOut = nullptr);
    void clearGameImportFiles(const QString &gameDir);

    QString recordingJournalPath(const QString &gameDir) const;
    bool isRecordingEnabled(const QString &gameDir) const;
    void setRecordingEnabled(const QString &gameDir, bool enabled);

    void loadForGameAsync(const QString &gameDir);

    void setActiveGame(const QString &gameDir, std::shared_ptr<MToolDictionary> dict, bool recordingEnabled);
    bool recordTranslation(const QString &source, const QString &translated);
    bool recordTranslationUtf8(const std::string &source, const std::string &translated);
    quint64 recordedCount() const { return m_recordedCount.load(std::memory_order_relaxed); }
    void flushRecordingSync() const;

    bool exportMergedJson(const QString &gameDir, const QString &destJsonPath,
                          QString *errorOut = nullptr, int *exportedCount = nullptr) const;

    static bool syncToXuatTranslationFile(const QString &gameDir, const QString &targetLang,
                                          const std::shared_ptr<const MToolDictionary> &dict,
                                          QString *errorOut = nullptr);

signals:
    void dictionaryReady(const QString &gameDir, std::shared_ptr<MToolDictionary> dict,
                         quint64 entryCount, const QString &error);
    void recordedCountChanged(quint64 count);

private:
    struct GameEntry {
        QString gameDir;
        QStringList importFiles;
        bool recordingEnabled = false;
    };
    struct PendingRecord {
        QString journalPath;
        std::string key;
        std::string value;
    };

    void initPaths(const QString &registryPathOverride);
    void loadRegistry();
    bool saveRegistryLocked(QString *errorOut = nullptr) const;
    void ensureWriterStartedLocked();
    void writerLoop();
    void pruneFinishedLoadsLocked();

    QString m_registryPath;
    QString m_recordingsDir;

    mutable std::mutex m_registryMutex;
    std::unordered_map<std::string, GameEntry> m_registry;

    std::atomic<quint64> m_loadGeneration{0};
    std::mutex m_loadFuturesMutex;
    std::vector<QFuture<void>> m_loadFutures;

    mutable std::mutex m_recordMutex;
    mutable std::condition_variable m_recordCv;
    mutable std::condition_variable m_flushCv;
    QString m_activeGameHash;
    QString m_activeJournalPath;
    std::shared_ptr<MToolDictionary> m_activeDict;
    bool m_activeRecordingEnabled = false;
    std::atomic<quint64> m_recordedCount{0};
    std::atomic<bool> m_recordedNotifyPending{false};
    std::deque<PendingRecord> m_recordQueue;
    bool m_writerStop = false;
    bool m_writerBusy = false;
    std::thread m_writerThread;
};
