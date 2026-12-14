// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "ui_kit/PathPickerRow.h"

#include "ui_kit/I18nManager.h"

#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QTimer>

namespace agt::uikit {

PathPickerRow::PathPickerRow(QWidget *parent)
    : PathPickerRow(Options{}, parent)
{
}

PathPickerRow::PathPickerRow(const Options &opts, QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    m_combo = new QComboBox(this);
    m_combo->setEditable(true);
    m_combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_combo->setMinimumWidth(100);
    if (opts.leading) {
        m_combo->setProperty("leading", true);
    }
    layout->addWidget(m_combo, 1);

    auto makePlain = [this](QPushButton *&btn) {
        btn = new QPushButton(this);
        btn->setProperty("variant", QStringLiteral("plain"));
        return btn;
    };

    makePlain(m_chooseBtn);
    layout->addWidget(m_chooseBtn);
    connect(m_chooseBtn, &QPushButton::clicked, this, &PathPickerRow::chooseClicked);

    QPushButton *trailing = m_chooseBtn;
    if (opts.showOpenButton) {
        makePlain(m_openBtn);
        layout->addWidget(m_openBtn);
        connect(m_openBtn, &QPushButton::clicked, this, &PathPickerRow::openClicked);
        trailing = m_openBtn;
    }
    if (opts.showEditButton) {
        makePlain(m_editBtn);
        m_editBtn->setCursor(Qt::PointingHandCursor);
        layout->addWidget(m_editBtn);
        connect(m_editBtn, &QPushButton::clicked, this, &PathPickerRow::editClicked);
        trailing = m_editBtn;
    }
    if (trailing) {
        trailing->setProperty("flushRight", true);
    }

    // Keep cursor at index 0 after history pick or programmatic text changes (while unfocused).
    connect(m_combo, &QComboBox::currentIndexChanged, this, [this](int) {
        QTimer::singleShot(0, m_combo, [this]() { resetCursorToStart(); });
    });
    if (QLineEdit *edit = m_combo->lineEdit()) {
        connect(edit, &QLineEdit::textChanged, this, [edit](const QString &) {
            if (!edit->hasFocus()) {
                edit->setCursorPosition(0);
            }
        });
    }

    applyLanguage(I18nManager::instance().language());
}

void PathPickerRow::setPath(const QString &path)
{
    if (!m_combo) return;
    m_combo->setCurrentText(path);
    resetCursorToStart();
}

QString PathPickerRow::path() const
{
    return m_combo ? m_combo->currentText() : QString();
}

void PathPickerRow::rememberPath(const QString &path, int maxItems)
{
    if (!m_combo || path.isEmpty()) return;
    if (const int old = m_combo->findText(path); old >= 0) {
        m_combo->removeItem(old);
    }
    m_combo->insertItem(0, path);
    while (m_combo->count() > maxItems) {
        m_combo->removeItem(m_combo->count() - 1);
    }
    m_combo->setCurrentIndex(0);
    resetCursorToStart();
}

void PathPickerRow::resetCursorToStart()
{
    if (m_combo && m_combo->lineEdit()) {
        m_combo->lineEdit()->setCursorPosition(0);
    }
}

void PathPickerRow::applyLanguage(int lang)
{
    m_lang = (lang == 0) ? 0 : 1;
    if (m_combo && m_combo->lineEdit()) {
        m_combo->lineEdit()->setPlaceholderText(I18nManager::text(m_lang, "未选择文件", "No file chosen"));
    }
    if (m_chooseBtn) {
        m_chooseBtn->setText(I18nManager::text(m_lang, "选择…", "Choose…"));
    }
    if (m_openBtn) {
        m_openBtn->setText(I18nManager::text(m_lang, "打开", "Open"));
    }
    if (m_editBtn) {
        m_editBtn->setText(I18nManager::text(m_lang, "编辑", "Edit"));
    }
}

void PathPickerRow::changeEvent(QEvent *event)
{
    if (event && event->type() == QEvent::LanguageChange) {
        const int target = I18nManager::instance().language();
        if (m_lang != target) {
            applyLanguage(target);
        }
    }
    QWidget::changeEvent(event);
}

} // namespace agt::uikit
