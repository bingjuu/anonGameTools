// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Cross-caller concurrency coordinator keyed by normalized (endpoint, model).
// Guarantees InteractiveRealtime / SingleImageInteractive callers always keep
// reservedInteractive slot(s) available on shared backends (e.g. LocalModelServer)
// so background offline/image batches never starve live game translation.

#pragma once

#include <QString>
#include <QtGlobal>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace agt::net {

enum class Lane : uint8_t {
    InteractiveRealtime = 0,
    SingleImageInteractive = 1,
    BatchOffline = 2,
    BackgroundMaintenance = 3
};

inline constexpr size_t kLaneCount = 4;

inline bool isInteractiveLane(Lane lane) noexcept
{
    return lane == Lane::InteractiveRealtime || lane == Lane::SingleImageInteractive;
}

class BackendSlotPool {
public:
    struct PoolEntry {
        std::mutex mtx;
        std::condition_variable cv;
        int activeInteractive = 0;
        int activeBatch = 0;
        int waitingInteractive = 0;
    };

    class AcquireGuard {
    public:
        AcquireGuard() noexcept = default;
        AcquireGuard(std::shared_ptr<PoolEntry> entry, bool interactive) noexcept;
        ~AcquireGuard();

        AcquireGuard(AcquireGuard &&other) noexcept;
        AcquireGuard &operator=(AcquireGuard &&other) noexcept;
        AcquireGuard(const AcquireGuard &) = delete;
        AcquireGuard &operator=(const AcquireGuard &) = delete;

        bool acquired() const noexcept { return static_cast<bool>(m_entry); }
        explicit operator bool() const noexcept { return acquired(); }
        void release() noexcept;

    private:
        std::shared_ptr<PoolEntry> m_entry;
        bool m_interactive = false;
    };

    BackendSlotPool() = default;

    static BackendSlotPool &globalInstance();
    static QString makeEndpointKey(const QString &apiAddress, const QString &modelName);

    // Acquires a backend concurrency permit for (endpointKey, lane).
    // - Background lanes (BatchOffline/BackgroundMaintenance) may occupy at most
    //   (totalLimit - reservedInteractive) slots (when totalLimit >= 2) and yield
    //   when an interactive caller is queued.
    // - Interactive lanes may occupy up to totalLimit slots.
    // - Interruptible via cancel flag / extraCancel predicate / optional maxWaitMs.
    AcquireGuard acquire(const QString &endpointKey,
                         Lane lane,
                         int totalLimit,
                         int reservedInteractive = 1,
                         const std::atomic<bool> *cancel = nullptr,
                         const std::function<bool()> &extraCancel = {},
                         qint64 maxWaitMs = -1);

private:
    std::shared_ptr<PoolEntry> entryForKey(const std::string &key);

    std::mutex m_mapMutex;
    std::unordered_map<std::string, std::shared_ptr<PoolEntry>> m_entries;
};

} // namespace agt::net
