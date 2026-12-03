#pragma once

#include <QObject>
#include <QThread>
#include <QJsonObject>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <atomic>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include "ConfigManager.h"
#include "LlmApi.h"
#include "httplib.h"

class MToolDictionary;

// 本地翻译代理：游戏内 anonGameToolsTranslate 端点 POST /batch → 大模型。
// 每个 /batch 在 httplib 工作线程上同步跑完（含重试）；网络对象只活在单次请求的栈上。
class TranslationServer final : public QObject
{
    Q_OBJECT

public:
    explicit TranslationServer(QObject *owner = nullptr);
    ~TranslationServer() override;

    // 之后的请求按新配置执行；密钥列表（逗号分隔）重新从第一把开始轮换
    void updateConfig(const AppConfig &next);
    AppConfig getConfig() const;

    void startServer(); // 绑定端口后在后台线程监听；端口被占用时只记日志
    void stopServer();  // 立即返回：后台线程停监听、等在飞请求退出，然后发 serverStopped
    bool isRunning() const { return m_listening; }
    bool isStopping() const { return m_tearingDown; }
    bool isStarting() const { return m_launching; } // 已绑定端口、监听线程尚未接管

    void injectLog(const QString &line) { emit logMessage(line); }
    void clearAllContexts(); // 丢弃所有客户端的历史轮次

    // MTool JSON 词典 O(1) 0ms 拦截与实时录制回调（线程安全替换）
    void setMToolDictionary(std::shared_ptr<const MToolDictionary> dict);
    void setTranslationRecorder(std::function<void(const std::string &, const std::string &)> recorder);
    void setLocalModelApiKeyProvider(std::function<QString()> provider);

    // 会话级实时翻译准入：控制台“启用翻译”即时控制当前游戏，不影响其他游戏与无身份的本地路径
    quint64 registerTranslationSession(const QString &sessionId, const QString &token, bool enabled);
    bool setTranslationAdmission(const QString &sessionId, bool enabled);
    void removeTranslationSession(const QString &sessionId);
    QJsonObject translationSessionState(const QString &sessionId) const;

    // 单一翻译端点解析（外部接口 vs 内置本地模型，及回环免密钥判定）
    struct EffectiveEndpoint {
        QString apiAddress;
        llm::ApiFormat format = llm::ApiFormat::Chat;
        QString modelName;
        bool allowEmptyKey = false;
        bool isBuiltInLocal = false;
    };
    static bool isLoopbackUrl(const QString &url);
    static QString localModelAlias(const AppConfig &cfg);
    static EffectiveEndpoint effectiveEndpoint(const AppConfig &cfg);
    static void notifyProxyChanged();
    static quint64 proxyEpoch();

    // 纯函数（不出网）：批量规范消息——格式要求在 system（经 *system 返回），user 为 JSON 输入数组
    static QJsonArray buildMessages(const AppConfig &cfg, const QString &text, const QList<QPair<QString, QString>> &history,
                                    const QString &glossaryBlock, QString *system);
    // 纯函数：去 think 后的批量结果须为 batchCount 个 JSON 字符串（allowLineFallback=true 时允许无换行多条按行兜底）
    static bool parseBatch(const llm::Result &r, int batchCount, QStringList *out, bool allowLineFallback = false);

signals:
    void logMessage(const QString &line); // HTML 片段，任何线程发出
    void serverStarted();                 // 监听线程已接管端口，可以接请求
    void startFailed();                   // 端口绑定失败，本次启动没有成功
    void serverStopped();                 // 收尾完成，可再次 startServer
    void workStarted();                   // 一个 /batch 开始调用模型
    void workFinished(bool ok);

private:
    struct TranslationSession {
        QString sessionId, token;
        std::atomic<quint64> epoch{1}; // 状态翻转递增（只用于状态上报；在飞请求不因翻转被拒）
        std::atomic<bool> open{true};
        std::atomic<int> inFlight{0};
    };
    using Turns = std::deque<std::pair<QString, QString>>; // (发给模型的批次, 模型返回的批次)

    void configureServer(httplib::Server &server, int threads);
    void joinReaper();
    QString performTranslation(const QString &text, const QString &clientIP, int batchCount = 0, quint64 requestId = 0);
    QString askModelOnce(const QString &batch, const QString &client, int batchCount, quint64 requestId, int attempt);
    QString takeApiKey();
    std::shared_ptr<TranslationSession> admitTranslationSession(const QString &sessionId, const QString &token);
    // Unicode 标点/符号透传；数字不是标点
    static bool isPunctuationOnly(const QString &text);
    void trace(quint64 id, int attempt, const QString &message);

    // 配置与密钥轮换
    mutable std::mutex m_settingsLock;
    AppConfig m_settings;
    QStringList m_keyRing;
    int m_keyCursor = 0;
    std::function<QString()> m_localApiKeyProvider;

    // 生命周期：监听器与监听线程归当前一轮运行所有；stop 时整体移交给收尾线程
    std::unique_ptr<httplib::Server> m_listener;
    std::thread m_listenThread;
    std::thread m_reaper;
    std::atomic<bool> m_listening{false};
    std::atomic<bool> m_launching{false};
    std::atomic<bool> m_haltRequested{false};
    std::atomic<bool> m_tearingDown{false};

    // 按客户端地址保存的历史轮次（有界 O(1) LRU，上限 4096）
    static constexpr size_t kMaxTurnClients = 4096;
    struct ClientTurnEntry {
        QString client;
        Turns turns;
        qint64 lastUsedMs = 0;
    };
    std::mutex m_turnsLock;
    std::list<ClientTurnEntry> m_turnLru;
    std::unordered_map<std::string, std::list<ClientTurnEntry>::iterator> m_turnsByClient;

    std::map<QString, std::shared_ptr<TranslationSession>> m_translationSessions;
    mutable std::mutex m_translationSessionMutex;
    mutable std::mutex m_mtoolMutex;
    std::shared_ptr<const MToolDictionary> m_mtoolDict;
    std::function<void(const std::string &, const std::string &)> m_translationRecorder;
    std::atomic<quint64> m_requestSequence{0};
    std::atomic<int> m_inFlight{0};
};
