// 主窗口：四个标签页（启动|控制 / AnonAgent / 设置 / 运行日志）、主题与语言切换、服务与后台生命周期
#include "app_ui/MainWindow.h"
#include "app_ui/AgentPage.h"
#include "app_ui/CheatCenterWindow.h"
#include "app_ui/GameLauncherWidget.h"
#include "app_ui/SettingsPage.h"
#include "detail/MainWindowInternal.h"
#include "foundation/AppPaths.h"
#include "foundation/LogManager.h"
#include "foundation/ShutdownDiagnostics.h"
#include "gamedata/GameDataIndex.h"
#include "memory/MemoryCheatEngine.h"
#include "mtool/MToolTranslationStore.h"
#include "session/GameSessionCoordinator.h"
#include "session/SessionOrchestrator.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/PageScaffold.h"
#include "ui_kit/SegmentedTabBar.h"
#include "ui_kit/Theme.h"
#include "ui_kit/ThemeOverlays.h"

#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <memory>
#include <utility>
#include <windows.h>

using namespace mainwindow_detail;

MainWindow::MainWindow(QWidget *owner)
    : QMainWindow(owner)
{
    setMinimumSize(500, 600);
    resize(minimumWidth(), 800);
    if (qEnvironmentVariable("ANONGAMETOOLS_DISABLE_FILE_LOG") != QLatin1String("1")) {
        LogManager::instance().enableFileLogging(agt::paths::logsDir());
    }

    m_sessions = new GameSessionCoordinator(server = new TranslationServer(this), this);
    m_mtoolStore = new MToolTranslationStore(this);
    m_gameDataIndex = new gamedata::GameDataIndex(this);
    wireDataStoreSignals();

    m_localModel = new LocalModelServer(this);
    if (server && m_localModel) server->setLocalModelApiKeyProvider(m_localModel->apiKeyProvider());
    m_localVlmModel = new LocalModelServer(this);
    m_localVlmModel->setPortOverride(LocalModelServer::defaultVlmPort(AppConfig{}));
    m_memCheat = new MemoryCheatEngine(this);
    initSessionOrchestrator();
    connect(m_sessions, &GameSessionCoordinator::startServerRequested, this, &MainWindow::startService);
    connect(m_sessions, &GameSessionCoordinator::stopServerRequested, this, &MainWindow::stopService);
    wireLocalModelSignals();

    buildWindow();
    wireAddressMemory();
    wireUpdateChecker();

    m_logFlushTimer = new QTimer(this);
    m_logFlushTimer->setSingleShot(true);
    m_logFlushTimer->setInterval(32);
    connect(m_logFlushTimer, &QTimer::timeout, this, &MainWindow::flushPendingLogs);
    connect(&LogManager::instance(), &LogManager::newLogAvailable, this, &MainWindow::appendLogLine);
    connect(&LogManager::instance(), &LogManager::logsCleared, this, [this]() {
        m_pendingLogHtml.clear();
        if (m_logFlushTimer) m_logFlushTimer->stop();
        if (logArea) logArea->clear();
    });
    connect(server, &TranslationServer::serverStarted, this, [this] { toggleControls(true); });
    connect(server, &TranslationServer::serverStopped, this, [this]() {
        shutdownDiagnostic("serverStopped UI callback enter");
        toggleControls(false);
        if (!m_isClosing && m_sessions->hasEnabledOwner())
            QTimer::singleShot(0, this, [this] { if (!m_isClosing && m_sessions->hasEnabledOwner()) startService(); });
        shutdownDiagnostic("serverStopped UI callback exit");
    });

    restoreSettings();
    applyTheme(m_isDarkTheme);

    auto heartbeat = std::make_shared<QElapsedTimer>();
    heartbeat->start();
    auto *pulse = new QTimer(this);
    pulse->setInterval(250);
    connect(pulse, &QTimer::timeout, this, [heartbeat]() {
        const qint64 gap = heartbeat->restart();
        if (gap > 1000) shutdownDiagnostic(QStringLiteral("UI heartbeat delayed=%1ms").arg(gap));
    });
    pulse->start();
    shutdownDiagnostic("MainWindow ready; UI heartbeat active");

    if (qEnvironmentVariable("ANONGAMETOOLS_DISABLE_STARTUP_SWEEP") != QLatin1String("1")) {
        QTimer::singleShot(0, this, [this]() {
            if (m_isClosing) return;
            m_startupSweepWatcher = new QFutureWatcher<agt::session::SweepReport>(this);
            QPointer<MainWindow> self(this);
            connect(m_startupSweepWatcher, &QFutureWatcher<agt::session::SweepReport>::finished, this, [self]() {
                if (!self || self->m_isClosing || !self->m_startupSweepWatcher) return;
                const agt::session::SweepReport rep = self->m_startupSweepWatcher->result();
                if (rep.totalCleanedCount() > 0) {
                    LogManager::instance().addLog(
                        self->t("🧹 启动自愈清理完成：挂载 %1 / 联接 %2 / 运行时 %3 / 更新残留 %4 / 推理暂存 %5 / 浏览器缓存 %6 (%7)",
                                "🧹 Startup sweep: mounts=%1, junctions=%2, runtime=%3, updates=%4, llm=%5, browserCaches=%6 (%7)")
                            .arg(rep.mountsRecovered)
                            .arg(rep.junctionsRemoved)
                            .arg(rep.staleRuntimeRemoved)
                            .arg(rep.tempUpdateRemoved)
                            .arg(rep.llamaStagingRemoved)
                            .arg(rep.browserCacheDirsPruned)
                            .arg(formatByteSize(rep.browserCacheBytesFreed)));
                }
                self->refreshOrphanCacheSummaryAsync();
            });
            m_startupSweepWatcher->setFuture(
                agt::session::StartupSweeper::runAsync(agt::session::StartupSweeper::defaultConfig()));
        });
    }
}

MainWindow::~MainWindow()
{
    m_isClosing = true;
    if (m_startupSweepWatcher) {
        m_startupSweepWatcher->disconnect(this);
        if (m_startupSweepWatcher->isRunning()) m_startupSweepWatcher->waitForFinished();
    }
    const auto bgWatchers = std::exchange(m_bgWatchers, {});
    for (const auto &w : bgWatchers) {
        if (!w) continue;
        w->disconnect(this);
        if (w->isRunning()) w->waitForFinished();
    }
    if (m_orchestrator) m_orchestrator->shutdownSync();
    if (m_agentPage) m_agentPage->controller().shutdownSync();
    if (m_memCheat) m_memCheat->detach();
    if (server) {
        server->setTranslationRecorder(nullptr);
        server->setLocalModelApiKeyProvider(nullptr);
        if (m_isServerRunning || server->isRunning() || server->isStarting() || server->isStopping()) {
            server->stopServer();
        }
    }
    if (m_mtoolStore) m_mtoolStore->flushRecordingSync();
    if (m_localModel) m_localModel->stopSync(3000);
    if (m_localVlmModel) m_localVlmModel->stopSync(3000);
    LogManager::instance().disableFileLogging();
}

QString MainWindow::t(const char *chinese, const char *english) const
{
    return agt::uikit::I18nManager::text(m_currentLang, chinese, english);
}

void MainWindow::switchLanguage()
{
    const int nextLang = (m_currentLang == 1) ? 0 : 1;
    agt::uikit::I18nManager::instance().setLanguage(nextLang);
    fadeFromWindow(this);
}

void MainWindow::changeEvent(QEvent *event)
{
    if (event && event->type() == QEvent::LanguageChange) {
        const int target = agt::uikit::I18nManager::instance().language();
        if (m_currentLang != target) {
            m_currentLang = target;
            if (m_orchestrator) m_orchestrator->setLanguage(m_currentLang);
            syncWindowLanguageTexts();
            syncGameDataStatusUi();
            if (server) server->updateConfig(getUiConfig());
        }
    }
    QMainWindow::changeEvent(event);
}

void MainWindow::syncWindowLanguageTexts()
{
    setWindowTitle(QStringLiteral("anonGameTools"));
    if (m_tabs && m_launchStack) {
        m_tabs->setTabText(0, m_launchStack->currentWidget() == m_cheatCenter ? t("控制", "Control") : t("启动", "Launch"));
        m_tabs->setTabText(1, QStringLiteral("AnonAgent"));
        m_tabs->setTabText(2, t("设置", "Settings"));
        m_tabs->setTabText(3, t("运行日志", "Log"));
    }
}

void MainWindow::applyLanguage()
{
    syncWindowLanguageTexts();
    if (m_launcher) m_launcher->setLanguage(m_currentLang);
    if (m_agentPage) m_agentPage->updateLanguage(m_currentLang);
    if (m_cheatCenter) m_cheatCenter->updateLanguage(m_currentLang);
    if (m_settingsPage) m_settingsPage->applyLanguage(m_currentLang, m_isDarkTheme);
}

void MainWindow::switchTheme()
{
    applyTheme(!m_isDarkTheme);
    fadeFromWindow(this);
}

void MainWindow::applyTheme(bool dark)
{
    Theme::apply(dark);
    m_isDarkTheme = dark;
    if (m_settingsPage) m_settingsPage->applyThemeVisuals(dark, m_currentLang);
}

void MainWindow::buildWindow()
{
    auto *central = new QWidget(this);
    auto *rootLayout = new QVBoxLayout(central);
    rootLayout->setContentsMargins(0, 8, 0, 0);
    rootLayout->setSpacing(0);
    m_tabs = new SegmentedTabWidget(central);
    m_tabs->setDocumentMode(true);
    m_tabs->tabBar()->setDrawBase(false);
    m_tabs->tabBar()->setExpanding(false);
    rootLayout->addWidget(m_tabs, 1);
    setCentralWidget(central);

    buildLauncherTab(m_tabs);
    connect(m_launchStack, &QStackedWidget::currentChanged, this, [this] {
        m_tabs->setTabText(0, m_launchStack->currentWidget() == m_cheatCenter ? t("控制", "Control") : t("启动", "Launch"));
    });

    m_agentPage = new AgentPage(m_tabs);
    m_tabs->addTab(m_agentPage, QString());
    connect(m_agentPage, &AgentPage::demosaicModulesChanged, m_launcher, &GameLauncherWidget::updateDeployStatus);
    connect(&m_agentPage->controller(), &UnityAgentController::gameSpeedSynced, this, [this](double scale) {
        if (m_cheatCenter) m_cheatCenter->syncSpeedDisplay(scale);
    });
    m_agentPage->controller().setAppHost({[this] { return agentAppState(); },
                                          [this](const QString &tool, const QJsonObject &args) { return applyAgentAppTool(tool, args); },
                                          m_memCheat,
                                          [this](const QString &tool, const QJsonObject &args, std::function<void(const QJsonObject &)> done) {
                                              applyAgentAppToolAsync(tool, args, std::move(done));
                                          }});

    m_settingsPage = new SettingsPage(m_tabs);
    m_tabs->addTab(m_settingsPage, QString());
    m_agentPage->setBilingualSettingLabel([this](const QString &key, QJsonValue &value, int lang) {
        return m_settingsPage ? m_settingsPage->settingLabelForKey(key, value, lang) : QString();
    });
    wireSettingsPageSignals();

    buildLogTab(m_tabs);
    wireLiveConfigPush();
    wireSessionSignals();
}

QWidget *MainWindow::buildLauncherTab(QTabWidget *tabs)
{
    m_launcher = new GameLauncherWidget(tabs);
    m_launcherScroll = new QScrollArea(tabs);
    m_launcherScroll->setObjectName(QStringLiteral("launcherScroll"));
    m_launcherScroll->setWidget(m_launcher);
    m_launcherScroll->setWidgetResizable(true);
    m_launcherScroll->setFrameShape(QFrame::NoFrame);
    m_launcherScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    m_launchStack = new QStackedWidget(tabs);
    m_launchStack->setObjectName(QStringLiteral("launchStack"));
    m_launchStack->addWidget(m_launcherScroll);
    tabs->addTab(m_launchStack, QString());
    return m_launchStack;
}

QWidget *MainWindow::buildLogTab(QTabWidget *tabs)
{
    QVBoxLayout *pageLayout = nullptr;
    QWidget *page = agt::uikit::createSurfacePage(tabs, QStringLiteral("logPage"), &pageLayout);
    logArea = new QPlainTextEdit(page);
    logArea->setObjectName(QStringLiteral("logView"));
    logArea->setReadOnly(true);
    logArea->setUndoRedoEnabled(false);
    logArea->setMinimumHeight(150);
    logArea->document()->setMaximumBlockCount(2000);
    logArea->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(logArea, &QPlainTextEdit::customContextMenuRequested, this, &MainWindow::showLogMenu);
    pageLayout->addWidget(logArea);
    tabs->addTab(page, QString());
    connect(tabs, &QTabWidget::currentChanged, this, [this, tabs, page](int index) {
        if (tabs->widget(index) == page) {
            flushPendingLogs();
            logArea->verticalScrollBar()->setValue(logArea->verticalScrollBar()->maximum());
        }
    });
    return page;
}

void MainWindow::wireLiveConfigPush()
{
    m_livePush = new QTimer(this);
    m_livePush->setSingleShot(true);
    m_livePush->setInterval(300);
    connect(m_livePush, &QTimer::timeout, this, [this] {
        const AppConfig config = getUiConfig();
        syncLogRedactionSecrets();
        if (m_isServerRunning && server) server->updateConfig(config);
        applyAgentConfig(config);
    });
    connect(m_settingsPage, &SettingsPage::settingsChanged, m_livePush, qOverload<>(&QTimer::start));
}

void MainWindow::setSpeedHotkeys(bool enabled)
{
    const auto hwnd = HWND(winId());
    const UINT keys[] = {VK_UP, VK_DOWN, '0'};
    for (int i = 0; i < 3; ++i) {
        UnregisterHotKey(hwnd, 0x5501 + i);
        if (enabled) RegisterHotKey(hwnd, 0x5501 + i, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, keys[i]);
    }
}

bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
    const auto *msg = static_cast<MSG *>(message);
    if (msg->message == WM_HOTKEY && m_cheatCenter && msg->wParam >= 0x5501 && msg->wParam <= 0x5503) {
        m_cheatCenter->stepSpeed(msg->wParam == 0x5501 ? 1 : msg->wParam == 0x5502 ? -1 : 0);
        return true;
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}

void MainWindow::closeEvent(QCloseEvent *close)
{
    close->accept();
    if (std::exchange(m_isClosing, true)) return;
    if (m_orchestrator) m_orchestrator->setClosing(true);
    ConfigManager::saveConfig(getUiConfig());
    if (m_orchestrator) m_orchestrator->shutdownSync();
    setSpeedHotkeys(false);
    if (m_agentPage) m_agentPage->controller().shutdownSync();
    if (m_memCheat) m_memCheat->detach();
    if (m_localModel) m_localModel->stopSync(3000);
    if (m_localVlmModel) m_localVlmModel->stopSync(3000);
    if (m_cheatCenter && m_cheatCenter->isSessionConnected() && m_cheatCenter->bridge()) {
        m_cheatCenter->bridge()->restoreSpeedSync(1500);
    }
}
