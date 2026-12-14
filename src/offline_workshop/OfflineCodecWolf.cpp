// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"
#include "foundation/BackupStore.h"
#include "parsers/DxArchive.h"
#include "parsers/WolfDatParser.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <algorithm>

namespace workshop::detail {
namespace {
// Codec 5: WolfOfflineCodec (Loose .dat/.mps + Split/Single DXArchive .wolf)
// =========================================================================

bool isWolfTargetDatName(const QString &fileName)
{
    const QString lower = fileName.toLower();
    return lower == QStringLiteral("game.dat")
        || lower == QStringLiteral("sysdatabase.dat")
        || lower == QStringLiteral("database.dat")
        || lower == QStringLiteral("cdatabase.dat")
        || lower == QStringLiteral("commonevent.dat");
}

struct WolfLayout {
    enum class Mode { None, Loose, SplitArchives, SingleArchive };
    Mode mode = Mode::None;
    QString basicDir;
    QString mapDir;
    QString basicWolfPath;
    QString mapWolfPath;
    QString singleWolfPath;
};

WolfLayout detectWolfLayout(const QString &gameDir)
{
    WolfLayout l;
    const QDir root(gameDir);
    const QString bd = root.filePath(QStringLiteral("Data/BasicData"));
    const QString md = root.filePath(QStringLiteral("Data/MapData"));
    const bool hasLooseBasic = QDir(bd).exists() && !QDir(bd).entryList({QStringLiteral("*.dat")}, QDir::Files).isEmpty();
    const bool hasLooseMap = QDir(md).exists() && !QDir(md).entryList({QStringLiteral("*.mps")}, QDir::Files).isEmpty();
    if (hasLooseBasic || hasLooseMap) {
        l.mode = WolfLayout::Mode::Loose;
        l.basicDir = bd;
        l.mapDir = md;
        return l;
    }

    const QString bw = root.filePath(QStringLiteral("Data/BasicData.wolf"));
    const QString mw = root.filePath(QStringLiteral("Data/MapData.wolf"));
    if (QFileInfo::exists(bw) || QFileInfo::exists(mw)) {
        l.mode = WolfLayout::Mode::SplitArchives;
        if (QFileInfo::exists(bw)) l.basicWolfPath = bw;
        if (QFileInfo::exists(mw)) l.mapWolfPath = mw;
        return l;
    }

    for (const char *cand : {"Data.wolf", "Data/Data.wolf"}) {
        const QString p = root.filePath(QLatin1String(cand));
        if (QFileInfo::exists(p)) {
            l.mode = WolfLayout::Mode::SingleArchive;
            l.singleWolfPath = p;
            return l;
        }
    }
    return l;
}

class WolfOfflineCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("wolf-offline"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("WOLF RPG (.dat / .mps / .wolf)") : QStringLiteral("WOLF RPG (.dat / .mps / .wolf)");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        return matchesOfflineCodec(profile, codecId())
               && detectWolfLayout(profile.gameDir).mode != WolfLayout::Mode::None;
    }

    bool extract(const engine::EngineProfile &profile,
                 ExtractionResult &out,
                 const std::atomic<bool> &cancelFlag,
                 QString *errorOut) const override
    {
        QElapsedTimer timer;
        timer.start();
        out = ExtractionResult{};
        out.codecId = codecId();
        out.supportsDirectApply = true;

        const WolfLayout layout = detectWolfLayout(profile.gameDir);
        if (layout.mode == WolfLayout::Mode::None) {
            if (errorOut) *errorOut = QStringLiteral("No WOLF RPG data files or .wolf archives found");
            return false;
        }

        EntryCollector collector(out);
        auto ingestFile = [&](const QString &relPath, const QByteArray &bytes) {
            QVector<parsers::wolf::WolfStringSpan> spans;
            bool isUtf8 = false;
            QString err;
            const QString fn = QFileInfo(relPath).fileName();
            bool ok = false;
            if (fn.endsWith(QStringLiteral(".mps"), Qt::CaseInsensitive)) {
                ok = parsers::wolf::extractMpsStringSpans(bytes, relPath, spans, &isUtf8, &err);
            } else if (isWolfTargetDatName(fn)) {
                ok = parsers::wolf::extractDatStringSpans(bytes, relPath, spans, &isUtf8, &err);
            }
            if (!ok && !err.isEmpty()) {
                out.warnings.append(QStringLiteral("%1: %2").arg(relPath, err));
                return;
            }
            for (const auto &sp : spans) {
                collector.add(sp.text, sp.contextKey, sp.category, relPath);
            }
        };

        if (layout.mode == WolfLayout::Mode::Loose) {
            const QDir root(profile.gameDir);
            if (QDir(layout.basicDir).exists()) {
                for (const QString &fn : QDir(layout.basicDir).entryList({QStringLiteral("*.dat")}, QDir::Files, QDir::Name)) {
                    if (cancelFlag.load()) { if (errorOut) *errorOut = QStringLiteral("Cancelled"); return false; }
                    if (!isWolfTargetDatName(fn)) continue;
                    const QString fp = QDir(layout.basicDir).filePath(fn);
                    QByteArray raw;
                    if (readAllBytes(fp, raw)) ingestFile(root.relativeFilePath(fp), raw);
                }
            }
            if (QDir(layout.mapDir).exists()) {
                for (const QString &fn : QDir(layout.mapDir).entryList({QStringLiteral("*.mps")}, QDir::Files, QDir::Name)) {
                    if (cancelFlag.load()) { if (errorOut) *errorOut = QStringLiteral("Cancelled"); return false; }
                    const QString fp = QDir(layout.mapDir).filePath(fn);
                    QByteArray raw;
                    if (readAllBytes(fp, raw)) ingestFile(root.relativeFilePath(fp), raw);
                }
            }
            out.elapsedMs = timer.elapsed();
            return true;
        }

        // Archive mode: read-only selective extraction (zero files written to disk!)
        auto scanArchive = [&](const QString &arcPath, const QString &relPrefix) -> bool {
            parsers::dxarchive::DxArchive arc;
            QString err;
            const auto st = parsers::dxarchive::DxArchive::open(arcPath, arc, &err);
            if (st == parsers::dxarchive::DxArchiveStatus::UnsupportedCustomKey) {
                out.supportsDirectApply = false;
                out.applyDisabledReason = QStringLiteral("检测到 Wolf Pro 自定义加密归档，暂不支持自动解包（不暴力破解）。 / Wolf Pro custom-key archive detected; automatic extraction is unsupported.");
                out.warnings.append(out.applyDisabledReason);
                if (errorOut) *errorOut = out.applyDisabledReason;
                return false;
            }
            if (st != parsers::dxarchive::DxArchiveStatus::Ok) {
                out.warnings.append(QStringLiteral("DXArchive open failed (%1): %2").arg(QFileInfo(arcPath).fileName(), err));
                return false;
            }
            const auto est = arc.extractMatching(
                [](const QString &rel) {
                    const QString fn = QFileInfo(rel).fileName();
                    return fn.endsWith(QStringLiteral(".mps"), Qt::CaseInsensitive) || isWolfTargetDatName(fn);
                },
                [&](const QString &rel, const QByteArray &bytes) {
                    const QString fullRel = relPrefix.isEmpty() ? rel : (relPrefix + QLatin1Char('/') + rel);
                    ingestFile(fullRel, bytes);
                    return true;
                },
                cancelFlag, &err);
            if (est == parsers::dxarchive::DxArchiveStatus::Cancelled) {
                if (errorOut) *errorOut = QStringLiteral("Cancelled");
                return false;
            }
            if (est != parsers::dxarchive::DxArchiveStatus::Ok) {
                out.warnings.append(QStringLiteral("DXArchive extract warning (%1): %2").arg(QFileInfo(arcPath).fileName(), err));
            }
            return true;
        };

        bool anyOpened = false;
        if (layout.mode == WolfLayout::Mode::SplitArchives) {
            if (!layout.basicWolfPath.isEmpty()) anyOpened |= scanArchive(layout.basicWolfPath, QStringLiteral("Data/BasicData"));
            if (!layout.mapWolfPath.isEmpty()) anyOpened |= scanArchive(layout.mapWolfPath, QStringLiteral("Data/MapData"));
        } else if (layout.mode == WolfLayout::Mode::SingleArchive) {
            anyOpened = scanArchive(layout.singleWolfPath, QStringLiteral("Data"));
        }
        out.elapsedMs = timer.elapsed();
        return anyOpened;
    }

    bool apply(const engine::EngineProfile &profile,
               const MToolDictionary &dict,
               ApplyReport &outReport,
               const std::atomic<bool> &cancelFlag,
               QString *errorOut) const override
    {
        outReport = ApplyReport{};
        const WolfLayout layout = detectWolfLayout(profile.gameDir);
        if (layout.mode == WolfLayout::Mode::None) {
            outReport.error = QStringLiteral("No WOLF RPG data files or .wolf archives found");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        const auto lookupFn = [&dict](const QString &src, QString &dst) -> bool {
            return dict.lookup(src, dst) && !dst.isEmpty() && dst != src;
        };

        auto rewriteOneFile = [&](const QString &fullPath, const QString &relPath, QByteArray &outBytes, int &replaced) -> bool {
            QByteArray raw;
            if (!readAllBytes(fullPath, raw)) return false;
            QVector<parsers::wolf::WolfStringSpan> spans;
            bool isUtf8 = false;
            QString err;
            const QString fn = QFileInfo(fullPath).fileName();
            const bool parsed = fn.endsWith(QStringLiteral(".mps"), Qt::CaseInsensitive)
                ? parsers::wolf::extractMpsStringSpans(raw, relPath, spans, &isUtf8, &err)
                : parsers::wolf::extractDatStringSpans(raw, relPath, spans, &isUtf8, &err);
            if (!parsed || spans.isEmpty()) return false;

            const auto enc = isUtf8 ? parsers::wolf::WolfTextEncoding::Utf8 : parsers::wolf::WolfTextEncoding::Cp936;
            if (!isUtf8 && !outReport.warnings.contains(QStringLiteral("WOLF 2.x legacy files encoded as GBK (CP936)."))) {
                outReport.warnings.append(QStringLiteral("WOLF 2.x legacy files encoded as GBK (CP936)."));
            }
            int rep = 0;
            if (!parsers::wolf::rewriteBinaryWithSpans(raw, spans, lookupFn, enc, outBytes, &rep, &err)) {
                outReport.warnings.append(QStringLiteral("Rewrite skipped %1: %2").arg(relPath, err));
                return false;
            }
            replaced = rep;
            outReport.entriesSkipped += (spans.size() - rep);
            return rep > 0;
        };

        if (layout.mode == WolfLayout::Mode::Loose) {
            const QDir root(profile.gameDir);
            QStringList candidates;
            if (QDir(layout.basicDir).exists()) {
                for (const QString &fn : QDir(layout.basicDir).entryList({QStringLiteral("*.dat")}, QDir::Files, QDir::Name)) {
                    if (isWolfTargetDatName(fn)) candidates.append(QDir(layout.basicDir).filePath(fn));
                }
            }
            if (QDir(layout.mapDir).exists()) {
                for (const QString &fn : QDir(layout.mapDir).entryList({QStringLiteral("*.mps")}, QDir::Files, QDir::Name)) {
                    candidates.append(QDir(layout.mapDir).filePath(fn));
                }
            }

            QVector<QPair<QString, QByteArray>> pendingWrites;
            QStringList touchedPaths;
            for (const QString &fp : candidates) {
                if (cancelFlag.load()) {
                    outReport.error = QStringLiteral("Cancelled");
                    if (errorOut) *errorOut = outReport.error;
                    return false;
                }
                QByteArray rewritten;
                int rep = 0;
                if (rewriteOneFile(fp, root.relativeFilePath(fp), rewritten, rep)) {
                    pendingWrites.push_back({fp, std::move(rewritten)});
                    touchedPaths.append(fp);
                    outReport.entriesReplaced += rep;
                }
            }
            if (pendingWrites.isEmpty()) return true;

            QString err;
            if (!agt::backup::backupPaths(profile.gameDir, touchedPaths, &err)) {
                outReport.error = err;
                if (errorOut) *errorOut = err;
                return false;
            }
            for (const auto &w : pendingWrites) {
                if (!writeAtomicBytes(w.first, w.second, &err)) {
                    agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
                    outReport.error = err;
                    if (errorOut) *errorOut = err;
                    return false;
                }
                ++outReport.filesModified;
            }
            agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
            return true;
        }

        // Archive mode (SplitArchives or SingleArchive): check free disk >= 2.5 * archiveSize,
        // register original .wolf + all unpacked destination paths in backupPaths BEFORE unpacking!
        struct UnpackJob {
            QString wolfPath;
            QString destDir;
            parsers::dxarchive::DxArchive archive;
        };
        std::vector<UnpackJob> jobs;
        qint64 totalArchiveBytes = 0;

        auto addJob = [&](const QString &wolfPath, const QString &destDir) -> bool {
            if (wolfPath.isEmpty()) return true;
            UnpackJob job;
            job.wolfPath = wolfPath;
            job.destDir = destDir;
            QString err;
            const auto st = parsers::dxarchive::DxArchive::open(wolfPath, job.archive, &err);
            if (st != parsers::dxarchive::DxArchiveStatus::Ok) {
                outReport.error = err.isEmpty() ? QStringLiteral("Failed to open .wolf archive") : err;
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            totalArchiveBytes += QFileInfo(wolfPath).size();
            jobs.push_back(std::move(job));
            return true;
        };

        const QDir root(profile.gameDir);
        if (layout.mode == WolfLayout::Mode::SplitArchives) {
            if (!addJob(layout.basicWolfPath, root.filePath(QStringLiteral("Data/BasicData")))) return false;
            if (!addJob(layout.mapWolfPath, root.filePath(QStringLiteral("Data/MapData")))) return false;
        } else {
            if (!addJob(layout.singleWolfPath, root.filePath(QStringLiteral("Data")))) return false;
        }

        // Dry-run in-memory match scan BEFORE touching disk or unpacking .wolf archives!
        // Only unpack archives that actually have at least one translatable span hit in dict.
        std::vector<UnpackJob> activeJobs;
        qint64 activeArchiveBytes = 0;
        for (auto &job : jobs) {
            bool jobHasMatch = false;
            QString scanErr;
            const auto scanSt = job.archive.extractMatching(
                [](const QString &rel) {
                    const QString fn = QFileInfo(rel).fileName();
                    return fn.endsWith(QStringLiteral(".mps"), Qt::CaseInsensitive) || isWolfTargetDatName(fn);
                },
                [&](const QString &rel, const QByteArray &bytes) {
                    QVector<parsers::wolf::WolfStringSpan> spans;
                    bool isUtf8 = false;
                    const QString fn = QFileInfo(rel).fileName();
                    const bool ok = fn.endsWith(QStringLiteral(".mps"), Qt::CaseInsensitive)
                        ? parsers::wolf::extractMpsStringSpans(bytes, rel, spans, &isUtf8, nullptr)
                        : parsers::wolf::extractDatStringSpans(bytes, rel, spans, &isUtf8, nullptr);
                    if (!ok) return true;
                    QString dst;
                    for (const auto &sp : spans) {
                        if (lookupFn(sp.text, dst)) {
                            jobHasMatch = true;
                            return false; // stop scanning this archive early
                        }
                    }
                    return true;
                },
                cancelFlag, &scanErr);
            if (cancelFlag.load() || scanSt == parsers::dxarchive::DxArchiveStatus::Cancelled) {
                outReport.error = QStringLiteral("Cancelled");
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            if (jobHasMatch) {
                activeArchiveBytes += QFileInfo(job.wolfPath).size();
                activeJobs.push_back(std::move(job));
            }
        }
        if (activeJobs.empty()) {
            return true; // 0 matching translations -> leave .wolf archives completely untouched!
        }
        jobs = std::move(activeJobs);
        totalArchiveBytes = activeArchiveBytes;

        const QStorageInfo storage(profile.gameDir);
        const qint64 requiredBytes = static_cast<qint64>(double(totalArchiveBytes) * 2.5);
        if (storage.isValid() && storage.bytesAvailable() >= 0 && storage.bytesAvailable() < requiredBytes) {
            outReport.error = QStringLiteral("磁盘剩余空间不足（需至少 2.5× 归档体积）。 / Insufficient free disk space (requires >= 2.5x archive size).");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        QStringList backupList;
        for (const auto &job : jobs) {
            backupList.append(job.wolfPath);
            for (const auto &entry : job.archive.entries()) {
                if (entry.isDirectory) continue;
                backupList.append(QDir(job.destDir).filePath(entry.relPath));
            }
        }

        QString err;
        if (!agt::backup::backupPaths(profile.gameDir, backupList, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        for (const auto &job : jobs) {
            const auto st = job.archive.extractAll(job.destDir, cancelFlag, &err);
            if (st != parsers::dxarchive::DxArchiveStatus::Ok) {
                agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
                outReport.error = err.isEmpty() ? QStringLiteral("Failed to unpack .wolf archive") : err;
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
        }

        // Rewrite unpacked .dat and .mps files in place
        QStringList unpackedTargets;
        for (const auto &job : jobs) {
            QDirIterator it(job.destDir, {QStringLiteral("*.dat"), QStringLiteral("*.mps")}, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString fp = it.next();
                const QString fn = QFileInfo(fp).fileName();
                if (fn.endsWith(QStringLiteral(".mps"), Qt::CaseInsensitive) || isWolfTargetDatName(fn)) {
                    unpackedTargets.append(fp);
                }
            }
        }
        for (const QString &fp : unpackedTargets) {
            if (cancelFlag.load()) {
                agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
                outReport.error = QStringLiteral("Cancelled");
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            QByteArray rewritten;
            int rep = 0;
            if (rewriteOneFile(fp, root.relativeFilePath(fp), rewritten, rep)) {
                if (!writeAtomicBytes(fp, rewritten, &err)) {
                    agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
                    outReport.error = err;
                    if (errorOut) *errorOut = err;
                    return false;
                }
                ++outReport.filesModified;
                outReport.entriesReplaced += rep;
            }
        }

        // Remove original .wolf archives so WOLF RPG reads the unpacked translated Data/
        for (const auto &job : jobs) {
            const QFileDevice::Permissions perms = QFile::permissions(job.wolfPath);
            QFile::setPermissions(job.wolfPath, perms | QFileDevice::WriteOwner | QFileDevice::WriteUser);
            if (!QFile::remove(job.wolfPath)) {
                agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
                outReport.error = QStringLiteral("Failed to remove original archive after unpack: %1").arg(job.wolfPath);
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
        }

        agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
        return true;
    }
};


} // namespace

const IOfflineTextCodec *wolfOfflineCodec()
{
    static const WolfOfflineCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
