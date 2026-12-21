#include "app_ui/CheatCenterWindow.h"
#include "detail/CheatCenterWindowInternal.h"

#include "bridge_spi/BridgeRegistry.h"
#include "detect/EngineDescriptor.h"
#include "ui_kit/CardGroup.h"
#include "ui_kit/ConsolePresentation.h"
#include "ui_kit/EmbeddedTableModel.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/PageScaffold.h"
#include "ui_kit/SwitchCheckBox.h"
#include "ui_kit/Theme.h"
#include "ui_kit/ThemeOverlays.h"

#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>
#include <utility>

using namespace cheatcenter_detail;

CheatCenterWindow::CheatCenterWindow(QWidget *parent) : QWidget(parent)
{
    setObjectName("cheatCenterWindow");
    agt::uikit::applyStyledBackground(this);
    // 控制页：滚动区（同启动页，窗口矮时成员表不被挤扁）里两组 R1 卡片「游戏」「数值修改/快捷操作」
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea(this);
    scroll->setObjectName("controlScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn); // 滚动条常驻：视口宽度不随内容高度变
    outer->addWidget(scroll);
    auto *content = new QWidget(scroll);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(20, 20, 14, 20); // 右 14 + 常驻 6px 滚动条 = 20，同启动页
    layout->setSpacing(0);
    ensureUnityBridge();
    m_status = new QLabel(content);
    m_status->setObjectName("cheatSessionStatus");
    m_capabilityStatus = new QLabel(content);
    m_capabilityStatus->setWordWrap(true);
    m_capabilityStatus->setTextFormat(Qt::PlainText);
    m_capabilityStatus->setObjectName("capabilityStatus");
    m_translationStatus = new QLabel(content);
    m_translationStatus->setObjectName("translationStatus");
    m_translationStatus->setWordWrap(true); // 长状态折行，不省略
    m_translationStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    // 同部署行：标签 | 状态（靠右，紧挨开关）| 开关（贴卡内右缘；开关自带左侧 12px 空白，故状态与开关间不再加间距）
    auto *translationWidget = new QWidget(content);
    auto *translationRow = new QHBoxLayout(translationWidget);
    translationRow->setContentsMargins(0, 0, 0, 0);
    translationRow->setSpacing(0);
    m_translationTitle = new QLabel(translationWidget);
    m_translationTitle->setObjectName("translationTitle");
    m_translationTitle->setWordWrap(true);
    m_translationPreference = new SwitchCheckBox(content);
    m_translationPreference->setObjectName("translationEnabled");
    translationRow->addWidget(m_translationTitle, 1);
    translationRow->addSpacing(12);
    translationRow->addWidget(m_translationStatus, 1);
    translationRow->addWidget(m_translationPreference);
    m_translationRowWidget = cards::makeRow(nullptr, translationWidget);

    // MTool JSON 词典行（支持实时翻译的引擎显示：Unity / WebCdp / RenPy）
    m_mtoolRow = new QWidget(content);
    m_mtoolRow->setObjectName("mtoolJsonRow");
    auto *mtoolLayout = new QVBoxLayout(m_mtoolRow);
    mtoolLayout->setContentsMargins(0, 8, 0, 8);
    mtoolLayout->setSpacing(6);
    auto *mtoolTop = new QHBoxLayout;
    mtoolTop->setContentsMargins(0, 0, 0, 0);
    mtoolTop->setSpacing(12);
    m_mtoolTitle = new QLabel(m_mtoolRow);
    m_mtoolTitle->setObjectName("mtoolJsonTitle");
    m_mtoolStatus = new QLabel(m_mtoolRow);
    m_mtoolStatus->setObjectName("mtoolJsonStatus");
    m_mtoolStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    Theme::setTone(m_mtoolStatus, "secondary");
    mtoolTop->addWidget(m_mtoolTitle);
    mtoolTop->addWidget(m_mtoolStatus, 1);
    auto *mtoolActions = new QHBoxLayout;
    mtoolActions->setContentsMargins(0, 0, 0, 0);
    mtoolActions->setSpacing(12);
    m_mtoolImportBtn = new QPushButton(m_mtoolRow);
    m_mtoolImportBtn->setObjectName("mtoolImportBtn");
    m_mtoolImportBtn->setProperty("variant", "plain");
    m_mtoolImportBtn->setAutoDefault(false);
    m_mtoolRecordCheck = new QCheckBox(m_mtoolRow);
    m_mtoolRecordCheck->setObjectName("mtoolRecordCheck");
    m_mtoolExportBtn = new QPushButton(m_mtoolRow);
    m_mtoolExportBtn->setObjectName("mtoolExportBtn");
    m_mtoolExportBtn->setProperty("variant", "plain");
    m_mtoolExportBtn->setAutoDefault(false);
    m_mtoolClearBtn = new QPushButton(m_mtoolRow);
    m_mtoolClearBtn->setObjectName("mtoolClearBtn");
    m_mtoolClearBtn->setProperty("variant", "plain");
    m_mtoolClearBtn->setAutoDefault(false);
    m_offlineWorkshopBtn = new QPushButton(m_mtoolRow);
    m_offlineWorkshopBtn->setObjectName("cheatOfflineWorkshopBtn");
    m_offlineWorkshopBtn->setProperty("variant", "plain");
    m_offlineWorkshopBtn->setProperty("flushRight", true);
    m_offlineWorkshopBtn->setAutoDefault(false);
    m_offlineWorkshopBtn->hide();
    mtoolActions->addWidget(m_mtoolImportBtn);
    mtoolActions->addWidget(m_mtoolRecordCheck);
    mtoolActions->addStretch(1);
    mtoolActions->addWidget(m_mtoolExportBtn);
    mtoolActions->addWidget(m_mtoolClearBtn);
    mtoolActions->addWidget(m_offlineWorkshopBtn);
    mtoolLayout->addLayout(mtoolTop);
    mtoolLayout->addLayout(mtoolActions);

    connect(m_mtoolImportBtn, &QPushButton::clicked, this, [this] { emit mtoolImportRequested(m_gameDir); });
    connect(m_mtoolRecordCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_mtoolRecordingEnabled = on;
        emit mtoolRecordingToggled(m_gameDir, on);
    });
    connect(m_mtoolExportBtn, &QPushButton::clicked, this, [this] { emit mtoolExportRequested(m_gameDir); });
    connect(m_mtoolClearBtn, &QPushButton::clicked, this, [this] { emit mtoolClearRequested(m_gameDir); });
    connect(m_offlineWorkshopBtn, &QPushButton::clicked, this, [this] {
        if (m_activeProfile.isValid()) emit offlineWorkshopRequested(m_activeProfile);
    });

    // 去马赛克状态行（翻译行下方）：连接期间每 3s 增量读游戏 BepInEx 日志 + 一键唤起 AnonAgent 诊断去码
    m_demosaicRow = new QWidget(content);
    m_demosaicRow->setMinimumHeight(40);
    auto *demosaicLayout = new QHBoxLayout(m_demosaicRow);
    demosaicLayout->setContentsMargins(0, 8, 0, 8);
    demosaicLayout->setSpacing(12);
    m_demosaicTitle = new QLabel(m_demosaicRow);
    m_demosaicStatus = new QLabel(m_demosaicRow);
    m_demosaicStatus->setObjectName("demosaicStatus");
    m_demosaicStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_demosaicAgentBtn = new QPushButton(m_demosaicRow);
    m_demosaicAgentBtn->setObjectName("demosaicDiagnoseBtn");
    m_demosaicAgentBtn->setProperty("variant", "plain");
    m_demosaicAgentBtn->setProperty("flushRight", true);
    m_demosaicAgentBtn->setAutoDefault(false);
    demosaicLayout->addWidget(m_demosaicTitle);
    demosaicLayout->addWidget(m_demosaicStatus, 1);
    demosaicLayout->addWidget(m_demosaicAgentBtn);
    connect(m_demosaicAgentBtn, &QPushButton::clicked, this, [this] {
        const QString prompt = m_lang == 1
            ? QStringLiteral("请帮我诊断当前游戏的马赛克/遮罩层或内置去码开关，并给出安全的无损去码方案。")
            : QStringLiteral("Please diagnose mosaic/censor overlays or built-in uncensor switches in the current game and propose a safe lossless demosaic action.");
        emit openAgentRequested(prompt);
    });

    m_demosaicTimer = new QTimer(this);
    m_demosaicTimer->setInterval(3000);
    connect(m_demosaicTimer, &QTimer::timeout, this, &CheatCenterWindow::refreshDemosaicStatus);
    connect(m_demosaicTimer, &QTimer::timeout, this, [this] { // 同一 3 s 轮询：翻译状态上次出错则再读一次
        if (std::exchange(m_translationRecheck, false) && m_bridge && m_bridge->isConnected()) send("/translation/state", "translation");
    });

    // 游戏速度（Unity 能力 timeScale 可用、或全阵营通用会话均显示；不弹确认卡——用户决定）
    // 第 0 行：标题 | 分段预设 | 弹性 | 倍率（贴内容右边）；第 1 行：空 | 滑块（从预设左边到内容右边）；第 2 行（可选）：模式徽章
    m_speedRow = new QWidget(content);
    m_speedRow->setObjectName("speedRow");
    auto *speedLayout = new QGridLayout(m_speedRow);
    speedLayout->setContentsMargins(0, 8, 0, 8); // 两行控件，上下留白同部署行
    speedLayout->setHorizontalSpacing(12);
    speedLayout->setVerticalSpacing(8);
    m_speedTitle = new QLabel(m_speedRow);
    auto *presets = new QFrame(m_speedRow);
    presets->setObjectName("speedPresets"); // 胶囊轨道 + 选中浮块（QSS，同分段标签）
    auto *presetRow = new QHBoxLayout(presets);
    presetRow->setContentsMargins(2, 2, 2, 2);
    presetRow->setSpacing(0);
    int presetWidth = 0;
    for (const int value : kSpeedPresets) {
        const auto label = QString::number(value / 100.0);
        auto *button = new QPushButton(label + QStringLiteral("×"), presets);
        button->setObjectName(QStringLiteral("speed") + QString(label).replace('.', '_'));
        button->setProperty("speed", value);
        button->setCheckable(true);
        button->setAutoDefault(false);
        button->ensurePolished();
        presetWidth = qMax(presetWidth, button->sizeHint().width());
        connect(button, &QPushButton::clicked, this, [this, value] { setSpeed(value, true); });
        presetRow->addWidget(button);
        m_speedPresets << button;
    }
    for (auto *button : m_speedPresets) button->setFixedWidth(presetWidth); // 各档等宽
    m_speedSlider = new QSlider(Qt::Horizontal, m_speedRow);
    m_speedSlider->setObjectName("speedSlider");
    m_speedSlider->setRange(10, 800);
    m_speedSlider->setSingleStep(10);
    m_speedSlider->setPageStep(100);
    m_speedValue = new QLabel(m_speedRow);
    m_speedValue->setObjectName("speedValue");
    QFont tabular = m_speedValue->font();
    tabular.setFeature(QFont::Tag("tnum"), 1);
    m_speedValue->setFont(tabular); // 等宽数字，拖动时不跳
    m_speedValue->ensurePolished();
    m_speedValue->setMinimumWidth(m_speedValue->fontMetrics().horizontalAdvance(QStringLiteral("0.00×")));
    m_speedValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_speedModeBadge = new QLabel(m_speedRow);
    m_speedModeBadge->setObjectName("speedModeBadge");
    m_speedModeBadge->setWordWrap(true);
    Theme::setTone(m_speedModeBadge, "secondary");
    m_speedModeBadge->hide();
    speedLayout->addWidget(m_speedTitle, 0, 0);
    speedLayout->addWidget(presets, 0, 1);
    speedLayout->addWidget(m_speedValue, 0, 3);
    speedLayout->setColumnStretch(2, 1);
    speedLayout->addWidget(m_speedSlider, 1, 1, 1, 3);
    speedLayout->addWidget(m_speedModeBadge, 2, 1, 1, 3);
    // 拖动中只刷新标签，松手再发；键盘/点击轨道立即发
    connect(m_speedSlider, &QSlider::valueChanged, this, [this](int value) { setSpeed(value, !m_speedSlider->isSliderDown()); });
    connect(m_speedSlider, &QSlider::sliderReleased, this, [this] { setSpeed(m_speedSlider->value(), true); });

    // GameDataIndex 预解析摘要行（由 Task 3 填充，默认隐藏）
    m_gameDataTitle = new QLabel(content);
    m_gameDataStatus = new QLabel(content);
    m_gameDataStatus->setObjectName("gameDataSummary");
    m_gameDataStatus->setWordWrap(true);
    m_gameDataStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    Theme::setTone(m_gameDataStatus, "secondary");
    m_gameDataRow = cards::makeRow(m_gameDataTitle, m_gameDataStatus);
    m_gameDataRow->setObjectName("gameDataSummaryRow");

    m_hooksStatus = new QLabel(content);
    m_hooksStatus->setObjectName("hooksStatus");
    Theme::setTone(m_hooksStatus, "warning");
    QWidget *hooksRow = cards::makeRow(nullptr, m_hooksStatus);

    // 「游戏」：会话 | 翻译 | MTool JSON | 去马赛克 | 速度 | 预解析索引 | 已拦截方法；可选行连同其上方细线一起隐藏
    QWidget *gameCard = cards::addGroup(
        layout, m_gameTitle,
        {cards::makeRow(nullptr, m_status), m_translationRowWidget, m_mtoolRow, m_demosaicRow, m_speedRow, m_gameDataRow, hooksRow},
        content);
    auto *gameRows = gameCard->layout();
    for (int i = 1; i + 1 < gameRows->count(); i += 2)
        m_rowSeparators.insert(gameRows->itemAt(i + 1)->widget(), static_cast<QFrame *>(gameRows->itemAt(i)->widget()));
    for (QWidget *row : {m_mtoolRow, m_demosaicRow, m_speedRow, m_gameDataRow, hooksRow}) setRowVisible(row, false);
    layout->addSpacing(20);

    // Card 1：「数值修改」（Unity）或「快捷操作」（WebCdp / RenPy / NativeMemory）
    auto *objectPage = content;
    auto *findWidget = new QWidget(content);
    auto *findRow = new QHBoxLayout(findWidget);
    findRow->setContentsMargins(0, 0, 0, 0);
    m_type = new QLineEdit(objectPage);
    m_type->setObjectName("objectType");
    m_type->setProperty("leading", true); // 行首：文字对齐标签列
    m_find = new QPushButton(objectPage);
    m_find->setObjectName("objectFind");
    m_candidates = new QComboBox(objectPage);
    m_candidates->setObjectName("objectCandidates");
    m_candidates->setMinimumContentsLength(12);
    m_candidates->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_candidatesLabel = new QLabel(objectPage);
    findRow->addWidget(m_type, 1);
    findRow->addWidget(m_find);
    findRow->addWidget(m_candidatesLabel);
    findRow->addWidget(m_candidates, 1);
    m_membersModel = new ObjectMembersTableModel(agt::uikit::I18nManager::instance().language(), objectPage);
    m_members = new QTableView(objectPage);
    agt::uikit::configureEmbeddedTableView(m_members, m_membersModel, QStringLiteral("objectMembers"), 2, 240);
    m_members->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_members->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_members->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_member = new QLineEdit(objectPage);
    m_member->setObjectName("objectMember");
    m_value = new QLineEdit(objectPage);
    m_value->setObjectName("objectValue"); // 留空 = 写 null（字段不能为空时由桥拒绝）
    m_operation = new QComboBox(objectPage);
    m_operation->addItem(QString(), "set");
    m_operation->addItem(QString(), "add");
    m_read = new QPushButton(objectPage);
    m_read->setObjectName("objectRead");
    m_write = new QPushButton(objectPage);
    m_write->setObjectName("objectWrite");
    auto *valueWidget = new QWidget(content);
    valueWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred); // 目标值占满标签右侧
    auto *valueRow = new QHBoxLayout(valueWidget);
    valueRow->setContentsMargins(0, 0, 0, 0);
    valueRow->setSpacing(12); // 同卡片行的标签与控件间距
    valueRow->addWidget(m_value, 1);
    valueRow->addWidget(m_operation);
    auto *actionWidget = new QWidget(content);
    auto *actionRow = new QHBoxLayout(actionWidget);
    actionRow->setContentsMargins(0, 0, 0, 0);
    actionRow->addStretch(1);
    actionRow->addWidget(m_read);
    actionRow->addWidget(m_write); // 读取 / 写入单独一行靠右，目标值占满整行
    m_memberLabel = new QLabel(content);
    m_valueLabel = new QLabel(content);

    // 非 Unity 阵营的极简快捷条（同放 Card 1，保证始终只有 2 张卡片，0 冗余手工表单）
    m_quickActionsWidget = new QWidget(content);
    m_quickActionsWidget->setObjectName("universalQuickActions");
    auto *quickLayout = new QVBoxLayout(m_quickActionsWidget);
    quickLayout->setContentsMargins(0, 4, 0, 4);
    quickLayout->setSpacing(8);

    m_rpgQuickWidget = new QWidget(m_quickActionsWidget);
    m_rpgQuickWidget->setObjectName("rpgQuickActions");
    auto *rpgLayout = new QVBoxLayout(m_rpgQuickWidget);
    rpgLayout->setContentsMargins(0, 0, 0, 0);
    rpgLayout->setSpacing(6);
    auto *goldRow = new QHBoxLayout;
    goldRow->setContentsMargins(0, 4, 0, 4);
    goldRow->setSpacing(12);
    m_rpgGoldLabel = new QLabel(m_rpgQuickWidget);
    m_rpgGoldEdit = new QLineEdit(m_rpgQuickWidget);
    m_rpgGoldEdit->setObjectName("rpgGoldEdit");
    m_rpgGoldEdit->setPlaceholderText(QStringLiteral("99999"));
    m_rpgGoldApplyBtn = new QPushButton(m_rpgQuickWidget);
    m_rpgGoldApplyBtn->setObjectName("rpgGoldApply");
    m_rpgGoldApplyBtn->setAutoDefault(false);
    goldRow->addWidget(m_rpgGoldLabel);
    goldRow->addWidget(m_rpgGoldEdit, 1);
    goldRow->addWidget(m_rpgGoldApplyBtn);
    auto *noclipRow = new QHBoxLayout;
    noclipRow->setContentsMargins(0, 4, 0, 4);
    noclipRow->setSpacing(0);
    m_rpgNoclipLabel = new QLabel(m_rpgQuickWidget);
    m_rpgNoclipSwitch = new SwitchCheckBox(m_rpgQuickWidget);
    m_rpgNoclipSwitch->setObjectName("rpgNoclipSwitch");
    noclipRow->addWidget(m_rpgNoclipLabel, 1);
    noclipRow->addWidget(m_rpgNoclipSwitch);
    rpgLayout->addLayout(goldRow);
    rpgLayout->addLayout(noclipRow);
    m_rpgQuickWidget->hide();
    quickLayout->addWidget(m_rpgQuickWidget);

    auto *agentRow = new QHBoxLayout;
    agentRow->setContentsMargins(0, 6, 0, 6);
    agentRow->setSpacing(12);
    m_agentQuickHint = new QLabel(m_quickActionsWidget);
    m_agentQuickHint->setObjectName("agentQuickHint");
    m_agentQuickHint->setWordWrap(true);
    Theme::setTone(m_agentQuickHint, "secondary");
    m_goAgentBtn = new QPushButton(m_quickActionsWidget);
    m_goAgentBtn->setObjectName("goToAnonAgentBtn");
    m_goAgentBtn->setProperty("variant", "plain");
    m_goAgentBtn->setProperty("flushRight", true);
    m_goAgentBtn->setAutoDefault(false);
    agentRow->addWidget(m_agentQuickHint, 1);
    agentRow->addWidget(m_goAgentBtn);
    quickLayout->addLayout(agentRow);
    m_quickActionsWidget->hide();

    connect(m_rpgGoldApplyBtn, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const qint64 gold = m_rpgGoldEdit->text().trimmed().toLongLong(&ok);
        if (ok) emit rpgGoldChangeRequested(gold);
    });
    connect(m_rpgNoclipSwitch, &QCheckBox::toggled, this, [this](bool on) {
        emit rpgNoclipToggled(on);
    });
    connect(m_goAgentBtn, &QPushButton::clicked, this, [this] {
        emit openAgentRequested(QString());
    });

    QWidget *valuesCard = cards::addGroup(
        layout, m_valuesTitle,
        {cards::makeRow(nullptr, findWidget), m_members, cards::makeRow(m_memberLabel, m_member),
         cards::makeRow(m_valueLabel, valueWidget), cards::makeRow(nullptr, actionWidget)},
        content);
    auto *valuesLayout = static_cast<QVBoxLayout *>(valuesCard->layout());
    for (int i = 0; i < valuesLayout->count(); ++i) {
        if (QWidget *w = valuesLayout->itemAt(i)->widget()) m_unityValuesWidgets << w;
    }
    valuesLayout->addWidget(m_quickActionsWidget);

    // 卡片下方的脚注：能力摘要、写入结果（空的写入结果仍占一行高，放在最后不留空隙）
    m_evidence = new QLabel(objectPage);
    m_evidence->setObjectName("writeEvidence");
    m_evidence->setWordWrap(true);
    m_evidence->setTextFormat(Qt::PlainText);
    for (QLabel *note : {m_capabilityStatus, m_evidence}) {
        Theme::setTone(note, "secondary");
        note->setContentsMargins(16, 4, 16, 0);
        layout->addWidget(note);
    }
    layout->addStretch(1);
    scroll->setWidget(content);
    connect(m_find, &QPushButton::clicked, this, [this] { clearSelection(); send("/objects/find", "find", {{"type", m_type->text()}}); });
    connect(m_candidates, QOverload<int>::of(&QComboBox::activated), this, &CheatCenterWindow::selectObject);
    connect(m_members, &QTableView::clicked, this, [this](const QModelIndex &idx) {
        if (idx.isValid() && m_membersModel) m_member->setText(m_membersModel->nameAt(idx.row()));
        if (m_read->isEnabled()) send("/objects/read", "read", memberArguments());
    });
    connect(m_member, &QLineEdit::textChanged, this, [this] {
        ++m_selection;
        m_snapshotId.clear();
        m_evidenceKind = EvidenceKind::None;
        m_evidenceParam.clear();
        m_evidenceUnknownPrefix = false;
        m_evidence->clear();
        updateObjectControls();
    });
    connect(m_read, &QPushButton::clicked, this, [this] { send("/objects/read", "read", memberArguments()); });
    connect(m_write, &QPushButton::clicked, this, [this] {
        auto args = memberArguments();
        args["snapshotId"] = m_snapshotId;
        args["operation"] = m_operation->currentData().toString();
        args["value"] = m_value->text().isEmpty() ? QJsonObject{{"null", true}} : QJsonObject{{"text", m_value->text()}};
        m_writeEvidence = {{"before", m_lastRead}, {"requested", args["value"]}};
        send("/objects/write", "write", args);
    });
    connect(m_translationPreference, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_universalMode) {
            if (!m_universalTranslationSupported) return;
            setTranslationWord(enabled ? On : Off);
            emit universalTranslationToggled(enabled);
            return;
        }
        if (!m_bridge || !m_bridge->isConnected() || m_translationNotDeployed) return; // 停用（未部署）时被拨也不发偏好、不启动代理
        ++m_translationSerial;
        setTranslationWord(Checking);
        emit translationPreferenceChanged(enabled, m_bridge->session().sessionId); // 携带本控制台绑定的会话；主窗口在代理就绪后回调 sendTranslationSet
    });
    clearObjectView();
    setSpeed(100, false);
    updateLanguage(agt::uikit::I18nManager::instance().language());
}

void CheatCenterWindow::changeEvent(QEvent *event)
{
    if (event && event->type() == QEvent::LanguageChange) {
        const int target = agt::uikit::I18nManager::instance().language();
        if (m_lang != target) {
            updateLanguage(target);
        }
    }
    QWidget::changeEvent(event);
}

agt::spi::IGameBridge *CheatCenterWindow::ensureUnityBridge()
{
    if (m_bridge) return m_bridge.get();
    m_bridge = agt::spi::BridgeRegistry::instance().create(QStringLiteral("unity"), this);
    if (!m_bridge) return nullptr;
    // 任何 /time/scale 回包（本页、Agent、连接时读取）都以游戏实际倍率为准
    connect(m_bridge.get(), &agt::spi::IGameBridge::rpcCompleted, this,
            [this](const QString &, const QString &path, const agt::spi::BridgeRpcEnvelope &envelope) {
                const auto &result = envelope.result;
                if (path == QLatin1String("/time/scale") && result.contains(QStringLiteral("multiplier"))
                    && m_speedSlider && !m_speedSlider->isSliderDown()) {
                    setSpeed(qRound(result.value(QStringLiteral("multiplier")).toDouble() * 100), false);
                }
                if (path.startsWith(QLatin1String("/hooks")) && result.value(QStringLiteral("hooks")).isArray() && m_hooksStatus) {
                    QStringList names;
                    for (const auto &item : result.value(QStringLiteral("hooks")).toArray()) {
                        names << item.toObject().value(QStringLiteral("declaringType")).toString()
                                     + QLatin1Char('.')
                                     + item.toObject().value(QStringLiteral("name")).toString();
                    }
                    m_hookNames = names;
                    m_hooksStatus->setText(consoleui::text(m_lang, "已拦截 %1 个方法", "%1 methods hooked").arg(names.size()));
                    m_hooksStatus->setToolTip(names.join('\n'));
                    setRowVisible(m_hooksStatus->parentWidget(), !names.isEmpty());
                }
            });
    connect(m_bridge.get(), &agt::spi::IGameBridge::rpcCompleted, this, &CheatCenterWindow::handle);
    connect(m_bridge.get(), &agt::spi::IGameBridge::rpcFailed, this,
            [this](const QString &id, const QString &, const QString &error) {
                if (!m_pending.contains(id)) return;
                const auto operation = m_pending.take(id);
                if (operation.selection != m_selection && operation.stage != QLatin1String("capabilities")) return;
                if (operation.stage == QLatin1String("write")) {
                    m_uncertainMutation = id;
                    m_mutationArguments = operation.arguments;
                    m_writeEvidence[QStringLiteral("state")] = QStringLiteral("unknown");
                    renderEvidence(m_writeEvidence);
                    send(QStringLiteral("/requests/status"), QStringLiteral("status"), {{QStringLiteral("requestId"), id}});
                    return;
                }
                m_mutationPending = false;
                m_snapshotId.clear();
                m_evidenceKind = EvidenceKind::RpcError;
                m_evidenceParam = error;
                m_evidenceUnknownPrefix = (operation.stage == QLatin1String("write") || operation.stage == QLatin1String("verify"));
                refreshEvidenceText();
                updateObjectControls();
            });
    return m_bridge.get();
}

void CheatCenterWindow::updateLanguage(int lang)
{
    m_lang = lang;
    const bool zh = lang == 1;
    setWindowTitle(zh ? QStringLiteral("anonGameTools 游戏控制台") : QStringLiteral("anonGameTools Game Console"));
    if (m_universalMode) {
        refreshUniversalHeader();
    } else {
        m_status->setText((m_bridge && m_bridge->isConnected())
            ? QStringLiteral("PID %1 · %2 · %3").arg(m_bridge->session().pid).arg(m_bridge->session().runtime, zh ? QStringLiteral("控制已连接") : QStringLiteral("Control connected"))
            : (zh ? QStringLiteral("游戏未连接") : QStringLiteral("Game disconnected")));
    }
    m_translationTitle->setText(zh ? QStringLiteral("启用翻译（当前游戏）") : QStringLiteral("Enable live translation (current game)"));
    m_translationPreference->setAccessibleName(m_translationTitle->text());
    setTranslationWord(m_translationWord);
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeProfile);
    if (m_universalMode && m_universalBridgeConnected && m_translationPreference->isChecked()
        && desc && desc->usesNativeMemoryConsoleMode) {
        const QString readyText = nativeLiveHookReadyText();
        if (!readyText.isEmpty()) {
            m_translationStatus->setText(readyText);
        }
    }
    m_mtoolTitle->setText(zh ? QStringLiteral("MTool JSON 词典") : QStringLiteral("MTool JSON dictionary"));
    m_mtoolImportBtn->setText(zh ? QStringLiteral("导入 JSON") : QStringLiteral("Import JSON"));
    m_mtoolRecordCheck->setText(zh ? QStringLiteral("实时录制 JSON") : QStringLiteral("Record JSON"));
    m_mtoolExportBtn->setText(zh ? QStringLiteral("导出 JSON") : QStringLiteral("Export JSON"));
    m_mtoolClearBtn->setText(zh ? QStringLiteral("清空词典") : QStringLiteral("Clear"));
    if (m_offlineWorkshopBtn) m_offlineWorkshopBtn->setText(zh ? QStringLiteral("离线翻译…") : QStringLiteral("Offline…"));
    refreshMToolLabel();
    m_demosaicTitle->setText(zh ? QStringLiteral("去马赛克") : QStringLiteral("Demosaic"));
    m_demosaicAgentBtn->setText(zh ? QStringLiteral("让 AnonAgent 诊断去码") : QStringLiteral("Ask AnonAgent"));
    m_speedTitle->setText(zh ? QStringLiteral("游戏速度") : QStringLiteral("Game speed"));
    m_speedSlider->setAccessibleName(m_speedTitle->text());
    m_speedRow->setToolTip(zh ? QStringLiteral("Ctrl+Alt+↑ / ↓ 切换档位 · Ctrl+Alt+0 恢复 1×")
                              : QStringLiteral("Ctrl+Alt+↑ / ↓ switch presets · Ctrl+Alt+0 resets to 1×"));
    refreshSpeedModeLabel();
    m_gameDataTitle->setText(zh ? QStringLiteral("预解析索引") : QStringLiteral("Pre-parsed index"));
    if (m_universalMode) {
        m_demosaicStatus->setText(m_activeProfile.supportsDemosaic
            ? consoleui::text(m_lang, "支持无损遮罩去码", "Lossless overlay demosaic")
            : consoleui::text(m_lang, "可由 AnonAgent 诊断", "Diagnosable via AnonAgent"));
    } else {
        refreshDemosaicStatus();
    }
    m_find->setText(zh ? QStringLiteral("查找") : QStringLiteral("Find"));
    m_read->setText(zh ? QStringLiteral("读取") : QStringLiteral("Read"));
    m_write->setText(zh ? QStringLiteral("写入并读回") : QStringLiteral("Write and verify"));
    if (m_membersModel) m_membersModel->setLanguage(lang);
    m_type->setPlaceholderText(zh ? QStringLiteral("类型名（留空浏览）") : QStringLiteral("Type (blank: all)"));
    m_member->setPlaceholderText(zh ? QStringLiteral("成员名或 JSON 路径，如 [\"data\",\"cash\"]") : QStringLiteral("Name or JSON path, e.g. [\"data\",\"cash\"]"));
    m_value->setPlaceholderText(zh ? QStringLiteral("新值") : QStringLiteral("New value"));
    refreshEvidenceText(); // 保留并原地重译已有证据，禁止切语言清空 m_evidence
    if (!m_hookNames.isEmpty() && m_hooksStatus) {
        m_hooksStatus->setText(consoleui::text(m_lang, "已拦截 %1 个方法", "%1 methods hooked").arg(m_hookNames.size()));
    }
    m_candidatesLabel->setText(zh ? QStringLiteral("候选对象") : QStringLiteral("Candidates"));
    m_gameTitle->setText(zh ? QStringLiteral("游戏") : QStringLiteral("Game"));
    m_valuesTitle->setText(m_universalMode
        ? (zh ? QStringLiteral("快捷操作") : QStringLiteral("Quick actions"))
        : (zh ? QStringLiteral("数值修改") : QStringLiteral("Values")));
    m_rpgGoldLabel->setText(zh ? QStringLiteral("金币") : QStringLiteral("Gold"));
    m_rpgGoldApplyBtn->setText(zh ? QStringLiteral("应用") : QStringLiteral("Apply"));
    m_rpgNoclipLabel->setText(zh ? QStringLiteral("穿墙模式") : QStringLiteral("Noclip"));
    m_agentQuickHint->setText(zh
        ? QStringLiteral("复杂数值查找、剧情开关与进阶修改请交由 AnonAgent 处理。")
        : QStringLiteral("Use AnonAgent for complex value searches, story flags, and advanced edits."));
    m_goAgentBtn->setText(zh ? QStringLiteral("前往 AnonAgent") : QStringLiteral("Open AnonAgent"));
    m_memberLabel->setText(zh ? QStringLiteral("选定成员 / 路径") : QStringLiteral("Member / path"));
    m_valueLabel->setText(zh ? QStringLiteral("目标值") : QStringLiteral("Target value"));
    for (QLabel *label : {m_memberLabel, m_valueLabel}) label->setMinimumWidth(0); // 两行标签等宽：输入框左缘对齐（原表单布局的标签列）
    const int labelWidth = qMax(m_memberLabel->sizeHint().width(), m_valueLabel->sizeHint().width());
    for (QLabel *label : {m_memberLabel, m_valueLabel}) label->setMinimumWidth(labelWidth);
    m_operation->setItemText(0, zh ? QStringLiteral("设置") : QStringLiteral("Set"));
    m_operation->setItemText(1, zh ? QStringLiteral("增加") : QStringLiteral("Add"));
    if (!m_capabilities.isEmpty()) m_capabilityStatus->setText(consoleui::capabilitySummary(m_capabilities, lang));
    updateObjectControls();
}

bool CheatCenterWindow::isSessionConnected() const
{
    return m_bridge && m_bridge->isConnected();
}

void CheatCenterWindow::setRowVisible(QWidget *row, bool visible)
{
    row->setVisible(visible);
    if (QFrame *separator = m_rowSeparators.value(row)) separator->setVisible(visible);
}
