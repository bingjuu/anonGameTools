// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/NativeSpeedhack.h"
#include "foundation/DllInjector.h"
#include "foundation/ProcessSupervisor.h"
#include "bridges/speedhack/speedhack_shared.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

using agt::proc::isProcessAliveWin32;

NativeSpeedhack::NativeSpeedhack(QObject *parent)
    : QObject(parent)
{
}

NativeSpeedhack::~NativeSpeedhack()
{
    detach(0);
}

double NativeSpeedhack::clampMultiplier(double multiplier)
{
    if (!std::isfinite(multiplier) || multiplier <= 0.0) return 1.0;
    return std::clamp(multiplier, kMinMultiplier, kMaxMultiplier);
}

QString NativeSpeedhack::sharedMemoryName(qint64 pid)
{
    return QStringLiteral("Local\\anonGameTools_speed_%1").arg(pid);
}

QString NativeSpeedhack::speedhackDir()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("speedhack"));
}

bool NativeSpeedhack::isTargetWow64X86(qint64 pid, bool *okOut)
{
    return agt::proc::isTargetWow64X86(pid, okOut);
}

bool NativeSpeedhack::setSpeed(qint64 pid, double multiplier, bool hasAntiCheat, QString *errorOut)
{
    if (pid <= 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid target PID");
        return false;
    }

    const double clamped = clampMultiplier(multiplier);

    if (hasAntiCheat) {
        if (errorOut) *errorOut = QStringLiteral("Anti-cheat detected; native speedhack injection refused");
        return false;
    }

    auto it = m_tracked.find(pid);
    if (it != m_tracked.end() && !isProcessAliveWin32(pid)) {
        TrackedProcess stale = it.value();
        m_tracked.erase(it);
        releaseEntry(pid, stale);
        it = m_tracked.end();
    }

    // Pure no-op if target is not yet injected and requested speed is 1.0x
    if (it == m_tracked.end() && qFuzzyCompare(clamped, 1.0)) {
        return true;
    }

    // Fast O(1) shared-memory update if already injected
    if (it != m_tracked.end()) {
        TrackedProcess &entry = it.value();
        if (entry.view) {
            speedhackStoreMultiplier(entry.view, clamped);
            InterlockedIncrement(&entry.view->generation);
        }
        entry.multiplier = clamped;
        emit speedChanged(pid, clamped, true);
        return true;
    }

    // First non-1.0x call: allocate shared memory and inject on demand
    bool archOk = false;
    const bool isX86 = isTargetWow64X86(pid, &archOk);
    if (!archOk) {
        if (errorOut) *errorOut = QStringLiteral("Cannot query target process architecture (pid %1)").arg(pid);
        return false;
    }

    const QString mapName = sharedMemoryName(pid);
    const std::wstring mapNameW = mapName.toStdWString();
    HANDLE hMap = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(sizeof(SpeedhackSharedState)),
        mapNameW.c_str());
    if (!hMap) {
        if (errorOut) *errorOut = QStringLiteral("CreateFileMappingW failed (win32=%1)").arg(GetLastError());
        return false;
    }
    const bool alreadyExists = (GetLastError() == ERROR_ALREADY_EXISTS);

    auto *view = static_cast<SpeedhackSharedState *>(
        MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SpeedhackSharedState)));
    if (!view) {
        const DWORD err = GetLastError();
        CloseHandle(hMap);
        if (errorOut) *errorOut = QStringLiteral("MapViewOfFile failed (win32=%1)").arg(err);
        return false;
    }

    // If a previous instance is still finishing its unload, wait briefly for it to drain before reusing the mapping.
    if (alreadyExists && view->magic == kSpeedhackSharedMagic && view->version == kSpeedhackSharedVersion) {
        if (InterlockedCompareExchange(&view->unloadFlag, 0, 0) != 0
            || InterlockedCompareExchange(&view->activeFlag, 0, 0) != 0) {
            InterlockedExchange(&view->unloadFlag, 1);
            QElapsedTimer drainWait;
            drainWait.start();
            while (InterlockedCompareExchange(&view->activeFlag, 0, 0) != 0 && drainWait.elapsed() < 500) {
                if (!isProcessAliveWin32(pid)) break;
                QThread::msleep(10);
            }
            if (InterlockedCompareExchange(&view->activeFlag, 0, 0) != 0) {
                UnmapViewOfFile(view);
                CloseHandle(hMap);
                if (errorOut) *errorOut = QStringLiteral("Previous speedhack instance is still unloading");
                return false;
            }
        }
    }

    std::memset(view, 0, sizeof(SpeedhackSharedState));
    view->magic = kSpeedhackSharedMagic;
    view->version = kSpeedhackSharedVersion;
    speedhackStoreMultiplier(view, clamped);
    InterlockedExchange(&view->generation, 1);
    InterlockedExchange(&view->unloadFlag, 0);
    InterlockedExchange(&view->activeFlag, 0);
    view->hostPid = static_cast<uint32_t>(GetCurrentProcessId());

    TrackedProcess entry;
    entry.mappingHandle = hMap;
    entry.view = view;
    entry.isX86 = isX86;
    entry.multiplier = clamped;

    if (!ensureInjected(pid, entry, errorOut)) {
        InterlockedExchange(&view->unloadFlag, 1);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        return false;
    }

    // Wait up to 1500ms for InitAndWatchThread inside the DLL to finish installing MinHook hooks
    QElapsedTimer deadline;
    deadline.start();
    while (InterlockedCompareExchange(&view->activeFlag, 0, 0) == 0 && deadline.elapsed() < 1500) {
        if (!isProcessAliveWin32(pid)) break;
        QThread::msleep(5);
    }
    if (InterlockedCompareExchange(&view->activeFlag, 0, 0) == 0) {
        InterlockedExchange(&view->unloadFlag, 1);
        QElapsedTimer cleanupWait;
        cleanupWait.start();
        while (InterlockedCompareExchange(&view->activeFlag, 0, 0) != 0 && cleanupWait.elapsed() < 300) {
            if (!isProcessAliveWin32(pid)) break;
            QThread::msleep(10);
        }
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        if (errorOut) *errorOut = QStringLiteral("Speedhack DLL loaded but failed to activate hooks");
        return false;
    }

    m_tracked.insert(pid, entry);
    emit speedChanged(pid, clamped, true);
    return true;
}

bool NativeSpeedhack::ensureInjected(qint64 pid, TrackedProcess &entry, QString *errorOut)
{
    const QString dir = speedhackDir();
    const QString dllPath = QDir::toNativeSeparators(
        QDir(dir).filePath(entry.isX86 ? QStringLiteral("speedhack_x86.dll") : QStringLiteral("speedhack_x64.dll")));
    if (!QFileInfo::exists(dllPath)) {
        if (errorOut) *errorOut = QStringLiteral("Missing speedhack DLL: %1").arg(dllPath);
        return false;
    }
    const QString helperExe = entry.isX86
        ? QDir::toNativeSeparators(QDir(dir).filePath(QStringLiteral("speedhack_inject_x86.exe")))
        : QString();
    return agt::inject::injectDll(pid, entry.isX86, dllPath, errorOut, helperExe);
}

void NativeSpeedhack::releaseEntry(qint64 pid, TrackedProcess &entry)
{
    if (entry.view) {
        speedhackStoreMultiplier(entry.view, 1.0);
        InterlockedIncrement(&entry.view->generation);
        InterlockedExchange(&entry.view->unloadFlag, 1);
        // Wait briefly for the injected DLL to disable hooks and clear activeFlag before unmapping.
        if (isProcessAliveWin32(pid)) {
            QElapsedTimer deadline;
            deadline.start();
            while (InterlockedCompareExchange(&entry.view->activeFlag, 0, 0) != 0 && deadline.elapsed() < 500) {
                if (!isProcessAliveWin32(pid)) break;
                QThread::msleep(10);
            }
        }
        UnmapViewOfFile(entry.view);
        entry.view = nullptr;
    }
    if (entry.mappingHandle) {
        CloseHandle(static_cast<HANDLE>(entry.mappingHandle));
        entry.mappingHandle = nullptr;
    }
    // Wait briefly until the DLL also closes its mapping handle and completes FreeLibraryAndExitThread
    // so an immediate re-attach on the same PID always triggers a fresh DLL_PROCESS_ATTACH.
    if (isProcessAliveWin32(pid)) {
        const std::wstring mapNameW = sharedMemoryName(pid).toStdWString();
        QElapsedTimer handleDrain;
        handleDrain.start();
        while (handleDrain.elapsed() < 250) {
            HANDLE probe = OpenFileMappingW(FILE_MAP_READ, FALSE, mapNameW.c_str());
            if (!probe) break;
            CloseHandle(probe);
            QThread::msleep(10);
        }
        QThread::msleep(25);
    }
    emit speedChanged(pid, 1.0, false);
}

void NativeSpeedhack::detach(qint64 pid)
{
    if (pid == 0) {
        auto all = std::exchange(m_tracked, {});
        for (auto it = all.begin(); it != all.end(); ++it) {
            releaseEntry(it.key(), it.value());
        }
        return;
    }
    auto it = m_tracked.find(pid);
    if (it == m_tracked.end()) return;
    TrackedProcess entry = it.value();
    m_tracked.erase(it);
    releaseEntry(pid, entry);
}

bool NativeSpeedhack::isInjected(qint64 pid) const
{
    return m_tracked.contains(pid);
}

double NativeSpeedhack::currentSpeed(qint64 pid) const
{
    auto it = m_tracked.find(pid);
    return it != m_tracked.end() ? it.value().multiplier : 1.0;
}
