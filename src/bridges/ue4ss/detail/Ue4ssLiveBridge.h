#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include <QByteArray>
#include <QString>
#include <QtGlobal>

struct Ue4ssMountSession {
    QString gameDir;
    QString modsDir;
    QString modDir;
    QString configPath;
    QString ipcDir;
    QString modsTxtPath;
    QString modsTxtBackupPath;
    bool modsTxtExisted = false;
    QString sessionId;
    QString translationToken;
    quint16 serverPort = 0;

    bool isMounted() const { return !gameDir.isEmpty() && !modDir.isEmpty(); }
};

class Ue4ssLiveBridge {
public:
    static QString defaultCleanupRegistryPath();
    static QString loadTranslateLuaScript();

    // Detects existing UE4SS installation without modifying anything.
    // Returns path to the active Mods/ (or ue4ss/Mods/) directory, or empty string if absent.
    static QString findExistingUe4ssModsDir(const QString &gameDir);
    static bool hasExistingUe4ss(const QString &gameDir);
    static bool detectExistingUe4ss(const QString &gameDir) { return hasExistingUe4ss(gameDir); }

    // Preserves UTF-8 BOM, CRLF/LF line endings, comments, and all existing user mods.
    // Idempotently inserts "AnonGameToolsTranslate : 1" (before Keybinds if present).
    static QByteArray patchModsTxtBytes(const QByteArray &originalBytes);

    static bool mountSession(const QString &gameDir,
                             quint16 serverPort,
                             const QString &sessionId,
                             const QString &translationToken,
                             bool initiallyEnabled,
                             bool hasAntiCheat,
                             Ue4ssMountSession &outSession,
                             QString *errorOut = nullptr,
                             const QString &cleanupRegistryOverride = {});

    static bool updateRuntimeEnabled(const Ue4ssMountSession &session,
                                     bool enabled,
                                     QString *errorOut = nullptr);

    static bool unmountSession(const Ue4ssMountSession &session,
                               QString *errorOut = nullptr,
                               const QString &cleanupRegistryOverride = {});

    static int sweepPendingCleanups(const QString &cleanupRegistryOverride = {});
};
