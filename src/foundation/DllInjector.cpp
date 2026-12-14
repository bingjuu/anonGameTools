// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "foundation/DllInjector.h"

#include "foundation/AppPaths.h"
#include "foundation/ProcessSupervisor.h"

#include <QDir>
#include <QFileInfo>

#include <string>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace agt::inject {

namespace {

bool injectX64(qint64 pid, const QString &dllPath, QString *errorOut)
{
#ifndef Q_OS_WIN
    Q_UNUSED(pid);
    Q_UNUSED(dllPath);
    if (errorOut) *errorOut = QStringLiteral("DLL injection is only supported on Windows");
    return false;
#else
    HANDLE hProc = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE,
        static_cast<DWORD>(pid));
    if (!hProc) {
        if (errorOut) *errorOut = QStringLiteral("OpenProcess(pid=%1) failed (win32=%2)").arg(pid).arg(GetLastError());
        return false;
    }

    const QString nativeDll = QDir::toNativeSeparators(dllPath);
    const std::wstring pathW = nativeDll.toStdWString();
    const SIZE_T bytes = (pathW.size() + 1) * sizeof(wchar_t);
    LPVOID remoteBuf = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteBuf) {
        const DWORD err = GetLastError();
        CloseHandle(hProc);
        if (errorOut) *errorOut = QStringLiteral("VirtualAllocEx failed (win32=%1)").arg(err);
        return false;
    }

    SIZE_T written = 0;
    if (!WriteProcessMemory(hProc, remoteBuf, pathW.c_str(), bytes, &written) || written != bytes) {
        const DWORD err = GetLastError();
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        if (errorOut) *errorOut = QStringLiteral("WriteProcessMemory failed (win32=%1)").arg(err);
        return false;
    }

    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        hKernel32 ? GetProcAddress(hKernel32, "LoadLibraryW") : nullptr);
    HANDLE hThread = loadLib ? CreateRemoteThread(hProc, nullptr, 0, loadLib, remoteBuf, 0, nullptr) : nullptr;
    if (!hThread) {
        const DWORD err = GetLastError();
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        if (errorOut) *errorOut = QStringLiteral("CreateRemoteThread failed (win32=%1)").arg(err);
        return false;
    }

    const DWORD waitRc = WaitForSingleObject(hThread, 5000);
    DWORD exitCode = 0;
    if (waitRc == WAIT_OBJECT_0) {
        GetExitCodeThread(hThread, &exitCode);
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
    }
    CloseHandle(hThread);
    CloseHandle(hProc);

    if (waitRc != WAIT_OBJECT_0 || exitCode == 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("Remote LoadLibraryW failed for x64 target (wait=%1, exit=%2)")
                            .arg(waitRc)
                            .arg(exitCode);
        }
        return false;
    }
    return true;
#endif
}

bool injectX86(qint64 pid, const QString &dllPath, QString *errorOut, const QString &x86HelperOverride)
{
    QString helperExe = x86HelperOverride;
    if (helperExe.isEmpty()) {
        helperExe = paths::findToolFile(QStringLiteral("speedhack/speedhack_inject_x86.exe"));
    }
    if (helperExe.isEmpty()) {
        helperExe = QDir::toNativeSeparators(
            QDir(paths::exeDir()).filePath(QStringLiteral("speedhack/speedhack_inject_x86.exe")));
    } else {
        helperExe = QDir::toNativeSeparators(helperExe);
    }
    if (!QFileInfo::exists(helperExe)) {
        if (errorOut) *errorOut = QStringLiteral("Missing 32-bit injector helper: %1").arg(helperExe);
        return false;
    }

    const QString nativeDll = QDir::toNativeSeparators(dllPath);
    return proc::runHiddenHelperSync(helperExe,
                                     {QString::number(pid), nativeDll},
                                     7000,
                                     nullptr,
                                     nullptr,
                                     nullptr,
                                     errorOut);
}

} // namespace

bool injectDll(qint64 pid,
               bool isX86,
               const QString &dllPath,
               QString *errorOut,
               const QString &x86HelperOverride)
{
    if (pid <= 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid target PID: %1").arg(pid);
        return false;
    }
    if (dllPath.isEmpty() || !QFileInfo::exists(dllPath)) {
        if (errorOut) *errorOut = QStringLiteral("Missing DLL for injection: %1").arg(dllPath);
        return false;
    }
    return isX86 ? injectX86(pid, dllPath, errorOut, x86HelperOverride)
                 : injectX64(pid, dllPath, errorOut);
}

namespace detail {

bool createNamedMappingRaw(const QString &name,
                           size_t sizeBytes,
                           void **handleOut,
                           void **viewOut,
                           bool *alreadyExistsOut,
                           QString *errorOut)
{
    if (handleOut) *handleOut = nullptr;
    if (viewOut) *viewOut = nullptr;
    if (alreadyExistsOut) *alreadyExistsOut = false;

#ifndef Q_OS_WIN
    Q_UNUSED(name);
    Q_UNUSED(sizeBytes);
    if (errorOut) *errorOut = QStringLiteral("Named shared memory is only supported on Windows");
    return false;
#else
    if (name.isEmpty() || sizeBytes == 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid shared memory name or size");
        return false;
    }
    const std::wstring nameW = name.toStdWString();
    HANDLE hMap = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(sizeBytes),
        nameW.c_str());
    if (!hMap) {
        if (errorOut) *errorOut = QStringLiteral("CreateFileMappingW failed (win32=%1)").arg(GetLastError());
        return false;
    }
    const bool existed = (GetLastError() == ERROR_ALREADY_EXISTS);
    void *view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeBytes);
    if (!view) {
        const DWORD err = GetLastError();
        CloseHandle(hMap);
        if (errorOut) *errorOut = QStringLiteral("MapViewOfFile failed (win32=%1)").arg(err);
        return false;
    }
    if (alreadyExistsOut) *alreadyExistsOut = existed;
    if (handleOut) *handleOut = hMap;
    if (viewOut) *viewOut = view;
    return true;
#endif
}

void closeNamedMappingRaw(void *handle, void *view) noexcept
{
#ifdef Q_OS_WIN
    if (view)
        UnmapViewOfFile(view);
    if (handle)
        CloseHandle(static_cast<HANDLE>(handle));
#else
    Q_UNUSED(handle);
    Q_UNUSED(view);
#endif
}

} // namespace detail

} // namespace agt::inject
