// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"
#include "foundation/BackupStore.h"
#include "parsers/UnrealPakLocres.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <algorithm>

namespace workshop::detail {
namespace {
// Codec 7: UnrealLocresCodec (Loose .locres + Unencrypted PAK v8-v12 -> ~mods/999_anonGameTools_P.pak)
// =========================================================================

struct UnrealLocresSource {
    bool fromPak = false;
    QString diskPath;       // Loose .locres path OR source .pak path
    QString virtualPath;    // Canonical relative path under MountPoint "../../../"
    QString paksDir;        // <ProjectDir>/Content/Paks for PAK patch output
    parsers::unreal::PakEntryInfo pakEntry;
};

struct UnrealDiscovery {
    QVector<UnrealLocresSource> looseSources;
    QVector<UnrealLocresSource> pakSources;
    QString primaryPaksDir;
    int encryptedPakCount = 0;
    int oodleOrUnsupportedCount = 0;
    QStringList warnings;
};

bool isEngineLocresPath(const QString &path)
{
    const QString low = path.toLower();
    return low.startsWith(QStringLiteral("engine/"))
        || low.contains(QStringLiteral("/localization/engine/"))
        || low.contains(QStringLiteral("/content/localization/engine/"));
}

bool isGameLocresPath(const QString &path)
{
    const QString low = path.toLower();
    return low.endsWith(QStringLiteral(".locres"))
        && !isEngineLocresPath(low)
        && low.contains(QStringLiteral("/localization/game/"));
}

QStringList findUnrealProjectDirs(const QString &gameDir)
{
    QStringList projects;
    if (gameDir.isEmpty()) return projects;
    const QDir root(gameDir);
    if (!root.exists()) return projects;

    auto addIfProject = [&](const QString &dirPath) {
        const QString clean = QDir::cleanPath(QFileInfo(dirPath).absoluteFilePath());
        if (QFileInfo(clean + QStringLiteral("/Content")).isDir() && !projects.contains(clean)) {
            projects.append(clean);
        }
    };

    // Subdirectory projects under <GameRoot>/<ProjectName>/Content
    const QFileInfoList subs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &sub : subs) {
        if (sub.fileName().compare(QStringLiteral("Engine"), Qt::CaseInsensitive) == 0) continue;
        addIfProject(sub.absoluteFilePath());
    }

    // Direct <ProjectDir>/Content
    addIfProject(root.absolutePath());

    // If user selected <ProjectDir>/Binaries/Win64/*-Win64-Shipping.exe
    const QString leaf = QFileInfo(root.absolutePath()).fileName();
    if (leaf.compare(QStringLiteral("Win64"), Qt::CaseInsensitive) == 0
        || leaf.compare(QStringLiteral("Win32"), Qt::CaseInsensitive) == 0) {
        QDir up(root.absolutePath());
        if (up.cdUp() && QFileInfo(up.absolutePath()).fileName().compare(QStringLiteral("Binaries"), Qt::CaseInsensitive) == 0
            && up.cdUp()) {
            addIfProject(up.absolutePath());
        }
    }
    return projects;
}

UnrealDiscovery discoverUnrealLocres(const QString &gameDir, const std::atomic<bool> &cancelFlag)
{
    UnrealDiscovery disc;
    const QStringList projectDirs = findUnrealProjectDirs(gameDir);

    QHash<QString, UnrealLocresSource> gamePakMap;
    QStringList gamePakOrder;
    QHash<QString, UnrealLocresSource> otherPakMap;
    QStringList otherPakOrder;

    for (const QString &projDir : projectDirs) {
        if (cancelFlag.load()) return disc;
        const QString projName = QFileInfo(projDir).fileName();

        // 1. Loose *.locres under <ProjectDir>/Content/Localization/
        const QString locRoot = projDir + QStringLiteral("/Content/Localization");
        if (QFileInfo(locRoot).isDir()) {
            QStringList looseFiles;
            QDirIterator it(locRoot, {QStringLiteral("*.locres")}, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) looseFiles.append(it.next());
            std::sort(looseFiles.begin(), looseFiles.end(), [](const QString &a, const QString &b) {
                return a.compare(b, Qt::CaseInsensitive) < 0;
            });
            for (const QString &fp : looseFiles) {
                const QString relFromProj = QDir(projDir).relativeFilePath(fp);
                const QString vpath = projName + QLatin1Char('/') + relFromProj;
                if (isEngineLocresPath(vpath)) continue;
                disc.looseSources.push_back(UnrealLocresSource{false, fp, vpath, {}, {}});
            }
        }

        // 2. PAK files under <ProjectDir>/Content/Paks/
        const QString paksDir = projDir + QStringLiteral("/Content/Paks");
        if (QFileInfo(paksDir).isDir()) {
            if (disc.primaryPaksDir.isEmpty()) disc.primaryPaksDir = paksDir;
            QStringList pakFiles;
            QDirIterator it(paksDir, {QStringLiteral("*.pak")}, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString p = it.next();
                // Skip our own generated patch pak so re-extracting reads clean game data
                if (QFileInfo(p).fileName().compare(QStringLiteral("999_anonGameTools_P.pak"), Qt::CaseInsensitive) == 0) {
                    continue;
                }
                pakFiles.append(p);
            }
            std::sort(pakFiles.begin(), pakFiles.end(), [](const QString &a, const QString &b) {
                return a.compare(b, Qt::CaseInsensitive) < 0;
            });

            for (const QString &pakPath : pakFiles) {
                if (cancelFlag.load()) return disc;
                parsers::unreal::PakReader reader;
                QString openErr;
                const auto st = parsers::unreal::PakReader::open(pakPath, reader, &openErr);
                if (st == parsers::unreal::PakStatus::EncryptedIndex) {
                    ++disc.encryptedPakCount;
                    disc.warnings.append(QStringLiteral("Encrypted PAK index skipped: %1").arg(QFileInfo(pakPath).fileName()));
                    continue;
                }
                if (st != parsers::unreal::PakStatus::Ok) {
                    disc.warnings.append(QStringLiteral("Skipped PAK %1: %2").arg(QFileInfo(pakPath).fileName(), openErr));
                    continue;
                }

                for (const auto &entry : reader.entries()) {
                    if (!entry.virtualPath.endsWith(QStringLiteral(".locres"), Qt::CaseInsensitive)) continue;
                    if (isEngineLocresPath(entry.virtualPath)) continue;

                    const QString key = entry.virtualPath.toLower();
                    UnrealLocresSource src;
                    src.fromPak = true;
                    src.diskPath = pakPath;
                    src.virtualPath = entry.virtualPath;
                    src.paksDir = paksDir;
                    src.pakEntry = entry;

                    if (isGameLocresPath(entry.virtualPath)) {
                        if (!gamePakMap.contains(key)) gamePakOrder.append(key);
                        gamePakMap.insert(key, std::move(src));
                    } else {
                        if (!otherPakMap.contains(key)) otherPakOrder.append(key);
                        otherPakMap.insert(key, std::move(src));
                    }
                }
            }
        }
    }

    const QStringList &chosenOrder = !gamePakOrder.isEmpty() ? gamePakOrder : otherPakOrder;
    const QHash<QString, UnrealLocresSource> &chosenMap = !gamePakOrder.isEmpty() ? gamePakMap : otherPakMap;
    for (const QString &k : chosenOrder) {
        disc.pakSources.push_back(chosenMap.value(k));
    }
    return disc;
}

class UnrealLocresCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("unreal-locres"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("Unreal Engine (.locres / PAK)") : QStringLiteral("Unreal Engine (.locres / PAK)");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        return matchesOfflineCodec(profile, codecId()) && !profile.gameDir.isEmpty();
    }

    bool extract(const engine::EngineProfile &profile,
                 ExtractionResult &out,
                 const std::atomic<bool> &cancelFlag,
                 QString *errorOut) const override
    {
        Q_UNUSED(errorOut);
        QElapsedTimer timer;
        timer.start();
        out = ExtractionResult{};
        out.codecId = codecId();
        out.supportsDirectApply = true;

        UnrealDiscovery disc = discoverUnrealLocres(profile.gameDir, cancelFlag);
        out.warnings.append(disc.warnings);
        if (cancelFlag.load()) return false;

        EntryCollector collector(out);
        QSet<QString> coveredVirtualLower;

        auto ingestLocRes = [&](const QByteArray &rawBytes, const QString &relPath) -> bool {
            parsers::unreal::LocResDoc doc;
            QString parseErr;
            if (!parsers::unreal::parseLocRes(rawBytes, doc, &parseErr)) {
                out.warnings.append(QStringLiteral("Failed to parse %1: %2").arg(relPath, parseErr));
                return false;
            }
            for (const auto &e : doc.entries) {
                const QString ctx = e.ns.isEmpty() ? e.key : (e.ns + QStringLiteral("::") + e.key);
                const QString cat = (e.ns.contains(QStringLiteral("UI"), Qt::CaseInsensitive)
                                     || e.ns.contains(QStringLiteral("Menu"), Qt::CaseInsensitive))
                                        ? QStringLiteral("ui")
                                        : QStringLiteral("dialogue");
                collector.add(e.text, ctx, cat, relPath);
            }
            return true;
        };

        // 1. Loose .locres first
        for (const auto &src : disc.looseSources) {
            if (cancelFlag.load()) return false;
            QByteArray raw;
            if (!readAllBytes(src.diskPath, raw)) continue;
            if (ingestLocRes(raw, src.virtualPath)) {
                coveredVirtualLower.insert(src.virtualPath.toLower());
            }
        }

        // 2. Unencrypted PAK .locres entries
        for (const auto &src : disc.pakSources) {
            if (cancelFlag.load()) return false;
            if (coveredVirtualLower.contains(src.virtualPath.toLower())) continue;

            parsers::unreal::PakReader reader;
            QString pakErr;
            if (parsers::unreal::PakReader::open(src.diskPath, reader, &pakErr) != parsers::unreal::PakStatus::Ok) {
                continue;
            }
            QByteArray raw;
            const auto rst = reader.readEntry(src.pakEntry, raw, &pakErr);
            if (rst == parsers::unreal::PakStatus::UnsupportedCompression
                || rst == parsers::unreal::PakStatus::EncryptedEntry) {
                ++disc.oodleOrUnsupportedCount;
                out.warnings.append(QStringLiteral("Cannot extract %1 offline: %2").arg(src.virtualPath, pakErr));
                continue;
            }
            if (rst != parsers::unreal::PakStatus::Ok) {
                out.warnings.append(QStringLiteral("Failed reading %1: %2").arg(src.virtualPath, pakErr));
                continue;
            }
            ingestLocRes(raw, src.virtualPath);
        }

        if (out.entries.isEmpty()) {
            out.supportsDirectApply = false;
            if (disc.encryptedPakCount > 0 || disc.oodleOrUnsupportedCount > 0) {
                out.applyDisabledReason = QStringLiteral(
                    "未找到可离线解包的 .locres（检测到加密索引或 Oodle 压缩 .pak），请改用 UE4SS 协作桥或原位文本钩子实时翻译 / "
                    "No offline-readable .locres found (encrypted index or Oodle-compressed .pak detected); use UE4SS live bridge or in-place native text hook instead.");
            } else {
                out.applyDisabledReason = QStringLiteral(
                    "未在游戏目录或 .pak 中发现可读的 Game .locres 本地化文件（文本可能位于 Blueprint/DataTable），请改用 UE4SS 协作桥或原位文本钩子实时翻译 / "
                    "No readable Game .locres found in game directory or .pak archives; use UE4SS live bridge or in-place native text hook instead.");
            }
        }

        out.elapsedMs = timer.elapsed();
        return true;
    }

    bool apply(const engine::EngineProfile &profile,
               const MToolDictionary &dict,
               ApplyReport &outReport,
               const std::atomic<bool> &cancelFlag,
               QString *errorOut) const override
    {
        outReport = ApplyReport{};
        UnrealDiscovery disc = discoverUnrealLocres(profile.gameDir, cancelFlag);
        outReport.warnings.append(disc.warnings);
        if (cancelFlag.load()) return false;

        QVector<QPair<QString, QByteArray>> pendingLooseWrites;
        QHash<QString, QVector<parsers::unreal::PakPatchFile>> pendingPaksByDir;
        QStringList touchedPaths;
        QSet<QString> coveredVirtualLower;

        auto translateLocResBytes = [&](const QByteArray &origBytes, const QString &label, QByteArray &outBytes) -> bool {
            parsers::unreal::LocResDoc doc;
            QString parseErr;
            if (!parsers::unreal::parseLocRes(origBytes, doc, &parseErr)) {
                outReport.warnings.append(QStringLiteral("Failed to parse %1: %2").arg(label, parseErr));
                return false;
            }
            bool modified = false;
            for (auto &e : doc.entries) {
                if (!hasTranslatableContent(e.text)) continue;
                QString tr;
                if (dict.lookup(e.text, tr) && !tr.isEmpty() && tr != e.text) {
                    e.text = tr;
                    modified = true;
                    ++outReport.entriesReplaced;
                } else {
                    ++outReport.entriesSkipped;
                }
            }
            if (!modified) return false;
            if (!parsers::unreal::serializeLocRes(doc, outBytes, &parseErr)) {
                outReport.warnings.append(QStringLiteral("Failed to serialize %1: %2").arg(label, parseErr));
                return false;
            }
            return true;
        };

        // 1. Loose .locres
        for (const auto &src : disc.looseSources) {
            if (cancelFlag.load()) return false;
            QByteArray raw;
            if (!readAllBytes(src.diskPath, raw)) continue;
            coveredVirtualLower.insert(src.virtualPath.toLower());
            QByteArray outBytes;
            if (translateLocResBytes(raw, src.virtualPath, outBytes)) {
                pendingLooseWrites.push_back({src.diskPath, std::move(outBytes)});
                touchedPaths.append(src.diskPath);
            }
        }

        // 2. PAK .locres -> emit into <PaksDir>/~mods/999_anonGameTools_P.pak (never touch original .pak!)
        for (const auto &src : disc.pakSources) {
            if (cancelFlag.load()) return false;
            if (coveredVirtualLower.contains(src.virtualPath.toLower())) continue;

            parsers::unreal::PakReader reader;
            if (parsers::unreal::PakReader::open(src.diskPath, reader, nullptr) != parsers::unreal::PakStatus::Ok) {
                continue;
            }
            QByteArray raw;
            if (reader.readEntry(src.pakEntry, raw, nullptr) != parsers::unreal::PakStatus::Ok) {
                continue;
            }
            QByteArray outBytes;
            if (translateLocResBytes(raw, src.virtualPath, outBytes)) {
                pendingPaksByDir[src.paksDir].push_back(parsers::unreal::PakPatchFile{src.virtualPath, std::move(outBytes)});
            }
        }

        for (auto it = pendingPaksByDir.cbegin(); it != pendingPaksByDir.cend(); ++it) {
            const QString patchPakPath = QDir::cleanPath(it.key() + QStringLiteral("/~mods/999_anonGameTools_P.pak"));
            touchedPaths.append(patchPakPath);
        }

        if (touchedPaths.isEmpty()) return true;

        auto allInsideDir = [](const QString &rootDir, const QStringList &paths) -> bool {
            if (rootDir.isEmpty()) return false;
            const QDir d(rootDir);
            for (const QString &p : paths) {
                const QString rel = d.relativeFilePath(p);
                if (rel.isEmpty() || rel == QLatin1String("..") || rel.startsWith(QStringLiteral("../"))
                    || QDir::isAbsolutePath(rel)) {
                    return false;
                }
            }
            return true;
        };

        QString backupRoot = profile.gameDir;
        if (!allInsideDir(backupRoot, touchedPaths)) {
            const QStringList projDirs = findUnrealProjectDirs(profile.gameDir);
            for (const QString &pd : projDirs) {
                if (allInsideDir(pd, touchedPaths)) {
                    backupRoot = pd;
                    break;
                }
                QDir up(pd);
                if (up.cdUp() && allInsideDir(up.absolutePath(), touchedPaths)) {
                    backupRoot = QDir::cleanPath(up.absolutePath());
                    break;
                }
            }
        }

        QString err;
        if (!allInsideDir(backupRoot, touchedPaths)) {
            err = QStringLiteral("Cannot resolve backup root containing Unreal target paths");
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }
        if (!agt::backup::backupPaths(backupRoot, touchedPaths, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        for (const auto &w : pendingLooseWrites) {
            if (!writeAtomicBytes(w.first, w.second, &err)) {
                agt::backup::finishRestorePoint(backupRoot, QStringLiteral("离线翻译写回 (Unreal LocRes)"), QStringLiteral("Offline translation apply (Unreal LocRes)"));
                outReport.error = err;
                if (errorOut) *errorOut = err;
                return false;
            }
            ++outReport.filesModified;
        }

        for (auto it = pendingPaksByDir.cbegin(); it != pendingPaksByDir.cend(); ++it) {
            const QString patchPakPath = QDir::cleanPath(it.key() + QStringLiteral("/~mods/999_anonGameTools_P.pak"));
            if (!parsers::unreal::writePatchPakV8(patchPakPath, QStringLiteral("../../../"), it.value(), &err)) {
                agt::backup::finishRestorePoint(backupRoot, QStringLiteral("离线翻译写回 (Unreal LocRes)"), QStringLiteral("Offline translation apply (Unreal LocRes)"));
                outReport.error = err;
                if (errorOut) *errorOut = err;
                return false;
            }
            ++outReport.filesModified;
        }

        agt::backup::finishRestorePoint(backupRoot, QStringLiteral("离线翻译写回 (Unreal LocRes)"), QStringLiteral("Offline translation apply (Unreal LocRes)"));
        return true;
    }
};


} // namespace

const IOfflineTextCodec *unrealLocresCodec()
{
    static const UnrealLocresCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
