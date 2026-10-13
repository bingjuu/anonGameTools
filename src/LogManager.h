#pragma once
#include <QMutex>
#include <QObject>
#include <QStringList>

// 运行日志汇总点：任何线程都可 addLog。
// 信号在锁外发出；GUI 端用默认连接接收，来自工作线程时 Qt 自动排队到 GUI 线程。
class LogManager : public QObject
{
    Q_OBJECT
public:
    static LogManager &instance()
    {
        static LogManager hub;
        return hub;
    }

    void addLog(const QString &line)
    {
        {
            QMutexLocker guard(&m_mutex);
            m_lines.append(line);
            if (m_lines.size() > kKeptLines) m_lines.removeFirst(); // 只保留最近的行，供窗口重放
        }
        emit newLogAvailable(line);
    }

    QStringList getHistory() const
    {
        QMutexLocker guard(&m_mutex);
        return m_lines;
    }

    void clear()
    {
        {
            QMutexLocker guard(&m_mutex);
            m_lines.clear();
        }
        emit logsCleared();
    }

signals:
    void newLogAvailable(const QString &line);
    void logsCleared();

private:
    LogManager() = default;
    static constexpr qsizetype kKeptLines = 3000;
    mutable QMutex m_mutex;
    QStringList m_lines;
};
