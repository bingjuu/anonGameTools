// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/PendingMountRegistry.h"

#include <QFuture>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>

namespace agt::session {

struct SweepConfig {
    QString runtimeDir;
    QString tempDir;
    QString vendorDir;
    QString modelsDir;
    QString backupsRoot;
    QString appLocalDataDir;
    QStringList junctionRoots;
    qint64 maxAgeMs = 24LL * 60 * 60 * 1000;
    bool includeJunctions = true;
};

struct SweepReport {
    int junctionsRemoved = 0;
    int mountsRecovered = 0;
    int staleRuntimeRemoved = 0;
    int tempUpdateRemoved = 0;
    int llamaStagingRemoved = 0;
    int browserCacheDirsPruned = 0;
    qint64 browserCacheBytesFreed = 0;
    int lockedSkipped = 0;

    int totalCleanedCount() const noexcept
    {
        return junctionsRemoved + mountsRecovered + staleRuntimeRemoved
             + tempUpdateRemoved + llamaStagingRemoved + browserCacheDirsPruned;
    }
};

struct OrphanScanOptions {
    bool skipPartialFiles = false;
    QSet<QString> activePartialPaths;
};

struct OrphanArtifactStats {
    int partialGgufCount = 0;
    qint64 partialGgufBytes = 0;
    int deadBackupDirs = 0;
    qint64 deadBackupBytes = 0;
    QStringList partialFiles;
    QStringList deadBackupPaths;

    int totalItems() const noexcept { return partialGgufCount + deadBackupDirs; }
    qint64 totalBytes() const noexcept { return partialGgufBytes + deadBackupBytes; }
};

class StartupSweeper {
public:
    static SweepConfig defaultConfig();

    static QFuture<SweepReport> runAsync(
        const SweepConfig &cfg,
        const std::function<void(const PendingMountEntry &)> &customMountCleaner = {});

    static SweepReport runSyncForTest(
        const SweepConfig &cfg,
        const std::function<void(const PendingMountEntry &)> &customMountCleaner = {});

    static bool sweepStagedImageArtifacts(const QString &gameDir,
                                          QString *err = nullptr,
                                          const QString &progressDirOverride = {});

    static OrphanArtifactStats scanOrphanArtifacts(const QString &modelsDir,
                                                   const QString &backupsRoot,
                                                   const OrphanScanOptions &options = {});

    static qint64 cleanOrphanArtifacts(const OrphanArtifactStats &stats,
                                       int *removedCount = nullptr,
                                       int *lockedSkipped = nullptr);
};

} // namespace agt::session
