// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "ui_kit/PageScaffold.h"

#include <QFrame>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWidget>

namespace agt::uikit {

void applyStyledBackground(QWidget *widget)
{
    if (widget) {
        widget->setAttribute(Qt::WA_StyledBackground, true);
    }
}

ScrollPage createScrollPage(QWidget *parent,
                            const QString &scrollObjectName,
                            const QString &contentObjectName,
                            Qt::ScrollBarPolicy vPolicy,
                            int spacing,
                            const QMargins &margins)
{
    ScrollPage page;
    page.scroll = new QScrollArea(parent);
    if (!scrollObjectName.isEmpty()) {
        page.scroll->setObjectName(scrollObjectName);
    }
    page.scroll->setWidgetResizable(true);
    page.scroll->setFrameShape(QFrame::NoFrame);
    page.scroll->setVerticalScrollBarPolicy(vPolicy);

    page.content = new QWidget(page.scroll);
    if (!contentObjectName.isEmpty()) {
        page.content->setObjectName(contentObjectName);
    }
    applyStyledBackground(page.content);

    page.layout = new QVBoxLayout(page.content);
    page.layout->setContentsMargins(margins);
    page.layout->setSpacing(spacing);
    page.scroll->setWidget(page.content);
    return page;
}

QWidget *createSurfacePage(QWidget *parent,
                           const QString &objectName,
                           QVBoxLayout **outLayout,
                           int margin)
{
    auto *page = new QWidget(parent);
    if (!objectName.isEmpty()) {
        page->setObjectName(objectName);
    }
    applyStyledBackground(page);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(margin, margin, margin, margin);
    if (outLayout) {
        *outLayout = layout;
    }
    return page;
}

QFrame *addSectionDivider(QVBoxLayout *layout, QWidget *parent)
{
    auto *line = new QFrame(parent);
    line->setObjectName(QStringLiteral("rowSeparator"));
    line->setFixedHeight(1);
    if (layout) {
        layout->addWidget(line);
    }
    return line;
}

} // namespace agt::uikit
