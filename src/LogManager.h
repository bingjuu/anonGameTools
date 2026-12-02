#pragma once
#include <QMutex>
#include <QObject>
#include <QStringList>
#include <atomic>
#include <cstdint>
#include <deque>

// 运行日志汇总点：任何线程都可 addLog。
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

    void addLog(const QString &line)
    {
        {
            QMutexLocker guard(&m_mutex);
            m_lines.push_back(line);
            uint64_t ops = 1;
            if (static_cast<qsizetype>(m_lines.size()) > kKeptLines) {
                m_lines.pop_front(); // O(1) 环形淘汰最早的行，供窗口重放
                ++ops;
            }
            m_ringOps.fetch_add(ops, std::memory_order_relaxed);
        }
        emit newLogAvailable(line);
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
    LogManager() = default;
    mutable QMutex m_mutex;
    std::deque<QString> m_lines;
    std::atomic<uint64_t> m_ringOps{0};
};
