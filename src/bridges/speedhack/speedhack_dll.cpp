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

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <intrin.h>

#include "MinHook.h"
#include "native_host_watchdog.h"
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

HMODULE                             g_selfModule = nullptr;
HANDLE                              g_mapping    = nullptr;
std::atomic<SpeedhackSharedState *> g_shared{nullptr};
std::atomic<LONG>                   g_unloading{0};
std::atomic<LONG>                   g_activeHookCalls{0};

struct HookCallGuard {
    HookCallGuard() noexcept { g_activeHookCalls.fetch_add(1, std::memory_order_acq_rel); }
    ~HookCallGuard() noexcept { g_activeHookCalls.fetch_sub(1, std::memory_order_acq_rel); }
};

struct alignas(64) LockFreeClock64 {
    std::atomic<uint32_t> seq{0}; // even = consistent snapshot, odd = cold-path re-anchoring
    std::atomic<int64_t> realBase{0};
    std::atomic<int64_t> virtualBase{0};
    std::atomic<double> multiplier{1.0};
    std::atomic<LONG> seenGeneration{-1};
    std::atomic<bool> initialized{false};

    alignas(8) std::atomic<int64_t> lastReturned{0};
    SRWLOCK anchorLock = SRWLOCK_INIT; // cold path only (init or speed generation change)
};

struct alignas(64) LockFreeClock32 {
    std::atomic<uint32_t> seq{0}; // even = consistent snapshot, odd = cold-path re-anchoring
    std::atomic<uint32_t> realBase{0};
    std::atomic<uint64_t> virtualBase{0};
    std::atomic<double> multiplier{1.0};
    std::atomic<LONG> seenGeneration{-1};
    std::atomic<bool> initialized{false};

    alignas(8) std::atomic<uint64_t> lastReturned{0};
    SRWLOCK anchorLock = SRWLOCK_INIT; // cold path only (init, speed change, or 32-bit epoch wrap)
};

LockFreeClock64 g_qpcClock;
LockFreeClock64 g_gtc64Clock;
LockFreeClock32 g_gtc32Clock;
LockFreeClock32 g_tgtClock;

LONG readCurrentGenerationFast(bool &unloadingOut) noexcept
{
    if (g_unloading.load(std::memory_order_acquire) != 0) {
        unloadingOut = true;
        return 0;
    }
    unloadingOut = false;
    SpeedhackSharedState *s = g_shared.load(std::memory_order_acquire);
    if (s && s->magic == kSpeedhackSharedMagic && s->version == kSpeedhackSharedVersion) {
        const LONG gen = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->generation));
        std::atomic_thread_fence(std::memory_order_acquire);
        return gen;
    }
    return 0;
}

void readCurrentParams(double &multOut, LONG &genOut) noexcept
{
    multOut = 1.0;
    genOut = 0;
    if (g_unloading.load(std::memory_order_acquire) != 0) {
        return;
    }
    SpeedhackSharedState *s = g_shared.load(std::memory_order_acquire);
    if (s && s->magic == kSpeedhackSharedMagic && s->version == kSpeedhackSharedVersion) {
        genOut = InterlockedCompareExchange(&s->generation, 0, 0);
        const double m = speedhackLoadMultiplier(s);
        if (std::isfinite(m) && m >= 0.05 && m <= 20.0) {
            multOut = m;
        }
    }
}

int64_t stepClock64(LockFreeClock64 &c, int64_t realNow) noexcept
{
    // Lock-free Seqlock + CAS fast path (zero SRWLOCK, zero shared cache-line writes)
    for (;;) {
        const uint32_t s1 = c.seq.load(std::memory_order_acquire);
        if (s1 & 1u) {
            YieldProcessor();
            continue;
        }
        const bool init = c.initialized.load(std::memory_order_relaxed);
        const int64_t rBase = c.realBase.load(std::memory_order_relaxed);
        const int64_t vBase = c.virtualBase.load(std::memory_order_relaxed);
        const double mult = c.multiplier.load(std::memory_order_relaxed);
        const LONG seenGen = c.seenGeneration.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = c.seq.load(std::memory_order_relaxed);
        if (s1 != s2) {
            continue;
        }

        bool unloading = false;
        const LONG curGen = readCurrentGenerationFast(unloading);
        if (init && !unloading && curGen == seenGen) {
            int64_t realDelta = realNow - rBase;
            if (realDelta < 0) realDelta = 0;
            const double scaled = static_cast<double>(realDelta) * mult;
            const int64_t virtNow = vBase + static_cast<int64_t>(scaled);

            int64_t prev = c.lastReturned.load(std::memory_order_acquire);
            while (virtNow > prev) {
                if (c.lastReturned.compare_exchange_weak(
                        prev, virtNow, std::memory_order_acq_rel, std::memory_order_acquire)) {
                    return virtNow;
                }
            }
            return prev;
        }
        if (init && unloading && seenGen == 0 && mult == 1.0) {
            int64_t realDelta = realNow - rBase;
            if (realDelta < 0) realDelta = 0;
            const int64_t virtNow = vBase + realDelta;
            int64_t prev = c.lastReturned.load(std::memory_order_acquire);
            while (virtNow > prev) {
                if (c.lastReturned.compare_exchange_weak(
                        prev, virtNow, std::memory_order_acq_rel, std::memory_order_acquire)) {
                    return virtNow;
                }
            }
            return prev;
        }
        break;
    }

    // Cold path: initialize or re-anchor on speed multiplier / generation change
    AcquireSRWLockExclusive(&c.anchorLock);
    double mult = 1.0;
    LONG gen = 0;
    readCurrentParams(mult, gen);

    if (!c.initialized.load(std::memory_order_relaxed)) {
        const uint32_t s = c.seq.load(std::memory_order_relaxed);
        c.seq.store(s + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        c.realBase.store(realNow, std::memory_order_relaxed);
        c.virtualBase.store(realNow, std::memory_order_relaxed);
        c.multiplier.store(mult, std::memory_order_relaxed);
        c.seenGeneration.store(gen, std::memory_order_relaxed);
        c.initialized.store(true, std::memory_order_relaxed);

        int64_t prev = c.lastReturned.load(std::memory_order_acquire);
        int64_t retVal = realNow;
        while (retVal > prev) {
            if (c.lastReturned.compare_exchange_weak(
                    prev, retVal, std::memory_order_acq_rel, std::memory_order_acquire)) {
                break;
            }
        }
        if (prev > retVal) retVal = prev;
        std::atomic_thread_fence(std::memory_order_release);
        c.seq.store(s + 2u, std::memory_order_relaxed);
        ReleaseSRWLockExclusive(&c.anchorLock);
        return retVal;
    }

    const int64_t curRealBase = c.realBase.load(std::memory_order_relaxed);
    const int64_t curVirtualBase = c.virtualBase.load(std::memory_order_relaxed);
    const double curMultiplier = c.multiplier.load(std::memory_order_relaxed);
    const LONG curSeenGen = c.seenGeneration.load(std::memory_order_relaxed);

    int64_t realDelta = realNow - curRealBase;
    if (realDelta < 0) realDelta = 0;
    const double scaled = static_cast<double>(realDelta) * curMultiplier;
    int64_t virtNow = curVirtualBase + static_cast<int64_t>(scaled);

    int64_t prev = c.lastReturned.load(std::memory_order_acquire);
    if (virtNow < prev) virtNow = prev;

    if (gen != curSeenGen || mult != curMultiplier) {
        const uint32_t s = c.seq.load(std::memory_order_relaxed);
        c.seq.store(s + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        // Re-read high-water mark after marking seq odd to minimize drift with concurrent fast-path readers
        prev = c.lastReturned.load(std::memory_order_acquire);
        if (virtNow < prev) virtNow = prev;
        c.realBase.store(realNow, std::memory_order_relaxed);
        c.virtualBase.store(virtNow, std::memory_order_relaxed);
        c.multiplier.store(mult, std::memory_order_relaxed);
        c.seenGeneration.store(gen, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        c.seq.store(s + 2u, std::memory_order_relaxed);
    }

    while (virtNow > prev) {
        if (c.lastReturned.compare_exchange_weak(
                prev, virtNow, std::memory_order_acq_rel, std::memory_order_acquire)) {
            ReleaseSRWLockExclusive(&c.anchorLock);
            return virtNow;
        }
    }
    ReleaseSRWLockExclusive(&c.anchorLock);
    return prev;
}

DWORD stepClock32(LockFreeClock32 &c, uint32_t realNow) noexcept
{
    // Lock-free Seqlock + CAS fast path
    for (;;) {
        const uint32_t s1 = c.seq.load(std::memory_order_acquire);
        if (s1 & 1u) {
            YieldProcessor();
            continue;
        }
        const bool init = c.initialized.load(std::memory_order_relaxed);
        const uint32_t rBase = c.realBase.load(std::memory_order_relaxed);
        const uint64_t vBase = c.virtualBase.load(std::memory_order_relaxed);
        const double mult = c.multiplier.load(std::memory_order_relaxed);
        const LONG seenGen = c.seenGeneration.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = c.seq.load(std::memory_order_relaxed);
        if (s1 != s2) {
            continue;
        }

        bool unloading = false;
        const LONG curGen = readCurrentGenerationFast(unloading);
        if (init && ((!unloading && curGen == seenGen) || (unloading && seenGen == 0 && mult == 1.0))) {
            uint32_t realDelta = static_cast<uint32_t>(realNow - rBase);
            if (realDelta > 0x80000000u) {
                realDelta = 0;
            } else if (realDelta > 0x10000000u) {
                break; // Re-anchor periodically before 32-bit wrap
            }
            const double scaled = static_cast<double>(realDelta) * mult;
            const uint64_t virtNow = vBase + static_cast<uint64_t>(scaled);

            uint64_t prev = c.lastReturned.load(std::memory_order_acquire);
            while (virtNow > prev) {
                if (c.lastReturned.compare_exchange_weak(
                        prev, virtNow, std::memory_order_acq_rel, std::memory_order_acquire)) {
                    return static_cast<DWORD>(virtNow & 0xFFFFFFFFu);
                }
            }
            return static_cast<DWORD>(prev & 0xFFFFFFFFu);
        }
        break;
    }

    // Cold path: initialize, re-anchor on generation/multiplier change, or handle 32-bit epoch advance
    AcquireSRWLockExclusive(&c.anchorLock);
    double mult = 1.0;
    LONG gen = 0;
    readCurrentParams(mult, gen);

    if (!c.initialized.load(std::memory_order_relaxed)) {
        const uint32_t s = c.seq.load(std::memory_order_relaxed);
        c.seq.store(s + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        c.realBase.store(realNow, std::memory_order_relaxed);
        c.virtualBase.store(static_cast<uint64_t>(realNow), std::memory_order_relaxed);
        c.multiplier.store(mult, std::memory_order_relaxed);
        c.seenGeneration.store(gen, std::memory_order_relaxed);
        c.initialized.store(true, std::memory_order_relaxed);

        const uint64_t initVal = static_cast<uint64_t>(realNow);
        uint64_t prev = c.lastReturned.load(std::memory_order_acquire);
        uint64_t retVal = initVal;
        while (retVal > prev) {
            if (c.lastReturned.compare_exchange_weak(
                    prev, retVal, std::memory_order_acq_rel, std::memory_order_acquire)) {
                break;
            }
        }
        if (prev > retVal) retVal = prev;
        std::atomic_thread_fence(std::memory_order_release);
        c.seq.store(s + 2u, std::memory_order_relaxed);
        ReleaseSRWLockExclusive(&c.anchorLock);
        return static_cast<DWORD>(retVal & 0xFFFFFFFFu);
    }

    const uint32_t curRealBase = c.realBase.load(std::memory_order_relaxed);
    const uint64_t curVirtualBase = c.virtualBase.load(std::memory_order_relaxed);
    const double curMultiplier = c.multiplier.load(std::memory_order_relaxed);
    const LONG curSeenGen = c.seenGeneration.load(std::memory_order_relaxed);

    uint32_t realDelta = static_cast<uint32_t>(realNow - curRealBase);
    bool wrappedBackward = false;
    if (realDelta > 0x80000000u) {
        realDelta = 0;
        wrappedBackward = true;
    }

    const double scaled = static_cast<double>(realDelta) * curMultiplier;
    uint64_t virtNow = curVirtualBase + static_cast<uint64_t>(scaled);
    uint64_t prev = c.lastReturned.load(std::memory_order_acquire);
    if (virtNow < prev) virtNow = prev;

    if (gen != curSeenGen || mult != curMultiplier || realDelta > 0x10000000u || wrappedBackward) {
        const uint32_t s = c.seq.load(std::memory_order_relaxed);
        c.seq.store(s + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        prev = c.lastReturned.load(std::memory_order_acquire);
        if (virtNow < prev) virtNow = prev;
        c.realBase.store(realNow, std::memory_order_relaxed);
        c.virtualBase.store(virtNow, std::memory_order_relaxed);
        c.multiplier.store(mult, std::memory_order_relaxed);
        c.seenGeneration.store(gen, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        c.seq.store(s + 2u, std::memory_order_relaxed);
    }

    while (virtNow > prev) {
        if (c.lastReturned.compare_exchange_weak(
                prev, virtNow, std::memory_order_acq_rel, std::memory_order_acquire)) {
            ReleaseSRWLockExclusive(&c.anchorLock);
            return static_cast<DWORD>(virtNow & 0xFFFFFFFFu);
        }
    }
    ReleaseSRWLockExclusive(&c.anchorLock);
    return static_cast<DWORD>(prev & 0xFFFFFFFFu);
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

using agt::native_watchdog::checkHostTerminated;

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

    DWORD watchedHostPid = 0;
    HANDLE hHost = nullptr;
    if (checkHostTerminated(&view->hostPid, watchedHostPid, hHost)) {
        if (hHost) CloseHandle(hHost);
        InterlockedExchange(&view->unloadFlag, 1);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        FreeLibraryAndExitThread(g_selfModule, 0);
        return 0;
    }

    g_mapping = hMap;
    g_shared.store(view, std::memory_order_release);

    if (MH_Initialize() != MH_OK) {
        if (hHost) CloseHandle(hHost);
        g_shared.store(nullptr, std::memory_order_release);
        g_mapping = nullptr;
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
        if (hHost) CloseHandle(hHost);
        MH_Uninitialize();
        g_shared.store(nullptr, std::memory_order_release);
        g_mapping = nullptr;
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
        if (hHost) CloseHandle(hHost);
        MH_Uninitialize();
        g_shared.store(nullptr, std::memory_order_release);
        g_mapping = nullptr;
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        FreeLibraryAndExitThread(g_selfModule, 4);
        return 4;
    }

    InterlockedExchange(&view->activeFlag, 1);

    // Watch for unload signal or host process termination without spinning CPU.
    while (g_unloading.load(std::memory_order_acquire) == 0) {
        if (InterlockedCompareExchange(&view->unloadFlag, 0, 0) != 0) {
            break;
        }
        if (checkHostTerminated(&view->hostPid, watchedHostPid, hHost)) {
            InterlockedExchange(&view->unloadFlag, 1);
            break;
        }
        Sleep(20);
    }

    g_unloading.store(1, std::memory_order_release);
    MH_DisableHook(MH_ALL_HOOKS);

    // Drain all in-flight detour calls before tearing down trampolines and unmapping shared state.
    for (int i = 0; i < 2000 && g_activeHookCalls.load(std::memory_order_acquire) > 0; ++i) {
        Sleep(1);
    }
    Sleep(20);

    MH_Uninitialize();

    g_shared.store(nullptr, std::memory_order_release);
    g_mapping = nullptr;

    // Signal activeFlag = 0 only AFTER hooks & MinHook are completely torn down so host can safely detach/re-attach.
    InterlockedExchange(&view->activeFlag, 0);

    UnmapViewOfFile(view);
    CloseHandle(hMap);
    if (hHost) {
        CloseHandle(hHost);
        hHost = nullptr;
    }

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
        g_unloading.store(1, std::memory_order_release);
        (void)lpReserved;
    }
    return TRUE;
}
