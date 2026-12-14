#pragma once
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include "ui_kit/Theme.h"

class CollapsibleSection final : public QWidget
{
public:
    CollapsibleSection(const QString &name, const QString &title, QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setObjectName(name);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(4);
        m_toggle = new QToolButton(this);
        m_toggle->setObjectName(name + "Toggle");
        m_toggle->setProperty("sectionHeader", true);
        setTitle(title);
        m_toggle->setCheckable(true);
        m_toggle->setArrowType(Qt::RightArrow);
        m_toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        m_toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_content = new QWidget(this);
        m_content->setObjectName(name + "Content");
        // 标题在卡片之外，内容本身就是卡片（行由调用方放进内容的 QVBoxLayout）
        m_content->setAttribute(Qt::WA_StyledBackground, true);
        m_content->setProperty("card", true);
        m_content->hide();
        layout->addWidget(m_toggle);
        layout->addWidget(m_content);
        // 展开/收起：maximumHeight 动画（OutCubic），结束后复位为不限高
        m_anim.setEasingCurve(QEasingCurve::OutCubic);
        connect(&m_anim, &QVariantAnimation::valueChanged, m_content, [this](const QVariant &v) { m_content->setMaximumHeight(v.toInt()); });
        connect(&m_anim, &QVariantAnimation::finished, m_content, [this] {
            if (!m_toggle->isChecked()) m_content->hide();
            m_content->setMaximumHeight(QWIDGETSIZE_MAX);
        });
        connect(m_toggle, &QToolButton::toggled, this, [this](bool expanded) {
            m_toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
            const int from = m_anim.state() == QAbstractAnimation::Running ? m_anim.currentValue().toInt() : expanded ? 0 : m_content->height();
            m_anim.stop();
            m_content->setMaximumHeight(from);
            m_content->show();
            m_anim.setDuration(isVisible() ? Theme::motionMs(250) : 0); // 未显示时（如构建时展开）直接到位，同 SwitchCheckBox
            m_anim.setStartValue(from);
            m_anim.setEndValue(expanded ? m_content->sizeHint().height() : 0);
            m_anim.start();
        });
    }
    QWidget *content() const { return m_content; }
    QToolButton *toggle() const { return m_toggle; }
    void setTitle(const QString &title) { m_toggle->setText(QString(title).replace('&', "&&")); } // QToolButton 把单个 & 当助记符吞掉
private:
    QToolButton *m_toggle = nullptr;
    QWidget *m_content = nullptr;
    QVariantAnimation m_anim;
};
