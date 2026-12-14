// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "net/FairScheduler.h"

#include <QCryptographicHash>

#include <algorithm>
#include <chrono>

namespace agt::net {

namespace {

qint64 steadyNowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

size_t laneIndex(Lane lane) noexcept
{
    const size_t idx = static_cast<size_t>(lane);
    return idx < kLaneCount ? idx : (kLaneCount - 1);
}

} // namespace

FairScheduler::FairScheduler(int64_t quantum, qint64 agingPromotionMs)
    : m_quantum(std::max<int64_t>(1, quantum)),
      m_agingPromotionMs(std::max<qint64>(1, agingPromotionMs))
{
}

bool FairScheduler::enqueue(Lane lane,
                            const std::string &flowKey,
                            uint32_t cost,
                            qint64 nowMs,
                            QString payload,
                            uint64_t *opsOut)
{
    ScheduledItem item;
    item.lane = lane;
    item.flowKey = flowKey.empty() ? std::string("default") : flowKey;
    item.cost = std::max<uint32_t>(1, cost);
    item.enqueuedAtMs = (nowMs >= 0) ? nowMs : steadyNowMs();
    item.payload = std::move(payload);
    return enqueueInternal(std::move(item), opsOut);
}

bool FairScheduler::enqueueTask(Lane lane,
                                const std::string &flowKey,
                                uint32_t cost,
                                qint64 nowMs,
                                std::function<void()> task,
                                uint64_t *opsOut)
{
    ScheduledItem item;
    item.lane = lane;
    item.flowKey = flowKey.empty() ? std::string("default") : flowKey;
    item.cost = std::max<uint32_t>(1, cost);
    item.enqueuedAtMs = (nowMs >= 0) ? nowMs : steadyNowMs();
    item.task = std::move(task);
    return enqueueInternal(std::move(item), opsOut);
}

bool FairScheduler::enqueueInternal(ScheduledItem &&item, uint64_t *opsOut)
{
    uint64_t ops = 0;
    std::lock_guard<std::mutex> lk(m_drrMutex);
    LaneState &ls = m_lanes[laneIndex(item.lane)];

    // Clamp single-item DRR cost to m_quantum so dequeue always completes in O(1) bounded steps.
    if (static_cast<int64_t>(item.cost) > m_quantum) {
        item.cost = static_cast<uint32_t>(m_quantum);
    }

    auto it = ls.flows.find(item.flowKey);
    ++ops; // O(1) hash lookup
    Flow *flow = nullptr;
    if (it == ls.flows.end()) {
        auto created = std::make_unique<Flow>();
        created->key = item.flowKey;
        created->deficit = m_quantum;
        created->inNewList = true;
        flow = created.get();
        ls.newFlows.push_back(flow);
        flow->listIt = std::prev(ls.newFlows.end());
        ls.flows.emplace(flow->key, std::move(created));
        ops += 2; // O(1) list push + map emplace
    } else {
        flow = it->second.get();
    }

    ls.arrivals.push_back(item.enqueuedAtMs);
    const auto arrivalIt = std::prev(ls.arrivals.end());
    flow->items.push_back(QueuedEntry{std::move(item), arrivalIt});
    ++ls.itemCount;
    ++m_totalQueued;
    ++ops; // O(1) deque push

    if (opsOut) *opsOut = ops;
    return true;
}

bool FairScheduler::popFromLaneLocked(LaneState &ls, ScheduledItem &out, uint64_t &ops)
{
    for (int guard = 0; guard < 4; ++guard) {
        const bool fromNew = !ls.newFlows.empty();
        std::list<Flow *> &activeList = fromNew ? ls.newFlows : ls.oldFlows;
        if (activeList.empty()) {
            return false;
        }
        Flow *flow = activeList.front();
        ++ops;
        if (flow->items.empty()) {
            activeList.pop_front();
            ls.flows.erase(flow->key);
            continue;
        }

        const int64_t cost = static_cast<int64_t>(flow->items.front().item.cost);
        if (cost <= flow->deficit) {
            QueuedEntry entry = std::move(flow->items.front());
            flow->items.pop_front();
            ls.arrivals.erase(entry.arrivalIt);
            flow->deficit -= cost;
            --ls.itemCount;
            --m_totalQueued;
            ops += 2;

            if (flow->items.empty()) {
                activeList.pop_front();
                ls.flows.erase(flow->key);
            } else if (flow->deficit <= 0) {
                flow->deficit += m_quantum;
                if (fromNew) {
                    ls.oldFlows.splice(ls.oldFlows.end(), ls.newFlows, activeList.begin());
                    flow->inNewList = false;
                } else {
                    ls.oldFlows.splice(ls.oldFlows.end(), ls.oldFlows, activeList.begin());
                }
                flow->listIt = std::prev(ls.oldFlows.end());
            }

            out = std::move(entry.item);
            return true;
        }

        // Insufficient deficit: refill quantum and rotate into oldFlows (O(1) splice)
        flow->deficit += m_quantum;
        if (fromNew) {
            ls.oldFlows.splice(ls.oldFlows.end(), ls.newFlows, activeList.begin());
            flow->inNewList = false;
        } else {
            ls.oldFlows.splice(ls.oldFlows.end(), ls.oldFlows, activeList.begin());
        }
        flow->listIt = std::prev(ls.oldFlows.end());
        ++ops;
    }
    return false;
}

bool FairScheduler::dequeue(ScheduledItem &out, qint64 nowMs, uint64_t *opsOut)
{
    uint64_t ops = 0;
    const qint64 now = (nowMs >= 0) ? nowMs : steadyNowMs();
    std::lock_guard<std::mutex> lk(m_drrMutex);
    if (m_totalQueued == 0) {
        if (opsOut) *opsOut = ops;
        return false;
    }

    // 1. Aging guarantee (O(1) check across constant 3 lower lanes):
    //    If any lower-priority lane has waited >= agingPromotionMs, promote it to prevent starvation.
    for (size_t i = 1; i < kLaneCount; ++i) {
        LaneState &ls = m_lanes[i];
        ++ops;
        if (!ls.arrivals.empty() && (now - ls.arrivals.front()) >= m_agingPromotionMs) {
            const bool ok = popFromLaneLocked(ls, out, ops);
            if (opsOut) *opsOut = ops;
            return ok;
        }
    }

    // 2. Strict priority across lanes (InteractiveRealtime > SingleImageInteractive > BatchOffline > BackgroundMaintenance)
    for (size_t i = 0; i < kLaneCount; ++i) {
        LaneState &ls = m_lanes[i];
        ++ops;
        if (ls.itemCount > 0) {
            const bool ok = popFromLaneLocked(ls, out, ops);
            if (opsOut) *opsOut = ops;
            return ok;
        }
    }

    if (opsOut) *opsOut = ops;
    return false;
}

size_t FairScheduler::queuedCount() const
{
    std::lock_guard<std::mutex> lk(m_drrMutex);
    return m_totalQueued;
}

size_t FairScheduler::newFlowCount(Lane lane) const
{
    std::lock_guard<std::mutex> lk(m_drrMutex);
    return m_lanes[laneIndex(lane)].newFlows.size();
}

size_t FairScheduler::oldFlowCount(Lane lane) const
{
    std::lock_guard<std::mutex> lk(m_drrMutex);
    return m_lanes[laneIndex(lane)].oldFlows.size();
}

std::string FairScheduler::makeSingleflightKey(const QString &endpoint,
                                               const QString &model,
                                               const QString &targetLang,
                                               const QString &glossaryHash,
                                               const std::string &payload,
                                               const QString &historyHash,
                                               const QString &extraDiscriminator)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    auto feed = [&h](const QByteArray &part) {
        const quint32 len = static_cast<quint32>(part.size());
        h.addData(QByteArrayView(reinterpret_cast<const char *>(&len), sizeof(len)));
        h.addData(part);
    };
    feed(endpoint.trimmed().toLower().toUtf8());
    feed(model.trimmed().toUtf8());
    feed(targetLang.trimmed().toUtf8());
    feed(glossaryHash.toUtf8());
    feed(historyHash.toUtf8());
    feed(extraDiscriminator.toUtf8());
    const quint32 payloadLen = static_cast<quint32>(payload.size());
    h.addData(QByteArrayView(reinterpret_cast<const char *>(&payloadLen), sizeof(payloadLen)));
    h.addData(QByteArrayView(payload.data(), static_cast<qsizetype>(payload.size())));
    return h.result().toHex().toStdString();
}

SingleflightResult FairScheduler::executeCoalesced(const std::string &key,
                                                   const std::function<SingleflightResult()> &fn,
                                                   const std::atomic<bool> *cancel,
                                                   uint64_t *opsOut)
{
    uint64_t ops = 0;
    std::shared_ptr<InflightCall> call;
    bool isLeader = false;

    {
        std::lock_guard<std::mutex> lk(m_sfMutex);
        auto it = m_inflight.find(key);
        ++ops;
        if (it != m_inflight.end()) {
            call = it->second;
        } else {
            call = std::make_shared<InflightCall>();
            m_inflight.emplace(key, call);
            isLeader = true;
            ++ops;
        }
    }

    if (isLeader) {
        SingleflightResult res;
        bool threw = false;
        std::exception_ptr eptr;
        try {
            res = fn ? fn() : SingleflightResult{};
        } catch (...) {
            threw = true;
            eptr = std::current_exception();
        }

        {
            std::lock_guard<std::mutex> lk(m_sfMutex);
            auto it = m_inflight.find(key);
            if (it != m_inflight.end() && it->second == call) {
                m_inflight.erase(it);
                ++ops;
            }
        }
        {
            std::lock_guard<std::mutex> lk(call->mtx);
            call->failedWithException = threw;
            call->result = res;
            call->done = true;
        }
        call->cv.notify_all();
        if (opsOut) *opsOut = ops;
        if (threw && eptr) {
            std::rethrow_exception(eptr);
        }
        return res;
    }

    // Follower: wait for leader completion (interruptible by cancel flag)
    std::unique_lock<std::mutex> lk(call->mtx);
    while (!call->done) {
        if (cancel && cancel->load(std::memory_order_acquire)) {
            if (opsOut) *opsOut = ops;
            return {false, {}, QStringLiteral("Cancelled"), 0};
        }
        call->cv.wait_for(lk, std::chrono::milliseconds(20));
    }
    if (opsOut) *opsOut = ops;
    if (call->failedWithException) {
        return {false, {}, QStringLiteral("Upstream leader failed"), 0};
    }
    return call->result;
}

ElasticFairExecutor::ElasticFairExecutor(size_t minWorkers,
                                         size_t maxWorkers,
                                         size_t maxQueuedJobs,
                                         int idleRetireMs,
                                         WorkerScopeWrapper workerScopeWrapper,
                                         const std::atomic<bool> *haltFlag)
    : m_maxWorkers(std::max<size_t>(1, maxWorkers)),
      m_minWorkers(std::min<size_t>(std::max<size_t>(1, minWorkers), std::max<size_t>(1, maxWorkers))),
      m_maxQueuedJobs(std::max<size_t>(1, maxQueuedJobs)),
      m_idleRetireMs(std::max(50, idleRetireMs)),
      m_workerScopeWrapper(std::move(workerScopeWrapper)),
      m_haltFlag(haltFlag)
{
}

ElasticFairExecutor::~ElasticFairExecutor()
{
    shutdown();
}

void ElasticFairExecutor::reapExitedThreads()
{
    std::vector<std::thread> exited;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        exited.swap(m_exitedThreads);
    }
    for (std::thread &t : exited) {
        if (t.joinable()) {
            t.join();
        }
    }
}

bool ElasticFairExecutor::enqueue(std::function<void()> fn, Lane lane, const std::string &flowKey)
{
    reapExitedThreads();

    std::unique_lock<std::mutex> lk(m_mutex);
    // Bounded blocking backpressure: wait until queue has capacity or shutdown/halt (NEVER returns HTTP 503!)
    auto isHalted = [this]() {
        return m_shutdown || (m_haltFlag && m_haltFlag->load(std::memory_order_acquire));
    };
    while (!isHalted() && m_scheduler.queuedCount() >= m_maxQueuedJobs) {
        if (m_haltFlag) {
            m_spaceCv.wait_for(lk, std::chrono::milliseconds(20), [&]() {
                return isHalted() || m_scheduler.queuedCount() < m_maxQueuedJobs;
            });
        } else {
            m_spaceCv.wait(lk, [&]() {
                return m_shutdown || m_scheduler.queuedCount() < m_maxQueuedJobs;
            });
        }
    }
    if (isHalted()) {
        return false;
    }

    m_scheduler.enqueueTask(lane, flowKey, 1, steadyNowMs(), std::move(fn));
    const size_t demand = m_busy + m_scheduler.queuedCount();
    if (demand > m_liveWorkers && m_liveWorkers < m_maxWorkers) {
        const uint64_t wid = m_nextWorkerId++;
        ++m_liveWorkers;
        m_workers.emplace(wid, std::thread([this, wid]() { workerMain(wid); }));
    }
    lk.unlock();
    m_workCv.notify_one();
    return true;
}

void ElasticFairExecutor::shutdown()
{
    std::vector<std::thread> toJoin;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_shutdown && m_workers.empty() && m_exitedThreads.empty()) {
            return;
        }
        m_shutdown = true;
        toJoin.reserve(m_workers.size() + m_exitedThreads.size());
        for (auto &kv : m_workers) {
            toJoin.push_back(std::move(kv.second));
        }
        m_workers.clear();
        for (std::thread &t : m_exitedThreads) {
            toJoin.push_back(std::move(t));
        }
        m_exitedThreads.clear();
    }
    m_spaceCv.notify_all();
    m_workCv.notify_all();
    for (std::thread &t : toJoin) {
        if (t.joinable()) {
            t.join();
        }
    }
}

size_t ElasticFairExecutor::liveWorkerCount() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_liveWorkers;
}

void ElasticFairExecutor::workerMain(uint64_t workerId)
{
    auto runLoop = [this, workerId]() {
        for (;;) {
            FairScheduler::ScheduledItem item;
            bool retireSelf = false;
            {
                std::unique_lock<std::mutex> lk(m_mutex);
                for (;;) {
                    if (m_shutdown) {
                        --m_liveWorkers;
                        return;
                    }
                    if (m_scheduler.dequeue(item, steadyNowMs())) {
                        ++m_busy;
                        break;
                    }
                    if (m_liveWorkers > m_minWorkers) {
                        const auto woke = m_workCv.wait_for(
                            lk, std::chrono::milliseconds(m_idleRetireMs), [this]() {
                                return m_shutdown || m_scheduler.queuedCount() > 0;
                            });
                        if (!woke && !m_shutdown && m_scheduler.queuedCount() == 0 && m_liveWorkers > m_minWorkers) {
                            retireSelf = true;
                            --m_liveWorkers;
                            auto it = m_workers.find(workerId);
                            if (it != m_workers.end()) {
                                m_exitedThreads.push_back(std::move(it->second));
                                m_workers.erase(it);
                            }
                            break;
                        }
                    } else {
                        m_workCv.wait(lk, [this]() {
                            return m_shutdown || m_scheduler.queuedCount() > 0;
                        });
                    }
                }
            }
            if (retireSelf) {
                return;
            }
            m_spaceCv.notify_one();

            if (item.task) {
                try {
                    item.task();
                } catch (...) {
                }
            }

            {
                std::lock_guard<std::mutex> lk(m_mutex);
                if (m_busy > 0) --m_busy;
            }
        }
    };

    if (m_workerScopeWrapper) {
        m_workerScopeWrapper(std::move(runLoop));
    } else {
        runLoop();
    }
}

} // namespace agt::net
