// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "RgssLiveBridge.h"
#include "NativeSpeedhack.h"
#include "rgss_bridge/rgss_bridge_shared.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QProcess>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace {

bool isProcessAliveWin32(qint64 pid)
{
    if (pid <= 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return GetLastError() != ERROR_INVALID_PARAMETER;
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return !ok || code == STILL_ACTIVE;
}

QString decodeIniText(const QByteArray &raw)
{
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFF && static_cast<unsigned char>(raw[1]) == 0xFE) {
        return QString::fromUtf16(reinterpret_cast<const char16_t *>(raw.constData() + 2), (raw.size() - 2) / 2);
    }
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF
        && static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) {
        return QString::fromUtf8(raw.constData() + 3, raw.size() - 3);
    }
    // Heuristic: UTF-16LE without BOM (interleaved NUL bytes)
    if (raw.size() >= 8 && raw.size() % 2 == 0) {
        int oddNuls = 0;
        const int sample = qMin(raw.size(), 64);
        for (int i = 1; i < sample; i += 2) {
            if (raw[i] == '\0') ++oddNuls;
        }
        if (oddNuls >= sample / 4) {
            return QString::fromUtf16(reinterpret_cast<const char16_t *>(raw.constData()), raw.size() / 2);
        }
    }
    // Validate UTF-8 first; if invalid, decode via Shift_JIS (CP932)
    const int wUtf8 = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.constData(), raw.size(), nullptr, 0);
    if (wUtf8 > 0) {
        return QString::fromUtf8(raw);
    }
    const int wSjis = MultiByteToWideChar(932, 0, raw.constData(), raw.size(), nullptr, 0);
    if (wSjis > 0) {
        QString out(wSjis, Qt::Uninitialized);
        MultiByteToWideChar(932, 0, raw.constData(), raw.size(), reinterpret_cast<wchar_t *>(out.data()), wSjis);
        return out;
    }
    return QString::fromLatin1(raw);
}

QString stripToBasename(QString path)
{
    path = path.trimmed();
    if (path.size() >= 2 && path.front() == QLatin1Char('"') && path.back() == QLatin1Char('"')) {
        path = path.mid(1, path.size() - 2).trimmed();
    }
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    if (slash >= 0) {
        path = path.mid(slash + 1);
    }
    return path.trimmed();
}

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

void drainAndCloseRgssMapping(qint64 detachedPid, void *mappingHandle, RgssBridgeSharedState *view)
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
        const std::wstring mapNameW = RgssLiveBridge::sharedMemoryName(detachedPid).toStdWString();
        QElapsedTimer handleDrain;
        handleDrain.start();
        while (handleDrain.elapsed() < 400) {
            HANDLE probe = OpenFileMappingW(FILE_MAP_READ, FALSE, mapNameW.c_str());
            if (!probe) break;
            CloseHandle(probe);
            Sleep(10);
        }
    }
}

} // namespace

RgssLiveBridge::RgssLiveBridge(QObject *parent)
    : QObject(parent)
{
    m_readyTimer = new QTimer(this);
    m_readyTimer->setInterval(100);
    connect(m_readyTimer, &QTimer::timeout, this, &RgssLiveBridge::pollStatus);
}

RgssLiveBridge::~RgssLiveBridge()
{
    m_destroying.store(true, std::memory_order_release);
    if (m_activeAttachCancel) {
        m_activeAttachCancel->store(true, std::memory_order_release);
    }
    detach(0);
    joinAsyncWorkers();
}

void RgssLiveBridge::joinAsyncWorkers()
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

QString RgssLiveBridge::sharedMemoryName(qint64 pid)
{
    return QStringLiteral("Local\\anonGameTools_rgss_%1").arg(pid);
}

QString RgssLiveBridge::rgssDir()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("rgss"));
}

QString RgssLiveBridge::resolveRgssDllName(const QString &gameDir)
{
    if (gameDir.trimmed().isEmpty()) return {};
    const QDir dir(gameDir);

    // 1. Parse Game.ini [Game] Library=
    const QString iniPath = dir.filePath(QStringLiteral("Game.ini"));
    QFile iniFile(iniPath);
    if (iniFile.open(QIODevice::ReadOnly)) {
        const QString text = decodeIniText(iniFile.read(65536));
        const QStringList lines = text.split(QLatin1Char('\n'));
        bool inGameSection = false;
        for (QString line : lines) {
            line = line.trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char(';')) || line.startsWith(QLatin1Char('#'))) {
                continue;
            }
            if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
                const QString sec = line.mid(1, line.size() - 2).trimmed();
                inGameSection = (sec.compare(QStringLiteral("Game"), Qt::CaseInsensitive) == 0);
                continue;
            }
            if (!inGameSection) continue;
            const int eq = line.indexOf(QLatin1Char('='));
            if (eq <= 0) continue;
            const QString key = line.left(eq).trimmed();
            if (key.compare(QStringLiteral("Library"), Qt::CaseInsensitive) == 0) {
                const QString base = stripToBasename(line.mid(eq + 1));
                if (!base.isEmpty()) {
                    return base;
                }
            }
        }
    }

    // 2. Fallback: scan <gameDir> and <gameDir>/System/ in priority order RGSS3* -> RGSS2* -> RGSS1*
    const QStringList patterns = {
        QStringLiteral("RGSS3*.dll"),
        QStringLiteral("RGSS2*.dll"),
        QStringLiteral("RGSS1*.dll")
    };
    const QList<QDir> searchDirs = {dir, QDir(dir.filePath(QStringLiteral("System")))};
    for (const QString &pat : patterns) {
        for (const QDir &sd : searchDirs) {
            if (!sd.exists()) continue;
            const QStringList hits = sd.entryList({pat}, QDir::Files, QDir::Name | QDir::Reversed);
            if (!hits.isEmpty()) {
                return hits.first();
            }
        }
    }
    return {};
}

bool RgssLiveBridge::attachWorkerSync(qint64 pid,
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
                                      QString *errorOut)
{
    *mappingOut = nullptr;
    *viewOut = nullptr;

    const QString dllPath = QDir::toNativeSeparators(QDir(rgssDllDir).filePath(QStringLiteral("rgss_bridge_x86.dll")));
    if (!QFileInfo::exists(dllPath)) {
        if (errorOut) *errorOut = QStringLiteral("Missing RGSS hook DLL: %1").arg(dllPath);
        return false;
    }
    if (!QFileInfo::exists(injectorExe)) {
        if (errorOut) *errorOut = QStringLiteral("Missing 32-bit injector helper: %1").arg(injectorExe);
        return false;
    }

    const QString mapName = sharedMemoryName(pid);
    const std::wstring mapNameW = mapName.toStdWString();
    HANDLE hMap = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(sizeof(RgssBridgeSharedState)),
        mapNameW.c_str());
    if (!hMap) {
        if (errorOut) *errorOut = QStringLiteral("CreateFileMappingW failed (win32=%1)").arg(GetLastError());
        return false;
    }
    const bool alreadyExists = (GetLastError() == ERROR_ALREADY_EXISTS);

    // Never memset over an already-existing section: signal unload, drop our handle, and wait boundedly
    // until all prior kernel handles close and CreateFileMappingW creates a brand-new section.
    if (alreadyExists) {
        if (auto *existingView = static_cast<RgssBridgeSharedState *>(
                MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RgssBridgeSharedState)))) {
            if (existingView->magic == kRgssBridgeMagic && existingView->version == kRgssBridgeVersion) {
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
                static_cast<DWORD>(sizeof(RgssBridgeSharedState)),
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
                    : QStringLiteral("Previous RGSS bridge instance is still active or unloading");
            }
            return false;
        }
    }

    if (cancelFlag.load(std::memory_order_acquire)) {
        CloseHandle(hMap);
        if (errorOut) *errorOut = QStringLiteral("Cancelled");
        return false;
    }

    auto *view = static_cast<RgssBridgeSharedState *>(
        MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RgssBridgeSharedState)));
    if (!view) {
        const DWORD err = GetLastError();
        CloseHandle(hMap);
        if (errorOut) *errorOut = QStringLiteral("MapViewOfFile failed (win32=%1)").arg(err);
        return false;
    }

    std::memset(view, 0, sizeof(RgssBridgeSharedState));
    view->magic = kRgssBridgeMagic;
    view->version = kRgssBridgeVersion;
    view->serverPort = serverPort;
    InterlockedExchange(&view->enabledFlag, initiallyEnabled ? 1 : 0);
    InterlockedExchange(&view->unloadFlag, 0);
    InterlockedExchange(&view->hooksReadyFlag, 0);
    InterlockedExchange(&view->errorCode, 0);
    InterlockedExchange(&view->cacheHits, 0);
    InterlockedExchange(&view->translatedCount, 0);
    copyBoundedUtf8(view->sessionId, sizeof(view->sessionId), sessionId);
    copyBoundedUtf8(view->translationToken, sizeof(view->translationToken), translationToken);
    copyBoundedUtf8(view->rgssDllName, sizeof(view->rgssDllName), resolveRgssDllName(gameDir));

    QProcess proc;
    proc.setProgram(injectorExe);
    proc.setArguments({QString::number(pid), dllPath});
    proc.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
        args->flags |= CREATE_NO_WINDOW;
    });
    proc.start();
    if (!proc.waitForFinished(7000)) {
        proc.kill();
        proc.waitForFinished(1000);
        InterlockedExchange(&view->unloadFlag, 1);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        if (errorOut) *errorOut = QStringLiteral("speedhack_inject_x86.exe timed out");
        return false;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const QString errTxt = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        InterlockedExchange(&view->unloadFlag, 1);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        if (errorOut) {
            *errorOut = QStringLiteral("speedhack_inject_x86.exe failed (code=%1): %2")
                            .arg(proc.exitCode())
                            .arg(errTxt);
        }
        return false;
    }

    *mappingOut = hMap;
    *viewOut = view;
    return true;
}

bool RgssLiveBridge::attach(qint64 pid,
                            const QString &gameDir,
                            quint16 serverPort,
                            const QString &sessionId,
                            const QString &translationToken,
                            bool initiallyEnabled,
                            bool hasAntiCheat,
                            QString *errorOut)
{
    if (hasAntiCheat) {
        if (errorOut) *errorOut = QStringLiteral("Anti-cheat detected; RGSS live translation hook refused");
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
        setEnabled(initiallyEnabled);
        return true;
    }
    if (m_pid != 0) {
        detach(0);
    }

    const QString injectorExe = QDir::toNativeSeparators(
        QDir(NativeSpeedhack::speedhackDir()).filePath(QStringLiteral("speedhack_inject_x86.exe")));
    void *hMap = nullptr;
    RgssBridgeSharedState *view = nullptr;
    const std::atomic<bool> noCancel{false};
    if (!attachWorkerSync(pid, rgssDir(), injectorExe, gameDir, serverPort, sessionId,
                          translationToken, initiallyEnabled, noCancel, &hMap, &view, errorOut)) {
        return false;
    }

    m_pid = pid;
    m_mappingHandle = hMap;
    m_view = view;
    m_lastHooksReady = (InterlockedCompareExchange(&view->hooksReadyFlag, 0, 0) != 0);
    m_pollTicks = 0;
    if (m_lastHooksReady) {
        emit hooksReadyChanged(m_pid, true);
    } else {
        m_readyTimer->start();
    }
    return true;
}

void RgssLiveBridge::attachAsync(qint64 pid,
                                 const QString &gameDir,
                                 quint16 serverPort,
                                 const QString &sessionId,
                                 const QString &translationToken,
                                 bool initiallyEnabled,
                                 bool hasAntiCheat,
                                 std::function<void(bool ok, const QString &error)> onDone)
{
    if (hasAntiCheat) {
        if (onDone) {
            QMetaObject::invokeMethod(this, [onDone = std::move(onDone)]() {
                onDone(false, QStringLiteral("Anti-cheat detected; RGSS live translation hook refused"));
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
        setEnabled(initiallyEnabled);
        if (onDone) {
            QMetaObject::invokeMethod(this, [onDone = std::move(onDone)]() {
                onDone(true, QString());
            }, Qt::QueuedConnection);
        }
        return;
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

    const QString dllDir = rgssDir();
    const QString injectorExe = QDir::toNativeSeparators(
        QDir(NativeSpeedhack::speedhackDir()).filePath(QStringLiteral("speedhack_inject_x86.exe")));
    QPointer<RgssLiveBridge> self(this);
    std::thread worker([this, self, prevAttach = std::move(prevAttach), myCancel, gen, pid, dllDir, injectorExe,
                        gameDir, serverPort, sessionId, translationToken, initiallyEnabled,
                        onDone = std::move(onDone)]() mutable {
        if (prevAttach.joinable())
            prevAttach.join();

        void *hMap = nullptr;
        RgssBridgeSharedState *view = nullptr;
        QString err;
        const bool ok = !m_destroying.load(std::memory_order_acquire)
            && !myCancel->load(std::memory_order_acquire)
            && attachWorkerSync(pid, dllDir, injectorExe, gameDir, serverPort, sessionId,
                                translationToken, initiallyEnabled, *myCancel, &hMap, &view, &err);

        if (m_destroying.load(std::memory_order_acquire) || gen != m_attachGen.load(std::memory_order_acquire)) {
            if (ok && view) {
                InterlockedExchange(&view->enabledFlag, 0);
                InterlockedExchange(&view->unloadFlag, 1);
                drainAndCloseRgssMapping(pid, hMap, view);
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
                        drainAndCloseRgssMapping(pid, hMap, view);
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
            m_lastHooksReady = (InterlockedCompareExchange(&view->hooksReadyFlag, 0, 0) != 0);
            m_pollTicks = 0;
            if (m_lastHooksReady) {
                emit hooksReadyChanged(m_pid, true);
            } else {
                m_readyTimer->start();
            }
            if (onDone) onDone(true, QString());
        }, Qt::QueuedConnection);
    });

    std::lock_guard<std::mutex> lk(m_workerMutex);
    m_attachThread = std::move(worker);
}

void RgssLiveBridge::setEnabled(bool enabled)
{
    if (!m_view) return;
    InterlockedExchange(&m_view->enabledFlag, enabled ? 1 : 0);
}

bool RgssLiveBridge::isEnabled() const
{
    if (!m_view) return false;
    return InterlockedCompareExchange(&m_view->unloadFlag, 0, 0) == 0
        && InterlockedCompareExchange(&m_view->enabledFlag, 0, 0) != 0;
}

bool RgssLiveBridge::isAttached(qint64 pid) const
{
    if (!m_view || m_pid <= 0) return false;
    if (pid > 0 && m_pid != pid) return false;
    return true;
}

bool RgssLiveBridge::isHooksReady() const
{
    if (!m_view) return false;
    return InterlockedCompareExchange(&m_view->hooksReadyFlag, 0, 0) != 0;
}

int RgssLiveBridge::errorCode() const
{
    if (!m_view) return 0;
    return static_cast<int>(InterlockedCompareExchange(&m_view->errorCode, 0, 0));
}

int RgssLiveBridge::cacheHits() const
{
    if (!m_view) return 0;
    return static_cast<int>(InterlockedCompareExchange(&m_view->cacheHits, 0, 0));
}

int RgssLiveBridge::translatedCount() const
{
    if (!m_view) return 0;
    return static_cast<int>(InterlockedCompareExchange(&m_view->translatedCount, 0, 0));
}

void RgssLiveBridge::pollStatus()
{
    if (!m_view || m_pid <= 0) {
        m_readyTimer->stop();
        return;
    }
    if (!isProcessAliveWin32(m_pid)) {
        detachAsync(m_pid);
        return;
    }
    const bool ready = isHooksReady();
    if (ready != m_lastHooksReady) {
        m_lastHooksReady = ready;
        emit hooksReadyChanged(m_pid, ready);
        if (ready) {
            m_readyTimer->stop();
            return;
        }
    }
    if (++m_pollTicks >= 120 || errorCode() != 0) {
        m_readyTimer->stop();
    }
}

void RgssLiveBridge::detach(qint64 pid)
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

    m_readyTimer->stop();
    const qint64 detachedPid = m_pid;
    void *hMap = m_mappingHandle;
    RgssBridgeSharedState *view = m_view;
    m_pid = 0;
    m_mappingHandle = nullptr;
    m_view = nullptr;
    m_lastHooksReady = false;

    if (view) {
        InterlockedExchange(&view->enabledFlag, 0);
        InterlockedExchange(&view->unloadFlag, 1);
    }
    drainAndCloseRgssMapping(detachedPid, hMap, view);

    if (detachedPid > 0) {
        emit detached(detachedPid);
    }
}

void RgssLiveBridge::detachAsync(qint64 pid)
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

    m_readyTimer->stop();
    const qint64 detachedPid = m_pid;
    void *hMap = m_mappingHandle;
    RgssBridgeSharedState *view = m_view;
    m_pid = 0;
    m_mappingHandle = nullptr;
    m_view = nullptr;
    m_lastHooksReady = false;

    if (view) {
        InterlockedExchange(&view->enabledFlag, 0);
        InterlockedExchange(&view->unloadFlag, 1);
    }

    if (m_destroying.load(std::memory_order_acquire)) {
        drainAndCloseRgssMapping(detachedPid, hMap, view);
        return;
    }

    QPointer<RgssLiveBridge> self(this);
    std::lock_guard<std::mutex> lk(m_workerMutex);
    m_drainThreads.emplace_back([this, self, detachedPid, hMap, view]() {
        drainAndCloseRgssMapping(detachedPid, hMap, view);
        if (detachedPid > 0 && !m_destroying.load(std::memory_order_acquire)) {
            QMetaObject::invokeMethod(this, [self, detachedPid]() {
                if (self) emit self->detached(detachedPid);
            }, Qt::QueuedConnection);
        }
    });
}
