#pragma once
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
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <tuple>

// 运行日志汇总点：任何线程都可 addLog。
// 入口全路径脱敏（内存环 / GUI / run_log.txt / session-*.log）；文件落盘由单后台写线程批量异步完成。
// 信号在锁外发出；GUI 端用默认连接接收，来自工作线程时 Qt 自动排队到 GUI 线程。
class LogManager : public QObject
{
    Q_OBJECT
public:
    static constexpr qsizetype kKeptLines = 3000;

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
        disableFileLogging();
        if (logsDir.trimmed().isEmpty())
            return;

        QDir dir(logsDir);
        if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
            return;

        std::lock_guard<std::mutex> lk(m_diskMutex);
        m_logsDir = dir.absolutePath();
        m_maxFileBytes = qMax<qint64>(1, maxFileBytes);
        m_maxFiles = qMax(1, maxFiles);

        const QDateTime now = QDateTime::currentDateTime();
        m_currentLogDate = now.date();
        QString targetPath = dir.filePath(
            QStringLiteral("session-%1.log").arg(m_currentLogDate.toString(QStringLiteral("yyyyMMdd"))));
        if (QFileInfo::exists(targetPath) && QFileInfo(targetPath).size() >= m_maxFileBytes)
            targetPath = nextRotatedLogPathLocked(now);

        m_logFile.setFileName(targetPath);
        if (!m_logFile.open(QIODevice::WriteOnly | QIODevice::Append)) {
            m_logsDir.clear();
            return;
        }
        m_currentFileBytes = m_logFile.size();
        m_fileLoggingEnabled = true;
        m_acceptingDiskLogs = true;
        pruneOldLogFilesLocked();
        if (!m_writerThread.joinable()) {
            m_writerStop = false;
            m_writerThread = std::thread(&LogManager::writerLoop, this);
        }
        m_fileLoggingActive.store(true, std::memory_order_release);
    }

    void flushFileLogging()
    {
        std::unique_lock<std::mutex> lk(m_diskMutex);
        m_diskIdleCv.wait(lk, [this] { return m_diskQueue.empty() && !m_writerBusy; });
    }

    void disableFileLogging()
    {
        // Stop accepting new disk log entries BEFORE waiting for the queue to drain so drain is strictly bounded.
        m_fileLoggingActive.store(false, std::memory_order_release);
        std::unique_lock<std::mutex> lk(m_diskMutex);
        m_acceptingDiskLogs = false;
        m_diskIdleCv.wait(lk, [this] { return m_diskQueue.empty() && !m_writerBusy; });
        closeLogFileLocked();
    }

    void addLog(const QString &line)
    {
        const QString sanitized = redactSecrets(line);
        {
            QMutexLocker guard(&m_mutex);
            m_lines.push_back(sanitized);
            uint64_t ops = 1;
            if (static_cast<qsizetype>(m_lines.size()) > kKeptLines) {
                m_lines.pop_front(); // O(1) 环形淘汰最早的行，供窗口重放
                ++ops;
            }
            m_ringOps.fetch_add(ops, std::memory_order_relaxed);
        }
        if (m_fileLoggingActive.load(std::memory_order_acquire)) {
            bool notify = false;
            {
                std::lock_guard<std::mutex> lk(m_diskMutex);
                if (m_acceptingDiskLogs) {
                    m_diskQueue.push_back({QDateTime::currentDateTime(), sanitized});
                    notify = true;
                }
            }
            if (notify)
                m_diskCv.notify_one();
        }
        emit newLogAvailable(sanitized);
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
        QDateTime timestamp;
        QString line;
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

    void writerLoop()
    {
        std::unique_lock<std::mutex> lk(m_diskMutex);
        for (;;) {
            m_diskCv.wait(lk, [this] { return m_writerStop || !m_diskQueue.empty(); });
            if (m_diskQueue.empty()) {
                if (m_writerStop)
                    break;
                continue;
            }
            std::deque<PendingLogEntry> batch;
            batch.swap(m_diskQueue);
            m_writerBusy = true;
            const bool enabled = m_fileLoggingEnabled;
            lk.unlock();

            if (enabled)
                writeBatchOnWriterThread(batch);

            lk.lock();
            m_writerBusy = false;
            if (m_diskQueue.empty())
                m_diskIdleCv.notify_all();
        }
    }

    void writeBatchOnWriterThread(const std::deque<PendingLogEntry> &batch)
    {
        bool wroteAny = false;
        for (const PendingLogEntry &entry : batch) {
            const QByteArray bytes =
                QStringLiteral("[%1] %2\n")
                    .arg(entry.timestamp.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")), entry.line)
                    .toUtf8();
            if (!m_logFile.isOpen()
                || entry.timestamp.date() != m_currentLogDate
                || m_currentFileBytes >= m_maxFileBytes
                || (m_currentFileBytes > 0 && m_currentFileBytes + bytes.size() > m_maxFileBytes)) {
                rotateLogFileLocked(entry.timestamp);
            }
            if (!m_logFile.isOpen())
                break;
            const qint64 written = m_logFile.write(bytes);
            if (written > 0) {
                m_currentFileBytes += written;
                wroteAny = true;
            }
        }
        if (wroteAny && m_logFile.isOpen())
            m_logFile.flush();
    }

    void closeLogFileLocked()
    {
        m_acceptingDiskLogs = false;
        m_fileLoggingEnabled = false;
        if (m_logFile.isOpen()) {
            m_logFile.flush();
            m_logFile.close();
        }
        m_currentFileBytes = 0;
        m_logsDir.clear();
    }

    QString nextRotatedLogPathLocked(const QDateTime &now) const
    {
        const QDir dir(m_logsDir);
        const QString stamp = now.toString(QStringLiteral("yyyyMMdd-HHmmss"));
        QString candidate = dir.filePath(QStringLiteral("session-%1.log").arg(stamp));
        int seq = 1;
        while (QFileInfo::exists(candidate))
            candidate = dir.filePath(QStringLiteral("session-%1-%2.log").arg(stamp).arg(seq++));
        return candidate;
    }

    void pruneOldLogFilesLocked()
    {
        if (m_logsDir.isEmpty())
            return;
        const QDir dir(m_logsDir);
        QFileInfoList files = dir.entryInfoList({QStringLiteral("session-*.log")}, QDir::Files | QDir::NoDotAndDotDot);
        if (files.size() <= m_maxFiles)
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

        const QString activePath = m_logFile.isOpen() ? QFileInfo(m_logFile.fileName()).absoluteFilePath() : QString();
        qsizetype remaining = files.size();
        for (const QFileInfo &fi : files) {
            if (remaining <= m_maxFiles)
                break;
            if (!activePath.isEmpty() && fi.absoluteFilePath() == activePath)
                continue;
            if (QFile::remove(fi.absoluteFilePath()))
                --remaining;
        }
    }

    void rotateLogFileLocked(const QDateTime &now)
    {
        if (m_logFile.isOpen()) {
            m_logFile.flush();
            m_logFile.close();
        }
        m_currentFileBytes = 0;

        QString targetPath;
        if (now.date() != m_currentLogDate) {
            m_currentLogDate = now.date();
            targetPath = QDir(m_logsDir).filePath(
                QStringLiteral("session-%1.log").arg(m_currentLogDate.toString(QStringLiteral("yyyyMMdd"))));
            if (QFileInfo::exists(targetPath) && QFileInfo(targetPath).size() >= m_maxFileBytes)
                targetPath = nextRotatedLogPathLocked(now);
        } else {
            targetPath = nextRotatedLogPathLocked(now);
        }

        m_logFile.setFileName(targetPath);
        if (!m_logFile.open(QIODevice::WriteOnly | QIODevice::Append)) {
            return;
        }
        m_currentFileBytes = m_logFile.size();
        pruneOldLogFilesLocked();
    }

    mutable QMutex m_mutex;
    std::deque<QString> m_lines;
    std::atomic<uint64_t> m_ringOps{0};

    mutable QMutex m_secretsMutex;
    QStringList m_registeredSecrets;

    std::atomic<bool> m_fileLoggingActive{false};
    std::mutex m_diskMutex;
    std::condition_variable m_diskCv;
    std::condition_variable m_diskIdleCv;
    std::deque<PendingLogEntry> m_diskQueue;
    std::thread m_writerThread;
    bool m_writerStop = false;
    bool m_writerBusy = false;
    bool m_fileLoggingEnabled = false;
    bool m_acceptingDiskLogs = false;
    QString m_logsDir;
    QDate m_currentLogDate;
    QFile m_logFile;
    qint64 m_currentFileBytes = 0;
    qint64 m_maxFileBytes = 5 * 1024 * 1024;
    int m_maxFiles = 7;
};
