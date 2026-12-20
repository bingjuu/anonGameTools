#pragma once
#include <QWidget>
#include <QDateTime>
#include <QTimer>
#include <QHash>
#include <QCheckBox>
#include <QLineEdit>
#include <QPointer>
#include <QProcessEnvironment>
#include <QFutureWatcher>
#include <QLabel>
#include <functional>
#include "bridge_spi/BridgeTypes.h"
#include "foundation/ConfigManager.h"
#include "detect/EngineDetector.h"
class QLabel;
class QPushButton;
class QVBoxLayout;
class QCheckBox;
class QLineEdit;
class QFrame;
class QGridLayout;
namespace deployment { struct InjectionFailure; }

// ==========================================
// 启动页（MTool 式）：拖入游戏 exe → 引擎检测 → 按勾选部署 → 启动
// 作为主窗口「启动」标签页；游戏控制台为独立非模态窗口。
// ==========================================

class GameLauncherWidget : public QWidget
{
    Q_OBJECT
    friend class TestDeployment; // 单测读取私有 m_engineLabel 并调用 updateEngineLabel
    friend class TestEngineDetector; // 单测验证多引擎控件显隐
    friend class TestUiStartup;  // 单测设置 m_exePath 触发启动钩子
    friend class TestUiKit;      // 单测验证切语言零重扫
    friend class TestWave3AsyncUi; // 单测校验析构排空后台部署 watcher
public:
    explicit GameLauncherWidget(QWidget *parent = nullptr);
    ~GameLauncherWidget() override;

    // 按钮点击与测试共用的唯一入口：校验 → 按勾选幂等部署 → 启动游戏
    void launchGame(const QString &exePath);
    void setLaunchConfig(const AppConfig &config) { m_launchConfig = config; } // 部署与启动用的配置（主窗口在 aboutToLaunch 中注入）
    using BeforeLaunchProgress = std::function<void(const QString &zh, const QString &en)>;
    using BeforeLaunchDone = std::function<void(bool ok, const QString &errZh, const QString &errEn)>;
    using BeforeLaunchHook = std::function<void(const AppConfig &launchConfig,
                                                const BeforeLaunchProgress &progress,
                                                BeforeLaunchDone done)>;
    void setBeforeLaunchHook(BeforeLaunchHook hook) { m_beforeLaunchHook = std::move(hook); }
    using NonUnityLaunchHandler = std::function<bool(const engine::EngineProfile &profile,
                                                     bool translationEnabled,
                                                     bool demosaicEnabled,
                                                     qint64 *pidOut,
                                                     QString *errZh,
                                                     QString *errEn)>;
    void setNonUnityLaunchHandler(NonUnityLaunchHandler handler) { m_nonUnityLaunchHandler = std::move(handler); }
    void updateNonUnityPid(qint64 newPid); // Web CDP legacy NW.js 重启回退时无缝切换追踪 PID
    bool isBusy() const { return m_busy; }   // 忙 = 「启动游戏」按钮禁用（部署 / 启动中或游戏运行中）
    bool isPlaying() const { return m_busy && m_phase == Phase::Playing; }   // 忙且游戏已进入正常游玩
    bool isGameDirRunning(const QString &gameDir) const;
    QString gameExePath() const { return m_exePath; } // 运行面板/语言写入定位游戏用
    const engine::EngineProfile &engineProfile() const { return m_engineProfile; }
    qint64 processId() const { return m_pid; }
    QString sessionId() const { return m_session.sessionId; }
    QString sessionToken() const { return m_session.token; }
    QString translationToken() const { return m_translationToken; } // 独立翻译令牌：不授予 Bridge 控制权
    QString sessionRuntime() const { return m_session.runtime; }
    QString handshakePath() const { return m_handshakePath; }
    QList<QPair<QString, int>> saveDirs() const { return m_saveDirs; } // 当前存档面板的 {路径, 条目数}（Agent 工具用）
    // Agent 应用状态：部署开关、磁盘上已部署项、去马赛克模块 {current, available}、engine、runtime（未选有效游戏时为空）
    QJsonObject deployState() const;
    void setDeployOption(const QString &component, bool on); // bepinex / xuat / demosaic / cheat：同点击开关

    // 纯逻辑：多引擎目标校验（.exe / .html / .htm）与旧 Unity *_Data 校验兼容包装
    static bool validateGameTarget(const QString &targetPath);
    static bool validateGameExe(const QString &exePath);
    static bool isUnrealShippingExePath(const QString &exePath);
    static void formatInjectionFailure(const deployment::InjectionFailure &failure, QString *zhOut, QString *enOut);
    void updateDeployStatus();                // 依据 m_exePath 刷新各部署项 ✓/✗ 与去马赛克模块行（Agent 改模块后也调用）
    void setLanguage(int language);           // 0 = English，1 = 中文；仅原地重译，绝不重新扫描磁盘
    void setMToolStatus(int fileCount, quint64 entryCount);
    [[nodiscard]] int scanCountForTest() const { return m_scanCount; }

signals:
    void engineDetected(const engine::EngineProfile &profile);
    void mtoolImportRequested(const QString &gameDir);
    void mtoolClearRequested(const QString &gameDir);
    void offlineWorkshopRequested(const engine::EngineProfile &profile);
    void aboutToLaunch(const QString &gameDir, bool xuat); // 部署前发出（同步直连），主窗口落盘当前 UI 配置；xuat = 本次部署/启用 XUAT
    void gameLaunched();                      // 游戏进程成功拉起
    void nonUnityGameLaunched(const engine::EngineProfile &profile, qint64 pid);
    void nonUnityPidRedirected(qint64 oldPid, qint64 newPid); // Unreal 根引导器无缝切换到 Shipping 主进程
    void bridgeSessionReady(const GameSession &session); // Bridge 握手已匹配当前 PID/runtime
    void gameFinished(int exitCode);          // 游戏退出（PID 轮询发现）
    void launchFailed(const QString &reason); // 校验/部署/启动失败
    void controlSessionDetached();
    void translationSessionStarted(const QString &sessionId, qint64 pid, bool enabled, bool xuat); // enabled = 本次启动的翻译初值；xuat = 本次启用了 XUAT
    void gameSessionEnded(const QString &sessionId, qint64 pid);

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void startClicked();
    void releasePolling(); // Playing 阶段放弃旧轮询，允许直接切换新游戏
    void prepareGame(const QString &exePath); // 拖入/选择：仅检测与状态展示，不启动
    void launchNonUnityGame(const engine::EngineProfile &profile);
    void continueNonUnityLaunch(const engine::EngineProfile &profile, quint64 gen);
    void startUnityDeployAsync(const QString &gameDir, bool bepinexBlocked, quint64 gen);
    void finishInteropRestart(quint64 gen);
    void ensurePollConnected();
    void updateFamilyOptionsUi();
    QStringList selectedDemosaicModules() const;
    void updateEngineLabel(const QString &exePath); // 选择后检测引擎/架构并扫描存档
    void refreshEngineLabelText();                  // 仅按已缓存结果原地重译引擎标签（0 磁盘 I/O）
    void updateSavePanel(const QString &exePath);   // 选择后异步扫描存档位置
    void renderSavePanel(const QStringList &dirs);  // 回填扫描结果（UI 线程）
    void rebuildSavePanelFromCache();               // 仅按 m_saveDirs 缓存原地重译存档列表（0 磁盘 I/O）
    QProcessEnvironment buildUnityLaunchEnvironment() const;
    bool startGameProcess(const QString &program, const QString &workDir, qint64 *pid);
    void checkBridgeHandshake();
    void trackPlayingSession();
    void newControlIdentity(bool il2cpp);
    void syncRepairButtons(); // 一键清理 / 还原：跟随「启动游戏」可点状态；还原另需该游戏已有备份
    QString effectiveGameDir() const;

    QString t(const char *chinese, const char *english) const;
    void showStatus(const QString &chinese, const QString &english, const char *tone = "secondary"); // 记两种语言，切语言时重显
    void reportFailure(const QString &chinese, const QString &english); // 红字状态 + 运行日志 + launchFailed
    void refreshDropLabel(); // 未选游戏 = 提示文案，否则 = 当前游戏路径
    void refreshMToolRowText();

    int m_lang = 1;
    int m_scanCount = 0;
    QString m_monoArch;
    enum class SavePanelState : uint8_t { Hint = 0, Scanning, Ready };
    SavePanelState m_savePanelState = SavePanelState::Hint;
    int m_mtoolFileCount = 0;
    quint64 m_mtoolEntryCount = 0;
    QWidget *m_mtoolRow = nullptr;
    QLabel *m_mtoolStatus = nullptr;
    QPushButton *m_mtoolImportBtn = nullptr;
    QPushButton *m_mtoolClearBtn = nullptr;
    QPushButton *m_offlineWorkshopBtn = nullptr;
    QList<QPair<QString, int>> m_saveDirs;
    QLabel *m_dropLabel = nullptr;
    QLabel *m_engineLabel = nullptr;
    QLabel *m_warningLabel = nullptr;
    QWidget *m_optGroup = nullptr;
    QLabel *m_optTitle = nullptr;
    QLabel *m_saveTitle = nullptr;
    QLabel *m_note = nullptr;
    QLabel *m_moduleTitle = nullptr;
    QPointer<QLabel> m_saveHint;   // 未选游戏时存档卡片的说明（选游戏后被扫描结果替换并删除）
    QWidget *m_deployRow[4] = {};
    QFrame *m_deploySep[3] = {};
    QLabel *m_deployName[4] = {};  // 部署项名称：窄窗口折行让位
    QLabel *m_deployState[4] = {}; // 部署状态：短文案，始终完整显示
    QString m_statusText[2];       // m_status 当前文案 [English, 中文]
    const char *m_statusTone = "secondary";
    QCheckBox *m_chkBepInEx = nullptr;
    QCheckBox *m_chkXUAT = nullptr;
    QCheckBox *m_chkDemosaic = nullptr;
    QCheckBox *m_chkCheat = nullptr;
    QWidget *m_cheatOptions = nullptr;  // 作弊支持子选项行（可选 RuntimeUnityEditor）
    QCheckBox *m_chkRue = nullptr;      // RuntimeUnityEditor (F12)，默认关闭以消除每帧开销
    QWidget *m_prompt[2] = {};          // 已装不兼容版本的提示行（[0] BepInEx / [1] XUAT）：提示 + 「一键清理」
    QLabel *m_promptText[2] = {};
    QPushButton *m_cleanBtn[2] = {};
    QWidget *m_restoreRow = nullptr;    // 「还原」行（卡片末行）：所选游戏有备份且未在部署/运行时可点
    QLabel *m_restoreName = nullptr;
    QPushButton *m_restoreBtn = nullptr;
    QHash<QString, int> m_runningDirs; // 本工具启动、仍在运行的游戏目录（小写规范路径 → 进程数）：这些目录不可「还原」
    QWidget *m_demosaicModules = nullptr;   // 「模块」行：当前运行时可选去马赛克模块（prepareGame 时重建）
    QGridLayout *m_demosaicGrid = nullptr;
    QPushButton *m_startBtn = nullptr;
    QLabel *m_status = nullptr;
    QWidget *m_saveGroup = nullptr;
    QVBoxLayout *m_saveListLayout = nullptr;
    QString m_exePath;
    QString m_launchPath;
    engine::EngineProfile m_engineProfile;
    bool m_launchTranslationEnabled = false;
    bool m_launchXuat = false; // 本次启动部署/启用 XUAT（勾选且不是其它版本）
    AppConfig m_launchConfig;
    QTimer m_pollTimer;   // 游戏进程存活轮询（startDetached 后游戏独立于本工具存活）
    QTimer m_handshakeTimer;
    enum class Phase { Deploy, InteropFirstRun, Playing }; // InteropFirstRun=IL2CPP 首启生成组件
    Phase m_phase = Phase::Deploy;
    int m_ticks = 0;      // 轮询计数（2s/tick）
    qint64 m_pid = 0;
    GameSession m_session;
    QString m_translationToken;
    QString m_handshakePath;
    bool m_busy = false;
    bool m_pollConnected = false;
    bool m_unrealPidRedirected = false;
    QDateTime m_launchStartedUtc;
    bool m_injectionFailureReported = false;
    bool m_chainloaderConfirmed = false;
    bool m_handshakeDiagLogged = false;
    QDateTime m_lastHandshakeDiagCheckUtc;
    quint64 m_launchGen = 0;
    QList<QPointer<QFutureWatcherBase>> m_bgWatchers;
    BeforeLaunchHook m_beforeLaunchHook;
    NonUnityLaunchHandler m_nonUnityLaunchHandler;
};
