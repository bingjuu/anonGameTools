#pragma once
#include <QWidget>
#include <QPainter>
#include <QMouseEvent>
#include <QStyle>
#include <QVariantAnimation>
#include "ui_kit/Theme.h"

// 按钮忙碌指示：盖住整个按钮（接住点击，防重复触发），按钮置 busy 属性由 QSS 藏起文字，
// 原位只画一段旋转圆弧；减弱动态效果时圆弧静止不转。
class LoadingOverlay final : public QWidget {
    Q_OBJECT
public:
    explicit LoadingOverlay(QWidget *button) : QWidget(button) {
        hide();
        m_turn.setStartValue(0);
        m_turn.setEndValue(360);
        m_turn.setLoopCount(-1);
        connect(&m_turn, &QVariantAnimation::valueChanged, this, qOverload<>(&QWidget::update));
    }
    void start() {
        setBusy(true);
        setGeometry(parentWidget()->rect());
        raise();
        show();
        m_turn.setDuration(Theme::motionMs(800));
        if (m_turn.duration()) m_turn.start();
    }
    void stop() { m_turn.stop(); hide(); setBusy(false); }
    // 键盘 Space/Enter 走 click()，不经过覆盖层：发请求的入口先看这里，转圈期间直接返回
    bool isBusy() const { return parentWidget()->property("busy").toBool(); }

protected:
    // 接住点击（QWidget 默认 ignore 会冒泡到按钮），转圈期间不重复触发；双击默认转给 mousePressEvent
    void mousePressEvent(QMouseEvent *event) override { event->accept(); }
    void mouseReleaseEvent(QMouseEvent *event) override { event->accept(); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(palette().color(QPalette::Accent), 2, Qt::SolidLine, Qt::RoundCap));
        const QPointF c = QRectF(rect()).center();
        p.drawArc(QRectF(c.x() - 7, c.y() - 7, 14, 14), -m_turn.currentValue().toInt() * 16, 270 * 16);
    }

private:
    void setBusy(bool busy) {
        QWidget *button = parentWidget();
        button->setProperty("busy", busy);
        button->style()->unpolish(button);
        button->style()->polish(button);
    }
    QVariantAnimation m_turn;
};
