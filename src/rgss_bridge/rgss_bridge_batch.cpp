// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Encoding normalization, JSON batch codec, persistent WinHTTP client, and O(1) LRU cache for rgss_bridge_x86.

#include "rgss_bridge_internal.h"

#include <winhttp.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <list>
#include <new>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rgss_detail {
namespace {

struct Utf8LruEntry {
    std::string value;
    std::list<std::string_view>::iterator lruIt;
};

// Declare g_cache BEFORE g_lruOrder so g_lruOrder (views into g_cache keys) is destroyed first.
std::unordered_map<std::string, Utf8LruEntry, TransparentStringHash, TransparentStringEqual> g_cache;
std::list<std::string_view>                                                                 g_lruOrder;

std::deque<std::string>                                                                   g_pendingQueue;
std::unordered_set<std::string, TransparentStringHash, TransparentStringEqual>            g_inFlightSet;
std::unordered_map<std::string, ULONGLONG, TransparentStringHash, TransparentStringEqual> g_retryAfterMs;

inline constexpr ULONGLONG kFailureRetryCooldownMs = 5000ULL;
inline constexpr DWORD     kWinHttpReceiveTimeoutMs = 30000;

bool isAsciiIgnorableOnly(const char *s, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 0x80) return false;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return false;
    }
    return true;
}

bool isValidUtf8(const char *s, size_t len)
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
            if (cp < 2) return false; // overlong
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

std::string normalizeToUtf8(const char *srcBytes, int srcLen)
{
    if (!srcBytes || srcLen <= 0) return {};
    const size_t len = static_cast<size_t>(srcLen);
    if (isValidUtf8(srcBytes, len)) {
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

void appendJsonString(std::string &out, const std::string &s)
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

std::string buildBatchJson(const std::vector<std::string> &texts)
{
    std::string body = "{\"texts\":[";
    for (size_t i = 0; i < texts.size(); ++i) {
        if (i > 0) body.push_back(',');
        appendJsonString(body, texts[i]);
    }
    body.append("]}");
    return body;
}

void appendUtf8Codepoint(std::string &out, uint32_t cp)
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

bool parseHex4(const std::string &s, size_t pos, uint32_t &out)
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

bool parseJsonString(const std::string &s, size_t &pos, std::string &out)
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

void skipWs(const std::string &s, size_t &pos)
{
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
        ++pos;
    }
}

bool parseTranslationsJson(const std::string &body, std::vector<std::string> &out)
{
    out.clear();
    size_t pos = 0;
    skipWs(body, pos);
    if (pos >= body.size() || body[pos] != '{') return false;
    ++pos;

    while (pos < body.size()) {
        skipWs(body, pos);
        if (pos >= body.size()) return false;
        if (body[pos] == '}') return false;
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
            if (pos < body.size() && body[pos] == ']') {
                return true;
            }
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

        // Skip unrelated JSON value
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

std::wstring utf8ToWide(const std::string &s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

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

struct PersistentWinHttpClient {
    WinHttpHandle session;
    WinHttpHandle connect;
    uint32_t      connectedPort = 0;

    void resetConnection() noexcept
    {
        connect.reset();
        connectedPort = 0;
    }

    bool ensureConnected(uint32_t port) noexcept
    {
        if (!session.h) {
            session.reset(WinHttpOpen(L"anonGameTools-rgss/1.0",
                                      WINHTTP_ACCESS_TYPE_NO_PROXY,
                                      WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS,
                                      WINHTTP_FLAG_ASYNC));
            if (!session.h) return false;
            WinHttpSetTimeouts(session.h, 500, 1000, 5000, kWinHttpReceiveTimeoutMs);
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

void CALLBACK winHttpBatchCallback(HINTERNET,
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

bool waitAsyncWinHttpStep(AsyncWinHttpCtx &ctx, DWORD maxWaitMs) noexcept
{
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(maxWaitMs);
    for (;;) {
        if (g_unloading.load(std::memory_order_acquire) != 0) return false;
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

// Persistent Keep-Alive async WinHTTP request strictly owned and closed on httpBatchWorkerThread,
// allowing prompt abort on DLL unload without shrinking the 30s receive timeout.
bool postBatchViaWinHttp(PersistentWinHttpClient &httpClient,
                         uint32_t port,
                         const std::string &sessionId,
                         const std::string &token,
                         const std::vector<std::string> &batch,
                         std::vector<std::string> &translationsOut)
{
    if (port == 0 || port > 65535 || batch.empty()) return false;
    if (g_unloading.load(std::memory_order_acquire) != 0) return false;

    const std::string reqBody = buildBatchJson(batch);
    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    if (!sessionId.empty()) {
        headers += L"X-UnityTools-Translation-Session: " + utf8ToWide(sessionId) + L"\r\n";
    }
    if (!token.empty()) {
        headers += L"X-UnityTools-Translation-Token: " + utf8ToWide(token) + L"\r\n";
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (g_unloading.load(std::memory_order_acquire) != 0) return false;
        if (!httpClient.ensureConnected(port)) return false;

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
        ctx->addRef(); // callback reference; released only in WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING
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

        if (g_unloading.load(std::memory_order_acquire) != 0) {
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
            || !waitAsyncWinHttpStep(*ctx, 10000)) {
            const DWORD errCode = ctx->asyncError;
            req.close();
            httpClient.resetConnection();
            if (g_unloading.load(std::memory_order_acquire) != 0 || errCode == ERROR_WINHTTP_TIMEOUT) {
                return false;
            }
            continue;
        }

        ctx->done.store(false, std::memory_order_release);
        ctx->failed.store(false, std::memory_order_release);
        ctx->asyncError = 0;
        ResetEvent(ctx->stepEvent);
        if (!WinHttpReceiveResponse(req.h, nullptr)
            || !waitAsyncWinHttpStep(*ctx, kWinHttpReceiveTimeoutMs + 2000)) {
            const DWORD errCode = ctx->asyncError;
            req.close();
            httpClient.resetConnection();
            if (g_unloading.load(std::memory_order_acquire) != 0 || errCode == ERROR_WINHTTP_TIMEOUT) {
                return false;
            }
            continue;
        }

        if (g_unloading.load(std::memory_order_acquire) != 0) {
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
        while (g_unloading.load(std::memory_order_acquire) == 0) {
            ctx->done.store(false, std::memory_order_release);
            ctx->failed.store(false, std::memory_order_release);
            ctx->availBytes = 0;
            ResetEvent(ctx->stepEvent);
            if (!WinHttpQueryDataAvailable(req.h, nullptr)
                || !waitAsyncWinHttpStep(*ctx, kWinHttpReceiveTimeoutMs + 2000)) {
                req.close();
                httpClient.resetConnection();
                return false;
            }
            const DWORD avail = ctx->availBytes;
            if (avail == 0) break;
            if (respBody.size() + avail > kMaxResponseBytes) {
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
                || !waitAsyncWinHttpStep(*ctx, kWinHttpReceiveTimeoutMs + 2000)) {
                req.close();
                httpClient.resetConnection();
                return false;
            }
            const DWORD readNow = ctx->readBytes;
            if (readNow == 0) break;
            respBody.append(ctx->readChunk.data(), readNow);
        }

        if (g_unloading.load(std::memory_order_acquire) != 0) {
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

void upsertCacheLruLocked(const std::string &key, std::string val)
{
    auto it = g_cache.find(key);
    if (it != g_cache.end()) {
        it->second.value = std::move(val);
        if (it->second.lruIt != g_lruOrder.begin()) {
            g_lruOrder.splice(g_lruOrder.begin(), g_lruOrder, it->second.lruIt);
        }
        return;
    }

    while (g_cache.size() >= kMaxCacheEntries && !g_lruOrder.empty()) {
        const std::string_view oldest = g_lruOrder.back();
        auto oldIt = g_cache.find(oldest);
        g_lruOrder.pop_back();
        if (oldIt != g_cache.end()) {
            g_cache.erase(oldIt);
        }
    }

    auto [insIt, inserted] = g_cache.emplace(key, Utf8LruEntry{std::move(val), {}});
    if (inserted) {
        g_lruOrder.push_front(std::string_view(insIt->first));
        insIt->second.lruIt = g_lruOrder.begin();
    }
}

} // namespace

DWORD WINAPI httpBatchWorkerThread(LPVOID)
{
    g_httpThreadId = GetCurrentThreadId();
    // Persistent Keep-Alive WinHTTP session & connect owned solely by this worker thread (RAII-closed on exit).
    PersistentWinHttpClient httpClient;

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

            bool batchSucceeded = false;
            if (enabled && port > 0) {
                std::vector<std::string> translated;
                if (postBatchViaWinHttp(httpClient, port, sessionId, token, batch, translated)) {
                    batchSucceeded = true;
                    LONG added = 0;
                    AcquireSRWLockExclusive(&g_cacheLock);
                    for (size_t i = 0; i < batch.size(); ++i) {
                        if (!translated[i].empty()) {
                            upsertCacheLruLocked(batch[i], std::move(translated[i]));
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

            EnterCriticalSection(&g_queueLock);
            const ULONGLONG retryUntil = (!batchSucceeded && enabled && port > 0)
                ? (GetTickCount64() + kFailureRetryCooldownMs)
                : 0ULL;
            if (retryUntil != 0ULL && g_retryAfterMs.size() >= kMaxPendingQueue) {
                g_retryAfterMs.clear();
            }
            for (const auto &item : batch) {
                g_inFlightSet.erase(item);
                if (retryUntil != 0ULL) {
                    g_retryAfterMs[item] = retryUntil;
                } else if (batchSucceeded) {
                    g_retryAfterMs.erase(item);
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
    if (isValidUtf8(srcBytes, len)) {
        keyView = std::string_view(srcBytes, len);
    } else {
        convertedUtf8 = normalizeToUtf8(srcBytes, srcLen);
        if (convertedUtf8.empty()) return 0;
        keyView = convertedUtf8;
    }

    // 1. O(1) concurrent read cache lookup (<0.01ms, shared SRWLOCK, zero network I/O)
    int hitLen = 0;
    bool hit = false;
    AcquireSRWLockShared(&g_cacheLock);
    const auto it = g_cache.find(keyView);
    if (it != g_cache.end()) {
        const std::string &val = it->second.value;
        const size_t copyLen = val.size() < static_cast<size_t>(dstCap - 1)
            ? val.size()
            : static_cast<size_t>(dstCap - 1);
        std::memcpy(dstBuf, val.data(), copyLen);
        dstBuf[copyLen] = '\0';
        hitLen = static_cast<int>(copyLen);
        hit = true;
    }
    ReleaseSRWLockShared(&g_cacheLock);

    if (hit) {
        if (RgssBridgeSharedState *s = g_shared.load(std::memory_order_acquire)) {
            InterlockedIncrement(&s->cacheHits);
        }
        return hitLen;
    }

    // 2. Cache miss: deduplicate and enqueue to bounded 2048-entry queue, return 0 immediately
    if (g_queueLockInit && g_queueEvent) {
        EnterCriticalSection(&g_queueLock);
        if (g_pendingQueue.size() < kMaxPendingQueue && g_inFlightSet.find(keyView) == g_inFlightSet.end()) {
            bool inCooldown = false;
            auto retryIt = g_retryAfterMs.find(keyView);
            if (retryIt != g_retryAfterMs.end()) {
                if (GetTickCount64() < retryIt->second) {
                    inCooldown = true;
                } else {
                    g_retryAfterMs.erase(retryIt);
                }
            }
            if (!inCooldown) {
                std::string keyOwned = convertedUtf8.empty() ? std::string(keyView) : std::move(convertedUtf8);
                g_inFlightSet.insert(keyOwned);
                g_pendingQueue.push_back(std::move(keyOwned));
                SetEvent(g_queueEvent);
            }
        }
        LeaveCriticalSection(&g_queueLock);
    }
    return 0;
}

} // namespace rgss_detail
