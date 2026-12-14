// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QDialogButtonBox>
#include <QSize>
#include <QString>

class QDialog;
class QLabel;
class QWidget;

namespace agt::uikit {

// Configures a standardized Fusion dialog shell (WA_StyledBackground, objectName, initial/min size).
void configureDialog(QDialog *dialog,
                     const QString &objectName = QString(),
                     const QSize &initialSize = QSize(),
                     int minimumWidth = 0);

// Creates a styled dialog title label (#dialogTitle).
QLabel *createDialogTitle(const QString &text, QWidget *parent);

// Creates a standard QDialogButtonBox with primary styling, bilingual captions, and accept/reject wiring.
QDialogButtonBox *createButtonBox(QDialog *dialog,
                                  QDialogButtonBox::StandardButtons buttons,
                                  QDialogButtonBox::StandardButton primaryButton,
                                  int lang,
                                  const QString &primaryZh = QString(),
                                  const QString &primaryEn = QString());

// Retranslates an existing QDialogButtonBox cleanly on QEvent::LanguageChange.
void retranslateButtonBox(QDialogButtonBox *box,
                          int lang,
                          QDialogButtonBox::StandardButton primaryButton = QDialogButtonBox::Ok,
                          const QString &primaryZh = QString(),
                          const QString &primaryEn = QString());

} // namespace agt::uikit
