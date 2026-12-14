// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Request-local retry classification, RFC 9110 Retry-After parsing, Full Jitter
// exponential backoff, and O(1) per-endpoint health guard (zero cross-request
// global retry flags, strictly preserving AGENTS.md:149).

#pragma once

#include <QByteArrayView>
#include <QString>
#include <QUrl>
#include <QtGlobal>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>

namespace agt::net {

enum class HttpFailureKind {
    None = 0,
    Cancelled,
    InvalidConfig,
    AuthPermanent,
    AuthSwitchKey,
    BadRequest,
    TransientHttp,
    Timeout,
    NetworkReset,
    PaidApiUnparseableResponse,
    FreeLoopbackParseFailure
};

enum class RetryDecision {
    Succeed = 0,
    Stop,
    SwitchKey,
    RetryBackoff
};

struct AttemptOutcome {
    HttpFailureKind kind = HttpFailureKind::None;
    RetryDecision decision = RetryDecision::Succeed;
    qint64 recommendedDelayMs = 0;
};

struct BackoffConfig {
    qint64 baseDelayMs = 250;
    qint64 maxDelayMs = 15000;
    int maxRetries = 3;
    qint64 totalBudgetMs = 45000;
};

// RFC 9110 §10.2.3 Retry-After parser: supports both delay-seconds and HTTP-date
// (IMF-fixdate / RFC 850 / asctime), clamped to [0, maxClampMs].
qint64 parseRetryAfterMs(QByteArrayView header, qint64 nowEpochMs = 0, qint64 maxClampMs = 30000);

// Pure deterministic HTTP/network/parse outcome classifier aligned with Spec §3.2.
// HARD RULE: External paid API HTTP 200 parse failures ALWAYS return
// PaidApiUnparseableResponse / Stop (0 retries); only free local/loopback models may retry.
AttemptOutcome classifyHttpOutcome(int httpStatus,
                                   int qtNetError,
                                   bool timedOut,
                                   bool parseOk,
                                   bool isBuiltInLocal,
                                   bool isLoopback,
                                   bool hasMoreKeys,
                                   QByteArrayView retryAfterHeader = {},
                                   qint64 nowEpochMs = 0,
                                   bool cancelled = false,
                                   bool emptyKeyForbidden = false);

// Full Jitter exponential backoff bounded to [max(retryAfterMs, 0), max(retryAfterMs, min(capMs, baseMs << min(attempt, 6)))].
// Optional rngFn(upperInclusive) returns an integer in [0, upperInclusive] for deterministic testing.
qint64 computeFullJitterDelayMs(int attempt,
                                qint64 baseMs,
                                qint64 capMs,
                                qint64 retryAfterMs = 0,
                                const std::function<qint64(qint64)> &rngFn = {});

// Strictly request-local backoff state (lives on the caller's stack; NEVER shared across requests).
class BackoffEngine {
public:
    using RngFn = std::function<qint64(qint64)>;

    explicit BackoffEngine(const BackoffConfig &cfg, qint64 startMs = -1, RngFn rngFn = {});

    bool canRetry(qint64 nowMs = -1) const;
    qint64 remainingBudgetMs(qint64 nowMs = -1) const;
    int attemptsUsed() const { return m_attempt; }
    int maxRetries() const { return m_cfg.maxRetries; }
    qint64 deadlineMs() const { return m_deadlineMs; }

    // Computes next wait delay in milliseconds and advances attempt counter.
    // Returns -1 when maxRetries or totalBudgetMs is exhausted.
    qint64 nextDelayMs(qint64 recommendedDelayMs = 0, qint64 nowMs = -1);

    // Millisecond-interruptible sleep waking promptly on cancelFlag or optional extraStop predicate.
    // Returns true if the full delay elapsed, false if interrupted early.
    static bool sleepInterruptible(qint64 delayMs,
                                   const std::atomic<bool> &cancelFlag,
                                   const std::function<bool()> &extraStop = {});

    static qint64 monotonicMs();

private:
    BackoffConfig m_cfg;
    qint64 m_startMs = 0;
    qint64 m_deadlineMs = 0;
    int m_attempt = 0;
    RngFn m_rngFn;
};

// Thread-safe O(1) 120-slot sliding ring window + gRPC A6-style retry token bucket per endpoint.
// Bounded LRU capacity (default 256 endpoints). Only short-circuits EXTRA retries during sustained
// outages; never permanently blacklists any endpoint or blocks initial attempts.
class EndpointHealthGuard {
public:
    static constexpr size_t kWindowSlots = 120;
    static constexpr size_t kDefaultMaxEndpoints = 256;

    explicit EndpointHealthGuard(size_t maxEndpoints = kDefaultMaxEndpoints);

    static EndpointHealthGuard &globalInstance();
    static QString endpointKeyFromUrl(const QUrl &url);

    void recordSuccess(const QString &endpointKey, qint64 nowSec = -1);
    void recordTransientFailure(const QString &endpointKey, qint64 nowSec = -1);
    bool shouldShortCircuitExtraRetries(const QString &endpointKey, qint64 nowSec = -1);
    void clear();
    size_t trackedEndpointCount() const;

private:
    struct Slot {
        qint64 sec = -1;
        uint32_t ok = 0;
        uint32_t fail = 0;
    };

    struct Entry {
        std::string key;
        Slot ring[kWindowSlots];
        qint64 lastSec = -1;
        uint64_t windowOk = 0;
        uint64_t windowFail = 0;
        double tokens = 100.0;
        uint32_t consecutiveSuccesses = 0;
    };

    Entry &touchOrCreateLocked(const std::string &key);
    void advanceEntryLocked(Entry &entry, qint64 nowSec);

    size_t m_maxEndpoints = kDefaultMaxEndpoints;
    mutable std::mutex m_mutex;
    std::list<Entry> m_lru;
    std::unordered_map<std::string, std::list<Entry>::iterator> m_index;
};

} // namespace agt::net
