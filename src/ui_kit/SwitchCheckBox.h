#pragma once
#include <QCheckBox>
#include <QPainter>
#include <QVariantAnimation>
#include "ui_kit/Theme.h"

// macOS 风格开关：文字在左，右侧 38x22 胶囊 + 18px 白色圆钮。保留 QCheckBox 全部信号/API。
class SwitchCheckBox final : public QCheckBox {
public:
    explicit SwitchCheckBox(QWidget *parent = nullptr) : QCheckBox(parent) { init(); }
    explicit SwitchCheckBox(const QString &text, QWidget *parent = nullptr) : QCheckBox(text, parent) { init(); }

    QSize sizeHint() const override {
        const QFontMetrics fm(font());
        // 取小数宽向上取整：整数 horizontalAdvance 在分数缩放下会舍入偏小，paintEvent 的 elidedText 因此省略末字
        return {qCeil(QFontMetricsF(font()).horizontalAdvance(text())) + 12 + kTrackW, qMax(kTrackH, fm.height() + 4)};
    }
    QSize minimumSizeHint() const override { return {kTrackW + 12, sizeHint().height()}; } // 窄行时文字省略，不撑出横向滚动条

protected:
    bool hitButton(const QPoint &) const override { return true; }
    // QSignalBlocker 下 setChecked 不发 toggled：直接就位（动画路径仍走 toggled）
    void checkStateSet() override {
        QCheckBox::checkStateSet();
        if (!signalsBlocked()) return;
        m_anim.stop();
        m_pos = isChecked();
        update();
    }

    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (!isEnabled()) p.setOpacity(0.4);
        const QPalette &pal = palette();
        p.setPen(pal.color(QPalette::WindowText));
        const int textW = width() - kTrackW - 12;
        p.drawText(QRect(0, 0, textW, height()), Qt::AlignLeft | Qt::AlignVCenter, fontMetrics().elidedText(text(), Qt::ElideRight, textW));
        const QRectF track(width() - kTrackW, (height() - kTrackH) / 2.0, kTrackW, kTrackH);
        p.setPen(Qt::NoPen);
        // 关：Button 槽 + Mid 1px 圈；开：Accent。二者按 m_pos 线性混合
        const QColor accent = pal.color(QPalette::Accent);
        const auto mix = [&](const QColor &off) {
            return QColor(off.red() + qRound((accent.red() - off.red()) * m_pos),
                          off.green() + qRound((accent.green() - off.green()) * m_pos),
                          off.blue() + qRound((accent.blue() - off.blue()) * m_pos));
        };
        p.setBrush(mix(pal.color(QPalette::Mid)));
        p.drawRoundedRect(track, kTrackH / 2.0, kTrackH / 2.0);
        p.setBrush(mix(pal.color(QPalette::Button)));
        // 全开时内外同为 Accent，只画外层，免得禁用态 0.4 透明叠深
        if (m_pos < 1) p.drawRoundedRect(track.adjusted(1, 1, -1, -1), kTrackH / 2.0 - 1, kTrackH / 2.0 - 1);
        const qreal x = track.left() + 2 + m_pos * (kTrackW - 4 - kKnob);
        p.setBrush(Qt::white);
        p.drawEllipse(QRectF(x, track.top() + (kTrackH - kKnob) / 2.0, kKnob, kKnob));
    }

private:
    void init() {
        setProperty("agtSwitch", true);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed); // 默认 Minimum 会把 sizeHint 当最小宽
        m_anim.setEasingCurve(QEasingCurve::OutCubic);
        connect(&m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) { m_pos = v.toReal(); update(); });
        connect(this, &QCheckBox::toggled, this, [this](bool on) {
            m_anim.stop();
            const int ms = isVisible() ? Theme::motionMs(200) : 0; // 显示前设置直接就位
            if (!ms) { m_pos = on; update(); return; }
            m_anim.setDuration(ms);
            m_anim.setStartValue(m_pos);
            m_anim.setEndValue(qreal(on));
            m_anim.start();
        });
    }
    static constexpr int kTrackW = 38, kTrackH = 22, kKnob = 18;
    QVariantAnimation m_anim;
    qreal m_pos = 0; // 0 = 关，1 = 开
};
