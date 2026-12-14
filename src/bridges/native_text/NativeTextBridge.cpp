// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/NativeTextBridge.h"
#include "foundation/DllInjector.h"
#include "foundation/ProcessSupervisor.h"
#include "bridges/native_text/native_text_shared.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QThread>

#include <algorithm>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

using agt::proc::isProcessAliveWin32;

namespace {

void copyBoundedUtf8(char *dst, size_t dstCap, const QString &src)
{
    if (!dst || dstCap == 0) return;
    std::memset(dst, 0, dstCap);
    const QByteArray bytes = src.toUtf8();
    const size_t n = qMin(static_cast<size_t>(bytes.size()), dstCap - 1);
    if (n > 0) {
        std::memcpy(dst, bytes.constData(), n);
    }
    dst[n] = '\0';
}

uint32_t clampSyncWait(uint32_t ms)
{
    return std::min<uint32_t>(ms, NativeTextBridge::kMaxSyncWaitMs);
}

void drainAndCloseMapping(qint64 detachedPid, void *mappingHandle, NativeTextSharedState *view)
{
    if (view) {
        if (detachedPid > 0 && isProcessAliveWin32(detachedPid)) {
            QElapsedTimer deadline;
            deadline.start();
            while (InterlockedCompareExchange(&view->hooksReadyFlag, 0, 0) != 0 && deadline.elapsed() < 800) {
                if (!isProcessAliveWin32(detachedPid)) break;
                Sleep(10);
            }
        }
        UnmapViewOfFile(view);
    }
    if (mappingHandle) {
        CloseHandle(static_cast<HANDLE>(mappingHandle));
    }
    if (detachedPid > 0 && isProcessAliveWin32(detachedPid)) {
        const std::wstring mapNameW = NativeTextBridge::sharedMemoryName(detachedPid).toStdWString();
        QElapsedTimer handleDrain;
        handleDrain.start();
        while (handleDrain.elapsed() < 400) {
            HANDLE probe = OpenFileMappingW(FILE_MAP_READ, FALSE, mapNameW.c_str());
            if (!probe) break;
            CloseHandle(probe);
            Sleep(10);
        }
        Sleep(25);
    }
}

} // namespace

NativeTextBridge::NativeTextBridge(QObject *parent)
    : QObject(parent)
{
}

NativeTextBridge::~NativeTextBridge()
{
    m_destroying.store(true, std::memory_order_release);
    if (m_activeAttachCancel) {
        m_activeAttachCancel->store(true, std::memory_order_release);
    }
    detach(0);
    joinAsyncWorkers();
}

void NativeTextBridge::joinAsyncWorkers()
{
    std::thread attachThread;
    std::vector<std::thread> drainThreads;
    {
        std::lock_guard<std::mutex> lk(m_workerMutex);
        attachThread = std::move(m_attachThread);
        drainThreads.swap(m_drainThreads);
    }
    if (attachThread.joinable())
        attachThread.join();
    for (std::thread &t : drainThreads) {
        if (t.joinable())
            t.join();
    }
}

QString NativeTextBridge::sharedMemoryName(qint64 pid)
{
    return QStringLiteral("Local\\anonGameTools_ntext_%1").arg(pid);
}

QString NativeTextBridge::nativeTextDir()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("native_text"));
}

bool NativeTextBridge::attachWorkerSync(qint64 pid,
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
                                        QString *errorOut)
{
    *mappingOut = nullptr;
    *viewOut = nullptr;

    bool archOk = false;
    const bool isX86 = agt::proc::isTargetWow64X86(pid, &archOk);
    if (!archOk) {
        if (errorOut) *errorOut = QStringLiteral("Cannot query target process architecture (pid %1)").arg(pid);
        return false;
    }

    const QString dllPath = QDir::toNativeSeparators(
        QDir(dllDir).filePath(isX86 ? QStringLiteral("native_text_bridge_x86.dll")
                                    : QStringLiteral("native_text_bridge_x64.dll")));
    if (!QFileInfo::exists(dllPath)) {
        if (errorOut) *errorOut = QStringLiteral("Missing native text hook DLL: %1").arg(dllPath);
        return false;
    }

    const QString mapName = sharedMemoryName(pid);
    const std::wstring mapNameW = mapName.toStdWString();
    HANDLE hMap = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(sizeof(NativeTextSharedState)),
        mapNameW.c_str());
    if (!hMap) {
        if (errorOut) *errorOut = QStringLiteral("CreateFileMappingW failed (win32=%1)").arg(GetLastError());
        return false;
    }
    const bool alreadyExists = (GetLastError() == ERROR_ALREADY_EXISTS);

    // Never memset over an already-existing section: signal unload, drop our handle, and wait boundedly
    // until all prior kernel handles close and CreateFileMappingW creates a brand-new section.
    if (alreadyExists) {
        if (auto *existingView = static_cast<NativeTextSharedState *>(
                MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NativeTextSharedState)))) {
            if (existingView->magic == kNativeTextMagic && existingView->version == kNativeTextVersion) {
                InterlockedExchange(&existingView->unloadFlag, 1);
            }
            UnmapViewOfFile(existingView);
        }
        CloseHandle(hMap);
        hMap = nullptr;

        QElapsedTimer drainWait;
        drainWait.start();
        while (drainWait.elapsed() < 500 && !cancelFlag.load(std::memory_order_acquire)) {
            HANDLE nextMap = CreateFileMappingW(
                INVALID_HANDLE_VALUE,
                nullptr,
                PAGE_READWRITE,
                0,
                static_cast<DWORD>(sizeof(NativeTextSharedState)),
                mapNameW.c_str());
            if (!nextMap) {
                if (errorOut) *errorOut = QStringLiteral("CreateFileMappingW failed (win32=%1)").arg(GetLastError());
                return false;
            }
            if (GetLastError() != ERROR_ALREADY_EXISTS) {
                hMap = nextMap;
                break;
            }
            CloseHandle(nextMap);
            if (!isProcessAliveWin32(pid)) break;
            Sleep(10);
        }
        if (!hMap) {
            if (errorOut) {
                *errorOut = cancelFlag.load(std::memory_order_acquire)
                    ? QStringLiteral("Cancelled")
                    : QStringLiteral("Previous native text bridge instance is still active or unloading");
            }
            return false;
        }
    }

    if (cancelFlag.load(std::memory_order_acquire)) {
        CloseHandle(hMap);
        if (errorOut) *errorOut = QStringLiteral("Cancelled");
        return false;
    }

    auto *view = static_cast<NativeTextSharedState *>(
        MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NativeTextSharedState)));
    if (!view) {
        const DWORD err = GetLastError();
        CloseHandle(hMap);
        if (errorOut) *errorOut = QStringLiteral("MapViewOfFile failed (win32=%1)").arg(err);
        return false;
    }

    std::memset(view, 0, sizeof(NativeTextSharedState));
    view->magic = kNativeTextMagic;
    view->version = kNativeTextVersion;
    view->serverPort = serverPort;
    InterlockedExchange(&view->enabledFlag, initiallyEnabled ? 1 : 0);
    InterlockedExchange(&view->unloadFlag, 0);
    InterlockedExchange(&view->hooksReadyFlag, 0);
    InterlockedExchange(&view->syncWaitMs, static_cast<LONG>(clampSyncWait(syncWaitMs)));
    InterlockedExchange(&view->charsetPatchFlag, charsetPatch ? 1 : 0);
    InterlockedExchange(&view->errorCode, 0);
    InterlockedExchange(&view->cacheHits, 0);
    InterlockedExchange(&view->translatedCount, 0);
    copyBoundedUtf8(view->sessionId, sizeof(view->sessionId), sessionId);
    copyBoundedUtf8(view->translationToken, sizeof(view->translationToken), translationToken);
    view->hostPid = static_cast<uint32_t>(GetCurrentProcessId());

    const QString x86Helper = isX86
        ? QDir::toNativeSeparators(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("speedhack/speedhack_inject_x86.exe")))
        : QString();
    const bool injected = agt::inject::injectDll(pid, isX86, dllPath, errorOut, x86Helper);
    if (!injected) {
        InterlockedExchange(&view->unloadFlag, 1);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        return false;
    }

    // Wait boundedly (up to 1500ms) for initAndWatchThread to install GDI/DirectWrite hooks
    QElapsedTimer readyWait;
    readyWait.start();
    while (InterlockedCompareExchange(&view->hooksReadyFlag, 0, 0) == 0
           && InterlockedCompareExchange(&view->errorCode, 0, 0) == 0
           && readyWait.elapsed() < 1500
           && !cancelFlag.load(std::memory_order_acquire)) {
        if (!isProcessAliveWin32(pid)) break;
        Sleep(5);
    }

    const LONG readyFlag = InterlockedCompareExchange(&view->hooksReadyFlag, 0, 0);
    const LONG errCode = InterlockedCompareExchange(&view->errorCode, 0, 0);
    if (readyFlag == 0 || cancelFlag.load(std::memory_order_acquire)) {
        InterlockedExchange(&view->unloadFlag, 1);
        QElapsedTimer cleanupWait;
        cleanupWait.start();
        while (InterlockedCompareExchange(&view->hooksReadyFlag, 0, 0) != 0 && cleanupWait.elapsed() < 300) {
            if (!isProcessAliveWin32(pid)) break;
            Sleep(10);
        }
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        if (errorOut) {
            *errorOut = cancelFlag.load(std::memory_order_acquire)
                ? QStringLiteral("Cancelled")
                : QStringLiteral("Native text hook DLL loaded but failed to activate hooks (errCode=%1)")
                      .arg(static_cast<int>(errCode));
        }
        return false;
    }

    *mappingOut = hMap;
    *viewOut = view;
    return true;
}

bool NativeTextBridge::attach(qint64 pid,
                              quint16 serverPort,
                              const QString &sessionId,
                              const QString &translationToken,
                              bool initiallyEnabled,
                              bool hasAntiCheat,
                              uint32_t syncWaitMs,
                              bool charsetPatch,
                              QString *errorOut)
{
    if (hasAntiCheat) {
        if (errorOut) *errorOut = QStringLiteral("Anti-cheat detected; native text hook refused");
        return false;
    }
    if (pid <= 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid target PID");
        return false;
    }

    m_attachGen.fetch_add(1, std::memory_order_acq_rel);
    if (m_activeAttachCancel) {
        m_activeAttachCancel->store(true, std::memory_order_release);
        m_activeAttachCancel.reset();
    }
    m_pendingAttachPid = 0;
    m_attaching.store(false, std::memory_order_release);
    joinAsyncWorkers();

    if (m_pid == pid && m_view) {
        if (isProcessAliveWin32(pid) && InterlockedCompareExchange(&m_view->unloadFlag, 0, 0) == 0) {
            m_view->serverPort = serverPort;
            copyBoundedUtf8(m_view->sessionId, sizeof(m_view->sessionId), sessionId);
            copyBoundedUtf8(m_view->translationToken, sizeof(m_view->translationToken), translationToken);
            setSyncWaitMs(syncWaitMs);
            setCharsetPatch(charsetPatch);
            setEnabled(initiallyEnabled);
            return true;
        }
        detach(0);
    } else if (m_pid != 0) {
        detach(0);
    }

    void *hMap = nullptr;
    NativeTextSharedState *view = nullptr;
    const std::atomic<bool> noCancel{false};
    if (!attachWorkerSync(pid, nativeTextDir(), serverPort, sessionId, translationToken,
                          initiallyEnabled, syncWaitMs, charsetPatch, noCancel, &hMap, &view, errorOut)) {
        return false;
    }

    m_pid = pid;
    m_mappingHandle = hMap;
    m_view = view;
    emit hooksReadyChanged(m_pid, true);
    return true;
}

void NativeTextBridge::attachAsync(qint64 pid,
                                   quint16 serverPort,
                                   const QString &sessionId,
                                   const QString &translationToken,
                                   bool initiallyEnabled,
                                   bool hasAntiCheat,
                                   uint32_t syncWaitMs,
                                   bool charsetPatch,
                                   std::function<void(bool ok, const QString &error)> onDone)
{
    if (hasAntiCheat) {
        if (onDone) {
            QMetaObject::invokeMethod(this, [onDone = std::move(onDone)]() {
                onDone(false, QStringLiteral("Anti-cheat detected; native text hook refused"));
            }, Qt::QueuedConnection);
        }
        return;
    }
    if (pid <= 0) {
        if (onDone) {
            QMetaObject::invokeMethod(this, [onDone = std::move(onDone)]() {
                onDone(false, QStringLiteral("Invalid target PID"));
            }, Qt::QueuedConnection);
        }
        return;
    }

    if (m_pid == pid && m_view) {
        if (isProcessAliveWin32(pid) && InterlockedCompareExchange(&m_view->unloadFlag, 0, 0) == 0) {
            m_view->serverPort = serverPort;
            copyBoundedUtf8(m_view->sessionId, sizeof(m_view->sessionId), sessionId);
            copyBoundedUtf8(m_view->translationToken, sizeof(m_view->translationToken), translationToken);
            setSyncWaitMs(syncWaitMs);
            setCharsetPatch(charsetPatch);
            setEnabled(initiallyEnabled);
            if (onDone) {
                QMetaObject::invokeMethod(this, [onDone = std::move(onDone)]() {
                    onDone(true, QString());
                }, Qt::QueuedConnection);
            }
            return;
        }
    }

    if (m_activeAttachCancel) {
        m_activeAttachCancel->store(true, std::memory_order_release);
    }
    if (m_pid != 0 || m_view || m_mappingHandle || m_pendingAttachPid != 0) {
        detachAsync(0);
    }

    const quint64 gen = m_attachGen.fetch_add(1, std::memory_order_acq_rel) + 1;
    auto myCancel = std::make_shared<std::atomic<bool>>(false);
    m_activeAttachCancel = myCancel;
    m_pendingAttachPid = pid;

    std::thread prevAttach;
    {
        std::lock_guard<std::mutex> lk(m_workerMutex);
        if (m_attachThread.joinable()) {
            prevAttach = std::move(m_attachThread);
        }
    }
    m_attaching.store(true, std::memory_order_release);

    const QString dllDir = nativeTextDir();
    QPointer<NativeTextBridge> self(this);
    std::thread worker([this, self, prevAttach = std::move(prevAttach), myCancel, gen, pid, dllDir, serverPort,
                        sessionId, translationToken, initiallyEnabled, syncWaitMs, charsetPatch,
                        onDone = std::move(onDone)]() mutable {
        if (prevAttach.joinable())
            prevAttach.join();

        void *hMap = nullptr;
        NativeTextSharedState *view = nullptr;
        QString err;
        const bool ok = !m_destroying.load(std::memory_order_acquire)
            && !myCancel->load(std::memory_order_acquire)
            && attachWorkerSync(pid, dllDir, serverPort, sessionId, translationToken,
                                initiallyEnabled, syncWaitMs, charsetPatch, *myCancel,
                                &hMap, &view, &err);

        if (m_destroying.load(std::memory_order_acquire) || gen != m_attachGen.load(std::memory_order_acquire)) {
            if (ok && view) {
                InterlockedExchange(&view->enabledFlag, 0);
                InterlockedExchange(&view->unloadFlag, 1);
                drainAndCloseMapping(pid, hMap, view);
            }
            if (!m_destroying.load(std::memory_order_acquire) && onDone) {
                QMetaObject::invokeMethod(this, [self, onDone = std::move(onDone)]() {
                    if (self) onDone(false, QStringLiteral("Cancelled"));
                }, Qt::QueuedConnection);
            }
            return;
        }

        QMetaObject::invokeMethod(this, [this, self, myCancel, gen, pid, hMap, view, ok, err,
                                          onDone = std::move(onDone)]() {
            if (!self || m_destroying.load(std::memory_order_acquire) || gen != m_attachGen.load(std::memory_order_acquire)) {
                if (ok && view) {
                    InterlockedExchange(&view->enabledFlag, 0);
                    InterlockedExchange(&view->unloadFlag, 1);
                    std::lock_guard<std::mutex> lk(m_workerMutex);
                    m_drainThreads.emplace_back([pid, hMap, view]() {
                        drainAndCloseMapping(pid, hMap, view);
                    });
                }
                if (self && onDone) onDone(false, QStringLiteral("Cancelled"));
                return;
            }
            m_pendingAttachPid = 0;
            if (m_activeAttachCancel == myCancel) {
                m_activeAttachCancel.reset();
            }
            m_attaching.store(false, std::memory_order_release);
            if (!ok) {
                if (onDone) onDone(false, err);
                return;
            }
            m_pid = pid;
            m_mappingHandle = hMap;
            m_view = view;
            emit hooksReadyChanged(m_pid, true);
            if (onDone) onDone(true, QString());
        }, Qt::QueuedConnection);
    });

    std::lock_guard<std::mutex> lk(m_workerMutex);
    m_attachThread = std::move(worker);
}

void NativeTextBridge::setEnabled(bool enabled)
{
    if (!m_view) return;
    InterlockedExchange(&m_view->enabledFlag, enabled ? 1 : 0);
}

void NativeTextBridge::setSyncWaitMs(uint32_t ms)
{
    if (!m_view) return;
    InterlockedExchange(&m_view->syncWaitMs, static_cast<LONG>(clampSyncWait(ms)));
}

void NativeTextBridge::setCharsetPatch(bool enabled)
{
    if (!m_view) return;
    InterlockedExchange(&m_view->charsetPatchFlag, enabled ? 1 : 0);
}

bool NativeTextBridge::isEnabled() const
{
    if (!m_view) return false;
    return InterlockedCompareExchange(&m_view->unloadFlag, 0, 0) == 0
        && InterlockedCompareExchange(&m_view->enabledFlag, 0, 0) != 0;
}

bool NativeTextBridge::isAttached(qint64 pid) const
{
    if (!m_view || m_pid <= 0) return false;
    if (pid > 0 && m_pid != pid) return false;
    return true;
}

bool NativeTextBridge::isHooksReady() const
{
    if (!m_view) return false;
    return InterlockedCompareExchange(&m_view->hooksReadyFlag, 0, 0) != 0;
}

int NativeTextBridge::cacheHits() const
{
    if (!m_view) return 0;
    return static_cast<int>(InterlockedCompareExchange(&m_view->cacheHits, 0, 0));
}

int NativeTextBridge::translatedCount() const
{
    if (!m_view) return 0;
    return static_cast<int>(InterlockedCompareExchange(&m_view->translatedCount, 0, 0));
}

int NativeTextBridge::errorCode() const
{
    if (!m_view) return 0;
    return static_cast<int>(InterlockedCompareExchange(&m_view->errorCode, 0, 0));
}

void NativeTextBridge::detach(qint64 pid)
{
    const bool matchesPending = (pid <= 0 || (m_pendingAttachPid != 0 && m_pendingAttachPid == pid));
    const bool matchesAttached = (pid <= 0 || (m_pid != 0 && m_pid == pid));
    if (matchesPending) {
        m_attachGen.fetch_add(1, std::memory_order_acq_rel);
        if (m_activeAttachCancel) {
            m_activeAttachCancel->store(true, std::memory_order_release);
            m_activeAttachCancel.reset();
        }
        m_pendingAttachPid = 0;
        m_attaching.store(false, std::memory_order_release);
    }
    if (matchesPending || matchesAttached) {
        joinAsyncWorkers();
    }

    if (m_pid == 0 && !m_view && !m_mappingHandle) return;
    if (!matchesAttached) return;

    const qint64 detachedPid = m_pid;
    void *hMap = m_mappingHandle;
    NativeTextSharedState *view = m_view;
    m_pid = 0;
    m_mappingHandle = nullptr;
    m_view = nullptr;

    if (view) {
        InterlockedExchange(&view->enabledFlag, 0);
        InterlockedExchange(&view->unloadFlag, 1);
    }
    drainAndCloseMapping(detachedPid, hMap, view);

    if (detachedPid > 0) {
        emit detached(detachedPid);
    }
}

void NativeTextBridge::detachAsync(qint64 pid)
{
    const bool matchesPending = (pid <= 0 || (m_pendingAttachPid != 0 && m_pendingAttachPid == pid));
    const bool matchesAttached = (pid <= 0 || (m_pid != 0 && m_pid == pid));
    if (matchesPending) {
        m_attachGen.fetch_add(1, std::memory_order_acq_rel);
        if (m_activeAttachCancel) {
            m_activeAttachCancel->store(true, std::memory_order_release);
            m_activeAttachCancel.reset();
        }
        m_pendingAttachPid = 0;
        m_attaching.store(false, std::memory_order_release);
    }
    if (!matchesAttached || (m_pid == 0 && !m_view && !m_mappingHandle)) return;

    const qint64 detachedPid = m_pid;
    void *hMap = m_mappingHandle;
    NativeTextSharedState *view = m_view;
    m_pid = 0;
    m_mappingHandle = nullptr;
    m_view = nullptr;

    if (view) {
        InterlockedExchange(&view->enabledFlag, 0);
        InterlockedExchange(&view->unloadFlag, 1);
    }

    if (m_destroying.load(std::memory_order_acquire)) {
        drainAndCloseMapping(detachedPid, hMap, view);
        return;
    }

    QPointer<NativeTextBridge> self(this);
    std::lock_guard<std::mutex> lk(m_workerMutex);
    m_drainThreads.emplace_back([this, self, detachedPid, hMap, view]() {
        drainAndCloseMapping(detachedPid, hMap, view);
        if (detachedPid > 0 && !m_destroying.load(std::memory_order_acquire)) {
            QMetaObject::invokeMethod(this, [self, detachedPid]() {
                if (self) emit self->detached(detachedPid);
            }, Qt::QueuedConnection);
        }
    });
}
