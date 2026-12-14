// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "ui_kit/I18nManager.h"

#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QList>
#include <QPointer>
#include <QWidget>

namespace agt::uikit {

I18nManager::I18nManager(QObject *parent)
    : QObject(parent)
{
}

I18nManager &I18nManager::instance()
{
    static I18nManager mgr;
    return mgr;
}

void I18nManager::syncLanguageQuiet(int lang)
{
    m_language = (lang == 0) ? 0 : 1;
}

void I18nManager::setLanguage(int lang)
{
    const int normalized = (lang == 0) ? 0 : 1;
    if (m_language == normalized) {
        return;
    }
    m_language = normalized;
    emit languageChanged(m_language);
    broadcastLanguageChange();
}

void I18nManager::broadcastLanguageChange()
{
    if (m_broadcasting || !QCoreApplication::instance()) {
        return;
    }
    m_broadcasting = true;

    // Collect top-level widgets and their widget descendants into QPointer guards
    // so widgets destroyed mid-dispatch are safely skipped.
    QList<QPointer<QWidget>> targets;
    const QWidgetList allWidgets = QApplication::allWidgets();
    targets.reserve(allWidgets.size());
    for (QWidget *w : allWidgets) {
        if (w) targets.append(w);
    }

    QEvent event(QEvent::LanguageChange);
    for (const QPointer<QWidget> &w : std::as_const(targets)) {
        if (w) {
            QCoreApplication::sendEvent(w.data(), &event);
        }
    }

    m_broadcasting = false;
}

QString I18nManager::text(const char *zh, const char *en)
{
    return agt::bilingual(instance().language(), zh, en);
}

QString I18nManager::text(int lang, const char *zh, const char *en)
{
    return agt::bilingual(lang, zh, en);
}

QString I18nManager::text(const QString &zh, const QString &en)
{
    return instance().language() == 0 ? en : zh;
}

QString I18nManager::text(int lang, const QString &zh, const QString &en)
{
    return lang == 0 ? en : zh;
}

} // namespace agt::uikit
