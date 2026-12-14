// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "foundation/BilingualText.h"

#include <QObject>
#include <QString>

namespace agt::uikit {

// Centralized UI language controller (0 = English, 1 = Simplified Chinese).
// Broadcasts QEvent::LanguageChange to all live widgets and emits languageChanged(int).
class I18nManager final : public QObject
{
    Q_OBJECT

public:
    static I18nManager &instance();

    [[nodiscard]] int language() const { return m_language; }
    [[nodiscard]] bool isChinese() const { return m_language == 1; }
    [[nodiscard]] bool isBroadcasting() const { return m_broadcasting; }

    // Updates active language, emits languageChanged if changed, and broadcasts QEvent::LanguageChange.
    void setLanguage(int lang);
    // Syncs stored language without emitting/broadcasting (used during initial startup before applyLanguage).
    void syncLanguageQuiet(int lang);

    static QString text(const char *zh, const char *en);
    static QString text(int lang, const char *zh, const char *en);
    static QString text(const QString &zh, const QString &en);
    static QString text(int lang, const QString &zh, const QString &en);

signals:
    void languageChanged(int lang);

private:
    explicit I18nManager(QObject *parent = nullptr);
    void broadcastLanguageChange();

    int m_language = 1;
    bool m_broadcasting = false;
};

} // namespace agt::uikit
