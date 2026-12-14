// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/native_text_internal.h"
#include "native_winhttp_client.h"

#include <cstring>
#include <deque>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace ntext_detail {

namespace {

inline constexpr DWORD     kWinHttpReceiveTimeoutMs = 30000;
inline constexpr ULONGLONG kMaxCooldownDelayMs      = 60000ULL;

using WideTransparentHash  = agt_native::TransparentHash<std::wstring, std::wstring_view>;
using WideTransparentEqual = agt_native::TransparentEqual<std::wstring_view>;

agt_native::ClockCache<std::wstring, std::wstring_view, std::wstring> g_cache(kMaxCacheEntries);
std::deque<std::wstring>                                              g_pendingQueue;
std::unordered_set<std::wstring, WideTransparentHash, WideTransparentEqual> g_inFlightSet;
agt_native::BoundedCooldownLru<std::wstring, std::wstring_view>       g_cooldowns(kMaxPendingQueue, kMaxCooldownDelayMs);

bool hasShiftJisLeadTrailPair(const char *s, size_t len) noexcept
{
    for (size_t i = 0; i + 1 < len; ++i) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
        const bool isLead = (b0 >= 0x81 && b0 <= 0x9F) || (b0 >= 0xE0 && b0 <= 0xFC);
        const bool isTrail = (b1 >= 0x40 && b1 <= 0x7E) || (b1 >= 0x80 && b1 <= 0xFC);
        if (isLead && isTrail) return true;
    }
    return false;
}

bool shouldTranslateWide(const wchar_t *ws, size_t len) noexcept
{
    if (!ws || len == 0 || len > kMaxTextChars) return false;
    size_t visibleCodepoints = 0;
    bool hasLetterOrNonAscii = false;
    for (size_t i = 0; i < len; ++i) {
        uint32_t cp = static_cast<uint32_t>(ws[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < len) {
            const uint32_t low = static_cast<uint32_t>(ws[i + 1]);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                ++i;
            }
        }
        if (cp <= 0x20 || cp == 0x7F || cp == 0x3000) continue;
        ++visibleCodepoints;
        if (cp >= 0x80 || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) {
            hasLetterOrNonAscii = true;
        }
    }
    return hasLetterOrNonAscii && visibleCodepoints >= 2;
}

} // namespace

void clearCooldowns() noexcept
{
    if (!g_queueLockInit) return;
    EnterCriticalSection(&g_queueLock);
    g_cooldowns.clear();
    LeaveCriticalSection(&g_queueLock);
}

std::wstring decodeAnsiToWide(const char *src, int len)
{
    if (!src || len <= 0) return {};
    const size_t ulen = static_cast<size_t>(len);

    if (GetACP() == CP_UTF8 && agt_native::isValidUtf8(src, ulen)) {
        const int wlen = MultiByteToWideChar(CP_UTF8, 0, src, len, nullptr, 0);
        if (wlen > 0) {
            std::wstring out(static_cast<size_t>(wlen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, src, len, &out[0], wlen);
            return out;
        }
    }

    if (hasShiftJisLeadTrailPair(src, ulen)) {
        const int wlen = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, src, len, nullptr, 0);
        if (wlen > 0) {
            std::wstring out(static_cast<size_t>(wlen), L'\0');
            MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, src, len, &out[0], wlen);
            return out;
        }
    }

    const int wlen = MultiByteToWideChar(CP_ACP, 0, src, len, nullptr, 0);
    if (wlen <= 0) return {};
    std::wstring out(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_ACP, 0, src, len, &out[0], wlen);
    return out;
}

DWORD WINAPI httpBatchWorkerThread(LPVOID)
{
    g_httpThreadId = GetCurrentThreadId();
    agt_native::PersistentWinHttpClient httpClient(kWinHttpReceiveTimeoutMs);
    uint32_t lastPort = 0;

    while (g_unloading.load(std::memory_order_acquire) == 0) {
        WaitForSingleObject(g_queueEvent, 100);
        if (g_unloading.load(std::memory_order_acquire) != 0) break;

        bool hasWork = false;
        EnterCriticalSection(&g_queueLock);
        hasWork = !g_pendingQueue.empty();
        LeaveCriticalSection(&g_queueLock);
        if (!hasWork) continue;

        if (currentSyncWaitMs() == 0) {
            Sleep(10);
            if (g_unloading.load(std::memory_order_acquire) != 0) break;
        }

        while (g_unloading.load(std::memory_order_acquire) == 0) {
            std::vector<std::wstring> batchWide;
            EnterCriticalSection(&g_queueLock);
            while (!g_pendingQueue.empty() && batchWide.size() < kMaxBatchSize) {
                batchWide.push_back(std::move(g_pendingQueue.front()));
                g_pendingQueue.pop_front();
            }
            LeaveCriticalSection(&g_queueLock);
            if (batchWide.empty()) break;

            uint32_t port = 0;
            bool enabled = false;
            std::string sessionId;
            std::string token;
            NativeTextSharedState *s = g_shared.load(std::memory_order_acquire);
            if (s && s->magic == kNativeTextMagic && s->version == kNativeTextVersion) {
                port = s->serverPort;
                enabled = (InterlockedCompareExchange(&s->enabledFlag, 0, 0) != 0)
                       && (InterlockedCompareExchange(&s->unloadFlag, 0, 0) == 0);
                sessionId.assign(s->sessionId, strnlen(s->sessionId, sizeof(s->sessionId)));
                token.assign(s->translationToken, strnlen(s->translationToken, sizeof(s->translationToken)));
            }

            if (port != 0 && lastPort != 0 && port != lastPort) {
                clearCooldowns();
            }
            if (port != 0) lastPort = port;

            bool batchSucceeded = false;
            std::vector<uint8_t> itemSucceeded(batchWide.size(), 0);
            if (enabled && port > 0) {
                std::vector<std::string> batchUtf8;
                batchUtf8.reserve(batchWide.size());
                for (const auto &w : batchWide) {
                    batchUtf8.push_back(agt_native::wideToUtf8(w.data(), w.size()));
                }

                std::vector<std::string> translatedUtf8;
                if (agt_native::postBatchViaWinHttp(httpClient,
                                                    L"anonGameTools-ntext/1.0",
                                                    port,
                                                    sessionId,
                                                    token,
                                                    batchUtf8,
                                                    translatedUtf8,
                                                    g_unloading,
                                                    kMaxResponseBytes)) {
                    batchSucceeded = true;
                    std::vector<std::wstring> translatedWide(batchWide.size());
                    for (size_t i = 0; i < batchWide.size(); ++i) {
                        if (!translatedUtf8[i].empty()) {
                            translatedWide[i] = agt_native::utf8ToWide(translatedUtf8[i]);
                            if (!translatedWide[i].empty()) itemSucceeded[i] = 1;
                        }
                    }

                    LONG added = 0;
                    AcquireSRWLockExclusive(&g_cacheLock);
                    for (size_t i = 0; i < batchWide.size(); ++i) {
                        if (itemSucceeded[i]) {
                            g_cache.upsertExclusive(batchWide[i], std::move(translatedWide[i]));
                            ++added;
                        }
                    }
                    ReleaseSRWLockExclusive(&g_cacheLock);

                    if (added > 0) {
                        if (NativeTextSharedState *sh = g_shared.load(std::memory_order_acquire)) {
                            InterlockedExchangeAdd(&sh->translatedCount, added);
                        }
                    }
                }
            }

            const ULONGLONG nowMs = agt_native::monotonicNowMs();
            EnterCriticalSection(&g_queueLock);
            for (size_t i = 0; i < batchWide.size(); ++i) {
                g_inFlightSet.erase(batchWide[i]);
                if (batchSucceeded && itemSucceeded[i]) {
                    g_cooldowns.erase(batchWide[i]);
                } else if (enabled && port > 0 && g_unloading.load(std::memory_order_acquire) == 0) {
                    g_cooldowns.recordFailure(batchWide[i], nowMs);
                }
            }
            LeaveCriticalSection(&g_queueLock);

            AcquireSRWLockExclusive(&g_cacheLock);
            ++g_batchDoneEpoch;
            ReleaseSRWLockExclusive(&g_cacheLock);
            WakeAllConditionVariable(&g_cacheCv);
        }
    }
    return 0;
}

bool translateWideInPlace(const wchar_t *ws, size_t len, std::wstring &outTranslated)
{
    if (!isTranslationEnabled()) return false;
    if (!shouldTranslateWide(ws, len)) return false;

    const std::wstring_view keyView(ws, len);

    // 1. O(1) concurrent Clock-LRU cache lookup under shared SRWLOCK (ZERO exclusive lock contention on read hit!)
    AcquireSRWLockShared(&g_cacheLock);
    const bool hit = g_cache.lookupShared(keyView, outTranslated);
    ReleaseSRWLockShared(&g_cacheLock);

    if (hit) {
        if (NativeTextSharedState *s = g_shared.load(std::memory_order_acquire)) {
            InterlockedIncrement(&s->cacheHits);
        }
        return true;
    }

    // 2. Cache miss: check bounded exponential cooldown, deduplicate and enqueue
    bool enqueuedOrInFlight = false;
    if (g_queueLockInit && g_queueEvent) {
        const ULONGLONG nowMs = agt_native::monotonicNowMs();
        EnterCriticalSection(&g_queueLock);
        if (g_inFlightSet.find(keyView) != g_inFlightSet.end()) {
            enqueuedOrInFlight = true;
        } else if (g_pendingQueue.size() < kMaxPendingQueue && !g_cooldowns.isCoolingDown(keyView, nowMs)) {
            std::wstring keyW(keyView);
            g_inFlightSet.insert(keyW);
            g_pendingQueue.push_back(std::move(keyW));
            SetEvent(g_queueEvent);
            enqueuedOrInFlight = true;
        }
        LeaveCriticalSection(&g_queueLock);
    }

    if (!enqueuedOrInFlight) return false;

    // 3. Optional bounded in-place sync-wait (never runs on internal threads; never nests locks)
    const uint32_t waitMs = currentSyncWaitMs();
    const DWORD curTid = GetCurrentThreadId();
    if (waitMs == 0 || curTid == g_httpThreadId || curTid == g_initThreadId) {
        return false;
    }

    const ULONGLONG deadline = agt_native::monotonicNowMs() + waitMs;
    while (g_unloading.load(std::memory_order_acquire) == 0 && isTranslationEnabled()) {
        AcquireSRWLockShared(&g_cacheLock);
        if (g_cache.lookupShared(keyView, outTranslated)) {
            ReleaseSRWLockShared(&g_cacheLock);
            if (NativeTextSharedState *s = g_shared.load(std::memory_order_acquire)) {
                InterlockedIncrement(&s->cacheHits);
            }
            return true;
        }
        const uint64_t observedEpoch = g_batchDoneEpoch;
        ReleaseSRWLockShared(&g_cacheLock);

        bool stillInFlight = false;
        if (g_queueLockInit) {
            EnterCriticalSection(&g_queueLock);
            stillInFlight = (g_inFlightSet.find(keyView) != g_inFlightSet.end());
            LeaveCriticalSection(&g_queueLock);
        }

        if (!stillInFlight) {
            AcquireSRWLockShared(&g_cacheLock);
            const bool finalHit = g_cache.lookupShared(keyView, outTranslated);
            ReleaseSRWLockShared(&g_cacheLock);
            if (finalHit) {
                if (NativeTextSharedState *s = g_shared.load(std::memory_order_acquire)) {
                    InterlockedIncrement(&s->cacheHits);
                }
                return true;
            }
            break;
        }

        AcquireSRWLockShared(&g_cacheLock);
        if (g_cache.lookupShared(keyView, outTranslated)) {
            ReleaseSRWLockShared(&g_cacheLock);
            if (NativeTextSharedState *s = g_shared.load(std::memory_order_acquire)) {
                InterlockedIncrement(&s->cacheHits);
            }
            return true;
        }
        if (g_batchDoneEpoch != observedEpoch) {
            ReleaseSRWLockShared(&g_cacheLock);
            continue;
        }
        const ULONGLONG now = agt_native::monotonicNowMs();
        if (now >= deadline || g_unloading.load(std::memory_order_acquire) != 0) {
            ReleaseSRWLockShared(&g_cacheLock);
            break;
        }
        const DWORD remain = static_cast<DWORD>(deadline - now);
        SleepConditionVariableSRW(&g_cacheCv, &g_cacheLock, remain, CONDITION_VARIABLE_LOCKMODE_SHARED);
        ReleaseSRWLockShared(&g_cacheLock);
    }

    return false;
}

} // namespace ntext_detail
