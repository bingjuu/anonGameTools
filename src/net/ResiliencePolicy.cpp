// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "net/ResiliencePolicy.h"

#include <QDateTime>
#include <QLocale>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QTimeZone>

#include <algorithm>
#include <chrono>
#include <thread>

namespace agt::net {

namespace {

constexpr double kMaxRetryTokens = 100.0;
constexpr double kShortCircuitTokenThreshold = 50.0;
constexpr double kSuccessTokenRecovery = 5.0;
constexpr uint64_t kMinWindowFailuresToTrip = 10;
constexpr uint32_t kRecoverySuccessStreak = 5;

bool isAsciiSpace(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

QByteArrayView trimAsciiView(QByteArrayView v)
{
    qsizetype start = 0;
    qsizetype end = v.size();
    while (start < end && isAsciiSpace(v[start])) {
        ++start;
    }
    while (end > start && isAsciiSpace(v[end - 1])) {
        --end;
    }
    return v.sliced(start, end - start);
}

QDateTime parseHttpDateUtc(const QString &raw)
{
    const QLocale cLocale = QLocale::c();

    // 1. Preferred IMF-fixdate (RFC 9110 §5.6.7): "Wed, 21 Oct 2015 07:28:00 GMT"
    QDateTime dt = cLocale.toDateTime(raw, QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
    if (dt.isValid()) {
        dt.setTimeZone(QTimeZone::utc());
        return dt;
    }

    // 2. Numeric offset RFC 2822 variant (e.g. "+0000")
    dt = QDateTime::fromString(raw, Qt::RFC2822Date);
    if (dt.isValid()) {
        return dt.toUTC();
    }

    // 3. Obsolete RFC 850: "Sunday, 06-Nov-94 08:49:37 GMT"
    dt = cLocale.toDateTime(raw, QStringLiteral("dddd, dd-MMM-yy HH:mm:ss 'GMT'"));
    if (dt.isValid()) {
        dt.setTimeZone(QTimeZone::utc());
        return dt;
    }

    // 4. ANSI C asctime(): "Sun Nov  6 08:49:37 1994"
    const QString collapsed = raw.simplified();
    dt = cLocale.toDateTime(collapsed, QStringLiteral("ddd MMM d HH:mm:ss yyyy"));
    if (dt.isValid()) {
        dt.setTimeZone(QTimeZone::utc());
        return dt;
    }
    return {};
}

bool isPermanentTransportError(int qtNetError)
{
    switch (static_cast<QNetworkReply::NetworkError>(qtNetError)) {
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::SslHandshakeFailedError:
    case QNetworkReply::ProxyNotFoundError:
    case QNetworkReply::ProxyAuthenticationRequiredError:
    case QNetworkReply::ProtocolUnknownError:
    case QNetworkReply::ProtocolInvalidOperationError:
        return true;
    default:
        return false;
    }
}

qint64 defaultRngInclusive(qint64 upperInclusive)
{
    if (upperInclusive <= 0) {
        return 0;
    }
    const quint64 bound = static_cast<quint64>(upperInclusive) + 1ULL;
    return static_cast<qint64>(QRandomGenerator::global()->bounded(bound));
}

} // namespace

qint64 parseRetryAfterMs(QByteArrayView header, qint64 nowEpochMs, qint64 maxClampMs)
{
    if (maxClampMs <= 0) {
        return 0;
    }
    const QByteArrayView trimmed = trimAsciiView(header);
    if (trimmed.isEmpty()) {
        return 0;
    }

    // Check delay-seconds (optional sign followed by digits)
    qsizetype idx = 0;
    bool negative = false;
    if (trimmed[0] == '-' || trimmed[0] == '+') {
        negative = (trimmed[0] == '-');
        idx = 1;
    }
    if (idx < trimmed.size()) {
        bool allDigits = true;
        for (qsizetype i = idx; i < trimmed.size(); ++i) {
            if (trimmed[i] < '0' || trimmed[i] > '9') {
                allDigits = false;
                break;
            }
        }
        if (allDigits) {
            if (negative) {
                return 0;
            }
            const quint64 maxSecs = static_cast<quint64>(maxClampMs) / 1000ULL + 1ULL;
            quint64 secs = 0;
            for (qsizetype i = idx; i < trimmed.size(); ++i) {
                const quint64 digit = static_cast<quint64>(trimmed[i] - '0');
                if (secs > maxSecs) {
                    return maxClampMs;
                }
                secs = secs * 10ULL + digit;
            }
            if (secs >= maxSecs) {
                return maxClampMs;
            }
            return std::min<qint64>(static_cast<qint64>(secs * 1000ULL), maxClampMs);
        }
    }

    // Fallback to HTTP-date (RFC 9110 §5.6.7)
    const QDateTime targetUtc = parseHttpDateUtc(QString::fromLatin1(trimmed.data(), trimmed.size()));
    if (!targetUtc.isValid()) {
        return 0;
    }
    const qint64 refNowMs = (nowEpochMs > 0) ? nowEpochMs : QDateTime::currentMSecsSinceEpoch();
    const qint64 deltaMs = targetUtc.toMSecsSinceEpoch() - refNowMs;
    if (deltaMs <= 0) {
        return 0;
    }
    return std::min<qint64>(deltaMs, maxClampMs);
}

AttemptOutcome classifyHttpOutcome(int httpStatus,
                                   int qtNetError,
                                   bool timedOut,
                                   bool parseOk,
                                   bool isBuiltInLocal,
                                   bool isLoopback,
                                   bool hasMoreKeys,
                                   QByteArrayView retryAfterHeader,
                                   qint64 nowEpochMs,
                                   bool cancelled,
                                   bool emptyKeyForbidden)
{
    if (cancelled || (!timedOut && qtNetError == int(QNetworkReply::OperationCanceledError))) {
        return {HttpFailureKind::Cancelled, RetryDecision::Stop, 0};
    }
    if (emptyKeyForbidden) {
        return {HttpFailureKind::InvalidConfig, RetryDecision::Stop, 0};
    }
    if (timedOut || qtNetError == int(QNetworkReply::TimeoutError)) {
        return {HttpFailureKind::Timeout, RetryDecision::RetryBackoff, 0};
    }

    if (httpStatus > 0) {
        if (httpStatus >= 200 && httpStatus < 300) {
            if (qtNetError != int(QNetworkReply::NoError)) {
                return {HttpFailureKind::NetworkReset, RetryDecision::RetryBackoff, 0};
            }
            if (parseOk) {
                return {HttpFailureKind::None, RetryDecision::Succeed, 0};
            }
            // HARD RULE: External paid API HTTP 200 parse failure strictly NEVER retries.
            if (!isBuiltInLocal && !isLoopback) {
                return {HttpFailureKind::PaidApiUnparseableResponse, RetryDecision::Stop, 0};
            }
            return {HttpFailureKind::FreeLoopbackParseFailure, RetryDecision::RetryBackoff, 0};
        }

        if (httpStatus == 401 || httpStatus == 403) {
            if (hasMoreKeys) {
                return {HttpFailureKind::AuthSwitchKey, RetryDecision::SwitchKey, 0};
            }
            return {HttpFailureKind::AuthPermanent, RetryDecision::Stop, 0};
        }

        if (httpStatus == 408 || httpStatus == 429 || (httpStatus >= 500 && httpStatus <= 599)) {
            const qint64 retryAfterMs = parseRetryAfterMs(retryAfterHeader, nowEpochMs, 30000);
            return {HttpFailureKind::TransientHttp, RetryDecision::RetryBackoff, retryAfterMs};
        }

        // 400 / 402 / 404 / 422 and other non-retryable 4xx
        if (httpStatus >= 400 && httpStatus < 500) {
            return {HttpFailureKind::BadRequest, RetryDecision::Stop, 0};
        }
    }

    if (isPermanentTransportError(qtNetError)) {
        return {HttpFailureKind::InvalidConfig, RetryDecision::Stop, 0};
    }
    if (qtNetError != int(QNetworkReply::NoError)) {
        return {HttpFailureKind::NetworkReset, RetryDecision::RetryBackoff, 0};
    }

    if (parseOk) {
        return {HttpFailureKind::None, RetryDecision::Succeed, 0};
    }
    if (!isBuiltInLocal && !isLoopback) {
        return {HttpFailureKind::PaidApiUnparseableResponse, RetryDecision::Stop, 0};
    }
    return {HttpFailureKind::FreeLoopbackParseFailure, RetryDecision::RetryBackoff, 0};
}

qint64 computeFullJitterDelayMs(int attempt,
                                qint64 baseMs,
                                qint64 capMs,
                                qint64 retryAfterMs,
                                const std::function<qint64(qint64)> &rngFn)
{
    const qint64 safeBase = std::max<qint64>(1, baseMs);
    const qint64 safeCap = std::max<qint64>(safeBase, capMs);
    const int shift = std::clamp(attempt, 0, 6);
    const qint64 expDelay = (safeBase > (safeCap >> shift)) ? safeCap : (safeBase << shift);
    const qint64 boundedCap = std::min<qint64>(safeCap, expDelay);
    const qint64 jitter = rngFn ? std::clamp<qint64>(rngFn(boundedCap), 0, boundedCap)
                                : defaultRngInclusive(boundedCap);
    const qint64 floorMs = std::max<qint64>(0, retryAfterMs);
    return std::max<qint64>(floorMs, jitter);
}

qint64 BackoffEngine::monotonicMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

BackoffEngine::BackoffEngine(const BackoffConfig &cfg, qint64 startMs, RngFn rngFn)
    : m_cfg(cfg),
      m_startMs(startMs >= 0 ? startMs : monotonicMs()),
      m_deadlineMs(m_startMs + std::max<qint64>(0, cfg.totalBudgetMs)),
      m_rngFn(std::move(rngFn))
{
    if (m_cfg.baseDelayMs <= 0) m_cfg.baseDelayMs = 250;
    if (m_cfg.maxDelayMs < m_cfg.baseDelayMs) m_cfg.maxDelayMs = m_cfg.baseDelayMs;
    if (m_cfg.maxRetries < 0) m_cfg.maxRetries = 0;
}

bool BackoffEngine::canRetry(qint64 nowMs) const
{
    if (m_attempt >= m_cfg.maxRetries) {
        return false;
    }
    const qint64 now = (nowMs >= 0) ? nowMs : monotonicMs();
    return now < m_deadlineMs;
}

qint64 BackoffEngine::remainingBudgetMs(qint64 nowMs) const
{
    const qint64 now = (nowMs >= 0) ? nowMs : monotonicMs();
    return std::max<qint64>(0, m_deadlineMs - now);
}

qint64 BackoffEngine::nextDelayMs(qint64 recommendedDelayMs, qint64 nowMs)
{
    const qint64 now = (nowMs >= 0) ? nowMs : monotonicMs();
    if (m_attempt >= m_cfg.maxRetries || now >= m_deadlineMs) {
        return -1;
    }
    const qint64 remain = m_deadlineMs - now;
    const qint64 clampedRecommended = std::clamp<qint64>(recommendedDelayMs, 0, m_cfg.maxDelayMs);
    const qint64 rawDelay = computeFullJitterDelayMs(
        m_attempt, m_cfg.baseDelayMs, m_cfg.maxDelayMs, clampedRecommended, m_rngFn);
    ++m_attempt;
    return std::min<qint64>(rawDelay, remain);
}

bool BackoffEngine::sleepInterruptible(qint64 delayMs,
                                       const std::atomic<bool> &cancelFlag,
                                       const std::function<bool()> &extraStop)
{
    if (delayMs <= 0) {
        return !cancelFlag.load(std::memory_order_acquire) && (!extraStop || !extraStop());
    }
    const qint64 deadline = monotonicMs() + delayMs;
    for (;;) {
        if (cancelFlag.load(std::memory_order_acquire) || (extraStop && extraStop())) {
            return false;
        }
        const qint64 now = monotonicMs();
        if (now >= deadline) {
            return true;
        }
        const qint64 slice = std::min<qint64>(10, deadline - now);
        std::this_thread::sleep_for(std::chrono::milliseconds(slice));
    }
}

EndpointHealthGuard::EndpointHealthGuard(size_t maxEndpoints)
    : m_maxEndpoints(std::max<size_t>(1, maxEndpoints))
{
}

EndpointHealthGuard &EndpointHealthGuard::globalInstance()
{
    static EndpointHealthGuard instance(kDefaultMaxEndpoints);
    return instance;
}

QString EndpointHealthGuard::endpointKeyFromUrl(const QUrl &url)
{
    if (!url.isValid()) {
        return {};
    }
    const QString host = url.host().trimmed().toLower();
    if (host.isEmpty()) {
        return {};
    }
    const int port = url.port(url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0 ? 443 : 80);
    return QStringLiteral("%1:%2").arg(host).arg(port);
}

EndpointHealthGuard::Entry &EndpointHealthGuard::touchOrCreateLocked(const std::string &key)
{
    auto it = m_index.find(key);
    if (it != m_index.end()) {
        if (it->second != m_lru.begin()) {
            m_lru.splice(m_lru.begin(), m_lru, it->second);
        }
        return *it->second;
    }

    while (m_lru.size() >= m_maxEndpoints && !m_lru.empty()) {
        m_index.erase(m_lru.back().key);
        m_lru.pop_back();
    }
    m_lru.emplace_front();
    Entry &created = m_lru.front();
    created.key = key;
    m_index.emplace(created.key, m_lru.begin());
    return created;
}

void EndpointHealthGuard::advanceEntryLocked(Entry &entry, qint64 nowSec)
{
    if (entry.lastSec < 0) {
        entry.lastSec = nowSec;
        return;
    }
    if (nowSec <= entry.lastSec) {
        return;
    }
    const qint64 delta = nowSec - entry.lastSec;
    if (delta >= qint64(kWindowSlots)) {
        for (Slot &s : entry.ring) {
            s = Slot{};
        }
        entry.windowOk = 0;
        entry.windowFail = 0;
        entry.tokens = kMaxRetryTokens;
        entry.lastSec = nowSec;
        return;
    }

    for (qint64 sec = entry.lastSec + 1; sec <= nowSec; ++sec) {
        Slot &slot = entry.ring[static_cast<size_t>(sec % qint64(kWindowSlots))];
        if (slot.sec >= 0 && slot.sec <= sec - qint64(kWindowSlots)) {
            entry.windowOk = (entry.windowOk >= slot.ok) ? (entry.windowOk - slot.ok) : 0;
            entry.windowFail = (entry.windowFail >= slot.fail) ? (entry.windowFail - slot.fail) : 0;
            entry.tokens = std::min<double>(kMaxRetryTokens, entry.tokens + static_cast<double>(slot.fail));
            slot = Slot{};
        }
    }
    entry.lastSec = nowSec;
}

void EndpointHealthGuard::recordSuccess(const QString &endpointKey, qint64 nowSec)
{
    if (endpointKey.isEmpty()) return;
    const qint64 sec = (nowSec >= 0) ? nowSec : QDateTime::currentSecsSinceEpoch();
    std::lock_guard<std::mutex> lk(m_mutex);
    Entry &entry = touchOrCreateLocked(endpointKey.toStdString());
    advanceEntryLocked(entry, sec);

    Slot &slot = entry.ring[static_cast<size_t>(sec % qint64(kWindowSlots))];
    if (slot.sec != sec) {
        if (slot.sec >= 0) {
            entry.windowOk = (entry.windowOk >= slot.ok) ? (entry.windowOk - slot.ok) : 0;
            entry.windowFail = (entry.windowFail >= slot.fail) ? (entry.windowFail - slot.fail) : 0;
        }
        slot = Slot{sec, 0, 0};
    }
    ++slot.ok;
    ++entry.windowOk;
    ++entry.consecutiveSuccesses;
    entry.tokens = std::min<double>(kMaxRetryTokens, entry.tokens + kSuccessTokenRecovery);
}

void EndpointHealthGuard::recordTransientFailure(const QString &endpointKey, qint64 nowSec)
{
    if (endpointKey.isEmpty()) return;
    const qint64 sec = (nowSec >= 0) ? nowSec : QDateTime::currentSecsSinceEpoch();
    std::lock_guard<std::mutex> lk(m_mutex);
    Entry &entry = touchOrCreateLocked(endpointKey.toStdString());
    advanceEntryLocked(entry, sec);

    Slot &slot = entry.ring[static_cast<size_t>(sec % qint64(kWindowSlots))];
    if (slot.sec != sec) {
        if (slot.sec >= 0) {
            entry.windowOk = (entry.windowOk >= slot.ok) ? (entry.windowOk - slot.ok) : 0;
            entry.windowFail = (entry.windowFail >= slot.fail) ? (entry.windowFail - slot.fail) : 0;
        }
        slot = Slot{sec, 0, 0};
    }
    ++slot.fail;
    ++entry.windowFail;
    entry.consecutiveSuccesses = 0;
    entry.tokens = std::max<double>(0.0, entry.tokens - 1.0);
}

bool EndpointHealthGuard::shouldShortCircuitExtraRetries(const QString &endpointKey, qint64 nowSec)
{
    if (endpointKey.isEmpty()) return false;
    const qint64 sec = (nowSec >= 0) ? nowSec : QDateTime::currentSecsSinceEpoch();
    std::lock_guard<std::mutex> lk(m_mutex);
    auto it = m_index.find(endpointKey.toStdString());
    if (it == m_index.end()) {
        return false;
    }
    Entry &entry = *it->second;
    advanceEntryLocked(entry, sec);
    return entry.windowFail >= kMinWindowFailuresToTrip
        && entry.tokens <= kShortCircuitTokenThreshold
        && entry.consecutiveSuccesses < kRecoverySuccessStreak;
}

void EndpointHealthGuard::clear()
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_index.clear();
    m_lru.clear();
}

size_t EndpointHealthGuard::trackedEndpointCount() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_lru.size();
}

} // namespace agt::net
