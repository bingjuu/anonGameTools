// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Minimal, zero-UI, monotonic Win32 time-scaling DLL powered by BSD-2-Clause MinHook.
// Hooks ONLY: QueryPerformanceCounter, GetTickCount64, GetTickCount, and (if already loaded) winmm!timeGetTime.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>

#include "MinHook.h"
#include "speedhack_shared.h"

namespace {

using QpcFn   = BOOL(WINAPI *)(LARGE_INTEGER *);
using Gtc64Fn = ULONGLONG(WINAPI *)();
using Gtc32Fn = DWORD(WINAPI *)();
using TgtFn   = DWORD(WINAPI *)();

QpcFn   g_origQpc   = nullptr;
Gtc64Fn g_origGtc64 = nullptr;
Gtc32Fn g_origGtc32 = nullptr;
TgtFn   g_origTgt   = nullptr;

HMODULE               g_selfModule      = nullptr;
HANDLE                g_mapping         = nullptr;
SpeedhackSharedState *g_shared          = nullptr;
SRWLOCK               g_sharedLock      = SRWLOCK_INIT;
volatile LONG         g_unloading       = 0;
volatile LONG         g_activeHookCalls = 0;

struct HookCallGuard {
    HookCallGuard() { InterlockedIncrement(&g_activeHookCalls); }
    ~HookCallGuard() { InterlockedDecrement(&g_activeHookCalls); }
};

struct MonotonicClock64 {
    SRWLOCK lock = SRWLOCK_INIT;
    bool initialized = false;
    int64_t realBase = 0;
    int64_t virtualBase = 0;
    int64_t lastReturned = 0;
    double multiplier = 1.0;
    LONG seenGeneration = -1;
};

struct MonotonicClock32 {
    SRWLOCK lock = SRWLOCK_INIT;
    bool initialized = false;
    uint32_t realBase = 0;
    uint64_t virtualBase = 0;
    uint64_t lastReturned = 0;
    double multiplier = 1.0;
    LONG seenGeneration = -1;
};

MonotonicClock64 g_qpcClock;
MonotonicClock64 g_gtc64Clock;
MonotonicClock32 g_gtc32Clock;
MonotonicClock32 g_tgtClock;

void readCurrentParams(double &multOut, LONG &genOut)
{
    multOut = 1.0;
    genOut = 0;
    if (InterlockedCompareExchange(&g_unloading, 0, 0) != 0) {
        return;
    }
    AcquireSRWLockShared(&g_sharedLock);
    SpeedhackSharedState *s = g_shared;
    if (s && s->magic == kSpeedhackSharedMagic && s->version == kSpeedhackSharedVersion) {
        genOut = InterlockedCompareExchange(&s->generation, 0, 0);
        const double m = speedhackLoadMultiplier(s);
        if (std::isfinite(m) && m >= 0.05 && m <= 20.0) {
            multOut = m;
        }
    }
    ReleaseSRWLockShared(&g_sharedLock);
}

int64_t stepClock64(MonotonicClock64 &c, int64_t realNow)
{
    AcquireSRWLockExclusive(&c.lock);

    double mult = 1.0;
    LONG gen = 0;
    readCurrentParams(mult, gen);

    if (!c.initialized) {
        c.initialized = true;
        c.realBase = realNow;
        c.virtualBase = realNow;
        c.lastReturned = realNow;
        c.multiplier = mult;
        c.seenGeneration = gen;
        ReleaseSRWLockExclusive(&c.lock);
        return realNow;
    }

    int64_t realDelta = realNow - c.realBase;
    if (realDelta < 0) realDelta = 0;

    const double scaled = static_cast<double>(realDelta) * c.multiplier;
    int64_t virtNow = c.virtualBase + static_cast<int64_t>(scaled);
    if (virtNow < c.lastReturned) {
        virtNow = c.lastReturned;
    }

    if (gen != c.seenGeneration || mult != c.multiplier) {
        c.realBase = realNow;
        c.virtualBase = virtNow;
        c.multiplier = mult;
        c.seenGeneration = gen;
    }

    c.lastReturned = virtNow;
    ReleaseSRWLockExclusive(&c.lock);
    return virtNow;
}

DWORD stepClock32(MonotonicClock32 &c, uint32_t realNow)
{
    AcquireSRWLockExclusive(&c.lock);

    double mult = 1.0;
    LONG gen = 0;
    readCurrentParams(mult, gen);

    if (!c.initialized) {
        c.initialized = true;
        c.realBase = realNow;
        c.virtualBase = static_cast<uint64_t>(realNow);
        c.lastReturned = static_cast<uint64_t>(realNow);
        c.multiplier = mult;
        c.seenGeneration = gen;
        ReleaseSRWLockExclusive(&c.lock);
        return realNow;
    }

    uint32_t realDelta = static_cast<uint32_t>(realNow - c.realBase);
    if (realDelta > 0x80000000u) {
        realDelta = 0;
        c.realBase = realNow;
    }

    const double scaled = static_cast<double>(realDelta) * c.multiplier;
    uint64_t virtNow = c.virtualBase + static_cast<uint64_t>(scaled);
    if (virtNow < c.lastReturned) {
        virtNow = c.lastReturned;
    }

    if (gen != c.seenGeneration || mult != c.multiplier || realDelta > 0x10000000u) {
        c.realBase = realNow;
        c.virtualBase = virtNow;
        c.multiplier = mult;
        c.seenGeneration = gen;
    }

    c.lastReturned = virtNow;
    ReleaseSRWLockExclusive(&c.lock);
    return static_cast<DWORD>(virtNow & 0xFFFFFFFFu);
}

BOOL WINAPI hookedQpc(LARGE_INTEGER *lpPerformanceCount)
{
    HookCallGuard guard;
    LARGE_INTEGER realNow{};
    if (!g_origQpc(&realNow)) {
        return FALSE;
    }
    if (lpPerformanceCount) {
        lpPerformanceCount->QuadPart = stepClock64(g_qpcClock, realNow.QuadPart);
    }
    return TRUE;
}

ULONGLONG WINAPI hookedGtc64()
{
    HookCallGuard guard;
    const ULONGLONG realNow = g_origGtc64();
    return static_cast<ULONGLONG>(stepClock64(g_gtc64Clock, static_cast<int64_t>(realNow)));
}

DWORD WINAPI hookedGtc32()
{
    HookCallGuard guard;
    const DWORD realNow = g_origGtc32();
    return stepClock32(g_gtc32Clock, static_cast<uint32_t>(realNow));
}

DWORD WINAPI hookedTgt()
{
    HookCallGuard guard;
    const DWORD realNow = g_origTgt();
    return stepClock32(g_tgtClock, static_cast<uint32_t>(realNow));
}

bool installHookForExport(HMODULE mod, const char *procName, LPVOID detour, LPVOID *origOut)
{
    if (!mod) return false;
    FARPROC target = GetProcAddress(mod, procName);
    if (!target) return false;
    if (MH_CreateHook(reinterpret_cast<LPVOID>(target), detour, origOut) != MH_OK) {
        return false;
    }
    return true;
}

DWORD WINAPI initAndWatchThread(LPVOID)
{
    wchar_t mapName[128];
    std::swprintf(mapName, 128, L"Local\\anonGameTools_speed_%lu", static_cast<unsigned long>(GetCurrentProcessId()));

    HANDLE hMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapName);
    if (!hMap) {
        FreeLibraryAndExitThread(g_selfModule, 1);
        return 1;
    }
    auto *view = static_cast<SpeedhackSharedState *>(
        MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SpeedhackSharedState)));
    if (!view || view->magic != kSpeedhackSharedMagic || view->version != kSpeedhackSharedVersion) {
        if (view) UnmapViewOfFile(view);
        CloseHandle(hMap);
        FreeLibraryAndExitThread(g_selfModule, 2);
        return 2;
    }

    if (InterlockedCompareExchange(&view->unloadFlag, 0, 0) != 0) {
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        FreeLibraryAndExitThread(g_selfModule, 0);
        return 0;
    }

    AcquireSRWLockExclusive(&g_sharedLock);
    g_mapping = hMap;
    g_shared = view;
    ReleaseSRWLockExclusive(&g_sharedLock);

    if (MH_Initialize() != MH_OK) {
        AcquireSRWLockExclusive(&g_sharedLock);
        g_shared = nullptr;
        g_mapping = nullptr;
        ReleaseSRWLockExclusive(&g_sharedLock);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        FreeLibraryAndExitThread(g_selfModule, 3);
        return 3;
    }

    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    const bool qpcOk = installHookForExport(hKernel32, "QueryPerformanceCounter", reinterpret_cast<LPVOID>(&hookedQpc), reinterpret_cast<LPVOID *>(&g_origQpc));
    const bool gtc64Ok = installHookForExport(hKernel32, "GetTickCount64", reinterpret_cast<LPVOID>(&hookedGtc64), reinterpret_cast<LPVOID *>(&g_origGtc64));
    const bool gtc32Ok = installHookForExport(hKernel32, "GetTickCount", reinterpret_cast<LPVOID>(&hookedGtc32), reinterpret_cast<LPVOID *>(&g_origGtc32));

    if (!qpcOk || !gtc64Ok || !gtc32Ok) {
        MH_Uninitialize();
        AcquireSRWLockExclusive(&g_sharedLock);
        g_shared = nullptr;
        g_mapping = nullptr;
        ReleaseSRWLockExclusive(&g_sharedLock);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        FreeLibraryAndExitThread(g_selfModule, 5);
        return 5;
    }

    // NEVER force-load winmm.dll; only hook timeGetTime if winmm.dll is already loaded!
    HMODULE hWinmm = GetModuleHandleW(L"winmm.dll");
    if (hWinmm) {
        installHookForExport(hWinmm, "timeGetTime", reinterpret_cast<LPVOID>(&hookedTgt), reinterpret_cast<LPVOID *>(&g_origTgt));
    }

    // Seed baseline clocks before enabling hooks so the first hooked call starts cleanly at current real time.
    if (g_origQpc) {
        LARGE_INTEGER now{};
        if (g_origQpc(&now)) stepClock64(g_qpcClock, now.QuadPart);
    }
    if (g_origGtc64) {
        stepClock64(g_gtc64Clock, static_cast<int64_t>(g_origGtc64()));
    }
    if (g_origGtc32) {
        stepClock32(g_gtc32Clock, static_cast<uint32_t>(g_origGtc32()));
    }
    if (g_origTgt) {
        stepClock32(g_tgtClock, static_cast<uint32_t>(g_origTgt()));
    }

    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        MH_Uninitialize();
        AcquireSRWLockExclusive(&g_sharedLock);
        g_shared = nullptr;
        g_mapping = nullptr;
        ReleaseSRWLockExclusive(&g_sharedLock);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        FreeLibraryAndExitThread(g_selfModule, 4);
        return 4;
    }

    InterlockedExchange(&view->activeFlag, 1);

    // Watch for unload signal from host without spinning CPU.
    while (InterlockedCompareExchange(&g_unloading, 0, 0) == 0) {
        if (InterlockedCompareExchange(&view->unloadFlag, 0, 0) != 0) {
            break;
        }
        Sleep(20);
    }

    InterlockedExchange(&g_unloading, 1);
    MH_DisableHook(MH_ALL_HOOKS);

    // Drain all in-flight detour calls before tearing down trampolines and unmapping shared state.
    for (int i = 0; i < 2000 && InterlockedCompareExchange(&g_activeHookCalls, 0, 0) > 0; ++i) {
        Sleep(1);
    }
    Sleep(20);

    MH_Uninitialize();

    AcquireSRWLockExclusive(&g_sharedLock);
    g_shared = nullptr;
    g_mapping = nullptr;
    ReleaseSRWLockExclusive(&g_sharedLock);

    // Signal activeFlag = 0 only AFTER hooks & MinHook are completely torn down so host can safely detach/re-attach.
    InterlockedExchange(&view->activeFlag, 0);

    UnmapViewOfFile(view);
    CloseHandle(hMap);

    FreeLibraryAndExitThread(g_selfModule, 0);
    return 0;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved)
{
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_selfModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
        HANDLE hThread = CreateThread(nullptr, 0, initAndWatchThread, nullptr, 0, nullptr);
        if (!hThread) {
            return FALSE;
        }
        CloseHandle(hThread);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        InterlockedExchange(&g_unloading, 1);
        (void)lpReserved;
    }
    return TRUE;
}
