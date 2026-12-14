// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Shared lightweight Win32/C++17 header-only utilities for native injected DLLs
// (native_text_bridge_x64/x86 and rgss_bridge_x86):
//   - Async persistent Keep-Alive WinHTTP /batch client (30s receive timeout, ~50ms unload abort)
//   - Minimal UTF-8 JSON /batch encoder & parser (zero external JSON dependency)
//   - O(1) shared-read ClockCache & O(1) BoundedCooldownLru (exponential 2s..60s + jitter)
// Strict DllMain Loader-Lock safety: ZERO global objects with dynamic constructors/destructors.

#pragma once

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef AGT_NATIVE_NO_WINHTTP_IMPL
#include <winhttp.h>
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <list>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace agt_native {

inline constexpr DWORD  kDefaultWinHttpReceiveTimeoutMs = 30000;
inline constexpr size_t kDefaultMaxResponseBytes        = 4 * 1024 * 1024;
inline constexpr ULONGLONG kDefaultMaxCooldownMs        = 60000ULL;

template <typename KeyT, typename ViewT>
struct TransparentHash {
    using is_transparent = void;
    size_t operator()(ViewT sv) const noexcept
    {
        return std::hash<ViewT>{}(sv);
    }
    size_t operator()(const KeyT &s) const noexcept
    {
        return std::hash<ViewT>{}(ViewT(s));
    }
};

template <typename ViewT>
struct TransparentEqual {
    using is_transparent = void;
    bool operator()(ViewT a, ViewT b) const noexcept
    {
        return a == b;
    }
};

inline ULONGLONG monotonicNowMs() noexcept
{
    ULONGLONG ticks100ns = 0;
    if (QueryUnbiasedInterruptTime(&ticks100ns)) {
        return ticks100ns / 10000ULL;
    }
    return GetTickCount64();
}

inline bool isValidUtf8(const char *s, size_t len) noexcept
{
    size_t i = 0;
    while (i < len) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        size_t need = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) {
            need = 1;
            cp = c & 0x1F;
            if (cp < 2) return false;
        } else if ((c & 0xF0) == 0xE0) {
            need = 2;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            need = 3;
            cp = c & 0x07;
            if (cp > 4) return false;
        } else {
            return false;
        }
        if (i + need >= len) return false;
        for (size_t j = 1; j <= need; ++j) {
            const unsigned char b = static_cast<unsigned char>(s[i + j]);
            if ((b & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b & 0x3F);
        }
        if (need == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return false;
        if (need == 3 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        i += need + 1;
    }
    return true;
}

inline std::wstring utf8ToWide(const std::string &s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

inline std::string wideToUtf8(const wchar_t *ws, size_t len)
{
    if (!ws || len == 0) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string u8(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), &u8[0], n, nullptr, nullptr);
    return u8;
}

inline void appendJsonString(std::string &out, const std::string &s)
{
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"':  out.append("\\\""); break;
        case '\\': out.append("\\\\"); break;
        case '\b': out.append("\\b"); break;
        case '\f': out.append("\\f"); break;
        case '\n': out.append("\\n"); break;
        case '\r': out.append("\\r"); break;
        case '\t': out.append("\\t"); break;
        default:
            if (c < 0x20) {
                char hex[8];
                std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned int>(c));
                out.append(hex);
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

inline std::string buildBatchJson(const std::vector<std::string> &texts)
{
    std::string body = "{\"texts\":[";
    for (size_t i = 0; i < texts.size(); ++i) {
        if (i > 0) body.push_back(',');
        appendJsonString(body, texts[i]);
    }
    body.append("]}");
    return body;
}

inline void appendUtf8Codepoint(std::string &out, uint32_t cp)
{
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

inline bool parseHex4(const std::string &s, size_t pos, uint32_t &out) noexcept
{
    if (pos + 4 > s.size()) return false;
    uint32_t v = 0;
    for (size_t i = 0; i < 4; ++i) {
        const char c = s[pos + i];
        uint32_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(c - 'A' + 10);
        else return false;
        v = (v << 4) | d;
    }
    out = v;
    return true;
}

inline bool parseJsonString(const std::string &s, size_t &pos, std::string &out)
{
    if (pos >= s.size() || s[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < s.size()) {
        const char c = s[pos++];
        if (c == '"') return true;
        if (c == '\\') {
            if (pos >= s.size()) return false;
            const char e = s[pos++];
            switch (e) {
            case '"':  out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/':  out.push_back('/'); break;
            case 'b':  out.push_back('\b'); break;
            case 'f':  out.push_back('\f'); break;
            case 'n':  out.push_back('\n'); break;
            case 'r':  out.push_back('\r'); break;
            case 't':  out.push_back('\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (!parseHex4(s, pos, cp)) return false;
                pos += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (pos + 6 <= s.size() && s[pos] == '\\' && s[pos + 1] == 'u') {
                        uint32_t low = 0;
                        if (parseHex4(s, pos + 2, low) && low >= 0xDC00 && low <= 0xDFFF) {
                            pos += 6;
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        }
                    }
                }
                appendUtf8Codepoint(out, cp);
                break;
            }
            default:
                return false;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

inline void skipWs(const std::string &s, size_t &pos) noexcept
{
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
        ++pos;
    }
}

inline bool parseTranslationsJson(const std::string &body, std::vector<std::string> &out)
{
    out.clear();
    size_t pos = 0;
    skipWs(body, pos);
    if (pos >= body.size() || body[pos] != '{') return false;
    ++pos;

    while (pos < body.size()) {
        skipWs(body, pos);
        if (pos >= body.size() || body[pos] == '}') return false;
        if (body[pos] == ',') { ++pos; continue; }

        std::string key;
        if (!parseJsonString(body, pos, key)) return false;
        skipWs(body, pos);
        if (pos >= body.size() || body[pos] != ':') return false;
        ++pos;
        skipWs(body, pos);

        if (key == "translations") {
            if (pos >= body.size() || body[pos] != '[') return false;
            ++pos;
            skipWs(body, pos);
            if (pos < body.size() && body[pos] == ']') return true;
            while (pos < body.size()) {
                skipWs(body, pos);
                std::string elem;
                if (!parseJsonString(body, pos, elem)) return false;
                out.push_back(std::move(elem));
                skipWs(body, pos);
                if (pos >= body.size()) return false;
                if (body[pos] == ']') return true;
                if (body[pos] == ',') { ++pos; continue; }
                return false;
            }
            return false;
        }

        int depth = 0;
        while (pos < body.size()) {
            const char c = body[pos];
            if (c == '"') {
                std::string dummy;
                if (!parseJsonString(body, pos, dummy)) return false;
                continue;
            }
            if (c == '{' || c == '[') { ++depth; ++pos; continue; }
            if (c == '}' || c == ']') {
                if (depth == 0) break;
                --depth;
                ++pos;
                continue;
            }
            if (c == ',' && depth == 0) break;
            ++pos;
        }
    }
    return false;
}

// Amortized O(1) Clock-LRU cache supporting concurrent read hits under external AcquireSRWLockShared.
template <typename KeyT, typename ViewT, typename ValT>
class ClockCache {
public:
    struct Slot {
        KeyT                 key;
        ValT                 value;
        std::atomic<uint8_t> refBit{1};

        Slot(KeyT k, ValT v) noexcept
            : key(std::move(k))
            , value(std::move(v))
            , refBit(1)
        {}
    };

    explicit ClockCache(size_t maxEntries = 65536) noexcept
        : m_maxEntries(maxEntries > 0 ? maxEntries : 1)
    {}

    template <typename Fn>
    bool lookupSharedWith(ViewT keyView, Fn &&onHit, uint64_t *opsOut = nullptr) noexcept
    {
        if (opsOut) ++(*opsOut);
        const auto it = m_index.find(keyView);
        if (it == m_index.end()) {
            return false;
        }
        Slot &slot = m_slots[it->second];
        slot.refBit.store(1, std::memory_order_relaxed);
        onHit(slot.value);
        return true;
    }

    bool lookupShared(ViewT keyView, ValT &outVal, uint64_t *opsOut = nullptr)
    {
        return lookupSharedWith(keyView, [&outVal](const ValT &v) { outVal = v; }, opsOut);
    }

    void upsertExclusive(const KeyT &key, ValT val, uint64_t *opsOut = nullptr)
    {
        if (opsOut) ++(*opsOut);
        auto it = m_index.find(ViewT(key));
        if (it != m_index.end()) {
            Slot &slot = m_slots[it->second];
            slot.value = std::move(val);
            slot.refBit.store(1, std::memory_order_relaxed);
            if (opsOut) ++(*opsOut);
            return;
        }
        if (m_slots.size() < m_maxEntries) {
            const size_t idx = m_slots.size();
            m_slots.emplace_back(key, std::move(val));
            m_index.emplace(ViewT(m_slots[idx].key), idx);
            if (opsOut) *opsOut += 2;
            return;
        }
        for (;;) {
            if (opsOut) ++(*opsOut);
            Slot &slot = m_slots[m_hand];
            if (slot.refBit.load(std::memory_order_relaxed) == 0) {
                m_index.erase(ViewT(slot.key));
                slot.key = key;
                slot.value = std::move(val);
                slot.refBit.store(1, std::memory_order_relaxed);
                m_index.emplace(ViewT(slot.key), m_hand);
                m_hand = (m_hand + 1) % m_maxEntries;
                if (opsOut) *opsOut += 2;
                return;
            }
            slot.refBit.store(0, std::memory_order_relaxed);
            m_hand = (m_hand + 1) % m_maxEntries;
        }
    }

    size_t size() const noexcept { return m_slots.size(); }

private:
    size_t m_maxEntries = 65536;
    // Declare m_slots BEFORE m_index so views inside m_index are destroyed first.
    std::deque<Slot>                                                                                  m_slots;
    std::unordered_map<ViewT, size_t, TransparentHash<KeyT, ViewT>, TransparentEqual<ViewT>>          m_index;
    size_t                                                                                            m_hand = 0;
};

// Bounded O(1) LRU exponential backoff cooldown (2s -> 4s -> 8s -> 16s -> 32s -> maxDelayMs + jitter).
// Never permanently blacklists any key; cleared on success or translation toggle ON.
template <typename KeyT, typename ViewT>
class BoundedCooldownLru {
public:
    explicit BoundedCooldownLru(size_t maxEntries = 2048, ULONGLONG maxDelayMs = kDefaultMaxCooldownMs) noexcept
        : m_maxEntries(maxEntries > 0 ? maxEntries : 1)
        , m_maxDelayMs(maxDelayMs > 0 ? maxDelayMs : kDefaultMaxCooldownMs)
    {}

    ULONGLONG computeBackoffMs(uint8_t failCount, size_t textLen, ULONGLONG nowMs) const noexcept
    {
        const uint8_t shift = (failCount > 1)
            ? static_cast<uint8_t>((failCount - 1) < 5 ? (failCount - 1) : 5)
            : 0;
        ULONGLONG delay = 2000ULL << shift;
        if (delay > m_maxDelayMs) delay = m_maxDelayMs;
        const ULONGLONG jitterCap = delay / 4ULL + 1ULL;
        const ULONGLONG jitter = (nowMs ^ (static_cast<ULONGLONG>(textLen) * 2654435761ULL)) % jitterCap;
        return delay + jitter;
    }

    bool isCoolingDown(ViewT keyView, ULONGLONG nowMs, uint64_t *opsOut = nullptr) const noexcept
    {
        if (opsOut) ++(*opsOut);
        const auto it = m_index.find(keyView);
        return it != m_index.end() && nowMs < it->second->retryUntilMs;
    }

    void recordFailure(const KeyT &key, ULONGLONG nowMs, uint64_t *opsOut = nullptr)
    {
        if (opsOut) ++(*opsOut);
        auto it = m_index.find(ViewT(key));
        if (it != m_index.end()) {
            if (it->second->failCount < 6) ++it->second->failCount;
            it->second->retryUntilMs = nowMs + computeBackoffMs(it->second->failCount, key.size(), nowMs);
            if (it->second != m_lru.begin()) {
                m_lru.splice(m_lru.begin(), m_lru, it->second);
                if (opsOut) ++(*opsOut);
            }
            return;
        }
        while (m_lru.size() >= m_maxEntries && !m_lru.empty()) {
            m_index.erase(ViewT(m_lru.back().key));
            m_lru.pop_back();
            if (opsOut) *opsOut += 2;
        }
        m_lru.push_front(Node{key, 1, nowMs + computeBackoffMs(1, key.size(), nowMs)});
        m_index.emplace(ViewT(m_lru.front().key), m_lru.begin());
        if (opsOut) *opsOut += 2;
    }

    void erase(ViewT keyView)
    {
        auto it = m_index.find(keyView);
        if (it != m_index.end()) {
            auto nodeIt = it->second;
            m_index.erase(it);
            m_lru.erase(nodeIt);
        }
    }

    void clear() noexcept
    {
        m_index.clear();
        m_lru.clear();
    }

    size_t size() const noexcept { return m_lru.size(); }

private:
    struct Node {
        KeyT      key;
        uint8_t   failCount = 0;
        ULONGLONG retryUntilMs = 0;
    };

    size_t    m_maxEntries = 2048;
    ULONGLONG m_maxDelayMs = kDefaultMaxCooldownMs;
    // Declare m_lru BEFORE m_index so ViewT keys inside m_index are destroyed before Node::key.
    std::list<Node>                                                                                           m_lru;
    std::unordered_map<ViewT, typename std::list<Node>::iterator, TransparentHash<KeyT, ViewT>, TransparentEqual<ViewT>> m_index;
};

#ifndef AGT_NATIVE_NO_WINHTTP_IMPL

struct WinHttpHandle {
    HINTERNET h = nullptr;
    explicit WinHttpHandle(HINTERNET handle = nullptr) noexcept : h(handle) {}
    ~WinHttpHandle()
    {
        if (h) WinHttpCloseHandle(h);
    }
    void reset(HINTERNET next = nullptr) noexcept
    {
        if (h) WinHttpCloseHandle(h);
        h = next;
    }
    WinHttpHandle(const WinHttpHandle &) = delete;
    WinHttpHandle &operator=(const WinHttpHandle &) = delete;
};

struct AsyncWinHttpCtx {
    std::atomic<long> refCount{1};
    HANDLE            stepEvent   = nullptr;
    HANDLE            closedEvent = nullptr;
    std::atomic<bool> done{false};
    std::atomic<bool> failed{false};
    std::atomic<bool> callbackInstalled{false};
    DWORD             asyncError  = 0;
    DWORD             availBytes  = 0;
    DWORD             readBytes   = 0;
    std::string       reqBody;
    std::vector<char> readChunk;

    AsyncWinHttpCtx() noexcept
        : stepEvent(CreateEventW(nullptr, FALSE, FALSE, nullptr))
        , closedEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr))
    {}

    ~AsyncWinHttpCtx()
    {
        if (stepEvent) CloseHandle(stepEvent);
        if (closedEvent) CloseHandle(closedEvent);
    }

    void addRef() noexcept { refCount.fetch_add(1, std::memory_order_relaxed); }

    void release() noexcept
    {
        if (refCount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
        }
    }

    AsyncWinHttpCtx(const AsyncWinHttpCtx &) = delete;
    AsyncWinHttpCtx &operator=(const AsyncWinHttpCtx &) = delete;
};

struct ScopedAsyncWinHttpRequest {
    AsyncWinHttpCtx *ctx = nullptr;
    HINTERNET        h   = nullptr;

    ScopedAsyncWinHttpRequest(AsyncWinHttpCtx *c, HINTERNET handle) noexcept : ctx(c), h(handle) {}

    void close() noexcept
    {
        if (h) {
            HINTERNET toClose = h;
            h = nullptr;
            WinHttpCloseHandle(toClose);
            if (ctx && ctx->callbackInstalled.load(std::memory_order_acquire) && ctx->closedEvent) {
                WaitForSingleObject(ctx->closedEvent, 5000);
            }
        }
    }

    ~ScopedAsyncWinHttpRequest()
    {
        close();
        if (ctx) {
            ctx->release();
            ctx = nullptr;
        }
    }

    ScopedAsyncWinHttpRequest(const ScopedAsyncWinHttpRequest &) = delete;
    ScopedAsyncWinHttpRequest &operator=(const ScopedAsyncWinHttpRequest &) = delete;
};

struct PersistentWinHttpClient {
    WinHttpHandle session;
    WinHttpHandle connect;
    uint32_t      connectedPort = 0;
    DWORD         receiveTimeoutMs = kDefaultWinHttpReceiveTimeoutMs;

    explicit PersistentWinHttpClient(DWORD recvTimeoutMs = kDefaultWinHttpReceiveTimeoutMs) noexcept
        : receiveTimeoutMs(recvTimeoutMs > 0 ? recvTimeoutMs : kDefaultWinHttpReceiveTimeoutMs)
    {}

    void resetConnection() noexcept
    {
        connect.reset();
        connectedPort = 0;
    }

    bool ensureConnected(uint32_t port, const wchar_t *userAgent) noexcept
    {
        if (!session.h) {
            session.reset(WinHttpOpen(userAgent ? userAgent : L"anonGameTools-native/1.0",
                                      WINHTTP_ACCESS_TYPE_NO_PROXY,
                                      WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS,
                                      WINHTTP_FLAG_ASYNC));
            if (!session.h) return false;
            WinHttpSetTimeouts(session.h, 500, 1000, 5000, receiveTimeoutMs);
        }
        if (connect.h && connectedPort == port) {
            return true;
        }
        resetConnection();
        connect.reset(WinHttpConnect(session.h, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0));
        if (!connect.h) return false;
        connectedPort = port;
        return true;
    }
};

inline void CALLBACK winHttpBatchCallback(HINTERNET,
                                          DWORD_PTR dwContext,
                                          DWORD dwInternetStatus,
                                          LPVOID lpvStatusInformation,
                                          DWORD dwStatusInformationLength)
{
    auto *ctx = reinterpret_cast<AsyncWinHttpCtx *>(dwContext);
    if (!ctx) return;

    switch (dwInternetStatus) {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
        ctx->done.store(true, std::memory_order_release);
        if (ctx->stepEvent) SetEvent(ctx->stepEvent);
        break;
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
        if (lpvStatusInformation && dwStatusInformationLength >= sizeof(DWORD)) {
            ctx->availBytes = *reinterpret_cast<const DWORD *>(lpvStatusInformation);
        } else {
            ctx->availBytes = 0;
        }
        ctx->done.store(true, std::memory_order_release);
        if (ctx->stepEvent) SetEvent(ctx->stepEvent);
        break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        ctx->readBytes = dwStatusInformationLength;
        ctx->done.store(true, std::memory_order_release);
        if (ctx->stepEvent) SetEvent(ctx->stepEvent);
        break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        if (lpvStatusInformation && dwStatusInformationLength >= sizeof(WINHTTP_ASYNC_RESULT)) {
            ctx->asyncError = reinterpret_cast<const WINHTTP_ASYNC_RESULT *>(lpvStatusInformation)->dwError;
        } else {
            ctx->asyncError = ERROR_WINHTTP_OPERATION_CANCELLED;
        }
        ctx->failed.store(true, std::memory_order_release);
        ctx->done.store(true, std::memory_order_release);
        if (ctx->stepEvent) SetEvent(ctx->stepEvent);
        break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
        if (ctx->closedEvent) SetEvent(ctx->closedEvent);
        ctx->release();
        break;
    default:
        break;
    }
}

inline bool waitAsyncWinHttpStep(AsyncWinHttpCtx &ctx,
                                 DWORD maxWaitMs,
                                 const std::atomic<LONG> &unloadingFlag) noexcept
{
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(maxWaitMs);
    for (;;) {
        if (unloadingFlag.load(std::memory_order_acquire) != 0) return false;
        if (ctx.done.load(std::memory_order_acquire)) {
            return !ctx.failed.load(std::memory_order_acquire);
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            ctx.asyncError = ERROR_WINHTTP_TIMEOUT;
            return false;
        }
        const ULONGLONG remain = deadline - now;
        const DWORD slice = static_cast<DWORD>(remain < 50ULL ? remain : 50ULL);
        WaitForSingleObject(ctx.stepEvent, slice);
    }
}

inline bool postBatchViaWinHttp(PersistentWinHttpClient &httpClient,
                                const wchar_t *userAgent,
                                uint32_t port,
                                const std::string &sessionId,
                                const std::string &token,
                                const std::vector<std::string> &batch,
                                std::vector<std::string> &translationsOut,
                                const std::atomic<LONG> &unloadingFlag,
                                size_t maxResponseBytes = kDefaultMaxResponseBytes)
{
    if (port == 0 || port > 65535 || batch.empty()) return false;
    if (unloadingFlag.load(std::memory_order_acquire) != 0) return false;

    const std::string reqBody = buildBatchJson(batch);
    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    if (!sessionId.empty()) {
        headers += L"X-UnityTools-Translation-Session: " + utf8ToWide(sessionId) + L"\r\n";
    }
    if (!token.empty()) {
        headers += L"X-UnityTools-Translation-Token: " + utf8ToWide(token) + L"\r\n";
    }

    const DWORD stepWaitMs = httpClient.receiveTimeoutMs + 2000;

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (unloadingFlag.load(std::memory_order_acquire) != 0) return false;
        if (!httpClient.ensureConnected(port, userAgent)) return false;

        auto *ctx = new (std::nothrow) AsyncWinHttpCtx();
        if (!ctx || !ctx->stepEvent || !ctx->closedEvent) {
            if (ctx) ctx->release();
            return false;
        }
        ctx->reqBody = reqBody;

        ScopedAsyncWinHttpRequest req(
            ctx,
            WinHttpOpenRequest(httpClient.connect.h,
                               L"POST",
                               L"/batch",
                               nullptr,
                               WINHTTP_NO_REFERER,
                               WINHTTP_DEFAULT_ACCEPT_TYPES,
                               0));
        if (!req.h) {
            req.close();
            httpClient.resetConnection();
            continue;
        }

        DWORD_PTR ctxPtr = reinterpret_cast<DWORD_PTR>(ctx);
        WinHttpSetOption(req.h, WINHTTP_OPTION_CONTEXT_VALUE, &ctxPtr, sizeof(ctxPtr));
        ctx->addRef(); // callback ref; released in WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING
        if (WinHttpSetStatusCallback(req.h,
                                     &winHttpBatchCallback,
                                     WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                                     0)
            == WINHTTP_INVALID_STATUS_CALLBACK) {
            ctx->release();
            req.close();
            httpClient.resetConnection();
            return false;
        }
        ctx->callbackInstalled.store(true, std::memory_order_release);

        if (unloadingFlag.load(std::memory_order_acquire) != 0) {
            req.close();
            httpClient.resetConnection();
            return false;
        }

        ctx->done.store(false, std::memory_order_release);
        ctx->failed.store(false, std::memory_order_release);
        ctx->asyncError = 0;
        ResetEvent(ctx->stepEvent);
        if (!WinHttpSendRequest(req.h,
                                headers.c_str(),
                                static_cast<DWORD>(headers.size()),
                                const_cast<char *>(ctx->reqBody.data()),
                                static_cast<DWORD>(ctx->reqBody.size()),
                                static_cast<DWORD>(ctx->reqBody.size()),
                                ctxPtr)
            || !waitAsyncWinHttpStep(*ctx, 10000, unloadingFlag)) {
            const DWORD errCode = ctx->asyncError;
            req.close();
            httpClient.resetConnection();
            if (unloadingFlag.load(std::memory_order_acquire) != 0 || errCode == ERROR_WINHTTP_TIMEOUT) {
                return false;
            }
            continue;
        }

        ctx->done.store(false, std::memory_order_release);
        ctx->failed.store(false, std::memory_order_release);
        ctx->asyncError = 0;
        ResetEvent(ctx->stepEvent);
        if (!WinHttpReceiveResponse(req.h, nullptr)
            || !waitAsyncWinHttpStep(*ctx, stepWaitMs, unloadingFlag)) {
            const DWORD errCode = ctx->asyncError;
            req.close();
            httpClient.resetConnection();
            if (unloadingFlag.load(std::memory_order_acquire) != 0 || errCode == ERROR_WINHTTP_TIMEOUT) {
                return false;
            }
            continue;
        }

        if (unloadingFlag.load(std::memory_order_acquire) != 0) {
            req.close();
            httpClient.resetConnection();
            return false;
        }

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        if (!WinHttpQueryHeaders(req.h,
                                 WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX,
                                 &statusCode,
                                 &statusSize,
                                 WINHTTP_NO_HEADER_INDEX)
            || statusCode != 200) {
            req.close();
            return false;
        }

        std::string respBody;
        while (unloadingFlag.load(std::memory_order_acquire) == 0) {
            ctx->done.store(false, std::memory_order_release);
            ctx->failed.store(false, std::memory_order_release);
            ctx->availBytes = 0;
            ResetEvent(ctx->stepEvent);
            if (!WinHttpQueryDataAvailable(req.h, nullptr)
                || !waitAsyncWinHttpStep(*ctx, stepWaitMs, unloadingFlag)) {
                req.close();
                httpClient.resetConnection();
                return false;
            }
            const DWORD avail = ctx->availBytes;
            if (avail == 0) break;
            // Overflow-safe response size cap check (safe on 32-bit x86 and 64-bit x64).
            if (respBody.size() > maxResponseBytes
                || static_cast<size_t>(avail) > maxResponseBytes - respBody.size()) {
                req.close();
                httpClient.resetConnection();
                return false;
            }
            ctx->readChunk.resize(avail);
            ctx->done.store(false, std::memory_order_release);
            ctx->failed.store(false, std::memory_order_release);
            ctx->readBytes = 0;
            ResetEvent(ctx->stepEvent);
            if (!WinHttpReadData(req.h, ctx->readChunk.data(), avail, nullptr)
                || !waitAsyncWinHttpStep(*ctx, stepWaitMs, unloadingFlag)) {
                req.close();
                httpClient.resetConnection();
                return false;
            }
            const DWORD readNow = ctx->readBytes;
            if (readNow == 0) break;
            respBody.append(ctx->readChunk.data(), readNow);
        }

        if (unloadingFlag.load(std::memory_order_acquire) != 0) {
            req.close();
            httpClient.resetConnection();
            return false;
        }
        req.close();
        return !respBody.empty()
            && parseTranslationsJson(respBody, translationsOut)
            && translationsOut.size() == batch.size();
    }
    return false;
}

#endif // !AGT_NATIVE_NO_WINHTTP_IMPL

} // namespace agt_native
