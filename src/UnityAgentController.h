#pragma once
#include <QObject>
#include <QJsonObject>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QFutureWatcher>
#include <QHash>
#include <QList>
#include <QSet>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>
#include "CheatBridgeClient.h"
#include "EngineDetector.h"
#include "GameWindowCapture.h"
#include "LlmApi.h"
#include "MemoryCheatEngine.h"

// Task 44（用户批准的上限）：命令输出与 get_capabilities 查询结果进模型前的唯一截断点。
// 逐行 2000 字 → 超 200 行留头 50 / 尾 150 行 → 总 20000 字兜底，中间插一行省略说明；未超限原样返回。纯函数。
QStringList boundToolOutput(const QStringList &output);

class MemoryCheatEngine;
class WebCdpBridge;
class RenPyBridge;
namespace gamedata {
struct GameDatabase;
}

// 应用级工具的宿主（MainWindow 实现，测试用 lambda）：state = get_app_state / 提示词快照；
// apply = set_deploy_options、launch_game、set_translation、set_settings 与内部的 store_key，返回值即工具结果（带 error 按工具错误处理）；
// memoryEngine = 原生单机内存修改引擎（可选；提供时暴露 mem_* 组合工具，不依赖 Unity Bridge）
struct AgentAppHost {
    std::function<QJsonObject()> state;
    std::function<QJsonObject(const QString &tool, const QJsonObject &args)> apply;
    MemoryCheatEngine *memoryEngine = nullptr;
};

class UnityAgentController : public QObject
{
    Q_OBJECT
public:
    explicit UnityAgentController(QObject *parent = nullptr);
    ~UnityAgentController() override;
    // 返回是否换了地址 / 模型 / 格式（换了即重新开启自动整理）
    bool configure(const QString &address, const QString &key, const QString &model,
                   int contextWindow = 128000, double temperature = 0.2, int timeoutMs = 120000, bool sendTemperature = true,
                   llm::ApiFormat format = llm::ApiFormat::Chat, bool stream = false, bool vision = false);
    void setReasoningEffort(const QString &reasoningEffort);
    QString reasoningEffort() const { return m_reasoningEffort; }
    void bindClient(CheatBridgeClient *client, const QJsonObject &capabilities);
    void setCapabilities(const QJsonObject &capabilities);
    QString start(const QString &request, const GameSession &session);
    void cancel();
    void cancel(const QString &requestId);
    void shutdownSync(); // cancel and synchronously join any in-flight native writer analysis before MemoryCheatEngine::detach() / destruction
    void answerQuestion(const QString &answer);
    void confirm();
    void rejectConfirmation();
    void submitKeyInput(const QString &key);   // 密钥输入卡的「确定」：密钥只交给 host，模型只得到 saved / cancelled
    void setAppHost(AgentAppHost host) { m_host = std::move(host); m_memoryEngine = m_host.memoryEngine; }
    void setMemoryEngine(MemoryCheatEngine *engine) { m_host.memoryEngine = engine; m_memoryEngine = engine; }
    void setWebCdpBridge(WebCdpBridge *bridge);
    void setRenPyBridge(RenPyBridge *bridge);
    void setActiveEngineProfile(const engine::EngineProfile &profile, qint64 pid = 0);
    engine::EngineProfile activeEngineProfile() const { return m_activeEngineProfile; }
    qint64 activeEnginePid() const { return m_activeEnginePid; }
    void setGameDatabase(std::shared_ptr<const gamedata::GameDatabase> db) { m_gameDatabase = std::move(db); }
    std::shared_ptr<const gamedata::GameDatabase> gameDatabase() const { return m_gameDatabase; }
    void setPlayerPrefsRootOverride(const QString &root) { m_playerPrefsRootOverride = root; }
    using ScreenCapturer = std::function<CapturedFrame(qint64 pid, int maxWidth, int jpegQuality)>;
    void setScreenCapturer(ScreenCapturer capturer) { m_screenCapturer = std::move(capturer); }
    void clearConversation();
    bool isActive() const { return active(); }
    QString state(const QString &requestId) const;
    QString currentState() const { return m_state; }
    void setLanguage(int language) { m_lang = language; }   // 0 = English，1 = 中文：模型回复语言跟随界面语言，下次 start 生效
    QJsonObject evidence() const { return m_evidence; }
    QStringList allowedTools(const QJsonObject &capabilities) const;

signals:
    void finished();
    void stateChanged(const QString &state);
    void message(const QString &text);
    void assistantResponse(const QString &text);
    void assistantDelta(const QString &accumulated);   // 流式进行中的正文（合并 50 ms 一次）
    void assistantThinking(const QString &reasoning, bool running);   // 推理从不当回答：running = 流式中还没有正文；每个模型轮结束时发一次定稿（无推理 = 空串）
    void evidenceChanged(const QJsonObject &evidence);
    void questionRequired(const QString &question);
    void userMessage(const QString &text);
    void workEvent(const QJsonObject &event);
    void confirmationRequired(const QJsonObject &summary);
    void demosaicModulesChanged(const QString &gameDir);   // 已确认写入下次启动的去马赛克模块：启动页刷新勾选
    void gameSpeedSynced(double multiplier);               // Agent 修改游戏速度成功后通知控制面板静默同步滑块
    void compactionStopped();   // 上下文整理连续失败 3 次，自动整理已停：页面给出「清空上下文」

private:
    friend class TestUiStartup;   // 读 m_settings 校验设置即时下发
    void askModel();
    void sendModelRequest();
    QNetworkReply *postModel(const QJsonArray &messages, const QJsonArray &tools, bool stream, const QString &reasoningEffort = {});   // 主请求与摘要请求共用：同 system/tools/温度/tool_choice
    void compactThen(bool overflow, std::function<void()> next);   // spec §4 整理一遍后调用 next
    void compactionFailed();
    void nextTool();
    void completeTool(const QJsonObject &result, bool isError = false, const QJsonObject &image = {});
    void sendBridge(const QString &path, const QJsonObject &args, const QString &stage);
    void handleBridge(const QString &id, const QString &path, const QJsonObject &envelope);
    void fail(const QString &reason, const QString &state = "failed");
    void setState(const QString &state);
    bool sameSession() const;
    bool active() const;
    QJsonArray toolDefinitions() const;
    void releaseTaskResources();
    void toolError(const QString &error, const QString &execution = "not-executed", const QJsonObject &extra = {});
    void closePendingTools(const QString &execution, const QString &reason);
    void retainTurn();
    void rememberReferences(const QJsonValue &value);
    QJsonObject readArgs() const;
    QJsonObject findPage(int offset) const;
    QString confirmationKey(const QString &tool, QJsonObject args) const;
    void requestConfirmation(const QJsonObject &summary);
    void replyToConfirmation(const QString &text);
    void saveDemosaicModules();
    void applyDemosaicConfig();
    void completeDemosaicConfig(const QJsonObject &live, const QString &status, const QString &detail = {});   // status: read-back / not-loaded / reload-failed / unknown
    void applyAppTool(const QString &tool);
    bool dispatchMemoryTool(const QString &name);
    void applyMemoryCheat();
    void applyMemoryCodePatch();

    enum class ActiveBackend : quint8 {
        None = 0,
        Unity,
        WebCdp,
        RenPy
    };
    void sendWebCdpBridge(const QString &path, const QJsonObject &args, const QString &stage);
    void sendRenPyBridge(const QString &path, const QJsonObject &args, const QString &stage);
    QJsonObject normalizeNonUnityCapabilities(ActiveBackend backend, const QJsonObject &rawCaps) const;

    QPointer<CheatBridgeClient> m_client;
    QPointer<WebCdpBridge> m_webCdpBridge;
    QPointer<RenPyBridge> m_renPyBridge;
    engine::EngineProfile m_activeEngineProfile;
    qint64 m_activeEnginePid = 0;
    qint64 m_preAttachedPid = 0;
    ActiveBackend m_turnBackend = ActiveBackend::None;
    QNetworkAccessManager m_network;
    QPointer<QNetworkReply> m_modelReply;
    llm::SseAccumulator m_stream{llm::ApiFormat::Chat};   // 当前流式回复的累加器（askModel 重置）
    QString m_streamText;
    QTimer m_deltaTimer;                                  // 单次 50 ms：合并增量后发 assistantDelta
    QTimer m_streamDeadlineTimer;                         // 流式请求总耗时硬截止保护
    bool m_emittedVisibleDelta = false;
    bool m_streamTimedOut = false;
    static constexpr int kMaxNetworkRetries = 3;
    static constexpr int kReadOnlyExploreRemindRounds = 8;
    static constexpr int kReadOnlyExploreStopRounds = 10;
    struct ModelSettings {
        QString address, key, model;
        int contextWindow = 128000;
        double temperature = 0.2;
        int timeoutMs = 120000;
        bool sendTemperature = true;
        llm::ApiFormat format = llm::ApiFormat::Chat;
        bool stream = false;
        bool vision = false;
    };
    ModelSettings m_settings, m_turnSettings;
    QString m_reasoningEffort = QStringLiteral("default");
    QString m_turnReasoningEffort = QStringLiteral("default");
    GameSession m_session;
    QJsonArray m_history; // 跨请求保留的完整消息历史
    // 上下文整理（spec §4）：最近一次主回复的 usage 与当时的 heur（锚点，-1 = 无）；连续失败数；失败 3 次停自动整理；本请求是否已因溢出/视觉不兼容重发
    int m_anchorUsage = -1, m_heurAtAnchor = 0, m_compactionFailures = 0;
    bool m_autoCompaction = true, m_overflowRetried = false, m_visionStripRetried = false;
    bool m_turnRetained = true;
    bool m_toolErrors = false;
    int m_retryDelay = 250;
    int m_networkRetries = 0;
    QString m_repeatError;
    int m_repeatErrorRounds = 0;
    bool m_errorThisTurn = false;
    // round8 Task A（用户批准，两轮对抗审查）：本任务见过的「工具名+参数+结果」哈希；距上次用户输入的模型轮数；连续无进展轮数；
    // 本轮是否有进展、是否含写操作（1）或用户输入（2）；本次用户输入后是否已附过 note
    QSet<size_t> m_seenResults;
    int m_rounds = 0, m_stalledRounds = 0, m_roundReset = 0;
    int m_readOnlyExploreRounds = 0, m_repeatedProgressRounds = 0;
    bool m_roundProgress = false, m_noteSent = false, m_exploreReminderSent = false;
    bool m_roundHadTargetedRead = false, m_roundHadBroadExplore = false;
    bool m_capabilitiesFetched = false;
    QString m_capsSessionKey;
    QString m_lastProgressText;
    QString m_taskId;
    QString m_state;
    quint64 m_generation = 0;
    QJsonObject m_capabilities;
    QString m_system;
    QJsonArray m_messages;
    QJsonArray m_calls;
    int m_callIndex = 0;
    QJsonObject m_call;
    QString m_bridgeId, m_stage;
    QJsonObject m_arguments;
    QJsonObject m_writeArguments;
    QJsonObject m_evidence;
    QSet<QString> m_observedObjects;
    QSet<QString> m_releasedObjects;   // 之前请求释放过的 objectId：模型从历史重用时给出"来自更早请求"的提示
    QHash<QString, QJsonObject> m_inspections;
    QJsonArray m_hooks;   // 最近一次钩子工具返回的活动钩子：跨任务取消拦截时确认卡用它显示方法名
    QSet<QString> m_snapshots;
    QString m_uncertainRequest;
    QJsonObject m_pendingConfirmation;
    QString m_pendingKey, m_repliedKey;
    QString m_findKey; QJsonObject m_findResult; int m_findOffset = 0;
    QString m_gameDir;          // 请求快照：应用状态 game.dir（set_demosaic_modules 写该游戏的按游戏模块键）
    QJsonObject m_appState;     // 请求快照：host.state()
    QJsonObject m_demosaic;     // get/set_demosaic_config 进行中：读到的模块（get）或要改的模块与各项改动（set，确认卡与读回对照用）
    QJsonObject m_requestCaps;  // 请求快照：连着游戏时的能力，否则为空（中途连上/断开的游戏不改本请求的工具表）
    AgentAppHost m_host{[] { return QJsonObject{}; }, [](const QString &, const QJsonObject &) { return QJsonObject{}; }, nullptr};
    QPointer<MemoryCheatEngine> m_memoryEngine;
    QFutureWatcher<QJsonObject> *m_memAnalyzeWatcher = nullptr;
    std::shared_ptr<std::atomic<bool>> m_memAnalyzeCancel;
    QList<QPointer<QFutureWatcher<QJsonObject>>> m_screenshotWatchers;
    QString m_playerPrefsRootOverride;
    std::shared_ptr<const gamedata::GameDatabase> m_gameDatabase;
    ScreenCapturer m_screenCapturer;
    int m_lang = 1;
};
