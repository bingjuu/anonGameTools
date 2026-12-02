// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Internal shared declarations between rgss_bridge_x86.cpp and rgss_bridge_batch.cpp.

#pragma once

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

#include "rgss_bridge_shared.h"

namespace rgss_detail {

inline constexpr size_t kMaxPendingQueue  = 2048;
inline constexpr size_t kMaxBatchSize     = 20;
inline constexpr size_t kMaxCacheEntries  = 65536;
inline constexpr size_t kMaxResponseBytes = 4 * 1024 * 1024;

struct TransparentStringHash {
    using is_transparent = void;
    size_t operator()(std::string_view sv) const noexcept
    {
        return std::hash<std::string_view>{}(sv);
    }
    size_t operator()(const std::string &s) const noexcept
    {
        return std::hash<std::string_view>{}(s);
    }
};

struct TransparentStringEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept
    {
        return a == b;
    }
};

extern std::atomic<RgssBridgeSharedState *> g_shared;
extern std::atomic<bool>                    g_fastEnabled;
extern SRWLOCK                              g_cacheLock;
extern CRITICAL_SECTION                     g_queueLock;
extern bool                                 g_queueLockInit;
extern HANDLE                               g_queueEvent;
extern DWORD                                g_initThreadId;
extern DWORD                                g_httpThreadId;
extern std::atomic<LONG>                    g_unloading;
extern std::atomic<LONG>                    g_activeHookCalls;
extern std::atomic<LONG>                    g_pollVersion;

struct HookCallGuard {
    HookCallGuard() noexcept { g_activeHookCalls.fetch_add(1, std::memory_order_acq_rel); }
    ~HookCallGuard() noexcept { g_activeHookCalls.fetch_sub(1, std::memory_order_acq_rel); }
};

bool         isEnabledFast() noexcept;
DWORD WINAPI httpBatchWorkerThread(LPVOID);
int          lookupAndQueueTranslation(const char *srcBytes, int srcLen, char *dstBuf, int dstCap);

} // namespace rgss_detail
