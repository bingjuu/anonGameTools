// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "session/StartupSweeper.h"

#include "bridge_spi/BridgeRegistry.h"
#include "foundation/AppPaths.h"
#include "foundation/ProcessSupervisor.h"
#include "foundation/SafeFs.h"
#include "image_translate/ImageBatchTranslator.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QtConcurrent/QtConcurrent>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace agt::session {

namespace {

bool isReparsePointPath(const QString &path)
{
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    const DWORD attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    const QFileInfo fi(path);
    return fi.isSymLink() || fi.isJunction();
#endif
}

bool isFileInUseWin32(const QString &path)
{
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()),
                           DELETE,
                           0,
                           nullptr,
                           OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return false;
    }
    const DWORD err = GetLastError();
    return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION;
#else
    Q_UNUSED(path);
    return false;
#endif
}

bool isPathVolumeMounted(const QString &dirPath)
{
#ifdef Q_OS_WIN
    QString normalized = QDir::toNativeSeparators(dirPath.trimmed());
    if (normalized.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive)) {
        normalized = QStringLiteral("\\\\") + normalized.mid(8);
    } else if (normalized.startsWith(QStringLiteral("\\\\?\\"))) {
        normalized = normalized.mid(4);
    }
    if (normalized.size() >= 2 && normalized[0].isLetter() && normalized[1] == QLatin1Char(':')) {
        const QString root = normalized.left(2) + QLatin1Char('\\');
        const LPCWSTR wroot = reinterpret_cast<LPCWSTR>(root.utf16());
        const UINT driveType = GetDriveTypeW(wroot);
        if (driveType == DRIVE_UNKNOWN || driveType == DRIVE_NO_ROOT_DIR) {
            return false;
        }
        const DWORD attrs = GetFileAttributesW(wroot);
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    if (normalized.startsWith(QStringLiteral("\\\\"))) {
        const int sep1 = normalized.indexOf(QLatin1Char('\\'), 2);
        if (sep1 <= 2) return false;
        const int sep2 = normalized.indexOf(QLatin1Char('\\'), sep1 + 1);
        const QString shareRoot = (sep2 > sep1) ? normalized.left(sep2) : normalized;
        const DWORD attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(shareRoot.utf16()));
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    return false;
#else
    return !dirPath.trimmed().isEmpty();
#endif
}

enum class DeleteStatus {
    Removed,
    Locked,
    Failed
};

DeleteStatus deleteSingleFileWin32(const QString &path, qint64 *bytesFreed = nullptr)
{
    const QFileInfo fi(path);
    const qint64 sz = fi.isFile() ? fi.size() : 0;
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    const LPCWSTR wpath = reinterpret_cast<LPCWSTR>(native.utf16());
    if (DeleteFileW(wpath)) {
        if (bytesFreed) *bytesFreed += sz;
        return DeleteStatus::Removed;
    }
    DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
        return DeleteStatus::Removed;
    }
    if (err == ERROR_ACCESS_DENIED) {
        const DWORD attrs = GetFileAttributesW(wpath);
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
            SetFileAttributesW(wpath, attrs & ~FILE_ATTRIBUTE_READONLY);
            if (DeleteFileW(wpath)) {
                if (bytesFreed) *bytesFreed += sz;
                return DeleteStatus::Removed;
            }
            err = GetLastError();
        }
    }
    if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION || err == ERROR_ACCESS_DENIED) {
        return DeleteStatus::Locked;
    }
    return DeleteStatus::Failed;
#else
    if (!fi.exists()) return DeleteStatus::Removed;
    if (QFile::remove(path)) {
        if (bytesFreed) *bytesFreed += sz;
        return DeleteStatus::Removed;
    }
    return DeleteStatus::Failed;
#endif
}

// Recursively removes a real directory tree without ever following symlinks or junctions.
bool removeDirTreeSafe(const QString &dirPath, int *lockedSkipped, qint64 *bytesFreed = nullptr, bool *removedAny = nullptr)
{
    if (isReparsePointPath(dirPath)) {
        return false;
    }
    const QDir dir(dirPath);
    if (!dir.exists()) return true;

    bool allRemoved = true;
    const QFileInfoList entries = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    for (const QFileInfo &entry : entries) {
        const QString fullPath = entry.absoluteFilePath();
        if (isReparsePointPath(fullPath)) {
            // Never recurse into a nested link/junction; only unlink the link itself if needed
            allRemoved = false;
            continue;
        }
        if (entry.isDir()) {
            if (!removeDirTreeSafe(fullPath, lockedSkipped, bytesFreed, removedAny)) {
                allRemoved = false;
            }
        } else {
            const DeleteStatus st = deleteSingleFileWin32(fullPath, bytesFreed);
            if (st == DeleteStatus::Removed) {
                if (removedAny) *removedAny = true;
            } else {
                if (st == DeleteStatus::Locked && lockedSkipped) ++(*lockedSkipped);
                allRemoved = false;
            }
        }
    }
    if (allRemoved) {
#ifdef Q_OS_WIN
        const QString native = QDir::toNativeSeparators(dirPath);
        if (RemoveDirectoryW(reinterpret_cast<LPCWSTR>(native.utf16()))) {
            if (removedAny) *removedAny = true;
            return true;
        }
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return true;
        if ((err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION || err == ERROR_ACCESS_DENIED) && lockedSkipped) {
            ++(*lockedSkipped);
        }
        return false;
#else
        if (QDir().rmdir(dirPath)) {
            if (removedAny) *removedAny = true;
            return true;
        }
        return false;
#endif
    }
    return false;
}

qint64 dirSizeBytesSafe(const QString &dirPath)
{
    if (isReparsePointPath(dirPath)) return 0;
    const QDir dir(dirPath);
    if (!dir.exists()) return 0;
    qint64 total = 0;
    const QFileInfoList entries = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    for (const QFileInfo &entry : entries) {
        const QString full = entry.absoluteFilePath();
        if (isReparsePointPath(full)) continue;
        if (entry.isDir()) total += dirSizeBytesSafe(full);
        else if (entry.isFile()) total += entry.size();
    }
    return total;
}

qint64 extractPidFromNameOrJson(const QFileInfo &fi)
{
    static const QRegularExpression kPidRe(QStringLiteral(R"((?:_|-)(\d+)(?:\.[A-Za-z0-9]+)?$)"));
    const QRegularExpressionMatch m = kPidRe.match(fi.fileName());
    if (m.hasMatch()) {
        bool ok = false;
        const qint64 pid = m.captured(1).toLongLong(&ok);
        if (ok && pid > 0) return pid;
    }
    if (fi.isFile() && fi.suffix().compare(QStringLiteral("json"), Qt::CaseInsensitive) == 0 && fi.size() <= 262144) {
        QFile f(fi.absoluteFilePath());
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
            if (doc.isObject()) {
                const qint64 pid = doc.object().value(QStringLiteral("pid")).toInteger(0);
                if (pid > 0) return pid;
            }
        }
    }
    return 0;
}

bool isExpired(const QFileInfo &fi, qint64 nowUtcMs, qint64 maxAgeMs)
{
    if (maxAgeMs <= 0) return true;
    const qint64 mtime = fi.lastModified().toUTC().toMSecsSinceEpoch();
    return (nowUtcMs - mtime) > maxAgeMs;
}

void sweepDeadJunctionsInRoot(const QString &linkRoot, SweepReport &report)
{
#ifdef Q_OS_WIN
    if (linkRoot.trimmed().isEmpty()) return;
    if (isReparsePointPath(linkRoot)) return;
    const QDir root(linkRoot);
    if (!root.exists()) return;

    const QString searchPattern = QDir::toNativeSeparators(linkRoot) + QStringLiteral("\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(reinterpret_cast<LPCWSTR>(searchPattern.utf16()), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        const QString name = QString::fromWCharArray(fd.cFileName);
        if (name == QLatin1String(".") || name == QLatin1String("..")) continue;

        const bool isReparseDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0
                               && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        const bool isMountOrSymlink = (fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT)
                                   || (fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK);
        if (!isReparseDir || !isMountOrSymlink) continue;

        const QString fullPath = root.filePath(name);
        const QString nativePath = QDir::toNativeSeparators(fullPath);

        // Open WITHOUT FILE_FLAG_OPEN_REPARSE_POINT so Windows resolves the junction target.
        HANDLE hTarget = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()),
                                     0,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr,
                                     OPEN_EXISTING,
                                     FILE_FLAG_BACKUP_SEMANTICS,
                                     nullptr);
        if (hTarget != INVALID_HANDLE_VALUE) {
            CloseHandle(hTarget);
            continue; // Live junction pointing to an existing directory -> KEEP!
        }

        const DWORD err = GetLastError();
        const bool targetMissing = (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND
                                 || err == ERROR_BAD_NETPATH || err == ERROR_INVALID_NAME);
        if (!targetMissing) {
            if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION || err == ERROR_ACCESS_DENIED) {
                ++report.lockedSkipped;
            }
            continue;
        }

        // Remove ONLY the junction reparse point via RemoveDirectoryW (never recurses into target).
        if (RemoveDirectoryW(reinterpret_cast<LPCWSTR>(nativePath.utf16()))) {
            ++report.junctionsRemoved;
        } else {
            const DWORD rmErr = GetLastError();
            if (rmErr == ERROR_SHARING_VIOLATION || rmErr == ERROR_LOCK_VIOLATION || rmErr == ERROR_ACCESS_DENIED) {
                ++report.lockedSkipped;
            }
        }
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);

    // Try removing the container folder only if completely empty
    RemoveDirectoryW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(linkRoot).utf16()));
#else
    Q_UNUSED(linkRoot);
    Q_UNUSED(report);
#endif
}

void sweepPendingMounts(const SweepConfig &cfg,
                        const std::function<void(const PendingMountEntry &)> &customMountCleaner,
                        SweepReport &report,
                        QSet<QString> &referencedBackupsOut)
{
    if (cfg.runtimeDir.trimmed().isEmpty()) return;

    const QString storePath = QDir(cfg.runtimeDir).filePath(QStringLiteral("pending_mounts.json"));
    PendingMountRegistry reg(storePath);
    reg.migrateLegacyFiles(cfg.runtimeDir);

    if (customMountCleaner) {
        const QList<PendingMountEntry> entries = reg.entries();
        for (const PendingMountEntry &e : entries) {
            customMountCleaner(e);
            ++report.mountsRecovered;
        }
    } else {
        const QString defaultRuntime = PendingMountRegistry::normalizeGameDirKey(agt::paths::runtimeDir());
        const QString cfgRuntime = PendingMountRegistry::normalizeGameDirKey(cfg.runtimeDir);
        if (cfgRuntime == defaultRuntime) {
            const QHash<QString, int> swept = agt::spi::BridgeRegistry::instance().runStartupSweepers();
            for (auto it = swept.cbegin(); it != swept.cend(); ++it) {
                report.mountsRecovered += it.value();
            }
        }

        // Recover any web_pkg entries remaining in this registry (works in sandboxed dirs too)
        const QList<PendingMountEntry> webEntries = reg.entriesForKind(QStringLiteral("web_pkg"));
        for (const PendingMountEntry &e : webEntries) {
            if (agt::proc::isAnyProcessRunningInDir(e.gameDir)) continue;
            if (!e.backupPath.isEmpty() && QFileInfo::exists(e.backupPath)) {
                QFile bak(e.backupPath);
                if (bak.open(QIODevice::ReadOnly)) {
                    const QByteArray orig = bak.readAll();
                    bak.close();
                    const QString pkgPath = QDir(e.gameDir).filePath(QStringLiteral("package.json"));
                    if (agt::fs::writeAtomic(pkgPath, orig, nullptr)) {
                        agt::fs::removeFileIfExists(e.backupPath);
                        reg.removeByKey(e.kind, e.gameDir);
                        ++report.mountsRecovered;
                    }
                }
            } else {
                reg.removeByKey(e.kind, e.gameDir);
            }
        }
    }

    // Collect still-live backup paths so orphan .bak cleanup does not delete active mount backups
    const QList<PendingMountEntry> remaining = reg.entries();
    for (const PendingMountEntry &e : remaining) {
        if (!e.backupPath.isEmpty()) {
            referencedBackupsOut.insert(PendingMountRegistry::normalizeGameDirKey(e.backupPath));
        }
        const QJsonArray patched = e.extra.value(QStringLiteral("patchedFiles")).toArray();
        for (const QJsonValue &v : patched) {
            const QString b = v.toObject().value(QStringLiteral("backup")).toString();
            if (!b.isEmpty()) referencedBackupsOut.insert(PendingMountRegistry::normalizeGameDirKey(b));
        }
    }
}

void sweepStaleRuntime(const SweepConfig &cfg, qint64 nowUtcMs, const QSet<QString> &referencedBackups, SweepReport &report)
{
    if (cfg.runtimeDir.trimmed().isEmpty()) return;
    const QDir rtDir(cfg.runtimeDir);
    if (!rtDir.exists()) return;

    const QFileInfoList entries = rtDir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
    for (const QFileInfo &fi : entries) {
        const QString name = fi.fileName();
        const QString low = name.toLower();
        if (low == QLatin1String("pending_mounts.json")
            || low == QLatin1String("nwjs_probe_cache.json")
            || low.endsWith(QLatin1String(".lock"))) {
            continue;
        }

        const bool isUe4ssIpcDir = fi.isDir() && low.startsWith(QLatin1String("ue4ss_ipc_"));
        const bool isRuntimeJson = fi.isFile() && low.endsWith(QLatin1String(".json"));
        const bool isOrphanBak = fi.isFile()
            && (low.startsWith(QLatin1String("nwjs-pkg-"))
                || low.startsWith(QLatin1String("nwjs-bak-"))
                || low.startsWith(QLatin1String("ue4ss-bak-")))
            && low.endsWith(QLatin1String(".bak"));
        if (!isUe4ssIpcDir && !isRuntimeJson && !isOrphanBak) continue;

        if (isOrphanBak && referencedBackups.contains(PendingMountRegistry::normalizeGameDirKey(fi.absoluteFilePath()))) {
            continue;
        }
        if (!isExpired(fi, nowUtcMs, cfg.maxAgeMs)) continue;

        const qint64 pid = extractPidFromNameOrJson(fi);
        if (pid > 0 && agt::proc::isProcessAliveWin32(pid)) continue;

        if (fi.isDir()) {
            if (removeDirTreeSafe(fi.absoluteFilePath(), &report.lockedSkipped)) {
                ++report.staleRuntimeRemoved;
            }
        } else {
            const DeleteStatus st = deleteSingleFileWin32(fi.absoluteFilePath());
            if (st == DeleteStatus::Removed) ++report.staleRuntimeRemoved;
            else if (st == DeleteStatus::Locked) ++report.lockedSkipped;
        }
    }
}

void sweepTempUpdates(const SweepConfig &cfg, qint64 nowUtcMs, SweepReport &report)
{
    if (cfg.tempDir.trimmed().isEmpty()) return;
    const QDir tmp(cfg.tempDir);
    if (!tmp.exists()) return;

    const QFileInfoList entries = tmp.entryInfoList(
        {QStringLiteral("UnityTools-update-*")},
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
    for (const QFileInfo &fi : entries) {
        if (!isExpired(fi, nowUtcMs, cfg.maxAgeMs)) continue;
        const qint64 pid = extractPidFromNameOrJson(fi);
        if (pid > 0 && agt::proc::isProcessAliveWin32(pid)) continue;

        if (fi.isDir()) {
            if (removeDirTreeSafe(fi.absoluteFilePath(), &report.lockedSkipped)) {
                ++report.tempUpdateRemoved;
            }
        } else {
            const DeleteStatus st = deleteSingleFileWin32(fi.absoluteFilePath());
            if (st == DeleteStatus::Removed) ++report.tempUpdateRemoved;
            else if (st == DeleteStatus::Locked) ++report.lockedSkipped;
        }
    }
}

void sweepLlamaStaging(const SweepConfig &cfg, qint64 nowUtcMs, SweepReport &report)
{
    if (cfg.vendorDir.trimmed().isEmpty()) return;
    const QStringList candidateDirs = {
        QDir(cfg.vendorDir).filePath(QStringLiteral("local-llm")),
        cfg.vendorDir
    };
    QSet<QString> visited;
    for (const QString &dirPath : candidateDirs) {
        const QString norm = PendingMountRegistry::normalizeGameDirKey(dirPath);
        if (visited.contains(norm)) continue;
        visited.insert(norm);

        const QDir d(dirPath);
        if (!d.exists()) continue;
        if (agt::proc::isAnyProcessRunningInDir(dirPath)) continue;

        const QFileInfoList entries = d.entryInfoList(
            {QStringLiteral("llama-server*.staging"),
             QStringLiteral("llama-server*.old"),
             QStringLiteral("llama-server*.zip")},
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
        for (const QFileInfo &fi : entries) {
            if (!isExpired(fi, nowUtcMs, cfg.maxAgeMs)) continue;
            if (fi.isDir()) {
                if (removeDirTreeSafe(fi.absoluteFilePath(), &report.lockedSkipped)) {
                    ++report.llamaStagingRemoved;
                }
            } else {
                const DeleteStatus st = deleteSingleFileWin32(fi.absoluteFilePath());
                if (st == DeleteStatus::Removed) ++report.llamaStagingRemoved;
                else if (st == DeleteStatus::Locked) ++report.lockedSkipped;
            }
        }
    }
}

void sweepBrowserProfileCachesWhitelistOnly(const SweepConfig &cfg, SweepReport &report)
{
    if (cfg.appLocalDataDir.trimmed().isEmpty()) return;
    const QString profilesRootPath = QDir(cfg.appLocalDataDir).filePath(QStringLiteral("web_profiles"));
    if (isReparsePointPath(profilesRootPath)) return;
    const QDir profilesRoot(profilesRootPath);
    if (!profilesRoot.exists()) return;

    // STRICT WHITELIST of regenerable Chromium cache directories ONLY.
    // NEVER touch Local Storage, IndexedDB, Cookies, Preferences, Web Data, Session Storage, etc.
    static const QStringList kAllowedCacheSubdirs = {
        QStringLiteral("Cache"),
        QStringLiteral("Code Cache"),
        QStringLiteral("GPUCache"),
        QStringLiteral("ShaderCache"),
        QStringLiteral("GrShaderCache"),
        QStringLiteral("DawnCache"),
        QStringLiteral("DawnGraphiteCache"),
        QStringLiteral("DawnWebGPUCache"),
        QStringLiteral("Default/Cache"),
        QStringLiteral("Default/Code Cache"),
        QStringLiteral("Default/GPUCache"),
        QStringLiteral("Default/ShaderCache"),
        QStringLiteral("Default/GrShaderCache"),
        QStringLiteral("Default/DawnCache"),
        QStringLiteral("Default/DawnGraphiteCache"),
        QStringLiteral("Default/DawnWebGPUCache"),
    };

    const QFileInfoList profiles = profilesRoot.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &prof : profiles) {
        if (isReparsePointPath(prof.absoluteFilePath())) continue;
        const QDir profDir(prof.absoluteFilePath());
        const bool defaultIsReparse = isReparsePointPath(profDir.filePath(QStringLiteral("Default")));
        for (const QString &relCache : kAllowedCacheSubdirs) {
            if (defaultIsReparse && relCache.startsWith(QLatin1String("Default/"))) continue;
            const QString cachePath = profDir.filePath(relCache);
            const QFileInfo cfi(cachePath);
            if (!cfi.exists() || !cfi.isDir() || isReparsePointPath(cachePath)) continue;

            bool removedAny = false;
            qint64 freed = 0;
            removeDirTreeSafe(cachePath, &report.lockedSkipped, &freed, &removedAny);
            if (removedAny || freed > 0) {
                ++report.browserCacheDirsPruned;
                report.browserCacheBytesFreed += freed;
            }
        }
    }
}

SweepReport executeSweep(const SweepConfig &cfg,
                         const std::function<void(const PendingMountEntry &)> &customMountCleaner)
{
    SweepReport report;
    const qint64 nowUtcMs = QDateTime::currentMSecsSinceEpoch();

    if (cfg.includeJunctions) {
        QStringList roots = cfg.junctionRoots;
        if (!cfg.tempDir.trimmed().isEmpty()) {
            const QString tempLinks = QDir(cfg.tempDir).filePath(QStringLiteral("anonGameTools_links"));
            if (!roots.contains(tempLinks, Qt::CaseInsensitive)) {
                roots.append(tempLinks);
            }
        }
        QSet<QString> seenRoots;
        for (const QString &r : roots) {
            const QString key = PendingMountRegistry::normalizeGameDirKey(r);
            if (key.isEmpty() || seenRoots.contains(key)) continue;
            seenRoots.insert(key);
            sweepDeadJunctionsInRoot(r, report);
        }
    }

    QSet<QString> referencedBackups;
    sweepPendingMounts(cfg, customMountCleaner, report, referencedBackups);
    sweepStaleRuntime(cfg, nowUtcMs, referencedBackups, report);
    sweepTempUpdates(cfg, nowUtcMs, report);
    sweepLlamaStaging(cfg, nowUtcMs, report);
    sweepBrowserProfileCachesWhitelistOnly(cfg, report);
    return report;
}

} // namespace

SweepConfig StartupSweeper::defaultConfig()
{
    SweepConfig cfg;
    cfg.runtimeDir = agt::paths::runtimeDir();
    cfg.tempDir = QDir::tempPath();
    cfg.vendorDir = agt::paths::vendorDir();
    cfg.modelsDir = agt::paths::modelsDir();
    cfg.backupsRoot = agt::paths::backupsRoot();
    cfg.appLocalDataDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
#ifdef Q_OS_WIN
    wchar_t drivesBuf[512] = {};
    const DWORD len = GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drivesBuf) - 1), drivesBuf);
    for (DWORD i = 0; i < len;) {
        const wchar_t *drive = drivesBuf + i;
        const size_t slen = wcslen(drive);
        if (slen == 0) break;
        if (GetDriveTypeW(drive) == DRIVE_FIXED) {
            QString vol = QString::fromWCharArray(drive);
            vol.replace(QLatin1Char('\\'), QLatin1Char('/'));
            if (!vol.endsWith(QLatin1Char('/'))) vol.append(QLatin1Char('/'));
            cfg.junctionRoots.append(vol + QStringLiteral("anonGameTools_links"));
        }
        i += static_cast<DWORD>(slen + 1);
    }
#endif
    return cfg;
}

QFuture<SweepReport> StartupSweeper::runAsync(
    const SweepConfig &cfg,
    const std::function<void(const PendingMountEntry &)> &customMountCleaner)
{
    return QtConcurrent::run([cfg, customMountCleaner]() {
        return executeSweep(cfg, customMountCleaner);
    });
}

SweepReport StartupSweeper::runSyncForTest(
    const SweepConfig &cfg,
    const std::function<void(const PendingMountEntry &)> &customMountCleaner)
{
    return executeSweep(cfg, customMountCleaner);
}

bool StartupSweeper::sweepStagedImageArtifacts(const QString &gameDir,
                                               QString *err,
                                               const QString &progressDirOverride)
{
    if (gameDir.trimmed().isEmpty()) return true;
    const QString stagedDir = imgtr::ImageBatchTranslator::stagedDirPath(gameDir, progressDirOverride);
    const QFileInfo fi(stagedDir);
    if (!fi.exists()) return true;
    if (!fi.isDir() || isReparsePointPath(stagedDir) || !fi.fileName().endsWith(QStringLiteral("_staged"))) {
        if (err) *err = QStringLiteral("Refused to sweep unsafe staged image path: %1").arg(stagedDir);
        return false;
    }
    int locked = 0;
    const bool ok = removeDirTreeSafe(stagedDir, &locked);
    if (!ok && err) {
        *err = QStringLiteral("Failed to completely remove staged image directory: %1").arg(stagedDir);
    }
    return ok;
}

OrphanArtifactStats StartupSweeper::scanOrphanArtifacts(const QString &modelsDir,
                                                        const QString &backupsRoot,
                                                        const OrphanScanOptions &options)
{
    OrphanArtifactStats stats;

    if (!options.skipPartialFiles && !modelsDir.trimmed().isEmpty() && !isReparsePointPath(modelsDir)) {
        QSet<QString> normalizedActivePartials;
        normalizedActivePartials.reserve(options.activePartialPaths.size());
        for (const QString &p : options.activePartialPaths) {
            const QString k = PendingMountRegistry::normalizeGameDirKey(p);
            if (!k.isEmpty()) normalizedActivePartials.insert(k);
        }

        const QDir mdir(modelsDir);
        if (mdir.exists()) {
            const QFileInfoList files = mdir.entryInfoList(
                {QStringLiteral("*.gguf.partial"), QStringLiteral("*.partial")},
                QDir::Files | QDir::Hidden);
            for (const QFileInfo &fi : files) {
                const QString absPath = fi.absoluteFilePath();
                if (isReparsePointPath(absPath)) continue;
                if (normalizedActivePartials.contains(PendingMountRegistry::normalizeGameDirKey(absPath))) continue;
                if (isFileInUseWin32(absPath)) continue;
                stats.partialFiles.append(absPath);
                ++stats.partialGgufCount;
                stats.partialGgufBytes += fi.size();
            }
        }
    }

    if (!backupsRoot.trimmed().isEmpty() && !isReparsePointPath(backupsRoot)) {
        const QDir bdir(backupsRoot);
        if (bdir.exists()) {
            const QFileInfoList subdirs = bdir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QFileInfo &sub : subdirs) {
                const QString subPath = sub.absoluteFilePath();
                if (isReparsePointPath(subPath)) continue;
                QFile manifestFile(subPath + QStringLiteral("/manifest.json"));
                if (!manifestFile.exists() || !manifestFile.open(QIODevice::ReadOnly)) continue;
                const QJsonDocument doc = QJsonDocument::fromJson(manifestFile.readAll());
                manifestFile.close();
                if (!doc.isObject()) continue;
                const QString gameDir = doc.object().value(QStringLiteral("gameDir")).toString().trimmed();
                if (gameDir.isEmpty()) continue;
                // Only treat a missing gameDir as dead when its root volume/drive is currently mounted & accessible
                if (!isPathVolumeMounted(gameDir)) continue;
                if (!QDir(gameDir).exists()) {
                    stats.deadBackupPaths.append(subPath);
                    ++stats.deadBackupDirs;
                    stats.deadBackupBytes += dirSizeBytesSafe(subPath);
                }
            }
        }
    }

    return stats;
}

qint64 StartupSweeper::cleanOrphanArtifacts(const OrphanArtifactStats &stats,
                                            int *removedCount,
                                            int *lockedSkipped)
{
    int removed = 0;
    int skippedLocked = 0;
    qint64 freed = 0;

    for (const QString &partialPath : stats.partialFiles) {
        const QFileInfo fi(partialPath);
        if (!fi.exists() || !fi.isFile() || isReparsePointPath(partialPath)) continue;
        if (!fi.fileName().endsWith(QStringLiteral(".partial"), Qt::CaseInsensitive)) continue;
        const DeleteStatus st = deleteSingleFileWin32(partialPath, &freed);
        if (st == DeleteStatus::Removed) {
            ++removed;
        } else if (st == DeleteStatus::Locked) {
            ++skippedLocked;
        }
    }

    for (const QString &backupPath : stats.deadBackupPaths) {
        const QFileInfo fi(backupPath);
        if (!fi.exists() || !fi.isDir() || isReparsePointPath(backupPath)) continue;
        const QString lockPath = backupPath + QStringLiteral(".lock");
        agt::fs::ScopedFileLock lock = agt::fs::ScopedFileLock::tryLock(lockPath, false);
        if (!lock.isLocked()) {
            ++skippedLocked;
            continue;
        }
        int locked = 0;
        qint64 dirFreed = 0;
        const bool dirRemoved = removeDirTreeSafe(backupPath, &locked, &dirFreed);
        lock.unlock();
        skippedLocked += locked;
        if (dirRemoved) {
            ++removed;
            freed += dirFreed;
            agt::fs::removeFileIfExists(lockPath);
        }
    }

    if (removedCount) *removedCount = removed;
    if (lockedSkipped) *lockedSkipped = skippedLocked;
    return freed;
}

} // namespace agt::session
