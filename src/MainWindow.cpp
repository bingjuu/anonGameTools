// 主窗口：四个标签页（启动|控制 / AnonAgent / 设置 / 运行日志）、语言与主题切换、游戏会话接线
// 设置页的构建与界面文案表见 MainWindowSettings.cpp，术语表编辑见 MainWindowGlossary.cpp
#include "MainWindow.h"
#include "MainWindowInternal.h"
#include "AgentPage.h"
#include "CheatCenterWindow.h"
#include "ConsolePresentation.h"
#include "GameDataIndex.h"
#include "GameLauncherWidget.h"
#include "GameSessionCoordinator.h"
#include "LogManager.h"
#include "MToolTranslationStore.h"
#include "MemoryCheatEngine.h"
#include "NativeSpeedhack.h"
#include "NativeTextBridge.h"
#include "RenPyBridge.h"
#include "RgssLiveBridge.h"
#include "SegmentedTabBar.h"
#include "ShutdownDiagnostics.h"
#include "SwitchCheckBox.h"
#include "Theme.h"
#include "ThemeOverlays.h"
#include "WebCdpBridge.h"
#include <memory>
#include <utility>
#include <QCloseEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMenu>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <windows.h>

using namespace mainwindow_detail;

MainWindow::MainWindow(QWidget *owner)
    : QMainWindow(owner)
{
    setMinimumSize(500, 600); // 设置页按 500 宽排版（窄于此会挤压成对的短设置）
    resize(minimumWidth(), 800);

    // 翻译服务由游戏会话驱动：有开启翻译的会话即启动，最后一个结束即停止
    m_sessions = new GameSessionCoordinator(server = new TranslationServer(this), this);
    m_mtoolStore = new MToolTranslationStore(this);
    m_nativeSpeedhack = new NativeSpeedhack(this);
    m_gameDataIndex = new gamedata::GameDataIndex(this);
    connect(m_gameDataIndex, &gamedata::GameDataIndex::indexReady, this,
            [this](const QString &, std::shared_ptr<const gamedata::GameDatabase> db) {
                if (m_isClosing || m_gameDataTargetKey.isEmpty() || !db) return;
                const QString readyKey = gameDataKeyForDb(*db);
                if (readyKey.compare(m_gameDataTargetKey, Qt::CaseInsensitive) != 0) return;
                m_gameDataInFlightKey.clear();
                m_activeGameDatabase = db;
                if (m_agentPage) m_agentPage->controller().setGameDatabase(db);
                syncGameDataStatusUi();
                if (db->hasData()) {
                    LogManager::instance().addLog(QStringLiteral("📚 ") + db->compactSummaryText(m_currentLang).toHtmlEscaped());
                } else if (!db->warnings.isEmpty()) {
                    LogManager::instance().addLog(QStringLiteral("⚠ ") + db->warnings.first().toHtmlEscaped());
                }
            });
    server->setTranslationRecorder([store = m_mtoolStore](const std::string &src, const std::string &dst) {
        if (store) store->recordTranslationUtf8(src, dst);
    });
    connect(m_mtoolStore, &MToolTranslationStore::recordedCountChanged, this, [this](quint64) {
        syncMToolStatusUi();
    });
    connect(m_mtoolStore, &MToolTranslationStore::dictionaryReady, this,
            [this](const QString &gameDir, std::shared_ptr<MToolDictionary> dict, quint64 entryCount, const QString &error) {
                if (m_mtoolGameDir.isEmpty()) return;
                const QString normReady = MToolTranslationStore::normalizeGameDir(gameDir);
                const QString normCur = MToolTranslationStore::normalizeGameDir(m_mtoolGameDir);
                if (normReady.compare(normCur, Qt::CaseInsensitive) != 0) {
                    return;
                }
                m_mtoolGameDir = gameDir;
                m_activeMToolDict = dict;
                m_mtoolEntryCount = entryCount;
                if (server) server->setMToolDictionary(dict);
                if (m_mtoolStore) {
                    m_mtoolStore->setActiveGame(gameDir, dict, m_mtoolStore->isRecordingEnabled(gameDir));
                }
                syncMToolStatusUi();
                if (!error.isEmpty()) {
                    LogManager::instance().addLog(t("⚠ MTool JSON 加载提示：%1", "⚠ MTool JSON notice: %1").arg(error.toHtmlEscaped()));
                } else if (entryCount > 0) {
                    LogManager::instance().addLog(t("✅ MTool JSON 已就绪：%1 条词条（0ms 拦截已激活）",
                                                    "✅ MTool JSON ready: %1 entries (0ms interception active)")
                                                      .arg(entryCount));
                }
            });
    connect(m_nativeSpeedhack, &NativeSpeedhack::speedChanged, this, [this](qint64 pid, double multiplier, bool injected) {
        const bool isFallbackWeb = m_cheatCenter && m_cheatCenter->isUniversalSession()
            && m_cheatCenter->activeRuntimeFamily() == engine::RuntimeFamily::WebCdp
            && m_webCdpSpeedFallbackNative;
        const bool isNativeMem = m_cheatCenter && m_cheatCenter->isUniversalSession()
            && m_cheatCenter->activeRuntimeFamily() == engine::RuntimeFamily::NativeMemory;
        if ((isNativeMem || isFallbackWeb) && pid == m_activeNonUnityPid) {
            if (injected) {
                m_cheatCenter->setSpeedModeInfo(
                    QStringLiteral("按需 Speedhack（已激活 · %1×）").arg(multiplier, 0, 'f', 1),
                    QStringLiteral("On-demand Speedhack (active · %1×)").arg(multiplier, 0, 'f', 1),
                    true, "success");
            } else if (isFallbackWeb) {
                m_cheatCenter->setSpeedModeInfo(
                    QStringLiteral("按需 Speedhack（NW.js 无调试口，已降级原生调速）"),
                    QStringLiteral("On-demand Speedhack (NW.js no CDP port, native fallback)"),
                    true, "secondary");
            } else {
                m_cheatCenter->setSpeedModeInfo(
                    QStringLiteral("按需 Speedhack（1× 零注入）"),
                    QStringLiteral("On-demand Speedhack (0 injection at 1×)"),
                    true, "secondary");
            }
        }
    });
    m_localModel = new LocalModelServer(this);
    if (server && m_localModel)
        server->setLocalModelApiKeyProvider(m_localModel->apiKeyProvider());
    m_localVlmModel = new LocalModelServer(this);
    m_localVlmModel->setPortOverride(LocalModelServer::defaultVlmPort(AppConfig{}));
    m_memCheat = new MemoryCheatEngine(this);
    m_webCdpBridge = new WebCdpBridge(this);
    connect(m_webCdpBridge, &WebCdpBridge::logMessage, this, [](const QString &msg) {
        LogManager::instance().addLog(msg.toHtmlEscaped());
    });
    connect(m_webCdpBridge, &WebCdpBridge::connected, this, [this](const QJsonObject &caps) {
        m_webCdpSpeedFallbackNative = false;
        const QString adapter = caps.value(QStringLiteral("adapter")).toString(QStringLiteral("generic-web"));
        const QString hint = caps.value(QStringLiteral("engineHint")).toString();
        const bool isNwjsPlugin = (m_webCdpBridge && m_webCdpBridge->transportMode() == WebCdpBridge::TransportMode::NwjsPluginHttp);
        LogManager::instance().addLog(
            isNwjsPlugin
                ? t("NW.js 插件桥接已连接（免 CDP · 适配器: %1 · 引擎: %2）",
                    "NW.js plugin bridge connected (zero-CDP · adapter: %1 · engine: %2)")
                      .arg(adapter, hint.isEmpty() ? adapter : hint)
                : t("Web CDP 桥接已连接（适配器: %1 · 引擎: %2）",
                    "Web CDP bridge connected (adapter: %1 · engine: %2)")
                      .arg(adapter, hint.isEmpty() ? adapter : hint));
        if (m_cheatCenter && m_cheatCenter->isUniversalSession()
            && m_cheatCenter->activeRuntimeFamily() == engine::RuntimeFamily::WebCdp) {
            m_cheatCenter->setUniversalBridgeConnected(true);
            m_cheatCenter->setUniversalTranslationState(caps.value(QStringLiteral("translationEnabled")).toBool(), true);
        }
    });
    m_renPyBridge = new RenPyBridge(this);
    connect(m_renPyBridge, &RenPyBridge::logMessage, this, [](const QString &msg) {
        LogManager::instance().addLog(msg.toHtmlEscaped());
    });
    connect(m_renPyBridge, &RenPyBridge::connected, this, [this](const QJsonObject &caps) {
        const QString pyVer = caps.value(QStringLiteral("pythonVersion")).toString(QStringLiteral("?"));
        LogManager::instance().addLog(t("Ren'Py 桥接已连接（Python %1）",
                                        "Ren'Py bridge connected (Python %1)")
                                          .arg(pyVer));
        if (m_cheatCenter && m_cheatCenter->isUniversalSession()
            && m_cheatCenter->activeRuntimeFamily() == engine::RuntimeFamily::RenPy) {
            m_cheatCenter->setUniversalBridgeConnected(true);
            m_cheatCenter->setUniversalTranslationState(caps.value(QStringLiteral("translationEnabled")).toBool(), true);
        }
    });
    m_rgssBridge = new RgssLiveBridge(this);
    connect(m_rgssBridge, &RgssLiveBridge::hooksReadyChanged, this, [this](qint64 pid, bool ready) {
        if (pid != m_activeNonUnityPid || m_activeEngineProfile.kind != engine::EngineKind::RpgMakerRuby) return;
        if (ready) {
            LogManager::instance().addLog(t("✅ RGSS 实时翻译钩子已就绪（主线程安全点挂载完成，稳态 0ns 额外开销）",
                                            "✅ RGSS live translation hook ready (main-thread one-shot bootstrap complete, 0ns steady-state overhead)"));
        }
        if (m_cheatCenter && m_cheatCenter->isUniversalSession()
            && m_activeEngineProfile.kind == engine::EngineKind::RpgMakerRuby) {
            m_cheatCenter->setNativeLiveHookKind(ready ? CheatCenterWindow::NativeLiveHookKind::Rgss
                                                       : CheatCenterWindow::NativeLiveHookKind::None);
            m_cheatCenter->setUniversalBridgeConnected(ready);
        }
    });
    m_nativeTextBridge = new NativeTextBridge(this);
    connect(m_nativeTextBridge, &NativeTextBridge::hooksReadyChanged, this, [this](qint64 pid, bool ready) {
        if (pid != m_activeNonUnityPid
            || m_activeEngineProfile.family != engine::RuntimeFamily::NativeMemory
            || m_activeEngineProfile.kind == engine::EngineKind::RpgMakerRuby) {
            return;
        }
        if (ready) {
            LogManager::instance().addLog(t("✅ 原位文本翻译钩子已就绪（GDI / DirectWrite 原位替换，零外挂浮窗）",
                                            "✅ In-place text translation hook ready (GDI / DirectWrite in-place substitution, zero floating window)"));
        }
        if (m_cheatCenter && m_cheatCenter->isUniversalSession()
            && m_activeEngineProfile.family == engine::RuntimeFamily::NativeMemory) {
            m_cheatCenter->setNativeLiveHookKind(ready ? CheatCenterWindow::NativeLiveHookKind::NativeText
                                                       : CheatCenterWindow::NativeLiveHookKind::None);
            m_cheatCenter->setUniversalBridgeConnected(ready);
        }
    });
    if (const int swept = RenPyBridge::sweepPendingCleanups(); swept > 0) {
        LogManager::instance().addLog(t("启动恢复：已清理 %1 个遗留的 Ren'Py 临时桥接脚本",
                                        "Startup recovery: cleaned %1 leftover Ren'Py temporary bridge script(s)")
                                          .arg(swept));
    }
    if (const int sweptNw = NwjsPluginBridge::sweepPendingCleanups(); sweptNw > 0) {
        LogManager::instance().addLog(t("启动恢复：已清理并还原 %1 个遗留的 NW.js 临时桥接挂载",
                                        "Startup recovery: cleaned and restored %1 leftover NW.js temporary bridge mount(s)")
                                          .arg(sweptNw));
    }
    if (const int sweptUe4ss = Ue4ssLiveBridge::sweepPendingCleanups(); sweptUe4ss > 0) {
        LogManager::instance().addLog(t("启动恢复：已清理并还原 %1 个遗留的 UE4SS 临时翻译挂载",
                                        "Startup recovery: cleaned and restored %1 leftover UE4SS temporary translation mount(s)")
                                          .arg(sweptUe4ss));
    }
    connect(m_sessions, &GameSessionCoordinator::startServerRequested, this, &MainWindow::startService);
    connect(m_sessions, &GameSessionCoordinator::stopServerRequested, this, &MainWindow::stopService);
    connect(m_localModel, &LocalModelServer::logLine, this, [](const QString &line) {
        LogManager::instance().addLog(line.toHtmlEscaped());
    });
    connect(m_localModel, &LocalModelServer::stateChanged, this, [this](LocalModelServer::State state, const QString &detailZh, const QString &detailEn) {
        m_localStatusDetailZh = detailZh;
        m_localStatusDetailEn = detailEn;
        if (state != LocalModelServer::State::Downloading) {
            m_localDownloadStage.clear();
            m_localDownloadReceived = 0;
            m_localDownloadTotal = -1;
        }
        if (state == LocalModelServer::State::Starting || state == LocalModelServer::State::Running
            || state == LocalModelServer::State::Error) {
            refreshLocalModelList();
        }
        refreshLocalModelUi();
    });
    connect(m_localModel, &LocalModelServer::downloadProgress, this, [this](const QString &stage, qint64 received, qint64 total) {
        m_localDownloadStage = stage;
        m_localDownloadReceived = received;
        m_localDownloadTotal = total;
        refreshLocalModelUi();
    });
    connect(m_localVlmModel, &LocalModelServer::logLine, this, [](const QString &line) {
        LogManager::instance().addLog(line.toHtmlEscaped());
    });
    connect(m_localVlmModel, &LocalModelServer::stateChanged, this, [this](LocalModelServer::State state, const QString &detailZh, const QString &detailEn) {
        m_vlmStatusDetailZh = detailZh;
        m_vlmStatusDetailEn = detailEn;
        if (state != LocalModelServer::State::Downloading) {
            m_vlmDownloadStage.clear();
            m_vlmDownloadReceived = 0;
            m_vlmDownloadTotal = -1;
        }
        if (state == LocalModelServer::State::Starting || state == LocalModelServer::State::Running
            || state == LocalModelServer::State::Error) {
            refreshVlmModelList();
        }
        refreshVlmModelUi();
    });
    connect(m_localVlmModel, &LocalModelServer::downloadProgress, this, [this](const QString &stage, qint64 received, qint64 total) {
        m_vlmDownloadStage = stage;
        m_vlmDownloadReceived = received;
        m_vlmDownloadTotal = total;
        refreshVlmModelUi();
    });

    buildWindow();
    wireAddressMemory();
    m_logFlushTimer = new QTimer(this);
    m_logFlushTimer->setSingleShot(true);
    m_logFlushTimer->setInterval(32);
    connect(m_logFlushTimer, &QTimer::timeout, this, &MainWindow::flushPendingLogs);
    // 运行日志页是 LogManager 的唯一视图：新行按 32ms 合并批刷，全局清空时跟着清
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

    restoreSettings();        // 读 config.ini：语言、主题与各字段，并推给服务
    applyTheme(m_isDarkTheme); // 配置里的主题与默认相同时 restoreSettings 不会应用，这里统一应用一次
    auto heartbeat = std::make_shared<QElapsedTimer>();
    heartbeat->start();
    auto *pulse = new QTimer(this);
    pulse->setInterval(250);
    connect(pulse, &QTimer::timeout, this, [heartbeat]() {
        const qint64 gap = heartbeat->restart();
        if (gap > 1000) shutdownDiagnostic(QString("UI heartbeat delayed=%1ms").arg(gap));
    });
    pulse->start();
    shutdownDiagnostic("MainWindow ready; UI heartbeat active");
}

MainWindow::~MainWindow()
{
    m_isClosing = true;
    if (m_nativeSpeedhack) m_nativeSpeedhack->detach(0);
    restoreNonUnitySpeedSync();
    cleanupWebCdpSession();
    cleanupRenPySession();
    cleanupRgssSession();
    cleanupUe4ssSession();
    cleanupNativeTextSession();
    if (m_agentPage) m_agentPage->controller().shutdownSync();
    if (m_memCheat) m_memCheat->detach();
    if (server) {
        server->setTranslationRecorder(nullptr);
        server->setLocalModelApiKeyProvider(nullptr);
        if (m_isServerRunning || server->isRunning() || server->isStarting() || server->isStopping()) {
            server->stopServer(); // 先解绑录制回调再停翻译代理线程池，排空在途请求后再刷盘和停本地推理进程
        }
    }
    if (m_mtoolStore) m_mtoolStore->flushRecordingSync();
    if (m_localModel) m_localModel->stopSync(3000);
    if (m_localVlmModel) m_localVlmModel->stopSync(3000);
}

QString MainWindow::t(const char *chinese, const char *english) const
{
    return consoleui::text(m_currentLang, chinese, english);
}

void MainWindow::switchLanguage()
{
    m_currentLang = m_currentLang == 1 ? 0 : 1;
    applyLanguage();
    if (m_cheatCenter) m_cheatCenter->updateLanguage(m_currentLang);
    syncGameDataStatusUi();
    server->updateConfig(getUiConfig()); // 服务日志与提示随界面语言
    fadeFromWindow(this);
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
    if (!themeBtn) return; // 构造早期（按钮还没建）只换样式
    alignRightColumn(); // 样式表换了，按钮 sizeHint 随之变化
    themeBtn->setText(t(kThemeButton[dark][0], kThemeButton[dark][1]));
}

// 窗口骨架：分段标签（启动|控制 / AnonAgent / 设置 / 运行日志），设置页各分区见 MainWindowSettings.cpp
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

    // 设置页内容：右边距 14 + 常驻 6px 滚动条 = 20，三页卡片右缘同为窗口宽 − 20
    auto *settingsPage = new QWidget(central);
    settingsPage->setObjectName("pageContent");
    auto *settingsLayout = new QVBoxLayout(settingsPage);
    settingsLayout->setContentsMargins(20, 20, 14, 20);
    settingsLayout->setSpacing(12);

    buildLauncherTab(m_tabs);
    // 第一个标签随启动栈内容改名：启动器 =「启动」，游戏控制台 =「控制」
    connect(m_launchStack, &QStackedWidget::currentChanged, this, [this] {
        m_tabs->setTabText(0, m_launchStack->currentWidget() == m_cheatCenter ? t("控制", "Control") : t("启动", "Launch"));
    });
    m_agentPage = new AgentPage(m_tabs);
    m_tabs->addTab(m_agentPage, QString()); // 标签文字由 applyLanguage 设置
    connect(m_agentPage, &AgentPage::demosaicModulesChanged, m_launcher, &GameLauncherWidget::updateDeployStatus);
    connect(&m_agentPage->controller(), &UnityAgentController::gameSpeedSynced, this, [this](double scale) {
        if (m_cheatCenter) m_cheatCenter->syncSpeedDisplay(scale);
    });
    m_agentPage->controller().setAppHost({[this] { return agentAppState(); },
                                          [this](const QString &tool, const QJsonObject &args) { return applyAgentAppTool(tool, args); },
                                          m_memCheat});
    m_agentPage->controller().setWebCdpBridge(m_webCdpBridge);
    m_agentPage->controller().setRenPyBridge(m_renPyBridge);
    // set_settings 卡片的键名 = 设置页该行的标签 / 开关文字（随界面语言）；Agent 分组加「AnonAgent · 」与翻译分组的同名行区分。
    // 值按页面的写法：超时按秒、语言写名称、主题写深色 / 浅色。页面上没有的键，卡片显示原键
    m_agentPage->setSettingLabel([this](const QString &key, QJsonValue &value) {
        if (key == "Settings/timeout_ms") value = value.toDouble() / 1000;
        if (key == "Settings/language") value = value.toVariant().toInt() == 1 ? QStringLiteral("中文") : QStringLiteral("English"); // AppConfig::language：1 = 中文
        if (key == "UI/is_dark") value = value.toVariant().toBool() ? t("深色", "Dark") : t("浅色", "Light");
        for (auto [name, combo] : {std::pair{"Settings/translation_source", m_translationSourceCombo},
                                   std::pair{"Network/proxy_mode", m_proxyMode}, std::pair{"Network/proxy_type", m_proxyType},
                                   std::pair{"Agent/reasoning_effort", m_agentReasoningCombo}}) // 存值 → 下拉上的写法
            if (const int row = combo->findData(value.toString()); key == name && row >= 0) value = combo->itemText(row);
        const QHash<QString, QWidget *> rows{
            {"Settings/translation_source", m_lblTranslationSource},
            {"LocalModel/model_path", m_lblLocalModelFile}, {"LocalModel/vlm_model_path", m_lblVlmModelFile},
            {"LocalModel/port", m_lblLocalPort},
            {"LocalModel/gpu_enabled", m_localGpuSwitch}, {"LocalModel/auto_start_on_launch", m_localAutoStartSwitch},
            {"Settings/api_address", lblApiAddr}, {"Settings/api_key", lblApiKey}, {"Settings/model_name", lblModel}, {"Settings/api_format", lblApiFormat},
            {"Settings/port", lblPort}, {"Settings/temperature", lblTemp}, {"Settings/context_num", lblCtx}, {"Settings/max_retries", lblRetry},
            {"Settings/max_concurrency", lblConcurrency}, {"Settings/max_batch_lines", lblBatchLines}, {"Settings/stream", m_streamSwitch},
            {"Settings/translation_enabled", m_translationEnabled}, {"Settings/system_prompt", lblSysPrompt}, {"Settings/lock_system_prompt", chkLockSysPrompt},
            {"Settings/glossary_path", lblGlossary}, {"Settings/enable_glossary", chkGlossary}, {"Settings/glossary_prompt_seed", lblGlossaryPrompt},
            {"Settings/dictionary_path", lblDictionary}, {"Settings/enable_dictionary", chkDictionary}, {"Settings/glossary_seed", lblGlossarySeed},
            {"Settings/font_name", lblFontName}, {"Settings/language", m_lblLanguage}, {"Hijack/from_lang", lblLang}, {"Hijack/to_lang", lblDstLang},
            {"Settings/timeout_ms", lblTimeout}, {"UI/is_dark", m_lblTheme}, {"Network/proxy_mode", m_lblProxy},
            {"Network/proxy_type", m_lblProxyType}, {"Network/proxy_address", m_lblProxyAddress},
            {"Agent/api_address", m_agentLabels[0]}, {"Agent/api_key", m_agentLabels[1]}, {"Agent/model", m_agentLabels[2]},
            {"Agent/context_window", m_agentLabels[3]}, {"Agent/temperature", m_agentLabels[4]}, {"Agent/timeout_ms", m_agentLabels[5]},
            {"Agent/api_format", m_agentLabels[6]}, {"Agent/send_temperature", m_agentSendTemperature}, {"Agent/vision", m_agentVision},
            {"Agent/reasoning_effort", m_lblAgentReasoning}};
        const QWidget *row = rows.value(key);
        const QString label = row ? row->property("text").toString() : QString();
        return label.isEmpty() || !key.startsWith("Agent/") ? label : QStringLiteral("AnonAgent · ") + label;
    });
    buildSettingsTab(m_tabs, settingsPage);
    // 顶层分区之间一根通栏细线（R3）：展开后分区的边界
    const auto divider = [settingsPage, settingsLayout] {
        auto *line = new QFrame(settingsPage);
        line->setObjectName("rowSeparator");
        line->setFixedHeight(1);
        settingsLayout->addWidget(line);
    };
    buildTranslationSection(settingsLayout);
    divider();
    buildAgentSection(settingsLayout);
    divider();
    buildGeneralSection(settingsLayout);
    buildLogTab(m_tabs);

    // 拉取模型 / 测试连接期间按钮上转圈
    for (auto [overlay, button] : {std::pair{&fetchLoadingOverlay, fetchModelBtn},
                                   std::pair{&testLoadingOverlay, testBtn},
                                   std::pair{&m_localTestOverlay, m_localTestBtn}})
        *overlay = new LoadingOverlay(button);
    connect(glossaryCombo, &QComboBox::activated, this, &MainWindow::useChosenGlossary);
    // 换选历史项后光标回到行首：长路径先看到盘符与目录
    connect(glossaryCombo, &QComboBox::currentIndexChanged, this, [this] {
        QTimer::singleShot(0, glossaryCombo, [this] { if (QLineEdit *edit = glossaryCombo->lineEdit()) edit->setCursorPosition(0); });
    });
    // 程序写入路径（读配置、切语言后放回）同样回到行首；用户正在输入时不动光标
    connect(glossaryCombo->lineEdit(), &QLineEdit::textChanged, this, [this] {
        if (!glossaryCombo->lineEdit()->hasFocus()) glossaryCombo->lineEdit()->setCursorPosition(0);
    });
    wireLiveConfigPush();
    wireSessionSignals();
}

QWidget *MainWindow::buildLauncherTab(QTabWidget *tabs)
{
    // 「启动」页是一个栈：平时是启动器（套滚动区，内容高于窗口时滚动而不是互相挤压），
    // Bridge 握手成功后切到嵌入的游戏控制台，游戏退出再切回
    m_launcher = new GameLauncherWidget(tabs);
    m_launcherScroll = new QScrollArea(tabs);
    m_launcherScroll->setObjectName("launcherScroll");
    m_launcherScroll->setWidget(m_launcher);
    m_launcherScroll->setWidgetResizable(true);
    m_launcherScroll->setFrameShape(QFrame::NoFrame);
    m_launcherScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn); // 滚动条常驻：视口宽度不随内容高度变
    m_launchStack = new QStackedWidget(tabs);
    m_launchStack->setObjectName("launchStack");
    m_launchStack->addWidget(m_launcherScroll);
    tabs->addTab(m_launchStack, QString()); // 标签文字由 applyLanguage 设置
    return m_launchStack;
}

QWidget *MainWindow::buildLogTab(QTabWidget *tabs)
{
    // 「运行日志」页：LogManager 汇总全部来源的唯一视图，一个面 = 只读文本本身
    auto *page = new QWidget(tabs);
    page->setObjectName("logPage");
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(20, 20, 20, 20);
    logArea = new QPlainTextEdit(page);
    logArea->setObjectName("logView");
    logArea->setReadOnly(true); logArea->setUndoRedoEnabled(false); // 只看不改，也不留撤销栈
    logArea->setMinimumHeight(150); logArea->document()->setMaximumBlockCount(2000); // 超出后自动丢最早的行
    logArea->setContextMenuPolicy(Qt::CustomContextMenu); // 标准菜单 + 「清空」，见 showLogMenu
    connect(logArea, &QPlainTextEdit::customContextMenuRequested, this, &MainWindow::showLogMenu);
    pageLayout->addWidget(logArea);
    tabs->addTab(page, QString());
    // 切到日志页时先批刷待插入行再跳到最新一行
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
    // 运行中改设置：防抖 300ms 后推送到服务即时生效（端口仍需重启）
    m_livePush = new QTimer(this);
    m_livePush->setSingleShot(true);
    m_livePush->setInterval(300);
    connect(m_livePush, &QTimer::timeout, this, [this] {
        const AppConfig config = getUiConfig();
        if (m_isServerRunning && server) server->updateConfig(config);
        applyAgentConfig(config); // Agent 同样即时生效，无需保存（历史按需在下次 start 清空）
    });
    connect(m_translationSourceCombo, &QComboBox::currentIndexChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_localPortSpin, &QSpinBox::valueChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_localPortSpin, &QSpinBox::valueChanged, this, [this](int) {
        if (m_localVlmModel && !m_localVlmModel->isRunning()) {
            m_localVlmModel->setPortOverride(LocalModelServer::defaultVlmPort(getUiConfig()));
        }
    });
    connect(m_localGpuSwitch, &QCheckBox::toggled, m_livePush, qOverload<>(&QTimer::start));
    connect(m_localAutoStartSwitch, &QCheckBox::toggled, m_livePush, qOverload<>(&QTimer::start));
    connect(apiAddressCombo, &QComboBox::currentTextChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_apiFormatCombo, &QComboBox::currentIndexChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(apiKeyEdit, &QLineEdit::textChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(modelCombo, &QComboBox::currentTextChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(tempSpin, &QDoubleSpinBox::valueChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(contextSpin, &QSpinBox::valueChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(systemPromptEdit, &QTextEdit::textChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(glossaryPromptCombo, &QComboBox::currentIndexChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(chkGlossary, &QCheckBox::toggled, m_livePush, qOverload<>(&QTimer::start));
    connect(m_streamSwitch, &QCheckBox::toggled, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentAddress, &QLineEdit::textChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentKey, &QLineEdit::textChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentModel, &QComboBox::currentTextChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentFormatCombo, &QComboBox::currentIndexChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentWindowCombo, &QComboBox::currentIndexChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentWindowCustom, &QSpinBox::valueChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentTemperature, &QDoubleSpinBox::valueChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentTimeout, &QSpinBox::valueChanged, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentSendTemperature, &QCheckBox::toggled, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentVision, &QCheckBox::toggled, m_livePush, qOverload<>(&QTimer::start));
    connect(m_agentReasoningCombo, &QComboBox::currentIndexChanged, m_livePush, qOverload<>(&QTimer::start));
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

bool MainWindow::eventFilter(QObject *object, QEvent *e)
{
    const auto type = e->type();
    if (m_pageScroll && object == m_pageScroll->viewport()
        && (type == QEvent::Wheel || type == QEvent::MouseButtonPress || type == QEvent::KeyPress))
        ++m_settingsUserScrollSerial;
    return QMainWindow::eventFilter(object, e);
}

void MainWindow::closeEvent(QCloseEvent *close)
{
    close->accept();
    if (std::exchange(m_isClosing, true)) return; // 先置位再等回包：等待期间再来的关闭不会重复收尾
    ConfigManager::saveConfig(getUiConfig());
    if (m_nativeSpeedhack) m_nativeSpeedhack->detach(0);
    restoreNonUnitySpeedSync();
    cleanupWebCdpSession();
    cleanupRenPySession();
    cleanupRgssSession();
    cleanupUe4ssSession();
    cleanupNativeTextSession();
    setSpeedHotkeys(false);
    if (m_agentPage) m_agentPage->controller().shutdownSync();
    if (m_memCheat) m_memCheat->detach();
    if (m_localModel) m_localModel->stopSync(3000);
    if (m_localVlmModel) m_localVlmModel->stopSync(3000);
    // 桥每帧重套倍率：退出前必须把游戏恢复 1× 并撤销方法钩子。同步等这两条回包（共用上限 1500ms），发后不管的请求会随事件循环结束被丢弃
    if (m_cheatCenter && m_cheatCenter->isSessionConnected()) {
        auto *client = m_cheatCenter->client();
        QEventLoop wait;
        QSet<QString> ids{client->request("/time/scale", "POST", {{"multiplier", 1}}), client->request("/hooks/clear", "POST")};
        const auto done = [&wait, &ids](const QString &reply) { if (ids.remove(reply) && ids.isEmpty()) wait.quit(); };
        connect(client, &CheatBridgeClient::completed, &wait, done);
        connect(client, &CheatBridgeClient::failed, &wait, done);
        QTimer::singleShot(1500, &wait, &QEventLoop::quit);
        wait.exec(QEventLoop::ExcludeUserInputEvents);
    }
}

void MainWindow::toggleControls(bool serviceRunning)
{
    m_isServerRunning = serviceRunning;
    portEdit->setEnabled(!serviceRunning);
}

void MainWindow::startService()
{
    const AppConfig config = getUiConfig();
    if (!m_isServerRunning) {
        server->updateConfig(config);
        server->startServer(); // 成功后 serverStarted → toggleControls(true)
        return;
    }
    const auto prevEp = TranslationServer::effectiveEndpoint(server->getConfig());
    const auto ep = TranslationServer::effectiveEndpoint(config);
    LogManager::instance().addLog(prevEp.modelName == ep.modelName
                                      ? t("模型保持 %1", "Model unchanged: %1").arg(ep.modelName)
                                      : t("🔄 模型 %1 → %2", "🔄 Model %1 → %2").arg(prevEp.modelName, ep.modelName));
    server->updateConfig(config);
    LogManager::instance().addLog(t("♻️ 服务已换用新设置", "♻️ The service now uses the new settings"));
    if (ep.isBuiltInLocal && (!m_localModel || !m_localModel->isRunning()))
        return;
    LogManager::instance().addLog(t("顺带测试一次连接…", "Running a quick connection test…"));
    testModelEndpoint(ep.format, ep.apiAddress,
                      ep.isBuiltInLocal ? (m_localModel ? m_localModel->runtimeApiKey() : QString()) : apiKeyEdit->text(),
                      ep.modelName, ep.isBuiltInLocal ? m_localTestOverlay : testLoadingOverlay, false); // 自动测试：不弹提示，结果只进运行日志
}

void MainWindow::stopService()
{
    if (!server || (!m_isServerRunning && !server->isRunning() && !server->isStarting() && !server->isStopping()))
        return;
    shutdownDiagnostic("onStopClicked enter");
    server->stopServer(); // 停完 serverStopped → toggleControls(false)
    shutdownDiagnostic("onStopClicked exit");
}

void MainWindow::appendLogLine(const QString &html)
{
    m_pendingLogHtml.append(html);
    if (m_pendingLogHtml.size() > 2000) {
        m_pendingLogHtml = m_pendingLogHtml.mid(m_pendingLogHtml.size() - 2000);
    }
    if (m_logFlushTimer && !m_logFlushTimer->isActive()) {
        m_logFlushTimer->start();
    }
}

void MainWindow::flushPendingLogs()
{
    if (!logArea || m_pendingLogHtml.isEmpty())
        return;
    if (m_logFlushTimer) m_logFlushTimer->stop();
    QStringList batch;
    batch.swap(m_pendingLogHtml);
    if (batch.size() == 1) {
        logArea->appendHtml(batch.first());
    } else {
        logArea->appendHtml(QStringLiteral("<div>") + batch.join(QStringLiteral("</div><div>")) + QStringLiteral("</div>"));
    }
}

void MainWindow::showLogMenu(const QPoint &pos)
{
    flushPendingLogs();
    const std::unique_ptr<QMenu> menu(logArea->createStandardContextMenu());
    menu->addSeparator();
    connect(menu->addAction(t("清空运行日志", "Clear the log")), &QAction::triggered, &LogManager::instance(), &LogManager::clear);
    menu->exec(logArea->mapToGlobal(pos));
}

void MainWindow::exportLog()
{
    flushPendingLogs();
    QSaveFile out("run_log.txt");
    if (out.open(QIODevice::WriteOnly | QIODevice::Text)) {
        out.write(logArea->toPlainText().toUtf8());
        if (out.commit()) {
            server->injectLog(t("📄 运行日志已写到 run_log.txt", "📄 Log written to run_log.txt"));
            showToast(this, t("运行日志已导出到 run_log.txt", "Log exported to run_log.txt"));
            return;
        }
    }
    server->injectLog("❌ " + t("导出日志失败：%1", "Couldn't export the log: %1").arg(out.errorString().toHtmlEscaped())); // Qt 原始原因（英文）只进运行日志
    showToast(this, t("导出日志失败", "Couldn't export the log"), true);
}
