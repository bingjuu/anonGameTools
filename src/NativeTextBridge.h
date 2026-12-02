#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include <QObject>
#include <QString>
#include <QtGlobal>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct NativeTextSharedState;

// Host-side manager for universal in-place Win32 GDI/DirectWrite text translation hooks
// (native_text_bridge_x64.dll & native_text_bridge_x86.dll).
// Communicates via 1024-byte shared memory Local\anonGameTools_ntext_<pid>.
// Zero external floating subtitle window / zero graphics overlay.
class NativeTextBridge : public QObject
{
    Q_OBJECT
public:
    explicit NativeTextBridge(QObject *parent = nullptr);
    ~NativeTextBridge() override;

    static constexpr uint32_t kDefaultSyncWaitMs = 1200;
    static constexpr uint32_t kMaxSyncWaitMs = 5000;

    static QString sharedMemoryName(qint64 pid);
    static QString nativeTextDir();

    bool attach(qint64 pid,
                quint16 serverPort,
                const QString &sessionId,
                const QString &translationToken,
                bool initiallyEnabled,
                bool hasAntiCheat,
                uint32_t syncWaitMs = kDefaultSyncWaitMs,
                bool charsetPatch = true,
                QString *errorOut = nullptr);

    void attachAsync(qint64 pid,
                     quint16 serverPort,
                     const QString &sessionId,
                     const QString &translationToken,
                     bool initiallyEnabled,
                     bool hasAntiCheat,
                     uint32_t syncWaitMs = kDefaultSyncWaitMs,
                     bool charsetPatch = true,
                     std::function<void(bool ok, const QString &error)> onDone = {});

    void setEnabled(bool enabled);
    void setSyncWaitMs(uint32_t ms);
    void setCharsetPatch(bool enabled);

    bool isEnabled() const;
    bool isAttached(qint64 pid = 0) const;
    bool isAttaching() const { return m_attaching.load(std::memory_order_acquire); }
    bool isHooksReady() const;
    qint64 pid() const { return m_pid; }
    int cacheHits() const;
    int translatedCount() const;
    int errorCode() const;
    void detach(qint64 pid = 0);
    void detachAsync(qint64 pid = 0);

signals:
    void hooksReadyChanged(qint64 pid, bool ready);
    void detached(qint64 pid);

private:
    static bool injectX64(qint64 pid, const QString &dllPath, QString *errorOut);
    static bool injectX86(qint64 pid, const QString &dllPath, QString *errorOut);
    static bool attachWorkerSync(qint64 pid,
                                 const QString &dllDir,
                                 quint16 serverPort,
                                 const QString &sessionId,
                                 const QString &translationToken,
                                 bool initiallyEnabled,
                                 uint32_t syncWaitMs,
                                 bool charsetPatch,
                                 const std::atomic<bool> &cancelFlag,
                                 void **mappingOut,
                                 NativeTextSharedState **viewOut,
                                 QString *errorOut);
    void joinAsyncWorkers();

    qint64 m_pid = 0;
    qint64 m_pendingAttachPid = 0;
    void *m_mappingHandle = nullptr;
    NativeTextSharedState *m_view = nullptr;
    std::atomic<quint64> m_attachGen{0};
    std::atomic<bool> m_attaching{false};
    std::shared_ptr<std::atomic<bool>> m_activeAttachCancel;
    std::atomic<bool> m_destroying{false};
    std::mutex m_workerMutex;
    std::thread m_attachThread;
    std::vector<std::thread> m_drainThreads;
};
