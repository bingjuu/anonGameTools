// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "ui_kit/TrailingEdgeDelegate.h"

#include <QApplication>
#include <QStyle>

namespace agt::uikit {

void TrailingEdgeDelegate::paint(QPainter *painter,
                                 const QStyleOptionViewItem &option,
                                 const QModelIndex &index) const
{
    QStyleOptionViewItem wider(option);
    const QStyle *style = option.widget ? option.widget->style() : QApplication::style();
    const int margin = style ? (style->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, option.widget) + 1) : 3;
    wider.rect.setRight(option.rect.right() + margin);
    QStyledItemDelegate::paint(painter, wider, index);
}

} // namespace agt::uikit
