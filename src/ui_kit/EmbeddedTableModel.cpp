// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "ui_kit/EmbeddedTableModel.h"

#include "ui_kit/I18nManager.h"
#include "ui_kit/TrailingEdgeDelegate.h"

#include <QAbstractItemView>
#include <QHeaderView>
#include <QTableView>

namespace agt::uikit {

EmbeddedTableModelBase::EmbeddedTableModelBase(QVector<TableColumnSpec> columns,
                                               int language,
                                               QObject *parent)
    : QAbstractTableModel(parent)
    , m_columns(std::move(columns))
    , m_lang(language == 0 ? 0 : 1)
{
}

int EmbeddedTableModelBase::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_columns.size());
}

QVariant EmbeddedTableModelBase::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || section < 0 || section >= m_columns.size()) {
        return {};
    }
    if (role == Qt::DisplayRole) {
        return I18nManager::text(m_lang, m_columns[section].zh, m_columns[section].en);
    }
    if (role == Qt::TextAlignmentRole) {
        return int(m_columns[section].alignment);
    }
    return {};
}

void EmbeddedTableModelBase::setLanguage(int language)
{
    const int normalized = (language == 0) ? 0 : 1;
    if (m_lang == normalized) {
        return;
    }
    m_lang = normalized;
    if (!m_columns.isEmpty()) {
        emit headerDataChanged(Qt::Horizontal, 0, int(m_columns.size()) - 1);
    }
    onLanguageChanged();
}

void EmbeddedTableModelBase::onLanguageChanged()
{
    const int rows = rowCount();
    const int cols = columnCount();
    if (rows > 0 && cols > 0) {
        emit dataChanged(index(0, 0), index(rows - 1, cols - 1), {Qt::DisplayRole});
    }
}

void configureEmbeddedTableView(QTableView *view,
                                QAbstractItemModel *model,
                                const QString &objectName,
                                int trailingAlignedColumn,
                                int minHeight)
{
    if (!view) return;
    view->setObjectName(objectName);
    view->setProperty("embeddedTable", true);
    if (model) {
        view->setModel(model);
    }
    view->setShowGrid(false);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->verticalHeader()->hide();
    view->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    if (minHeight > 0) {
        view->setMinimumHeight(minHeight);
    }
    if (trailingAlignedColumn >= 0) {
        view->setItemDelegateForColumn(trailingAlignedColumn, new TrailingEdgeDelegate(view));
    }
}

} // namespace agt::uikit
