// MainWindow 设置页：滚动区、翻译分组、AnonAgent 分组、外观/关于/操作行，以及全窗口的中英文案表
#include "MainWindow.h"
#include "AgentPage.h"
#include "AppVersion.h"
#include "CardGroup.h"
#include "CheatCenterWindow.h"
#include "SwitchCheckBox.h"
#include "Theme.h"
#include "CollapsibleSection.h"
#include "ClassicPresetDialog.h"
#include "ConsolePresentation.h"
#include "GameLauncherWidget.h"
#include "UpdateChecker.h"
#include "LogManager.h"
#include <algorithm>
#include <limits>
#include <memory>
#include <QScopeGuard>
#include <QTabWidget>
#include <QScrollArea>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFileDialog>
#include <QDesktopServices>
#include <QUrl>
#include <QDialogButtonBox>
#include <QProgressBar>
#include <QProgressDialog>
#include <QSignalBlocker>
#include <QCoreApplication>
#include <QJsonObject>

namespace
{
// 一条中英对照；下拉条目另带存进配置的值（显示随语言变，存的值不变）
struct Bilingual { const char *zh; const char *en; };
struct ComboEntry { const char *value; const char *zh; const char *en; const char *code = nullptr; }; // code：XUAT 语言码（仅语言表用）

constexpr ComboEntry kSourceLanguages[] = {{"auto", "自动识别", "Detect", "auto"}, {"日语", "日语", "Japanese", "ja"},
                                           {"英语", "英语", "English", "en"}, {"中文", "中文", "Chinese", "zh"},
                                           {"韩语", "韩语", "Korean", "ko"}, {"俄语", "俄语", "Russian", "ru"}};
constexpr ComboEntry kTargetLanguages[] = {{"简体中文", "简体中文", "Simplified Chinese", "zh-CN"},
                                           {"繁體中文", "繁體中文", "Traditional Chinese", "zh-TW"}, {"English", "English", "English", "en"},
                                           {"日语", "日语", "Japanese", "ja"}, {"韩语", "韩语", "Korean", "ko"},
                                           {"俄语", "俄语", "Russian", "ru"}};
// 内置术语表（提示词）与内置词典（游戏内替换）共用同一组按游戏类型预置的词库
constexpr ComboEntry kSeedLists[] = {{"", "无", "None"}, {"galgame", "Galgame（恋爱剧情）", "Galgame (romance)"},
                                     {"adult", "Adult（成人向）", "Adult"}, {"standard", "Standard（通用 UI）", "Standard (general UI)"}};
constexpr ComboEntry kFonts[] = {{"Maple Mono NF CN", "Maple Mono NF CN（内置）", "Maple Mono NF CN (built-in)"},
                                 {"Microsoft YaHei", "Microsoft YaHei", "Microsoft YaHei"}, {"SimHei", "SimHei", "SimHei"},
                                 {"Noto Sans SC", "Noto Sans SC", "Noto Sans SC"}, {"DengXian", "DengXian", "DengXian"}};
constexpr ComboEntry kProxyModes[] = {{"none", "不使用代理", "No proxy"}, {"system", "使用系统代理", "Use system proxy"},
                                      {"custom", "自定义代理", "Custom proxy"}};
constexpr ComboEntry kProxyTypes[] = {{"http", "HTTP", "HTTP"}, {"socks5", "SOCKS5", "SOCKS5"}};
constexpr ComboEntry kTranslationSources[] = {{"api", "外部接口", "External API"},
                                              {"local", "本地模型", "Local model"}};
constexpr ComboEntry kReasoningEfforts[] = {{"default", "默认（不指定）", "Default (omit)"},
                                            {"none", "关闭 (none)", "Off (none)"},
                                            {"minimal", "极简 (minimal)", "Minimal"},
                                            {"low", "低 (low)", "Low"},
                                            {"medium", "中 (medium)", "Medium"},
                                            {"high", "高 (high)", "High"},
                                            {"xhigh", "极高 (xhigh)", "Extra High (xhigh)"},
                                            {"max", "最大 (max)", "Max"}};
// 右列按钮的文案（等宽计算要看两种语言）
constexpr Bilingual kCheckUpdate{"检测更新", "Check for updates"};
constexpr Bilingual kInstallFont{"管理员安装", "Install as admin"};
constexpr Bilingual kEditGlossary{"编辑", "Edit"};

template <size_t N> void fillCombo(QComboBox *combo, const ComboEntry (&entries)[N])
{
    for (const ComboEntry &entry : entries) combo->addItem(QString::fromUtf8(entry.zh), QString::fromUtf8(entry.value));
    combo->setSizeAdjustPolicy(QComboBox::AdjustToContents); // 换语言后按新文案重算宽度
}
template <size_t N> void relabelCombo(QComboBox *combo, const ComboEntry (&entries)[N], int language)
{
    for (int i = 0; i < int(N); ++i) combo->setItemText(i, consoleui::text(language, entries[i].zh, entries[i].en));
}

} // namespace

QString xuatLanguageCode(const QString &value, bool target)
{
    const auto find = [&](const auto &entries) {
        for (const ComboEntry &entry : entries)
            if (value == QString::fromUtf8(entry.value)) return QString::fromUtf8(entry.code);
        return value;
    };
    return target ? find(kTargetLanguages) : find(kSourceLanguages);
}

namespace
{
using cards::makeRow;

// 禁用本土化数字（zh locale 把 30 显示为苏州码子 〣〇）；数字框统一 96 宽右对齐
// 高上限 36：折行标签让行按 sizeHint 排版时，数值框（sizeHint 40）不被撑高
void numberField(QAbstractSpinBox *box) { box->setLocale(QLocale::c()); box->setFixedWidth(96); box->setMaximumHeight(36); box->setAlignment(Qt::AlignRight | Qt::AlignVCenter); }

// 短设置两两并排成一行：两列等宽，500 宽最窄窗口也不溢出
QWidget *pairRow(QLabel *leftLabel, QWidget *left, QLabel *rightLabel, QWidget *right)
{
    auto *row = new QWidget;
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(24);
    for (QLabel *label : {leftLabel, rightLabel}) if (label) label->setWordWrap(true); // 列宽不够时标签折行
    layout->addWidget(makeRow(leftLabel, left), 1);
    layout->addWidget(right ? makeRow(rightLabel, right) : new QWidget, 1); // 空占位用部件而非弹簧：弹簧旁不计间距，左列会变宽
    return row;
}

// 分区内容（R3）：本身透明，内部为「小组标题 + 卡片」序列，组间距 20；三个分区同一结构
QVBoxLayout *groupsLayout(CollapsibleSection *section)
{
    section->content()->setProperty("card", false);
    auto *layout = new QVBoxLayout(section->content());
    layout->setContentsMargins(0, 6, 0, 0);
    layout->setSpacing(20);
    return layout;
}
}

QWidget *MainWindow::buildSettingsTab(QTabWidget *tabs, QWidget *pageContent)
{
    // —— 设置页（内容套滚动区） ——
    QScrollArea *pageScroll = new QScrollArea(tabs);
    pageScroll->setWidget(pageContent);
    pageScroll->setWidgetResizable(true);
    pageScroll->setFrameShape(QFrame::NoFrame);
    pageScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    pageScroll->setObjectName("pageScroll"); // 底色由 applyTheme 全局样式随主题应用
    tabs->addTab(pageScroll, QString());
    m_pageScroll = pageScroll;
    pageScroll->viewport()->installEventFilter(this); // 用户主动滚动使待恢复锚点失效
    return pageScroll;
}

void MainWindow::buildTranslationSection(QVBoxLayout *contentLayout)
{
    QWidget *pageContent = contentLayout->parentWidget();
    // 翻译分区：标题在外；内容透明，内部为「小组标题 + 圆角卡片」序列（同 Agent / 通用分区）
    m_translationSettings = new CollapsibleSection("translationSettings", QString(), pageContent);
    QVBoxLayout *groups = groupsLayout(m_translationSettings);
    auto addGroup = [this, groups](QLabel *&title, const QList<QWidget *> &rows) { cards::addGroup(groups, title, rows, m_translationSettings->content()); };

    const auto plainButton = [this](QPushButton *&button) {
        button = new QPushButton(this);
        button->setProperty("variant", "plain");
        return button;
    };
    const auto pathCombo = [this](QComboBox *&combo) { // 可编辑路径框：长路径不把行撑宽
        combo = new QComboBox(this);
        combo->setEditable(true);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        combo->setMinimumWidth(100);
        return combo;
    };
    const auto spin = [this](QSpinBox *&box, int low, int high, int value) {
        box = new QSpinBox(this);
        box->setRange(low, high);
        box->setValue(value);
        numberField(box);
        return box;
    };
    // 所有行标签与文案都由 applyLanguage 填写，这里只建控件
    for (QLabel **label : {&lblLang, &lblDstLang, &m_lblTranslationSource, &lblApiAddr, &lblApiFormat, &lblApiKey, &lblModel,
                           &m_lblLocalStatus, &m_lblLocalModelFile, &m_lblLocalPort, &lblPort, &lblTemp, &lblCtx,
                           &lblRetry, &lblTimeout, &lblConcurrency, &lblBatchLines, &lblSysPrompt, &lblGlossary, &lblGlossaryPrompt,
                           &lblDictionary, &lblGlossarySeed, &lblFontName})
        *label = new QLabel(this);

    // —— 接口 ——
    m_translationEnabled = new SwitchCheckBox(this);
    m_translationEnabled->setObjectName("translationEnabled");
    connect(m_translationEnabled, &QCheckBox::toggled, this, [this] { ConfigManager::saveConfig(getUiConfig()); });
    // 游戏语言 → 翻译为：写进游戏侧 ini，也进提示词；两只下拉与「翻译为」同一行
    m_srcLangCombo = new QComboBox(this);
    fillCombo(m_srcLangCombo, kSourceLanguages);
    m_dstLangCombo = new QComboBox(this);
    fillCombo(m_dstLangCombo, kTargetLanguages);
    auto *langRow = new QWidget(this);
    auto *langLayout = new QHBoxLayout(langRow);
    langLayout->setContentsMargins(0, 0, 0, 0);
    langLayout->setSpacing(8);
    for (QWidget *w : {static_cast<QWidget *>(m_srcLangCombo), static_cast<QWidget *>(lblDstLang), static_cast<QWidget *>(m_dstLangCombo)})
        langLayout->addWidget(w);

    // 接口地址：内置服务商 + 用户加过的地址（由 restoreSettings 补入）+ 末尾「+」新建；右键可删自定义地址
    pathCombo(apiAddressCombo)->setMinimumHeight(28);
    apiAddressCombo->setContextMenuPolicy(Qt::CustomContextMenu); // 菜单见 showAddressMenu
    connect(apiAddressCombo, &QComboBox::customContextMenuRequested, this, &MainWindow::showAddressMenu);
    for (const auto &preset : kApiPresets) apiAddressCombo->addItem(QString::fromUtf8(preset.url));
    apiAddressCombo->addItem("+");
    m_apiFormatCombo = new QComboBox(this);
    m_apiFormatCombo->setObjectName("apiFormat");
    for (const char *format : {"Chat Completions", "Responses", "Anthropic Messages", "Gemini"}) // 顺序即 llm::ApiFormat
        m_apiFormatCombo->addItem(format, llm::formatKey(llm::ApiFormat(m_apiFormatCombo->count())));
    // 点「+」前地址栏里的文字（含手填、未进下拉的地址）：取消对话框时原样放回
    auto addressBeforePlus = std::make_shared<QString>();
    connect(apiAddressCombo, &QComboBox::currentTextChanged, this, [addressBeforePlus](const QString &text) { if (text != "+") *addressBeforePlus = text; });
    connect(apiAddressCombo, &QComboBox::activated, this, [this, addressBeforePlus](int index) {
        const QString picked = apiAddressCombo->itemText(index);
        for (const auto &preset : kApiPresets) // 选内置服务商时接口格式跟着换
            if (picked == preset.url) m_apiFormatCombo->setCurrentIndex(m_apiFormatCombo->findData(preset.format));
        if (picked != "+") return;
        const QString before = *addressBeforePlus;
        { QSignalBlocker quiet(apiAddressCombo); apiAddressCombo->setCurrentIndex(0); } // 「+」只是入口，不留作当前项
        ClassicPresetDialog dialog(this, m_currentLang, m_apiFormatCombo->currentData().toString());
        if (dialog.exec() != QDialog::Accepted) {
            apiAddressCombo->setEditText(before);
            return;
        }
        const QString url = dialog.url();
        AppConfig saved = ConfigManager::loadConfig();
        if (!saved.custom_api_urls.contains(url)) saved.custom_api_urls << url;
        ConfigManager::saveConfig(saved);
        ConfigManager::saveApiKeyForBaseUrl(url, dialog.key(), "config.ini");
        ConfigManager::saveModelForBaseUrl(url, dialog.model(), "config.ini");
        if (dialog.name().isEmpty()) ConfigManager::removePresetNameForBaseUrl(url, "config.ini");
        else ConfigManager::savePresetNameForBaseUrl(url, dialog.name(), "config.ini");
        int row = apiAddressCombo->findText(url);
        if (row < 0) apiAddressCombo->insertItem(row = apiAddressCombo->count() - 1, url); // 新地址排在「+」前
        apiAddressCombo->setItemData(row, dialog.name().isEmpty() ? t("自定义接口地址", "Custom endpoint") : dialog.name(), Qt::ToolTipRole);
        apiAddressCombo->setCurrentIndex(row);
        apiKeyEdit->setText(dialog.key());
        modelCombo->setCurrentText(dialog.model());
    });
    apiKeyEdit = new QLineEdit(this);
    // 模型：可手填，也可从接口拉取列表
    auto *modelRow = new QWidget(this);
    modelRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *modelLayout = new QHBoxLayout(modelRow);
    modelLayout->setContentsMargins(QMargins());
    modelLayout->setSpacing(5);
    connect(plainButton(fetchModelBtn), &QPushButton::clicked, this, [this] {
        fetchModelList(llm::formatFromKey(m_apiFormatCombo->currentData().toString()), apiAddressCombo->currentText(), apiKeyEdit->text(), modelCombo, fetchLoadingOverlay);
    });
    connect(plainButton(testBtn), &QPushButton::clicked, this, &MainWindow::testCurrentEndpoint); // 「测试」紧随「拉取列表」（同 AnonAgent 模型行）
    testBtn->setObjectName("testConfig");
    modelCombo = new QComboBox(this);
    modelCombo->setEditable(true); modelCombo->setMinimumHeight(28); // 可手填，也可点「获取模型」填入列表；与地址栏同高
    for (auto [part, stretch] : {std::pair<QWidget *, int>{modelCombo, 1}, {fetchModelBtn, 0}, {testBtn, 0}}) modelLayout->addWidget(part, stretch); // 下拉吃掉剩余宽度

    // 接口来源：外部接口 / 本地模型（无损切换，不清空外部接口字段）
    m_translationSourceCombo = new QComboBox(this);
    m_translationSourceCombo->setObjectName("translationSourceCombo");
    fillCombo(m_translationSourceCombo, kTranslationSources);
    connect(m_translationSourceCombo, &QComboBox::currentIndexChanged, this, &MainWindow::updateTranslationSourceUi);

    // 本地模型行控件
    m_localStatusLabel = new QLabel(this);
    m_localStatusLabel->setObjectName("localModelStatusLabel");
    m_localStatusLabel->setWordWrap(true);
    m_localStatusLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_localStatusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    plainButton(m_localActionBtn)->setObjectName("localModelActionBtn");
    connect(m_localActionBtn, &QPushButton::clicked, this, &MainWindow::onLocalModelActionClicked);
    plainButton(m_localTestBtn)->setObjectName("localModelTestBtn");
    m_localTestBtn->setProperty("flushRight", true);
    m_localTestBtn->setEnabled(false);
    connect(m_localTestBtn, &QPushButton::clicked, this, &MainWindow::testCurrentEndpoint);
    auto *localStatusRow = new QWidget(this);
    localStatusRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *localStatusLayout = new QHBoxLayout(localStatusRow);
    localStatusLayout->setContentsMargins(QMargins());
    localStatusLayout->setSpacing(5);
    localStatusLayout->addWidget(m_localStatusLabel, 1);
    localStatusLayout->addWidget(m_localActionBtn, 0);
    localStatusLayout->addWidget(m_localTestBtn, 0);

    m_localModelCombo = new QComboBox(this);
    m_localModelCombo->setObjectName("localModelCombo");
    m_localModelCombo->setEditable(false);
    m_localModelCombo->setMinimumHeight(28);
    m_localModelCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_localModelCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_localModelCombo->setMinimumWidth(100);
    connect(m_localModelCombo, &QComboBox::currentIndexChanged, this, &MainWindow::onLocalModelSelected);
    plainButton(m_localRefreshBtn)->setObjectName("localModelRefreshBtn");
    connect(m_localRefreshBtn, &QPushButton::clicked, this, &MainWindow::onLocalModelRefreshClicked);
    plainButton(m_localOpenDirBtn)->setObjectName("localModelOpenDirBtn");
    m_localOpenDirBtn->setProperty("flushRight", true);
    connect(m_localOpenDirBtn, &QPushButton::clicked, this, &MainWindow::onLocalModelOpenDirClicked);
    auto *localFileRow = new QWidget(this);
    localFileRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *localFileLayout = new QHBoxLayout(localFileRow);
    localFileLayout->setContentsMargins(QMargins());
    localFileLayout->setSpacing(5);
    localFileLayout->addWidget(m_localModelCombo, 1);
    localFileLayout->addWidget(m_localRefreshBtn, 0);
    localFileLayout->addWidget(m_localOpenDirBtn, 0);

    spin(m_localPortSpin, 1, 65535, 8080)->setObjectName("localModelPortSpin");
    m_localGpuSwitch = new SwitchCheckBox(this);
    m_localGpuSwitch->setObjectName("localModelGpuSwitch");
    m_localGpuSwitch->setChecked(true);
    m_localAutoStartSwitch = new SwitchCheckBox(this);
    m_localAutoStartSwitch->setObjectName("localModelAutoStartSwitch");
    m_localAutoStartSwitch->setChecked(true);

    // —— 请求参数 ——（数值框不设额外校验，范围只是控件本身的上下限）
    spin(portEdit, 1, 65535, 6800);
    spin(retrySpin, 1, 10, 3);
    spin(timeoutSpin, 5, 300, 30);
    spin(contextSpin, 0, 100, 0);
    // 并发数 / 每批行数：写进游戏 ini 的 MaxConcurrentTranslations / MaxTranslationsPerRequest，端点插件在 XUAT 初始化时读取
    spin(concSpin, 1, std::numeric_limits<int>::max(), 8);
    spin(batchSpin, 1, std::numeric_limits<int>::max(), 10);
    numberField(tempSpin = new QDoubleSpinBox(this));
    tempSpin->setRange(0.0, 2.0); tempSpin->setSingleStep(0.1); // 温度 0–2，每次 ±0.1
    m_streamSwitch = new SwitchCheckBox(this);
    m_streamSwitch->setObjectName("streamEnabled");

    // —— 提示词 ——：标签在上，文本框占满卡片宽
    (systemPromptEdit = new QTextEdit(this))->setFixedHeight(166); // 约 8 行，更长时框内滚动
    chkLockSysPrompt = new SwitchCheckBox(this);
    auto *promptRow = new QWidget(this);
    auto *promptLayout = new QVBoxLayout(promptRow);
    promptLayout->setContentsMargins(0, 10, 0, 12);
    promptLayout->setSpacing(8);
    promptLayout->addWidget(lblSysPrompt);
    promptLayout->addWidget(systemPromptEdit);

    // —— 术语与词典 ——
    // 导入的术语表占两行：上行「名称 …… 开关」，下行「路径 | 浏览 | 打开 | 编辑」
    chkGlossary = new SwitchCheckBox(this);
    pathCombo(glossaryCombo)->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(glossaryCombo, &QComboBox::customContextMenuRequested, this, &MainWindow::showGlossaryMenu);
    connect(plainButton(btnSelectGlossary), &QPushButton::clicked, this, &MainWindow::chooseGlossary);
    btnSelectGlossary->setContextMenuPolicy(Qt::CustomContextMenu); // 右键同路径框：移除 / 清空历史
    connect(btnSelectGlossary, &QPushButton::customContextMenuRequested, this, &MainWindow::showGlossaryMenu);
    connect(plainButton(btnOpenAuto), &QPushButton::clicked, this, &MainWindow::openTranslationCache);
    connect(plainButton(editGlossaryBtn), &QPushButton::clicked, this, [this] { openFileEditor(glossaryCombo, "术语表", "glossary"); });
    auto *glossaryRow = new QWidget(this);
    auto *glossaryRowLayout = new QVBoxLayout(glossaryRow);
    glossaryRowLayout->setContentsMargins(0, 8, 0, 8);
    glossaryRowLayout->setSpacing(6);
    auto *glossaryHead = new QHBoxLayout;
    glossaryHead->setSpacing(8);
    glossaryHead->addWidget(lblGlossary);
    glossaryHead->addStretch(1);
    glossaryHead->addWidget(chkGlossary);
    auto *glossaryLine = new QWidget(glossaryRow);
    auto *glossaryLineLayout = new QHBoxLayout(glossaryLine);
    glossaryLineLayout->setContentsMargins(0, 0, 0, 0);
    glossaryLineLayout->setSpacing(4);
    glossaryLineLayout->addWidget(glossaryCombo, 1);
    for (QPushButton *button : {btnSelectGlossary, btnOpenAuto, editGlossaryBtn}) glossaryLineLayout->addWidget(button);
    glossaryRowLayout->addLayout(glossaryHead);
    glossaryRowLayout->addWidget(glossaryLine);
    glossaryPromptCombo = new QComboBox(this); // 提示词用的内置术语（只读，按游戏类型）
    fillCombo(glossaryPromptCombo, kSeedLists);
    glossarySeedCombo = new QComboBox(this);   // 游戏内替换用的内置词典
    fillCombo(glossarySeedCombo, kSeedLists);
    // 导入的词典：开关一行 + 路径行（选择… / 打开 / 编辑 与术语表路径行同列）
    chkDictionary = new SwitchCheckBox(this);
    pathCombo(dictionaryCombo);
    connect(plainButton(btnSelectDictionary), &QPushButton::clicked, this, [this] {
        const QString file = QFileDialog::getOpenFileName(this, t("选择词典", "Choose a dictionary"), QString(),
                                                          t("词典 (*.txt);;所有文件 (*)", "Dictionary (*.txt);;All files (*)"));
        if (!file.isEmpty()) dictionaryCombo->setCurrentText(file);
    });
    connect(plainButton(btnOpenDictionary), &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(dictionaryCombo->currentText()));
    });
    connect(plainButton(editDictionaryBtn), &QPushButton::clicked, this, [this] { openFileEditor(dictionaryCombo, "词典", "dictionary"); });
    auto *dictionaryLine = new QWidget(this);
    auto *dictionaryLayout = new QHBoxLayout(dictionaryLine);
    dictionaryLayout->setContentsMargins(0, 0, 0, 0);
    dictionaryLayout->setSpacing(4);
    dictionaryLayout->addWidget(dictionaryCombo, 1);
    for (QPushButton *button : {btnSelectDictionary, btnOpenDictionary, editDictionaryBtn}) dictionaryLayout->addWidget(button);
    for (QComboBox *combo : {glossaryCombo, dictionaryCombo}) combo->setProperty("leading", true); // 行首路径框：文字对齐标签列
    // 行尾链接：文字右缘贴齐卡片内缘，与开关 / 下拉箭头同一右缘
    for (QPushButton *button : {testBtn, editGlossaryBtn, editDictionaryBtn}) button->setProperty("flushRight", true);
    for (QPushButton *button : {editGlossaryBtn, editDictionaryBtn}) button->setCursor(Qt::PointingHandCursor);

    // —— 字体 ——：默认内置 Maple；没装进系统时部署自动改用系统自带中文字体
    fontNameCombo = new QComboBox(this);
    fontNameCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    fontNameCombo->setMinimumWidth(100);
    fillCombo(fontNameCombo, kFonts);
    fontNameCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon); // 宽度随行，不按最长项撑开
    fontInstallBtn = new QPushButton(this);
    connect(fontInstallBtn, &QPushButton::clicked, this, &MainWindow::onInstallFontClicked);
    chkAdminFont = new SwitchCheckBox(this);
    chkAdminFont->setEnabled(false); // 只显示状态，不可点
    updateFontAdminState();
    QWidget *fontAdminRow = makeRow(nullptr, chkAdminFont); // 状态开关占满左侧，「管理员安装」贴右
    auto *fontAdminLayout = static_cast<QHBoxLayout *>(fontAdminRow->layout());
    fontAdminLayout->addWidget(fontInstallBtn);
    fontAdminLayout->setStretchFactor(chkAdminFont, 1);

    auto *sourcePanel = new QWidget(this);
    auto *sourcePanelLayout = new QVBoxLayout(sourcePanel);
    sourcePanelLayout->setContentsMargins(0, 0, 0, 0);
    sourcePanelLayout->setSpacing(0);

    m_externalApiPane = new QWidget(sourcePanel);
    auto *externalLayout = new QVBoxLayout(m_externalApiPane);
    cards::addRows(externalLayout, {makeRow(lblApiAddr, apiAddressCombo), makeRow(lblApiFormat, m_apiFormatCombo),
                                    makeRow(lblApiKey, apiKeyEdit), makeRow(lblModel, modelRow)});
    externalLayout->setContentsMargins(0, 0, 0, 0);

    m_localModelPane = new QWidget(sourcePanel);
    auto *localLayout = new QVBoxLayout(m_localModelPane);
    cards::addRows(localLayout, {makeRow(m_lblLocalStatus, localStatusRow), makeRow(m_lblLocalModelFile, localFileRow),
                                 makeRow(m_lblLocalPort, m_localPortSpin), makeRow(nullptr, m_localGpuSwitch),
                                 makeRow(nullptr, m_localAutoStartSwitch)});
    localLayout->setContentsMargins(0, 0, 0, 0);
    m_localModelPane->setVisible(false);

    sourcePanelLayout->addWidget(m_externalApiPane);
    sourcePanelLayout->addWidget(m_localModelPane);

    addGroup(m_grpApi, {makeRow(nullptr, m_translationEnabled), makeRow(lblLang, langRow),
                        makeRow(m_lblTranslationSource, m_translationSourceCombo), sourcePanel});
    addGroup(m_grpParams, {pairRow(lblPort, portEdit, lblTemp, tempSpin), pairRow(lblCtx, contextSpin, lblRetry, retrySpin),
                           pairRow(lblConcurrency, concSpin, lblBatchLines, batchSpin), pairRow(lblTimeout, timeoutSpin, nullptr, m_streamSwitch)});
    addGroup(m_grpPrompt, {promptRow, makeRow(nullptr, chkLockSysPrompt)});
    addGroup(m_grpGlossary, {glossaryRow, makeRow(lblGlossaryPrompt, glossaryPromptCombo),
                             makeRow(lblDictionary, chkDictionary), makeRow(nullptr, dictionaryLine),
                             makeRow(lblGlossarySeed, glossarySeedCombo)});
    addGroup(m_grpFont, {makeRow(lblFontName, fontNameCombo), fontAdminRow});
    buildVlmSettingsCard(groups);

    contentLayout->addWidget(m_translationSettings);
}

void MainWindow::buildAgentSection(QVBoxLayout *contentLayout)
{
    QWidget *pageContent = contentLayout->parentWidget();
    auto lineEdit = [](QWidget *parent, const QString &name, bool password = false) {
        auto *edit = new QLineEdit(parent);
        edit->setObjectName(name);
        if (password) edit->setEchoMode(QLineEdit::Password);
        return edit;
    };
    auto countSpin = [](QWidget *parent, const QString &name) {
        auto *spin = new QSpinBox(parent);
        spin->setObjectName(name);
        numberField(spin);
        spin->setRange(0, std::numeric_limits<int>::max());
        return spin;
    };
    auto temperatureSpin = [](QWidget *parent, const QString &name) {
        auto *spin = new QDoubleSpinBox(parent);
        spin->setObjectName(name);
        numberField(spin);
        spin->setRange(0, 2);
        spin->setSingleStep(0.1);
        return spin;
    };
    m_agentSettings = new CollapsibleSection("agentSettings", tr("AnonAgent 设置"), pageContent);
    QVBoxLayout *groups = groupsLayout(m_agentSettings);
    QWidget *agentCard = m_agentSettings->content();
    m_agentAddress = lineEdit(agentCard, "agentApiAddress");
    m_agentAddress->setPlaceholderText("https://api.example.com/provider");
    m_agentKey = lineEdit(agentCard, "agentApiKey", true);
    m_agentModel = new QComboBox(agentCard); // 同翻译模型行：可手填，也可「拉取列表」填入
    m_agentModel->setObjectName("agentModel");
    m_agentModel->setEditable(true); m_agentModel->setMinimumHeight(28);
    m_agentWindowCombo = new QComboBox(agentCard);
    m_agentWindowCombo->setObjectName("agentContextWindow");
    for (const auto &[text, tokens] : {std::pair{"128K", 128000}, {"256K", 256000}, {"1M", 1000000}, {"", 0}}) m_agentWindowCombo->addItem(text, tokens); // 0 = 自定义，文案由 applyLanguage 设置
    m_agentWindowCombo->setMinimumWidth(96); // 与数值框同宽
    m_agentWindowCustom = countSpin(agentCard, "agentContextWindowCustom");
    m_agentWindowCustom->setRange(1, 2000000); // 控件量程（K × 1000 仍在 int 内），不是产品上限
    m_agentWindowCustom->setSuffix(QStringLiteral(" K"));
    m_agentWindowCustom->setValue(128);
    m_agentWindowCustom->setVisible(false);
    connect(m_agentWindowCombo, &QComboBox::currentIndexChanged, this, [this] { m_agentWindowCustom->setVisible(!m_agentWindowCombo->currentData().toInt()); });
    auto *windowRow = new QWidget(agentCard);
    auto *windowLayout = new QHBoxLayout(windowRow);
    windowLayout->setContentsMargins(QMargins());
    windowLayout->setSpacing(8);
    windowLayout->addWidget(m_agentWindowCombo);
    windowLayout->addWidget(m_agentWindowCustom);
    m_agentTemperature = temperatureSpin(agentCard, "agentTemperature");
    m_agentTimeout = countSpin(agentCard, "agentTimeout");
    m_agentTimeout->setSpecialValueText(tr("不限"));
    m_agentSendTemperature = new SwitchCheckBox(tr("发送温度参数"), agentCard);
    m_agentVision = new SwitchCheckBox(tr("视觉截屏"), agentCard);
    m_agentVision->setObjectName("agentVision");
    m_lblAgentReasoning = new QLabel(agentCard);
    m_agentReasoningCombo = new QComboBox(agentCard);
    m_agentReasoningCombo->setObjectName("agentReasoningEffortCombo");
    fillCombo(m_agentReasoningCombo, kReasoningEfforts);
    // 接口格式：条目与宽度同翻译卡片的格式下拉
    m_agentFormatCombo = new QComboBox(agentCard);
    m_agentFormatCombo->setObjectName("agentApiFormat");
    for (int k = 0; k < m_apiFormatCombo->count(); ++k) m_agentFormatCombo->addItem(m_apiFormatCombo->itemText(k), m_apiFormatCombo->itemData(k));
    m_agentFormatCombo->setMinimumWidth(m_apiFormatCombo->minimumWidth());
    // 模型行的「拉取列表」「测试」：同翻译模型行，各自转圈，转圈期间再点不重发
    auto *agentFetch = new QPushButton(agentCard);
    agentFetch->setObjectName("agentFetch");
    auto *agentTest = new QPushButton(tr("测试"), agentCard);
    agentTest->setObjectName("agentTest");
    agentTest->setProperty("flushRight", true); // 行尾链接：文字右缘贴齐卡片内缘
    for (QPushButton *button : {agentFetch, agentTest}) button->setProperty("variant", "plain");
    auto *agentFetchOverlay = new LoadingOverlay(agentFetch), *agentTestOverlay = new LoadingOverlay(agentTest);
    const auto agentFormat = [this] { return llm::formatFromKey(m_agentFormatCombo->currentData().toString()); };
    connect(agentFetch, &QPushButton::clicked, this, [this, agentFormat, agentFetchOverlay] {
        fetchModelList(agentFormat(), m_agentAddress->text().trimmed(), m_agentKey->text(), m_agentModel, agentFetchOverlay);
    });
    connect(agentTest, &QPushButton::clicked, this, [this, agentFormat, agentTestOverlay] {
        testModelEndpoint(agentFormat(), m_agentAddress->text().trimmed(), m_agentKey->text(), m_agentModel->currentText().trimmed(), agentTestOverlay);
    });
    for (QLabel *&label : m_agentLabels) label = new QLabel; // 文案由 updateUIText 按语言设置
    // 模型行：下拉吃掉剩余宽度，「拉取列表」「测试」贴在右侧（同翻译分区的模型行）
    auto *modelRow = new QWidget(agentCard);
    modelRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *modelLayout = new QHBoxLayout(modelRow);
    modelLayout->setContentsMargins(QMargins());
    modelLayout->setSpacing(5);
    modelLayout->addWidget(m_agentModel, 1);
    modelLayout->addWidget(agentFetch);
    modelLayout->addWidget(agentTest);
    cards::addGroup(groups, m_grpAgentApi, {makeRow(m_agentLabels[0], m_agentAddress), makeRow(m_agentLabels[6], m_agentFormatCombo),
                                            makeRow(m_agentLabels[1], m_agentKey), makeRow(m_agentLabels[2], modelRow)}, agentCard);
    cards::addGroup(groups, m_grpAgentParams, {makeRow(m_agentLabels[3], windowRow),
                                               pairRow(m_agentLabels[4], m_agentTemperature, nullptr, m_agentSendTemperature),
                                               pairRow(m_agentLabels[5], m_agentTimeout, nullptr, m_agentVision),
                                               makeRow(m_lblAgentReasoning, m_agentReasoningCombo)}, agentCard);
    contentLayout->addWidget(m_agentSettings);
}

void MainWindow::buildGeneralSection(QVBoxLayout *contentLayout)
{
    // —— 「关于」卡片控件（版本 + GitHub 链接 + 检测更新，布局见页尾）——
    m_versionLabel = new QLabel(this);
    m_versionLabel->setObjectName("versionLabel");
    m_githubLink = new QLabel(this);
    m_githubLink->setTextFormat(Qt::RichText);
    m_githubLink->setOpenExternalLinks(true);
    m_githubLink->setText(QStringLiteral("<a href=\"https://github.com/bingjuu/anonGameTools\">GitHub</a>")); // 中英文相同，不随语言切换
    m_checkUpdateButton = new QPushButton(this);
    m_checkUpdateButton->setObjectName("checkUpdatesButton");
    m_updateStatusLabel = new QLabel(this);
    m_updateStatusLabel->setObjectName("updateStatusLabel");
    m_updateStatusLabel->setWordWrap(true);
    m_updateStatusLabel->hide();
    // 文本为空时隐藏；失败用 danger，其余 secondary
    auto setUpdateStatus = [this](const QString &text, const char *tone = "secondary") {
        m_updateStatusLabel->setText(text);
        Theme::setTone(m_updateStatusLabel, tone);
        m_updateStatusLabel->setVisible(!text.isEmpty());
        if (qstrcmp(tone, "danger") == 0) LogManager::instance().addLog(text.toHtmlEscaped()); // 更新失败同步进运行日志
    };

    m_updater = new UpdateChecker(this);
    connect(m_updater, &UpdateChecker::updateAvailable, this, [this, setUpdateStatus](const QJsonObject &meta) {
        QDialog dialog(this);
        dialog.setWindowTitle(m_currentLang == 1 ? "发现新版本" : "Update available");
        auto *layout = new QVBoxLayout(&dialog);
        auto *headline = new QLabel(m_currentLang == 1
            ? QString("新版本 v%1 可用：").arg(meta.value("version").toString())
            : QString("New version v%1:").arg(meta.value("version").toString()), &dialog);
        headline->setTextFormat(Qt::RichText);
        auto *notes = new QPlainTextEdit(meta.value("notes").toString(), &dialog);
        notes->setReadOnly(true);
        notes->setFixedHeight(160);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        buttons->button(QDialogButtonBox::Ok)->setProperty("variant", "primary");
        buttons->button(QDialogButtonBox::Ok)->setText(m_currentLang == 1 ? "立即更新" : "Update now");
        buttons->button(QDialogButtonBox::Cancel)->setText(m_currentLang == 1 ? "取消" : "Cancel");
        layout->addWidget(headline);
        layout->addWidget(notes);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        if (dialog.exec() != QDialog::Accepted) {
            setUpdateStatus(QString());
            m_checkUpdateButton->setEnabled(true);
            restoreSettingsAnchor();
            return;
        }
        auto *progress = new QProgressDialog(
            t("正在下载更新…", "Downloading update…"),
            t("取消", "Cancel"), 0, 100, this);
        progress->setWindowTitle(t("软件更新", "Software update"));
        progress->setWindowModality(Qt::WindowModal);
        progress->setMinimumDuration(0);
        progress->setMinimumWidth(360);
        progress->setAutoClose(false);
        progress->setAutoReset(false);
        progress->setAttribute(Qt::WA_DeleteOnClose, true);
        auto *bar = new QProgressBar(progress);
        bar->setTextVisible(false);
        progress->setBar(bar);
        progress->setRange(0, 100);
        setUpdateStatus(t("正在下载更新…", "Downloading update…"), "secondary");
        auto closeProgress = [progress] {
            const QSignalBlocker quiet(progress);
            progress->close();
        };
        auto progressConn = std::make_shared<QMetaObject::Connection>();
        *progressConn = connect(m_updater, &UpdateChecker::downloadProgress, progress,
                [this, progress, bar](qint64 received, qint64 total) {
                    if (progress->wasCanceled() || !progress->isVisible()) return;
                    if (total > 0) {
                        const int percent = int(std::clamp<qint64>(received * 100 / total, 0, 100));
                        progress->setLabelText(QStringLiteral("%1 %2%").arg(t("正在下载更新…", "Downloading update…")).arg(percent));
                        if (bar->minimum() != 0 || bar->maximum() != 100) bar->setRange(0, 100);
                        bar->setValue(percent);
                    } else {
                        progress->setLabelText(t("正在下载更新…", "Downloading update…"));
                        if (bar->minimum() != 0 || bar->maximum() != 0) bar->setRange(0, 0);
                    }
                });
        connect(m_updater, &UpdateChecker::preparing, progress, [this, progress, bar, progressConn, setUpdateStatus] {
            QObject::disconnect(*progressConn);
            if (progress->wasCanceled() || !progress->isVisible()) return;
            progress->setLabelText(t("正在校验并准备更新…", "Verifying and preparing update…"));
            bar->setRange(0, 0);
            setUpdateStatus(t("正在校验并准备更新…", "Verifying and preparing update…"), "secondary");
        });
        connect(progress, &QProgressDialog::canceled, m_updater, &UpdateChecker::cancel);
        connect(m_updater, &UpdateChecker::readyToApply, progress, [this, closeProgress, setUpdateStatus](const QString &) {
            QString error;
            const bool started = m_updater->apply(&error); // 先启动替换再关进度框：close() 会发 canceled，不得先于 apply
            closeProgress();
            if (started) {
                LogManager::instance().addLog(t("更新完成，正在重启…", "Update finished, restarting…"));
                QCoreApplication::exit();
            } else {
                setUpdateStatus(t("更新失败：", "Update failed: ") + error, "danger");
                m_checkUpdateButton->setEnabled(true);
                restoreSettingsAnchor();
            }
        });
        connect(m_updater, &UpdateChecker::failed, progress, [closeProgress](const QString &) { closeProgress(); });
        connect(m_updater, &UpdateChecker::cancelled, progress, [closeProgress] { closeProgress(); });
        bar->setValue(0);
        progress->show();
        m_updater->downloadAndPrepare(meta);
    });
    connect(m_updater, &UpdateChecker::upToDate, this, [this, setUpdateStatus] {
        setUpdateStatus(t("当前已是最新版本", "You are up to date"), "secondary");
        m_checkUpdateButton->setEnabled(true);
        restoreSettingsAnchor();
    });
    connect(m_updater, &UpdateChecker::failed, this, [this, setUpdateStatus](const QString &reason) {
        setUpdateStatus(t("更新失败：", "Update failed: ") + reason, "danger");
        m_checkUpdateButton->setEnabled(true);
        restoreSettingsAnchor();
    });
    connect(m_updater, &UpdateChecker::cancelled, this, [this, setUpdateStatus] {
        setUpdateStatus(QString());
        m_checkUpdateButton->setEnabled(true);
        restoreSettingsAnchor();
    });
    connect(m_updater, &UpdateChecker::checkFailed, this, [this, setUpdateStatus](const QString &reason) {
        setUpdateStatus(m_currentLang == 1
            ? "检查失败：无法连接 GitHub；可配置代理后重试，或到 Release 页手动下载。（" + reason + "）"
            : "Check failed: cannot reach GitHub; configure a proxy or download from the Releases page. (" + reason + ")", "danger");
        m_checkUpdateButton->setEnabled(true);
        restoreSettingsAnchor();
    });
    connect(m_checkUpdateButton, &QPushButton::clicked, this, [this, setUpdateStatus] {
        captureSettingsAnchor();
        m_checkUpdateButton->setEnabled(false);
        setUpdateStatus(m_currentLang == 1 ? "正在检查更新…" : "Checking for updates…", "secondary");
        m_updater->checkForUpdates();
    });

    // —— 底部：外观 / 关于 / 操作行 ——
    auto createBtn = [this](QPushButton *&btnPtr)
    {
        btnPtr = new QPushButton(this);
        btnPtr->setCursor(Qt::PointingHandCursor);
        return btnPtr;
    };
    createBtn(loadBtn); createBtn(exportBtn); createBtn(saveBtn);
    createBtn(themeBtn); createBtn(langBtn);
    saveBtn->setObjectName("saveSettings"); // 全局保存入口，测试据此定位
    saveBtn->setProperty("variant", "primary");
    for (QPushButton *button : {loadBtn, exportBtn}) button->setProperty("variant", "plain");

    // 「通用」分区：外观 / 关于，默认展开
    m_generalSettings = new CollapsibleSection("generalSettings", QString(), contentLayout->parentWidget());
    QVBoxLayout *groups = groupsLayout(m_generalSettings);
    QWidget *general = m_generalSettings->content();
    m_lblTheme = new QLabel(this);
    m_lblLanguage = new QLabel(this);
    cards::addGroup(groups, m_appearanceTitle, {makeRow(m_lblTheme, themeBtn), makeRow(m_lblLanguage, langBtn)}, general);
    // 网络：代理模式一行；「自定义代理」时多出类型、地址两行（applyProxy 显示 / 收起）
    for (QLabel **label : {&m_lblProxy, &m_lblProxyType, &m_lblProxyAddress}) *label = new QLabel(this);
    fillCombo(m_proxyMode = new QComboBox(this), kProxyModes);
    m_proxyMode->setCurrentIndex(m_proxyMode->findData("system"));
    fillCombo(m_proxyType = new QComboBox(this), kProxyTypes);
    m_proxyAddress = new QLineEdit(this);
    m_proxyAddress->setPlaceholderText(QStringLiteral("127.0.0.1:7890"));
    m_proxyAddress->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed); // 与两只下拉同列同宽（applyLanguage 定宽）
    m_proxyAddress->setProperty("leading", true); // 去掉 2px 左内边距：编辑框自带 2px 文字边距，文字与下拉文字同一左缘
    cards::addGroup(groups, m_networkTitle, {makeRow(m_lblProxy, m_proxyMode), makeRow(m_lblProxyType, m_proxyType),
                                             makeRow(m_lblProxyAddress, m_proxyAddress)}, general);
    connect(m_proxyMode, &QComboBox::currentIndexChanged, this, &MainWindow::applyProxy);
    connect(m_proxyType, &QComboBox::currentIndexChanged, this, &MainWindow::applyProxy);
    connect(m_proxyAddress, &QLineEdit::editingFinished, this, &MainWindow::applyProxy);
    QWidget *versionRow = makeRow(m_versionLabel, m_checkUpdateButton);
    // GitHub 紧随版本号在左（伸展占位），「检测更新」靠右与上方右列按钮对齐
    static_cast<QHBoxLayout *>(versionRow->layout())->setStretch(0, 0);
    static_cast<QHBoxLayout *>(versionRow->layout())->insertWidget(1, m_githubLink, 1);
    m_updateGroup = cards::addGroup(groups, m_aboutTitle, {versionRow}, general);
    m_updateGroup->setObjectName("updateGroup");
    m_generalSettings->toggle()->setChecked(true);
    contentLayout->addWidget(m_generalSettings);
    contentLayout->addWidget(m_updateStatusLabel);

    // 操作行：左侧次要操作（plain），右侧唯一主按钮
    QHBoxLayout *actionRow = new QHBoxLayout;
    actionRow->setSpacing(4);
    actionRow->setContentsMargins(8, 0, 0, 0); // plain 按钮自带 8px 内边距：文字与卡片内文字（16px）左对齐
    actionRow->addWidget(loadBtn);
    actionRow->addWidget(exportBtn);
    actionRow->addStretch(1);
    actionRow->addWidget(saveBtn);
    contentLayout->addLayout(actionRow);
    // 弹簧吸收页面剩余高度：否则 QVBoxLayout 把多余空间平摊给各 item，折叠态各组被撑开
    contentLayout->addStretch(1);

    connect(loadBtn, &QPushButton::clicked, this, &MainWindow::importSettings);
    connect(saveBtn, &QPushButton::clicked, this, &MainWindow::saveSettings);
    connect(exportBtn, &QPushButton::clicked, this, &MainWindow::exportLog);
    connect(themeBtn, &QPushButton::clicked, this, &MainWindow::switchTheme);
    connect(langBtn, &QPushButton::clicked, this, &MainWindow::switchLanguage);
}

void MainWindow::alignRightColumn()
{
    // 文案在两种语言间切换：宽度按全部候选文案里最宽的定，切语言时右列不跳
    const auto widest = [](QPushButton *button, std::initializer_list<const char *> texts) {
        const QString shown = button->text();
        int width = 0;
        for (const char *text : texts) {
            button->setText(QString::fromUtf8(text));
            width = qMax(width, button->sizeHint().width());
        }
        button->setText(shown);
        return width;
    };
    int proxyMode = 0; // 网络卡片的模式下拉同理：两种语言里最宽的条目
    for (int language : {0, 1}) {
        relabelCombo(m_proxyMode, kProxyModes, language);
        proxyMode = qMax(proxyMode, m_proxyMode->sizeHint().width());
    }
    relabelCombo(m_proxyMode, kProxyModes, m_currentLang);
    const int column = std::max({widest(themeBtn, {kThemeButton[0][0], kThemeButton[0][1], kThemeButton[1][0], kThemeButton[1][1]}),
                                 widest(langBtn, {kLanguageButton[0][0], kLanguageButton[0][1], kLanguageButton[1][0], kLanguageButton[1][1]}),
                                 widest(m_checkUpdateButton, {kCheckUpdate.zh, kCheckUpdate.en}),
                                 widest(fontInstallBtn, {kInstallFont.zh, kInstallFont.en}), proxyMode});
    for (QPushButton *button : {themeBtn, langBtn, m_checkUpdateButton, fontInstallBtn}) button->setFixedWidth(column);
    // 网络卡片的模式 / 类型下拉与地址框也在这一列：左右缘与上下按钮对齐
    for (QComboBox *combo : {m_proxyMode, m_proxyType}) combo->setMinimumWidth(column);
    m_proxyAddress->setFixedWidth(column);
}

// 全窗口文案：每个区域一张 {控件, 中文, English} 表，切语言时整表重刷
void MainWindow::applyLanguage()
{
    // 可编辑下拉改条目数据时 Qt 会把编辑框改写成当前索引的条目文字（showConfig 用 setCurrentText，索引仍是 0）：
    // 切语言前记下各编辑框文字，静默期间改文案，最后原样放回，不触发即时推送 / 密钥记忆
    const QSignalBlocker quiet[] = {QSignalBlocker(apiAddressCombo), QSignalBlocker(modelCombo),
                                    QSignalBlocker(glossaryCombo), QSignalBlocker(dictionaryCombo)};
    const std::pair<QComboBox *, QString> typed[] = {{apiAddressCombo, apiAddressCombo->currentText()}, {modelCombo, modelCombo->currentText()},
                                                     {glossaryCombo, glossaryCombo->currentText()}, {dictionaryCombo, dictionaryCombo->currentText()}};
    const auto restoreTyped = qScopeGuard([&typed] { for (const auto &[combo, text] : typed) if (combo->currentText() != text) combo->setEditText(text); });
    struct Caption { QWidget *widget; const char *zh; const char *en; };
    const auto setCaption = [](QWidget *widget, const QString &text) {
        if (auto *label = qobject_cast<QLabel *>(widget)) label->setText(text);
        else if (auto *button = qobject_cast<QAbstractButton *>(widget)) button->setText(text);
    };
    setWindowTitle(QStringLiteral("anonGameTools"));
    m_tabs->setTabText(0, m_launchStack->currentWidget() == m_cheatCenter ? t("控制", "Control") : t("启动", "Launch"));
    m_tabs->setTabText(1, QStringLiteral("AnonAgent"));
    m_tabs->setTabText(2, t("设置", "Settings"));
    m_tabs->setTabText(3, t("运行日志", "Log"));
    m_launcher->setLanguage(m_currentLang);
    m_agentPage->updateLanguage(m_currentLang);

    // 设置页：分组标题
    m_translationSettings->setTitle(t("翻译模型与提示词", "Translation model & prompt"));
    m_agentSettings->setTitle(t("AnonAgent 设置", "AnonAgent settings"));
    m_generalSettings->setTitle(t("通用", "General"));
    const Caption groups[] = {
        {m_grpApi, "模型接口", "Model endpoint"}, {m_grpParams, "请求参数", "Request"}, {m_grpPrompt, "提示词", "Prompt"},
        {m_grpAgentApi, "模型接口", "Model endpoint"}, {m_grpAgentParams, "请求参数", "Request"},
        {m_grpGlossary, "术语与词典", "Glossary & dictionary"}, {m_grpFont, "字体", "Font"},
        {m_appearanceTitle, "外观", "Appearance"}, {m_networkTitle, "网络", "Network"}, {m_aboutTitle, "关于", "About"}};
    for (const Caption &c : groups) setCaption(c.widget, t(c.zh, c.en));

    // 设置页：行标签、开关与按钮
    const Caption captions[] = {
        {m_translationEnabled, "默认启动翻译", "Enable translation by default"},
        {lblLang, "游戏语言", "From"}, {lblDstLang, "翻译为", "to"},
        {m_lblTranslationSource, "接口来源", "Endpoint source"},
        {lblApiAddr, "接口地址", "Endpoint URL"}, {lblApiFormat, "接口格式", "API format"}, {lblApiKey, "密钥", "API key"},
        {lblModel, "模型", "Model"}, {fetchModelBtn, "拉取列表", "List models"},
        {m_lblLocalStatus, "模型状态", "Model status"}, {m_localTestBtn, "测试", "Test"},
        {m_lblLocalModelFile, "模型", "Model"}, {m_localRefreshBtn, "刷新", "Refresh"},
        {m_localOpenDirBtn, "打开目录", "Open folder"},
        {m_lblLocalPort, "本地端口", "Local port"},
        {m_localGpuSwitch, "GPU 加速", "GPU acceleration"},
        {m_localAutoStartSwitch, "启动游戏时自动启动", "Auto-start on game launch"},
        {lblPort, "本地端口", "Local port"}, {lblTemp, "采样温度", "Temperature"}, {lblCtx, "历史轮数", "History turns"},
        {lblRetry, "重试次数", "Retries"}, {lblConcurrency, "并发数", "Concurrency"}, {lblBatchLines, "每批行数", "Lines per batch"},
        {lblTimeout, "超时（秒）", "Timeout (s)"}, {m_streamSwitch, "流式传输", "Streaming"},
        {lblSysPrompt, "系统提示词", "System instructions"}, {chkLockSysPrompt, "导入配置时保留提示词", "Keep this prompt when importing a config"},
        {lblGlossary, "导入的术语表", "Imported glossary"}, {chkGlossary, "写入提示词", "Add to prompt"},
        {btnSelectGlossary, "选择…", "Choose…"}, {btnOpenAuto, "打开", "Open"}, {editGlossaryBtn, kEditGlossary.zh, kEditGlossary.en},
        {lblGlossaryPrompt, "内置术语表", "Built-in glossary"}, {lblDictionary, "游戏内词典", "In-game dictionary"},
        {chkDictionary, "启动时写入游戏", "Apply at launch"}, {btnSelectDictionary, "选择…", "Choose…"}, {btnOpenDictionary, "打开", "Open"},
        {editDictionaryBtn, kEditGlossary.zh, kEditGlossary.en},
        {lblGlossarySeed, "内置词典", "Built-in dictionary"},
        {lblFontName, "游戏字体", "Game font"}, {chkAdminFont, "管理员权限", "Admin rights"}, {fontInstallBtn, kInstallFont.zh, kInstallFont.en},
        {m_agentLabels[0], "接口地址", "Endpoint URL"}, {m_agentLabels[1], "密钥", "API key"}, {m_agentLabels[2], "模型", "Model"},
        {m_agentLabels[3], "上下文窗口", "Context window"}, {m_agentLabels[4], "温度", "Temperature"},
        {m_agentLabels[5], "超时（毫秒）", "Timeout (ms)"}, {m_agentLabels[6], "接口格式", "API format"},
        {m_agentSendTemperature, "发送温度参数", "Send temperature"}, {m_agentVision, "视觉截屏", "Vision capture"},
        {m_lblAgentReasoning, "推理强度", "Reasoning effort"},
        {findChild<QPushButton *>("agentTest"), "测试", "Test"}, {findChild<QPushButton *>("agentFetch"), "拉取列表", "List models"},
        {m_lblTheme, "主题", "Theme"}, {m_lblLanguage, "语言", "Language"},
        {m_lblProxy, "网络代理", "Network proxy"}, {m_lblProxyType, "代理类型", "Proxy type"}, {m_lblProxyAddress, "代理地址", "Proxy address"},
        {m_checkUpdateButton, kCheckUpdate.zh, kCheckUpdate.en},
        {testBtn, "测试", "Test"}, {loadBtn, "导入配置…", "Import…"}, {exportBtn, "导出日志", "Export log"}, {saveBtn, "保存", "Save"}};
    for (const Caption &c : captions) setCaption(c.widget, t(c.zh, c.en));
    themeBtn->setText(t(kThemeButton[m_isDarkTheme][0], kThemeButton[m_isDarkTheme][1]));
    langBtn->setText(t(kLanguageButton[m_currentLang == 1][0], kLanguageButton[m_currentLang == 1][1]));
    m_versionLabel->setText(t("版本 %1", "Version %1").arg(QLatin1String(kAppVersion)));
    m_agentTimeout->setSpecialValueText(t("不限", "No limit"));
    m_agentWindowCombo->setItemText(m_agentWindowCombo->findData(0), t("自定义", "Custom"));
    for (QComboBox *combo : {glossaryCombo, dictionaryCombo}) combo->lineEdit()->setPlaceholderText(t("未选择文件", "No file chosen"));

    // 设置页：悬停说明
    const Caption tips[] = {
        {m_lblTranslationSource, "选择使用外部大模型接口，或使用本地翻译模型。切换时保留外部接口地址与密钥。",
                                 "Choose between an external LLM API or a local translation model. Switching preserves your external URL and API key."},
        {m_lblLocalModelFile, "选择内置预设模型，或将其他 .gguf 放入程序目录下的 models 文件夹后点「刷新」。",
                              "Pick a built-in preset or drop another .gguf file into the models folder next to the app and click Refresh."},
        {m_localRefreshBtn, "重新扫描 models 目录中的本地 .gguf 模型文件",
                            "Rescan the models folder for local .gguf model files"},
        {m_localOpenDirBtn, "打开程序目录下的 models 文件夹（可直接放入自定义 .gguf 模型）",
                            "Open the models folder next to the app (drop custom .gguf models here)"},
        {m_lblLocalPort, "本地模型（llama-server）在本机监听的端口。模型运行中不可修改。",
                         "Local port that llama-server listens on. Disabled while the model is running."},
        {m_localGpuSwitch, "使用 Vulkan 通用显卡加速（兼容 NVIDIA / AMD / Intel 显卡）；若显卡不可用或显存不足，将自动回退到 CPU 运行。",
                           "Accelerate inference with Vulkan GPU support (NVIDIA / AMD / Intel); automatically falls back to CPU if unavailable or out of VRAM."},
        {m_localAutoStartSwitch, "仅在本次启动勾选 XUAT、开启翻译且接口来源为本地模型时生效；模型已就绪但尚未运行时将在启动游戏前自动拉起。",
                                 "Only applies when XUAT and translation are enabled and Local model is selected; automatically starts the ready model before launching the game."},
        {apiAddressCombo, "填写接口地址，或从列表里选一个常用服务商。\n地址没写版本号时，按接口格式补上 /v1（Gemini 补 /v1beta）。",
                          "Type an endpoint URL or pick a known provider.\nIf the URL has no version segment, /v1 is appended for the chosen format (/v1beta for Gemini)."},
        {lblPort, "本工具的翻译服务在本机监听的端口。\n启动游戏时写进游戏 AutoTranslatorConfig.ini 的 [Custom] Url，下次启动服务和游戏后生效。",
                  "The local port this tool's translation service listens on.\nIt is written into the game's AutoTranslatorConfig.ini [Custom] Url at launch and applies from the next service start and game launch."},
        {lblTemp, "数值越低译文越稳定，越高越多变。\n0–0.3 稳妥 · 0.7–1.0 常规 · 1 以上发散",
                  "Lower values give steadier output, higher ones more varied.\n0–0.3 steady · 0.7–1.0 typical · above 1 loose"},
        {lblCtx, "每次请求附带多少轮之前的翻译作为参考。\n轮数越多越连贯，也越费 token。",
                 "How many earlier exchanges each request carries as reference.\nMore turns read more consistently but cost more tokens."},
        {lblConcurrency, "XUAT 同时发出的翻译请求数（写进游戏 ini 的 MaxConcurrentTranslations）。本机模型 4–8 即可；云端接口可以更高，太高可能被限流。",
                         "How many translation requests XUAT keeps in flight (MaxConcurrentTranslations in the game ini). 4–8 suits a local model; cloud APIs can go higher, but too high may hit rate limits."},
        {lblBatchLines, "每个翻译请求打包的文本行数（写进游戏 ini 的 MaxTranslationsPerRequest）。10 与 Sakura 推荐的批量一致；行数太多可能被截断。",
                        "Lines packed into each translation request (MaxTranslationsPerRequest in the game ini). 10 matches Sakura's recommended batch; too many lines may get truncated."},
        {m_streamSwitch, "模型回复边生成边接收（SSE）；关闭则等完整回复。对翻译、AnonAgent 与测试按钮生效。",
                         "Receive model replies as they are generated (SSE); off waits for the full reply. Applies to translation, AnonAgent and the Test buttons."},
        {chkLockSysPrompt, "开启后，导入其他配置文件时保留这里的系统提示词。", "When on, importing another config file keeps the system prompt here."},
        {chkGlossary, "只影响提示词：翻译时，把外部术语表和内置术语表里命中当前句子的词条写进提示词。\n关掉后两者都不再写入；游戏内的词典替换由下面的词典开关单独管理。",
                      "Prompt only: while translating, entries from the external glossary and the built-in glossary that match the line are added to the prompt.\nTurn off to add neither; in-game dictionary replacement has its own switch below."},
        {btnSelectGlossary, "选择术语表 .txt；右键可移除当前路径或清空历史", "Choose a glossary .txt; right-click to forget the current path or clear the history"},
        {btnOpenAuto, "打开术语表所在文件夹里的 _AutoGeneratedTranslations.txt（游戏累积的译文缓存）",
                      "Open _AutoGeneratedTranslations.txt next to the glossary (the translations the game has collected)"},
        {editGlossaryBtn, "在对话框里修改当前术语表文件", "Edit the current glossary file in a dialog"},
        {editDictionaryBtn, "在对话框里修改当前词典文件", "Edit the current dictionary file in a dialog"},
        {glossaryPromptCombo, "按游戏类型预置的内置术语（只读）：命中当前句子的词条写进提示词，引导用词。可与导入的术语表叠加，同名词以导入的为准。",
                              "Built-in prompt terms preset per game genre (read-only): entries matching the line are added to the prompt to steer word choice. Stacks with the imported glossary; the imported one wins on duplicates."},
        {chkDictionary, "游戏内直接替换：启动游戏时，把导入的词典文件和内置词典编译进游戏的 _Substitutions.txt，下次启动游戏生效。\n关闭：以上都不写入，你手写的条目保留。",
                        "Replaced inside the game: at launch, the imported dictionary file and the built-in dictionary are compiled into the game's _Substitutions.txt; takes effect from the next launch.\n"
                        "Off: none of them is written; your own hand-written lines are kept."},
        {glossarySeedCombo, "启动游戏时编译进游戏词典的内置词库：人名、称谓、场景词按游戏类型预置，在游戏里直接替换。",
                            "Built-in word list compiled into the game's dictionary at launch: names, forms of address and scene words preset per genre, replaced directly in game."},
        {fontNameCombo, "写进 XUAT 的 OverrideFont / FallbackFontTextMeshPro，供游戏内中文回退与替换。内置 Maple 需要先「管理员安装」一次（装进系统字体目录 Unity 才找得到）；没装时部署改用 Microsoft YaHei 等系统中文字体，不会出现方块。",
                        "Written to XUAT's OverrideFont / FallbackFontTextMeshPro for CJK fallback in game. The built-in Maple needs one Install as admin run so Unity can find it in the system font folder; without it, deployment falls back to a system CJK font such as Microsoft YaHei, so no boxes appear."},
        {chkAdminFont, "亮起 = 当前有管理员权限，或内置字体已装进系统（Unity 能找到，游戏使用内置 Maple）。",
                       "On = running with admin rights, or the built-in font is already installed system-wide (Unity can see it and the game uses Maple)."},
        {m_lblProxy, "模型接口、拉取列表、检查更新与下载组件的请求走这里的代理，改完即生效。\n系统代理 = Windows 代理设置（Clash 等的「系统代理」写在这里）；本机地址始终直连。",
                     "Model requests, model lists, update checks and component downloads use this proxy; changes apply at once.\n"
                     "System proxy = the Windows proxy settings (where Clash and similar tools put theirs); local addresses always connect directly."},
        {m_lblProxyAddress, "主机:端口，如 127.0.0.1:7890", "host:port, e.g. 127.0.0.1:7890"},
        {m_agentVision, "开启后，游戏运行时 Agent 可截取游戏窗口画面辅助排查界面与马赛克（需要支持视觉的模型；若模型拒收图片会自动退回纯文本重试）。",
                        "When on, the Agent can capture the running game window to inspect UI and mosaics (requires a vision-capable model; automatically falls back to text-only if rejected)."},
        {m_lblAgentReasoning, "控制 Agent 模型的思考深度；「默认（不指定）」不发送推理参数，保持非推理与本地模型兼容。",
                              "Controls how deeply the Agent model reasons; \"Default (omit)\" sends no reasoning parameters to stay compatible with non-reasoning and local models."}};
    for (const Caption &c : tips) c.widget->setToolTip(t(c.zh, c.en));
    // 标签与对应输入框共用一条说明
    for (auto [label, field] : {std::pair<QWidget *, QWidget *>{m_lblTranslationSource, m_translationSourceCombo},
                                {m_lblLocalPort, m_localPortSpin},
                                {lblPort, portEdit}, {lblTemp, tempSpin}, {lblCtx, contextSpin},
                                {lblConcurrency, concSpin}, {lblBatchLines, batchSpin}, {chkGlossary, lblGlossary},
                                {chkGlossary, glossaryCombo}, {chkDictionary, lblDictionary}, {chkDictionary, dictionaryCombo},
                                {m_lblProxy, m_proxyMode}, {m_lblProxyAddress, m_proxyAddress},
                                {m_lblAgentReasoning, m_agentReasoningCombo}})
        field->setToolTip(label->toolTip());

    // 下拉：显示文字随语言，存的值不变。右列下拉取同一宽度：按两种语言里最宽的条目量，切语言时不跳
    int comboWidth = m_apiFormatCombo->sizeHint().width();
    for (int language : {0, 1}) {
        relabelCombo(glossaryPromptCombo, kSeedLists, language); // 内置术语表 / 词典两只条目相同，量一只即可
        comboWidth = qMax(comboWidth, glossaryPromptCombo->sizeHint().width());
    }
    relabelCombo(m_srcLangCombo, kSourceLanguages, m_currentLang);
    relabelCombo(m_dstLangCombo, kTargetLanguages, m_currentLang);
    relabelCombo(m_translationSourceCombo, kTranslationSources, m_currentLang);
    relabelCombo(m_agentReasoningCombo, kReasoningEfforts, m_currentLang);
    relabelCombo(glossaryPromptCombo, kSeedLists, m_currentLang);
    relabelCombo(glossarySeedCombo, kSeedLists, m_currentLang);
    relabelCombo(fontNameCombo, kFonts, m_currentLang);
    for (QComboBox *combo : {m_apiFormatCombo, m_agentFormatCombo, glossaryPromptCombo, glossarySeedCombo}) combo->setMinimumWidth(comboWidth);
    relabelCombo(m_proxyMode, kProxyModes, m_currentLang);
    // 接口地址条目的悬停名：内置服务商名 / 用户起的名字 / 「自定义」 / 「+」新建
    for (int i = 0; i < apiAddressCombo->count(); ++i) {
        const QString url = apiAddressCombo->itemText(i);
        QString name = url == "+" ? t("添加自定义接口地址", "Add a custom endpoint") : QString();
        for (const auto &preset : kApiPresets)
            if (url == preset.url) name = QString::fromUtf8(preset.label[m_currentLang == 1]);
        if (name.isEmpty()) name = ConfigManager::loadPresetNameForBaseUrl(url, "config.ini");
        apiAddressCombo->setItemData(i, name.isEmpty() ? t("自定义接口地址", "Custom endpoint") : name, Qt::ToolTipRole);
    }
    refreshLocalModelList();
    refreshLocalModelUi();
    applyVlmLanguage();
}
