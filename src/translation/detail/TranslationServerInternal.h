#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Internal shared helpers & Pimpl state between TranslationServer.cpp and TranslationServer_Model.cpp.

#include "translation/TranslationServer.h"
#include "httplib.h"
#include "net/FairScheduler.h"
#include "net/HttpTransport.h"

#include <atomic>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

struct TranslationServer::Impl {
    struct TranslationSession {
        std::string sessionIdUtf8;
        std::string tokenUtf8;
        std::atomic<quint64> epoch{1}; // 状态翻转递增（只用于状态上报；在飞请求不因翻转被拒）
        std::atomic<bool> open{true};
        std::atomic<int> inFlight{0};
    };

    using Turns = std::deque<std::pair<QString, QString>>; // (发给模型的批次, 模型返回的批次)

    static constexpr size_t kMaxTurnClients = 4096;
    struct ClientTurnEntry {
        QString client;
        Turns turns;
        qint64 lastUsedMs = 0;
    };

    // 配置快照（O(1) shared_ptr<const AppConfig>）与密钥轮换
    mutable std::mutex settingsLock;
    std::shared_ptr<const AppConfig> settingsSnapshot = std::make_shared<const AppConfig>();
    QStringList keyRing;
    int keyCursor = 0;
    std::function<QString()> localApiKeyProvider;

    // 生命周期：监听器与监听线程归当前一轮运行所有；stop 时整体移交给收尾线程
    std::unique_ptr<httplib::Server> listener;
    std::thread listenThread;
    std::thread reaper;
    std::atomic<bool> listening{false};
    std::atomic<bool> launching{false};
    std::atomic<bool> haltRequested{false};
    std::atomic<bool> tearingDown{false};

    // 按客户端地址保存的历史轮次（有界 O(1) LRU，上限 4096）
    std::mutex turnsLock;
    std::list<ClientTurnEntry> turnLru;
    std::unordered_map<std::string, std::list<ClientTurnEntry>::iterator> turnsByClient;

    // 会话准入 O(1) 哈希桶 + 单项恒定时间校验
    std::unordered_map<std::string, std::shared_ptr<TranslationSession>> translationSessions;
    mutable std::mutex translationSessionMutex;

    mutable std::mutex mtoolMutex;
    std::shared_ptr<const MToolDictionary> mtoolDict;
    std::function<void(const std::string &, const std::string &)> translationRecorder;

    agt::net::FairScheduler fairScheduler;
    size_t testMaxWorkers = 0;
    size_t testMaxQueuedJobs = 0;
    std::atomic<qint64> testTotalBudgetMs{0};

    std::atomic<quint64> requestSequence{0};
    std::atomic<int> inFlight{0};

    void configureServer(TranslationServer *owner, httplib::Server &server, size_t maxWorkers, size_t maxQueuedJobs);
    std::shared_ptr<TranslationSession> admitTranslationSession(const std::string &sessionIdUtf8,
                                                                const std::string &tokenUtf8);
};

namespace ts_detail {

using WorkerHttpSlot = agt::net::WorkerHttpSlot;

void            setCurrentWorkerHttpSlot(WorkerHttpSlot *slot);
WorkerHttpSlot *currentWorkerHttpSlot();
QString         statusLine(int language, const char *color, const QString &english, const QString &chinese);

} // namespace ts_detail
