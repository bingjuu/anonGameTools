#pragma once
// 卡片分组（容器规则 R1）：卡外灰色小标题 + 一张圆角卡片，卡内各行之间 1px rowSeparator
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QList>
#include <QVBoxLayout>
#include <QWidget>

namespace cards {

// 设置行：左标签（可空）、右控件，最小高 44；label 为空时控件独占整行
inline QWidget *makeRow(QWidget *label, QWidget *control)
{
    auto *row = new QWidget;
    row->setMinimumHeight(44); // 36 控件 + 上下各 4；显式最小值低于 sizeHint 时滚动区按最小值排版，换行标签出现后行高会跳
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 4, 0, 4);
    layout->setSpacing(12);
    if (label) {
        if (auto *text = qobject_cast<QLabel *>(label)) text->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        // 可扩展控件（输入框等）占满剩余宽度；其余控件靠右，剩余宽度归标签（折行标签有空间时不折行）
        layout->addWidget(label, (control->sizePolicy().horizontalPolicy() & QSizePolicy::ExpandFlag) ? 0 : 1);
    }
    layout->addWidget(control);
    return row;
}

// 卡片内逐行加入，行间插 1px rowSeparator
inline void addRows(QVBoxLayout *card, const QList<QWidget *> &rows)
{
    card->setContentsMargins(16, 0, 16, 0);
    card->setSpacing(0);
    for (QWidget *row : rows) {
        if (card->count()) {
            auto *separator = new QFrame;
            separator->setObjectName("rowSeparator");
            separator->setFixedHeight(1);
            card->addWidget(separator);
        }
        card->addWidget(row);
    }
}

// 小标题（在此创建并写回 title）+ 间距 6 + 卡片（含 rows），整体追加到 page；返回卡片
inline QWidget *addGroup(QVBoxLayout *page, QLabel *&title, const QList<QWidget *> &rows, QWidget *parent)
{
    title = new QLabel(parent);
    title->setObjectName("groupTitle");
    auto *block = new QVBoxLayout; // 标题与卡片间距 6，不受 page 自身间距影响
    block->setSpacing(6);
    block->addWidget(title);
    auto *card = new QWidget(parent);
    card->setAttribute(Qt::WA_StyledBackground, true);
    card->setProperty("card", true);
    addRows(new QVBoxLayout(card), rows);
    block->addWidget(card);
    page->addLayout(block);
    return card;
}

} // namespace cards
