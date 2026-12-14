// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QStyledItemDelegate>

namespace agt::uikit {

// Right-aligned trailing-column delegate for embedded card tables:
// extends paint rect right edge by PM_FocusFrameHMargin + 1 so right-aligned
// text ink aligns flush with the card inner right edge while clipping cleanly.
class TrailingEdgeDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
};

} // namespace agt::uikit
