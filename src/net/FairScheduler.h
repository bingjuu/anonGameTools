// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Priority Lanes + O(1) Deficit Round-Robin (new_flows/old_flows sparse-flow
// priority + exact O(1) 3s Aging guarantee) + O(1) Singleflight request
// coalescing + elastic worker executor with bounded blocking backpressure
// (NEVER returns HTTP 503 to XUAT 5.6.2).

#pragma once

#include "net/BackendSlotPool.h"

#include <QString>
#include <QtGlobal>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace agt::net {

struct SingleflightResult {
    bool ok = false;
    QString value;
    QString error;
    int httpStatus = 0;
    std::vector<std::string> items;
};

class FairScheduler {
public:
    struct ScheduledItem {
        Lane lane = Lane::InteractiveRealtime;
        std::string flowKey;
        uint32_t cost = 1;
        qint64 enqueuedAtMs = 0;
        QString payload;
        std::function<void()> task;
    };

    explicit FairScheduler(int64_t quantum = 100, qint64 agingPromotionMs = 3000);

    // O(1) DRR enqueue into (lane, flowKey). Fresh flows enter new_flows for sparse-flow priority.
    bool enqueue(Lane lane,
                 const std::string &flowKey,
                 uint32_t cost,
                 qint64 nowMs,
                 QString payload,
                 uint64_t *opsOut = nullptr);

    bool enqueueTask(Lane lane,
                     const std::string &flowKey,
                     uint32_t cost,
                     qint64 nowMs,
                     std::function<void()> task,
                     uint64_t *opsOut = nullptr);

    // O(1) DRR dequeue across priority lanes with 3s aging promotion for lower lanes.
    bool dequeue(ScheduledItem &out, qint64 nowMs, uint64_t *opsOut = nullptr);

    size_t queuedCount() const;
    size_t newFlowCount(Lane lane) const;
    size_t oldFlowCount(Lane lane) const;

    // O(1) Singleflight coalescing for concurrent identical in-flight requests.
    static std::string makeSingleflightKey(const QString &endpoint,
                                           const QString &model,
                                           const QString &targetLang,
                                           const QString &glossaryHash,
                                           const std::string &payload,
                                           const QString &historyHash = {},
                                           const QString &extraDiscriminator = {});

    SingleflightResult executeCoalesced(const std::string &key,
                                        const std::function<SingleflightResult()> &fn,
                                        const std::atomic<bool> *cancel = nullptr,
                                        uint64_t *opsOut = nullptr);

private:
    struct QueuedEntry {
        ScheduledItem item;
        std::list<qint64>::iterator arrivalIt;
    };

    struct Flow {
        std::string key;
        std::deque<QueuedEntry> items;
        int64_t deficit = 0;
        bool inNewList = true;
        std::list<Flow *>::iterator listIt;
    };

    struct LaneState {
        std::unordered_map<std::string, std::unique_ptr<Flow>> flows;
        std::list<Flow *> newFlows;
        std::list<Flow *> oldFlows;
        // Exact O(1) oldest-item tracking for 3s aging guarantee.
        std::list<qint64> arrivals;
        size_t itemCount = 0;
    };

    struct InflightCall {
        std::mutex mtx;
        std::condition_variable cv;
        bool done = false;
        bool failedWithException = false;
        SingleflightResult result;
    };

    bool enqueueInternal(ScheduledItem &&item, uint64_t *opsOut);
    bool popFromLaneLocked(LaneState &laneState, ScheduledItem &out, uint64_t &ops);

    int64_t m_quantum = 100;
    qint64 m_agingPromotionMs = 3000;
    mutable std::mutex m_drrMutex;
    std::array<LaneState, kLaneCount> m_lanes;
    size_t m_totalQueued = 0;

    std::mutex m_sfMutex;
    std::unordered_map<std::string, std::shared_ptr<InflightCall>> m_inflight;
};

// Elastic worker thread pool backed by FairScheduler + bounded blocking backpressure.
// - Scales between [minWorkers, maxWorkers] on demand and retires idle excess workers cleanly.
// - Blocks callers when queued jobs reach maxQueuedJobs (NEVER drops or returns HTTP 503).
// - Accepts workerScopeWrapper so each worker owns its Rule-6 stack-scoped WorkerHttpSlot
//   destroyed strictly before thread exit; shutdown() joins 100% of threads cleanly.
class ElasticFairExecutor {
public:
    using WorkerScopeWrapper = std::function<void(std::function<void()>)>;

    ElasticFairExecutor(size_t minWorkers,
                        size_t maxWorkers,
                        size_t maxQueuedJobs,
                        int idleRetireMs = 30000,
                        WorkerScopeWrapper workerScopeWrapper = {},
                        const std::atomic<bool> *haltFlag = nullptr);
    ~ElasticFairExecutor();

    ElasticFairExecutor(const ElasticFairExecutor &) = delete;
    ElasticFairExecutor &operator=(const ElasticFairExecutor &) = delete;

    bool enqueue(std::function<void()> fn,
                 Lane lane = Lane::InteractiveRealtime,
                 const std::string &flowKey = "default");
    void shutdown();
    size_t liveWorkerCount() const;

private:
    void workerMain(uint64_t workerId);
    void reapExitedThreads();

    size_t m_minWorkers = 1;
    size_t m_maxWorkers = 8;
    size_t m_maxQueuedJobs = 256;
    int m_idleRetireMs = 30000;
    WorkerScopeWrapper m_workerScopeWrapper;
    const std::atomic<bool> *m_haltFlag = nullptr;

    mutable std::mutex m_mutex;
    std::condition_variable m_workCv;
    std::condition_variable m_spaceCv;
    FairScheduler m_scheduler;
    size_t m_busy = 0;
    size_t m_liveWorkers = 0;
    uint64_t m_nextWorkerId = 1;
    bool m_shutdown = false;
    std::unordered_map<uint64_t, std::thread> m_workers;
    std::vector<std::thread> m_exitedThreads;
};

} // namespace agt::net
