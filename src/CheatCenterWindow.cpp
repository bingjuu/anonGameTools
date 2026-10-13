#include "CheatCenterWindow.h"
#include "UnityValue.h"
#include "ConfigManager.h"
#include "ConsolePresentation.h"
#include "Theme.h"
#include "ThemeOverlays.h"
#include "LogManager.h"
#include <utility>
#include <QFrame>
#include <QGuiApplication>
#include <QApplication>
#include <QStyledItemDelegate>
#include <QCheckBox>
#include "SwitchCheckBox.h"
#include <QComboBox>
#include <QScrollArea>
#include "CardGroup.h"
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QTextEdit>
#include <QTextBrowser>
#include <QScrollBar>
#include <QTimer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QGridLayout>
#include <QSlider>

namespace {
constexpr int kSpeedPresets[] = {25, 50, 100, 200, 400}; // 倍率 ×0.01
// 翻译行状态只用短词 [中文, English]，下标即 CheatCenterWindow::TranslationWord
constexpr const char *kTranslationWords[][2] = {{"未连接", "Not connected"}, {"确认中…", "Checking…"}, {"已开启", "On"}, {"已关闭", "Off"}, {"状态未知", "Unknown"},
                                                       {"未部署翻译插件", "Not deployed"}};
// 成员表末列（右对齐）：单元格绘制区向右多出样式的文字边距（同 Qt 视图项 PM_FocusFrameHMargin + 1），
// 文字墨迹右缘落在列右缘 = 卡内右缘；多出的部分在视口外被裁，底边细线不断
class TrailingEdgeDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem wider(option);
        const QStyle *style = option.widget ? option.widget->style() : QApplication::style();
        wider.rect.setRight(option.rect.right() + style->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, option.widget) + 1);
        QStyledItemDelegate::paint(painter, wider, index);
    }
};
}

CheatCenterWindow::CheatCenterWindow(QWidget *parent) : QWidget(parent)
{
    setObjectName("cheatCenterWindow");
    setAutoFillBackground(true);
    // 控制页：滚动区（同启动页，窗口矮时成员表不被挤扁）里两组 R1 卡片「游戏」「数值修改」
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
    m_client = new CheatBridgeClient(this);
    m_status = new QLabel(tr("游戏未连接"), content);
    m_status->setObjectName("cheatSessionStatus");
    m_capabilityStatus = new QLabel(content); m_capabilityStatus->setWordWrap(true); m_capabilityStatus->setTextFormat(Qt::PlainText); m_capabilityStatus->setObjectName("capabilityStatus");
    m_translationStatus = new QLabel(content);
    m_translationStatus->setObjectName("translationStatus");
    m_translationStatus->setWordWrap(true); // 长状态折行，不省略
    m_translationStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    // 同部署行：标签 | 状态（靠右，紧挨开关）| 开关（贴卡内右缘；开关自带左侧 12px 空白，故状态与开关间不再加间距）
    auto *translationWidget = new QWidget(content);
    auto *translationRow = new QHBoxLayout(translationWidget); translationRow->setContentsMargins(0, 0, 0, 0); translationRow->setSpacing(0);
    m_translationTitle = new QLabel(translationWidget); m_translationTitle->setObjectName("translationTitle"); m_translationTitle->setWordWrap(true);
    m_translationPreference = new SwitchCheckBox(content);
    m_translationPreference->setObjectName("translationEnabled");
    translationRow->addWidget(m_translationTitle, 1); translationRow->addSpacing(12);
    translationRow->addWidget(m_translationStatus, 1); translationRow->addWidget(m_translationPreference);
    // 去马赛克状态行（翻译行下方）：连接期间每 3s 增量读游戏 BepInEx 日志
    m_demosaicTitle = new QLabel(content);
    m_demosaicStatus = new QLabel(content); m_demosaicStatus->setObjectName("demosaicStatus");
    QWidget *demosaicRow = cards::makeRow(m_demosaicTitle, m_demosaicStatus);
    m_demosaicTimer = new QTimer(this); m_demosaicTimer->setInterval(3000);
    connect(m_demosaicTimer, &QTimer::timeout, this, &CheatCenterWindow::refreshDemosaicStatus);
    connect(m_demosaicTimer, &QTimer::timeout, this, [this] { // 同一 3 s 轮询：翻译状态上次出错则再读一次
        if (std::exchange(m_translationRecheck, false) && m_client->isConnected()) send("/translation/state", "translation");
    });
    // 游戏速度（能力 timeScale 可用才显示；不弹确认卡——用户决定）
    // 第 0 行：标题 | 分段预设 | 弹性 | 倍率（贴内容右边）；第 1 行：空 | 滑块（从预设左边到内容右边）
    m_speedRow = new QWidget(content); m_speedRow->setObjectName("speedRow");
    auto *speedLayout = new QGridLayout(m_speedRow); speedLayout->setContentsMargins(0, 8, 0, 8); // 两行控件，上下留白同部署行
    speedLayout->setHorizontalSpacing(12); speedLayout->setVerticalSpacing(8);
    m_speedTitle = new QLabel(m_speedRow);
    auto *presets = new QFrame(m_speedRow); presets->setObjectName("speedPresets"); // 胶囊轨道 + 选中浮块（QSS，同分段标签）
    auto *presetRow = new QHBoxLayout(presets); presetRow->setContentsMargins(2, 2, 2, 2); presetRow->setSpacing(0);
    int presetWidth = 0;
    for (const int value : kSpeedPresets) {
        const auto label = QString::number(value / 100.0);
        auto *button = new QPushButton(label + QStringLiteral("×"), presets);
        button->setObjectName(QStringLiteral("speed") + QString(label).replace('.', '_'));
        button->setProperty("speed", value);
        button->setCheckable(true); button->setAutoDefault(false);
        button->ensurePolished(); presetWidth = qMax(presetWidth, button->sizeHint().width());
        connect(button, &QPushButton::clicked, this, [this, value] { setSpeed(value, true); });
        presetRow->addWidget(button); m_speedPresets << button;
    }
    for (auto *button : m_speedPresets) button->setFixedWidth(presetWidth); // 各档等宽
    m_speedSlider = new QSlider(Qt::Horizontal, m_speedRow); m_speedSlider->setObjectName("speedSlider");
    m_speedSlider->setRange(10, 800); m_speedSlider->setSingleStep(10); m_speedSlider->setPageStep(100);
    m_speedValue = new QLabel(m_speedRow); m_speedValue->setObjectName("speedValue");
    QFont tabular = m_speedValue->font(); tabular.setFeature(QFont::Tag("tnum"), 1); m_speedValue->setFont(tabular); // 等宽数字，拖动时不跳
    m_speedValue->ensurePolished();
    m_speedValue->setMinimumWidth(m_speedValue->fontMetrics().horizontalAdvance(QStringLiteral("0.00×")));
    m_speedValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    speedLayout->addWidget(m_speedTitle, 0, 0); speedLayout->addWidget(presets, 0, 1); speedLayout->addWidget(m_speedValue, 0, 3);
    speedLayout->setColumnStretch(2, 1);
    speedLayout->addWidget(m_speedSlider, 1, 1, 1, 3);
    // 拖动中只刷新标签，松手再发；键盘/点击轨道立即发
    connect(m_speedSlider, &QSlider::valueChanged, this, [this](int value) { setSpeed(value, !m_speedSlider->isSliderDown()); });
    connect(m_speedSlider, &QSlider::sliderReleased, this, [this] { setSpeed(m_speedSlider->value(), true); });
    // 任何 /time/scale 回包（本页、Agent、连接时读取）都以游戏实际倍率为准
    connect(m_client, &CheatBridgeClient::completed, this, [this](const QString &, const QString &path, const QJsonObject &envelope) {
        const auto result = envelope.value("result").toObject();
        if (path == "/time/scale" && result.contains("multiplier") && !m_speedSlider->isSliderDown())
            setSpeed(qRound(result.value("multiplier").toDouble() * 100), false);
        // 任何钩子回包（Agent 的 set_method_hook/list_hooks、3 s 定时 GET /hooks）都刷新拦截状态
        if (path.startsWith(QLatin1String("/hooks")) && result.value("hooks").isArray()) {
            QStringList names;
            for (const auto &item : result.value("hooks").toArray())
                names << item.toObject().value("declaringType").toString() + QLatin1Char('.') + item.toObject().value("name").toString();
            m_hooksStatus->setText(consoleui::text(m_lang, "已拦截 %1 个方法", "%1 methods hooked").arg(names.size()));
            m_hooksStatus->setToolTip(names.join('\n'));
            setRowVisible(m_hooksStatus->parentWidget(), !names.isEmpty());
        }
    });
    m_hooksStatus = new QLabel(content); m_hooksStatus->setObjectName("hooksStatus");
    Theme::setTone(m_hooksStatus, "warning");
    QWidget *hooksRow = cards::makeRow(nullptr, m_hooksStatus);
    // 「游戏」：会话 | 翻译 | 去马赛克 | 速度 | 已拦截方法；可选行连同其上方细线一起隐藏
    QWidget *gameCard = cards::addGroup(layout, m_gameTitle, {cards::makeRow(nullptr, m_status), cards::makeRow(nullptr, translationWidget), demosaicRow, m_speedRow, hooksRow}, content);
    auto *gameRows = gameCard->layout();
    for (int i = 1; i + 1 < gameRows->count(); i += 2) m_rowSeparators.insert(gameRows->itemAt(i + 1)->widget(), static_cast<QFrame *>(gameRows->itemAt(i)->widget()));
    for (QWidget *row : {demosaicRow, m_speedRow, hooksRow}) setRowVisible(row, false);
    layout->addSpacing(20);
    // 「数值修改」：查找 | 成员表 | 选定成员 | 目标值 | 读取 / 写入
    auto *objectPage = content;
    auto *findWidget = new QWidget(content);
    auto *findRow = new QHBoxLayout(findWidget); findRow->setContentsMargins(0, 0, 0, 0);
    m_type = new QLineEdit(objectPage); m_type->setObjectName("objectType"); m_type->setPlaceholderText(tr("类型名（留空浏览）")); m_type->setProperty("leading", true); // 行首：文字对齐标签列
    m_find = new QPushButton(tr("查找"), objectPage); m_find->setObjectName("objectFind");
    m_candidates = new QComboBox(objectPage); m_candidates->setObjectName("objectCandidates");
    m_candidates->setMinimumContentsLength(12); m_candidates->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_candidatesLabel = new QLabel(objectPage);
    findRow->addWidget(m_type, 1); findRow->addWidget(m_find); findRow->addWidget(m_candidatesLabel); findRow->addWidget(m_candidates, 1);
    m_members = new QTableWidget(objectPage); m_members->setObjectName("objectMembers"); m_members->setColumnCount(3);
    m_members->setHorizontalHeaderLabels({tr("成员/条目"), tr("声明类型"), tr("可写")});
    m_members->horizontalHeaderItem(2)->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter); // 末列右对齐：文字右缘贴卡内右缘，与首列左缘对称（单元格同，见 inspect）
    m_members->setItemDelegateForColumn(2, new TrailingEdgeDelegate(m_members));
    m_members->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_members->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_members->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents); m_members->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_members->setEditTriggers(QAbstractItemView::NoEditTriggers); m_members->setMinimumHeight(240);
    m_members->verticalHeader()->hide(); m_members->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter); // 表头与行文字同一左缘（左内边距见 QSS）
    m_members->setShowGrid(false); // R2：卡内不套框，只留行间细线（QSS ::item 底边）
    m_member = new QLineEdit(objectPage); m_member->setObjectName("objectMember");
    m_member->setPlaceholderText(tr("成员名或 JSON 路径，如 [\"data\",\"cash\"]"));
    m_value = new QLineEdit(objectPage); m_value->setObjectName("objectValue"); // 留空 = 写 null（字段不能为空时由桥拒绝）
    m_operation = new QComboBox(objectPage); m_operation->addItem(tr("设置"), "set"); m_operation->addItem(tr("增加"), "add");
    m_read = new QPushButton(tr("读取"), objectPage); m_read->setObjectName("objectRead");
    m_write = new QPushButton(tr("写入并读回"), objectPage); m_write->setObjectName("objectWrite");
    auto *valueWidget = new QWidget(content); valueWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred); // 目标值占满标签右侧
    auto *valueRow = new QHBoxLayout(valueWidget); valueRow->setContentsMargins(0, 0, 0, 0); valueRow->setSpacing(12); // 同卡片行的标签与控件间距
    valueRow->addWidget(m_value, 1); valueRow->addWidget(m_operation);
    auto *actionWidget = new QWidget(content);
    auto *actionRow = new QHBoxLayout(actionWidget); actionRow->setContentsMargins(0, 0, 0, 0);
    actionRow->addStretch(1); actionRow->addWidget(m_read); actionRow->addWidget(m_write); // 读取 / 写入单独一行靠右，目标值占满整行
    m_memberLabel = new QLabel(content); m_valueLabel = new QLabel(content);
    cards::addGroup(layout, m_valuesTitle, {cards::makeRow(nullptr, findWidget), m_members, cards::makeRow(m_memberLabel, m_member),
                                            cards::makeRow(m_valueLabel, valueWidget), cards::makeRow(nullptr, actionWidget)}, content);
    // 卡片下方的脚注：能力摘要、写入结果（空的写入结果仍占一行高，放在最后不留空隙）
    m_evidence = new QLabel(objectPage); m_evidence->setObjectName("writeEvidence"); m_evidence->setWordWrap(true); m_evidence->setTextFormat(Qt::PlainText);
    for (QLabel *note : {m_capabilityStatus, m_evidence}) { Theme::setTone(note, "secondary"); note->setContentsMargins(16, 4, 16, 0); layout->addWidget(note); }
    layout->addStretch(1);
    scroll->setWidget(content);
    connect(m_find, &QPushButton::clicked, this, [this] { clearSelection(); send("/objects/find", "find", {{"type", m_type->text()}}); });
    connect(m_candidates, QOverload<int>::of(&QComboBox::activated), this, &CheatCenterWindow::selectObject);
    connect(m_members, &QTableWidget::cellClicked, this, [this](int row, int) { if (auto *item = m_members->item(row, 0)) m_member->setText(item->text()); if (m_read->isEnabled()) send("/objects/read", "read", memberArguments()); });
    connect(m_member, &QLineEdit::textChanged, this, [this] { ++m_selection; m_snapshotId.clear(); m_evidence->clear(); updateObjectControls(); });
    connect(m_read, &QPushButton::clicked, this, [this] { send("/objects/read", "read", memberArguments()); });
    connect(m_write, &QPushButton::clicked, this, [this] {
        auto args = memberArguments();
        args["snapshotId"] = m_snapshotId; args["operation"] = m_operation->currentData().toString();
        args["value"] = m_value->text().isEmpty() ? QJsonObject{{"null", true}} : QJsonObject{{"text", m_value->text()}};
        m_writeEvidence = {{"before", m_lastRead}, {"requested", args["value"]}};
        send("/objects/write", "write", args);
    });
    connect(m_translationPreference, &QCheckBox::toggled, this, [this](bool enabled) {
        if (!m_client->isConnected() || m_translationNotDeployed) return; // 停用（未部署）时被拨也不发偏好、不启动代理
        setTranslationWord(Checking);
        emit translationPreferenceChanged(enabled, m_client->session().sessionId); // 携带本控制台绑定的会话；主窗口在代理就绪后回调 sendTranslationSet
    });
    connect(m_client, &CheatBridgeClient::completed, this, &CheatCenterWindow::handle);
    connect(m_client, &CheatBridgeClient::failed, this, [this](const QString &id, const QString &, const QString &error) {
        if (!m_pending.contains(id)) return;
        const auto operation = m_pending.take(id);
        if (operation.selection != m_selection && operation.stage != "capabilities") return;
        if (operation.stage == "write") {
            m_uncertainMutation = id; m_mutationArguments = operation.arguments;
            m_writeEvidence["state"] = "unknown"; renderEvidence(m_writeEvidence);
            send("/requests/status", "status", {{"requestId", id}}); return;
        }
        m_mutationPending = false;
        m_snapshotId.clear(); m_evidence->setText((operation.stage == "write" || operation.stage == "verify" ? consoleui::state("unknown", m_lang) + consoleui::text(m_lang, "。", ". ") : "") + consoleui::error(error, m_lang));
        updateObjectControls();
    });
    clearObjectView(); setSpeed(100, false); updateLanguage(1);
}
void CheatCenterWindow::clearSelection()
{
    const auto oldObject = m_selectedObject;
    const auto oldSnapshot = m_snapshotId;
    ++m_selection; ++m_readSerial; m_mutationPending = false; m_uncertainMutation.clear(); m_mutationArguments = {};
    m_selectedObject.clear(); m_snapshotId.clear(); m_lastRead = {}; m_inspection = {};
    if (m_client && m_client->isConnected() && (!oldObject.isEmpty() || !oldSnapshot.isEmpty()))
        m_client->releaseResources(oldObject.isEmpty() ? QStringList{} : QStringList{oldObject}, oldSnapshot.isEmpty() ? QStringList{} : QStringList{oldSnapshot});
    m_members->setRowCount(0); m_member->clear(); m_value->clear(); m_evidence->clear(); updateObjectControls();
}
void CheatCenterWindow::clearObjectView()
{
    clearSelection(); QSignalBlocker blocker(m_candidates); m_candidates->clear(); m_candidates->setEnabled(false);
    m_pending.clear();
}
void CheatCenterWindow::openSession(const GameSession &session)
{
    clearObjectView(); m_client->openSession(session); m_capabilities = {};
    m_capabilityStatus->clear(); m_status->setText(QString("PID %1 · %2 · %3").arg(session.pid).arg(session.runtime, consoleui::text(m_lang, "读取能力中", "Reading capabilities")));
    m_lastTranslationState = {}; m_translationRecheck = false; m_translationError.clear(); setTranslationWord(Checking);
    m_translationNotDeployed = false;
    m_translationPreference->setEnabled(true);
    send("/capabilities", "capabilities"); send("/translation/state", "translation");
    setRowVisible(m_speedRow, false); m_client->request("/time/scale", "GET"); // 显示游戏实际倍率，不假定 1×
    refreshDemosaicStatus(); m_demosaicTimer->start();
}
void CheatCenterWindow::closeSession(const QString &reason)
{
    m_demosaicTimer->stop();
    // 换选游戏/等待握手时游戏仍在运行：趁桥还在，尽力把游戏恢复 1×（发后不管，不受 cancelSession 中止）
    m_client->sendControl(m_client->session(), "/time/scale", {{"multiplier", 1}});
    m_client->sendControl(m_client->session(), "/hooks/clear", {});   // Ruling 27：钩子同样尽力撤销（桥关闭时也会自行撤销）
    setSpeed(100, false); setRowVisible(m_speedRow, false); setRowVisible(m_hooksStatus->parentWidget(), false);
    m_client->cancelSession(); m_capabilities = {}; clearObjectView();
    m_capabilityStatus->clear(); m_status->setText(consoleui::text(m_lang, "游戏控制连接已断开", "Game control disconnected")); m_status->setToolTip(reason); setTranslationWord(NotConnected); updateObjectControls();
    m_translationNotDeployed = false;
    m_translationPreference->setEnabled(true);
}
void CheatCenterWindow::send(const QString &path, const QString &stage, const QJsonObject &args)
{
    if (stage == "read" || stage == "verify" || stage == "reconcile") ++m_readSerial;
    if (stage == "write") { m_mutationPending = true; m_mutationArguments = args; ++m_readSerial; updateObjectControls(); }
    const auto id = m_client->request(path, path == "/capabilities" || path == "/translation/state" ? "GET" : "POST", args);
    if (!id.isEmpty()) m_pending.insert(id, {m_selection, m_readSerial, stage, args});
}
QJsonObject CheatCenterWindow::memberArguments() const
{
    QJsonObject args{{"objectId", m_selectedObject}};
    if (m_member->text().trimmed().startsWith('[')) {
        const auto path = QJsonDocument::fromJson(m_member->text().toUtf8());
        if (path.isArray()) args["path"] = path.array();
    } else args["member"] = m_member->text();
    return args;
}
void CheatCenterWindow::selectObject(int index)
{
    if (index < 0) return;
    const auto id = m_candidates->itemData(index).toString();
    clearSelection(); m_selectedObject = id;
    send("/objects/inspect", "inspect", {{"objectId", id}});
}
void CheatCenterWindow::handle(const QString &id, const QString &, const QJsonObject &envelope)
{
    if (!m_pending.contains(id)) return;
    const auto pending = m_pending.take(id);
    if (pending.stage != "capabilities" && pending.stage != "translation" && pending.selection != m_selection) return;
    if ((pending.stage == "read" || pending.stage == "verify" || pending.stage == "reconcile") && pending.readSerial != m_readSerial) {
        const auto snapshot = envelope.value("result").toObject().value("snapshotId").toString();
        if (!snapshot.isEmpty()) m_client->releaseResources({}, {snapshot});
        return;
    }
    const auto result = envelope["result"].toObject();
    const auto executionState = envelope.value("state").toString();
    if (pending.stage == "write" && (executionState == "unknown" || executionState == "executed-unverified")) {
        m_uncertainMutation = id; m_mutationArguments = pending.arguments; m_writeEvidence["state"] = executionState;
        renderEvidence(m_writeEvidence); send("/requests/status", "status", {{"requestId", id}}); return;
    }
    const auto error = envelope["error"].toString(result["error"].toString());
    if (!error.isEmpty() || envelope["state"] == "not-executed") {
        if (pending.stage == "translation" || pending.stage == "translationSet") {
            if (!m_translationNotDeployed) { // 未部署而停用时保持「未部署翻译插件」到换会话
                setTranslationWord(Unknown);
                m_translationStatus->setToolTip(consoleui::error(error, m_lang)); // 原因只放悬停说明，行内只留短词
            }
            if (std::exchange(m_translationError, error) != error)
                LogManager::instance().addLog(consoleui::text(m_lang, "翻译状态请求失败：%1", "Translation state request failed: %1").arg(error.toHtmlEscaped()));
            m_translationRecheck = true; // 回退到实际状态（开关不被 desired 卡住）：等下次轮询再读，出错的桥不被连续请求
            return;
        }
        if (pending.stage == "write" && error == "null-for-value-type") // 目标值留空 = 写 null，桥拒绝不能为空的字段
            showToast(this, consoleui::text(m_lang, "该字段不能为空", "This field can't be empty"), true);
        m_mutationPending = false; m_snapshotId.clear(); m_evidence->setText(consoleui::error(error, m_lang)); updateObjectControls(); return;
    }
    if (pending.stage == "capabilities") { setCapabilities(result); return; }
    if (pending.stage == "translation" || pending.stage == "translationSet") {
        renderTranslationState(result);
        if (pending.stage == "translationSet" && result.value("actual").toString() == "off") emit translationOffConfirmed(m_client->session().sessionId);
        return;
    }
    if (pending.stage == "find") {
        QSignalBlocker blocker(m_candidates); m_candidates->clear();
        const auto rows = result["candidates"].toArray();
        for (const auto &item : rows) { const auto row = item.toObject(); m_candidates->addItem(row["type"].toString() + " · " + row["path"].toString() + " · " + row["name"].toString(), row["objectId"].toString()); }
        m_candidates->setEnabled(!rows.isEmpty());
        if (rows.size() == 1) selectObject(0);
        else m_candidates->setCurrentIndex(-1);
        return;
    }
    if (pending.stage == "inspect") {
        m_inspection = result;
        const auto writable = [this](bool yes) { // 末列「可写」单元格：右对齐，同表头
            auto *cell = new QTableWidgetItem(yes ? consoleui::text(m_lang, "是", "yes") : consoleui::text(m_lang, "否", "no"));
            cell->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            return cell;
        };
        for (const auto &item : result["members"].toArray()) {
            const auto member = item.toObject(); const int row = m_members->rowCount(); m_members->insertRow(row);
            m_members->setItem(row, 0, new QTableWidgetItem(member["name"].toString())); m_members->setItem(row, 1, new QTableWidgetItem(member["type"].toString())); m_members->setItem(row, 2, writable(member["writable"].toBool()));
        }
        for (const auto &item : result["entries"].toArray()) {
            const auto entry = item.toObject(); const int row = m_members->rowCount(); m_members->insertRow(row);
            const auto step = entry.contains("key") ? QJsonObject{{"key", entry["key"]}} : QJsonObject{{"index", entry["index"]}};
            m_members->setItem(row, 0, new QTableWidgetItem(QString::fromUtf8(QJsonDocument(QJsonArray{step}).toJson(QJsonDocument::Compact))));
            m_members->setItem(row, 1, new QTableWidgetItem(entry["value"].toObject()["type"].toString())); m_members->setItem(row, 2, writable(true));
        }
        if (m_members->rowCount() == 1) m_member->setText(m_members->item(0, 0)->text());
        updateObjectControls(); return;
    }
    if (pending.stage == "read") {
        if (!m_snapshotId.isEmpty()) m_client->releaseResources({}, {m_snapshotId});
        m_snapshotId = result["snapshotId"].toString(); m_lastRead = result; m_value->setText(result["text"].toString());
        if (result.contains("objectId")) m_evidence->setText(consoleui::text(m_lang, "对象引用：%1（可在路径中继续读取）", "Object reference: %1 (extend the path to read further)").arg(result["objectId"].toString()));
        else m_evidence->setText(consoleui::text(m_lang, "读取前值：%1", "Value before: %1").arg(result["text"].toString()));
        updateObjectControls(); return;
    }
    if (pending.stage == "status") {
        if (result.value("executing").toBool()) {
            QTimer::singleShot(250, this, [this, selection = m_selection] {
                if (selection == m_selection && m_client->isConnected() && !m_uncertainMutation.isEmpty()) send("/requests/status", "status", {{"requestId", m_uncertainMutation}});
            });
            return;
        }
        const auto outcome = result.value("outcome").toObject();
        const auto outcomeResult = outcome.value("result").toObject();
        if (!m_uncertainMutation.isEmpty()) m_client->acknowledge(m_uncertainMutation);
        if (outcomeResult.contains("target")) m_writeEvidence["target"] = outcomeResult.value("target");
        m_writeEvidence["state"] = outcome.value("state").toString("unknown");
        QJsonObject args{{"objectId", m_mutationArguments.value("objectId")}};
        if (m_mutationArguments.contains("path")) args["path"] = m_mutationArguments.value("path"); else args["member"] = m_mutationArguments.value("member");
        send("/objects/read", outcome.value("state") == "verified" ? "verify" : "reconcile", args); return;
    }
    if (pending.stage == "reconcile") {
        m_writeEvidence["after"] = result; m_writeEvidence["state"] = "unknown"; m_mutationPending = false;
        renderEvidence(m_writeEvidence); updateObjectControls(); return;
    }
    if (pending.stage == "write") {
        m_writeEvidence["target"] = result["target"]; m_writeEvidence["after"] = result["after"]; m_writeEvidence["state"] = envelope["state"];
        renderEvidence(m_writeEvidence);
        if (envelope["state"] == "verified" || result["state"] == "verified") {
            QJsonObject args{{"objectId", pending.arguments["objectId"]}};
            if (pending.arguments.contains("path")) args["path"] = pending.arguments["path"]; else args["member"] = pending.arguments["member"];
            send("/objects/read", "verify", args);
        }
        return;
    }
    if (pending.stage == "verify") {
        m_writeEvidence["after"] = result; m_writeEvidence["state"] = sameTypedUnityValue(m_writeEvidence["target"].toObject(), result) ? "verified" : "executed-unverified";
        m_mutationPending = false; m_snapshotId = result["snapshotId"].toString(); renderEvidence(m_writeEvidence); updateObjectControls(); return;
    }
}
void CheatCenterWindow::renderEvidence(const QJsonObject &value)
{
    m_evidence->setText(consoleui::evidenceSummary(value, m_lang));
}
void CheatCenterWindow::updateObjectControls()
{
    const bool connected = m_client->isConnected();
    const bool selected = connected && !m_selectedObject.isEmpty();
    m_find->setEnabled(connected && m_capabilities["objects"].toObject()["status"] == "available");
    m_read->setEnabled(selected && !m_member->text().isEmpty());
    m_write->setEnabled(selected && !m_snapshotId.isEmpty() && !m_mutationPending && m_capabilities.value("members.write").toObject().value("status") == "available");
}
void CheatCenterWindow::setCapabilities(const QJsonObject &capabilities)
{
    m_capabilities = capabilities;
    QStringList lines;
    for (auto it = capabilities.begin(); it != capabilities.end(); ++it) if (it.value().isObject()) lines << it.key() + ": " + it.value().toObject()["status"].toString() + " " + it.value().toObject()["reason"].toString();
    m_capabilityStatus->setText(consoleui::capabilitySummary(capabilities, m_lang));
    m_capabilityStatus->setToolTip(lines.join("\n"));
    setRowVisible(m_speedRow, capabilities.value("timeScale").toObject().value("status") == "available");
    emit speedControlChanged(!m_speedRow->isHidden());
    m_status->setText(QString("PID %1 · %2 · %3").arg(m_client->session().pid).arg(m_client->session().runtime, consoleui::text(m_lang, "控制已连接", "Control connected")));
    updateObjectControls();
    emit capabilitiesChanged(capabilities);
}
void CheatCenterWindow::setTranslationPreference(bool enabled, bool deployed)
{
    if (!deployed) return renderTranslationState({{"deployed", false}});
    QSignalBlocker blocker(m_translationPreference); m_translationPreference->setChecked(enabled);
}
void CheatCenterWindow::setTranslationLive(bool enabled)
{
    m_translationPreference->setChecked(enabled);
}
void CheatCenterWindow::sendTranslationSet(bool enabled)
{
    send("/translation/set", "translationSet", {{"enabled", enabled}});
}
void CheatCenterWindow::rejectTranslationOn()
{
    setTranslationPreference(false);
    setTranslationWord(Off);
    showToast(this, consoleui::text(m_lang, "翻译服务启动失败，请检查端口", "The translation service didn't start; check the port"), true);
}
void CheatCenterWindow::setTranslationWord(TranslationWord word)
{
    m_translationWord = word;
    m_translationStatus->setText(consoleui::text(m_lang, kTranslationWords[word][0], kTranslationWords[word][1]));
    m_translationStatus->setToolTip(QString());
}
void CheatCenterWindow::renderTranslationState(const QJsonObject &state)
{
    // 未部署（桥报 deployed:false，或本次启动没启用 XUAT 而已停用）：关闭并停用到换会话，Agent 状态读作 not-deployed
    if (m_translationNotDeployed || !state.value("deployed").toBool(true)) {
        m_translationNotDeployed = true;
        {
            QSignalBlocker blocker(m_translationPreference);
            m_translationPreference->setChecked(false);
        }
        m_translationPreference->setEnabled(false);
        m_lastTranslationState = {{"actual", "not-deployed"}};
        setTranslationWord(NotDeployed);
        return;
    }
    const auto actual = state.value("actual").toString();
    if (actual.isEmpty()) {
        setTranslationWord(Unknown);
        return;
    }
    m_lastTranslationState = state;
    m_translationError.clear(); // 读到了实际状态：之后再出同一错误算新的一次，再记进运行日志
    const bool on = actual == "on";
    {
        QSignalBlocker blocker(m_translationPreference);
        m_translationPreference->setChecked(on);
    }
    setTranslationWord(on ? On : Off);
    m_translationStatus->setToolTip(state.value("warning").toString()); // 如 XUAT 版本不支持即时切换：原因只放悬停说明
}
void CheatCenterWindow::updateLanguage(int lang)
{
    m_lang = lang;
    const bool zh = lang == 1;
    setWindowTitle(zh ? QStringLiteral("anonGameTools 游戏控制台") : QStringLiteral("anonGameTools Game Console"));
    m_status->setText(m_client->isConnected()
        ? QStringLiteral("PID %1 · %2 · %3").arg(m_client->session().pid).arg(m_client->session().runtime, zh ? QStringLiteral("控制已连接") : QStringLiteral("Control connected"))
        : (zh ? QStringLiteral("游戏未连接") : QStringLiteral("Game disconnected")));
    m_translationTitle->setText(zh ? QStringLiteral("启用翻译（当前游戏）") : QStringLiteral("Enable live translation (current game)"));
    m_translationPreference->setAccessibleName(m_translationTitle->text());
    setTranslationWord(m_translationWord);
    m_demosaicTitle->setText(zh ? QStringLiteral("去马赛克") : QStringLiteral("Demosaic"));
    m_speedTitle->setText(zh ? QStringLiteral("游戏速度") : QStringLiteral("Game speed"));
    m_speedSlider->setAccessibleName(m_speedTitle->text());
    m_speedRow->setToolTip(zh ? QStringLiteral("Ctrl+Alt+↑ / ↓ 切换档位 · Ctrl+Alt+0 恢复 1×")
                              : QStringLiteral("Ctrl+Alt+↑ / ↓ switch presets · Ctrl+Alt+0 resets to 1×"));
    refreshDemosaicStatus();
    m_find->setText(zh ? QStringLiteral("查找") : QStringLiteral("Find"));
    m_read->setText(zh ? QStringLiteral("读取") : QStringLiteral("Read"));
    m_write->setText(zh ? QStringLiteral("写入并读回") : QStringLiteral("Write and verify"));
    m_members->setHorizontalHeaderLabels(zh ? QStringList{QStringLiteral("成员/条目"), QStringLiteral("声明类型"), QStringLiteral("可写")}
                                                  : QStringList{QStringLiteral("Member/entry"), QStringLiteral("Declared type"), QStringLiteral("Writable")});
    m_type->setPlaceholderText(zh ? QStringLiteral("类型名（留空浏览）") : QStringLiteral("Type (blank: all)"));
    m_member->setPlaceholderText(zh ? QStringLiteral("成员名或 JSON 路径，如 [\"data\",\"cash\"]") : QStringLiteral("Name or JSON path, e.g. [\"data\",\"cash\"]"));
    m_value->setPlaceholderText(zh ? QStringLiteral("新值") : QStringLiteral("New value"));
    m_evidence->clear(); // 结果行只存渲染好的文字：切语言时清空，不留另一种语言的旧提示
    m_candidatesLabel->setText(zh ? QStringLiteral("候选对象") : QStringLiteral("Candidates"));
    m_gameTitle->setText(zh ? QStringLiteral("游戏") : QStringLiteral("Game"));
    m_valuesTitle->setText(zh ? QStringLiteral("数值修改") : QStringLiteral("Values"));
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
void CheatCenterWindow::setGameDirectory(const QString &gameDir)
{
    m_gameDir = gameDir;
    m_demosaicScan = {};
    refreshDemosaicStatus();
}
void CheatCenterWindow::refreshDemosaicStatus()
{
    if (m_client->isConnected()) m_client->request("/hooks", "GET");
    setRowVisible(m_demosaicStatus->parentWidget(), !m_gameDir.isEmpty());
    if (m_gameDir.isEmpty()) return;
    deployment::scanDemosaicLog(m_gameDir, m_demosaicScan);
    m_demosaicStatus->setText(deployment::demosaicStatusText(m_demosaicScan, deployment::isDemosaicDeployed(m_gameDir), m_lang));
    m_demosaicStatus->setToolTip(m_demosaicScan.lastPaths.join('\n'));
    Theme::setTone(m_demosaicStatus, m_demosaicScan.removed > 0 ? "success" : m_demosaicScan.error ? "warning" : "secondary");
}
void CheatCenterWindow::setSpeed(int hundredths, bool post)
{
    { QSignalBlocker blocker(m_speedSlider); m_speedSlider->setValue(hundredths); }
    m_speedValue->setText(QString::number(hundredths / 100.0, 'f', hundredths % 10 ? 2 : 1) + QStringLiteral("×"));
    for (auto *button : m_speedPresets) button->setChecked(button->property("speed").toInt() == hundredths);
    if (post) m_client->request("/time/scale", "POST", {{"multiplier", hundredths / 100.0}});
}
void CheatCenterWindow::stepSpeed(int direction)
{
    if (m_speedRow->isHidden()) return; // 无 timeScale 能力
    const int current = m_speedSlider->value();
    int target = direction == 0 ? 100 : current;
    if (direction > 0) for (const int preset : kSpeedPresets) if (preset > current) { target = preset; break; }
    if (direction < 0) for (const int preset : kSpeedPresets) if (preset < current) target = preset;
    setSpeed(target, true);
}
bool CheatCenterWindow::isSessionConnected() const { return m_client->isConnected(); }
void CheatCenterWindow::setRowVisible(QWidget *row, bool visible)
{
    row->setVisible(visible);
    if (QFrame *separator = m_rowSeparators.value(row)) separator->setVisible(visible);
}
