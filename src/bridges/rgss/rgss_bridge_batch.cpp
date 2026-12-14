// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Encoding normalization, JSON batch codec, persistent WinHTTP client, and O(1) Clock-LRU cache for rgss_bridge_x86.

#include "detail/rgss_bridge_internal.h"
#include "native_winhttp_client.h"

#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rgss_detail {
namespace {

inline constexpr DWORD     kWinHttpReceiveTimeoutMs = 30000;
inline constexpr ULONGLONG kMaxCooldownDelayMs      = 60000ULL;

using Utf8TransparentHash  = agt_native::TransparentHash<std::string, std::string_view>;
using Utf8TransparentEqual = agt_native::TransparentEqual<std::string_view>;

agt_native::ClockCache<std::string, std::string_view, std::string>       g_cache(kMaxCacheEntries);
std::deque<std::string>                                                  g_pendingQueue;
std::unordered_set<std::string, Utf8TransparentHash, Utf8TransparentEqual> g_inFlightSet;
agt_native::BoundedCooldownLru<std::string, std::string_view>            g_cooldowns(kMaxPendingQueue, kMaxCooldownDelayMs);

bool isAsciiIgnorableOnly(const char *s, size_t len) noexcept
{
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 0x80) return false;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return false;
    }
    return true;
}

std::string normalizeToUtf8(const char *srcBytes, int srcLen)
{
    if (!srcBytes || srcLen <= 0) return {};
    const size_t len = static_cast<size_t>(srcLen);
    if (agt_native::isValidUtf8(srcBytes, len)) {
        return std::string(srcBytes, len);
    }
    // Fallback: convert CP932 (Shift_JIS) -> UTF-16 -> UTF-8
    const int wlen = MultiByteToWideChar(932, 0, srcBytes, srcLen, nullptr, 0);
    if (wlen <= 0) {
        return std::string(srcBytes, len);
    }
    std::wstring wide(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(932, 0, srcBytes, srcLen, &wide[0], wlen);
    const int ulen = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, nullptr, 0, nullptr, nullptr);
    if (ulen <= 0) {
        return std::string(srcBytes, len);
    }
    std::string out(static_cast<size_t>(ulen), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), wlen, &out[0], ulen, nullptr, nullptr);
    return out;
}

} // namespace

void clearCooldowns() noexcept
{
    if (!g_queueLockInit) return;
    EnterCriticalSection(&g_queueLock);
    g_cooldowns.clear();
    LeaveCriticalSection(&g_queueLock);
}

DWORD WINAPI httpBatchWorkerThread(LPVOID)
{
    g_httpThreadId = GetCurrentThreadId();
    // Persistent Keep-Alive WinHTTP session & connect owned solely by this worker thread (RAII-closed on exit).
    agt_native::PersistentWinHttpClient httpClient(kWinHttpReceiveTimeoutMs);
    bool prevEnabled = false;
    uint32_t lastPort = 0;

    while (g_unloading.load(std::memory_order_acquire) == 0) {
        WaitForSingleObject(g_queueEvent, 100);
        if (g_unloading.load(std::memory_order_acquire) != 0) break;

        // Short coalescing window (15ms) so simultaneous lines batch together cleanly
        bool hasWork = false;
        EnterCriticalSection(&g_queueLock);
        hasWork = !g_pendingQueue.empty();
        LeaveCriticalSection(&g_queueLock);
        if (!hasWork) continue;

        Sleep(15);
        if (g_unloading.load(std::memory_order_acquire) != 0) break;

        while (g_unloading.load(std::memory_order_acquire) == 0) {
            std::vector<std::string> batch;
            EnterCriticalSection(&g_queueLock);
            while (!g_pendingQueue.empty() && batch.size() < kMaxBatchSize) {
                batch.push_back(std::move(g_pendingQueue.front()));
                g_pendingQueue.pop_front();
            }
            LeaveCriticalSection(&g_queueLock);
            if (batch.empty()) break;

            uint32_t port = 0;
            bool enabled = false;
            std::string sessionId;
            std::string token;
            RgssBridgeSharedState *s = g_shared.load(std::memory_order_acquire);
            if (s && s->magic == kRgssBridgeMagic && s->version == kRgssBridgeVersion) {
                port = s->serverPort;
                enabled = (InterlockedCompareExchange(&s->enabledFlag, 0, 0) != 0)
                       && (InterlockedCompareExchange(&s->unloadFlag, 0, 0) == 0);
                sessionId.assign(s->sessionId, strnlen(s->sessionId, sizeof(s->sessionId)));
                token.assign(s->translationToken, strnlen(s->translationToken, sizeof(s->translationToken)));
            }

            if ((!prevEnabled && enabled) || (port != 0 && lastPort != 0 && port != lastPort)) {
                clearCooldowns();
            }
            prevEnabled = enabled;
            if (port != 0) lastPort = port;

            bool batchSucceeded = false;
            std::vector<uint8_t> itemSucceeded(batch.size(), 0);
            if (enabled && port > 0) {
                std::vector<std::string> translated;
                if (agt_native::postBatchViaWinHttp(httpClient,
                                                    L"anonGameTools-rgss/1.0",
                                                    port,
                                                    sessionId,
                                                    token,
                                                    batch,
                                                    translated,
                                                    g_unloading,
                                                    kMaxResponseBytes)) {
                    batchSucceeded = true;
                    LONG added = 0;
                    AcquireSRWLockExclusive(&g_cacheLock);
                    for (size_t i = 0; i < batch.size(); ++i) {
                        if (!translated[i].empty()) {
                            g_cache.upsertExclusive(batch[i], std::move(translated[i]));
                            itemSucceeded[i] = 1;
                            ++added;
                        }
                    }
                    ReleaseSRWLockExclusive(&g_cacheLock);

                    if (added > 0) {
                        if (RgssBridgeSharedState *sh = g_shared.load(std::memory_order_acquire)) {
                            InterlockedExchangeAdd(&sh->translatedCount, added);
                        }
                        g_pollVersion.fetch_add(1, std::memory_order_acq_rel);
                    }
                }
            }

            const ULONGLONG nowMs = agt_native::monotonicNowMs();
            EnterCriticalSection(&g_queueLock);
            for (size_t i = 0; i < batch.size(); ++i) {
                g_inFlightSet.erase(batch[i]);
                if (batchSucceeded && itemSucceeded[i]) {
                    g_cooldowns.erase(batch[i]);
                } else if (enabled && port > 0 && g_unloading.load(std::memory_order_acquire) == 0) {
                    g_cooldowns.recordFailure(batch[i], nowMs);
                }
            }
            LeaveCriticalSection(&g_queueLock);
        }
    }
    return 0;
}

int lookupAndQueueTranslation(const char *srcBytes, int srcLen, char *dstBuf, int dstCap)
{
    if (!srcBytes || srcLen <= 0 || srcLen > 4096 || !dstBuf || dstCap <= 1) return 0;
    if (isAsciiIgnorableOnly(srcBytes, static_cast<size_t>(srcLen))) return 0;

    // Fast path: valid UTF-8 borrows srcBytes via std::string_view (ZERO heap allocation on cache hit!)
    std::string convertedUtf8;
    std::string_view keyView;
    const size_t len = static_cast<size_t>(srcLen);
    if (agt_native::isValidUtf8(srcBytes, len)) {
        keyView = std::string_view(srcBytes, len);
    } else {
        convertedUtf8 = normalizeToUtf8(srcBytes, srcLen);
        if (convertedUtf8.empty()) return 0;
        keyView = convertedUtf8;
    }

    // 1. O(1) concurrent read cache lookup (<0.01ms, shared SRWLOCK, zero network I/O)
    int hitLen = 0;
    AcquireSRWLockShared(&g_cacheLock);
    const bool hit = g_cache.lookupSharedWith(keyView, [&](const std::string &val) {
        const size_t copyLen = val.size() < static_cast<size_t>(dstCap - 1)
            ? val.size()
            : static_cast<size_t>(dstCap - 1);
        std::memcpy(dstBuf, val.data(), copyLen);
        dstBuf[copyLen] = '\0';
        hitLen = static_cast<int>(copyLen);
    });
    ReleaseSRWLockShared(&g_cacheLock);

    if (hit) {
        if (RgssBridgeSharedState *s = g_shared.load(std::memory_order_acquire)) {
            InterlockedIncrement(&s->cacheHits);
        }
        return hitLen;
    }

    // 2. Cache miss: deduplicate and enqueue to bounded 2048-entry queue, return 0 immediately
    if (g_queueLockInit && g_queueEvent) {
        const ULONGLONG nowMs = agt_native::monotonicNowMs();
        EnterCriticalSection(&g_queueLock);
        if (g_pendingQueue.size() < kMaxPendingQueue
            && g_inFlightSet.find(keyView) == g_inFlightSet.end()
            && !g_cooldowns.isCoolingDown(keyView, nowMs)) {
            std::string keyOwned = convertedUtf8.empty() ? std::string(keyView) : std::move(convertedUtf8);
            g_inFlightSet.insert(keyOwned);
            g_pendingQueue.push_back(std::move(keyOwned));
            SetEvent(g_queueEvent);
        }
        LeaveCriticalSection(&g_queueLock);
    }
    return 0;
}

} // namespace rgss_detail
