// 主窗口：四个标签页（启动|控制 / Unity Agent / 设置 / 运行日志）、语言与主题切换、游戏会话接线
// 设置页的构建与界面文案表见 MainWindowSettings.cpp，术语表编辑见 MainWindowGlossary.cpp
#include "MainWindow.h"
#include "AgentPage.h"
#include "AppVersion.h"
#include "CheatCenterWindow.h"
#include "ClassicPresetDialog.h"
#include "ConsolePresentation.h"
#include "Deployment.h"
#include "GameLauncherWidget.h"
#include "GameSessionCoordinator.h"
#include "GlossaryStore.h"
#include "LogManager.h"
#include "SegmentedTabBar.h"
#include "ShutdownDiagnostics.h"
#include "SwitchCheckBox.h"
#include "Theme.h"
#include "ThemeOverlays.h"
#include <algorithm>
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
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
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
}

MainWindow::MainWindow(QWidget *owner)
    : QMainWindow(owner)
{
    setMinimumSize(500, 600); // 设置页按 500 宽排版（窄于此会挤压成对的短设置）
    resize(minimumWidth(), 800);

    // 翻译服务由游戏会话驱动：有开启翻译的会话即启动，最后一个结束即停止
    m_sessions = new GameSessionCoordinator(server = new TranslationServer(this), this);
    connect(m_sessions, &GameSessionCoordinator::startServerRequested, this, &MainWindow::startService);
    connect(m_sessions, &GameSessionCoordinator::stopServerRequested, this, &MainWindow::stopService);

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

MainWindow::~MainWindow() { server->stopServer(); } // 先停服务线程池，再随 QObject 树析构控件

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

// 窗口骨架：分段标签（启动|控制 / Unity Agent / 设置 / 运行日志），设置页各分区见 MainWindowSettings.cpp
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
    m_agentPage->controller().setAppHost({[this] { return agentAppState(); },
                                          [this](const QString &tool, const QJsonObject &args) { return applyAgentAppTool(tool, args); }});
    // set_settings 卡片的键名 = 设置页该行的标签 / 开关文字（随界面语言）；Agent 分组加「Unity Agent · 」与翻译分组的同名行区分。
    // 值按页面的写法：超时按秒、语言写名称、主题写深色 / 浅色。页面上没有的键，卡片显示原键
    m_agentPage->setSettingLabel([this](const QString &key, QJsonValue &value) {
        if (key == "Settings/timeout_ms") value = value.toDouble() / 1000;
        if (key == "Settings/language") value = value.toVariant().toInt() == 1 ? QStringLiteral("中文") : QStringLiteral("English"); // AppConfig::language：1 = 中文
        if (key == "UI/is_dark") value = value.toVariant().toBool() ? t("深色", "Dark") : t("浅色", "Light");
        for (auto [name, combo] : {std::pair{"Network/proxy_mode", m_proxyMode}, std::pair{"Network/proxy_type", m_proxyType}}) // 存值 → 下拉上的写法
            if (const int row = combo->findData(value.toString()); key == name && row >= 0) value = combo->itemText(row);
        const QHash<QString, QWidget *> rows{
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
        return label.isEmpty() || !key.startsWith("Agent/") ? label : QStringLiteral("Unity Agent · ") + label;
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
    for (auto [overlay, button] : {std::pair{&fetchLoadingOverlay, fetchModelBtn}, std::pair{&testLoadingOverlay, testBtn}})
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
        // 语言双写 + 术语表编译：写入游戏侧 ini（XUAT 请求构造用）；本次没勾 XUAT、不兼容的 BepInEx / 其它版本的 XUAT 原样不动（启动页提示一键清理）
        const QString gd = QFileInfo(m_launcher->gameExePath()).absolutePath();
        if (xuat && !m_launcher->gameExePath().isEmpty() && deployment::bepinexInstall(gd) != deployment::Install::Incompatible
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
        }
    });

    // 服务生命周期：游戏注入成功 → 自动启动翻译服务；游戏退出 → 自动停止
    connect(m_launcher, &GameLauncherWidget::bridgeSessionReady, this, [this](const GameSession &session){
        if (!m_cheatCenter) {
            m_cheatCenter = new CheatCenterWindow(m_launchStack);
            m_launchStack->addWidget(m_cheatCenter);
            // 能力到达 = 控制已连接：Agent 绑定本会话的客户端（Agent 页本身不随会话重建）
            connect(m_cheatCenter, &CheatCenterWindow::capabilitiesChanged, this, [this](const QJsonObject &capabilities) {
                m_agentPage->bindGame(m_cheatCenter->client(), capabilities);
            });
            connect(m_cheatCenter, &CheatCenterWindow::speedControlChanged, this, &MainWindow::setSpeedHotkeys); // 有 timeScale 才占用系统热键
            // 控制台开关先同步共享代理的该会话准入，代理就绪后（开启 = 已监听）再由控制台向 Bridge 发实时 set；开关同时计入共享服务 owner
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
                QTimer::singleShot(400, this, [this, sessionId] { // 旧请求收尾数只记进运行日志，控制台行内只显示短词
                    if (const int draining = server->translationSessionState(sessionId).value("draining").toInt(); draining > 0)
                        LogManager::instance().addLog(t("翻译：%1 个旧请求收尾中", "Translation: %1 old request(s) draining").arg(draining));
                });
            });
        }
        const QString gameDir = QFileInfo(m_launcher->gameExePath()).absolutePath();
        m_cheatCenter->setGameDirectory(gameDir);
        m_cheatCenter->updateLanguage(m_currentLang);
        m_cheatCenter->openSession(session);
        m_cheatCenter->setTranslationPreference(m_launchTranslation, m_launchXuat); // 本次启动的实际值；没启用 XUAT → 本会话开关停用
        m_launchStack->setCurrentWidget(m_cheatCenter);
    });
    connect(m_launcher, &GameLauncherWidget::controlSessionDetached, this, [this] {
        setSpeedHotkeys(false);
        m_agentPage->unbindGame();
        if (m_cheatCenter) m_cheatCenter->closeSession("game-selection-changed");
        m_launchStack->setCurrentWidget(m_launcherScroll);
    });
    connect(m_launcher, &GameLauncherWidget::translationSessionStarted, this, [this](const QString &id, qint64, bool enabled, bool xuat) {
        m_launchTranslation = enabled; m_launchXuat = xuat;
        m_sessions->translationSessionStarted(id, m_launcher->translationToken(), enabled);
    });
    connect(m_launcher, &GameLauncherWidget::gameSessionEnded, this, [this](const QString &id, qint64) {
        m_sessions->gameSessionEnded(id);
    });
    connect(m_launcher, &GameLauncherWidget::gameLaunched, this, [this](){
        setSpeedHotkeys(false);
        m_agentPage->unbindGame();
        if (m_cheatCenter) m_cheatCenter->closeSession("waiting-for-bridge-handshake");
        m_launchStack->setCurrentWidget(m_launcherScroll);
        LogManager::instance().addLog(m_currentLang == 1 ? "游戏运行中，控制连接后启动页切换为游戏控制台" : "Game running; the launch tab switches to the game console after the control handshake");
    });
    connect(m_launcher, &GameLauncherWidget::gameFinished, this, [this](int){
        setSpeedHotkeys(false);
        m_agentPage->unbindGame();
        if (m_cheatCenter) m_cheatCenter->closeSession("game-exited");
        m_launchStack->setCurrentWidget(m_launcherScroll);
        shutdownDiagnostic("gameFinished UI callback enter");
        m_sessions->gameFinished();
        shutdownDiagnostic("gameFinished stopServer returned");
        LogManager::instance().addLog(m_currentLang == 1 ? "游戏已退出，正在停止翻译服务" : "Game exited, translation service stopping");
        shutdownDiagnostic("gameFinished UI callback exit");
    });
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

// —— Agent 应用工具的宿主：状态与执行都走界面上已有的同一条路径 ——
QJsonObject MainWindow::agentAppState() const
{
    const AppConfig config = getUiConfig();
    QJsonObject settings = QJsonObject::fromVariantMap(ConfigManager::settingValues(config));
    for (const char *key : {"Settings/api_key", "Agent/api_key"}) settings[key] = keyPresence(settings.value(key).toString());
    const QString exe = m_launcher->gameExePath();
    QJsonObject deploy = m_launcher->deployState();
    const bool connected = m_cheatCenter && m_cheatCenter->isSessionConnected();
    const QJsonObject game{{"selected", !exe.isEmpty()}, {"name", QFileInfo(exe).completeBaseName()}, {"exe", exe},
                           {"dir", exe.isEmpty() ? QString() : QFileInfo(exe).absolutePath()}, {"engine", deploy.take("engine")},
                           {"runtime", deploy.take("runtime")}, {"running", m_launcher->isBusy()}, {"bridgeConnected", connected}};
    QJsonArray saveFolders;
    for (const auto &[path, items] : m_launcher->saveDirs()) saveFolders.append(QJsonObject{{"path", path}, {"items", items}});
    const QJsonValue currentGame = connected ? QJsonValue(m_cheatCenter->translationState().value("actual").toString("unknown")) : QJsonValue();
    return {{"game", game}, {"deploy", deploy}, {"saveFolders", saveFolders}, {"settings", settings},
            {"translation", QJsonObject{{"defaultOn", config.translation_enabled}, {"currentGame", currentGame},
                                        {"serverRunning", m_isServerRunning}, {"port", config.port}}}};
}

QJsonObject MainWindow::applyAgentAppTool(const QString &tool, const QJsonObject &args)
{
    if (tool == "set_deploy_options") {
        for (auto it = args.begin(); it != args.end(); ++it) m_launcher->setDeployOption(it.key(), it.value().toVariant().toBool()); // true 或 "true"
        return {{"applied", m_launcher->deployState().value("options")}};
    }
    if (tool == "launch_game") { // 同「启动游戏」按钮：按钮禁用（启动器忙）时什么都不启动，如实说明原因；同步阶段的失败原因也交给模型
        const QString exe = m_launcher->gameExePath();
        if (exe.isEmpty()) return {{"error", "no-game-selected"}, {"hint", "Ask the user to pick the game exe in the 启动 tab; you cannot browse for it."}};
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
        const bool live = m_cheatCenter && m_cheatCenter->isSessionConnected();
        if (live && m_cheatCenter->translationState().value("actual") == "not-deployed") // 控制台开关停用：当前游戏没有翻译插件
            return {{"error", "translation-not-deployed"},
                    {"hint", "This game runs without the translation plugin (XUAT was unticked or did not load), so live translation can't be switched. "
                             "Tick XUAT in the launch tab (set_deploy_options) and relaunch to translate this game."}};
        if (live) m_cheatCenter->setTranslationLive(enabled);
        else m_translationEnabled->setChecked(enabled);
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
    config.api_address = apiAddressCombo->currentText();
    config.api_format = m_apiFormatCombo->currentData().toString();
    config.api_key = apiKeyEdit->text();
    config.model_name = modelCombo->currentText();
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
    // Unity Agent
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

// 关窗：只在第一次收到关闭时落盘并收尾游戏侧状态，之后直接放行
void MainWindow::closeEvent(QCloseEvent *close)
{
    close->accept();
    if (std::exchange(m_isClosing, true)) return; // 先置位再等回包：等待期间再来的关闭不会重复收尾
    ConfigManager::saveConfig(getUiConfig());
    setSpeedHotkeys(false);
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
    const QString previousModel = server->getConfig().model_name;
    LogManager::instance().addLog(previousModel == config.model_name
                                      ? t("模型保持 %1", "Model unchanged: %1").arg(config.model_name)
                                      : t("🔄 模型 %1 → %2", "🔄 Model %1 → %2").arg(previousModel, config.model_name));
    server->updateConfig(config);
    LogManager::instance().addLog(t("♻️ 服务已换用新设置", "♻️ The service now uses the new settings"));
    LogManager::instance().addLog(t("顺带测试一次连接…", "Running a quick connection test…"));
    testModelEndpoint(llm::formatFromKey(m_apiFormatCombo->currentData().toString()), apiAddressCombo->currentText(), apiKeyEdit->text(),
                      modelCombo->currentText(), testLoadingOverlay, false); // 自动测试：不弹提示，结果只进运行日志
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
    testModelEndpoint(llm::formatFromKey(m_apiFormatCombo->currentData().toString()), apiAddressCombo->currentText(), apiKeyEdit->text(),
                      modelCombo->currentText(), testLoadingOverlay);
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
