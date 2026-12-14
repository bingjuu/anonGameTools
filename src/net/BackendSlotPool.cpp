// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "net/BackendSlotPool.h"

#include <QUrl>

#include <algorithm>
#include <chrono>

namespace agt::net {

namespace {

bool isCancelled(const std::atomic<bool> *cancel, const std::function<bool()> &extraCancel)
{
    return (cancel && cancel->load(std::memory_order_acquire))
        || (extraCancel && extraCancel());
}

} // namespace

BackendSlotPool::AcquireGuard::AcquireGuard(std::shared_ptr<PoolEntry> entry, bool interactive) noexcept
    : m_entry(std::move(entry)), m_interactive(interactive)
{
}

BackendSlotPool::AcquireGuard::~AcquireGuard()
{
    release();
}

BackendSlotPool::AcquireGuard::AcquireGuard(AcquireGuard &&other) noexcept
    : m_entry(std::move(other.m_entry)), m_interactive(other.m_interactive)
{
    other.m_interactive = false;
}

BackendSlotPool::AcquireGuard &BackendSlotPool::AcquireGuard::operator=(AcquireGuard &&other) noexcept
{
    if (this != &other) {
        release();
        m_entry = std::move(other.m_entry);
        m_interactive = other.m_interactive;
        other.m_interactive = false;
    }
    return *this;
}

void BackendSlotPool::AcquireGuard::release() noexcept
{
    if (!m_entry) {
        return;
    }
    std::shared_ptr<PoolEntry> entry = std::move(m_entry);
    {
        std::lock_guard<std::mutex> lk(entry->mtx);
        if (m_interactive) {
            if (entry->activeInteractive > 0) --entry->activeInteractive;
        } else {
            if (entry->activeBatch > 0) --entry->activeBatch;
        }
    }
    entry->cv.notify_all();
    m_interactive = false;
}

BackendSlotPool &BackendSlotPool::globalInstance()
{
    static BackendSlotPool instance;
    return instance;
}

QString BackendSlotPool::makeEndpointKey(const QString &apiAddress, const QString &modelName)
{
    QString base = apiAddress.trimmed().toLower();
    while (base.endsWith(QLatin1Char('/'))) {
        base.chop(1);
    }
    const QUrl parsed = QUrl::fromUserInput(base);
    if (parsed.isValid() && !parsed.host().isEmpty()) {
        const int port = parsed.port(
            parsed.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0 ? 443 : 80);
        base = QStringLiteral("%1://%2:%3%4")
                   .arg(parsed.scheme().toLower(), parsed.host().toLower())
                   .arg(port)
                   .arg(parsed.path());
    }
    return base + QLatin1Char('|') + modelName.trimmed().toLower();
}

std::shared_ptr<BackendSlotPool::PoolEntry> BackendSlotPool::entryForKey(const std::string &key)
{
    std::lock_guard<std::mutex> lk(m_mapMutex);
    auto it = m_entries.find(key);
    if (it != m_entries.end()) {
        return it->second;
    }
    // Prune idle entries if map grows beyond 256 distinct endpoints
    if (m_entries.size() >= 256) {
        for (auto pruneIt = m_entries.begin(); pruneIt != m_entries.end();) {
            if (pruneIt->second.use_count() == 1) {
                pruneIt = m_entries.erase(pruneIt);
            } else {
                ++pruneIt;
            }
        }
    }
    auto created = std::make_shared<PoolEntry>();
    m_entries.emplace(key, created);
    return created;
}

BackendSlotPool::AcquireGuard BackendSlotPool::acquire(const QString &endpointKey,
                                                       Lane lane,
                                                       int totalLimit,
                                                       int reservedInteractive,
                                                       const std::atomic<bool> *cancel,
                                                       const std::function<bool()> &extraCancel,
                                                       qint64 maxWaitMs)
{
    if (isCancelled(cancel, extraCancel)) {
        return {};
    }

    const int safeTotal = std::max(1, totalLimit);
    const int safeReserved = (safeTotal <= 1) ? 0 : std::clamp(reservedInteractive, 0, safeTotal - 1);
    const int batchCap = safeTotal - safeReserved;
    const bool interactive = isInteractiveLane(lane);

    const std::string key = endpointKey.isEmpty() ? std::string("default") : endpointKey.toStdString();
    std::shared_ptr<PoolEntry> entry = entryForKey(key);

    const auto startTime = std::chrono::steady_clock::now();
    const bool hasDeadline = (maxWaitMs >= 0);
    const auto deadline = startTime + std::chrono::milliseconds(hasDeadline ? maxWaitMs : 0);

    std::unique_lock<std::mutex> lk(entry->mtx);
    if (interactive) {
        ++entry->waitingInteractive;
    }
    struct WaiterCleanup {
        PoolEntry &e;
        bool active;
        ~WaiterCleanup()
        {
            if (active && e.waitingInteractive > 0) {
                --e.waitingInteractive;
            }
        }
    } cleanup{*entry, interactive};

    auto canAcquire = [&]() -> bool {
        const int totalActive = entry->activeInteractive + entry->activeBatch;
        if (interactive) {
            return totalActive < safeTotal;
        }
        return totalActive < batchCap && entry->activeBatch < batchCap && entry->waitingInteractive == 0;
    };

    for (;;) {
        if (isCancelled(cancel, extraCancel)) {
            if (cleanup.active && entry->waitingInteractive > 0) {
                --entry->waitingInteractive;
                cleanup.active = false;
            }
            lk.unlock();
            entry->cv.notify_all();
            return {};
        }
        if (canAcquire()) {
            if (cleanup.active && entry->waitingInteractive > 0) {
                --entry->waitingInteractive;
                cleanup.active = false;
            }
            if (interactive) {
                ++entry->activeInteractive;
            } else {
                ++entry->activeBatch;
            }
            lk.unlock();
            if (interactive) {
                entry->cv.notify_all();
            }
            return AcquireGuard(std::move(entry), interactive);
        }
        if (hasDeadline && std::chrono::steady_clock::now() >= deadline) {
            if (cleanup.active && entry->waitingInteractive > 0) {
                --entry->waitingInteractive;
                cleanup.active = false;
            }
            lk.unlock();
            entry->cv.notify_all();
            return {};
        }
        entry->cv.wait_for(lk, std::chrono::milliseconds(20));
    }
}

} // namespace agt::net
