#pragma once
#include "foundation/SafeFs.h"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <tuple>

// 运行日志汇总点：任何线程都可 addLog / addFatalLog。
// 入口全路径脱敏（内存环 / GUI / session-*.log）；文件落盘由单后台写线程批量异步完成：
// - 懒打开（首条入队日志才建文件，杜绝 0 字节空文件）；
// - 双队列 O(1) 有界缓冲（16,384 条 && 16 MB，丢弃优先淘汰普通 info，保留高优/错误并写汇总行）；
// - 部分写循环 + written<=0 立即跳出并最多一次原子重开 + 非重入故障横幅；
// - 跨午夜单调前进轮转（时钟回拨不回滚，打开失败保留 m_currentLogDate 并指数退避）；
// - 常规批次仅 QFile::flush()，Win32 FlushFileBuffers 仅在后台写线程用于 fatal 与干净关闭。
class LogManager : public QObject
{
    Q_OBJECT
public:
    static constexpr qsizetype kKeptLines = 3000;
    static constexpr size_t kMaxDiskQueueEntries = 16384;
    static constexpr qint64 kMaxDiskQueueBytes = 16LL * 1024 * 1024;
    static constexpr int64_t kInitialOpenBackoffMs = 100;
    static constexpr int64_t kMaxOpenBackoffMs = 30000;

    static LogManager &instance()
    {
        static LogManager hub;
        return hub;
    }

    void setRedactionSecrets(const QStringList &secrets)
    {
        QSet<QString> unique;
        for (const QString &raw : secrets) {
            for (const QString &part : raw.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                const QString trimmed = part.trimmed();
                if (trimmed.size() >= 6)
                    unique.insert(trimmed);
            }
        }
        QStringList sorted = unique.values();
        std::sort(sorted.begin(), sorted.end(), [](const QString &a, const QString &b) {
            return a.size() != b.size() ? a.size() > b.size() : a < b;
        });
        QMutexLocker guard(&m_secretsMutex);
        m_registeredSecrets = std::move(sorted);
    }

    static QString redactSecrets(const QString &line)
    {
        static const QRegularExpression querySecretPattern(
            QStringLiteral("([?&](?:api[-_]?key|key|token)=)[^&#\\s\"'<>]+"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression keyValuePattern(
            QStringLiteral(
                "(?<![A-Za-z0-9_?&])((?:authorization|x-api-key|x-goog-api-key)[ \\t]*[:=][ \\t]*(?:(?:bearer|basic|token)[ \\t]+)?|(?:--|[A-Za-z0-9_]+_)?api[-_]?key(?:[ \\t]*[:=][ \\t]*|[ \\t]+))(?:\"[^\"\\r\\n]*\"|'[^'\\r\\n]*'|&quot;[^&\\r\\n]*&quot;|[^\\s,;<>]+)"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression bearerPattern(
            QStringLiteral("(?<![A-Za-z0-9])(bearer[ \\t]+)(?:\"[^\"\\r\\n]*\"|'[^'\\r\\n]*'|[^\\s,;<>]+)"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression tokenPattern(
            QStringLiteral("(?<![A-Za-z0-9_])(?:sk-[A-Za-z0-9_\\-]{4,}|AIza[A-Za-z0-9_\\-]{6,})"));

        QString out = line;
        out.replace(querySecretPattern, QStringLiteral("\\1[REDACTED]"));
        out.replace(keyValuePattern, QStringLiteral("\\1[REDACTED]"));
        out.replace(bearerPattern, QStringLiteral("\\1[REDACTED]"));
        out.replace(tokenPattern, QStringLiteral("[REDACTED]"));

        const QStringList activeSecrets = instance().registeredSecretsSnapshot();
        for (const QString &secret : activeSecrets) {
            if (!secret.isEmpty() && out.contains(secret))
                out.replace(secret, QStringLiteral("[REDACTED]"));
        }
        return out;
    }

    void enableFileLogging(const QString &logsDir, qint64 maxFileBytes = 5 * 1024 * 1024, int maxFiles = 7)
    {
        std::lock_guard<std::mutex> lifeLk(m_lifecycleMutex);
        disableFileLoggingLocked(5000);
        if (logsDir.trimmed().isEmpty())
            return;

        QDir dir(logsDir);
        if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
            return;

        {
            std::lock_guard<std::mutex> fg(m_faultMutex);
            m_writeFaultBanner.clear();
        }
        m_writeFault.store(false, std::memory_order_release);

        std::lock_guard<std::mutex> lk(m_diskMutex);
        m_infoQueue.clear();
        m_priorityQueue.clear();
        m_queuedBytes = 0;
        m_droppedCount.store(0, std::memory_order_relaxed);
        m_logsDir = dir.absolutePath();
        m_maxFileBytes = qMax<qint64>(1, maxFileBytes);
        m_maxFiles = qMax(1, maxFiles);
        m_publishedLogDate = QDate();
        m_closeRequested = false;
        m_fileLoggingEnabled = true;
        m_acceptingDiskLogs = true;

        if (!m_writerThread.joinable()) {
            m_writerStop = false;
            m_writerThread = std::thread(&LogManager::writerLoop, this);
        }
        m_fileLoggingActive.store(true, std::memory_order_release);
    }

    bool flushFileLogging(int timeoutMs = 2000)
    {
        std::unique_lock<std::mutex> lk(m_diskMutex);
        const auto waitDur = std::chrono::milliseconds(qMax(0, timeoutMs));
        return m_diskIdleCv.wait_for(lk, waitDur, [this] {
            return m_infoQueue.empty() && m_priorityQueue.empty() && !m_writerBusy;
        });
    }

    void disableFileLogging(int timeoutMs = 5000)
    {
        std::lock_guard<std::mutex> lifeLk(m_lifecycleMutex);
        disableFileLoggingLocked(timeoutMs);
    }

    void addLog(const QString &line)
    {
        addLogInternal(line, false);
    }

    void addFatalLog(const QString &line)
    {
        addLogInternal(line, true);
    }

    bool hasWriteFault() const
    {
        return m_writeFault.load(std::memory_order_acquire);
    }

    QString takeWriteFaultBanner()
    {
        std::lock_guard<std::mutex> fg(m_faultMutex);
        QString out = m_writeFaultBanner;
        m_writeFaultBanner.clear();
        return out;
    }

    uint64_t softFlushCount() const
    {
        return m_softFlushCount.load(std::memory_order_acquire);
    }

    uint64_t hardSyncCount() const
    {
        return m_hardSyncCount.load(std::memory_order_acquire);
    }

    std::thread::id lastHardSyncThreadId() const
    {
        std::lock_guard<std::mutex> sg(m_statsMutex);
        return m_lastHardSyncThreadId;
    }

    QDate currentLogDateForTests() const
    {
        std::lock_guard<std::mutex> lk(m_diskMutex);
        return m_publishedLogDate;
    }

    void setClockForTests(std::function<QDateTime()> fn)
    {
        std::lock_guard<std::mutex> hg(m_hookMutex);
        m_clockHook = std::move(fn);
    }

    void setWriteHookForTests(std::function<qint64(QFile &, const char *, qint64)> fn)
    {
        std::lock_guard<std::mutex> hg(m_hookMutex);
        m_writeHook = std::move(fn);
    }

    void setOpenHookForTests(std::function<bool(QFile &)> fn)
    {
        std::lock_guard<std::mutex> hg(m_hookMutex);
        m_openHook = std::move(fn);
    }

    void setFlushHookForTests(std::function<bool(QFile &)> fn)
    {
        std::lock_guard<std::mutex> hg(m_hookMutex);
        m_flushHook = std::move(fn);
    }

    void setQueueLimitsForTests(size_t maxEntries, qint64 maxBytes)
    {
        std::lock_guard<std::mutex> lk(m_diskMutex);
        m_maxDiskQueueEntries = qMax<size_t>(1, maxEntries);
        m_maxDiskQueueBytes = qMax<qint64>(128, maxBytes);
    }

    void resetCountersForTests()
    {
        m_softFlushCount.store(0, std::memory_order_relaxed);
        m_hardSyncCount.store(0, std::memory_order_relaxed);
        std::lock_guard<std::mutex> sg(m_statsMutex);
        m_lastHardSyncThreadId = std::thread::id{};
    }

    void resetTestHooks()
    {
        {
            std::lock_guard<std::mutex> hg(m_hookMutex);
            m_clockHook = nullptr;
            m_writeHook = nullptr;
            m_openHook = nullptr;
            m_flushHook = nullptr;
        }
        {
            std::lock_guard<std::mutex> lk(m_diskMutex);
            m_maxDiskQueueEntries = kMaxDiskQueueEntries;
            m_maxDiskQueueBytes = kMaxDiskQueueBytes;
        }
        resetCountersForTests();
    }

    QStringList getHistory() const
    {
        QMutexLocker guard(&m_mutex);
        QStringList out;
        out.reserve(static_cast<qsizetype>(m_lines.size()));
        for (const QString &line : m_lines)
            out.append(line);
        return out;
    }

    QStringList lines() const { return getHistory(); }

    qsizetype count() const
    {
        QMutexLocker guard(&m_mutex);
        return static_cast<qsizetype>(m_lines.size());
    }

    uint64_t ringOps() const
    {
        return m_ringOps.load(std::memory_order_relaxed);
    }

    void clear()
    {
        {
            QMutexLocker guard(&m_mutex);
            m_lines.clear();
            m_ringOps.store(0, std::memory_order_relaxed);
        }
        emit logsCleared();
    }

signals:
    void newLogAvailable(const QString &line);
    void logsCleared();

private:
    struct PendingLogEntry {
        uint64_t seq = 0;
        QDateTime timestamp;
        QString line;
        qint64 approxBytes = 0;
        bool isPriority = false;
        bool isFatal = false;
    };

    LogManager() = default;
    ~LogManager() override
    {
        disableFileLogging();
        std::thread toJoin;
        {
            std::lock_guard<std::mutex> lk(m_diskMutex);
            m_writerStop = true;
            toJoin = std::move(m_writerThread);
        }
        m_diskCv.notify_all();
        if (toJoin.joinable())
            toJoin.join();
    }

    QStringList registeredSecretsSnapshot() const
    {
        QMutexLocker guard(&m_secretsMutex);
        return m_registeredSecrets;
    }

    QDateTime currentNow() const
    {
        std::function<QDateTime()> hook;
        {
            std::lock_guard<std::mutex> hg(m_hookMutex);
            hook = m_clockHook;
        }
        return hook ? hook() : QDateTime::currentDateTime();
    }

    qint64 invokeWrite(QFile &file, const char *data, qint64 len) const
    {
        std::function<qint64(QFile &, const char *, qint64)> hook;
        {
            std::lock_guard<std::mutex> hg(m_hookMutex);
            hook = m_writeHook;
        }
        return hook ? hook(file, data, len) : file.write(data, len);
    }

    bool invokeOpen(QFile &file) const
    {
        std::function<bool(QFile &)> hook;
        {
            std::lock_guard<std::mutex> hg(m_hookMutex);
            hook = m_openHook;
        }
        return hook ? hook(file) : file.open(QIODevice::WriteOnly | QIODevice::Append);
    }

    bool invokeFlush(QFile &file) const
    {
        std::function<bool(QFile &)> hook;
        {
            std::lock_guard<std::mutex> hg(m_hookMutex);
            hook = m_flushHook;
        }
        return hook ? hook(file) : file.flush();
    }

    static bool isPriorityLogLine(const QString &line, bool isFatal)
    {
        if (isFatal)
            return true;
        return line.contains(QStringLiteral("[ERROR]"), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("[FATAL]"), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("[TOOL]"), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("[bridge-fault]"), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("FATAL"))
            || line.contains(QStringLiteral("CRASH"))
            || line.contains(QChar(0x274C))
            || line.contains(QChar(0x26A0));
    }

    static qint64 estimateEntryBytes(const QString &line)
    {
        return static_cast<qint64>(line.size()) * 2 + 64;
    }

    void addLogInternal(const QString &line, bool isFatal)
    {
        const QString sanitized = redactSecrets(line);
        {
            QMutexLocker guard(&m_mutex);
            m_lines.push_back(sanitized);
            uint64_t ops = 1;
            if (static_cast<qsizetype>(m_lines.size()) > kKeptLines) {
                m_lines.pop_front();
                ++ops;
            }
            m_ringOps.fetch_add(ops, std::memory_order_relaxed);
        }
        if (m_fileLoggingActive.load(std::memory_order_acquire)) {
            const QDateTime ts = currentNow();
            bool notify = false;
            {
                std::lock_guard<std::mutex> lk(m_diskMutex);
                if (m_acceptingDiskLogs) {
                    enqueueDiskLogLocked(ts, sanitized, isFatal);
                    notify = true;
                }
            }
            if (notify)
                m_diskCv.notify_one();
        }
        emit newLogAvailable(sanitized);
    }

    void enqueueDiskLogLocked(const QDateTime &ts, const QString &sanitized, bool isFatal)
    {
        PendingLogEntry entry;
        entry.seq = ++m_nextSeq;
        entry.timestamp = ts;
        entry.line = sanitized;
        entry.approxBytes = estimateEntryBytes(sanitized);
        entry.isFatal = isFatal || sanitized.contains(QStringLiteral("[FATAL]"));
        entry.isPriority = isPriorityLogLine(sanitized, entry.isFatal);

        auto totalEntries = [this]() -> size_t {
            return m_infoQueue.size() + m_priorityQueue.size();
        };

        while (totalEntries() >= m_maxDiskQueueEntries
               || (m_queuedBytes + entry.approxBytes > m_maxDiskQueueBytes && totalEntries() > 0)) {
            if (!m_infoQueue.empty()) {
                m_queuedBytes = qMax<qint64>(0, m_queuedBytes - m_infoQueue.front().approxBytes);
                m_infoQueue.pop_front(); // O(1) drop oldest info entry
                m_droppedCount.fetch_add(1, std::memory_order_relaxed);
            } else if (!entry.isPriority) {
                // Never evict a priority entry to make room for a normal info line
                m_droppedCount.fetch_add(1, std::memory_order_relaxed);
                return;
            } else if (!m_priorityQueue.empty()) {
                // Keep memory strictly bounded even under sustained priority floods
                m_queuedBytes = qMax<qint64>(0, m_queuedBytes - m_priorityQueue.front().approxBytes);
                m_priorityQueue.pop_front();
                m_droppedCount.fetch_add(1, std::memory_order_relaxed);
            } else {
                break;
            }
        }

        m_queuedBytes += entry.approxBytes;
        if (entry.isPriority)
            m_priorityQueue.push_back(std::move(entry));
        else
            m_infoQueue.push_back(std::move(entry));
    }

    void disableFileLoggingLocked(int timeoutMs)
    {
        m_fileLoggingActive.store(false, std::memory_order_release);
        std::unique_lock<std::mutex> lk(m_diskMutex);
        m_acceptingDiskLogs = false;
        if (!m_writerThread.joinable()) {
            m_fileLoggingEnabled = false;
            m_logsDir.clear();
            m_infoQueue.clear();
            m_priorityQueue.clear();
            m_queuedBytes = 0;
            m_closeRequested = false;
            return;
        }
        if (!m_fileLoggingEnabled && !m_closeRequested
            && m_infoQueue.empty() && m_priorityQueue.empty() && !m_writerBusy) {
            return;
        }
        m_closeRequested = true;
        m_diskCv.notify_one();
        const auto waitDur = std::chrono::milliseconds(qMax(1, timeoutMs));
        m_diskIdleCv.wait_for(lk, waitDur, [this] {
            return !m_closeRequested && m_infoQueue.empty() && m_priorityQueue.empty() && !m_writerBusy;
        });
    }

    void writerLoop()
    {
        std::unique_lock<std::mutex> lk(m_diskMutex);
        for (;;) {
            m_diskCv.wait(lk, [this] {
                return m_writerStop
                    || !m_infoQueue.empty()
                    || !m_priorityQueue.empty()
                    || m_closeRequested;
            });

            if (!m_infoQueue.empty() || !m_priorityQueue.empty()) {
                std::deque<PendingLogEntry> infoBatch;
                std::deque<PendingLogEntry> prioBatch;
                infoBatch.swap(m_infoQueue);
                prioBatch.swap(m_priorityQueue);
                m_queuedBytes = 0;
                const uint64_t dropped = m_droppedCount.exchange(0, std::memory_order_acq_rel);
                const bool enabled = m_fileLoggingEnabled;
                const QString logsDir = m_logsDir;
                const qint64 maxBytes = m_maxFileBytes;
                const int maxFiles = m_maxFiles;
                m_writerBusy = true;
                lk.unlock();

                if (enabled) {
                    m_activeLogsDir = logsDir;
                    m_activeMaxFileBytes = maxBytes;
                    m_activeMaxFiles = maxFiles;
                    writeBatchOnWriterThread(infoBatch, prioBatch, dropped);
                }

                lk.lock();
                m_writerBusy = false;
                if (m_infoQueue.empty() && m_priorityQueue.empty() && !m_closeRequested)
                    m_diskIdleCv.notify_all();
                continue;
            }

            if (m_closeRequested) {
                m_writerBusy = true;
                lk.unlock();

                closeLogFileOnWriterThread();

                lk.lock();
                m_fileLoggingEnabled = false;
                m_logsDir.clear();
                m_publishedLogDate = QDate();
                m_closeRequested = false;
                m_writerBusy = false;
                m_diskIdleCv.notify_all();
                continue;
            }

            if (m_writerStop)
                break;
        }
    }

    void publishLogDate(const QDate &date)
    {
        m_currentLogDate = date;
        std::lock_guard<std::mutex> lk(m_diskMutex);
        m_publishedLogDate = date;
    }

    void recordWriteFault(const QString &banner)
    {
        {
            std::lock_guard<std::mutex> fg(m_faultMutex);
            m_writeFaultBanner = banner;
        }
        m_writeFault.store(true, std::memory_order_release);
    }

    void hardSyncCurrentFileOnWriterThread()
    {
        if (!m_logFile || !m_logFile->isOpen())
            return;
        const int fd = m_logFile->handle();
        if (fd >= 0)
            agt::fs::flushFileDescriptor(fd);
        {
            std::lock_guard<std::mutex> sg(m_statsMutex);
            m_lastHardSyncThreadId = std::this_thread::get_id();
        }
        m_hardSyncCount.fetch_add(1, std::memory_order_release);
    }

    void closeOpenHandleOnlyOnWriterThread()
    {
        if (m_logFile && m_logFile->isOpen()) {
            m_logFile->flush();
            hardSyncCurrentFileOnWriterThread();
            m_logFile->close();
        }
        m_logFile.reset();
        m_openLogsDir.clear();
        m_currentFileBytes = 0;
        m_currentLogDate = QDate();
        m_openBackoffMs = 0;
        m_openRetryAfter = {};
        m_reopenBackoffMs = 0;
        m_nextReopenAttempt = {};
    }

    void closeLogFileOnWriterThread()
    {
        closeOpenHandleOnlyOnWriterThread();
        m_activeLogsDir.clear();
    }

    QString nextRotatedLogPathOnWriterThread(const QDateTime &now) const
    {
        const QDir dir(m_activeLogsDir);
        const QString stamp = now.toString(QStringLiteral("yyyyMMdd-HHmmss"));
        QString candidate = dir.filePath(QStringLiteral("session-%1.log").arg(stamp));
        int seq = 1;
        while (QFileInfo::exists(candidate))
            candidate = dir.filePath(QStringLiteral("session-%1-%2.log").arg(stamp).arg(seq++));
        return candidate;
    }

    void pruneOldLogFilesOnWriterThread()
    {
        if (m_activeLogsDir.isEmpty())
            return;
        const QDir dir(m_activeLogsDir);
        QFileInfoList files = dir.entryInfoList({QStringLiteral("session-*.log")}, QDir::Files | QDir::NoDotAndDotDot);
        if (files.size() <= m_activeMaxFiles)
            return;

        static const QRegularExpression nameRe(
            QStringLiteral("^session-(\\d{8})(?:-(\\d{6})(?:-(\\d+))?)?\\.log$"));
        auto sortKey = [](const QFileInfo &fi) {
            const QRegularExpressionMatch m = nameRe.match(fi.fileName());
            if (m.hasMatch()) {
                const int dateVal = m.captured(1).toInt();
                const int timeVal = m.captured(2).isEmpty() ? -1 : m.captured(2).toInt();
                const int seqVal = m.captured(3).isEmpty() ? 0 : m.captured(3).toInt();
                return std::make_tuple(1, dateVal, timeVal, seqVal, qint64(0), fi.fileName());
            }
            return std::make_tuple(0, 0, 0, 0, fi.lastModified().toMSecsSinceEpoch(), fi.fileName());
        };
        std::sort(files.begin(), files.end(), [&sortKey](const QFileInfo &a, const QFileInfo &b) {
            return sortKey(a) < sortKey(b);
        });

        const QString activePath = (m_logFile && m_logFile->isOpen())
            ? QFileInfo(m_logFile->fileName()).absoluteFilePath()
            : QString();
        qsizetype remaining = files.size();
        for (const QFileInfo &fi : files) {
            if (remaining <= m_activeMaxFiles)
                break;
            if (!activePath.isEmpty() && fi.absoluteFilePath() == activePath)
                continue;
            if (QFile::remove(fi.absoluteFilePath()))
                --remaining;
        }
    }

    void noteOpenFailureBackoff()
    {
        m_openBackoffMs = (m_openBackoffMs <= 0)
            ? kInitialOpenBackoffMs
            : qMin<int64_t>(m_openBackoffMs * 2, kMaxOpenBackoffMs);
        m_openRetryAfter = std::chrono::steady_clock::now() + std::chrono::milliseconds(m_openBackoffMs);
    }

    void noteReopenBackoff()
    {
        m_reopenBackoffMs = (m_reopenBackoffMs <= 0)
            ? kInitialOpenBackoffMs
            : qMin<int64_t>(m_reopenBackoffMs * 2, kMaxOpenBackoffMs);
        m_nextReopenAttempt = std::chrono::steady_clock::now() + std::chrono::milliseconds(m_reopenBackoffMs);
    }

    bool openCandidateOnWriterThread(const QString &targetPath, const QDate &newDateIfAny)
    {
        auto nextFile = std::make_unique<QFile>(targetPath);
        if (!invokeOpen(*nextFile)) {
            noteOpenFailureBackoff();
            return false;
        }
        if (m_logFile && m_logFile->isOpen()) {
            m_logFile->flush();
            m_logFile->close();
        }
        m_logFile = std::move(nextFile);
        m_openLogsDir = m_activeLogsDir;
        m_currentFileBytes = m_logFile->size();
        if (newDateIfAny.isValid())
            publishLogDate(newDateIfAny);
        m_openBackoffMs = 0;
        m_openRetryAfter = {};
        pruneOldLogFilesOnWriterThread();
        return true;
    }

    bool ensureFileOpenForEntryOnWriterThread(const QDateTime &entryTs, qint64 incomingBytes)
    {
        if (m_activeLogsDir.isEmpty())
            return false;

        // If a previous disable timed out and enableFileLogging switched directories, close stale dir handle first.
        if (m_logFile && m_logFile->isOpen() && m_openLogsDir != m_activeLogsDir)
            closeOpenHandleOnlyOnWriterThread();

        const auto nowSteady = std::chrono::steady_clock::now();
        if (!m_logFile || !m_logFile->isOpen()) {
            if (m_openBackoffMs > 0 && nowSteady < m_openRetryAfter)
                return false;
            const QDate targetDate = entryTs.date();
            QString targetPath = QDir(m_activeLogsDir).filePath(
                QStringLiteral("session-%1.log").arg(targetDate.toString(QStringLiteral("yyyyMMdd"))));
            if (QFileInfo::exists(targetPath) && QFileInfo(targetPath).size() >= m_activeMaxFileBytes)
                targetPath = nextRotatedLogPathOnWriterThread(entryTs);
            return openCandidateOnWriterThread(targetPath, targetDate);
        }

        // Strict monotonic forward-only date rollover (never rotates backwards on NTP/DST jump)
        const bool forwardDateRollover = m_currentLogDate.isValid() && (entryTs.date() > m_currentLogDate);
        const bool sizeRollover = (m_currentFileBytes >= m_activeMaxFileBytes)
            || (m_currentFileBytes > 0 && m_currentFileBytes + incomingBytes > m_activeMaxFileBytes);
        if (!forwardDateRollover && !sizeRollover)
            return true;

        if (m_openBackoffMs > 0 && nowSteady < m_openRetryAfter)
            return true; // Continue appending to existing open file during backoff window

        QString targetPath;
        QDate newDate;
        if (forwardDateRollover) {
            newDate = entryTs.date();
            targetPath = QDir(m_activeLogsDir).filePath(
                QStringLiteral("session-%1.log").arg(newDate.toString(QStringLiteral("yyyyMMdd"))));
            if (QFileInfo::exists(targetPath) && QFileInfo(targetPath).size() >= m_activeMaxFileBytes)
                targetPath = nextRotatedLogPathOnWriterThread(entryTs);
        } else {
            targetPath = nextRotatedLogPathOnWriterThread(entryTs);
        }

        // Open new file BEFORE mutating m_currentLogDate; on failure, keep existing open handle & backoff
        openCandidateOnWriterThread(targetPath, newDate);
        return m_logFile && m_logFile->isOpen();
    }

    bool reopenCurrentFileOnceOnWriterThread()
    {
        if (!m_logFile)
            return false;
        const QString path = m_logFile->fileName();
        if (path.isEmpty())
            return false;
        auto reopened = std::make_unique<QFile>(path);
        if (!invokeOpen(*reopened))
            return false;
        if (m_logFile->isOpen())
            m_logFile->close();
        m_logFile = std::move(reopened);
        m_currentFileBytes = m_logFile->size();
        return true;
    }

    bool writePayloadWithSingleReopen(const QByteArray &bytes)
    {
        if (!m_logFile || !m_logFile->isOpen())
            return false;

        bool reopenedThisLine = false;
        qint64 offset = 0;
        while (offset < bytes.size()) {
            const qint64 written = invokeWrite(*m_logFile, bytes.constData() + offset, bytes.size() - offset);
            if (written > 0) {
                offset += written;
                m_currentFileBytes += written;
                continue;
            }
            const auto nowSteady = std::chrono::steady_clock::now();
            if (reopenedThisLine || (m_reopenBackoffMs > 0 && nowSteady < m_nextReopenAttempt)) {
                recordWriteFault(QStringLiteral("[LogManager] disk write fault (%1): write returned %2")
                                     .arg(m_logFile->fileName())
                                     .arg(written));
                return false;
            }
            reopenedThisLine = true;
            noteReopenBackoff();
            if (!reopenCurrentFileOnceOnWriterThread()) {
                recordWriteFault(QStringLiteral("[LogManager] disk write fault: reopen failed for %1")
                                     .arg(m_logFile->fileName()));
                return false;
            }
        }
        m_reopenBackoffMs = 0;
        m_nextReopenAttempt = {};
        return true;
    }

    bool emitSingleLineOnWriterThread(const QDateTime &ts, const QString &line)
    {
        const QByteArray bytes =
            QStringLiteral("[%1] %2\n")
                .arg(ts.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")), line)
                .toUtf8();
        if (!ensureFileOpenForEntryOnWriterThread(ts, bytes.size()))
            return false;
        return writePayloadWithSingleReopen(bytes);
    }

    void writeBatchOnWriterThread(
        const std::deque<PendingLogEntry> &infoBatch,
        const std::deque<PendingLogEntry> &prioBatch,
        uint64_t droppedCount)
    {
        bool wroteAny = false;
        bool batchHasFatal = false;

        if (droppedCount > 0) {
            QDateTime summaryTs;
            if (!prioBatch.empty() && (infoBatch.empty() || prioBatch.front().seq < infoBatch.front().seq))
                summaryTs = prioBatch.front().timestamp;
            else if (!infoBatch.empty())
                summaryTs = infoBatch.front().timestamp;
            else
                summaryTs = currentNow();
            if (emitSingleLineOnWriterThread(summaryTs, QStringLiteral("[LogManager] dropped %1 lines").arg(droppedCount)))
                wroteAny = true;
            else
                m_droppedCount.fetch_add(droppedCount, std::memory_order_relaxed);
        }

        // O(N) monotonic merge of two already seq-ordered deques
        size_t i = 0;
        size_t p = 0;
        while (i < infoBatch.size() || p < prioBatch.size()) {
            const bool pickInfo = (p >= prioBatch.size())
                || (i < infoBatch.size() && infoBatch[i].seq < prioBatch[p].seq);
            const PendingLogEntry &entry = pickInfo ? infoBatch[i++] : prioBatch[p++];
            if (emitSingleLineOnWriterThread(entry.timestamp, entry.line)) {
                wroteAny = true;
                if (entry.isFatal)
                    batchHasFatal = true;
            }
        }

        if (wroteAny && m_logFile && m_logFile->isOpen()) {
            if (!invokeFlush(*m_logFile)) {
                recordWriteFault(QStringLiteral("[LogManager] disk flush fault (%1): %2")
                                     .arg(m_logFile->fileName(), m_logFile->errorString()));
                noteReopenBackoff();
            } else {
                m_softFlushCount.fetch_add(1, std::memory_order_release);
                if (batchHasFatal)
                    hardSyncCurrentFileOnWriterThread();
            }
        }
    }

    mutable QMutex m_mutex;
    std::deque<QString> m_lines;
    std::atomic<uint64_t> m_ringOps{0};

    mutable QMutex m_secretsMutex;
    QStringList m_registeredSecrets;

    std::mutex m_lifecycleMutex;
    std::atomic<bool> m_fileLoggingActive{false};
    mutable std::mutex m_diskMutex;
    std::condition_variable m_diskCv;
    std::condition_variable m_diskIdleCv;
    std::deque<PendingLogEntry> m_infoQueue;
    std::deque<PendingLogEntry> m_priorityQueue;
    uint64_t m_nextSeq = 0;
    qint64 m_queuedBytes = 0;
    size_t m_maxDiskQueueEntries = kMaxDiskQueueEntries;
    qint64 m_maxDiskQueueBytes = kMaxDiskQueueBytes;
    std::atomic<uint64_t> m_droppedCount{0};
    std::thread m_writerThread;
    bool m_writerStop = false;
    bool m_writerBusy = false;
    bool m_fileLoggingEnabled = false;
    bool m_acceptingDiskLogs = false;
    bool m_closeRequested = false;
    QString m_logsDir;
    QDate m_publishedLogDate;
    qint64 m_maxFileBytes = 5 * 1024 * 1024;
    int m_maxFiles = 7;

    // Writer-thread-only state (never touched outside writerLoop)
    std::unique_ptr<QFile> m_logFile;
    QString m_activeLogsDir;
    QString m_openLogsDir;
    QDate m_currentLogDate;
    qint64 m_currentFileBytes = 0;
    qint64 m_activeMaxFileBytes = 5 * 1024 * 1024;
    int m_activeMaxFiles = 7;
    int64_t m_openBackoffMs = 0;
    std::chrono::steady_clock::time_point m_openRetryAfter{};
    int64_t m_reopenBackoffMs = 0;
    std::chrono::steady_clock::time_point m_nextReopenAttempt{};

    // Non-reentrant fault state & observability counters
    std::atomic<bool> m_writeFault{false};
    mutable std::mutex m_faultMutex;
    QString m_writeFaultBanner;
    std::atomic<uint64_t> m_softFlushCount{0};
    std::atomic<uint64_t> m_hardSyncCount{0};
    mutable std::mutex m_statsMutex;
    std::thread::id m_lastHardSyncThreadId{};

    // Test hooks (guarded by m_hookMutex)
    mutable std::mutex m_hookMutex;
    std::function<QDateTime()> m_clockHook;
    std::function<qint64(QFile &, const char *, qint64)> m_writeHook;
    std::function<bool(QFile &)> m_openHook;
    std::function<bool(QFile &)> m_flushHook;
};
