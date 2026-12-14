// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

namespace agt::session {

struct PendingMountEntry {
    QString kind;
    QString gameDir;
    QString modDir;
    QString backupPath;
    QString scriptPath;
    qint64 pid = 0;
    qint64 createdUtcMs = 0;
    QJsonObject extra;
};

// Cross-process atomic registry of active temporary bridge mounts & patched files,
// persisted under <runtimeDir>/pending_mounts.json using ScopedFileLock + SafeFs::writeAtomic.
class PendingMountRegistry {
public:
    explicit PendingMountRegistry(QString storePath = defaultStorePath());

    bool record(const PendingMountEntry &entry, QString *err = nullptr);
    bool removeByKey(const QString &kind, const QString &gameDir, QString *err = nullptr);
    QList<PendingMountEntry> entries() const;
    QList<PendingMountEntry> entriesForKind(const QString &kind) const;
    void migrateLegacyFiles(const QString &runtimeDir);

    const QString &storePath() const noexcept { return m_storePath; }
    static QString defaultStorePath();
    static QString normalizeGameDirKey(const QString &gameDir);

private:
    QString m_storePath;
};

} // namespace agt::session
