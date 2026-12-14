// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "ui_kit/ThemeTokens.h"

#include <QAbstractTableModel>
#include <QString>
#include <QVector>

class QAbstractItemModel;
class QTableView;

namespace agt::uikit {

struct TableColumnSpec {
    const char *zh = "";
    const char *en = "";
    Qt::Alignment alignment = Qt::AlignLeft | Qt::AlignVCenter;
};

// Reusable QAbstractTableModel base handling bilingual column headers and column text alignment.
class EmbeddedTableModelBase : public QAbstractTableModel
{
    Q_OBJECT

public:
    explicit EmbeddedTableModelBase(QVector<TableColumnSpec> columns,
                                    int language = 1,
                                    QObject *parent = nullptr);

    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

    void setLanguage(int language);
    [[nodiscard]] int language() const { return m_lang; }

protected:
    virtual void onLanguageChanged();

    QVector<TableColumnSpec> m_columns;
    int m_lang = 1;
};

// Configures a card-embedded QTableView with unified [embeddedTable="true"] styling,
// borderless flat headers, single-row selection, no grid, and optional right-edge delegate.
void configureEmbeddedTableView(QTableView *view,
                                QAbstractItemModel *model,
                                const QString &objectName,
                                int trailingAlignedColumn = -1,
                                int minHeight = ThemeMetrics::kEmbeddedTableMinHeight);

} // namespace agt::uikit
