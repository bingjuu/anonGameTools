#include "ui_kit/Theme.h"
#include "ui_kit/ThemeTokens.h"

#include <QAbstractItemView>
#include <QAbstractItemModel>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QIcon>
#include <QSlider>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QVariantAnimation>
#include <QWheelEvent>
#include <QDir>
#include <QFont>
#include <QGuiApplication>
#include <QStyle>
#include <QStyleHints>
#include <QWidget>

namespace {
constexpr qreal kCheckRadius = agt::uikit::ThemeMetrics::kCheckRadius; // 同 QSS QCheckBox::indicator 的 border-radius

// 勾选动效（QSS 不能做动画）：每个普通勾选框挂一个 checkAnim（0 = 未勾选，1 = 勾选），切换时 180ms 缓出；
// 不可见/禁用/减弱动态效果时直接到终值。SwitchCheckBox 自绘轨道，不挂
void watchCheckBox(QCheckBox *box)
{
    if (box->property("agtSwitch").toBool() || box->findChild<QVariantAnimation *>("checkAnim", Qt::FindDirectChildrenOnly)) return;
    auto *anim = new QVariantAnimation(box);
    anim->setObjectName("checkAnim");
    anim->setEasingCurve(QEasingCurve::OutCubic);
    anim->setStartValue(qreal(box->isChecked()));
    anim->setEndValue(qreal(box->isChecked()));
    QObject::connect(anim, &QVariantAnimation::valueChanged, box, qOverload<>(&QWidget::update));
    QObject::connect(anim, &QVariantAnimation::finished, box, qOverload<>(&QWidget::update)); // 交回 QSS 画终态
    QObject::connect(box, &QCheckBox::toggled, anim, [box, anim](bool on) {
        const qreal from = anim->currentValue().toReal();
        anim->stop();
        const int ms = box->isVisible() && box->isEnabled() ? Theme::motionMs(180) : 0;
        anim->setStartValue(ms ? from : qreal(on));
        anim->setEndValue(qreal(on));
        if (!ms) return;
        anim->setDuration(ms);
        anim->start();
    });
}

// 动效进行中代画：先按未勾选画整个控件（QSS 样式），再按进度叠加 accent 圆角填充与缩放淡入的对勾；停下后不拦截，终态即 QSS 静态样式
bool paintCheckBox(QCheckBox *box)
{
    auto *anim = box->findChild<QVariantAnimation *>("checkAnim", Qt::FindDirectChildrenOnly);
    if (!anim || anim->state() == QAbstractAnimation::Stopped) return false;
    const qreal progress = anim->currentValue().toReal();
    QStylePainter painter(box);
    QStyleOptionButton option;
    option.initFrom(box);
    option.text = box->text();
    option.icon = box->icon();
    option.iconSize = box->iconSize();
    option.state |= QStyle::State_Off | (box->isDown() ? QStyle::State_Sunken : QStyle::State_None);
    painter.drawControl(QStyle::CE_CheckBox, option);
    const QRectF indicator = box->style()->subElementRect(QStyle::SE_CheckBoxIndicator, &option, box);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    painter.setOpacity(progress);
    painter.setPen(Qt::NoPen);
    painter.setBrush(box->palette().color(QPalette::Accent));
    painter.drawRoundedRect(indicator, kCheckRadius, kCheckRadius);
    painter.translate(indicator.center());
    painter.scale(0.6 + 0.4 * progress, 0.6 + 0.4 * progress);
    QIcon(QStringLiteral("arrow:check.png")).paint(&painter, QRect(-6, -6, 12, 12)); // 12x12 对勾，同 QSS 居中位置
    return true;
}

// 应用级过滤器：下拉弹窗外观 + 勾选框动效
// 下拉弹窗的顶层容器默认是方角不透明窗口：去边框/阴影并透明，QSS 圆角才可见（forum.qt.io/topic/76085、126747）
class AppStyleFilter : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Wheel) {
            if (qobject_cast<QAbstractSpinBox *>(watched)
                || qobject_cast<QComboBox *>(watched)
                || qobject_cast<QSlider *>(watched)) {
                auto *widget = static_cast<QWidget *>(watched);
                auto *wheel = static_cast<QWheelEvent *>(event);
                QWidget *target = widget->isWindow() ? nullptr : widget->parentWidget();
                while (target) {
                    if (auto *scroll = qobject_cast<QAbstractScrollArea *>(target)) {
                        QWidget *vp = scroll->viewport() ? scroll->viewport() : static_cast<QWidget *>(scroll);
                        QWheelEvent forwarded(
                            widget->mapTo(vp, wheel->position()),
                            wheel->globalPosition(),
                            wheel->pixelDelta(),
                            wheel->angleDelta(),
                            wheel->buttons(),
                            wheel->modifiers(),
                            wheel->phase(),
                            wheel->inverted(),
                            wheel->source(),
                            wheel->pointingDevice());
                        forwarded.setAccepted(false);
                        QApplication::sendEvent(vp, &forwarded);
                        if (forwarded.isAccepted()) {
                            wheel->accept();
                            return true;
                        }
                    }
                    if (target->isWindow()) {
                        break;
                    }
                    target = target->parentWidget();
                }
                wheel->ignore();
                return true;
            }
        } else if (event->type() == QEvent::Paint) {
            if (auto *box = qobject_cast<QCheckBox *>(watched)) return paintCheckBox(box);
        } else if (event->type() == QEvent::Polish) {
            if (qobject_cast<QAbstractSpinBox *>(watched)
                || qobject_cast<QComboBox *>(watched)
                || qobject_cast<QSlider *>(watched)) {
                auto *widget = static_cast<QWidget *>(watched);
                if (widget->focusPolicy() == Qt::WheelFocus) {
                    widget->setFocusPolicy(Qt::StrongFocus);
                }
            }
            if (auto *box = qobject_cast<QCheckBox *>(watched)) watchCheckBox(box);
            if (auto *combo = qobject_cast<QComboBox *>(watched)) {
                QWidget *popup = combo->view()->window();
                popup->setWindowFlags(Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
                popup->setAttribute(Qt::WA_TranslucentBackground);
                popup->installEventFilter(this);
            }
        } else if (event->type() == QEvent::Show) {
            // 弹窗宽度默认等于下拉框宽，长文案会被省略：每次显示按最宽条目撑开（只改弹窗，不改下拉框）。
            // 最宽条目取视图的尺寸提示（已含 QSS 条目内边距），再加弹窗比视口多出的部分（视图内边距、边框、容器边距），不写死常量
            // 过滤器装在应用上：只认下拉框的弹窗容器（其父为下拉框），下拉框本身与外层页面的 Show 不动
            auto *popup = qobject_cast<QWidget *>(watched);
            auto *view = popup && qobject_cast<QComboBox *>(popup->parentWidget()) ? popup->findChild<QAbstractItemView *>() : nullptr;
            if (view && view->model()) {
                if (const int need = view->sizeHintForColumn(0) + popup->width() - view->viewport()->width(); popup->width() < need)
                    popup->resize(need, popup->height());
            }
        }
        return false;
    }
};
} // namespace

namespace Theme {

QPalette palette(bool dark)
{
    const auto &t = agt::uikit::paletteTokens(dark);

    QPalette p;
    p.setColor(QPalette::Window, QColor(QLatin1String(t.window)));
    p.setColor(QPalette::Base, QColor(QLatin1String(t.base)));
    p.setColor(QPalette::ToolTipBase, QColor(QLatin1String(t.base)));
    p.setColor(QPalette::Button, QColor(QLatin1String(t.button)));
    p.setColor(QPalette::AlternateBase, QColor(QLatin1String(t.button)));
    p.setColor(QPalette::WindowText, QColor(QLatin1String(t.text)));
    p.setColor(QPalette::Text, QColor(QLatin1String(t.text)));
    p.setColor(QPalette::ButtonText, QColor(QLatin1String(t.text)));
    p.setColor(QPalette::ToolTipText, QColor(QLatin1String(t.text)));
    p.setColor(QPalette::PlaceholderText, QColor(QLatin1String(t.placeholder)));
    p.setColor(QPalette::Mid, QColor(QLatin1String(t.mid)));
    p.setColor(QPalette::Light, QColor(QLatin1String(t.light)));
    p.setColor(QPalette::Midlight, QColor(QLatin1String(t.midlight)));
    p.setColor(QPalette::Dark, QColor(QLatin1String(t.dark)));
    p.setColor(QPalette::Accent, QColor(QLatin1String(t.accent)));
    p.setColor(QPalette::Highlight, QColor(QLatin1String(t.accent)));
    p.setColor(QPalette::Link, QColor(QLatin1String(t.link)));
    p.setColor(QPalette::LinkVisited, QColor(QLatin1String(t.link)));
    p.setColor(QPalette::HighlightedText, QColor(QLatin1String(t.highlightedText)));
    p.setColor(QPalette::Disabled, QPalette::Text, QColor(QLatin1String(t.placeholder)));
    p.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(QLatin1String(t.placeholder)));
    p.setColor(QPalette::Disabled, QPalette::WindowText, QColor(QLatin1String(t.placeholder)));
    return p;
}

QColor tone(Tone tone)
{
    switch (tone) {
    case Tone::Success: return QColor(QLatin1String(agt::uikit::kToneSuccessHex));
    case Tone::Warning: return QColor(QLatin1String(agt::uikit::kToneWarningHex));
    case Tone::Danger: return QColor(QLatin1String(agt::uikit::kToneDangerHex));
    }
    return QColor();
}

QString styleSheet()
{
    // 追加新选择器：直接在下面的原始字符串里加规则，只用 palette(...) 与三种 tone 令牌（来自 ThemeTokens.h）。
    static const QString kSheet = QStringLiteral(R"QSS(
QWidget { color: palette(text); font-size: 14px; }
QMainWindow, QDialog { background: palette(window); }

/* ---- 按钮 ---- */
QPushButton { background: palette(button); color: palette(button-text); border: 1px solid transparent; border-radius: 8px; padding: 7px 16px; min-height: 20px; }
QPushButton:hover { background: palette(midlight); }
QPushButton:pressed { background: palette(mid); }
QPushButton:disabled { background: palette(button); color: palette(placeholder-text); border: 1px solid transparent; }
QPushButton[variant="primary"] { background: palette(accent); color: palette(highlighted-text); min-width: 160px; }
QPushButton#saveSettings { min-width: 0px; } /* 设置页操作行的「保存」按文字宽（同行其余按钮）：500 宽英文不溢出 */
QPushButton[variant="primary"]:hover { background: palette(link); }
QPushButton[variant="primary"]:pressed { background: palette(dark); }
QPushButton[variant="plain"] { background: transparent; color: palette(accent); border: none; padding: 8px 8px; }
QPushButton[variant="plain"][flushRight="true"] { padding: 8px 0px 8px 8px; } /* 行尾链接：文字右缘贴齐卡片内缘（与开关/分隔线对齐） */
QPushButton[variant="plain"]:hover, QPushButton[variant="plain"]:pressed { background: transparent; color: palette(link); }
QPushButton[variant="plain"]:disabled { background: transparent; color: palette(placeholder-text); border: none; }
QPushButton[variant="primary"]:disabled { background: palette(button); color: palette(placeholder-text); border: 1px solid transparent; }
/* 忙碌（LoadingOverlay 转圈中）：文字透明，尺寸不变 */
QPushButton[busy="true"], QPushButton[busy="true"]:hover, QPushButton[busy="true"]:pressed { color: transparent; }

QToolButton { background: transparent; color: palette(text); border: 1px solid transparent; border-radius: 8px; padding: 4px 8px; }
QToolButton:hover, QToolButton:pressed { background: palette(button); }
QToolButton:disabled { color: palette(placeholder-text); }

/* ---- 输入 ---- */
/* 单行输入只留一根底线（无底色/边框/圆角）；聚焦底线 2px accent、下内边距 7→6，总高不变
   （QLineEdit 内容高 = 字高 19 + 2 = 21，21 + 7 + 7 + 1 = 36；QSpinBox 自身 sizeHint 更高，行内由 makeRow 限到 36） */
QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox { background: transparent; color: palette(text); border: none; border-bottom: 1px solid palette(mid); border-radius: 0; padding: 7px 2px 7px 2px; min-height: 20px; selection-background-color: palette(accent); selection-color: palette(highlighted-text); }
QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus { border-bottom: 2px solid palette(accent); padding-bottom: 6px; }
/* 卡片内行分隔线即那一根线：静止底线透明（宽度不变），聚焦仍显 accent */
[card="true"] QLineEdit, [card="true"] QComboBox, [card="true"] QSpinBox, [card="true"] QDoubleSpinBox { border-bottom-color: transparent; }
[card="true"] QLineEdit:focus, [card="true"] QComboBox:focus, [card="true"] QSpinBox:focus, [card="true"] QDoubleSpinBox:focus { border-bottom-color: palette(accent); }
QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled { color: palette(placeholder-text); }
/* 行首输入框（前面没有标签，leading=true）：左内边距 0，文字只留编辑框内置的 2px 文字边距，与卡片内标签列差 2px。
   不用负内边距：Fusion 下可编辑 QComboBox 的内嵌编辑框会被推到控件左缘之外，首字被裁 */
QLineEdit[leading="true"], QComboBox[leading="true"] { padding-left: 0px; }
/* 多行文本区保留填充框 */
QPlainTextEdit, QTextEdit { background: palette(button); color: palette(text); border: 2px solid transparent; border-radius: 8px; padding: 6px 8px; selection-background-color: palette(accent); selection-color: palette(highlighted-text); }
QPlainTextEdit:focus, QTextEdit:focus { border: 2px solid palette(accent); }
QPlainTextEdit:disabled, QTextEdit:disabled { color: palette(placeholder-text); }
/* 步进按钮与 8 宽箭头同宽、贴控件右缘：悬停胶囊（圆角 4 = 半宽）左右对称，箭头右缘 = 控件右缘（同开关 / 下拉箭头 / 行尾链接） */
QSpinBox::up-button, QDoubleSpinBox::up-button { subcontrol-origin: padding; subcontrol-position: top right; width: 8px; height: 16px; position: relative; top: 2px; border: none; border-radius: 4px; background: transparent; }
QSpinBox::down-button, QDoubleSpinBox::down-button { subcontrol-origin: padding; subcontrol-position: bottom right; width: 8px; height: 16px; position: relative; bottom: 2px; border: none; border-radius: 4px; background: transparent; }
QSpinBox::up-button:hover, QDoubleSpinBox::up-button:hover, QSpinBox::down-button:hover, QDoubleSpinBox::down-button:hover { background: palette(mid); }
QSpinBox::up-button:off, QDoubleSpinBox::up-button:off, QSpinBox::down-button:off, QDoubleSpinBox::down-button:off { background: transparent; }
/* 箭头：theme.qrc 里 8x5 三角 PNG（placeholder-text 色，含 @2x）；arrow: 搜索路径由 apply 指向 light/dark。QSS 边框三角在 Qt 里画不出斜边 */
QSpinBox::up-arrow, QDoubleSpinBox::up-arrow { image: url(arrow:up.png); width: 8px; height: 5px; }
QSpinBox::down-arrow, QDoubleSpinBox::down-arrow, QComboBox::down-arrow { image: url(arrow:down.png); width: 8px; height: 5px; }
QComboBox::drop-down { subcontrol-origin: padding; subcontrol-position: center right; width: 24px; border: none; background: transparent; }
QComboBox::down-arrow { subcontrol-position: center right; } /* 箭头贴下拉区右缘：右缘同开关 / 行尾链接（卡片内缘），点击区仍是 24 宽 */
QComboBox QAbstractItemView, QListWidget#restorePoints { background: palette(base); color: palette(text); border: 1px solid palette(mid); border-radius: 10px; padding: 4px; outline: none; selection-background-color: transparent; }
QComboBox QAbstractItemView::item, QListWidget#restorePoints::item { border-radius: 6px; min-height: 24px; padding: 4px 8px; }
QComboBox QAbstractItemView::item:hover, QComboBox QAbstractItemView::item:selected,
QListWidget#restorePoints::item:hover, QListWidget#restorePoints::item:selected { background: palette(button); color: palette(text); }
QPlainTextEdit#glossaryTextEdit, QTextEdit#glossaryTextEdit { font-family: Consolas; font-size: 13px; }

QCheckBox { spacing: 8px; }
/* macOS 式圆角方框（多选语义，不做圆形）；各状态沿用此圆角。勾选动效的叠加层按同一圆角绘制（kCheckRadius） */
QCheckBox::indicator { width: 16px; height: 16px; background: palette(base); border: 1px solid palette(placeholder-text); border-radius: 4px; }
/* 勾：theme.qrc 里 12x12 圆头对勾 PNG（1.75px 笔画，白色，含 @2x），同 arrow: 搜索路径 */
QCheckBox::indicator:checked { background: palette(accent); border: 1px solid palette(accent); image: url(arrow:check.png); }
QCheckBox::indicator:disabled { background: palette(window); }
/* 禁用且已勾选：灰底保留白勾（window 底色上白勾看不见） */
QCheckBox::indicator:checked:disabled { background: palette(placeholder-text); border: 1px solid palette(placeholder-text); }

/* ---- 卡片 / 分组 ---- */
QGroupBox[card="true"], QFrame[card="true"], QWidget[card="true"] { background: palette(base); border: none; border-radius: 12px; }
QGroupBox { margin-top: 24px; }
QGroupBox:flat, QGroupBox[card="true"] { margin-top: 0; }
QGroupBox:flat { border: none; background: transparent; }
QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 8px; padding: 0 8px; color: palette(text); font-size: 15px; font-weight: 600; }

/* ---- 标签页：胶囊分段（轨道/滑块由 SegmentedTabBar 自绘，这里只管文字） ---- */
QTabWidget::pane { border: none; background: transparent; }
QTabWidget::tab-bar { alignment: center; }
QTabBar { border: none; alignment: center; }
QTabBar::tab { background: transparent; color: palette(placeholder-text); border: none; margin: 0; padding: 4px 12px; min-height: 20px; } /* 文字旁最小留白；其余留白由 SegmentedTabBar::tabSizeHint 按可用宽度给 */
QTabBar::tab:hover { color: palette(text); }
QTabBar::tab:selected { color: palette(text); }
QTabBar::tab:disabled { color: palette(mid); }
QTabBar::tab:focus { color: palette(text); }

/* ---- 标签 / 提示 ---- */
QLabel#dropZone { border: 1px dashed palette(placeholder-text); border-radius: 12px; background: transparent; color: palette(placeholder-text); padding: 40px 8px; font-size: 14px; }
QLabel#dropZone[emptyState="true"] { padding: 64px 24px; font-size: 15px; }
QLabel[tone="secondary"] { color: palette(placeholder-text); }
QLabel[tone="success"] { color: %1; }
QLabel[tone="warning"] { color: %2; }
QLabel[tone="danger"] { color: %3; }
QLabel#dialogTitle { font-size: 20px; font-weight: 600; }
/* 操作提示（showToast）：窗口底部居中的圆角胶囊；字色同 QLabel 默认 / [tone="danger"]。总高 ≥ 36 = 2×圆角，否则 Qt 放弃圆角 */
QLabel#toast { background: palette(base); border: 1px solid palette(mid); border-radius: 18px; padding: 8px 20px; min-height: 18px; }
QToolButton[sectionHeader="true"] { font-size: 15px; font-weight: 600; border: none; background: transparent; padding: 8px 16px 8px 0; text-align: left; }
QLabel#groupTitle { font-size: 13px; font-weight: 600; color: palette(placeholder-text); padding: 0 16px 0 16px; }
QLabel#footnote { font-size: 12px; color: palette(placeholder-text); padding: 4px 16px 0 16px; }
QFrame#rowSeparator { background: palette(mid); border: none; min-height: 1px; max-height: 1px; }
QFrame#composer { background: palette(base); border: 1px solid palette(mid); border-radius: 12px; padding: 7px; }
QFrame#composer[focused="true"] { border: 2px solid palette(accent); padding: 6px; }
QFrame#composer QPlainTextEdit { background: transparent; border: none; padding: 0; }
QFrame#composer QPlainTextEdit:focus { border: none; }
/* 速度预设：与分段标签同款——button 色胶囊轨道（总高 30 = 2×15），选中档 light 色浮块；未选文字 placeholder，选中 text */
QFrame#speedPresets { background: palette(button); border: none; border-radius: 15px; }
QFrame#speedPresets QPushButton { background: transparent; color: palette(placeholder-text); border: none; border-radius: 13px; padding: 3px 8px; min-height: 20px; }
QFrame#speedPresets QPushButton:hover { color: palette(text); }
QFrame#speedPresets QPushButton:checked { background: palette(light); color: palette(text); }
QPushButton#agentRun { min-width: 32px; max-width: 32px; min-height: 32px; max-height: 32px; border-radius: 16px; border: none; padding: 0; }
QPlainTextEdit#logView { background: palette(base); border: none; border-radius: 12px; padding: 12px; } /* + 文档边距 4 = 文字在卡片 +16 */
QPlainTextEdit#logView:focus { border: none; }
/* ---- Agent 对话流（ChatView）---- */
QScrollArea#agentLog, QScrollArea#agentLog > QWidget#qt_scrollarea_viewport, QWidget#chatList { background: palette(window); border: none; }
QLabel#userBubble { background: palette(button); color: palette(text); border-radius: 18px; padding: 8px 14px; min-height: 20px; } /* 总高 ≥ 36 = 2×圆角，否则 Qt 放弃圆角 */
QTextBrowser#assistantText { background: transparent; border: none; padding: 0; }
QToolButton#toolRow, QToolButton#thinkingRow { background: transparent; border: none; padding: 0; font-size: 12px; color: palette(placeholder-text); }
QToolButton#toolRow:hover, QToolButton#thinkingRow:hover { color: palette(text); }
QLabel#toolDetail { font-size: 12px; color: palette(placeholder-text); font-family: Consolas; }
QLabel#thinkingDetail { font-size: 12px; color: palette(placeholder-text); }
QLabel#systemLine { font-size: 12px; color: palette(placeholder-text); }
QLabel#systemLine[tone="danger"] { color: %3; }
QLabel#confirmTitle { font-size: 13px; font-weight: 600; color: palette(placeholder-text); }
QLabel#confirmResult { font-size: 12px; color: palette(placeholder-text); }
QToolTip { background: palette(base); color: palette(text); border: 1px solid palette(mid); border-radius: 8px; padding: 4px 8px; }

/* ---- 表格 ---- */
QTableWidget, QTableView { background: palette(base); alternate-background-color: palette(button); border: 1px solid palette(mid); border-radius: 8px; gridline-color: palette(mid); selection-background-color: palette(accent); selection-color: palette(highlighted-text); }
QHeaderView::section { background: palette(button); color: palette(text); border: none; border-bottom: 1px solid palette(mid); padding: 8px 8px; font-weight: 600; }
/* 卡片内的内嵌表格（R2）：统一通过 [embeddedTable="true"] 控制，不按 objectName 枚举；不再自带边框与底色，表头透明只留底部细线 */
QTableView[embeddedTable="true"] { border: none; border-radius: 0; background: transparent; }
QTableView[embeddedTable="true"] QHeaderView { background: transparent; } /* Fusion 会给表头控件本身铺 button 色：去掉，表头同卡片底色 */
/* 左右内边距 0（同行文字）：首列文字贴卡内左缘；末列右对齐时，文字右缘贴卡内右缘 */
QTableView[embeddedTable="true"] QHeaderView::section { background: transparent; padding: 8px 0; }
/* 行文字左内边距 -3：抵消样式给单元格文字留的 3px 边距（PM_FocusFrameHMargin + 1），行文字与表头、卡内标签同一左缘 */
QTableView[embeddedTable="true"]::item { border: none; border-bottom: 1px solid palette(mid); padding: 0 0 0 -3px; }
QLabel#imgPreviewBefore, QLabel#imgPreviewAfter { background: palette(window); border: none; border-radius: 8px; padding: 6px; color: palette(placeholder-text); }

/* ---- 进度条 ---- */
QProgressBar { background: palette(button); border: none; border-radius: 4px; min-height: 8px; max-height: 8px; }
QProgressBar::chunk { background: palette(accent); border-radius: 4px; }

/* ---- 菜单 ---- */
QMenu { background: palette(base); color: palette(text); border: 1px solid palette(mid); padding: 4px; }
QMenu::item { padding: 8px 24px; border-radius: 8px; }
QMenu::item:selected { background: palette(button); color: palette(text); }
QMenu::item:disabled { color: palette(placeholder-text); }
QMenu::separator { height: 1px; background: palette(mid); margin: 4px 8px; }

/* ---- 滚动区底色 ---- */
GameLauncherWidget, CheatCenterWindow, AgentPage, QWidget#imageTranslateTab, QWidget#pageContent, QWidget#logPage { background: palette(window); }
QScrollArea#launcherScroll, QScrollArea#launcherScroll > QWidget#qt_scrollarea_viewport,
QScrollArea#pageScroll, QScrollArea#pageScroll > QWidget#qt_scrollarea_viewport,
QScrollArea#controlScroll, QScrollArea#controlScroll > QWidget#qt_scrollarea_viewport,
QScrollArea#workshopTextScroll, QScrollArea#workshopTextScroll > QWidget#qt_scrollarea_viewport,
QScrollArea#workshopImageScroll, QScrollArea#workshopImageScroll > QWidget#qt_scrollarea_viewport { background: palette(window); border: none; }

/* ---- 滚动条：6px 圆角滑块，无箭头 ---- */
QScrollBar:vertical { background: transparent; width: 6px; margin: 0; border: none; }
QScrollBar:horizontal { background: transparent; height: 6px; margin: 0; border: none; }
QScrollBar::handle:vertical { background: palette(mid); border-radius: 3px; min-height: 24px; }
QScrollBar::handle:horizontal { background: palette(mid); border-radius: 3px; min-width: 24px; }
QScrollBar::handle:vertical:hover, QScrollBar::handle:vertical:pressed,
QScrollBar::handle:horizontal:hover, QScrollBar::handle:horizontal:pressed { background: palette(placeholder-text); }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; background: none; border: none; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
/* 常驻滚动条无可滚范围时 QWindowsStyle 以 disabled 绘制：隐去滑块，不留空轨 */
QScrollBar::handle:vertical:disabled { background: transparent; }
)QSS").arg(QLatin1String(agt::uikit::kToneSuccessHex),
           QLatin1String(agt::uikit::kToneWarningHex),
           QLatin1String(agt::uikit::kToneDangerHex));
    return kSheet;
}

void apply(bool dark)
{
    const QString sheet = styleSheet();
    if (qApp->styleSheet() != sheet) {
        QFont font;
        font.setFamilies({QStringLiteral("Segoe UI Variable Text"), QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI")});
        font.setPixelSize(14);
        font.setWeight(QFont::Normal);
        qApp->setFont(font);
    }
    static QObject *filter = [] { auto *f = new AppStyleFilter(qApp); qApp->installEventFilter(f); return f; }();
    Q_UNUSED(filter);
    QApplication::setEffectEnabled(Qt::UI_AnimateCombo, false);
    QGuiApplication::styleHints()->setColorScheme(dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
    qApp->setPalette(palette(dark));
    QDir::setSearchPaths(QStringLiteral("arrow"), {dark ? QStringLiteral(":/theme/arrows/dark") : QStringLiteral(":/theme/arrows/light")}); // QSS url(arrow:…)，样式表文本不随主题变
    // QStyleSheetStyle 在 polish 时把 palette(...) 烘焙进控件的显式调色板，换应用调色板不会刷新；
    // 换完调色板后重设（同一份）样式表，触发全量 repolish 按新调色板重新解析。
    qApp->setStyleSheet(sheet);
}

void setTone(QWidget *widget, const char *tone)
{
    widget->setProperty("tone", tone ? QVariant(QString::fromLatin1(tone)) : QVariant());
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

} // namespace Theme
