// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>
#include <QWidget>

class QComboBox;
class QEvent;
class QPushButton;

namespace agt::uikit {

// Editable file-path combo row with trailing Choose / Open / Edit plain action buttons.
// Preserves cursor-position-0 after programmatic text changes or history selection so
// drive letter & leading path segments remain visible.
class PathPickerRow final : public QWidget
{
    Q_OBJECT

public:
    struct Options {
        bool showOpenButton = true;
        bool showEditButton = true;
        bool leading = true;
    };

    explicit PathPickerRow(QWidget *parent = nullptr);
    explicit PathPickerRow(const Options &opts, QWidget *parent = nullptr);

    [[nodiscard]] QComboBox *combo() const { return m_combo; }
    [[nodiscard]] QPushButton *chooseButton() const { return m_chooseBtn; }
    [[nodiscard]] QPushButton *openButton() const { return m_openBtn; }
    [[nodiscard]] QPushButton *editButton() const { return m_editBtn; }

    void setPath(const QString &path);
    [[nodiscard]] QString path() const;
    void rememberPath(const QString &path, int maxItems = 10);
    void resetCursorToStart();

    [[nodiscard]] int language() const { return m_lang; }
    void applyLanguage(int lang);

signals:
    void chooseClicked();
    void openClicked();
    void editClicked();

protected:
    void changeEvent(QEvent *event) override;

private:
    int m_lang = -1;
    QComboBox *m_combo = nullptr;
    QPushButton *m_chooseBtn = nullptr;
    QPushButton *m_openBtn = nullptr;
    QPushButton *m_editBtn = nullptr;
};

} // namespace agt::uikit
