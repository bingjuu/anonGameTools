#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include <QObject>
#include <QString>
#include <QtGlobal>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class QTimer;
struct RgssBridgeSharedState;

// Host-side manager for 32-bit RPG Maker XP / VX / VX Ace live translation hook (rgss_bridge_x86.dll).
// Communicates via 1024-byte shared memory Local\anonGameTools_rgss_<pid> and reuses speedhack_inject_x86.exe.
class RgssLiveBridge : public QObject
{
    Q_OBJECT
public:
    explicit RgssLiveBridge(QObject *parent = nullptr);
    ~RgssLiveBridge() override;

    static QString sharedMemoryName(qint64 pid);
    static QString rgssDir();
    static QString resolveRgssDllName(const QString &gameDir);

    bool attach(qint64 pid,
                const QString &gameDir,
                quint16 serverPort,
                const QString &sessionId,
                const QString &translationToken,
                bool initiallyEnabled,
                bool hasAntiCheat,
                QString *errorOut = nullptr);

    void attachAsync(qint64 pid,
                     const QString &gameDir,
                     quint16 serverPort,
                     const QString &sessionId,
                     const QString &translationToken,
                     bool initiallyEnabled,
                     bool hasAntiCheat,
                     std::function<void(bool ok, const QString &error)> onDone = {});

    void setEnabled(bool enabled);
    bool isEnabled() const;
    bool isAttached(qint64 pid = 0) const;
    bool isAttaching() const { return m_attaching.load(std::memory_order_acquire); }
    bool isHooksReady() const;
    qint64 pid() const { return m_pid; }
    int errorCode() const;
    int cacheHits() const;
    int translatedCount() const;
    void detach(qint64 pid = 0);
    void detachAsync(qint64 pid = 0);

signals:
    void hooksReadyChanged(qint64 pid, bool ready);
    void detached(qint64 pid);

private:
    void pollStatus();
    static bool attachWorkerSync(qint64 pid,
                                 const QString &rgssDllDir,
                                 const QString &injectorExe,
                                 const QString &gameDir,
                                 quint16 serverPort,
                                 const QString &sessionId,
                                 const QString &translationToken,
                                 bool initiallyEnabled,
                                 const std::atomic<bool> &cancelFlag,
                                 void **mappingOut,
                                 RgssBridgeSharedState **viewOut,
                                 QString *errorOut);
    void joinAsyncWorkers();

    qint64 m_pid = 0;
    qint64 m_pendingAttachPid = 0;
    void *m_mappingHandle = nullptr;
    RgssBridgeSharedState *m_view = nullptr;
    QTimer *m_readyTimer = nullptr;
    bool m_lastHooksReady = false;
    int m_pollTicks = 0;
    std::atomic<quint64> m_attachGen{0};
    std::atomic<bool> m_attaching{false};
    std::shared_ptr<std::atomic<bool>> m_activeAttachCancel;
    std::atomic<bool> m_destroying{false};
    std::mutex m_workerMutex;
    std::thread m_attachThread;
    std::vector<std::thread> m_drainThreads;
};
