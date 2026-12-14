// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Universal x64/x86 in-place Win32 GDI + DirectWrite text translation hook DLL.
// - Zero external floating subtitle window / zero in-game rendering UI / zero Qt dependencies.
// - DllMain does minimal work (DisableThreadLibraryCalls + spawn init thread).
// - MinHook inline trampolines:
//     * Font charset fix: CreateFontIndirectA/W, CreateFontA/W (SHIFTJIS -> GB2312/DEFAULT)
//     * Whole-sentence GDI: TextOutW/A, ExtTextOutW/A (skip ETO_GLYPH_INDEX, mask ETO_PDY when lpDx=nullptr),
//       DrawTextW/A, DrawTextExW/A (skip DT_MODIFYSTRING, ANSI hits upgrade cleanly to *W trampolines)
//     * Whole-sentence DirectWrite (only if dwrite.dll is already loaded):
//       DWriteCreateFactory + IDWriteFactory::CreateTextLayout / CreateGdiCompatibleTextLayout
// - SRWLOCK O(1) cache + epoch-fenced bounded sync-wait + WinHTTP background batcher (thread-local handles only).
// - Safe unload: fence g_dwriteHookLock, disable hooks, wake CV, join worker, drain active hook calls.

#include "detail/native_text_internal.h"
#include "MinHook.h"
#include "native_host_watchdog.h"

#include <cwchar>
#include <intrin.h>

namespace ntext_detail {

HMODULE                              g_selfModule = nullptr;
HANDLE                               g_mapping    = nullptr;
std::atomic<NativeTextSharedState *> g_shared{nullptr};

std::atomic<bool>     g_fastEnabled{false};
std::atomic<bool>     g_fastCharsetPatch{false};
std::atomic<uint32_t> g_fastSyncWaitMs{0};

CRITICAL_SECTION g_dwriteHookLock;
bool             g_dwriteHookLockInit = false;

SRWLOCK            g_cacheLock      = SRWLOCK_INIT;
CONDITION_VARIABLE g_cacheCv        = CONDITION_VARIABLE_INIT;
uint64_t           g_batchDoneEpoch = 0;

CRITICAL_SECTION g_queueLock;
bool             g_queueLockInit = false;
HANDLE           g_queueEvent    = nullptr;

HANDLE            g_httpThread   = nullptr;
DWORD             g_initThreadId = 0;
DWORD             g_httpThreadId = 0;
std::atomic<LONG> g_unloading{0};
std::atomic<LONG> g_activeHookCalls{0};

namespace {

void syncFastFlagsFromShared(NativeTextSharedState *s) noexcept
{
    if (!s || s->magic != kNativeTextMagic || s->version != kNativeTextVersion) {
        g_fastEnabled.store(false, std::memory_order_relaxed);
        g_fastCharsetPatch.store(false, std::memory_order_relaxed);
        g_fastSyncWaitMs.store(0, std::memory_order_relaxed);
        return;
    }
    const LONG enabledRaw = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->enabledFlag));
    const LONG unloadRaw  = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->unloadFlag));
    const LONG charsetRaw = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->charsetPatchFlag));
    const LONG waitRaw    = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->syncWaitMs));
    std::atomic_thread_fence(std::memory_order_acquire);

    const bool en = (enabledRaw != 0) && (unloadRaw == 0);
    const bool cs = en && (charsetRaw != 0);
    uint32_t ms = 0;
    if (waitRaw > 0) {
        ms = static_cast<uint32_t>(waitRaw);
        if (ms > kMaxSyncWaitMs) ms = kMaxSyncWaitMs;
    }
    const bool prevEn = g_fastEnabled.exchange(en, std::memory_order_acq_rel);
    if (!prevEn && en) {
        clearCooldowns();
    }
    if (g_fastCharsetPatch.load(std::memory_order_relaxed) != cs) {
        g_fastCharsetPatch.store(cs, std::memory_order_relaxed);
    }
    if (g_fastSyncWaitMs.load(std::memory_order_relaxed) != ms) {
        g_fastSyncWaitMs.store(ms, std::memory_order_relaxed);
    }
}

using agt::native_watchdog::checkHostTerminated;

DWORD WINAPI initAndWatchThread(LPVOID)
{
    g_initThreadId = GetCurrentThreadId();

    wchar_t mapName[128];
    std::swprintf(mapName, 128, L"Local\\anonGameTools_ntext_%lu", static_cast<unsigned long>(GetCurrentProcessId()));

    HANDLE hMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapName);
    if (!hMap) {
        FreeLibraryAndExitThread(g_selfModule, 1);
        return 1;
    }
    auto *view = static_cast<NativeTextSharedState *>(
        MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NativeTextSharedState)));
    if (!view || view->magic != kNativeTextMagic || view->version != kNativeTextVersion) {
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
    syncFastFlagsFromShared(view);

    InitializeCriticalSection(&g_queueLock);
    g_queueLockInit = true;
    InitializeCriticalSection(&g_dwriteHookLock);
    g_dwriteHookLockInit = true;
    g_queueEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    g_httpThread = CreateThread(nullptr, 0, httpBatchWorkerThread, nullptr, 0, nullptr);

    bool mhInitialized = false;
    if (MH_Initialize() != MH_OK) {
        InterlockedExchange(&view->errorCode, 1);
    } else {
        mhInitialized = true;
        bool anyTextHook = false;
        if (!installAllNativeTextHooks(anyTextHook)) {
            InterlockedExchange(&view->errorCode, 2);
        } else {
            InterlockedExchange(&view->errorCode, 0);
            InterlockedExchange(&view->hooksReadyFlag, 1);
        }
    }

    // Watch for unload signal or host process termination without spinning CPU
    while (g_unloading.load(std::memory_order_acquire) == 0) {
        syncFastFlagsFromShared(view);
        if (InterlockedCompareExchange(&view->unloadFlag, 0, 0) != 0) {
            break;
        }
        if (checkHostTerminated(&view->hostPid, watchedHostPid, hHost)) {
            InterlockedExchange(&view->unloadFlag, 1);
            break;
        }
        Sleep(20);
    }

    // Safe teardown sequence:
    // 1) Mark unloading and race-free wake any threads blocked in sync-wait CV
    g_unloading.store(1, std::memory_order_release);
    AcquireSRWLockExclusive(&g_cacheLock);
    ++g_batchDoneEpoch;
    ReleaseSRWLockExclusive(&g_cacheLock);
    WakeAllConditionVariable(&g_cacheCv);

    // 2) Fence g_dwriteHookLock BEFORE disabling hooks so any in-flight installDWriteVtableHooks
    //    finishes before MH_DisableHook and can never call MH_EnableHook afterward.
    if (g_dwriteHookLockInit) {
        EnterCriticalSection(&g_dwriteHookLock);
        LeaveCriticalSection(&g_dwriteHookLock);
    }

    // 3) Disable all MinHook trampolines so no new callers enter detours
    if (mhInitialized) {
        MH_DisableHook(MH_ALL_HOOKS);
    }

    // 4) Wake WinHTTP background worker and wait boundedly for exit (synchronous HINTERNET
    //    handles are closed strictly on the owning worker thread with bounded loopback timeouts).
    if (g_queueEvent) SetEvent(g_queueEvent);

    bool httpThreadExited = true;
    if (g_httpThread) {
        httpThreadExited = (WaitForSingleObject(g_httpThread, 5000) == WAIT_OBJECT_0);
        CloseHandle(g_httpThread);
        g_httpThread = nullptr;
    }

    // 5) Drain all active hook calls before tearing down trampolines/locks/shared memory
    for (int i = 0; i < 1500 && g_activeHookCalls.load(std::memory_order_acquire) > 0; ++i) {
        WakeAllConditionVariable(&g_cacheCv);
        Sleep(1);
    }
    Sleep(15);

    const bool drainedCleanly = httpThreadExited && (g_activeHookCalls.load(std::memory_order_acquire) == 0);
    if (!drainedCleanly) {
        if (hHost) {
            CloseHandle(hHost);
            hHost = nullptr;
        }
        // Safety guard: never unmap .text or destroy trampolines/locks while a hook frame or worker thread is live
        InterlockedExchange(&view->hooksReadyFlag, 0);
        ExitThread(0);
        return 0;
    }

    if (mhInitialized) {
        MH_Uninitialize();
    }

    g_shared.store(nullptr, std::memory_order_release);
    g_mapping = nullptr;

    InterlockedExchange(&view->hooksReadyFlag, 0);
    UnmapViewOfFile(view);
    CloseHandle(hMap);
    if (hHost) {
        CloseHandle(hHost);
        hHost = nullptr;
    }

    if (g_queueEvent) {
        CloseHandle(g_queueEvent);
        g_queueEvent = nullptr;
    }
    if (g_dwriteHookLockInit) {
        DeleteCriticalSection(&g_dwriteHookLock);
        g_dwriteHookLockInit = false;
    }
    if (g_queueLockInit) {
        DeleteCriticalSection(&g_queueLock);
        g_queueLockInit = false;
    }

    FreeLibraryAndExitThread(g_selfModule, 0);
    return 0;
}

} // namespace

bool isTranslationEnabled() noexcept
{
    if (g_unloading.load(std::memory_order_acquire) != 0) return false;
    NativeTextSharedState *s = g_shared.load(std::memory_order_acquire);
    if (!s || s->magic != kNativeTextMagic || s->version != kNativeTextVersion) return false;
    const LONG enabledRaw = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->enabledFlag));
    const LONG unloadRaw  = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->unloadFlag));
    std::atomic_thread_fence(std::memory_order_acquire);
    const bool en = (enabledRaw != 0) && (unloadRaw == 0);
    const bool prevEn = g_fastEnabled.exchange(en, std::memory_order_acq_rel);
    if (!prevEn && en) {
        clearCooldowns();
    }
    return en;
}

bool isCharsetPatchActive() noexcept
{
    if (g_unloading.load(std::memory_order_acquire) != 0) return false;
    NativeTextSharedState *s = g_shared.load(std::memory_order_acquire);
    if (!s || s->magic != kNativeTextMagic || s->version != kNativeTextVersion) return false;
    const LONG enabledRaw = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->enabledFlag));
    const LONG unloadRaw  = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->unloadFlag));
    const LONG charsetRaw = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->charsetPatchFlag));
    std::atomic_thread_fence(std::memory_order_acquire);
    const bool active = (enabledRaw != 0) && (unloadRaw == 0) && (charsetRaw != 0);
    if (g_fastCharsetPatch.load(std::memory_order_relaxed) != active) {
        g_fastCharsetPatch.store(active, std::memory_order_relaxed);
    }
    return active;
}

uint32_t currentSyncWaitMs() noexcept
{
    NativeTextSharedState *s = g_shared.load(std::memory_order_acquire);
    if (!s || s->magic != kNativeTextMagic || s->version != kNativeTextVersion) return 0;
    const LONG raw = __iso_volatile_load32(reinterpret_cast<const volatile int *>(&s->syncWaitMs));
    std::atomic_thread_fence(std::memory_order_acquire);
    uint32_t ms = 0;
    if (raw > 0) {
        ms = static_cast<uint32_t>(raw);
        if (ms > kMaxSyncWaitMs) ms = kMaxSyncWaitMs;
    }
    if (g_fastSyncWaitMs.load(std::memory_order_relaxed) != ms) {
        g_fastSyncWaitMs.store(ms, std::memory_order_relaxed);
    }
    return ms;
}

} // namespace ntext_detail

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved)
{
    if (fdwReason == DLL_PROCESS_ATTACH) {
        ntext_detail::g_selfModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
        HANDLE hThread = CreateThread(nullptr, 0, ntext_detail::initAndWatchThread, nullptr, 0, nullptr);
        if (!hThread) {
            return FALSE;
        }
        CloseHandle(hThread);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        ntext_detail::g_unloading.store(1, std::memory_order_release);
        (void)lpReserved;
    }
    return TRUE;
}
