// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QJsonArray>
#include <QString>
#include <QStringList>
#include <cstdint>

namespace agt::backup {

struct BackupBatchStats {
    uint64_t filesProcessed = 0;
    uint64_t sha256Calls = 0;
    uint64_t statCacheHits = 0;
    uint64_t manifestWrites = 0;
};

// Sets error/log message language (1 = Chinese, other = English).
void setLanguage(int language);

// Backup store directory for a game: <backupsRoot>/<exeName>-<12-hex-hash>.
QString backupDir(const QString &gameDir);

// Registers paths before mutating/deleting/creating files inside gameDir into the active restore point.
bool backupPaths(const QString &gameDir, const QStringList &paths, QString *err);
bool backupBatch(const QString &gameDir, const QStringList &paths, QString *err, BackupBatchStats *statsOut = nullptr);

// Finalizes the active restore point (prunes unchanged entries, labels it, and collects unreferenced blobs).
void finishRestorePoint(const QString &gameDir, const QString &chinese, const QString &english);

// Lists restore points oldest -> newest (corrupt manifest returns empty array and localized *err).
QJsonArray restorePoints(const QString &gameDir, QString *err = nullptr);

// Rolls back restore points from newest down to point (0 = pre-injection), restoring originals atomically.
bool restoreBackup(const QString &gameDir, QString *err, bool *earlier = nullptr, int point = 0);

// Counts non-tool files added inside directories newly created at or after restore point `point`.
int filesAddedSinceInjection(const QString &gameDir, int point = 0);

} // namespace agt::backup
