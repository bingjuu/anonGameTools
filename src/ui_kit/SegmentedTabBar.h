#pragma once
#include <QTabBar>
#include <QTabWidget>
#include <QPainter>
#include <QMouseEvent>
#include <QVariantAnimation>
#include "ui_kit/Theme.h"

// Apple 式分段控件：一条连续胶囊轨道 + 浮起滑块（OutCubic 滑动、按下微缩）。
// 文字仍由 QSS 绘制（标签背景透明）；颜色全部取自 palette()，随主题切换。
class SegmentedTabBar final : public QTabBar {
public:
    explicit SegmentedTabBar(QWidget *parent = nullptr) : QTabBar(parent) {
        setElideMode(Qt::ElideNone); // 默认值随样式而定；段收窄时文字居中占用两侧留白，绝不省略
        m_anim.setEasingCurve(QEasingCurve::OutCubic);
        connect(&m_anim, &QVariantAnimation::valueChanged, this, qOverload<>(&QWidget::update));
        connect(this, &QTabBar::currentChanged, this, [this](int index) {
            // 从当前所画位置出发：连点 / 键盘 / 滚轮时平滑改向；尚未绘制过（首次显示）则直接就位
            const QRect from = m_anim.state() == QAbstractAnimation::Running ? m_anim.currentValue().toRect() : m_thumb;
            m_anim.stop();
            if (from.isNull()) return;
            m_anim.setDuration(Theme::motionMs(240));
            m_anim.setStartValue(from);
            m_anim.setEndValue(tabRect(index).adjusted(2, 2, -2, -2));
            m_anim.start();
        });
    }

protected:
    // 等宽分段：每段取所有标签自然宽度的最大值（Apple 分段控件各段等宽）。QSS 左右 padding 12 是文字旁的最小留白，
    // 有空间时每侧再多 12（宽窗外观不变）；整条不超出页面内容列（父控件宽 − 左右页边距 2×20），收窄只吃掉这份额外留白
    QSize tabSizeHint(int index) const override {
        int width = 0;
        for (int j = 0; j < count(); ++j) width = qMax(width, QTabBar::tabSizeHint(j).width() + 24);
        if (parentWidget() && count()) width = qMin(width, (parentWidget()->width() - 40) / count());
        return {width, QTabBar::tabSizeHint(index).height()};
    }
    QSize minimumTabSizeHint(int index) const override { return tabSizeHint(index); }
    void paintEvent(QPaintEvent *event) override {
        {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            const QPalette &pal = palette();
            QRectF track;
            for (int i = 0; i < count(); ++i) track |= tabRect(i);
            p.setBrush(pal.color(QPalette::Button));
            p.drawRoundedRect(track, track.height() / 2, track.height() / 2);
            QColor separator = pal.color(QPalette::Mid);
            separator.setAlphaF(0.5);
            for (int i = 1; i < count(); ++i)
                if (i != currentIndex() && i - 1 != currentIndex()) {
                    const QRect t = tabRect(i);
                    p.fillRect(QRectF(t.left(), t.top() + t.height() / 4.0, 1, t.height() / 2.0), separator);
                }
            m_thumb = m_anim.state() == QAbstractAnimation::Running ? m_anim.currentValue().toRect() : tabRect(currentIndex()).adjusted(2, 2, -2, -2);
            QRectF thumb = m_thumb;
            if (m_pressed) thumb = QRectF(thumb.center() - QPointF(thumb.width(), thumb.height()) * 0.485, thumb.size() * 0.97);
            const qreal r = thumb.height() / 2;
            p.setBrush(QColor(0, 0, 0, 15));                       // 1px 描边
            p.drawRoundedRect(thumb.adjusted(-1, -1, 1, 1), r + 1, r + 1);
            p.setBrush(QColor(0, 0, 0, 20));                       // 柔和下投影
            p.drawRoundedRect(thumb.adjusted(0, 0, 0, 2), r, r);
            p.setBrush(pal.color(QPalette::Light));
            p.drawRoundedRect(thumb, r, r);
        }
        QTabBar::paintEvent(event);
    }
    void mousePressEvent(QMouseEvent *event) override {
        m_pressed = tabAt(event->position().toPoint()) == currentIndex();
        QTabBar::mousePressEvent(event);
        update();
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        m_pressed = false;
        QTabBar::mouseReleaseEvent(event);
        update();
    }
    void resizeEvent(QResizeEvent *event) override { m_anim.stop(); QTabBar::resizeEvent(event); }
    void tabLayoutChange() override { m_anim.stop(); QTabBar::tabLayoutChange(); }

private:
    QVariantAnimation m_anim;
    QRect m_thumb;
    bool m_pressed = false;
};

// QTabWidget::setTabBar 为 protected：最小子类在添加任何页之前装上分段栏
// 切页时新页面从窗口底色淡入：一层不吃鼠标的 tabFade 覆盖新页，alpha 255→0 后隐藏
class SegmentedTabWidget final : public QTabWidget {
public:
    explicit SegmentedTabWidget(QWidget *parent = nullptr) : QTabWidget(parent) {
        setTabBar(new SegmentedTabBar(this));
        m_fade = new QWidget(this);
        m_fade->setObjectName("tabFade");
        m_fade->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_fade->hide();
        m_fade->installEventFilter(this);
        m_anim.setStartValue(255);
        m_anim.setEndValue(0);
        m_anim.setEasingCurve(QEasingCurve::OutCubic);
        connect(&m_anim, &QVariantAnimation::valueChanged, m_fade, qOverload<>(&QWidget::update));
        connect(&m_anim, &QVariantAnimation::finished, m_fade, &QWidget::hide);
        connect(this, &QTabWidget::currentChanged, this, [this] {
            m_anim.stop();
            m_anim.setDuration(Theme::motionMs(160));
            if (!isVisible() || !m_anim.duration()) { m_fade->hide(); return; }
            m_fade->setGeometry(QRect(currentWidget()->mapTo(this, QPoint()), currentWidget()->size()));
            m_fade->raise();
            m_fade->show();
            m_anim.start();
        });
    }

protected:
    // 分段宽度取决于本控件宽度：先让标签栏按新宽度重排（setElideMode 会刷新缓存的标签尺寸），再按新尺寸摆放标签栏
    void resizeEvent(QResizeEvent *event) override {
        tabBar()->setElideMode(Qt::ElideNone);
        QTabWidget::resizeEvent(event);
    }
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched != m_fade || event->type() != QEvent::Paint) return QTabWidget::eventFilter(watched, event);
        QColor color = palette().color(QPalette::Window);
        color.setAlpha(m_anim.currentValue().toInt());
        QPainter(m_fade).fillRect(m_fade->rect(), color);
        return true;
    }

private:
    QWidget *m_fade = nullptr;
    QVariantAnimation m_anim;
};
