#pragma once
#include <QWidget>
#include <QLabel>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QSequentialAnimationGroup>
#include "ui_kit/Theme.h"

// 提示胶囊：显示期间窗口改大小（含最大化）时重新排位——过滤器装在窗口上，随提示删除自动撤下
class ToastLabel final : public QLabel
{
public:
    using QLabel::QLabel;
    // 底部居中、离底 24：一行放得下按文字宽；放不下就在窗口宽 − 40 内折行
    void place()
    {
        const QWidget *window = parentWidget();
        setWordWrap(false);
        QSize size = sizeHint();
        if (const int room = window->width() - 40; size.width() > room) {
            setWordWrap(true);
            size = {room, heightForWidth(room)};
        }
        setGeometry((window->width() - size.width()) / 2, window->height() - 24 - size.height(), size.width(), size.height());
    }
protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == parentWidget() && event->type() == QEvent::Resize) place();
        return false;
    }
};

// 操作反馈提示（toast）：anchor 所在窗口底部居中的圆角胶囊（QSS QLabel#toast），不吃鼠标；
// 淡入 → 停留约 2.5 s → 淡出后删除，失败用 danger 色字。新消息替换正在显示的那条。
// 淡入淡出同 fadeFromWindow 的不透明度效果；减弱动态效果时不做（直接出现，到时消失）
inline void showToast(QWidget *anchor, const QString &text, bool failure = false)
{
    QWidget *window = anchor->window();
    delete window->findChild<QLabel *>("toast", Qt::FindDirectChildrenOnly);
    auto *toast = new ToastLabel(text, window);
    toast->setObjectName("toast");
    toast->setAttribute(Qt::WA_TransparentForMouseEvents);
    toast->setTextFormat(Qt::PlainText);
    toast->setAlignment(Qt::AlignCenter);
    if (failure) Theme::setTone(toast, "danger");
    toast->ensurePolished();
    toast->place();
    window->installEventFilter(toast);
    auto *life = new QSequentialAnimationGroup(toast);
    const int ms = Theme::motionMs(200);
    auto *opacity = ms ? new QGraphicsOpacityEffect(toast) : nullptr;
    if (opacity) opacity->setOpacity(0.0); // 从透明开始，不先闪一帧
    toast->setGraphicsEffect(opacity);
    const auto fade = [&](qreal from, qreal to) {
        if (!opacity) return;
        auto *step = new QPropertyAnimation(opacity, "opacity");
        step->setDuration(ms);
        step->setStartValue(from);
        step->setEndValue(to);
        step->setEasingCurve(QEasingCurve::OutCubic);
        life->addAnimation(step);
    };
    fade(0.0, 1.0);
    life->addPause(2500);
    fade(1.0, 0.0);
    QObject::connect(life, &QAbstractAnimation::finished, toast, &QObject::deleteLater);
    toast->show();
    toast->raise();
    life->start();
}

// 主题 / 语言切换后调用：与切页 tabFade 同一手法——一层不吃鼠标、填窗口底色的覆盖层盖住 target，
// 不透明度 1→0 让新界面从底色淡入，结束即删除。减弱动态效果时不建覆盖层（直接就位）。
inline void fadeFromWindow(QWidget *target)
{
    const int ms = Theme::motionMs(200);
    if (!target || !target->isVisible() || !ms) return;
    auto *fade = new QWidget(target);
    fade->setObjectName("switchFade");
    fade->setAttribute(Qt::WA_TransparentForMouseEvents);
    fade->setAutoFillBackground(true); // 底色取切换后的 palette(window)
    fade->setGeometry(target->rect());
    // 有意的例外：不像 tabFade 自绘 alpha，而是给无子控件的纯色层挂不透明度效果——无需新类，离屏开销只是一块底色
    auto *opacity = new QGraphicsOpacityEffect(fade);
    fade->setGraphicsEffect(opacity);
    auto *anim = new QPropertyAnimation(opacity, "opacity", fade);
    anim->setDuration(ms);
    anim->setStartValue(1.0);
    anim->setEndValue(0.0);
    anim->setEasingCurve(QEasingCurve::OutCubic);
    QObject::connect(anim, &QPropertyAnimation::finished, fade, &QObject::deleteLater);
    fade->show();
    fade->raise();
    anim->start();
}
