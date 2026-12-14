// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Pure Win32 32-bit RGSS1/2/3 live translation hook DLL.
// - Zero UI / zero graphics hooks / zero Qt dependencies.
// - DllMain does minimal work (DisableThreadLibraryCalls + spawn init thread).
// - Main-thread one-shot PeekMessageW/A bootstrap executes RGSSEval(rgss_hook.rb)
//   strictly on the RGSS main thread, then immediately MH_DisableHook -> 0ns steady state.
// - agt_rgss_lookup does O(1) SRWLOCK-shared cache lookup (<0.01ms, zero main-thread I/O)
//   and enqueues misses to a bounded 2048-entry WinHTTP background batcher thread.

#include "detail/rgss_bridge_internal.h"

#include <tlhelp32.h>

#include <cstring>
#include <cwchar>
#include <intrin.h>

#include "MinHook.h"
#include "native_host_watchdog.h"
#include "rgss_hook_rb.h"

namespace rgss_detail {

std::atomic<RgssBridgeSharedState *> g_shared{nullptr};
std::atomic<bool>                    g_fastEnabled{false};
SRWLOCK                              g_cacheLock = SRWLOCK_INIT;
CRITICAL_SECTION                     g_queueLock;
bool                                 g_queueLockInit = false;
HANDLE                               g_queueEvent    = nullptr;
DWORD                                g_initThreadId  = 0;
DWORD                                g_httpThreadId  = 0;
std::atomic<LONG>                    g_unloading{0};
std::atomic<LONG>                    g_activeHookCalls{0};
std::atomic<LONG>                    g_pollVersion{0};

bool isEnabledFast() noexcept
{
    if (g_unloading.load(std::memory_order_acquire) != 0) return false;
    RgssBridgeSharedState *s = g_shared.load(std::memory_order_acquire);
    if (!s || s->magic != kRgssBridgeMagic || s->version != kRgssBridgeVersion) return false;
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

} // namespace rgss_detail

namespace {

using namespace rgss_detail;

constexpr int kMaxBootstrapAttempts = 30;

using PeekMessageWFn = BOOL(WINAPI *)(LPMSG, HWND, UINT, UINT, UINT);
using PeekMessageAFn = BOOL(WINAPI *)(LPMSG, HWND, UINT, UINT, UINT);
using RgssEvalFn     = int(__cdecl *)(const char *);
using RgssGetBoolFn  = BOOL(__cdecl *)(const char *);

PeekMessageWFn g_origPeekMessageW = nullptr;
PeekMessageAFn g_origPeekMessageA = nullptr;

RgssEvalFn    g_pRgssEval    = nullptr;
RgssGetBoolFn g_pRgssGetBool = nullptr;

HMODULE           g_selfModule        = nullptr;
HANDLE            g_mapping           = nullptr;
HANDLE            g_bootstrapEvent    = nullptr;
HANDLE            g_httpThread        = nullptr;
std::atomic<LONG> g_mainThreadId{0};
std::atomic<LONG> g_bootstrapDone{0};
volatile LONG     g_inBootstrap       = 0;
volatile LONG     g_bootstrapAttempts = 0;
ULONGLONG         g_hookInstallTick   = 0;
ULONGLONG         g_lastTryTick       = 0;

std::string g_evalScript;

// Pure C SEH helpers (no C++ destructors in scope so /EHsc compiles cleanly)
int safeCallRgssGetBool(RgssGetBoolFn fn, const char *expr, int *sehFaultOut)
{
    *sehFaultOut = 0;
    __try {
        return fn(expr) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *sehFaultOut = 1;
        return 0;
    }
}

int safeCallRgssEval(RgssEvalFn fn, const char *script, int *sehFaultOut)
{
    *sehFaultOut = 0;
    __try {
        return fn(script);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *sehFaultOut = 1;
        return -1;
    }
}

void setSharedErrorCode(LONG code)
{
    if (RgssBridgeSharedState *s = g_shared.load(std::memory_order_acquire)) {
        InterlockedExchange(&s->errorCode, code);
    }
}

void tryBootstrapOnMainThread(HWND hWnd)
{
    if (g_bootstrapDone.load(std::memory_order_acquire) != 0) return;
    if (g_unloading.load(std::memory_order_acquire) != 0) return;

    const DWORD curTid = GetCurrentThreadId();
    if (curTid == g_initThreadId || curTid == g_httpThreadId) return;

    DWORD targetTid = static_cast<DWORD>(g_mainThreadId.load(std::memory_order_acquire));
    if (targetTid == 0) {
        const bool fallbackWindowElapsed = (g_hookInstallTick != 0 && (GetTickCount64() - g_hookInstallTick) >= 1000);
        if (hWnd != nullptr) {
            DWORD wndPid = 0;
            const DWORD wndTid = GetWindowThreadProcessId(hWnd, &wndPid);
            if (wndPid == GetCurrentProcessId() && wndTid != 0) {
                wchar_t cls[64] = {};
                const bool isRgssPlayer = (GetClassNameW(hWnd, cls, 64) > 0 && _wcsicmp(cls, L"RGSS Player") == 0);
                if (isRgssPlayer || fallbackWindowElapsed) {
                    LONG expected = 0;
                    g_mainThreadId.compare_exchange_strong(expected, static_cast<LONG>(wndTid), std::memory_order_acq_rel);
                    targetTid = static_cast<DWORD>(g_mainThreadId.load(std::memory_order_acquire));
                }
            }
        }
        if (targetTid == 0 && fallbackWindowElapsed) {
            LONG expected = 0;
            g_mainThreadId.compare_exchange_strong(expected, static_cast<LONG>(curTid), std::memory_order_acq_rel);
            targetTid = static_cast<DWORD>(g_mainThreadId.load(std::memory_order_acquire));
        }
    }
    if (targetTid == 0 || curTid != targetTid) return;

    const ULONGLONG now = GetTickCount64();
    if (g_lastTryTick != 0 && (now - g_lastTryTick) < 150) return;

    if (InterlockedCompareExchange(&g_inBootstrap, 1, 0) != 0) return;
    g_lastTryTick = now;

    if (g_bootstrapDone.load(std::memory_order_acquire) == 0 && g_pRgssEval) {
        bool readyToEval = true;
        if (g_pRgssGetBool) {
            int fault = 0;
            const LONG tried = InterlockedCompareExchange(&g_bootstrapAttempts, 0, 0);
            const char *probeExpr = (tried < 15)
                ? "begin; !!(defined?(::Window_Base) && defined?(::Bitmap) && ((defined?(::SceneManager) && ::SceneManager.respond_to?(:scene) && !::SceneManager.scene.nil?) || (defined?($scene) && !$scene.nil?))); rescue ::Exception; false; end"
                : "begin; !!(defined?(::Window_Base) && defined?(::Bitmap)); rescue ::Exception; false; end";
            const int ok = safeCallRgssGetBool(g_pRgssGetBool, probeExpr, &fault);
            if (fault || !ok) {
                readyToEval = false;
            }
        }

        if (readyToEval) {
            int fault = 0;
            const int rc = safeCallRgssEval(g_pRgssEval, g_evalScript.c_str(), &fault);
            if (!fault && rc == 0) {
                if (RgssBridgeSharedState *s = g_shared.load(std::memory_order_acquire)) {
                    InterlockedExchange(&s->hooksReadyFlag, 1);
                    InterlockedExchange(&s->errorCode, 0);
                }
                g_bootstrapDone.store(1, std::memory_order_release);
                if (g_bootstrapEvent) SetEvent(g_bootstrapEvent);
            } else {
                const LONG attempts = InterlockedIncrement(&g_bootstrapAttempts);
                if (attempts >= kMaxBootstrapAttempts) {
                    setSharedErrorCode(5);
                    g_bootstrapDone.store(1, std::memory_order_release);
                    if (g_bootstrapEvent) SetEvent(g_bootstrapEvent);
                }
            }
        } else {
            const LONG attempts = InterlockedIncrement(&g_bootstrapAttempts);
            if (attempts >= kMaxBootstrapAttempts) {
                setSharedErrorCode(4);
                g_bootstrapDone.store(1, std::memory_order_release);
                if (g_bootstrapEvent) SetEvent(g_bootstrapEvent);
            }
        }
    }

    InterlockedExchange(&g_inBootstrap, 0);
}

BOOL WINAPI hookedPeekMessageW(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg)
{
    HookCallGuard guard;
    const BOOL res = g_origPeekMessageW(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg);
    if (g_bootstrapDone.load(std::memory_order_acquire) == 0) {
        tryBootstrapOnMainThread(hWnd);
    }
    return res;
}

BOOL WINAPI hookedPeekMessageA(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg)
{
    HookCallGuard guard;
    const BOOL res = g_origPeekMessageA(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg);
    if (g_bootstrapDone.load(std::memory_order_acquire) == 0) {
        tryBootstrapOnMainThread(hWnd);
    }
    return res;
}

struct EnumWindowCtx {
    DWORD pid = 0;
    DWORD rgssTid = 0;
    DWORD fallbackTid = 0;
};

BOOL CALLBACK enumRgssWindowsProc(HWND hwnd, LPARAM lParam)
{
    auto *ctx = reinterpret_cast<EnumWindowCtx *>(lParam);
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid || tid == 0) return TRUE;

    wchar_t cls[64] = {};
    if (GetClassNameW(hwnd, cls, 64) > 0 && _wcsicmp(cls, L"RGSS Player") == 0) {
        ctx->rgssTid = tid;
        return FALSE;
    }
    if (ctx->fallbackTid == 0) {
        ctx->fallbackTid = tid;
    }
    return TRUE;
}

void detectMainThreadFromWindows(bool allowFallback)
{
    if (g_mainThreadId.load(std::memory_order_acquire) != 0) return;
    EnumWindowCtx ctx;
    ctx.pid = GetCurrentProcessId();
    EnumWindows(enumRgssWindowsProc, reinterpret_cast<LPARAM>(&ctx));
    DWORD chosen = ctx.rgssTid;
    if (chosen == 0 && allowFallback && g_hookInstallTick != 0
        && (GetTickCount64() - g_hookInstallTick) >= 1000) {
        chosen = ctx.fallbackTid;
    }
    if (chosen != 0) {
        LONG expected = 0;
        g_mainThreadId.compare_exchange_strong(expected, static_cast<LONG>(chosen), std::memory_order_acq_rel);
    }
}

bool startsWithNoCase(const wchar_t *str, const wchar_t *prefix)
{
    const size_t n = std::wcslen(prefix);
    return _wcsnicmp(str, prefix, n) == 0;
}

bool endsWithNoCase(const wchar_t *str, const wchar_t *suffix)
{
    const size_t len = std::wcslen(str);
    const size_t slen = std::wcslen(suffix);
    if (len < slen) return false;
    return _wcsicmp(str + (len - slen), suffix) == 0;
}

HMODULE findLoadedRgssModule(const char *preferredName)
{
    if (preferredName && preferredName[0] != '\0') {
        HMODULE h = GetModuleHandleA(preferredName);
        if (h) return h;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return nullptr;

    HMODULE found3 = nullptr;
    HMODULE found2 = nullptr;
    HMODULE found1 = nullptr;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            if (!endsWithNoCase(me.szModule, L".dll")) continue;
            if (startsWithNoCase(me.szModule, L"RGSS3")) {
                found3 = me.hModule;
                break;
            }
            if (!found2 && startsWithNoCase(me.szModule, L"RGSS2")) {
                found2 = me.hModule;
            } else if (!found1 && startsWithNoCase(me.szModule, L"RGSS1")) {
                found1 = me.hModule;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    if (found3) return found3;
    if (found2) return found2;
    return found1;
}

std::string buildRubySelfDllPathLiteral()
{
    wchar_t pathW[MAX_PATH] = {};
    const DWORD modLen = GetModuleFileNameW(g_selfModule, pathW, MAX_PATH);
    if (modLen == 0 || modLen >= MAX_PATH) {
        return "''";
    }
    // Use 8.3 short path when available so Win32API (LoadLibraryA) works even under non-ASCII install dirs
    wchar_t shortW[MAX_PATH] = {};
    const DWORD shortLen = GetShortPathNameW(pathW, shortW, MAX_PATH);
    std::wstring normW((shortLen > 0 && shortLen < MAX_PATH) ? shortW : pathW);
    for (wchar_t &wc : normW) {
        if (wc == L'\\') wc = L'/';
    }

    const int acpLen = WideCharToMultiByte(CP_ACP, 0, normW.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (acpLen <= 1) {
        return "''";
    }
    std::string acp(static_cast<size_t>(acpLen - 1), '\0');
    WideCharToMultiByte(CP_ACP, 0, normW.c_str(), -1, &acp[0], acpLen, nullptr, nullptr);

    // Pure-ASCII hex pack expression valid in both Ruby 1.8.1 and `# encoding: utf-8` Ruby 1.9.2
    // even if 8.3 short names are disabled on a non-ASCII install path.
    static constexpr char kHex[] = "0123456789abcdef";
    std::string literal = "['";
    literal.reserve(acp.size() * 2 + 16);
    for (char ch : acp) {
        const unsigned char b = static_cast<unsigned char>(ch);
        literal.push_back(kHex[b >> 4]);
        literal.push_back(kHex[b & 0x0F]);
    }
    literal.append("'].pack('H*')");
    return literal;
}

std::string buildEvalScript()
{
    std::string script(reinterpret_cast<const char *>(kRgssRubyHookScriptBytes), kRgssRubyHookScriptSize);
    const std::string placeholder = "__AGT_RGSS_DLL_PATH__";
    const std::string dllLiteral = buildRubySelfDllPathLiteral();
    size_t pos = 0;
    while ((pos = script.find(placeholder, pos)) != std::string::npos) {
        script.replace(pos, placeholder.size(), dllLiteral);
        pos += dllLiteral.size();
    }
    return script;
}

bool installHookForExport(HMODULE mod, const char *procName, LPVOID detour, LPVOID *origOut)
{
    if (!mod) return false;
    FARPROC target = GetProcAddress(mod, procName);
    if (!target) return false;
    return MH_CreateHook(reinterpret_cast<LPVOID>(target), detour, origOut) == MH_OK;
}

using agt::native_watchdog::checkHostTerminated;

DWORD WINAPI initAndWatchThread(LPVOID)
{
    g_initThreadId = GetCurrentThreadId();

    wchar_t mapName[128];
    std::swprintf(mapName, 128, L"Local\\anonGameTools_rgss_%lu", static_cast<unsigned long>(GetCurrentProcessId()));

    HANDLE hMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapName);
    if (!hMap) {
        FreeLibraryAndExitThread(g_selfModule, 1);
        return 1;
    }
    auto *view = static_cast<RgssBridgeSharedState *>(
        MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RgssBridgeSharedState)));
    if (!view || view->magic != kRgssBridgeMagic || view->version != kRgssBridgeVersion) {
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
    isEnabledFast();

    InitializeCriticalSection(&g_queueLock);
    g_queueLockInit = true;
    g_queueEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_bootstrapEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    char preferredDll[64] = {};
    std::memcpy(preferredDll, view->rgssDllName, sizeof(preferredDll) - 1);
    preferredDll[sizeof(preferredDll) - 1] = '\0';

    // Wait up to 10s (100ms step) for target RGSS*.dll to appear in process
    HMODULE hRgss = nullptr;
    for (int i = 0; i < 100 && g_unloading.load(std::memory_order_acquire) == 0; ++i) {
        if (InterlockedCompareExchange(&view->unloadFlag, 0, 0) != 0) break;
        if (checkHostTerminated(&view->hostPid, watchedHostPid, hHost)) {
            InterlockedExchange(&view->unloadFlag, 1);
            break;
        }
        hRgss = findLoadedRgssModule(preferredDll);
        if (hRgss) break;
        Sleep(100);
    }

    bool mhInitialized = false;
    if (!hRgss) {
        if (InterlockedCompareExchange(&view->unloadFlag, 0, 0) == 0) {
            InterlockedExchange(&view->errorCode, 1);
        }
    } else {
        g_pRgssEval = reinterpret_cast<RgssEvalFn>(GetProcAddress(hRgss, "RGSSEval"));
        g_pRgssGetBool = reinterpret_cast<RgssGetBoolFn>(GetProcAddress(hRgss, "RGSSGetBool"));
        if (!g_pRgssEval) {
            InterlockedExchange(&view->errorCode, 2);
        } else {
            g_evalScript = buildEvalScript();
            detectMainThreadFromWindows(/*allowFallback=*/false);
            g_httpThread = CreateThread(nullptr, 0, httpBatchWorkerThread, nullptr, 0, nullptr);

            if (MH_Initialize() != MH_OK) {
                InterlockedExchange(&view->errorCode, 3);
            } else {
                mhInitialized = true;
                HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
                const bool pmwOk = installHookForExport(hUser32, "PeekMessageW",
                                                        reinterpret_cast<LPVOID>(&hookedPeekMessageW),
                                                        reinterpret_cast<LPVOID *>(&g_origPeekMessageW));
                const bool pmaOk = installHookForExport(hUser32, "PeekMessageA",
                                                        reinterpret_cast<LPVOID>(&hookedPeekMessageA),
                                                        reinterpret_cast<LPVOID *>(&g_origPeekMessageA));

                g_hookInstallTick = GetTickCount64();
                if ((!pmwOk && !pmaOk) || MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
                    InterlockedExchange(&view->errorCode, 3);
                } else {
                    // Wait for one-shot main-thread bootstrap (up to 10s), then IMMEDIATELY disable PeekMessage hooks
                    const ULONGLONG waitStart = GetTickCount64();
                    while (g_bootstrapDone.load(std::memory_order_acquire) == 0
                           && g_unloading.load(std::memory_order_acquire) == 0
                           && InterlockedCompareExchange(&view->unloadFlag, 0, 0) == 0) {
                        if (checkHostTerminated(&view->hostPid, watchedHostPid, hHost)) {
                            InterlockedExchange(&view->unloadFlag, 1);
                            break;
                        }
                        detectMainThreadFromWindows(/*allowFallback=*/true);
                        if (WaitForSingleObject(g_bootstrapEvent, 50) == WAIT_OBJECT_0) break;
                        if (GetTickCount64() - waitStart >= 10000) {
                            InterlockedExchange(&view->errorCode, 4);
                            g_bootstrapDone.store(1, std::memory_order_release);
                            break;
                        }
                    }

                    // Immediately remove PeekMessageW/A hooks -> 0ns steady-state overhead!
                    MH_DisableHook(MH_ALL_HOOKS);
                }
            }
        }
    }

    // Watch for unload signal or host process termination without spinning CPU
    while (g_unloading.load(std::memory_order_acquire) == 0) {
        isEnabledFast();
        if (InterlockedCompareExchange(&view->unloadFlag, 0, 0) != 0) {
            break;
        }
        if (checkHostTerminated(&view->hostPid, watchedHostPid, hHost)) {
            InterlockedExchange(&view->unloadFlag, 1);
            break;
        }
        Sleep(20);
    }

    // Clean teardown sequence: stop exports/hooks, wake & join HTTP worker (which owns its WinHTTP handles), drain active calls
    g_unloading.store(1, std::memory_order_release);
    g_bootstrapDone.store(1, std::memory_order_release);
    if (g_queueEvent) SetEvent(g_queueEvent);

    bool httpThreadExited = true;
    if (g_httpThread) {
        httpThreadExited = (WaitForSingleObject(g_httpThread, 5000) == WAIT_OBJECT_0);
        CloseHandle(g_httpThread);
        g_httpThread = nullptr;
    }

    if (mhInitialized) {
        MH_DisableHook(MH_ALL_HOOKS);
    }

    // Drain all active hook & exported API calls before tearing down trampolines/locks/shared memory
    for (int i = 0; i < 2000 && g_activeHookCalls.load(std::memory_order_acquire) > 0; ++i) {
        Sleep(1);
    }
    Sleep(15);

    const bool drainedCleanly = httpThreadExited && (g_activeHookCalls.load(std::memory_order_acquire) == 0);
    if (!drainedCleanly) {
        if (hHost) {
            CloseHandle(hHost);
            hHost = nullptr;
        }
        // Safety guard: never unmap .text or destroy locks/trampolines while a hook frame or worker thread is still live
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

    if (g_bootstrapEvent) {
        CloseHandle(g_bootstrapEvent);
        g_bootstrapEvent = nullptr;
    }
    if (g_queueEvent) {
        CloseHandle(g_queueEvent);
        g_queueEvent = nullptr;
    }
    if (g_queueLockInit) {
        DeleteCriticalSection(&g_queueLock);
        g_queueLockInit = false;
    }

    FreeLibraryAndExitThread(g_selfModule, 0);
    return 0;
}

} // namespace

extern "C" {

int __stdcall agt_rgss_is_enabled(void)
{
    if (g_unloading.load(std::memory_order_acquire) != 0) return 0;
    rgss_detail::HookCallGuard guard;
    return rgss_detail::isEnabledFast() ? 1 : 0;
}

int __stdcall agt_rgss_poll_version(void)
{
    if (g_unloading.load(std::memory_order_acquire) != 0) return 0;
    rgss_detail::HookCallGuard guard;
    if (g_unloading.load(std::memory_order_acquire) != 0) return 0;

    const uint32_t enabled = rgss_detail::isEnabledFast() ? 1u : 0u;
    const LONG ver = rgss_detail::g_pollVersion.load(std::memory_order_acquire);
    // Low bit carries live enabled state so toggling ON/OFF triggers immediate Window_Command refresh
    return static_cast<int>((static_cast<uint32_t>(ver) << 1) | enabled);
}

int __stdcall agt_rgss_lookup(const char *srcBytes, int srcLen, char *dstBuf, int dstCap)
{
    if (g_unloading.load(std::memory_order_acquire) != 0) return 0;
    rgss_detail::HookCallGuard guard;
    if (!rgss_detail::isEnabledFast()) return 0;
    return rgss_detail::lookupAndQueueTranslation(srcBytes, srcLen, dstBuf, dstCap);
}

} // extern "C"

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
        rgss_detail::g_unloading.store(1, std::memory_order_release);
        (void)lpReserved;
    }
    return TRUE;
}
