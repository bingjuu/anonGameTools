#pragma once

#include "ui_kit/EmbeddedTableModel.h"
#include "ui_kit/I18nManager.h"

#include <QString>
#include <QVector>

namespace cheatcenter_detail {

inline constexpr int kSpeedPresets[] = {25, 50, 100, 200, 400}; // 倍率 ×0.01

// 翻译行状态只用短词 [中文, English]，下标即 CheatCenterWindow::TranslationWord
inline constexpr const char *kTranslationWords[][2] = {
    {"未连接", "Not connected"},
    {"确认中…", "Checking…"},
    {"已开启", "On"},
    {"已关闭", "Off"},
    {"状态未知", "Unknown"},
    {"未部署翻译插件", "Not deployed"}
};

struct ObjectMemberRow {
    QString name;
    QString declaredType;
    bool writable = false;
};

class ObjectMembersTableModel final : public agt::uikit::EmbeddedTableModelBase
{
public:
    explicit ObjectMembersTableModel(int language = 1, QObject *parent = nullptr)
        : EmbeddedTableModelBase(
              {{"成员/条目", "Member/entry", Qt::AlignLeft | Qt::AlignVCenter},
               {"声明类型", "Declared type", Qt::AlignLeft | Qt::AlignVCenter},
               {"可写", "Writable", Qt::AlignRight | Qt::AlignVCenter}},
              language,
              parent)
    {
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : int(m_rows.size());
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) return {};
        const auto &row = m_rows[index.row()];
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return row.name;
            case 1: return row.declaredType;
            case 2: return row.writable ? agt::uikit::I18nManager::text(language(), "是", "yes")
                                        : agt::uikit::I18nManager::text(language(), "否", "no");
            default: return {};
            }
        }
        if (role == Qt::TextAlignmentRole && index.column() == 2) {
            return int(Qt::AlignRight | Qt::AlignVCenter);
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) return false;
        if (index.column() == 0 && (role == Qt::DisplayRole || role == Qt::EditRole)) {
            m_rows[index.row()].name = value.toString();
            emit dataChanged(index, index, {Qt::DisplayRole});
            return true;
        }
        return false;
    }

    void setRows(QVector<ObjectMemberRow> rows)
    {
        beginResetModel();
        m_rows = std::move(rows);
        endResetModel();
    }

    void clear()
    {
        if (m_rows.isEmpty()) return;
        beginResetModel();
        m_rows.clear();
        endResetModel();
    }

    [[nodiscard]] QString nameAt(int row) const
    {
        return (row >= 0 && row < m_rows.size()) ? m_rows[row].name : QString();
    }

private:
    QVector<ObjectMemberRow> m_rows;
};

} // namespace cheatcenter_detail
