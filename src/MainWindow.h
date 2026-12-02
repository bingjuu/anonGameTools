#pragma once
// anonGameTools 主窗口：启动 / 设置 / 运行日志三页。实现分在
// MainWindow.cpp（窗口骨架、配置与界面互转、服务启停、测试与拉取模型、右键菜单）、
// MainWindowSettings.cpp（设置页各分区与中英文案）、MainWindowGlossary.cpp（术语表）
#include "EngineDetector.h"
#include "LlmApi.h"
#include "LoadingOverlay.h"
#include "LocalModelServer.h"
#include "NwjsPluginBridge.h"
#include "TranslationServer.h"
#include "Ue4ssLiveBridge.h"
#include <atomic>
#include <memory>
#include <optional>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QTextEdit>
#include <functional>

// 翻译语言下拉的存值 → XUAT 语言码（仅写游戏 ini 时用）；表外的值原样返回
QString xuatLanguageCode(const QString &value, bool target);

class AgentPage;
class CheatCenterWindow;
class CollapsibleSection;
class GameLauncherWidget;
class GameSessionCoordinator;
class MToolDictionary;
class MToolTranslationStore;
class MemoryCheatEngine;
class NativeSpeedhack;
class NativeTextBridge;
class QScrollArea;
class QStackedWidget;
class QTabWidget;
class QTimer;
class QVBoxLayout;
class RenPyBridge;
class RgssLiveBridge;
class SwitchCheckBox;
class UpdateChecker;
class WebCdpBridge;
namespace gamedata {
class GameDataIndex;
struct GameDatabase;
}

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *owner = nullptr);
    ~MainWindow() override;

    [[nodiscard]] TranslationServer *getServer() const { return server; }
    [[nodiscard]] LocalModelServer *localModelServer() const { return m_localModel; }
    [[nodiscard]] LocalModelServer *localVlmServer() const { return m_localVlmModel; }
    [[nodiscard]] WebCdpBridge *webCdpBridge() const { return m_webCdpBridge; }
    [[nodiscard]] RenPyBridge *renPyBridge() const { return m_renPyBridge; }
    [[nodiscard]] RgssLiveBridge *rgssLiveBridge() const { return m_rgssBridge; }
    [[nodiscard]] NativeTextBridge *nativeTextBridge() const { return m_nativeTextBridge; }
    [[nodiscard]] MToolTranslationStore *mtoolStore() const { return m_mtoolStore; }
    [[nodiscard]] NativeSpeedhack *nativeSpeedhack() const { return m_nativeSpeedhack; }
    [[nodiscard]] gamedata::GameDataIndex *gameDataIndex() const { return m_gameDataIndex; }
    void setUpdateBaseUrl(const QString &url); // 测试注入更新检查地址
    // 当前界面上的全部设置（界面没有的键取 config.ini 现值）
    AppConfig getUiConfig() const;
    // 拉取模型列表（主窗口与预设对话框共用）；error 非空表示 HTTP/网络失败
    void requestModelIds(llm::ApiFormat format, const QString &base, const QString &key, std::function<void(QStringList, QString error)> done);
    // Agent 应用工具的宿主（AgentAppHost）：状态快照（密钥只给 {set,count}）与执行，各自走界面上同一条路径
    QJsonObject agentAppState() const;
    QJsonObject applyAgentAppTool(const QString &tool, const QJsonObject &args);

protected:
    void closeEvent(QCloseEvent *close) override;
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override; // WM_HOTKEY → 控制台变速
    bool eventFilter(QObject *object, QEvent *e) override; // 设置页用户滚动计数

private slots:
    // 翻译服务：由游戏会话（GameSessionCoordinator）请求启停
    void startService();
    void stopService();
    // 设置页底部操作行与模型行
    void testCurrentEndpoint();
    void saveSettings();
    void importSettings();
    void exportLog();
    void onInstallFontClicked(); // 提权安装内置字体到机器级（UAC）
    // 运行日志
    void appendLogLine(const QString &html);
    void flushPendingLogs();
    void showLogMenu(const QPoint &pos);
    // 外观：主题与语言（切换时整窗淡入）
    void switchTheme();
    void switchLanguage();
    // 术语表（实现见 MainWindowGlossary.cpp，选择与缓存在 MainWindow.cpp）
    void chooseGlossary();
    void openTranslationCache();
    void useChosenGlossary();
    void showGlossaryMenu(const QPoint &pos);
    void openFileEditor(QComboBox *pathCombo, const char *nounZh, const char *nounEn); // 模态对话框编辑路径框里的术语表 / 词典文件：保存 / 取消
    // 接口地址栏右键：删除自定义地址
    void showAddressMenu(const QPoint &pos);

private:
    friend class TestUiStartup;
    friend class TestAgentController;

    // —— 窗口骨架（设置页各分区实现在 MainWindowSettings.cpp）——
    void buildWindow();
    QWidget *buildLauncherTab(QTabWidget *tabs);
    QWidget *buildSettingsTab(QTabWidget *tabs, QWidget *pageContent);
    void buildTranslationSection(QVBoxLayout *contentLayout);
    void buildAgentSection(QVBoxLayout *contentLayout);
    void buildGeneralSection(QVBoxLayout *contentLayout);
    QWidget *buildLogTab(QTabWidget *tabs);
    void wireSessionSignals();
    CheatCenterWindow *ensureCheatCenter();
    void handleMToolImport(const QString &gameDir);
    void handleMToolClear(const QString &gameDir);
    void handleMToolExport(const QString &gameDir);
    void handleMToolRecordingToggled(const QString &gameDir, bool enabled);
    void handleOpenOfflineWorkshop(const engine::EngineProfile &profile);
    void syncMToolStatusUi();
    void syncGameDataStatusUi();
    bool applyUniversalSpeed(double multiplier, QString *errorOut = nullptr, bool showUiToast = true);
    void applyUniversalTranslation(bool enabled);
    void restoreNonUnitySpeedSync();
    bool launchNonUnityGame(const engine::EngineProfile &profile,
                            bool translationEnabled,
                            bool demosaicEnabled,
                            qint64 *pidOut,
                            QString *errZh,
                            QString *errEn);
    void cleanupWebCdpSession();
    void activateWebCdpNativeSpeedFallback(qint64 pid, const engine::EngineProfile &profile);
    void cleanupRenPySession();
    void cleanupRgssSession();
    void cleanupUe4ssSession();
    void cleanupNativeTextSession();
    void rollbackFailedNativeTranslation(const QString &sid, const QString &reason, bool showUiToast = false);
    void attachNativeTextAndSyncUi(qint64 pid,
                                   const QString &sid,
                                   const QString &translationToken,
                                   bool initiallyEnabled,
                                   bool hasAntiCheat,
                                   bool showUiToast = false,
                                   std::function<void(bool ok)> onDone = {});
    qint64 resolveEffectiveNativePid();
    void applyResolvedUnrealPid(qint64 resolvedPid, const engine::EngineProfile &profile);
    void startUnrealShippingPidPolling(const engine::EngineProfile &profile,
                                       qint64 rootPid,
                                       const QString &sessionId,
                                       const QString &translationToken,
                                       bool attachNativeTextIfNoUe4ss);
    void wireLiveConfigPush();
    void setSpeedHotkeys(bool enabled); // Ruling 24：会话打开期间注册 Ctrl+Alt+↑/↓/0，失败静默

    // —— 配置 ↔ 界面 ——
    void restoreSettings();                       // 启动时：config.ini → 界面 → 服务
    void showConfig(const AppConfig &config);     // 启动与「导入…」共用的字段填充
    void applyAgentConfig(const AppConfig &config); // Agent 页换用这份设置
    void toggleControls(bool serviceRunning);     // 服务启停后的界面状态

    // —— 按接口地址记忆密钥与模型（ConfigManager [ApiKeysByBaseUrl] / [ModelByBaseUrl]）——
    void wireAddressMemory();
    void switchAddressMemory();        // 地址换了：记下旧地址的，取出新地址的
    void rememberAddressCredentials(); // 密钥或模型改了：记到当前地址下
    bool m_addressMemoryOn = false;    // 程序批量填字段期间关闭
    QString m_memoryAddress;           // 上次记忆所对应的地址

    // —— 外观与文案 ——
    void applyTheme(bool dark);
    void applyLanguage();    // 按 m_currentLang 重刷全部界面文案（各区域一张中英对照表，见 MainWindowSettings.cpp）
    void alignRightColumn(); // 右列按钮与下拉按两种语言里最宽的文案取同一宽度，切语言时不跳
    QString t(const char *chinese, const char *english) const; // 当前语言的文案
    // 主题按钮写点下去的效果：[当前是否深色][中文, English]
    static constexpr const char *kThemeButton[2][2] = {{"换成深色", "Use dark"}, {"换成浅色", "Use light"}};
    // 语言按钮同理：[当前语言][中文, English]，两种语言下都不出现另一种文字
    static constexpr const char *kLanguageButton[2][2] = {{"使用中文", "Use Chinese"}, {"使用英文", "Use English"}};
    int m_currentLang = 0;     // 1 = 中文，0 = English（与 AppConfig::language 相同）
    bool m_isDarkTheme = true;

    // —— 运行状态 ——
    bool m_isServerRunning = false;
    bool m_isClosing = false;     // closeEvent 收尾只做一次
    QTimer *m_livePush = nullptr; // 运行中设置改动防抖推送到服务
    TranslationServer *server = nullptr;
    LocalModelServer *m_localModel = nullptr;
    LocalModelServer *m_localVlmModel = nullptr;
    GameSessionCoordinator *m_sessions = nullptr;
    MToolTranslationStore *m_mtoolStore = nullptr;
    NativeSpeedhack *m_nativeSpeedhack = nullptr;
    gamedata::GameDataIndex *m_gameDataIndex = nullptr;
    std::shared_ptr<const gamedata::GameDatabase> m_activeGameDatabase;
    QString m_gameDataTargetKey;
    QString m_gameDataInFlightKey;
    std::shared_ptr<MToolDictionary> m_activeMToolDict;
    QString m_mtoolGameDir;
    quint64 m_mtoolEntryCount = 0;
    qint64 m_activeNonUnityPid = 0;
    MemoryCheatEngine *m_memCheat = nullptr;
    WebCdpBridge *m_webCdpBridge = nullptr;
    NwjsMountSession m_nwjsMountSession;
    QString m_webCdpPatchedGameDir;
    QString m_webCdpPatchedBackup;
    quint64 m_webCdpLaunchGen = 0;
    bool m_webCdpSpeedFallbackNative = false;
    RenPyBridge *m_renPyBridge = nullptr;
    QString m_renPyGameDir;
    QString m_renPyHandshakePath;
    QString m_renPyTranslationSessionId;
    RgssLiveBridge *m_rgssBridge = nullptr;
    QString m_rgssTranslationSessionId;
    NativeTextBridge *m_nativeTextBridge = nullptr;
    std::optional<Ue4ssMountSession> m_ue4ssSession;
    bool m_ue4ssEnabled = false;
    bool m_nativeTranslationDesired = false;
    QString m_nativeTranslationSessionId;
    quint64 m_unrealPidPollGen = 0;
    QNetworkAccessManager m_network; // 拉取模型与测试连接共用

    // 连通性测试：每把密钥一条请求，overlay 在整轮期间转圈（翻译与 Agent 模型行各自的「测试」）；
    // toast = 结束时弹提示（用户点的测试）；服务换设置时顺带的自动测试传 false，只进运行日志
    void testModelEndpoint(llm::ApiFormat format, const QString &address, const QString &keysCsv, const QString &model, LoadingOverlay *overlay, bool toast = true);
    // 「拉取列表」：用第一把密钥拉模型列表填进 target；overlay 转圈期间再点不重发（翻译与 Agent 模型行各自的按钮）
    void fetchModelList(llm::ApiFormat format, const QString &address, const QString &keysCsv, QComboBox *target, LoadingOverlay *overlay);
    LoadingOverlay *fetchLoadingOverlay = nullptr, *testLoadingOverlay = nullptr; // 盖在翻译模型行的「拉取列表」「测试」上

    // —— 术语表 ——
    void rememberGlossaryPath(const QString &path); // 路径放到历史第一条（去重，最多 10 条）

    // —— 标签页与启动页 ——
    QTabWidget *m_tabs = nullptr;
    GameLauncherWidget *m_launcher = nullptr;
    CheatCenterWindow *m_cheatCenter = nullptr;
    bool m_launchTranslation = false, m_launchXuat = true; // 最近一次启动的翻译初值 / 是否启用了 XUAT（控制台开关据此初始化）
    AgentPage *m_agentPage = nullptr;        // 「AnonAgent」标签：建窗时创建一次，跨游戏会话保留
    QStackedWidget *m_launchStack = nullptr; // 「启动」标签：0 = 启动器滚动区，握手后为游戏控制台（此时标签读「控制」）
    QScrollArea *m_launcherScroll = nullptr;
    engine::EngineProfile m_activeEngineProfile;

    // —— 设置页滚动与视觉锚点：异步状态/折叠/更新流程后恢复用户正在看的位置与焦点；用户主动滚动会取消恢复 ——
    void captureSettingsAnchor();
    void restoreSettingsAnchor();
    QScrollArea *m_pageScroll = nullptr;
    QPointer<QWidget> m_settingsAnchorWidget;
    int m_settingsAnchorViewportY = 0;
    quint64 m_settingsAnchorUserSerial = 0;
    quint64 m_settingsUserScrollSerial = 0;

    // —— 翻译分组：接口 ——
    CollapsibleSection *m_translationSettings = nullptr;
    QLabel *m_grpApi = nullptr; // 分组内小组标题
    QLabel *m_grpParams = nullptr;
    QLabel *m_grpPrompt = nullptr;
    QLabel *m_grpGlossary = nullptr;
    QLabel *m_grpFont = nullptr;
    QCheckBox *m_translationEnabled = nullptr;
    QLabel *lblLang = nullptr;
    QLabel *lblDstLang = nullptr;
    QComboBox *m_srcLangCombo = nullptr; // 条目 data = 存进配置的语言值
    QComboBox *m_dstLangCombo = nullptr;
    QLabel *lblApiAddr = nullptr;
    QComboBox *apiAddressCombo = nullptr; // 内置预设 + 自定义地址 + 末尾「+」
    QLabel *lblApiFormat = nullptr;
    QComboBox *m_apiFormatCombo = nullptr; // data = llm::formatKey
    QLabel *lblApiKey = nullptr;
    QLineEdit *apiKeyEdit = nullptr; // 逗号分隔可放多把
    QLabel *lblModel = nullptr;
    QComboBox *modelCombo = nullptr;
    QPushButton *fetchModelBtn = nullptr;
    QLabel *m_lblTranslationSource = nullptr;
    QComboBox *m_translationSourceCombo = nullptr; // data = "api" / "local"
    QWidget *m_externalApiPane = nullptr;
    QWidget *m_localModelPane = nullptr;
    QLabel *m_lblLocalStatus = nullptr;
    QLabel *m_localStatusLabel = nullptr;
    QPushButton *m_localActionBtn = nullptr;
    QPushButton *m_localTestBtn = nullptr;
    LoadingOverlay *m_localTestOverlay = nullptr;
    QLabel *m_lblLocalModelFile = nullptr;
    QComboBox *m_localModelCombo = nullptr;
    QPushButton *m_localRefreshBtn = nullptr;
    QPushButton *m_localOpenDirBtn = nullptr;
    QLabel *m_lblLocalPort = nullptr;
    QSpinBox *m_localPortSpin = nullptr;
    SwitchCheckBox *m_localGpuSwitch = nullptr;
    SwitchCheckBox *m_localAutoStartSwitch = nullptr;
    QString m_localStatusDetailZh;
    QString m_localStatusDetailEn;
    QString m_localDownloadStage;
    qint64 m_localDownloadReceived = 0;
    qint64 m_localDownloadTotal = -1;
    void updateTranslationSourceUi();
    void refreshLocalModelList(const QString &preferredFileName = QString());
    void refreshLocalModelUi();
    void onLocalModelActionClicked();
    void onLocalModelSelected(int index);
    void onLocalModelRefreshClicked();
    void onLocalModelOpenDirClicked();
    QJsonObject localModelStateJson(const AppConfig &config) const;

    // —— 翻译分组：图片翻译与视觉模型 (VLM) ——
    QLabel *m_grpVlm = nullptr;
    QLabel *m_lblVlmStatus = nullptr;
    QLabel *m_vlmStatusLabel = nullptr;
    QPushButton *m_vlmActionBtn = nullptr;
    QLabel *m_lblVlmModelFile = nullptr;
    QComboBox *m_vlmModelCombo = nullptr;
    QPushButton *m_vlmRefreshBtn = nullptr;
    QPushButton *m_vlmOpenDirBtn = nullptr;
    QLabel *m_lblVlmWorkshop = nullptr;
    QPushButton *m_openWorkshopFromSettingsBtn = nullptr;
    QString m_vlmStatusDetailZh;
    QString m_vlmStatusDetailEn;
    QString m_vlmDownloadStage;
    qint64 m_vlmDownloadReceived = 0;
    qint64 m_vlmDownloadTotal = -1;
    void buildVlmSettingsCard(QVBoxLayout *groups);
    void applyVlmLanguage();
    void refreshVlmModelList(const QString &preferredFileName = QString());
    void refreshVlmModelUi();
    void onVlmModelActionClicked();
    void onVlmModelSelected(int index);
    void onVlmModelRefreshClicked();
    void onVlmModelOpenDirClicked();

    // —— 翻译分组：请求参数 ——
    QLabel *lblPort = nullptr;
    QSpinBox *portEdit = nullptr;
    QLabel *lblTemp = nullptr;
    QDoubleSpinBox *tempSpin = nullptr;
    QLabel *lblCtx = nullptr;
    QSpinBox *contextSpin = nullptr;
    QLabel *lblRetry = nullptr;
    QSpinBox *retrySpin = nullptr;
    QLabel *lblTimeout = nullptr;
    QSpinBox *timeoutSpin = nullptr; // 秒；配置里存毫秒
    QLabel *lblConcurrency = nullptr;
    QSpinBox *concSpin = nullptr; // XUAT 并发请求数
    QLabel *lblBatchLines = nullptr;
    QSpinBox *batchSpin = nullptr; // 每请求打包行数
    SwitchCheckBox *m_streamSwitch = nullptr; // 「流式传输」：翻译、AnonAgent 与测试按钮共用

    // —— 翻译分组：提示词 ——
    QLabel *lblSysPrompt = nullptr;
    QTextEdit *systemPromptEdit = nullptr;
    QCheckBox *chkLockSysPrompt = nullptr; // 锁定后读配置不覆盖提示词

    // —— 翻译分组：术语与词典 ——
    QLabel *lblGlossary = nullptr;
    QCheckBox *chkGlossary = nullptr;
    QComboBox *glossaryCombo = nullptr; // 术语表路径 + 最近用过的历史
    QPushButton *btnSelectGlossary = nullptr;
    QPushButton *btnOpenAuto = nullptr; // 打开游戏的自动翻译缓存
    QPushButton *editGlossaryBtn = nullptr;
    QLabel *lblGlossaryPrompt = nullptr;
    QComboBox *glossaryPromptCombo = nullptr; // 内置术语表（galgame/adult/standard，只读，注入提示词）
    QLabel *lblDictionary = nullptr;
    QCheckBox *chkDictionary = nullptr; // 启用词典（导入 + 内置，启动游戏时编译）
    QComboBox *dictionaryCombo = nullptr; // 导入词典文件路径
    QPushButton *btnSelectDictionary = nullptr;
    QPushButton *btnOpenDictionary = nullptr;
    QPushButton *editDictionaryBtn = nullptr;
    QLabel *lblGlossarySeed = nullptr;
    QComboBox *glossarySeedCombo = nullptr; // 内置词典（galgame/adult/standard）

    // —— 翻译分组：游戏字体 ——
    QLabel *lblFontName = nullptr;
    QComboBox *fontNameCombo = nullptr; // 默认内置 Maple
    QPushButton *fontInstallBtn = nullptr; // 管理员安装内置字体
    QCheckBox *chkAdminFont = nullptr; // 只读状态勾：已获管理员权限/内置字体已装入系统
    void updateFontAdminState();

    // —— AnonAgent 分组 ——
    CollapsibleSection *m_agentSettings = nullptr;
    QLabel *m_grpAgentApi = nullptr, *m_grpAgentParams = nullptr; // 模型接口 / 请求参数
    QLabel *m_agentLabels[7] = {}; // 地址 / 密钥 / 模型 / 上下文窗口 / 温度 / 超时 / 接口格式
    QLineEdit *m_agentAddress = nullptr;
    QLineEdit *m_agentKey = nullptr;
    QComboBox *m_agentModel = nullptr; // 可手填，也可「拉取列表」
    QComboBox *m_agentWindowCombo = nullptr;  // 128K / 256K / 1M / 自定义
    QSpinBox *m_agentWindowCustom = nullptr;  // 自定义窗口，单位 K；仅选「自定义」时可见
    QDoubleSpinBox *m_agentTemperature = nullptr;
    QSpinBox *m_agentTimeout = nullptr;
    QCheckBox *m_agentSendTemperature = nullptr;
    SwitchCheckBox *m_agentVision = nullptr;
    QLabel *m_lblAgentReasoning = nullptr;
    QComboBox *m_agentReasoningCombo = nullptr;
    QComboBox *m_agentFormatCombo = nullptr; // data = llm::formatKey

    // —— 通用（外观 / 关于）/ 底部操作行 ——
    CollapsibleSection *m_generalSettings = nullptr;
    QLabel *m_appearanceTitle = nullptr;
    QLabel *m_lblTheme = nullptr;
    QPushButton *themeBtn = nullptr;
    QLabel *m_lblLanguage = nullptr;
    QPushButton *langBtn = nullptr;
    QLabel *m_networkTitle = nullptr; // 「网络」卡片：代理模式；选「自定义代理」时多出类型与地址两行
    QLabel *m_lblProxy = nullptr, *m_lblProxyType = nullptr, *m_lblProxyAddress = nullptr;
    QComboBox *m_proxyMode = nullptr; // data = none / system / custom
    QComboBox *m_proxyType = nullptr; // data = http / socks5
    QLineEdit *m_proxyAddress = nullptr;
    void applyProxy(); // 界面上的代理设置 → 进程级代理（即时生效），并按模式显示 / 收起自定义两行
    QWidget *m_updateGroup = nullptr; // 「关于」卡片
    QLabel *m_aboutTitle = nullptr;
    QLabel *m_versionLabel = nullptr;
    QLabel *m_githubLink = nullptr;
    QPushButton *m_checkUpdateButton = nullptr;
    QLabel *m_updateStatusLabel = nullptr;
    UpdateChecker *m_updater = nullptr;
    QPushButton *testBtn = nullptr;
    QPushButton *loadBtn = nullptr;
    QPushButton *exportBtn = nullptr;
    QPushButton *saveBtn = nullptr;

    // —— 运行日志页 ——
    QPlainTextEdit *logArea = nullptr; // 只读，超出 2000 行自动丢最早的
    QStringList m_pendingLogHtml;
    QTimer *m_logFlushTimer = nullptr;
};
