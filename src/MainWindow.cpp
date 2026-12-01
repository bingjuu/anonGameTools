// 主窗口：四个标签页（启动|控制 / AnonAgent / 设置 / 运行日志）、语言与主题切换、游戏会话接线
// 设置页的构建与界面文案表见 MainWindowSettings.cpp，术语表编辑见 MainWindowGlossary.cpp
#include "MainWindow.h"
#include "AgentPage.h"
#include "AppVersion.h"
#include "CheatCenterWindow.h"
#include "ClassicPresetDialog.h"
#include "ConsolePresentation.h"
#include "Deployment.h"
#include "GameDataIndex.h"
#include "GameLauncherWidget.h"
#include "GameSessionCoordinator.h"
#include "GlossaryStore.h"
#include "LogManager.h"
#include "MToolTranslationStore.h"
#include "MemoryCheatEngine.h"
#include "NativeSpeedhack.h"
#include "RenPyBridge.h"
#include "SegmentedTabBar.h"
#include "ShutdownDiagnostics.h"
#include "SwitchCheckBox.h"
#include "Theme.h"
#include "ThemeOverlays.h"
#include "WebCdpBridge.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#include <windows.h>
#include <shellapi.h>

namespace
{
// 按地址记忆密钥 / 模型时的地址写法，与 ConfigManager 的键一致：去首尾空白与末尾的 /
QString addressKey(const QString &address)
{
    QString key = address.trimmed();
    while (key.endsWith(u'/')) key.chop(1);
    return key;
}

bool isBuiltInAddress(const QString &address)
{
    return std::any_of(std::begin(kApiPresets), std::end(kApiPresets), [&](const ApiPreset &preset) { return address == preset.url; });
}

// Agent 看到的密钥：只给有没有、轮换几把，不给任何片段
QJsonObject keyPresence(const QString &keys)
{
    qsizetype count = 0;
    for (const QString &part : keys.split(',')) count += !part.trimmed().isEmpty();
    return {{"set", count > 0}, {"count", count}};
}

// llm::httpErrorText 的状态码：传输超时记作 999
int replyStatus(const QNetworkReply *reply)
{
    if (reply->error() == QNetworkReply::TimeoutError) return 999;
    return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
}

QString formatByteSize(qint64 bytes)
{
    if (bytes < 0) return QStringLiteral("?");
    const double gb = double(bytes) / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 1.0) return QStringLiteral("%1 GB").arg(gb, 0, 'f', 1);
    const double mb = double(bytes) / (1024.0 * 1024.0);
    if (mb >= 1.0) return QStringLiteral("%1 MB").arg(mb, 0, 'f', 1);
    const double kb = double(bytes) / 1024.0;
    if (kb >= 1.0) return QStringLiteral("%1 KB").arg(kb, 0, 'f', 0);
    return QStringLiteral("%1 B").arg(bytes);
}

QString gameDataKeyForProfile(const engine::EngineProfile &profile)
{
    if (profile.kind == engine::EngineKind::HtmlWeb && !profile.targetPath.isEmpty()) {
        return MToolTranslationStore::normalizeGameDir(profile.targetPath);
    }
    return MToolTranslationStore::normalizeGameDir(profile.gameDir);
}

QString gameDataKeyForDb(const gamedata::GameDatabase &db)
{
    if (db.engineKind == engine::EngineKind::HtmlWeb && !db.targetPath.isEmpty()) {
        return MToolTranslationStore::normalizeGameDir(db.targetPath);
    }
    return MToolTranslationStore::normalizeGameDir(db.gameDir);
}
}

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
    m_memCheat = new MemoryCheatEngine(this);
    m_webCdpBridge = new WebCdpBridge(this);
    connect(m_webCdpBridge, &WebCdpBridge::logMessage, this, [](const QString &msg) {
        LogManager::instance().addLog(msg.toHtmlEscaped());
    });
    connect(m_webCdpBridge, &WebCdpBridge::connected, this, [this](const QJsonObject &caps) {
        m_webCdpSpeedFallbackNative = false;
        const QString adapter = caps.value(QStringLiteral("adapter")).toString(QStringLiteral("generic-web"));
        const QString hint = caps.value(QStringLiteral("engineHint")).toString();
        LogManager::instance().addLog(t("Web CDP 桥接已连接（适配器: %1 · 引擎: %2）",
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
    if (const int swept = RenPyBridge::sweepPendingCleanups(); swept > 0) {
        LogManager::instance().addLog(t("启动恢复：已清理 %1 个遗留的 Ren'Py 临时桥接脚本",
                                        "Startup recovery: cleaned %1 leftover Ren'Py temporary bridge script(s)")
                                          .arg(swept));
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

    buildWindow();
    wireAddressMemory();
    // 运行日志页是 LogManager 的唯一视图：新行追加，全局清空时跟着清
    connect(&LogManager::instance(), &LogManager::newLogAvailable, this, &MainWindow::appendLogLine);
    connect(&LogManager::instance(), &LogManager::logsCleared, logArea, &QPlainTextEdit::clear);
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
    if (m_nativeSpeedhack) m_nativeSpeedhack->detach(0);
    restoreNonUnitySpeedSync();
    cleanupWebCdpSession();
    cleanupRenPySession();
    if (m_agentPage) m_agentPage->controller().shutdownSync();
    if (m_memCheat) m_memCheat->detach();
    if (server) {
        server->setTranslationRecorder(nullptr);
        server->stopServer(); // 先解绑录制回调再停翻译代理线程池，排空在途请求后再刷盘和停本地推理进程
    }
    if (m_mtoolStore) m_mtoolStore->flushRecordingSync();
    if (m_localModel) m_localModel->stopSync(3000);
}

// —— 按接口地址记忆密钥与模型 ——
// 换地址（下拉选中或手填完）时切换记忆；密钥 / 模型改完就记到当前地址下
void MainWindow::wireAddressMemory()
{
    connect(apiAddressCombo, &QComboBox::currentIndexChanged, this, &MainWindow::switchAddressMemory);
    connect(apiAddressCombo->lineEdit(), &QLineEdit::editingFinished, this, &MainWindow::switchAddressMemory);
    connect(apiKeyEdit, &QLineEdit::editingFinished, this, &MainWindow::rememberAddressCredentials);
    connect(modelCombo, &QComboBox::currentIndexChanged, this, &MainWindow::rememberAddressCredentials);
    connect(modelCombo->lineEdit(), &QLineEdit::editingFinished, this, &MainWindow::rememberAddressCredentials);
}

void MainWindow::rememberAddressCredentials()
{
    const QString address = addressKey(apiAddressCombo->currentText());
    if (!m_addressMemoryOn || address.isEmpty()) return;
    ConfigManager::saveApiKeyForBaseUrl(address, apiKeyEdit->text());
    ConfigManager::saveModelForBaseUrl(address, modelCombo->currentText());
    m_memoryAddress = address;
}

void MainWindow::switchAddressMemory()
{
    const QString address = addressKey(apiAddressCombo->currentText());
    // 「+」只是新建入口，不算地址：不记也不取（取消对话框后原地址与密钥原样留着）
    if (!m_addressMemoryOn || address == "+" || address == m_memoryAddress) return;
    if (!m_memoryAddress.isEmpty()) {
        ConfigManager::saveApiKeyForBaseUrl(m_memoryAddress, apiKeyEdit->text());
        ConfigManager::saveModelForBaseUrl(m_memoryAddress, modelCombo->currentText());
    }
    if (!address.isEmpty()) {
        const QSignalBlocker keyQuiet(apiKeyEdit), modelQuiet(modelCombo); // 换显示不算用户改动
        apiKeyEdit->setText(ConfigManager::loadApiKeyForBaseUrl(address));
        modelCombo->setCurrentText(ConfigManager::loadModelForBaseUrl(address));
    }
    m_memoryAddress = address;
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

// 术语表历史：path 排第一条，原有的同名条目去掉，超出 10 条的从末尾丢
void MainWindow::rememberGlossaryPath(const QString &path)
{
    if (path.isEmpty()) return;
    if (const int old = glossaryCombo->findText(path); old >= 0) glossaryCombo->removeItem(old);
    glossaryCombo->insertItem(0, path);
    while (glossaryCombo->count() > 10) glossaryCombo->removeItem(glossaryCombo->count() - 1);
    glossaryCombo->setCurrentIndex(0); // 编辑框显示 path
    if (QLineEdit *edit = glossaryCombo->lineEdit()) edit->setCursorPosition(0); // 长路径显示开头而不是结尾
}

void MainWindow::chooseGlossary()
{
    const QString file = QFileDialog::getOpenFileName(this, t("选择术语表", "Choose a glossary"), QString(),
                                                      t("术语表 (*.txt);;所有文件 (*)", "Glossary (*.txt);;All files (*)"));
    if (file.isEmpty()) return;
    rememberGlossaryPath(file);
    if (!m_isServerRunning) return;
    server->updateConfig(getUiConfig());
    LogManager::instance().addLog(t("✅ 已改用新术语表", "✅ Now using the new glossary"));
}

// 游戏把自动翻译缓存写在术语表所在文件夹（XUAT 的 Translation 目录）
void MainWindow::openTranslationCache()
{
    const QString glossary = glossaryCombo->currentText();
    const QString cache = QFileInfo(glossary).absolutePath() + "/_AutoGeneratedTranslations.txt";
    if (!glossary.isEmpty() && QFileInfo::exists(cache)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(cache));
        return;
    }
    QMessageBox::information(this, t("找不到翻译缓存", "Translation cache not found"),
        t("术语表所在文件夹里还没有 _AutoGeneratedTranslations.txt。\n先选好术语表，再让游戏运行一会儿生成译文。",
          "There is no _AutoGeneratedTranslations.txt next to the glossary yet.\nChoose the glossary first, then let the game run for a while."));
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
                                   std::pair{"Network/proxy_mode", m_proxyMode}, std::pair{"Network/proxy_type", m_proxyType}}) // 存值 → 下拉上的写法
            if (const int row = combo->findData(value.toString()); key == name && row >= 0) value = combo->itemText(row);
        const QHash<QString, QWidget *> rows{
            {"Settings/translation_source", m_lblTranslationSource},
            {"LocalModel/model_path", m_lblLocalModelFile}, {"LocalModel/port", m_lblLocalPort},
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
            {"Agent/api_format", m_agentLabels[6]}, {"Agent/send_temperature", m_agentSendTemperature}, {"Agent/vision", m_agentVision}};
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
    // 切到日志页时跳到最新一行
    connect(tabs, &QTabWidget::currentChanged, this, [this, tabs, page](int index) {
        if (tabs->widget(index) == page) logArea->verticalScrollBar()->setValue(logArea->verticalScrollBar()->maximum());
    });
    return page;
}

void MainWindow::applyAgentConfig(const AppConfig &config)
{
    m_agentPage->setAgentConfiguration(config.agent_api_address, config.agent_api_key, config.agent_model,
        config.agent_context_window, config.agent_temperature, config.agent_timeout_ms, config.agent_send_temperature,
        llm::formatFromKey(config.agent_api_format), config.stream_enabled, config.agent_vision);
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
}

void MainWindow::wireSessionSignals()
{
    // 部署前自动落盘当前 UI 配置（并发数/批行数/字体等部署侧键由此进入 config.ini，
    // 同一份配置经 setLaunchConfig 显式交给 ensureXUAT 写入游戏 ini——旋钮改完直接点启动即生效）
    connect(m_launcher, &GameLauncherWidget::aboutToLaunch, this, [this](const QString &, bool xuat){
        const AppConfig uiCfg = getUiConfig();
        ConfigManager::saveConfig(uiCfg);
        m_launcher->setLaunchConfig(uiCfg);
        // 语言双写 + 术语表编译：写入游戏侧 ini（XUAT 请求构造用）；本次没勾 XUAT、不兼容的 BepInEx / 其它版本的 XUAT、或内置本地模型尚未就绪将被前置钩子中止时原样不动
        const bool localModelNotReady = xuat && uiCfg.translation_enabled
            && uiCfg.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) == 0
            && uiCfg.local_model_auto_start
            && m_localModel && !m_localModel->isRunning()
            && (m_localModel->state() == LocalModelServer::State::Downloading
                || m_localModel->state() == LocalModelServer::State::Stopping
                || !m_localModel->isReadyToStart(uiCfg));
        const QString gd = QFileInfo(m_launcher->gameExePath()).absolutePath();
        if (xuat && !localModelNotReady && !m_launcher->gameExePath().isEmpty() && deployment::bepinexInstall(gd) != deployment::Install::Incompatible
            && deployment::xuatInstall(gd) != deployment::Install::Incompatible) {
            QString lerr;
            deployment::setXuatIniValue(gd, "General", "FromLanguage", xuatLanguageCode(uiCfg.hijack_from_lang, false), &lerr);
            deployment::setXuatIniValue(gd, "General", "Language", xuatLanguageCode(uiCfg.hijack_to_lang, true), &lerr);
            const QString gameKey = QFileInfo(m_launcher->gameExePath()).completeBaseName();
            // 种子表以下拉框实时值为准（未保存配置也能用最新选择）
            const QString seedKey = glossarySeedCombo ? glossarySeedCombo->currentData().toString() : QString();
            const auto seed = seedKey == "adult" ? glossarystore::SeedType::Adult
                            : seedKey == "standard" ? glossarystore::SeedType::Standard
                            : seedKey == "galgame" ? glossarystore::SeedType::Galgame
                            : glossarystore::SeedType::None;
            // 词典开关关=只留用户条目
            glossarystore::compileToXuat(seed, gd, &lerr, uiCfg.enable_dictionary, uiCfg.dictionary_path);
            // 同步 MTool 词典到 XUAT _MToolImportedTranslations.txt（无词典或清空时自动移除旧同步文件，带 backupPaths 还原点）
            if (m_mtoolStore) {
                std::shared_ptr<const MToolDictionary> dictToSync = m_activeMToolDict;
                if ((!dictToSync || dictToSync->size() == 0) && !m_mtoolStore->gameImportFiles(gd).isEmpty()) {
                    const MToolLoadResult loaded = MToolTranslationStore::loadFiles(
                        m_mtoolStore->gameImportFiles(gd), m_mtoolStore->recordingJournalPath(gd));
                    dictToSync = loaded.dictionary;
                }
                QString mtoolErr;
                if (!MToolTranslationStore::syncToXuatTranslationFile(
                        gd, xuatLanguageCode(uiCfg.hijack_to_lang, true), dictToSync, &mtoolErr)
                    && !mtoolErr.isEmpty()) {
                    LogManager::instance().addLog(t("⚠ 同步 MTool 词典到 XUAT 失败：%1",
                                                    "⚠ Failed to sync MTool dictionary to XUAT: %1")
                                                      .arg(mtoolErr.toHtmlEscaped()));
                }
            }
        }
    });

    // 开游戏前内置本地模型兜底自动拉起（仅在 xuat && translation_enabled 时由 GameLauncherWidget 调用）
    m_launcher->setBeforeLaunchHook([self = QPointer<MainWindow>(this)](const AppConfig &launchConfig, QString *errZh, QString *errEn,
                                           const GameLauncherWidget::BeforeLaunchProgress &progress) -> bool {
        if (!self || self->m_isClosing)
            return false;
        if (launchConfig.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) != 0
            || !launchConfig.local_model_auto_start) {
            return true;
        }
        if (!self->m_localModel)
            return false;
        if (self->m_localModel->isRunning())
            return true;
        if (self->m_localModel->state() == LocalModelServer::State::Downloading) {
            if (errZh)
                *errZh = QStringLiteral("本地模型正在下载中，请等待完成或取消后再启动游戏");
            if (errEn)
                *errEn = QStringLiteral("Local model is currently downloading; wait for it to finish or cancel before launching.");
            return false;
        }
        if (self->m_localModel->state() == LocalModelServer::State::Stopping) {
            if (errZh)
                *errZh = QStringLiteral("本地模型正在停止中，请稍候再试");
            if (errEn)
                *errEn = QStringLiteral("Local model is stopping; please try again in a moment.");
            return false;
        }
        if (!self->m_localModel->isReadyToStart(launchConfig)) {
            if (errZh)
                *errZh = QStringLiteral("本地模型尚未下载或未就绪，请先到「设置 → 翻译」下载模型或将 .gguf 放入 models 目录");
            if (errEn)
                *errEn = QStringLiteral("Local model is not downloaded or ready yet; download a preset in Settings -> Translation or place a .gguf into models/ first.");
            return false;
        }
        if (progress)
            progress(QStringLiteral("正在启动本地翻译模型…"), QStringLiteral("Starting local translation model…"));
        if (!self || self->m_isClosing || !self->m_localModel)
            return false;
        if (self->m_localModel->state() != LocalModelServer::State::Starting)
            self->m_localModel->startOnly(launchConfig);
        if (!self || self->m_isClosing || !self->m_localModel)
            return false;
        if (!self->m_localModel->waitForReady()) {
            if (!self || self->m_isClosing || !self->m_localModel)
                return false;
            const QString zh = self->m_localModel->lastErrorZh();
            const QString en = self->m_localModel->lastErrorEn();
            if (errZh)
                *errZh = zh.isEmpty() ? QStringLiteral("本地模型启动失败") : zh;
            if (errEn)
                *errEn = en.isEmpty() ? QStringLiteral("Local model failed to start.") : en;
            return false;
        }
        if (!self || self->m_isClosing)
            return false;
        return true;
    });

    // 启动页 MTool JSON 快捷导入 / 清空
    connect(m_launcher, &GameLauncherWidget::mtoolImportRequested, this, &MainWindow::handleMToolImport);
    connect(m_launcher, &GameLauncherWidget::mtoolClearRequested, this, &MainWindow::handleMToolClear);

    // 服务生命周期：游戏注入成功 → 自动启动翻译服务；游戏退出 → 自动停止
    connect(m_launcher, &GameLauncherWidget::bridgeSessionReady, this, [this](const GameSession &session){
        CheatCenterWindow *cc = ensureCheatCenter();
        const QString gameDir = QFileInfo(m_launcher->gameExePath()).absolutePath();
        cc->setGameDirectory(gameDir);
        cc->updateLanguage(m_currentLang);
        cc->openSession(session);
        cc->setTranslationPreference(m_launchTranslation, m_launchXuat); // 本次启动的实际值；没启用 XUAT → 本会话开关停用
        syncMToolStatusUi();
        syncGameDataStatusUi();
        m_launchStack->setCurrentWidget(cc);
        if (m_agentPage) m_agentPage->controller().setActiveEngineProfile(m_launcher->engineProfile(), session.pid);
    });
    connect(m_launcher, &GameLauncherWidget::controlSessionDetached, this, [this] {
        if (m_nativeSpeedhack) m_nativeSpeedhack->detach(0);
        if (m_mtoolStore) m_mtoolStore->flushRecordingSync();
        m_activeNonUnityPid = 0;
        restoreNonUnitySpeedSync();
        cleanupWebCdpSession();
        cleanupRenPySession();
        setSpeedHotkeys(false);
        if (m_agentPage) {
            m_agentPage->controller().setActiveEngineProfile(engine::EngineProfile{}, 0);
            m_agentPage->unbindGame();
        }
        if (m_cheatCenter) m_cheatCenter->closeSession("game-selection-changed");
        m_launchStack->setCurrentWidget(m_launcherScroll);
    });
    connect(m_launcher, &GameLauncherWidget::translationSessionStarted, this, [this](const QString &id, qint64, bool enabled, bool xuat) {
        m_launchTranslation = enabled; m_launchXuat = xuat;
        m_sessions->translationSessionStarted(id, m_launcher->translationToken(), enabled);
    });
    connect(m_launcher, &GameLauncherWidget::gameSessionEnded, this, [this](const QString &id, qint64 pid) {
        if (m_nativeSpeedhack && pid > 0) m_nativeSpeedhack->detach(pid);
        m_sessions->gameSessionEnded(id);
    });
    connect(m_launcher, &GameLauncherWidget::engineDetected, this, [this](const engine::EngineProfile &profile) {
        m_activeEngineProfile = profile;
        if (profile.isValid() && !profile.gameDir.isEmpty()) {
            const QString normNew = MToolTranslationStore::normalizeGameDir(profile.gameDir);
            const QString normOld = MToolTranslationStore::normalizeGameDir(m_mtoolGameDir);
            if (normNew.compare(normOld, Qt::CaseInsensitive) != 0) {
                m_mtoolGameDir = profile.gameDir;
                m_activeMToolDict.reset();
                m_mtoolEntryCount = 0;
                if (server) server->setMToolDictionary(nullptr);
                if (m_mtoolStore) {
                    m_mtoolStore->setActiveGame(profile.gameDir, nullptr, m_mtoolStore->isRecordingEnabled(profile.gameDir));
                    m_mtoolStore->loadForGameAsync(profile.gameDir);
                }
            }
            syncMToolStatusUi();
            const QString keyNew = gameDataKeyForProfile(profile);
            if (keyNew.compare(m_gameDataTargetKey, Qt::CaseInsensitive) != 0) {
                m_gameDataTargetKey = keyNew;
                m_activeGameDatabase.reset();
                if (m_agentPage) m_agentPage->controller().setGameDatabase(nullptr);
                if (m_gameDataIndex) {
                    if (gamedata::GameDataIndex::isEngineSupported(profile)) {
                        m_gameDataInFlightKey = keyNew;
                        m_gameDataIndex->buildAsync(profile);
                    } else {
                        m_gameDataInFlightKey.clear();
                        m_gameDataIndex->clear();
                    }
                }
                syncGameDataStatusUi();
            }
        } else {
            m_mtoolGameDir.clear();
            m_activeMToolDict.reset();
            m_mtoolEntryCount = 0;
            if (server) server->setMToolDictionary(nullptr);
            if (m_mtoolStore) m_mtoolStore->setActiveGame(QString(), nullptr, false);
            syncMToolStatusUi();
            m_gameDataTargetKey.clear();
            m_gameDataInFlightKey.clear();
            m_activeGameDatabase.reset();
            if (m_gameDataIndex) m_gameDataIndex->clear();
            if (m_agentPage) m_agentPage->controller().setGameDatabase(nullptr);
            syncGameDataStatusUi();
        }
    });
    m_launcher->setNonUnityLaunchHandler([this](const engine::EngineProfile &profile,
                                                bool translationEnabled,
                                                bool demosaicEnabled,
                                                qint64 *pidOut,
                                                QString *errZh,
                                                QString *errEn) {
        return launchNonUnityGame(profile, translationEnabled, demosaicEnabled, pidOut, errZh, errEn);
    });
    connect(m_launcher, &GameLauncherWidget::nonUnityGameLaunched, this, [this](const engine::EngineProfile &profile, qint64 pid) {
        m_activeEngineProfile = profile;
        m_activeNonUnityPid = pid;
        if (m_agentPage) {
            m_agentPage->controller().setActiveEngineProfile(profile, pid);
        }
        CheatCenterWindow *cc = ensureCheatCenter();
        cc->setGameDirectory(profile.gameDir);
        cc->updateLanguage(m_currentLang);
        const bool bridgeAlreadyConnected =
            (profile.family == engine::RuntimeFamily::WebCdp && m_webCdpBridge && m_webCdpBridge->isConnected())
            || (profile.family == engine::RuntimeFamily::RenPy && m_renPyBridge && m_renPyBridge->isConnected());
        cc->openUniversalSession(profile, pid, profile.supportsTranslation, bridgeAlreadyConnected);
        if (profile.supportsTranslation) {
            cc->setUniversalTranslationState(m_launchTranslation, bridgeAlreadyConnected);
        }
        syncMToolStatusUi();
        const QString launchGdKey = gameDataKeyForProfile(profile);
        if (m_gameDataIndex && gamedata::GameDataIndex::isEngineSupported(profile)
            && (!m_activeGameDatabase || m_gameDataTargetKey.compare(launchGdKey, Qt::CaseInsensitive) != 0)
            && m_gameDataInFlightKey.compare(launchGdKey, Qt::CaseInsensitive) != 0) {
            m_gameDataTargetKey = launchGdKey;
            m_gameDataInFlightKey = launchGdKey;
            m_activeGameDatabase.reset();
            m_gameDataIndex->buildAsync(profile);
        }
        syncGameDataStatusUi();
        m_launchStack->setCurrentWidget(cc);
        if (profile.family == engine::RuntimeFamily::NativeMemory && pid > 0) {
            LogManager::instance().addLog(t("原生内存模式：已启动 %1 (pid %2)，已自动切换至控制面板并支持按需 Speedhack 与 AnonAgent 内存修改",
                                            "Native memory mode: launched %1 (pid %2); switched to Control Panel with on-demand Speedhack and AnonAgent memory editing")
                                              .arg(profile.displayName)
                                              .arg(pid));
        }
    });
    connect(m_launcher, &GameLauncherWidget::gameLaunched, this, [this](){
        if (m_launcher->engineProfile().family == engine::RuntimeFamily::Unity) {
            setSpeedHotkeys(false);
            m_agentPage->unbindGame();
            if (m_cheatCenter) m_cheatCenter->closeSession("waiting-for-bridge-handshake");
            m_launchStack->setCurrentWidget(m_launcherScroll);
            LogManager::instance().addLog(m_currentLang == 1 ? "游戏运行中，控制连接后启动页切换为游戏控制台" : "Game running; the launch tab switches to the game console after the control handshake");
        }
    });
    connect(m_launcher, &GameLauncherWidget::gameFinished, this, [this](int){
        if (m_nativeSpeedhack) m_nativeSpeedhack->detach(0);
        if (m_mtoolStore) m_mtoolStore->flushRecordingSync();
        m_activeNonUnityPid = 0;
        cleanupWebCdpSession();
        cleanupRenPySession();
        setSpeedHotkeys(false);
        if (m_agentPage) {
            m_agentPage->controller().setActiveEngineProfile(engine::EngineProfile{}, 0);
            m_agentPage->unbindGame();
        }
        if (m_cheatCenter) m_cheatCenter->closeSession("game-exited");
        m_launchStack->setCurrentWidget(m_launcherScroll);
        shutdownDiagnostic("gameFinished UI callback enter");
        m_sessions->gameFinished();
        shutdownDiagnostic("gameFinished stopServer returned");
        LogManager::instance().addLog(m_currentLang == 1 ? "游戏已退出，正在停止翻译服务" : "Game exited, translation service stopping");
        shutdownDiagnostic("gameFinished UI callback exit");
    });
}

CheatCenterWindow *MainWindow::ensureCheatCenter()
{
    if (m_cheatCenter) return m_cheatCenter;
    m_cheatCenter = new CheatCenterWindow(m_launchStack);
    m_launchStack->addWidget(m_cheatCenter);
    // 能力到达 = 控制已连接：Agent 绑定本会话的客户端（Agent 页本身不随会话重建）
    connect(m_cheatCenter, &CheatCenterWindow::capabilitiesChanged, this, [this](const QJsonObject &capabilities) {
        m_agentPage->bindGame(m_cheatCenter->client(), capabilities);
    });
    connect(m_cheatCenter, &CheatCenterWindow::speedControlChanged, this, &MainWindow::setSpeedHotkeys);
    connect(m_sessions, &GameSessionCoordinator::translationSetReady, m_cheatCenter, [this](const QString &sessionId, bool enabled) {
        if (m_cheatCenter->client()->session().sessionId == sessionId) m_cheatCenter->sendTranslationSet(enabled);
    });
    connect(m_sessions, &GameSessionCoordinator::translationStartFailed, m_cheatCenter, [this](const QString &sessionId) {
        if (m_cheatCenter->client()->session().sessionId == sessionId) m_cheatCenter->rejectTranslationOn();
    });
    connect(m_cheatCenter, &CheatCenterWindow::translationOffConfirmed, m_sessions, &GameSessionCoordinator::translationOffConfirmed);
    connect(m_cheatCenter, &CheatCenterWindow::translationPreferenceChanged, this, [this](bool enabled, const QString &sessionId) {
        if (sessionId.isEmpty()) return;
        m_sessions->translationPreferenceChanged(enabled, sessionId);
        QTimer::singleShot(400, this, [this, sessionId] {
            if (const int draining = server->translationSessionState(sessionId).value("draining").toInt(); draining > 0)
                LogManager::instance().addLog(t("翻译：%1 个旧请求收尾中", "Translation: %1 old request(s) draining").arg(draining));
        });
    });
    // 全阵营统一控制接线
    connect(m_cheatCenter, &CheatCenterWindow::universalSpeedRequested, this, [this](double multiplier) {
        applyUniversalSpeed(multiplier);
    });
    connect(m_cheatCenter, &CheatCenterWindow::universalTranslationToggled, this, &MainWindow::applyUniversalTranslation);
    connect(m_cheatCenter, &CheatCenterWindow::mtoolImportRequested, this, &MainWindow::handleMToolImport);
    connect(m_cheatCenter, &CheatCenterWindow::mtoolRecordingToggled, this, &MainWindow::handleMToolRecordingToggled);
    connect(m_cheatCenter, &CheatCenterWindow::mtoolExportRequested, this, &MainWindow::handleMToolExport);
    connect(m_cheatCenter, &CheatCenterWindow::mtoolClearRequested, this, &MainWindow::handleMToolClear);
    connect(m_cheatCenter, &CheatCenterWindow::openAgentRequested, this, [this](const QString &prompt) {
        if (!m_tabs || !m_agentPage) return;
        m_tabs->setCurrentWidget(m_agentPage);
        if (!prompt.isEmpty()) m_agentPage->prefillPrompt(prompt);
    });
    connect(m_cheatCenter, &CheatCenterWindow::rpgGoldChangeRequested, this, [this](qint64 gold) {
        if (!m_webCdpBridge || !m_webCdpBridge->isConnected()) {
            showToast(this, t("Web CDP 桥接尚未连接", "Web CDP bridge is not connected yet"), true);
            return;
        }
        m_webCdpBridge->request(QStringLiteral("cheats.apply"),
                                QJsonObject{{QStringLiteral("gold"), gold}},
                                [this, gold](const QJsonObject &resp) {
                                    if (resp.value(QStringLiteral("ok")).toBool()) {
                                        showToast(this, t("已设置金币为 %1", "Gold set to %1").arg(gold), false);
                                    } else {
                                        showToast(this, t("设置金币失败", "Failed to set gold"), true);
                                    }
                                });
    });
    connect(m_cheatCenter, &CheatCenterWindow::rpgNoclipToggled, this, [this](bool enabled) {
        if (!m_webCdpBridge || !m_webCdpBridge->isConnected()) return;
        m_webCdpBridge->request(QStringLiteral("cheats.apply"),
                                QJsonObject{{QStringLiteral("noclip"), enabled}},
                                {});
    });
    return m_cheatCenter;
}

void MainWindow::syncMToolStatusUi()
{
    const QString gd = !m_mtoolGameDir.isEmpty()
        ? m_mtoolGameDir
        : (!m_launcher->gameExePath().isEmpty() ? QFileInfo(m_launcher->gameExePath()).absolutePath() : QString());
    const int fileCount = (m_mtoolStore && !gd.isEmpty()) ? m_mtoolStore->gameImportFiles(gd).size() : 0;
    const bool recording = (m_mtoolStore && !gd.isEmpty()) ? m_mtoolStore->isRecordingEnabled(gd) : false;
    const quint64 recorded = m_mtoolStore ? m_mtoolStore->recordedCount() : 0;
    if (m_launcher) m_launcher->setMToolStatus(fileCount, m_mtoolEntryCount);
    if (m_cheatCenter) m_cheatCenter->setMToolStatus(fileCount, m_mtoolEntryCount, recorded, recording);
}

void MainWindow::syncGameDataStatusUi()
{
    if (!m_cheatCenter) return;
    if (m_activeGameDatabase) {
        m_cheatCenter->setGameDataSummary(m_activeGameDatabase->compactSummaryText(m_currentLang));
    } else {
        m_cheatCenter->setGameDataSummary(QString());
    }
}

void MainWindow::handleMToolImport(const QString &gameDir)
{
    const QString gd = !gameDir.isEmpty()
        ? gameDir
        : (!m_mtoolGameDir.isEmpty() ? m_mtoolGameDir
           : (!m_launcher->gameExePath().isEmpty() ? QFileInfo(m_launcher->gameExePath()).absolutePath() : QString()));
    if (gd.isEmpty() || !m_mtoolStore) {
        showToast(this, t("请先选择一个游戏后再导入 MTool JSON", "Pick a game before importing MTool JSON"), true);
        return;
    }
    const QStringList files = QFileDialog::getOpenFileNames(
        this,
        t("导入 MTool 翻译 JSON（支持多选）", "Import MTool translation JSON (multi-select)"),
        gd,
        t("MTool JSON (*.json);;所有文件 (*)", "MTool JSON (*.json);;All files (*)"));
    if (files.isEmpty()) return;

    QStringList merged = m_mtoolStore->gameImportFiles(gd);
    for (const QString &f : files) {
        if (!merged.contains(f, Qt::CaseInsensitive)) merged.append(f);
    }
    QString err;
    if (!m_mtoolStore->setGameImportFiles(gd, merged, &err)) {
        showToast(this, t("保存 MTool 导入列表失败：%1", "Failed to save MTool import list: %1").arg(err), true);
        return;
    }
    m_mtoolGameDir = gd;
    syncMToolStatusUi();
    m_mtoolStore->loadForGameAsync(gd);
    LogManager::instance().addLog(t("正在后台加载 %1 个 MTool JSON 文件…", "Loading %1 MTool JSON file(s) in background…").arg(merged.size()));
}

void MainWindow::handleMToolClear(const QString &gameDir)
{
    const QString gd = !gameDir.isEmpty() ? gameDir : m_mtoolGameDir;
    if (gd.isEmpty() || !m_mtoolStore) return;
    m_mtoolStore->clearGameImportFiles(gd);
    m_activeMToolDict.reset();
    m_mtoolEntryCount = 0;
    if (server) server->setMToolDictionary(nullptr);
    syncMToolStatusUi();
    showToast(this, t("已清空当前游戏的 MTool JSON 词典", "Cleared MTool JSON dictionary for this game"), false);
}

void MainWindow::handleMToolExport(const QString &gameDir)
{
    const QString gd = !gameDir.isEmpty() ? gameDir : m_mtoolGameDir;
    if (gd.isEmpty() || !m_mtoolStore) return;
    const QString defaultDest = QDir(gd).filePath(QStringLiteral("ManualTransFile.json"));
    const QString dest = QFileDialog::getSaveFileName(
        this,
        t("导出合并后的 MTool JSON", "Export merged MTool JSON"),
        defaultDest,
        t("MTool JSON (*.json);;所有文件 (*)", "MTool JSON (*.json);;All files (*)"));
    if (dest.isEmpty()) return;

    QString err;
    int count = 0;
    if (m_mtoolStore->exportMergedJson(gd, dest, &err, &count)) {
        showToast(this, t("已导出 %1 条译文到 %2", "Exported %1 entries to %2").arg(count).arg(QFileInfo(dest).fileName()), false);
        LogManager::instance().addLog(t("✅ 已导出 MTool JSON（%1 条）：%2", "✅ Exported MTool JSON (%1 entries): %2").arg(count).arg(dest.toHtmlEscaped()));
    } else {
        showToast(this, t("导出失败：%1", "Export failed: %1").arg(err), true);
    }
}

void MainWindow::handleMToolRecordingToggled(const QString &gameDir, bool enabled)
{
    const QString gd = !gameDir.isEmpty() ? gameDir : m_mtoolGameDir;
    if (gd.isEmpty() || !m_mtoolStore) return;
    m_mtoolStore->setRecordingEnabled(gd, enabled);
    if (enabled && !m_activeMToolDict) {
        m_activeMToolDict = std::make_shared<MToolDictionary>();
        if (server) server->setMToolDictionary(m_activeMToolDict);
    }
    m_mtoolStore->setActiveGame(gd, m_activeMToolDict, enabled);
    syncMToolStatusUi();
    LogManager::instance().addLog(enabled
        ? t("已开启 MTool JSON 实时录制（O(1) 增量写入，不阻塞游戏）", "Enabled live MTool JSON recording (O(1) append-only, zero game overhead)")
        : t("已暂停 MTool JSON 实时录制", "Paused live MTool JSON recording"));
}

bool MainWindow::applyUniversalSpeed(double multiplier, QString *errorOut, bool showUiToast)
{
    const auto family = m_activeEngineProfile.family;
    if (family == engine::RuntimeFamily::Unity) {
        if (m_cheatCenter && m_cheatCenter->isSessionConnected()) {
            m_cheatCenter->client()->request(QStringLiteral("/time/scale"), QByteArrayLiteral("POST"),
                                             QJsonObject{{QStringLiteral("multiplier"), multiplier}});
            return true;
        }
        if (errorOut) *errorOut = QStringLiteral("Unity bridge is not connected");
        return false; // Unity 始终走原生 Time.timeScale，绝不注入 Speedhack DLL
    }
    if (family == engine::RuntimeFamily::WebCdp) {
        if (m_webCdpBridge && m_webCdpBridge->isConnected()) {
            m_webCdpBridge->request(QStringLiteral("speed.set"),
                                    QJsonObject{{QStringLiteral("multiplier"), multiplier}},
                                    {});
            return true;
        }
        if (m_webCdpSpeedFallbackNative) {
            const qint64 pid = m_activeNonUnityPid > 0 ? m_activeNonUnityPid : (m_launcher ? m_launcher->processId() : 0);
            if (pid > 0 && m_nativeSpeedhack) {
                QString err;
                if (!m_nativeSpeedhack->setSpeed(pid, multiplier, m_activeEngineProfile.hasAntiCheat, &err)) {
                    const QString reason = err.isEmpty() ? QStringLiteral("Native Speedhack fallback failed") : err;
                    if (errorOut) *errorOut = reason;
                    LogManager::instance().addLog(t("⚠ 调速失败：%1", "⚠ Speed change failed: %1").arg(reason.toHtmlEscaped()));
                    if (showUiToast) showToast(this, reason, true);
                    return false;
                }
                if (m_cheatCenter && m_cheatCenter->isUniversalSession() && m_nativeSpeedhack->isInjected(pid)) {
                    m_cheatCenter->setSpeedModeInfo(
                        QStringLiteral("按需 Speedhack（已激活 · %1×）").arg(multiplier, 0, 'f', 1),
                        QStringLiteral("On-demand Speedhack (active · %1×)").arg(multiplier, 0, 'f', 1),
                        true, "success");
                }
                return true;
            }
        }
        const QString msg = t("Web CDP 桥接连接中，请稍候调速", "Web CDP bridge is still connecting; try again in a moment");
        if (errorOut) *errorOut = msg;
        if (showUiToast) showToast(this, msg, true);
        return false; // CDP 握手进行中绝不提前回退原生注入
    }
    if (family == engine::RuntimeFamily::RenPy) {
        if (m_renPyBridge && m_renPyBridge->isConnected()) {
            m_renPyBridge->setSpeed(multiplier);
            return true;
        }
        const QString msg = t("Ren'Py 桥接连接中，请稍候调速", "Ren'Py bridge is still connecting; try again in a moment");
        if (errorOut) *errorOut = msg;
        if (showUiToast) showToast(this, msg, true);
        return false; // Ren'Py 阵营永不回退到原生 DLL 注入
    }
    if (family != engine::RuntimeFamily::NativeMemory) {
        if (errorOut) *errorOut = QStringLiteral("No active game session for speed control");
        return false;
    }
    const qint64 pid = m_activeNonUnityPid > 0 ? m_activeNonUnityPid : (m_launcher ? m_launcher->processId() : 0);
    if (pid <= 0 || !m_nativeSpeedhack) {
        if (errorOut) *errorOut = QStringLiteral("Native game process is not running");
        return false;
    }
    QString err;
    if (!m_nativeSpeedhack->setSpeed(pid, multiplier, m_activeEngineProfile.hasAntiCheat, &err)) {
        const QString reason = err.isEmpty() ? QStringLiteral("Native Speedhack failed") : err;
        if (errorOut) *errorOut = reason;
        LogManager::instance().addLog(t("⚠ 调速失败：%1", "⚠ Speed change failed: %1").arg(reason.toHtmlEscaped()));
        if (showUiToast) showToast(this, reason, true);
        return false;
    }
    if (m_cheatCenter && m_cheatCenter->isUniversalSession() && m_nativeSpeedhack->isInjected(pid)) {
        m_cheatCenter->setSpeedModeInfo(QStringLiteral("原生 Speedhack（已激活）"),
                                        QStringLiteral("Native Speedhack (active)"),
                                        true, "success");
    }
    return true;
}

void MainWindow::restoreNonUnitySpeedSync()
{
    if (m_webCdpBridge && m_webCdpBridge->isConnected()) {
        m_webCdpBridge->requestSync(QStringLiteral("speed.set"),
                                    QJsonObject{{QStringLiteral("multiplier"), 1.0}},
                                    1500);
    }
    if (m_renPyBridge && m_renPyBridge->isConnected()) {
        m_renPyBridge->setSpeedSync(1.0, 1500);
    }
}

void MainWindow::applyUniversalTranslation(bool enabled)
{
    const auto family = m_activeEngineProfile.family;
    if (family == engine::RuntimeFamily::WebCdp) {
        const QString sid = m_launcher ? m_launcher->sessionId() : QString();
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
        }
        if (m_webCdpBridge && m_webCdpBridge->isConnected()) {
            m_webCdpBridge->setTranslationEnabled(enabled);
        }
        if (!enabled && m_sessions && !sid.isEmpty()) {
            m_sessions->translationOffConfirmed(sid);
        }
        return;
    }
    if (family == engine::RuntimeFamily::RenPy) {
        const QString sid = m_renPyTranslationSessionId;
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
        }
        if (m_renPyBridge && m_renPyBridge->isConnected()) {
            QPointer<MainWindow> self(this);
            m_renPyBridge->request(
                QStringLiteral("POST"),
                QStringLiteral("/config/update"),
                QJsonObject{{QStringLiteral("translationEnabled"), enabled}},
                [self, enabled, sid](const QJsonObject &) {
                    if (!self || enabled || !self->m_sessions || sid.isEmpty()) return;
                    self->m_sessions->translationOffConfirmed(sid);
                });
        } else if (!enabled && m_sessions && !sid.isEmpty()) {
            m_sessions->translationOffConfirmed(sid);
        }
    }
}

void MainWindow::cleanupWebCdpSession()
{
    ++m_webCdpLaunchGen;
    m_webCdpSpeedFallbackNative = false;
    if (m_webCdpBridge) {
        m_webCdpBridge->detach();
    }
    if (!m_webCdpPatchedGameDir.isEmpty() && !m_webCdpPatchedBackup.isEmpty()) {
        QString err;
        if (!WebCdpBridge::restorePackageJson(m_webCdpPatchedGameDir, m_webCdpPatchedBackup, &err) && !err.isEmpty()) {
            LogManager::instance().addLog(QStringLiteral("⚠ ") + err.toHtmlEscaped());
        }
        m_webCdpPatchedGameDir.clear();
        m_webCdpPatchedBackup.clear();
    }
}

void MainWindow::activateWebCdpNativeSpeedFallback(qint64 pid, const engine::EngineProfile &profile)
{
    if (pid <= 0 || m_activeEngineProfile.family != engine::RuntimeFamily::WebCdp) return;
#ifdef Q_OS_WIN
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!hProc) return;
    DWORD exitCode = 0;
    const bool alive = GetExitCodeProcess(hProc, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(hProc);
    if (!alive) return;
#endif
    m_webCdpSpeedFallbackNative = true;
    LogManager::instance().addLog(t(
        "ℹ 未检测到可用的 Web CDP 调试口（如 NW.js Normal 构建），已优雅降级为按需原生调速（1× 零注入）",
        "ℹ No Web CDP debugging port available (e.g. NW.js normal build); gracefully degraded to on-demand native speedhack (0 injection at 1×)"));
    if (m_cheatCenter && m_cheatCenter->isUniversalSession()
        && m_cheatCenter->activeRuntimeFamily() == engine::RuntimeFamily::WebCdp) {
        if (profile.hasAntiCheat) {
            m_cheatCenter->setSpeedModeInfo(
                QStringLiteral("反作弊保护：禁用调速"),
                QStringLiteral("Anti-cheat protection: speed disabled"),
                false, "warning");
        } else {
            m_cheatCenter->setSpeedModeInfo(
                QStringLiteral("按需 Speedhack（NW.js 无调试口，已降级原生调速）"),
                QStringLiteral("On-demand Speedhack (NW.js no CDP port, native fallback)"),
                true, "secondary");
        }
    }
}

void MainWindow::cleanupRenPySession()
{
    if (m_renPyBridge) {
        m_renPyBridge->disconnectBridge();
    }
    if (!m_renPyGameDir.isEmpty()) {
        const QString gameDir = m_renPyGameDir;
        m_renPyGameDir.clear();
        const bool cleaned = RenPyBridge::cleanupBridgeScript(gameDir);
        if (cleaned) {
            RenPyBridge::clearPendingCleanup(gameDir);
        }
        deployment::finishRestorePoint(gameDir, QStringLiteral("Ren'Py 桥接"), QStringLiteral("Ren'Py bridge"));
    }
    if (!m_renPyHandshakePath.isEmpty()) {
        QFile::remove(m_renPyHandshakePath);
        m_renPyHandshakePath.clear();
    }
    if (!m_renPyTranslationSessionId.isEmpty()) {
        if (m_sessions) {
            m_sessions->gameSessionEnded(m_renPyTranslationSessionId);
        }
        m_renPyTranslationSessionId.clear();
    }
}

bool MainWindow::launchNonUnityGame(const engine::EngineProfile &profile,
                                    bool translationEnabled,
                                    bool demosaicEnabled,
                                    qint64 *pidOut,
                                    QString *errZh,
                                    QString *errEn)
{
    if (pidOut) *pidOut = 0;
    cleanupWebCdpSession();
    cleanupRenPySession();

    const bool muteAudio = (qEnvironmentVariable("ANONGAMETOOLS_MUTE_AUDIO") == QLatin1String("1"));

    if (profile.family == engine::RuntimeFamily::WebCdp) {
        const quint16 cdpPort = WebCdpBridge::allocateFreeLoopbackPort();
        if (cdpPort == 0) {
            if (errZh) *errZh = QStringLiteral("无法分配本地调试端口用于 Web CDP 桥接");
            if (errEn) *errEn = QStringLiteral("Could not allocate a free loopback port for Web CDP bridge");
            return false;
        }

        const AppConfig uiCfg = getUiConfig();
        if (m_webCdpBridge) {
            m_webCdpBridge->setRuntimeConfig(translationEnabled, demosaicEnabled);
            m_webCdpBridge->setTranslationEndpoint(
                QStringLiteral("http://127.0.0.1:%1").arg(uiCfg.port),
                m_launcher ? m_launcher->sessionId() : QString(),
                m_launcher ? m_launcher->translationToken() : QString());
        }

        QString program;
        QStringList args;
        QString workDir = profile.gameDir;

        if (profile.kind == engine::EngineKind::HtmlWeb) {
            program = WebCdpBridge::findInstalledBrowser();
            if (program.isEmpty()) {
                if (errZh) *errZh = QStringLiteral("未找到已安装的 Edge 或 Chrome 浏览器，无法以 CDP 模式启动 HTML 游戏");
                if (errEn) *errEn = QStringLiteral("Could not find installed Edge or Chrome browser to launch HTML game with CDP");
                return false;
            }
            const QString profileDir = WebCdpBridge::browserProfileDirForGame(profile.targetPath);
            QDir().mkpath(profileDir);
            args << QStringLiteral("--app=%1").arg(QUrl::fromLocalFile(profile.targetPath).toString())
                 << QStringLiteral("--remote-debugging-port=%1").arg(cdpPort)
                 << QStringLiteral("--user-data-dir=%1").arg(profileDir)
                 << QStringLiteral("--no-first-run")
                 << QStringLiteral("--no-default-browser-check");
            if (muteAudio) args << QStringLiteral("--mute-audio");
        } else {
            program = profile.targetPath;
            args << QStringLiteral("--remote-debugging-port=%1").arg(cdpPort);
            if (muteAudio) args << QStringLiteral("--mute-audio");
        }

        QProcess process;
        process.setProgram(program);
        process.setArguments(args);
        process.setWorkingDirectory(workDir);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        deployment::applyProxyEnvironment(env, uiCfg);
        process.setProcessEnvironment(env);
        process.setStandardInputFile(QProcess::nullDevice());
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());

        qint64 pid = 0;
        if (!process.startDetached(&pid)) {
            if (errZh) *errZh = QStringLiteral("Web 游戏启动失败（无法执行 %1）").arg(program);
            if (errEn) *errEn = QStringLiteral("Web game failed to start (could not run %1)").arg(program);
            return false;
        }
        if (pidOut) *pidOut = pid;

        const bool isNwjsCandidate = (profile.kind == engine::EngineKind::RpgMakerMv
                                      || profile.kind == engine::EngineKind::RpgMakerMz
                                      || profile.kind == engine::EngineKind::NwjsWeb)
                                     && QFile::exists(QDir(profile.gameDir).filePath(QStringLiteral("package.json")));
        const quint64 gen = m_webCdpLaunchGen;

        if (m_webCdpBridge) {
            m_webCdpBridge->attachAsync(
                cdpPort,
                pid,
                profile.kindId,
                isNwjsCandidate ? 3000 : 15000,
                [this, gen, isNwjsCandidate, profile, cdpPort, pid, muteAudio, uiCfg](bool ok, const QString &err) {
                    if (gen != m_webCdpLaunchGen || ok) return;
                    if (!isNwjsCandidate) {
                        LogManager::instance().addLog(
                            t("⚠ Web CDP 桥接连接失败：%1", "⚠ Web CDP bridge attach failed: %1").arg(err));
                        activateWebCdpNativeSpeedFallback(pid, profile);
                        return;
                    }
                    // Legacy NW.js fallback: patch package.json chromium-args with rollback backup & relaunch
                    QString backupPath;
                    QString patchErr;
                    if (!WebCdpBridge::patchPackageJsonChromiumArgs(profile.gameDir, cdpPort, &backupPath, &patchErr, muteAudio)) {
                        LogManager::instance().addLog(
                            t("⚠ NW.js package.json 回退修补失败：%1", "⚠ Legacy NW.js package.json fallback failed: %1").arg(patchErr));
                        activateWebCdpNativeSpeedFallback(pid, profile);
                        return;
                    }
                    m_webCdpPatchedGameDir = profile.gameDir;
                    m_webCdpPatchedBackup = backupPath;

                    // Terminate the first NW.js instance and wait for exit BEFORE relaunching
                    // so Chromium's SingletonLock is released cleanly.
                    if (pid > 0) {
                        HANDLE oldProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
                        if (oldProc) {
                            TerminateProcess(oldProc, 0);
                            WaitForSingleObject(oldProc, 2000);
                            CloseHandle(oldProc);
                        }
                    }

                    QProcess relaunch;
                    relaunch.setProgram(profile.targetPath);
                    QStringList relaunchArgs;
                    if (muteAudio) relaunchArgs << QStringLiteral("--mute-audio");
                    relaunch.setArguments(relaunchArgs);
                    relaunch.setWorkingDirectory(profile.gameDir);
                    QProcessEnvironment env2 = QProcessEnvironment::systemEnvironment();
                    deployment::applyProxyEnvironment(env2, uiCfg);
                    relaunch.setProcessEnvironment(env2);
                    relaunch.setStandardInputFile(QProcess::nullDevice());
                    relaunch.setStandardOutputFile(QProcess::nullDevice());
                    relaunch.setStandardErrorFile(QProcess::nullDevice());

                    qint64 newPid = 0;
                    if (!relaunch.startDetached(&newPid)) {
                        cleanupWebCdpSession();
                        return;
                    }
                    m_activeNonUnityPid = newPid;
                    if (m_launcher) m_launcher->updateNonUnityPid(newPid);
                    if (m_agentPage) m_agentPage->controller().setActiveEngineProfile(profile, newPid);
                    if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                        m_cheatCenter->openUniversalSession(profile, newPid, profile.supportsTranslation, false);
                        syncMToolStatusUi();
                    }
                    if (m_webCdpBridge) {
                        m_webCdpBridge->attachAsync(
                            cdpPort, newPid, profile.kindId, 15000,
                            [this, gen, profile, newPid](bool ok2, const QString &err2) {
                                if (gen != m_webCdpLaunchGen || ok2) return;
                                LogManager::instance().addLog(
                                    t("⚠ NW.js 二次 CDP 桥接连接失败：%1", "⚠ NW.js fallback Web CDP attach failed: %1").arg(err2));
                                activateWebCdpNativeSpeedFallback(newPid, profile);
                            });
                    }
                });
        }
        return true;
    }

    if (profile.family == engine::RuntimeFamily::RenPy) {
        const AppConfig uiCfg = getUiConfig();
        if (m_renPyBridge) {
            RenPyBridge::cleanupBridgeScript(profile.gameDir);
            const QString rpyPath = RenPyBridge::bridgeScriptPath(profile.gameDir);
            const QString rpycPath = RenPyBridge::compiledScriptPath(profile.gameDir);
            QString backupErr;
            if (!deployment::backupPaths(profile.gameDir, {rpyPath, rpycPath}, &backupErr)) {
                if (errZh) *errZh = QStringLiteral("登记 Ren'Py 桥接还原点失败：%1").arg(backupErr);
                if (errEn) *errEn = QStringLiteral("Failed to register Ren'Py bridge restore point: %1").arg(backupErr);
                return false;
            }
            RenPyBridge::recordPendingCleanup(profile.gameDir);
            QString deployErr;
            if (!m_renPyBridge->deployBridgeScript(profile.gameDir, &deployErr)) {
                RenPyBridge::cleanupBridgeScript(profile.gameDir);
                RenPyBridge::clearPendingCleanup(profile.gameDir);
                deployment::finishRestorePoint(profile.gameDir, QStringLiteral("Ren'Py 桥接"), QStringLiteral("Ren'Py bridge"));
                if (errZh) *errZh = QStringLiteral("部署 Ren'Py 桥接脚本失败：%1").arg(deployErr);
                if (errEn) *errEn = QStringLiteral("Failed to deploy Ren'Py bridge script: %1").arg(deployErr);
                return false;
            }
        }

        const QString sessionId = (m_launcher && !m_launcher->sessionId().isEmpty())
                                      ? m_launcher->sessionId()
                                      : QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString token = (m_launcher && !m_launcher->sessionToken().isEmpty())
                                  ? m_launcher->sessionToken()
                                  : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                     + QUuid::createUuid().toString(QUuid::WithoutBraces));
        const QString translationToken = (m_launcher && !m_launcher->translationToken().isEmpty())
                                             ? m_launcher->translationToken()
                                             : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                                + QUuid::createUuid().toString(QUuid::WithoutBraces));
        const QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                                   + QStringLiteral("/runtime");
        QDir().mkpath(runtimeDir);
        const QString handshakePath = runtimeDir + QStringLiteral("/renpy_%1.json").arg(sessionId);
        QFile::remove(handshakePath);

        m_renPyGameDir = profile.gameDir;
        m_renPyHandshakePath = handshakePath;
        m_renPyTranslationSessionId = sessionId;

        // 会话注册由 GameLauncherWidget::trackPlayingSession() 统一触发（单一 owner，不重复登记）
        const bool effectiveTranslation = translationEnabled && uiCfg.translation_enabled;

        QProcess process;
        process.setProgram(profile.targetPath);
        process.setWorkingDirectory(profile.gameDir);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        deployment::applyProxyEnvironment(env, uiCfg);
        env.insert(QStringLiteral("ANONGAMETOOLS_SESSION_ID"), sessionId);
        env.insert(QStringLiteral("ANONGAMETOOLS_TOKEN"), token);
        env.insert(QStringLiteral("ANONGAMETOOLS_HANDSHAKE"), QDir::toNativeSeparators(handshakePath));
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_URL"),
                   QStringLiteral("http://127.0.0.1:%1/batch").arg(uiCfg.port));
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_SESSION"), sessionId);
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_TOKEN"), translationToken);
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_ENABLED"), effectiveTranslation ? QStringLiteral("1") : QStringLiteral("0"));
        env.insert(QStringLiteral("ANONGAMETOOLS_DEMOSAIC_ENABLED"), demosaicEnabled ? QStringLiteral("1") : QStringLiteral("0"));
        if (muteAudio) {
            env.insert(QStringLiteral("SDL_AUDIODRIVER"), QStringLiteral("dummy"));
        }
        process.setProcessEnvironment(env);
        process.setStandardInputFile(QProcess::nullDevice());
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());

        qint64 pid = 0;
        if (!process.startDetached(&pid)) {
            cleanupRenPySession();
            if (errZh) *errZh = QStringLiteral("Ren'Py 游戏启动失败（无法执行 %1）").arg(profile.targetPath);
            if (errEn) *errEn = QStringLiteral("Ren'Py game failed to start (could not run %1)").arg(profile.targetPath);
            return false;
        }
        if (pidOut) *pidOut = pid;
        if (m_renPyBridge) {
            m_renPyBridge->startHandshakePolling(handshakePath, sessionId, token, 20000);
        }
        return true;
    }

    QProcess process;
    process.setProgram(profile.targetPath);
    process.setWorkingDirectory(profile.gameDir);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    deployment::applyProxyEnvironment(env, getUiConfig());
    process.setProcessEnvironment(env);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    qint64 pid = 0;
    if (!process.startDetached(&pid)) {
        if (errZh) *errZh = QStringLiteral("游戏启动失败（无法执行 %1）").arg(profile.targetPath);
        if (errEn) *errEn = QStringLiteral("The game did not start (could not run %1)").arg(profile.targetPath);
        return false;
    }
    if (pidOut) *pidOut = pid;
    return true;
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

void MainWindow::captureSettingsAnchor()
{
    if (!m_pageScroll) return;
    QWidget *focused = focusWidget();
    if (!focused || !m_pageScroll->isAncestorOf(focused)) focused = m_checkUpdateButton;
    m_settingsAnchorWidget = focused;
    m_settingsAnchorViewportY = focused ? focused->mapTo(m_pageScroll->viewport(), QPoint(0, 0)).y() : 0;
    m_settingsAnchorUserSerial = m_settingsUserScrollSerial;
}
void MainWindow::restoreSettingsAnchor()
{
    if (!m_pageScroll) return;
    const QPointer<QWidget> anchor = m_settingsAnchorWidget;
    const int targetY = m_settingsAnchorViewportY;
    const quint64 capturedSerial = m_settingsAnchorUserSerial;
    // 两轮独立检查：第一轮紧跟布局，第二轮兜底字体/样式引起的二次布局；均以用户是否主动滚动为准
    QTimer::singleShot(0, this, [this, anchor, targetY, capturedSerial] {
        if (m_settingsUserScrollSerial != capturedSerial || !m_pageScroll) return;
        if (!anchor || !anchor->isVisible()) return;
        const int nowY = anchor->mapTo(m_pageScroll->viewport(), QPoint(0, 0)).y();
        auto *bar = m_pageScroll->verticalScrollBar();
        bar->setValue(qBound(0, bar->value() + (nowY - targetY), bar->maximum()));
        if (anchor->focusPolicy() != Qt::NoFocus && anchor->isEnabled()) anchor->setFocus();
    });
    QTimer::singleShot(30, this, [this, anchor, targetY, capturedSerial] {
        if (m_settingsUserScrollSerial != capturedSerial || !m_pageScroll) return;
        if (!anchor || !anchor->isVisible()) return;
        const int nowY = anchor->mapTo(m_pageScroll->viewport(), QPoint(0, 0)).y();
        auto *bar = m_pageScroll->verticalScrollBar();
        bar->setValue(qBound(0, bar->value() + (nowY - targetY), bar->maximum()));
    });
}

QJsonObject MainWindow::localModelStateJson(const AppConfig &config) const
{
    QString stateKey = QStringLiteral("stopped");
    QString backendKey = QStringLiteral("none");
    int activePort = 0;
    bool ready = false;
    bool running = false;
    QString modelPath;
    if (m_localModel) {
        switch (m_localModel->state()) {
        case LocalModelServer::State::Stopped: stateKey = QStringLiteral("stopped"); break;
        case LocalModelServer::State::Downloading: stateKey = QStringLiteral("downloading"); break;
        case LocalModelServer::State::Starting: stateKey = QStringLiteral("starting"); break;
        case LocalModelServer::State::Running: stateKey = QStringLiteral("running"); break;
        case LocalModelServer::State::Stopping: stateKey = QStringLiteral("stopping"); break;
        case LocalModelServer::State::Error: stateKey = QStringLiteral("error"); break;
        }
        switch (m_localModel->activeBackend()) {
        case LocalModelServer::Backend::None: backendKey = QStringLiteral("none"); break;
        case LocalModelServer::Backend::Gpu: backendKey = QStringLiteral("gpu"); break;
        case LocalModelServer::Backend::Cpu: backendKey = QStringLiteral("cpu"); break;
        case LocalModelServer::Backend::CpuFallback: backendKey = QStringLiteral("cpu-fallback"); break;
        }
        activePort = m_localModel->activePort();
        ready = m_localModel->isReadyToStart(config);
        running = m_localModel->isRunning();
        modelPath = m_localModel->effectiveModelPath(config);
    }
    return {{"state", stateKey}, {"port", activePort}, {"backend", backendKey},
            {"ready", ready}, {"running", running}, {"modelPath", modelPath}};
}

// —— Agent 应用工具的宿主：状态与执行都走界面上已有的同一条路径 ——
QJsonObject MainWindow::agentAppState() const
{
    const AppConfig config = getUiConfig();
    QJsonObject settings = QJsonObject::fromVariantMap(ConfigManager::settingValues(config));
    for (const char *key : {"Settings/api_key", "Agent/api_key"}) settings[key] = keyPresence(settings.value(key).toString());
    const QString exe = m_launcher->gameExePath();
    QJsonObject deploy = m_launcher->deployState();
    const bool unityConnected = m_cheatCenter && m_cheatCenter->isSessionConnected();
    const bool webConnected = m_webCdpBridge && m_webCdpBridge->isConnected();
    const bool renPyConnected = m_renPyBridge && m_renPyBridge->isConnected();
    const bool connected = unityConnected || webConnected || renPyConnected;
    const QString bridgeKind = unityConnected ? QStringLiteral("unity")
        : webConnected ? QStringLiteral("web-cdp")
        : renPyConnected ? QStringLiteral("renpy")
        : QStringLiteral("none");
    const QJsonObject game{{"selected", !exe.isEmpty()}, {"name", QFileInfo(exe).completeBaseName()}, {"exe", exe},
                           {"dir", exe.isEmpty() ? QString() : QFileInfo(exe).absolutePath()}, {"engine", deploy.take("engine")},
                           {"runtime", deploy.take("runtime")}, {"engineKind", deploy.take("engineKind")},
                           {"runtimeFamily", deploy.take("runtimeFamily")}, {"engineVersion", deploy.take("engineVersion")},
                           {"il2cppMetadataVersion", deploy.take("il2cppMetadataVersion")},
                           {"encryptedIl2CppMetadata", deploy.take("encryptedIl2CppMetadata")},
                           {"hasAntiCheat", deploy.take("hasAntiCheat")}, {"warning", deploy.take("warning")},
                           {"running", m_launcher->isBusy()}, {"bridgeConnected", connected}, {"bridgeKind", bridgeKind}};
    QJsonArray saveFolders;
    for (const auto &[path, items] : m_launcher->saveDirs()) saveFolders.append(QJsonObject{{"path", path}, {"items", items}});
    const QJsonValue currentGame = unityConnected
        ? QJsonValue(m_cheatCenter->translationState().value("actual").toString("unknown"))
        : (webConnected
            ? QJsonValue(m_webCdpBridge->capabilities().value("translationEnabled").toBool() ? QStringLiteral("on") : QStringLiteral("off"))
            : (renPyConnected
                ? QJsonValue(m_renPyBridge->capabilities().value("translationEnabled").toBool() ? QStringLiteral("on") : QStringLiteral("off"))
                : QJsonValue()));
    const bool memAttached = m_memCheat && m_memCheat->isAttached();
    QJsonObject memState{{"attached", memAttached}, {"activeFreezes", memAttached ? m_memCheat->listFreezes().size() : 0}};
    if (memAttached) memState["process"] = m_memCheat->attachedProcess().toJson();
    return {{"game", game}, {"deploy", deploy}, {"saveFolders", saveFolders}, {"settings", settings},
            {"translation", QJsonObject{{"defaultOn", config.translation_enabled}, {"currentGame", currentGame},
                                        {"serverRunning", m_isServerRunning}, {"port", config.port}}},
            {"localModel", localModelStateJson(config)},
            {"memoryCheat", memState}};
}

QJsonObject MainWindow::applyAgentAppTool(const QString &tool, const QJsonObject &args)
{
    if (tool == "set_game_speed") {
        const double raw = args.value("multiplier").toDouble(-1.0);
        if (!std::isfinite(raw) || raw <= 0.0) {
            return {{"ok", false}, {"error", "invalid-multiplier"}};
        }
        const double scale = qBound(0.1, raw, 10.0);
        QString err;
        if (!applyUniversalSpeed(scale, &err, false)) {
            return {{"ok", false}, {"error", err.isEmpty() ? QStringLiteral("speed-change-failed") : err}};
        }
        if (m_cheatCenter) {
            m_cheatCenter->syncSpeedDisplay(scale);
        }
        QString mode = QStringLiteral("native-speedhack");
        if (m_activeEngineProfile.family == engine::RuntimeFamily::Unity) mode = QStringLiteral("unity-timescale");
        else if (m_activeEngineProfile.family == engine::RuntimeFamily::WebCdp) {
            mode = m_webCdpSpeedFallbackNative ? QStringLiteral("native-speedhack-fallback") : QStringLiteral("web-cdp");
        } else if (m_activeEngineProfile.family == engine::RuntimeFamily::RenPy) mode = QStringLiteral("renpy");
        const qint64 pid = m_activeNonUnityPid > 0 ? m_activeNonUnityPid : (m_launcher ? m_launcher->processId() : 0);
        const bool usedNative = (m_activeEngineProfile.family == engine::RuntimeFamily::NativeMemory)
            || (m_activeEngineProfile.family == engine::RuntimeFamily::WebCdp && m_webCdpSpeedFallbackNative);
        return {
            {"ok", true},
            {"multiplier", scale},
            {"timeScale", scale},
            {"mode", mode},
            {"injected", usedNative && m_nativeSpeedhack && m_nativeSpeedhack->isInjected(pid)},
            {"state", "verified"}
        };
    }
    if (tool == "set_deploy_options") {
        for (auto it = args.begin(); it != args.end(); ++it) m_launcher->setDeployOption(it.key(), it.value().toVariant().toBool()); // true 或 "true"
        return {{"applied", m_launcher->deployState().value("options")}};
    }
    if (tool == "launch_game") { // 同「启动游戏」按钮：按钮禁用（启动器忙）时什么都不启动，如实说明原因；同步阶段的失败原因也交给模型
        const QString exe = m_launcher->gameExePath();
        if (exe.isEmpty()) return {{"error", "no-game-selected"}, {"hint", "Ask the user to pick the game file (.exe / .html) in the 启动 tab; you cannot browse for it."}};
        if (m_launcher->isPlaying())
            return {{"error", "game-running"}, {"hint", "A game is already running; nothing new was started. Ask the user to close the game first if they want to launch again."}};
        if (m_launcher->isBusy())
            return {{"error", "launch-in-progress"},
                    {"hint", "A launch is still deploying or starting (IL2CPP first runs also build files); nothing new was started. Tell the user to wait, then check get_app_state."}};
        QString failure;
        const auto failed = connect(m_launcher, &GameLauncherWidget::launchFailed, this, [&failure](const QString &reason) { failure = reason; });
        m_launcher->launchGame(exe);
        disconnect(failed);
        if (!failure.isEmpty()) return {{"error", "launch-failed"}, {"hint", failure}};
        return {{"started", true}, {"note", "game tools become available in a later request once the control connection is ready"}};
    }
    if (tool == "set_translation") { // 连着游戏 = 控制台开关（当前游戏即时生效），否则 = 设置页「默认启动翻译」
        const bool enabled = args.value("enabled").toVariant().toBool(); // true 或 "true"
        const bool unityLive = m_cheatCenter && m_cheatCenter->isSessionConnected();
        const bool webLive = !unityLive && m_webCdpBridge && m_webCdpBridge->isConnected();
        const bool renPyLive = !unityLive && !webLive && m_renPyBridge && m_renPyBridge->isConnected();
        const bool live = unityLive || webLive || renPyLive;
        if (unityLive && m_cheatCenter->translationState().value("actual") == "not-deployed") // 控制台开关停用：当前游戏没有翻译插件
            return {{"error", "translation-not-deployed"},
                    {"hint", "This game runs without the translation plugin (XUAT was unticked or did not load), so live translation can't be switched. "
                             "Tick XUAT in the launch tab (set_deploy_options) and relaunch to translate this game."}};
        if (unityLive) m_cheatCenter->setTranslationLive(enabled);
        else if (webLive || renPyLive) {
            applyUniversalTranslation(enabled);
            if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                m_cheatCenter->setUniversalTranslationState(enabled, true);
            }
        } else m_translationEnabled->setChecked(enabled);
        return {{"enabled", enabled}, {"scope", live ? "current-game" : "next-launch"},   // 默认开关拨动即落盘；控制台开关只管当前游戏
                {"persisted", live ? "no: only this game; the default for later launches is unchanged" : "saved to config.ini now, like flipping the switch"}};
    }
    if (tool == "store_key") {
        // 只来自密钥输入卡：显示到对应字段；落盘只写这把密钥（其它未保存的改动不顺带写入）。
        // 翻译密钥记到输入时界面上的地址下；config.ini 的密钥键只在其地址就是界面地址时才改，不把新密钥配给别的地址
        const bool agent = args.value("target").toString() == "agent";
        const QString key = args.value("key").toString();
        (agent ? m_agentKey : apiKeyEdit)->setText(key);
        const QString address = agent ? m_agentAddress->text() : apiAddressCombo->currentText();
        AppConfig disk = ConfigManager::loadConfig();
        const bool sameAddress = addressKey(agent ? disk.agent_api_address : disk.api_address) == addressKey(address);
        if (!agent) ConfigManager::saveApiKeyForBaseUrl(address, key);
        if (sameAddress) {
            (agent ? disk.agent_api_key : disk.api_key) = key;
            ConfigManager::saveConfig(disk);
        }
        if (sameAddress || !agent) server->injectLog(t("💾 设置已写入 config.ini", "💾 Settings written to config.ini"));
        // Agent 界面地址与 config.ini 不同：只进了设置字段，保存 / 启动游戏 / 关窗时才落盘
        if (agent && !sameAddress) return {{"saved", true}, {"onDisk", false}, {"persisted", "with Save, game launch or app close"}};
        return {{"saved", true}, {"onDisk", true}};
    }
    if (tool == "set_settings") { // 同在设置页改：改界面字段 → 即时推送；保存 / 启动游戏 / 关窗时落盘
        AppConfig config = getUiConfig();
        const QJsonObject changes = args.value("changes").toObject();
        QStringList known;
        QJsonArray ignored;
        for (auto it = changes.begin(); it != changes.end(); ++it) {
            if (ConfigManager::applySetting(config, it.key(), it.value().toVariant())) known << it.key();
            else ignored.append(it.key());
        }
        if (changes.contains("Settings/api_address")) {
            // 换地址同手动改：旧地址的密钥 / 模型记回旧地址，取出新地址记住的；同一次调用明确给的密钥（只能是删除）/ 模型叠在上面
            apiAddressCombo->setCurrentText(config.api_address);
            switchAddressMemory();
            config.api_key = apiKeyEdit->text();
            config.model_name = modelCombo->currentText();
            for (const char *key : {"Settings/api_key", "Settings/model_name"})
                if (changes.contains(key)) ConfigManager::applySetting(config, key, changes.value(key).toVariant());
        }
        const QVariantMap requested = ConfigManager::settingValues(config);
        m_addressMemoryOn = false; // 同「导入…」：显示的密钥不被按地址记忆换掉
        showConfig(config);
        chkLockSysPrompt->setChecked(config.lock_system_prompt);
        if (config.system_prompt != systemPromptEdit->toPlainText()) systemPromptEdit->setText(config.system_prompt);
        for (auto [combo, value] : {std::pair{m_srcLangCombo, config.hijack_from_lang}, std::pair{m_dstLangCombo, config.hijack_to_lang}})
            if (const int row = combo->findData(value); row >= 0) combo->setCurrentIndex(row);
        glossaryCombo->setCurrentText(config.glossary_path);
        m_memoryAddress = addressKey(apiAddressCombo->currentText());
        m_addressMemoryOn = true;
        if (config.is_dark != m_isDarkTheme) switchTheme();
        if (config.language != m_currentLang) switchLanguage();
        // 读回界面上实际生效的值：控件钳制、换算、下拉回退或界面没有的键都如实报告（密钥只给有没有）
        const QVariantMap actual = ConfigManager::settingValues(getUiConfig());
        QJsonObject applied, notApplied;
        for (const QString &key : std::as_const(known)) {
            const QVariant value = actual.value(key);
            const QJsonValue shown = key.endsWith("api_key") && !value.toString().isEmpty() ? QJsonValue(keyPresence(value.toString()))
                                                                                           : QJsonValue::fromVariant(value);
            (value == requested.value(key) ? applied : notApplied)[key] = shown;
        }
        QJsonObject result{{"applied", applied}, {"persisted", "with Save, game launch or app close"}};
        if (!notApplied.isEmpty()) result["notApplied"] = notApplied;
        if (!ignored.isEmpty()) {
            result["ignored"] = ignored;
            result["hint"] = "valid keys: " + ConfigManager::settingValues(config).keys().join(", ");
        }
        return result;
    }
    return {{"error", "unknown-app-tool"}};
}

// 运行日志右键：编辑框自带的复制 / 全选，外加「清空」（清的是 LogManager 的全局历史，各视图一起清）
void MainWindow::showLogMenu(const QPoint &pos)
{
    const std::unique_ptr<QMenu> menu(logArea->createStandardContextMenu());
    menu->addSeparator();
    connect(menu->addAction(t("清空运行日志", "Clear the log")), &QAction::triggered, &LogManager::instance(), &LogManager::clear);
    menu->exec(logArea->mapToGlobal(pos));
}

// 界面 → 配置：从 config.ini 的现值出发（界面上没有的键原样带上），再逐项用控件覆盖
AppConfig MainWindow::getUiConfig() const
{
    AppConfig config = ConfigManager::loadConfig();
    // 翻译接口
    config.translation_enabled = m_translationEnabled->isChecked();
    config.translation_source = m_translationSourceCombo->currentData().toString();
    config.api_address = apiAddressCombo->currentText();
    config.api_format = m_apiFormatCombo->currentData().toString();
    config.api_key = apiKeyEdit->text();
    config.model_name = modelCombo->currentText();
    config.local_model_path = LocalModelServer::normalizeModelFileName(
        m_localModelCombo ? m_localModelCombo->currentData().toString() : QString());
    config.local_model_port = m_localPortSpin->value();
    config.local_model_gpu = m_localGpuSwitch->isChecked();
    config.local_model_auto_start = m_localAutoStartSwitch->isChecked();
    config.stream_enabled = m_streamSwitch->isChecked();
    config.hijack_from_lang = m_srcLangCombo->currentData().toString(); // 条目显示随界面语言，存的值不变
    config.hijack_to_lang = m_dstLangCombo->currentData().toString();
    // 手填的新地址（不是内置预设也不是「+」）收进自定义地址列表
    const QString &address = config.api_address;
    if (!address.isEmpty() && address != "+" && !isBuiltInAddress(address) && !config.custom_api_urls.contains(address))
        config.custom_api_urls << address;
    // 请求参数
    config.port = portEdit->value();
    config.temperature = tempSpin->value();
    config.context_num = contextSpin->value();
    config.max_retries = retrySpin->value();
    config.timeout_ms = timeoutSpin->value() * 1000;
    config.max_concurrency = concSpin->value();
    config.max_batch_lines = batchSpin->value();
    // 提示词、术语与词典、字体
    config.system_prompt = systemPromptEdit->toPlainText();
    config.lock_system_prompt = chkLockSysPrompt->isChecked();
    config.enable_glossary = chkGlossary->isChecked();
    config.glossary_path = glossaryCombo->currentText();
    config.glossary_history.clear();
    for (int row = 0; row < glossaryCombo->count(); ++row) config.glossary_history << glossaryCombo->itemText(row);
    config.glossary_prompt_seed = glossaryPromptCombo->currentData().toString();
    config.enable_dictionary = chkDictionary->isChecked();
    config.dictionary_path = dictionaryCombo->currentText();
    config.glossary_seed = glossarySeedCombo->currentData().toString();
    config.font_name = fontNameCombo->currentData().toString();
    // AnonAgent
    config.agent_api_address = m_agentAddress->text().trimmed();
    config.agent_api_key = m_agentKey->text();
    config.agent_model = m_agentModel->currentText().trimmed();
    config.agent_api_format = m_agentFormatCombo->currentData().toString();
    config.agent_context_window = m_agentWindowCombo->currentData().toInt() ? m_agentWindowCombo->currentData().toInt() : m_agentWindowCustom->value() * 1000;
    config.agent_temperature = m_agentTemperature->value();
    config.agent_timeout_ms = m_agentTimeout->value();
    config.agent_send_temperature = m_agentSendTemperature->isChecked();
    config.agent_vision = m_agentVision->isChecked();
    // 界面与网络
    config.language = m_currentLang;
    config.is_dark = m_isDarkTheme;
    config.proxy_mode = m_proxyMode->currentData().toString();
    config.proxy_type = m_proxyType->currentData().toString();
    config.proxy_address = m_proxyAddress->text();
    return config;
}

// 网络代理（同 Telegram）：不使用 / 系统代理 / 自定义 HTTP·SOCKS5。进程级设置，Qt 每个请求现查（连接缓存按代理区分），改完新请求即生效；
// 回环地址（翻译服务、游戏桥）Qt 恒直连。自定义地址读不出 主机:端口 时不用代理并提示（地址还空着不提示）
void MainWindow::applyProxy()
{
    const QString mode = m_proxyMode->currentData().toString();
    const bool custom = mode == "custom";
    for (QWidget *row : {m_proxyType->parentWidget(), m_proxyAddress->parentWidget()}) {
        QLayout *card = row->parentWidget()->layout();
        card->itemAt(card->indexOf(row) - 1)->widget()->setVisible(custom); // 行前细线随行
        row->setVisible(custom);
    }
    if (mode == "system") {
        QNetworkProxyFactory::setUseSystemConfiguration(true);
        return;
    }
    QNetworkProxyFactory::setUseSystemConfiguration(false);
    const QString address = m_proxyAddress->text().trimmed();
    const QUrl url(address.contains("://") ? address : "http://" + address); // 协议头可写可不写，类型以下拉为准
    const bool valid = custom && !url.host().isEmpty() && url.port() > 0;
    QNetworkProxy::setApplicationProxy(valid ? QNetworkProxy(m_proxyType->currentData() == "socks5" ? QNetworkProxy::Socks5Proxy : QNetworkProxy::HttpProxy,
                                                             url.host(), quint16(url.port()))
                                             : QNetworkProxy(QNetworkProxy::NoProxy));
    if (custom && !valid && !address.isEmpty())
        showToast(this, t("代理地址无效，应为 主机:端口（如 127.0.0.1:7890）；暂不使用代理",
                          "Invalid proxy address; use host:port (e.g. 127.0.0.1:7890). No proxy for now"), true);
}

// 配置 → 界面：启动读 config.ini 与「导入…」共用的字段。调用方先关掉按地址记忆，提示词与术语表路径各自处理
void MainWindow::showConfig(const AppConfig &config)
{
    {
        const QSignalBlocker quiet(m_translationEnabled); // 只同步显示，不触发「拨动即保存」
        m_translationEnabled->setChecked(config.translation_enabled);
    }
    {
        const QSignalBlocker sourceQuiet(m_translationSourceCombo), portQuiet(m_localPortSpin),
                             gpuQuiet(m_localGpuSwitch), autoQuiet(m_localAutoStartSwitch);
        const int srcIdx = m_translationSourceCombo->findData(config.translation_source.trimmed().toLower());
        m_translationSourceCombo->setCurrentIndex(srcIdx >= 0 ? srcIdx : m_translationSourceCombo->findData(QStringLiteral("api")));
        m_localPortSpin->setValue(qBound(m_localPortSpin->minimum(), config.local_model_port, m_localPortSpin->maximum()));
        m_localGpuSwitch->setChecked(config.local_model_gpu);
        m_localAutoStartSwitch->setChecked(config.local_model_auto_start);
    }
    refreshLocalModelList(LocalModelServer::normalizeModelFileName(config.local_model_path));
    updateTranslationSourceUi();
    apiAddressCombo->setCurrentText(config.api_address);
    m_apiFormatCombo->setCurrentIndex(int(llm::formatFromKey(config.api_format))); // 条目顺序同 llm::ApiFormat
    apiKeyEdit->setText(config.api_key);
    modelCombo->setCurrentText(config.model_name);
    m_streamSwitch->setChecked(config.stream_enabled);
    portEdit->setValue(config.port);
    tempSpin->setValue(config.temperature);
    contextSpin->setValue(config.context_num);
    concSpin->setValue(config.max_concurrency);
    batchSpin->setValue(config.max_batch_lines);
    retrySpin->setValue(config.max_retries);
    timeoutSpin->setValue(config.timeout_ms / 1000); // 界面按秒，配置存毫秒（getUiConfig 乘回）
    chkGlossary->setChecked(config.enable_glossary);
    if (!config.glossary_history.isEmpty()) {
        glossaryCombo->clear(); glossaryCombo->addItems(config.glossary_history);
    }
    chkDictionary->setChecked(config.enable_dictionary);
    dictionaryCombo->setCurrentText(config.dictionary_path);
    // 下拉存的是值：配置里的值不在条目中（旧配置或手改）就落到第一项
    for (auto [combo, value] : {std::pair{glossaryPromptCombo, config.glossary_prompt_seed}, std::pair{glossarySeedCombo, config.glossary_seed},
                                std::pair{fontNameCombo, config.font_name}})
        combo->setCurrentIndex(qMax(0, combo->findData(value)));
    m_agentAddress->setText(config.agent_api_address);
    m_agentKey->setText(config.agent_api_key);
    m_agentModel->setCurrentText(config.agent_model);
    m_agentFormatCombo->setCurrentIndex(int(llm::formatFromKey(config.agent_api_format)));
    const int preset = m_agentWindowCombo->findData(config.agent_context_window);
    m_agentWindowCombo->setCurrentIndex(preset >= 0 ? preset : m_agentWindowCombo->findData(0)); // 预设值选中其项，其余归「自定义」
    if (preset < 0) m_agentWindowCustom->setValue((config.agent_context_window + 999) / 1000);
    m_agentTemperature->setValue(config.agent_temperature);
    m_agentTimeout->setValue(config.agent_timeout_ms);
    m_agentSendTemperature->setChecked(config.agent_send_temperature);
    m_agentVision->setChecked(config.agent_vision);
    {
        const QSignalBlocker modeQuiet(m_proxyMode), typeQuiet(m_proxyType); // 三项填完只应用一次
        const int mode = m_proxyMode->findData(config.proxy_mode);
        m_proxyMode->setCurrentIndex(mode >= 0 ? mode : m_proxyMode->findData("system")); // 未知模式按默认
        m_proxyType->setCurrentIndex(qMax(0, m_proxyType->findData(config.proxy_type)));
        m_proxyAddress->setText(config.proxy_address);
    }
    applyProxy();
    if (!m_isClosing && m_isServerRunning && server) server->updateConfig(getUiConfig());
}

// 启动时：先定语言与主题，重放日志历史，同步地址下拉，再填字段、刷文案，最后把这份配置推给服务
void MainWindow::restoreSettings()
{
    const AppConfig config = ConfigManager::loadConfig();
    m_addressMemoryOn = false;
    m_currentLang = config.language;
    if (config.is_dark != m_isDarkTheme) applyTheme(config.is_dark);
    logArea->clear();
    for (const QString &line : LogManager::instance().getHistory()) appendLogLine(line);

    // 地址下拉 = 内置预设 + 配置里的自定义地址 + 末尾「+」：配置里已没有的自定义地址拿掉，新的排到「+」前
    for (int row = apiAddressCombo->count() - 1; row >= 0; --row) {
        const QString item = apiAddressCombo->itemText(row);
        if (item != "+" && !isBuiltInAddress(item) && !config.custom_api_urls.contains(item)) apiAddressCombo->removeItem(row);
    }
    for (const QString &url : config.custom_api_urls)
        if (!url.isEmpty() && apiAddressCombo->findText(url) < 0) apiAddressCombo->insertItem(apiAddressCombo->count() - 1, url);

    chkLockSysPrompt->setChecked(config.lock_system_prompt);
    for (auto [combo, value] : {std::pair{m_srcLangCombo, config.hijack_from_lang}, std::pair{m_dstLangCombo, config.hijack_to_lang}})
        if (const int row = combo->findData(value); row >= 0) combo->setCurrentIndex(row);
    showConfig(config);
    applyAgentConfig(config); // Agent 页不等游戏会话，启动即按配置就绪
    // 提示词锁定时保留界面上已有的（界面为空仍要填）
    if (!config.lock_system_prompt || systemPromptEdit->toPlainText().isEmpty()) systemPromptEdit->setText(config.system_prompt);
    if (!config.glossary_path.isEmpty()) {
        const int row = glossaryCombo->findText(config.glossary_path);
        if (row < 0) rememberGlossaryPath(config.glossary_path);
        else glossaryCombo->setCurrentIndex(row);
    }
    glossaryCombo->lineEdit()->setCursorPosition(0);

    applyLanguage(); // 也写好各地址条目的悬停名
    toggleControls(server->isRunning());
    server->updateConfig(config);
    m_memoryAddress = addressKey(apiAddressCombo->currentText());
    m_addressMemoryOn = true;
}

void MainWindow::updateTranslationSourceUi()
{
    if (!m_translationSourceCombo || !m_externalApiPane || !m_localModelPane) return;
    const bool local = m_translationSourceCombo->currentData().toString().compare(QStringLiteral("local"), Qt::CaseInsensitive) == 0;
    m_externalApiPane->setVisible(!local);
    m_localModelPane->setVisible(local);
    refreshLocalModelUi();
}

void MainWindow::refreshLocalModelList(const QString &preferredFileName)
{
    if (!m_localModel || !m_localModelCombo) return;

    const QString wantedRaw = !preferredFileName.isEmpty()
                                  ? preferredFileName
                                  : m_localModelCombo->currentData().toString();
    const QString wanted = LocalModelServer::normalizeModelFileName(wantedRaw);
    const QList<LocalModelServer::ModelEntry> entries = m_localModel->listModels();

    {
        const QSignalBlocker quiet(m_localModelCombo);
        m_localModelCombo->clear();
        int targetIndex = 0;
        for (int i = 0; i < entries.size(); ++i) {
            const auto &entry = entries[i];
            const QString label = (entry.isBuiltIn && !entry.installed)
                                      ? entry.displayName + t("（未下载）", " (not downloaded)")
                                      : entry.displayName;
            m_localModelCombo->addItem(label, entry.fileName);
            m_localModelCombo->setItemData(i, m_currentLang == 1 ? entry.descZh : entry.descEn, Qt::ToolTipRole);
            if (entry.fileName.compare(wanted, Qt::CaseInsensitive) == 0)
                targetIndex = i;
        }
        if (m_localModelCombo->count() > 0)
            m_localModelCombo->setCurrentIndex(targetIndex);
    }
    m_localModelCombo->setToolTip(m_localModelCombo->currentData(Qt::ToolTipRole).toString());
}

void MainWindow::refreshLocalModelUi()
{
    if (!m_localModel || !m_localStatusLabel || !m_localActionBtn || !m_localTestBtn
        || !m_localModelCombo || !m_localPortSpin)
        return;

    AppConfig cfg;
    cfg.local_model_path = LocalModelServer::normalizeModelFileName(m_localModelCombo->currentData().toString());
    cfg.local_model_port = m_localPortSpin->value();
    cfg.local_model_gpu = m_localGpuSwitch ? m_localGpuSwitch->isChecked() : true;
    cfg.local_model_auto_start = m_localAutoStartSwitch ? m_localAutoStartSwitch->isChecked() : true;

    const bool isBuiltIn = LocalModelServer::findBuiltInModel(cfg.local_model_path) != nullptr;
    const bool runtimeReady = m_localModel->isRuntimeReady();
    const bool modelReady = m_localModel->isModelReady(cfg);
    const bool readyToStart = runtimeReady && modelReady;

    const LocalModelServer::State state = m_localModel->state();
    const bool busyProcess = state == LocalModelServer::State::Starting
                             || state == LocalModelServer::State::Running
                             || state == LocalModelServer::State::Stopping;
    m_localPortSpin->setEnabled(!busyProcess);
    m_localTestBtn->setEnabled(state == LocalModelServer::State::Running);

    QString statusText;
    const char *tone = "secondary";
    QString btnText;
    bool btnEnabled = true;

    switch (state) {
    case LocalModelServer::State::Downloading: {
        const bool isRuntime = m_localDownloadStage == QStringLiteral("runtime");
        const QString stageText = isRuntime ? t("下载推理引擎中", "Downloading runtime")
                                            : t("下载模型中", "Downloading model");
        if (m_localDownloadTotal > 0) {
            const int pct = qBound(0, int((m_localDownloadReceived * 100) / m_localDownloadTotal), 100);
            statusText = QStringLiteral("%1 %2% (%3 / %4)")
                             .arg(stageText)
                             .arg(pct)
                             .arg(formatByteSize(m_localDownloadReceived), formatByteSize(m_localDownloadTotal));
        } else if (m_localDownloadReceived > 0) {
            statusText = QStringLiteral("%1 (%2)").arg(stageText, formatByteSize(m_localDownloadReceived));
        } else {
            statusText = m_currentLang == 1
                             ? (m_localStatusDetailZh.isEmpty() ? stageText + QStringLiteral("…") : m_localStatusDetailZh)
                             : (m_localStatusDetailEn.isEmpty() ? stageText + QStringLiteral("…") : m_localStatusDetailEn);
        }
        tone = "secondary";
        btnText = t("取消下载", "Cancel download");
        break;
    }
    case LocalModelServer::State::Starting:
        statusText = m_currentLang == 1
                         ? (m_localStatusDetailZh.isEmpty() ? QStringLiteral("正在加载模型…") : m_localStatusDetailZh)
                         : (m_localStatusDetailEn.isEmpty() ? QStringLiteral("Loading model…") : m_localStatusDetailEn);
        tone = "secondary";
        btnText = t("取消", "Cancel");
        break;
    case LocalModelServer::State::Running: {
        QString backendTag;
        switch (m_localModel->activeBackend()) {
        case LocalModelServer::Backend::Gpu:
            backendTag = QStringLiteral("GPU");
            break;
        case LocalModelServer::Backend::CpuFallback:
            backendTag = t("CPU 回退", "CPU fallback");
            break;
        case LocalModelServer::Backend::Cpu:
        case LocalModelServer::Backend::None:
            backendTag = QStringLiteral("CPU");
            break;
        }
        statusText = t("运行中 · 127.0.0.1:%1 (%2)", "Running · 127.0.0.1:%1 (%2)")
                         .arg(m_localModel->activePort())
                         .arg(backendTag);
        tone = "success";
        btnText = t("停止模型", "Stop model");
        break;
    }
    case LocalModelServer::State::Stopping:
        statusText = t("正在停止模型…", "Stopping model…");
        tone = "secondary";
        btnText = t("停止中…", "Stopping…");
        btnEnabled = false;
        break;
    case LocalModelServer::State::Error: {
        const QString detail = m_currentLang == 1 ? m_localModel->lastErrorZh() : m_localModel->lastErrorEn();
        statusText = detail.isEmpty() ? t("本地模型出错", "Local model error") : detail;
        tone = "danger";
        btnText = (readyToStart || (!isBuiltIn && !modelReady)) ? t("启动模型", "Start model")
                                                                : t("下载并启动", "Download & start");
        break;
    }
    case LocalModelServer::State::Stopped:
        if (!isBuiltIn && !modelReady) {
            statusText = t("未在 models 目录找到模型文件", "Model file not found in models/");
            tone = "danger";
            btnText = t("启动模型", "Start model");
        } else if (readyToStart) {
            statusText = t("已就绪（未启动）", "Ready (stopped)");
            tone = "secondary";
            btnText = t("启动模型", "Start model");
        } else {
            statusText = t("未下载（首次启动将自动下载）", "Not downloaded (will download on first start)");
            tone = "secondary";
            btnText = t("下载并启动", "Download & start");
        }
        break;
    }

    m_localStatusLabel->setText(statusText);
    if (m_localStatusLabel->property("tone").toString() != QLatin1String(tone))
        Theme::setTone(m_localStatusLabel, tone);
    m_localActionBtn->setText(btnText);
    m_localActionBtn->setEnabled(btnEnabled);
}

void MainWindow::onLocalModelActionClicked()
{
    if (!m_localModel) return;
    switch (m_localModel->state()) {
    case LocalModelServer::State::Downloading:
        m_localModel->cancelDownload();
        return;
    case LocalModelServer::State::Starting:
    case LocalModelServer::State::Running:
        m_localModel->stop();
        return;
    case LocalModelServer::State::Stopping:
        return;
    case LocalModelServer::State::Stopped:
    case LocalModelServer::State::Error: {
        const AppConfig cfg = getUiConfig();
        ConfigManager::saveConfig(cfg);
        m_localModel->startOrDownload(cfg);
        return;
    }
    }
}

void MainWindow::onLocalModelSelected(int /*index*/)
{
    if (!m_localModelCombo) return;
    m_localModelCombo->setToolTip(m_localModelCombo->currentData(Qt::ToolTipRole).toString());
    if (m_localModel) m_localModel->clearErrorIfStopped();
    const AppConfig cfg = getUiConfig();
    ConfigManager::saveConfig(cfg);
    if (m_isServerRunning && server) server->updateConfig(cfg);
    refreshLocalModelUi();
    if (m_localModel && m_localModel->isRunning()) {
        const QString selected = LocalModelServer::normalizeModelFileName(m_localModelCombo->currentData().toString());
        const QString active = m_localModel->activeModelFileName();
        if (!active.isEmpty() && selected.compare(active, Qt::CaseInsensitive) != 0) {
            showToast(this, t("已切换模型，重启模型后生效", "Model changed; restart the model to apply"));
        }
    }
}

void MainWindow::onLocalModelRefreshClicked()
{
    refreshLocalModelList();
    if (m_localModel) m_localModel->clearErrorIfStopped();
    refreshLocalModelUi();
}

void MainWindow::onLocalModelOpenDirClicked()
{
    if (!m_localModel) return;
    const QString dir = m_localModel->modelsDir();
    QDir().mkpath(dir);
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

// 关窗：只在第一次收到关闭时落盘并收尾游戏侧状态，之后直接放行
void MainWindow::closeEvent(QCloseEvent *close)
{
    close->accept();
    if (std::exchange(m_isClosing, true)) return; // 先置位再等回包：等待期间再来的关闭不会重复收尾
    ConfigManager::saveConfig(getUiConfig());
    if (m_nativeSpeedhack) m_nativeSpeedhack->detach(0);
    restoreNonUnitySpeedSync();
    cleanupWebCdpSession();
    cleanupRenPySession();
    setSpeedHotkeys(false);
    if (m_agentPage) m_agentPage->controller().shutdownSync();
    if (m_memCheat) m_memCheat->detach();
    if (m_localModel) m_localModel->stopSync(3000);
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

// 服务启停后的界面：端口只能在服务停着时改（监听中换不了端口）；其余设置运行中也能改（实时推送）
void MainWindow::toggleControls(bool serviceRunning)
{
    m_isServerRunning = serviceRunning;
    portEdit->setEnabled(!serviceRunning);
}

// 会话请求启动翻译服务：没在跑就带当前设置启动；已在跑则换用当前设置，并顺带测一次连接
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
    testModelEndpoint(ep.format, ep.apiAddress, ep.isBuiltInLocal ? QString() : apiKeyEdit->text(),
                      ep.modelName, ep.isBuiltInLocal ? m_localTestOverlay : testLoadingOverlay, false); // 自动测试：不弹提示，结果只进运行日志
}

void MainWindow::stopService()
{
    shutdownDiagnostic("onStopClicked enter");
    server->stopServer(); // 停完 serverStopped → toggleControls(false)
    shutdownDiagnostic("onStopClicked exit");
}

// 日志是带颜色的 HTML 片段；行数上限由 maximumBlockCount 维护
void MainWindow::appendLogLine(const QString &html)
{
    logArea->appendHtml(html);
}

// 「保存」：所有分组一次写进 config.ini（不弹文件对话框），服务与 Agent 页立即换用
void MainWindow::saveSettings()
{
    rememberAddressCredentials();
    const AppConfig config = getUiConfig();
    ConfigManager::saveConfig(config);
    if (m_isServerRunning) server->updateConfig(config);
    server->injectLog(t("💾 设置已写入 config.ini", "💾 Settings written to config.ini"));
    applyAgentConfig(config);
    showToast(this, t("设置已保存", "Settings saved"));
}

// 「导入…」：读另一份 ini 显示到界面（不落盘，点「保存」才写进 config.ini）；锁定的提示词不被覆盖
void MainWindow::importSettings()
{
    const QString file = QFileDialog::getOpenFileName(this, t("导入配置", "Import a config"), QString(), t("配置文件 (*.ini)", "Config files (*.ini)"));
    if (file.isEmpty()) return;
    const AppConfig config = ConfigManager::loadConfig(file);
    m_addressMemoryOn = false; // 导入的密钥原样显示，不被按地址记忆换掉
    showConfig(config);
    if (!chkLockSysPrompt->isChecked()) systemPromptEdit->setText(config.system_prompt);
    if (!config.glossary_path.isEmpty()) glossaryCombo->setCurrentText(config.glossary_path);
    glossaryCombo->lineEdit()->setCursorPosition(0); // 长路径显示开头
    m_memoryAddress = addressKey(apiAddressCombo->currentText());
    m_addressMemoryOn = true;
    server->injectLog(t("📂 已导入配置：%1", "📂 Imported config: %1").arg(file));
    showToast(this, t("已导入配置", "Config imported"));
}

// 「导出日志」：运行日志的纯文本写到工作目录 run_log.txt（UTF-8）；写不成时提示原因
void MainWindow::exportLog()
{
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

// 「拉取列表」：按接口格式拉模型列表填进模型下拉；转圈期间再点（含键盘连按，不经过覆盖层）不重发
void MainWindow::fetchModelList(llm::ApiFormat format, const QString &address, const QString &keysCsv, QComboBox *target, LoadingOverlay *overlay)
{
    const QString base = addressKey(address);
    if (overlay->isBusy()) return;
    if (base.isEmpty()) { // 没有地址发不出请求：给出提示
        showToast(this, t("请先填写接口地址", "Enter the endpoint address first"), true);
        return;
    }
    overlay->start();
    server->injectLog(t("🔍 正在获取模型列表…", "🔍 Fetching the model list…"));
    const QString firstKey = keysCsv.section(',', 0, 0).trimmed(); // 多把密钥时用第一把
    requestModelIds(format, base, firstKey, [this, target, overlay](QStringList ids, QString error) {
        overlay->stop();
        if (error.isEmpty() && ids.isEmpty()) error = t("回复里没有可用的模型列表", "The reply has no usable model list");
        if (!error.isEmpty()) {
            server->injectLog("❌ " + error);
            showToast(this, t("拉取列表失败：%1", "Couldn't list models: %1").arg(error), true);
            return;
        }
        { // 只换条目，不改用户当前的模型：在列表里就选中它，不在就原样留作手填文字（换条目期间静默，不触发推送 / 按地址记忆）
            const QSignalBlocker quiet(target);
            const QString current = target->currentText();
            target->clear(); target->addItems(ids);
            if (const int row = target->findText(current); row >= 0) target->setCurrentIndex(row);
            else target->setEditText(current);
        }
        target->setFocus();
        server->injectLog(t("✅ 拿到 %1 个模型", "✅ Got %1 models").arg(ids.size()));
        showToast(this, t("已拉取 %1 个模型", "Got %1 models").arg(ids.size()));
    });
}

void MainWindow::requestModelIds(llm::ApiFormat format, const QString &base, const QString &key, std::function<void(QStringList, QString error)> done)
{
    QNetworkRequest request(llm::listUrl(format, base)); // 无版本段按接口格式自动补版本
    request.setTransferTimeout(10'000);
    llm::applyAuth(format, request, key);
    QNetworkReply *reply = m_network.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, format, done = std::move(done)] {
        reply->deleteLater();
        if (reply->error() == QNetworkReply::NoError) done(llm::parseModelIds(format, reply->readAll()), QString());
        else done({}, llm::httpErrorText(replyStatus(reply), m_currentLang));
    });
}

// 翻译模型行的「测试」：用翻译分组当前的接口设置
void MainWindow::testCurrentEndpoint()
{
    const AppConfig config = getUiConfig();
    const auto ep = TranslationServer::effectiveEndpoint(config);
    if (ep.isBuiltInLocal) {
        if (!m_localModel || !m_localModel->isRunning()) {
            showToast(this, t("本地模型尚未启动，请先点击「启动模型」",
                              "Local model is not running; click Start model first"), true);
            return;
        }
        testModelEndpoint(ep.format, ep.apiAddress, QString(), ep.modelName, m_localTestOverlay, true);
        return;
    }
    testModelEndpoint(ep.format, ep.apiAddress, apiKeyEdit->text(), ep.modelName, testLoadingOverlay, true);
}

void MainWindow::testModelEndpoint(llm::ApiFormat format, const QString &address, const QString &keysCsv, const QString &model, LoadingOverlay *overlay, bool toast)
{
    if (overlay && overlay->isBusy()) return; // 上一轮测试还没结束
    if (addressKey(address).isEmpty()) { // 没有地址发不出请求：用户点的测试给出提示
        if (toast) showToast(this, t("请先填写接口地址", "Enter the endpoint address first"), true);
        return;
    }
    server->injectLog(t("🔌 测试连接：%1", "🔌 Testing connection: %1").arg((address + " · " + model).toHtmlEscaped()));
    QStringList keys = keysCsv.split(',', Qt::SkipEmptyParts);
    if (keys.isEmpty()) keys << QString(); // 没填密钥：按免鉴权端点测一次
    // 按钮不禁用（禁用会让覆盖层跟着变灰）；测试期间的点击由覆盖层拦下
    if (overlay) overlay->start();

    // 一条极短的「Hi」：各格式用自己的输出上限字段（Responses 下限 16）；无版本段按接口格式自动补版本
    const bool stream = m_streamSwitch->isChecked();
    const QUrl url = llm::endpointUrl(format, address, model, stream);
    QJsonObject body = llm::buildBody(format, model, QString(), QJsonArray{QJsonObject{{"role", "user"}, {"content", "Hi"}}}, {}, std::nullopt, stream);
    switch (format) {
    case llm::ApiFormat::Responses: body["max_output_tokens"] = 16; break;
    case llm::ApiFormat::Gemini: body["generationConfig"] = QJsonObject{{"maxOutputTokens", 16}}; break;
    case llm::ApiFormat::Chat: body["max_tokens"] = 5; break;
    default: body["max_tokens"] = 16; break;
    }
    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);

    // 每把密钥一条请求；全部回来后记一行汇总并停转圈
    struct Tally { qsizetype total, waiting, passed; QString reason; }; // reason = 最近一把失败的原因（纯文字，给提示用）
    const auto tally = std::make_shared<Tally>(Tally{keys.size(), keys.size(), 0, QString()});
    for (qsizetype index = 0; index < keys.size(); ++index) {
        const QString key = keys[index].trimmed();
        QNetworkRequest request(url);
        request.setTransferTimeout(10'000);
        llm::applyAuth(format, request, key);
        QNetworkReply *reply = m_network.post(request, payload);
        connect(reply, &QNetworkReply::finished, this, [this, reply, format, tally, overlay, index, toast] {
            reply->deleteLater();
            // 流式回复（text/event-stream）经累加器重建为非流式回复体；非 SSE 原样解析（Ruling 11）
            llm::SseAccumulator accumulator(format);
            accumulator.setEventStream(reply->header(QNetworkRequest::ContentTypeHeader).toString().contains("text/event-stream", Qt::CaseInsensitive));
            accumulator.feed(reply->readAll());
            const QByteArray answer = accumulator.finish();
            const llm::Result parsed = llm::parse(format, answer);
            const bool passed = reply->error() == QNetworkReply::NoError && parsed.ok; // HTTP 200 后流中报错（或回复体不成形）不算通过
            QString verdict;
            if (passed) {
                ++tally->passed;
                verdict = t("测试通过", "PASS") + (parsed.text.isEmpty() ? QString() : " · " + parsed.text.toHtmlEscaped());
            } else if (reply->error() != QNetworkReply::NoError) {
                verdict = tally->reason = llm::httpErrorText(replyStatus(reply), m_currentLang);
            } else { // 服务端错误信息：error.message / Responses 的 response.error.message / 顶层 message
                const QJsonObject root = QJsonDocument::fromJson(answer).object();
                QString reason;
                for (const QJsonObject &holder : {root.value("error").toObject(), root.value("response").toObject().value("error").toObject(), root})
                    if (reason.isEmpty()) reason = holder.value("message").toString();
                tally->reason = reason.isEmpty() ? t("回复无法解析", "Unreadable reply") : reason;
                verdict = "<font color=red>" + tally->reason.toHtmlEscaped() + "</font>";
            }
            // 每把密钥一行：「✅ Key-1 → 结果」；只给序号，密钥任何部分都不进日志（Agent 能读运行日志）
            server->injectLog(QString("%1 Key-%2 → %3").arg(passed ? "✅" : "❌").arg(index + 1).arg(verdict));
            if (--tally->waiting > 0) return;
            if (overlay) overlay->stop();
            server->injectLog(QString(24, QChar(0x2500))); // 一条细分隔线（─）隔开汇总
            const QString good = Theme::tone(Theme::Tone::Success).name(), bad = Theme::tone(Theme::Tone::Danger).name();
            server->injectLog(t("<b><font color='%1'>📊 测试结束！</font> <b>成功: %3</b>, <font color='%2'>失败: %4</font></b>",
                                "<b><font color='%1'>📊 Finished!</font> <b>Success: %3</b>, <font color='%2'>Failed: %4</font></b>")
                                  .arg(good, bad).arg(tally->passed).arg(tally->total - tally->passed));
            // 提示：全部通过 / 只有一把密钥时给失败原因 / 多把时给失败几把
            const qsizetype failed = tally->total - tally->passed;
            if (!toast) return;
            if (!failed) showToast(this, t("测试通过", "Test passed"));
            else showToast(this, t("测试未通过：%1", "Test failed: %1").arg(tally->total == 1 ? tally->reason
                                                                                       : t("%1/%2 把密钥失败", "%1 of %2 keys failed").arg(failed).arg(tally->total)), true);
        });
    }
}

// 提权安装内置字体到机器级（Unity 只枚举机器级字体）：弹 UAC，子进程写系统字体目录后退出
void MainWindow::onInstallFontClicked()
{
    const QString self = QCoreApplication::applicationFilePath();
    SHELLEXECUTEINFOW sei = { sizeof(sei) };
    sei.lpVerb = L"runas"; // 触发 UAC；用户拒绝则返回失败
    sei.lpFile = reinterpret_cast<const wchar_t *>(self.utf16());
    sei.lpParameters = L"--install-font";
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        LogManager::instance().addLog(m_currentLang == 1 ? "❌ 未取得管理员权限，内置字体未安装（部署时将使用系统自带中文字体）"
                                                         : "❌ Admin rights not granted; built-in font not installed (system CJK font will be used)");
        showToast(this, t("未取得管理员权限，内置字体未安装", "Admin rights not granted; built-in font not installed"), true);
        updateFontAdminState();
        return;
    }
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 30000);
        CloseHandle(sei.hProcess);
    }
    const bool ok = QFile::exists("C:/Windows/Fonts/MapleMono-NF-CN-Regular.ttf");
    LogManager::instance().addLog(ok ? (m_currentLang == 1 ? "✅ 内置字体 Maple Mono NF CN 已装入系统，下次部署的游戏将使用它"
                                                           : "✅ Built-in font installed machine-wide; next deployments will use it")
                                     : (m_currentLang == 1 ? "❌ 安装未完成（需要管理员权限），继续使用系统自带中文字体"
                                                           : "❌ Install incomplete (admin required); system CJK font stays"));
    updateFontAdminState();
}

void MainWindow::updateFontAdminState()
{
    if (!chkAdminFont) return;
    // 当前进程是否持有管理员令牌（CheckTokenMembership 对 BUILTIN\Administrators）
    bool elevated = false;
#ifdef Q_OS_WIN
    PSID adminGroup = nullptr;
    SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&ntAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminGroup)) {
        BOOL isMember = FALSE;
        if (CheckTokenMembership(nullptr, adminGroup, &isMember))
            elevated = isMember != FALSE;
        FreeSid(adminGroup);
    }
#endif
    chkAdminFont->setChecked(elevated || QFile::exists("C:/Windows/Fonts/MapleMono-NF-CN-Regular.ttf"));
}

// 只观察设置页视口：用户自己滚动/点按后，待恢复的视觉锚点作废，不和用户抢位置
bool MainWindow::eventFilter(QObject *object, QEvent *e)
{
    const auto type = e->type();
    if (m_pageScroll && object == m_pageScroll->viewport()
        && (type == QEvent::Wheel || type == QEvent::MouseButtonPress || type == QEvent::KeyPress))
        ++m_settingsUserScrollSerial;
    return QMainWindow::eventFilter(object, e);
}

// 地址栏右键：删除用户加过的地址，连同按它记下的密钥、模型与名称；内置预设与「+」删不了
void MainWindow::showAddressMenu(const QPoint &pos)
{
    QMenu menu(this);
    QAction *remove = menu.addAction(t("🗑️ 删除这个地址", "🗑️ Remove this address"));
    if (menu.exec(apiAddressCombo->mapToGlobal(pos)) != remove) return;
    const QString url = apiAddressCombo->currentText();
    if (url == "+" || isBuiltInAddress(url)) {
        QMessageBox::warning(this, t("不能删除", "Cannot remove"), t("内置预设和「+」不能删除。", "Built-in presets and \"+\" cannot be removed."));
        return;
    }
    QMessageBox box(QMessageBox::Question, t("删除地址", "Remove address"), t("删除这个自定义地址？\n", "Remove this custom address?\n") + url,
                    QMessageBox::Yes | QMessageBox::No, this);
    box.button(QMessageBox::Yes)->setText(t("确定", "OK"));
    box.button(QMessageBox::No)->setText(t("取消", "Cancel"));
    if (box.exec() != QMessageBox::Yes)
        return;

    // 配置：移出自定义列表；保存着的当前地址正是它时退回第一个预设（带上为预设记下的密钥与模型），免得下次保存又写回
    AppConfig config = ConfigManager::loadConfig();
    config.custom_api_urls.removeAll(url);
    if (addressKey(config.api_address) == addressKey(url)) {
        config.api_address = QString::fromUtf8(kApiPresets[0].url);
        config.api_key = ConfigManager::loadApiKeyForBaseUrl(config.api_address);
        config.model_name = ConfigManager::loadModelForBaseUrl(config.api_address);
    }
    ConfigManager::saveConfig(config);
    ConfigManager::removeApiKeyForBaseUrl(url);
    ConfigManager::removeModelForBaseUrl(url);
    ConfigManager::removePresetNameForBaseUrl(url);

    // 界面：删的是选中项才回到第一个预设；选中的是别的就保持选中，地址栏换回选中项（已删的地址不能留着）
    m_memoryAddress.clear(); // 已删地址的密钥与模型不再写回
    const int row = apiAddressCombo->findText(url);
    const bool selected = row >= 0 && row == apiAddressCombo->currentIndex();
    if (row >= 0) apiAddressCombo->removeItem(row);
    if (selected) apiAddressCombo->setCurrentIndex(0);
    apiAddressCombo->setEditText(apiAddressCombo->itemText(apiAddressCombo->currentIndex()));
    switchAddressMemory(); // 显示该地址记下的密钥与模型
}
