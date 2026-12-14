// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "ui_kit/DialogKit.h"

#include "ui_kit/I18nManager.h"
#include "ui_kit/PageScaffold.h"

#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QStyle>

namespace agt::uikit {

void configureDialog(QDialog *dialog,
                     const QString &objectName,
                     const QSize &initialSize,
                     int minimumWidth)
{
    if (!dialog) return;
    if (!objectName.isEmpty()) {
        dialog->setObjectName(objectName);
    }
    applyStyledBackground(dialog);
    if (minimumWidth > 0) {
        dialog->setMinimumWidth(minimumWidth);
    }
    if (initialSize.isValid()) {
        dialog->resize(initialSize);
    }
}

QLabel *createDialogTitle(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("dialogTitle"));
    return label;
}

QDialogButtonBox *createButtonBox(QDialog *dialog,
                                  QDialogButtonBox::StandardButtons buttons,
                                  QDialogButtonBox::StandardButton primaryButton,
                                  int lang,
                                  const QString &primaryZh,
                                  const QString &primaryEn)
{
    auto *box = new QDialogButtonBox(buttons, dialog);
    if (QPushButton *primary = box->button(primaryButton)) {
        primary->setProperty("variant", QStringLiteral("primary"));
        primary->style()->unpolish(primary);
        primary->style()->polish(primary);
    }
    retranslateButtonBox(box, lang, primaryButton, primaryZh, primaryEn);
    if (dialog) {
        QObject::connect(box, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        QObject::connect(box, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    }
    return box;
}

void retranslateButtonBox(QDialogButtonBox *box,
                          int lang,
                          QDialogButtonBox::StandardButton primaryButton,
                          const QString &primaryZh,
                          const QString &primaryEn)
{
    if (!box) return;
    if (QPushButton *ok = box->button(QDialogButtonBox::Ok)) {
        if (primaryButton == QDialogButtonBox::Ok && (!primaryZh.isEmpty() || !primaryEn.isEmpty())) {
            ok->setText(I18nManager::text(lang, primaryZh, primaryEn));
        } else {
            ok->setText(I18nManager::text(lang, "确定", "OK"));
        }
    }
    if (QPushButton *save = box->button(QDialogButtonBox::Save)) {
        if (primaryButton == QDialogButtonBox::Save && (!primaryZh.isEmpty() || !primaryEn.isEmpty())) {
            save->setText(I18nManager::text(lang, primaryZh, primaryEn));
        } else {
            save->setText(I18nManager::text(lang, "保存", "Save"));
        }
    }
    if (QPushButton *cancel = box->button(QDialogButtonBox::Cancel)) {
        cancel->setText(I18nManager::text(lang, "取消", "Cancel"));
    }
    if (QPushButton *close = box->button(QDialogButtonBox::Close)) {
        close->setText(I18nManager::text(lang, "关闭", "Close"));
    }
}

} // namespace agt::uikit
