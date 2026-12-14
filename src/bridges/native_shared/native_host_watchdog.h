#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Shared Win32 SYNCHRONIZE host-process watchdog for injected native DLLs (never called from DllMain).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>

namespace agt::native_watchdog {

inline bool openHostWatchHandle(DWORD hostPid, HANDLE &hHostOut, bool &hostDeadOut) noexcept
{
    hHostOut = nullptr;
    hostDeadOut = false;
    if (hostPid == 0 || hostPid == GetCurrentProcessId()) {
        return false;
    }
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, hostPid);
    if (h) {
        if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) {
            CloseHandle(h);
            hostDeadOut = true;
            return false;
        }
        hHostOut = h;
        return true;
    }
    const DWORD err = GetLastError();
    if (err == ERROR_INVALID_PARAMETER) {
        hostDeadOut = true;
        return false;
    }
    // Never treat ERROR_ACCESS_DENIED (e.g. elevated host) as dead without confirming exit code.
    HANDLE hQuery = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, hostPid);
    if (hQuery) {
        DWORD exitCode = 0;
        const BOOL ok = GetExitCodeProcess(hQuery, &exitCode);
        CloseHandle(hQuery);
        if (ok && exitCode != STILL_ACTIVE) {
            hostDeadOut = true;
        }
        return false;
    }
    if (GetLastError() == ERROR_INVALID_PARAMETER) {
        hostDeadOut = true;
    }
    return false;
}

inline bool checkHostTerminated(volatile uint32_t *hostPidField, DWORD &watchedHostPid, HANDLE &hHost) noexcept
{
    const DWORD curPid = static_cast<DWORD>(
        InterlockedCompareExchange(reinterpret_cast<volatile LONG *>(const_cast<uint32_t *>(hostPidField)), 0, 0));
    if (curPid != watchedHostPid) {
        if (hHost) {
            CloseHandle(hHost);
            hHost = nullptr;
        }
        watchedHostPid = curPid;
        bool dead = false;
        openHostWatchHandle(watchedHostPid, hHost, dead);
        if (dead) return true;
    }
    if (hHost && WaitForSingleObject(hHost, 0) == WAIT_OBJECT_0) {
        return true;
    }
    return false;
}

} // namespace agt::native_watchdog
