#pragma once
// anonGameTools 主窗口：启动 / AnonAgent / 设置 / 运行日志四页。
// 实现拆分：
// - MainWindow.cpp（窗口骨架、主题/语言/服务生命周期、日志批刷、热键与关闭收尾，<= 400 行）
// - SettingsPage.{h,cpp} + SettingsSchema.cpp（声明式设置页与中英文案/悬停说明）
// - MainWindow_SettingsActions.cpp（配置读写、代理、更新检查、按地址记忆密钥、孤儿缓存与字体安装）
// - MainWindow_Models.cpp（本地 LLM/VLM 适配器、拉取模型列表与连通性测试）
// - MainWindow_Sessions.cpp / MainWindow_Bridges.cpp / MainWindow_Agent.cpp / MainWindowGlossary.cpp
#include "detect/EngineDetector.h"
#include "llm/LlmApi.h"
#include "local_model/LocalModelServer.h"
#include "net/HttpTransport.h"
#include "session/StartupSweeper.h"
#include "translation/TranslationServer.h"
#include "ui_kit/LoadingOverlay.h"
#include <QFutureWatcher>
#include <QMainWindow>
#include <QPointer>
#include <functional>
#include <memory>

// 翻译语言下拉的存值 → XUAT 语言码（仅写游戏 ini 时用）；表外的值原样返回
QString xuatLanguageCode(const QString &value, bool target);

class AgentPage;
class CheatCenterWindow;
class GameLauncherWidget;
class GameSessionCoordinator;
class MToolDictionary;
class MToolTranslationStore;
class MemoryCheatEngine;
class QComboBox;
class QEvent;
class QPlainTextEdit;
class QScrollArea;
class QStackedWidget;
class QTabWidget;
class QTimer;
class SettingsPage;
class UpdateChecker;

namespace agt::session {
class SessionOrchestrator;
}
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
    [[nodiscard]] agt::session::SessionOrchestrator *sessionOrchestrator() const { return m_orchestrator; }
    [[nodiscard]] MToolTranslationStore *mtoolStore() const { return m_mtoolStore; }
    [[nodiscard]] gamedata::GameDataIndex *gameDataIndex() const { return m_gameDataIndex; }
    [[nodiscard]] SettingsPage *settingsPage() const { return m_settingsPage; }

    AppConfig getUiConfig() const;
    void requestModelIds(llm::ApiFormat format, const QString &base, const QString &key,
                         std::function<void(QStringList, QString error)> done);
    QJsonObject agentAppState() const;
    QJsonObject applyAgentAppTool(const QString &tool, const QJsonObject &args);
    void applyAgentAppToolAsync(const QString &tool,
                                const QJsonObject &args,
                                std::function<void(const QJsonObject &result)> done);

protected:
    void closeEvent(QCloseEvent *close) override;
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
    void changeEvent(QEvent *event) override;

private slots:
    void startService();
    void stopService();
    void testCurrentEndpoint();
    void saveSettings();
    void importSettings();
    void exportLog();
    void onInstallFontClicked();
    void refreshOrphanCacheSummaryAsync();
    void onCleanOrphanCacheClicked();
    void appendLogLine(const QString &html);
    void flushPendingLogs();
    void showLogMenu(const QPoint &pos);
    void switchTheme();
    void switchLanguage();
    void chooseGlossary();
    void openTranslationCache();
    void useChosenGlossary();
    void showGlossaryMenu(const QPoint &pos, QWidget *source);
    void openFileEditor(QComboBox *pathCombo, const char *nounZh, const char *nounEn);
    void showAddressMenu(const QPoint &pos);
    void openPresetDialog(const QString &addressBeforePlus);

private:
    friend class TestUiStartup;
    friend class TestAgentController;
    friend class TestUiKit;

    void buildWindow();
    QWidget *buildLauncherTab(QTabWidget *tabs);
    QWidget *buildLogTab(QTabWidget *tabs);
    void wireDataStoreSignals();
    void wireLocalModelSignals();
    void wireSettingsPageSignals();
    void wireUpdateChecker();
    void wireSessionSignals();
    void wireLiveConfigPush();
    void wireAddressMemory();
    void switchAddressMemory();
    void rememberAddressCredentials();

    CheatCenterWindow *ensureCheatCenter();
    void handleMToolImport(const QString &gameDir);
    void handleMToolClear(const QString &gameDir);
    void handleMToolExport(const QString &gameDir);
    void handleMToolRecordingToggled(const QString &gameDir, bool enabled);
    void handleOpenOfflineWorkshop(const engine::EngineProfile &profile);
    void syncMToolStatusUi();
    void syncGameDataStatusUi();
    void initSessionOrchestrator();
    void syncLogRedactionSecrets(const QString &extraSecret = QString()) const;
    bool applyUniversalSpeed(double multiplier, QString *errorOut = nullptr, bool showUiToast = true);
    void applyUniversalTranslation(bool enabled);
    bool launchNonUnityGame(const engine::EngineProfile &profile,
                            bool translationEnabled,
                            bool demosaicEnabled,
                            qint64 *pidOut,
                            QString *errZh,
                            QString *errEn);
    void applyResolvedUnrealPid(qint64 resolvedPid, const engine::EngineProfile &profile);
    void setSpeedHotkeys(bool enabled);

    void restoreSettings();
    void showConfig(const AppConfig &config);
    void applyAgentConfig(const AppConfig &config);
    void toggleControls(bool serviceRunning);
    void applyProxy();
    void updateFontAdminState();
    void applyTheme(bool dark);
    void applyLanguage();
    void syncWindowLanguageTexts();
    QString t(const char *chinese, const char *english) const;

    void updateTranslationSourceUi();
    void refreshLocalModelList(const QString &preferredFileName = QString());
    void refreshLocalModelUi();
    void onLocalModelActionClicked();
    void onLocalModelSelected(const QString &fileName);
    void onLocalModelRefreshClicked();
    void onLocalModelOpenDirClicked();
    QJsonObject localModelStateJson(const AppConfig &config) const;

    void refreshVlmModelList(const QString &preferredFileName = QString());
    void refreshVlmModelUi();
    void onVlmModelActionClicked();
    void onVlmModelSelected(const QString &fileName);
    void onVlmModelRefreshClicked();
    void onVlmModelOpenDirClicked();

    void testModelEndpoint(llm::ApiFormat format, const QString &address, const QString &keysCsv,
                           const QString &model, LoadingOverlay *overlay, bool toast = true);
    void fetchModelList(llm::ApiFormat format, const QString &address, const QString &keysCsv,
                        QComboBox *target, LoadingOverlay *overlay);
    void rememberGlossaryPath(const QString &path);

    int m_currentLang = 0;
    bool m_isDarkTheme = true;
    bool m_addressMemoryOn = false;
    QString m_memoryAddress;
    bool m_isServerRunning = false;
    bool m_isClosing = false;
    bool m_fontInstallBusy = false;
    bool m_orphanCleanBusy = false;

    QTimer *m_livePush = nullptr;
    TranslationServer *server = nullptr;
    LocalModelServer *m_localModel = nullptr;
    LocalModelServer *m_localVlmModel = nullptr;
    GameSessionCoordinator *m_sessions = nullptr;
    agt::session::SessionOrchestrator *m_orchestrator = nullptr;
    MToolTranslationStore *m_mtoolStore = nullptr;
    gamedata::GameDataIndex *m_gameDataIndex = nullptr;
    std::shared_ptr<const gamedata::GameDatabase> m_activeGameDatabase;
    QString m_gameDataTargetKey;
    QString m_gameDataInFlightKey;
    std::shared_ptr<MToolDictionary> m_activeMToolDict;
    QString m_mtoolGameDir;
    quint64 m_mtoolEntryCount = 0;
    MemoryCheatEngine *m_memCheat = nullptr;
    agt::net::AsyncHttpClient m_network;
    UpdateChecker *m_updater = nullptr;

    QTabWidget *m_tabs = nullptr;
    GameLauncherWidget *m_launcher = nullptr;
    CheatCenterWindow *m_cheatCenter = nullptr;
    bool m_launchTranslation = false;
    bool m_launchXuat = true;
    AgentPage *m_agentPage = nullptr;
    SettingsPage *m_settingsPage = nullptr;
    QStackedWidget *m_launchStack = nullptr;
    QScrollArea *m_launcherScroll = nullptr;
    engine::EngineProfile m_activeEngineProfile;

    QString m_localStatusDetailZh;
    QString m_localStatusDetailEn;
    QString m_localDownloadStage;
    qint64 m_localDownloadReceived = 0;
    qint64 m_localDownloadTotal = -1;

    QString m_vlmStatusDetailZh;
    QString m_vlmStatusDetailEn;
    QString m_vlmDownloadStage;
    qint64 m_vlmDownloadReceived = 0;
    qint64 m_vlmDownloadTotal = -1;

    agt::session::OrphanArtifactStats m_lastOrphanStats;
    QFutureWatcher<agt::session::SweepReport> *m_startupSweepWatcher = nullptr;
    QList<QPointer<QFutureWatcherBase>> m_bgWatchers;

    QPlainTextEdit *logArea = nullptr;
    QStringList m_pendingLogHtml;
    QTimer *m_logFlushTimer = nullptr;
};
