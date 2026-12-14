// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "ui_kit/ThemeTokens.h"

#include <QMargins>
#include <QString>
#include <Qt>

class QFrame;
class QScrollArea;
class QVBoxLayout;
class QWidget;

namespace agt::uikit {

struct ScrollPage {
    QScrollArea *scroll = nullptr;
    QWidget *content = nullptr;
    QVBoxLayout *layout = nullptr;
};

// Guarantees WA_StyledBackground = true so QSS background rules apply cleanly to custom widgets.
void applyStyledBackground(QWidget *widget);

// Creates a frameless resizable QScrollArea + styled content widget with consistent margins.
ScrollPage createScrollPage(QWidget *parent,
                            const QString &scrollObjectName,
                            const QString &contentObjectName = QString(),
                            Qt::ScrollBarPolicy vPolicy = Qt::ScrollBarAlwaysOn,
                            int spacing = ThemeMetrics::kRowSpacing,
                            const QMargins &margins = QMargins(ThemeMetrics::kPageMargin,
                                                               ThemeMetrics::kPageMargin,
                                                               ThemeMetrics::kScrollRightMargin,
                                                               ThemeMetrics::kPageMargin));

// Creates a styled top-level surface page (e.g. Log tab) with WA_StyledBackground = true.
QWidget *createSurfacePage(QWidget *parent,
                           const QString &objectName,
                           QVBoxLayout **outLayout = nullptr,
                           int margin = ThemeMetrics::kPageMargin);

// Adds a full-bleed 1px R3 divider (#rowSeparator) between top-level sections.
QFrame *addSectionDivider(QVBoxLayout *layout, QWidget *parent);

} // namespace agt::uikit
