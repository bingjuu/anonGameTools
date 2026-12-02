// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "native_text_internal.h"

#include <winhttp.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <list>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ntext_detail {

namespace {

struct TransparentWstringHash {
    using is_transparent = void;
    size_t operator()(std::wstring_view sv) const noexcept
    {
        return std::hash<std::wstring_view>{}(sv);
    }
    size_t operator()(const std::string &) const noexcept = delete;
    size_t operator()(const std::wstring &s) const noexcept
    {
        return std::hash<std::wstring_view>{}(s);
    }
};

struct TransparentWstringEqual {
    using is_transparent = void;
    bool operator()(std::wstring_view a, std::wstring_view b) const noexcept
    {
        return a == b;
    }
};

struct WideLruEntry {
    std::wstring value;
    std::list<std::wstring_view>::iterator lruIt;
};

// Declare g_cache BEFORE g_lruOrder so g_lruOrder (views into g_cache keys) is destroyed first.
std::unordered_map<std::wstring, WideLruEntry, TransparentWstringHash, TransparentWstringEqual> g_cache;
std::list<std::wstring_view>                                                                  g_lruOrder;

std::deque<std::wstring>                                                        g_pendingQueue;
std::unordered_set<std::wstring, TransparentWstringHash, TransparentWstringEqual> g_inFlightSet;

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
            session.reset(WinHttpOpen(L"anonGameTools-ntext/1.0",
                                      WINHTTP_ACCESS_TYPE_NO_PROXY,
                                      WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS,
                                      0));
            if (!session.h) return false;
            WinHttpSetTimeouts(session.h, 1000, 1000, 1500, 2000);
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

ULONGLONG monotonicNowMs()
{
    ULONGLONG ticks100ns = 0;
    if (QueryUnbiasedInterruptTime(&ticks100ns)) {
        return ticks100ns / 10000ULL;
    }
    return GetTickCount64();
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

bool hasShiftJisLeadTrailPair(const char *s, size_t len)
{
    for (size_t i = 0; i + 1 < len; ++i) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
        const bool isLead = (b0 >= 0x81 && b0 <= 0x9F) || (b0 >= 0xE0 && b0 <= 0xFC);
        const bool isTrail = (b1 >= 0x40 && b1 <= 0x7E) || (b1 >= 0x80 && b1 <= 0xFC);
        if (isLead && isTrail) {
            return true;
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

std::string wideToUtf8(const wchar_t *ws, size_t len)
{
    if (!ws || len == 0) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string u8(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), &u8[0], n, nullptr, nullptr);
    return u8;
}

bool shouldTranslateWide(const wchar_t *ws, size_t len)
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
        if (cp <= 0x20 || cp == 0x7F || cp == 0x3000) {
            continue;
        }
        ++visibleCodepoints;
        if (cp >= 0x80 || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) {
            hasLetterOrNonAscii = true;
        }
    }

    if (!hasLetterOrNonAscii) return false;
    if (visibleCodepoints < 2) return false;
    return true;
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

// Synchronous persistent Keep-Alive WinHTTP request strictly owned and closed on httpBatchWorkerThread.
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

        WinHttpHandle hRequest(WinHttpOpenRequest(httpClient.connect.h,
                                                  L"POST",
                                                  L"/batch",
                                                  nullptr,
                                                  WINHTTP_NO_REFERER,
                                                  WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                  0));
        if (!hRequest.h) {
            httpClient.resetConnection();
            continue;
        }

        if (g_unloading.load(std::memory_order_acquire) != 0) return false;

        if (!WinHttpSendRequest(hRequest.h,
                                headers.c_str(),
                                static_cast<DWORD>(headers.size()),
                                const_cast<char *>(reqBody.data()),
                                static_cast<DWORD>(reqBody.size()),
                                static_cast<DWORD>(reqBody.size()),
                                0)
            || !WinHttpReceiveResponse(hRequest.h, nullptr)) {
            httpClient.resetConnection();
            continue;
        }

        if (g_unloading.load(std::memory_order_acquire) != 0) return false;

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        if (!WinHttpQueryHeaders(hRequest.h,
                                 WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX,
                                 &statusCode,
                                 &statusSize,
                                 WINHTTP_NO_HEADER_INDEX)
            || statusCode != 200) {
            return false;
        }

        std::string respBody;
        while (g_unloading.load(std::memory_order_acquire) == 0) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest.h, &avail)) {
                httpClient.resetConnection();
                return false;
            }
            if (avail == 0) break;
            if (respBody.size() + avail > kMaxResponseBytes) {
                httpClient.resetConnection();
                return false;
            }
            const size_t oldSz = respBody.size();
            respBody.resize(oldSz + avail);
            DWORD readNow = 0;
            if (!WinHttpReadData(hRequest.h, &respBody[oldSz], avail, &readNow)) {
                httpClient.resetConnection();
                return false;
            }
            respBody.resize(oldSz + readNow);
            if (readNow == 0) break;
        }

        if (g_unloading.load(std::memory_order_acquire) != 0) return false;
        return !respBody.empty()
            && parseTranslationsJson(respBody, translationsOut)
            && translationsOut.size() == batch.size();
    }
    return false;
}

void upsertCacheLruLocked(const std::wstring &keyW, std::wstring valW)
{
    auto it = g_cache.find(keyW);
    if (it != g_cache.end()) {
        it->second.value = std::move(valW);
        if (it->second.lruIt != g_lruOrder.begin()) {
            g_lruOrder.splice(g_lruOrder.begin(), g_lruOrder, it->second.lruIt);
        }
        return;
    }

    while (g_cache.size() >= kMaxCacheEntries && !g_lruOrder.empty()) {
        const std::wstring_view oldest = g_lruOrder.back();
        auto oldIt = g_cache.find(oldest);
        g_lruOrder.pop_back();
        if (oldIt != g_cache.end()) {
            g_cache.erase(oldIt);
        }
    }

    auto [insIt, inserted] = g_cache.emplace(keyW, WideLruEntry{std::move(valW), {}});
    if (inserted) {
        g_lruOrder.push_front(std::wstring_view(insIt->first));
        insIt->second.lruIt = g_lruOrder.begin();
    }
}

} // namespace

std::wstring decodeAnsiToWide(const char *src, int len)
{
    if (!src || len <= 0) return {};
    const size_t ulen = static_cast<size_t>(len);

    // If process ACP is UTF-8 and bytes are valid UTF-8, decode UTF-8 directly.
    if (GetACP() == CP_UTF8 && isValidUtf8(src, ulen)) {
        const int wlen = MultiByteToWideChar(CP_UTF8, 0, src, len, nullptr, 0);
        if (wlen > 0) {
            std::wstring out(static_cast<size_t>(wlen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, src, len, &out[0], wlen);
            return out;
        }
    }

    // Try CP932 (Shift-JIS) first when bytes contain valid Shift-JIS lead/trail pairs.
    if (hasShiftJisLeadTrailPair(src, ulen)) {
        const int wlen = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, src, len, nullptr, 0);
        if (wlen > 0) {
            std::wstring out(static_cast<size_t>(wlen), L'\0');
            MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, src, len, &out[0], wlen);
            return out;
        }
    }

    // Fall back cleanly to process CP_ACP.
    const int wlen = MultiByteToWideChar(CP_ACP, 0, src, len, nullptr, 0);
    if (wlen <= 0) return {};
    std::wstring out(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_ACP, 0, src, len, &out[0], wlen);
    return out;
}

DWORD WINAPI httpBatchWorkerThread(LPVOID)
{
    g_httpThreadId = GetCurrentThreadId();
    // Persistent Keep-Alive WinHTTP handles strictly owned by this worker thread and RAII-closed on exit.
    PersistentWinHttpClient httpClient;

    while (g_unloading.load(std::memory_order_acquire) == 0) {
        WaitForSingleObject(g_queueEvent, 100);
        if (g_unloading.load(std::memory_order_acquire) != 0) break;

        bool hasWork = false;
        EnterCriticalSection(&g_queueLock);
        hasWork = !g_pendingQueue.empty();
        LeaveCriticalSection(&g_queueLock);
        if (!hasWork) continue;

        // In async prefetch mode (syncWaitMs == 0), coalesce briefly to batch simultaneous lines;
        // in sync-wait mode (syncWaitMs > 0), dispatch immediately for sub-5ms MTool dictionary hits.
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

            if (enabled && port > 0) {
                std::vector<std::string> batchUtf8;
                batchUtf8.reserve(batchWide.size());
                for (const auto &w : batchWide) {
                    batchUtf8.push_back(wideToUtf8(w.data(), w.size()));
                }

                std::vector<std::string> translatedUtf8;
                if (postBatchViaWinHttp(httpClient, port, sessionId, token, batchUtf8, translatedUtf8)) {
                    std::vector<std::wstring> translatedWide(batchWide.size());
                    for (size_t i = 0; i < batchWide.size(); ++i) {
                        if (!translatedUtf8[i].empty()) {
                            translatedWide[i] = utf8ToWide(translatedUtf8[i]);
                        }
                    }

                    LONG added = 0;
                    AcquireSRWLockExclusive(&g_cacheLock);
                    for (size_t i = 0; i < batchWide.size(); ++i) {
                        if (!translatedWide[i].empty()) {
                            upsertCacheLruLocked(batchWide[i], std::move(translatedWide[i]));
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

            // Erase from in-flight set AFTER any cache insert, then bump g_batchDoneEpoch under
            // exclusive g_cacheLock BEFORE WakeAllConditionVariable so sync-waiters never lose a
            // wakeup even on HTTP failure, empty response, or disabled translation.
            EnterCriticalSection(&g_queueLock);
            for (const auto &w : batchWide) {
                g_inFlightSet.erase(w);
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

    // 1. O(1) bounded LRU cache lookup using heterogeneous std::wstring_view (ZERO wideToUtf8 allocation on hit!)
    bool hit = false;
    AcquireSRWLockExclusive(&g_cacheLock);
    const auto it = g_cache.find(keyView);
    if (it != g_cache.end()) {
        outTranslated = it->second.value;
        if (it->second.lruIt != g_lruOrder.begin()) {
            g_lruOrder.splice(g_lruOrder.begin(), g_lruOrder, it->second.lruIt);
        }
        hit = true;
    }
    ReleaseSRWLockExclusive(&g_cacheLock);

    if (hit) {
        if (NativeTextSharedState *s = g_shared.load(std::memory_order_acquire)) {
            InterlockedIncrement(&s->cacheHits);
        }
        return true;
    }

    // 2. Cache miss: deduplicate and enqueue to bounded 2048-entry queue (UTF-8 encoding deferred to worker thread)
    bool enqueuedOrInFlight = false;
    if (g_queueLockInit && g_queueEvent) {
        EnterCriticalSection(&g_queueLock);
        if (g_inFlightSet.find(keyView) != g_inFlightSet.end()) {
            enqueuedOrInFlight = true;
        } else if (g_pendingQueue.size() < kMaxPendingQueue) {
            std::wstring keyW(keyView);
            g_inFlightSet.insert(keyW);
            g_pendingQueue.push_back(std::move(keyW));
            SetEvent(g_queueEvent);
            enqueuedOrInFlight = true;
        }
        LeaveCriticalSection(&g_queueLock);
    }

    if (!enqueuedOrInFlight) return false;

    // 3. Optional bounded in-place sync-wait (never runs on our own internal threads;
    //    never nests g_cacheLock and g_queueLock; epoch fence prevents lost wakeups).
    const uint32_t waitMs = currentSyncWaitMs();
    const DWORD curTid = GetCurrentThreadId();
    if (waitMs == 0 || curTid == g_httpThreadId || curTid == g_initThreadId) {
        return false;
    }

    const ULONGLONG deadline = monotonicNowMs() + waitMs;
    while (g_unloading.load(std::memory_order_acquire) == 0 && isTranslationEnabled()) {
        // Snapshot epoch and check cache first
        AcquireSRWLockShared(&g_cacheLock);
        const auto it2 = g_cache.find(keyView);
        if (it2 != g_cache.end()) {
            outTranslated = it2->second.value;
            ReleaseSRWLockShared(&g_cacheLock);
            if (NativeTextSharedState *s = g_shared.load(std::memory_order_acquire)) {
                InterlockedIncrement(&s->cacheHits);
            }
            return true;
        }
        const uint64_t observedEpoch = g_batchDoneEpoch;
        ReleaseSRWLockShared(&g_cacheLock);

        // Check whether key is still in-flight (strictly outside g_cacheLock)
        bool stillInFlight = false;
        if (g_queueLockInit) {
            EnterCriticalSection(&g_queueLock);
            stillInFlight = (g_inFlightSet.find(keyView) != g_inFlightSet.end());
            LeaveCriticalSection(&g_queueLock);
        }

        if (!stillInFlight) {
            // Worker already erased key (after any cache insert): do one final cache check and exit.
            AcquireSRWLockShared(&g_cacheLock);
            const auto itFinal = g_cache.find(keyView);
            if (itFinal != g_cache.end()) {
                outTranslated = itFinal->second.value;
                ReleaseSRWLockShared(&g_cacheLock);
                if (NativeTextSharedState *s = g_shared.load(std::memory_order_acquire)) {
                    InterlockedIncrement(&s->cacheHits);
                }
                return true;
            }
            ReleaseSRWLockShared(&g_cacheLock);
            break;
        }

        // Sleep on CV only if epoch did not advance since our in-flight check
        AcquireSRWLockShared(&g_cacheLock);
        const auto it3 = g_cache.find(keyView);
        if (it3 != g_cache.end()) {
            outTranslated = it3->second.value;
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
        const ULONGLONG now = monotonicNowMs();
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
