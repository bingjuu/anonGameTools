#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "foundation/ConfigManager.h"
#include "llm/LlmApi.h"
#include "llm/EndpointPolicy.h"

class MToolDictionary;

// 本地翻译代理：游戏内 anonGameToolsTranslate 端点 POST /batch → 大模型。
// 每个 /batch 在弹性公平线程池工作线程上同步跑完（含退避与 Singleflight 合并）；
// 网络对象只活在工作线程栈作用域（严守 AGENTS.md Rule 6）。
class TranslationServer final : public QObject
{
    Q_OBJECT

public:
    explicit TranslationServer(QObject *owner = nullptr);
    ~TranslationServer() override;

    // 之后的请求按新配置执行；密钥列表（逗号分隔）重新从第一把开始轮换
    void updateConfig(const AppConfig &next);
    AppConfig getConfig() const;
    std::shared_ptr<const AppConfig> getConfigSnapshot() const;

    void startServer(); // 绑定端口后在后台线程监听；端口被占用时只记日志
    void stopServer();  // 立即返回：后台线程停监听、等在飞请求退出，然后发 serverStopped
    bool isRunning() const;
    bool isStopping() const;
    bool isStarting() const; // 已绑定端口、监听线程尚未接管

    void injectLog(const QString &line) { emit logMessage(line); }
    void clearAllContexts(); // 丢弃所有客户端的历史轮次

    // 测试辅助：定制弹性池上限、总预算上限与检查会话 O(1) 哈希桶深度
    void setPoolLimitsForTest(size_t maxWorkers, size_t maxQueuedJobs);
    void setTotalBudgetMsForTest(qint64 budgetMs);
    size_t sessionBucketDepthForTest(const QString &sessionId) const;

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
    using EffectiveEndpoint = agt::llm_policy::EffectiveEndpoint;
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
    struct Impl;

    void joinReaper();
    bool performTranslationBatch(const std::vector<std::string> &pendingTexts,
                                 const QString &clientIP,
                                 quint64 requestId,
                                 std::vector<std::string> &outTranslated);
    QStringList snapshotKeyRing(int &startCursorOut);
    // Unicode 标点/符号透传；数字不是标点
    static bool isPunctuationOnly(const QString &text);
    void trace(quint64 id, int attempt, const QString &message);

    std::unique_ptr<Impl> m_impl;
};
