#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "native_text_shared.h"

namespace ntext_detail {

inline constexpr size_t   kMaxPendingQueue  = 2048;
inline constexpr size_t   kMaxBatchSize     = 20;
inline constexpr size_t   kMaxCacheEntries  = 65536;
inline constexpr size_t   kMaxResponseBytes = 4 * 1024 * 1024;
inline constexpr size_t   kMaxTextChars     = 4096;
inline constexpr uint32_t kMaxSyncWaitMs    = 5000;

extern HMODULE                              g_selfModule;
extern HANDLE                               g_mapping;
extern std::atomic<NativeTextSharedState *> g_shared;

extern std::atomic<bool>     g_fastEnabled;
extern std::atomic<bool>     g_fastCharsetPatch;
extern std::atomic<uint32_t> g_fastSyncWaitMs;

extern CRITICAL_SECTION   g_dwriteHookLock;
extern bool               g_dwriteHookLockInit;

extern SRWLOCK            g_cacheLock;
extern CONDITION_VARIABLE g_cacheCv;
extern uint64_t           g_batchDoneEpoch;

extern CRITICAL_SECTION   g_queueLock;
extern bool               g_queueLockInit;
extern HANDLE             g_queueEvent;

extern HANDLE             g_httpThread;
extern DWORD              g_initThreadId;
extern DWORD              g_httpThreadId;
extern std::atomic<LONG>  g_unloading;
extern std::atomic<LONG>  g_activeHookCalls;

struct HookCallGuard {
    HookCallGuard() noexcept { g_activeHookCalls.fetch_add(1, std::memory_order_acq_rel); }
    ~HookCallGuard() noexcept { g_activeHookCalls.fetch_sub(1, std::memory_order_acq_rel); }
};

bool     isTranslationEnabled() noexcept;
bool     isCharsetPatchActive() noexcept;
uint32_t currentSyncWaitMs() noexcept;

void         clearCooldowns() noexcept;
std::wstring decodeAnsiToWide(const char *src, int len);
bool         translateWideInPlace(const wchar_t *ws, size_t len, std::wstring &outTranslated);
DWORD WINAPI httpBatchWorkerThread(LPVOID);

bool installAllNativeTextHooks(bool &anyTextHookOut);

} // namespace ntext_detail
