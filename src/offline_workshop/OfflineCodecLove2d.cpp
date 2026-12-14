// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"
#include "foundation/BackupStore.h"
#include "foundation/ArchiveUtil.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <algorithm>

namespace workshop::detail {
namespace {
// Codec 12: Love2dZipCodec (Loose .lua/.json + Standalone .love ZIP + Fused .exe read-only)
// =========================================================================

bool processLoveLuaFile(const QByteArray &raw,
                        const QString &relPath,
                        EntryCollector *collector,
                        const MToolDictionary *dict,
                        QByteArray *outBytes,
                        int &replaced,
                        int &skipped)
{
    bool hadBom = false;
    const QByteArray clean = stripUtf8Bom(raw, &hadBom);
    const QString s = QString::fromUtf8(clean);
    const int n = s.size();

    QString rebuilt;
    int lastCopy = 0;
    int litIdx = 0;
    QString lastIdent;

    for (int i = 0; i < n; ) {
        const QChar c = s[i];
        if (c == QLatin1Char('-') && i + 1 < n && s[i + 1] == QLatin1Char('-')) {
            if (i + 3 < n && s[i + 2] == QLatin1Char('[') && s[i + 3] == QLatin1Char('[')) {
                const int end = s.indexOf(QStringLiteral("]]"), i + 4);
                i = (end < 0) ? n : (end + 2);
            } else {
                const int nl = s.indexOf(QLatin1Char('\n'), i + 2);
                i = (nl < 0) ? n : (nl + 1);
            }
            continue;
        }
        if (c.isLetter() || c == QLatin1Char('_')) {
            int j = i + 1;
            while (j < n && (s[j].isLetterOrNumber() || s[j] == QLatin1Char('_'))) ++j;
            lastIdent = s.mid(i, j - i);
            i = j;
            continue;
        }
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            const QChar q = c;
            int j = i + 1;
            while (j < n) {
                if (s[j] == QLatin1Char('\\') && j + 1 < n) { j += 2; continue; }
                if (s[j] == q) break;
                ++j;
            }
            if (j >= n) break;
            const QString inner = s.mid(i + 1, j - i - 1);
            const QString val = unescapeCQuoted(inner);
            const bool isRequireArg = (lastIdent == QLatin1String("require") || lastIdent == QLatin1String("dofile") || lastIdent == QLatin1String("loadfile"));
            if (!isRequireArg && hasTranslatableContent(val) && !looksLikeAssetOrCodeToken(val)) {
                // Avoid pure single lowercase identifiers in Lua code (e.g. "center", "static")
                bool hasSpaceOrNonAscii = false;
                for (const QChar ch : val) {
                    if (ch.isSpace() || ch.unicode() >= 0x80u) { hasSpaceOrNonAscii = true; break; }
                }
                if (hasSpaceOrNonAscii || (val.size() >= 3 && val[0].isUpper())) {
                    if (collector) collector->add(val, QStringLiteral("lua#%1").arg(litIdx), QStringLiteral("dialogue"), relPath);
                    if (dict) {
                        QString tr;
                        if (dict->lookup(val, tr) && !tr.isEmpty() && tr != val) {
                            if (outBytes) {
                                rebuilt += s.mid(lastCopy, (i + 1) - lastCopy);
                                rebuilt += escapeCQuoted(tr, q);
                                lastCopy = j;
                            }
                            ++replaced;
                        } else {
                            ++skipped;
                        }
                    }
                }
            }
            ++litIdx;
            lastIdent.clear();
            i = j + 1;
            continue;
        }
        ++i;
    }

    if (outBytes && replaced > 0) {
        rebuilt += s.mid(lastCopy);
        QByteArray bytes;
        if (hadBom) bytes.append("\xEF\xBB\xBF", 3);
        bytes.append(rebuilt.toUtf8());
        *outBytes = std::move(bytes);
    }
    return true;
}

bool isLoveTargetRelPath(const QString &relPath)
{
    const QString low = relPath.toLower();
    if (!low.endsWith(QStringLiteral(".lua")) && !low.endsWith(QStringLiteral(".json"))) return false;
    if (low == QStringLiteral("conf.lua")) return false;
    return true;
}

QStringList collectLooseLoveFiles(const QString &gameDir)
{
    QStringList out;
    const QDir root(gameDir);
    QDirIterator it(gameDir, {QStringLiteral("*.lua"), QStringLiteral("*.json")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString fp = it.next();
        const QString rel = root.relativeFilePath(fp);
        if (isLoveTargetRelPath(rel)) out.append(fp);
    }
    std::sort(out.begin(), out.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return out;
}

QString findStandaloneLoveZip(const QString &gameDir)
{
    const QDir root(gameDir);
    const QStringList loves = root.entryList({QStringLiteral("*.love")}, QDir::Files, QDir::Name);
    return loves.isEmpty() ? QString() : root.filePath(loves.first());
}

class Love2dZipCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("love2d-zip"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("LÖVE / Lua (.love / .lua / .json)") : QStringLiteral("LÖVE / Lua (.love / .lua / .json)");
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

        EntryCollector collector(out);
        const QDir root(profile.gameDir);

        // 1. Loose .lua / .json files
        const QStringList loose = collectLooseLoveFiles(profile.gameDir);
        if (!loose.isEmpty()) {
            out.supportsDirectApply = true;
            for (const QString &fp : loose) {
                if (cancelFlag.load()) return false;
                QByteArray raw;
                if (!readAllBytes(fp, raw)) continue;
                const QString rel = root.relativeFilePath(fp);
                int rep = 0, skip = 0;
                if (fp.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
                    const QByteArray clean = stripUtf8Bom(raw);
                    OJson doc = OJson::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
                    if (!doc.is_discarded()) {
                        processGodotJsonNode(doc, QStringLiteral("json"), rel, &collector, nullptr, rep, skip);
                    }
                } else {
                    processLoveLuaFile(raw, rel, &collector, nullptr, nullptr, rep, skip);
                }
            }
            out.elapsedMs = timer.elapsed();
            return true;
        }

        // 2. Standalone .love ZIP archive
        const QString lovePath = findStandaloneLoveZip(profile.gameDir);
        if (!lovePath.isEmpty()) {
            agt::archive::ZipReader zip;
            if (zip.openFile(lovePath)) {
                out.supportsDirectApply = true;
                for (const auto &e : zip.entries()) {
                    if (cancelFlag.load()) return false;
                    if (e.isDirectory || !isLoveTargetRelPath(e.name)) continue;
                    QByteArray raw;
                    if (!zip.readEntry(e, raw)) continue;
                    int rep = 0, skip = 0;
                    if (e.name.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
                        const QByteArray clean = stripUtf8Bom(raw);
                        OJson doc = OJson::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
                        if (!doc.is_discarded()) {
                            processGodotJsonNode(doc, QStringLiteral("json"), e.name, &collector, nullptr, rep, skip);
                        }
                    } else {
                        processLoveLuaFile(raw, e.name, &collector, nullptr, nullptr, rep, skip);
                    }
                }
                out.elapsedMs = timer.elapsed();
                return true;
            }
            out.warnings.append(QStringLiteral("Failed opening .love archive: %1").arg(QFileInfo(lovePath).fileName()));
        }

        // 3. Fused .exe (ZIP appended at tail of .exe) -> read-only extraction
        out.supportsDirectApply = false;
        out.applyDisabledReason = QStringLiteral(
            "检测到融合式 LÖVE .exe（无独立 .love 或散包脚本），仅支持只读提取；请改用原位文本钩子实时翻译 / "
            "Fused LÖVE executable (read-only); use in-place live text hook for translation.");

        QStringList exes;
        if (!profile.targetPath.isEmpty() && profile.targetPath.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive)) {
            exes.append(profile.targetPath);
        }
        for (const QString &fn : root.entryList({QStringLiteral("*.exe")}, QDir::Files, QDir::Name)) {
            const QString full = root.filePath(fn);
            if (!exes.contains(full)) exes.append(full);
        }
        for (const QString &exe : exes) {
            agt::archive::ZipReader zip;
            if (!zip.openFile(exe)) continue;
            for (const auto &e : zip.entries()) {
                if (cancelFlag.load()) return false;
                if (e.isDirectory || !isLoveTargetRelPath(e.name)) continue;
                QByteArray raw;
                if (!zip.readEntry(e, raw)) continue;
                int rep = 0, skip = 0;
                if (e.name.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
                    const QByteArray clean = stripUtf8Bom(raw);
                    OJson doc = OJson::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
                    if (!doc.is_discarded()) {
                        processGodotJsonNode(doc, QStringLiteral("json"), e.name, &collector, nullptr, rep, skip);
                    }
                } else {
                    processLoveLuaFile(raw, e.name, &collector, nullptr, nullptr, rep, skip);
                }
            }
            break;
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
        const QDir root(profile.gameDir);

        // 1. Loose .lua / .json
        const QStringList loose = collectLooseLoveFiles(profile.gameDir);
        if (!loose.isEmpty()) {
            QVector<QPair<QString, QByteArray>> pending;
            QStringList touched;
            for (const QString &fp : loose) {
                if (cancelFlag.load()) {
                    outReport.error = QStringLiteral("Cancelled");
                    if (errorOut) *errorOut = outReport.error;
                    return false;
                }
                QByteArray raw;
                if (!readAllBytes(fp, raw)) continue;
                const QString rel = root.relativeFilePath(fp);
                int rep = 0, skip = 0;
                QByteArray mutated;
                if (fp.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
                    bool hadBom = false;
                    const QByteArray clean = stripUtf8Bom(raw, &hadBom);
                    OJson doc = OJson::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
                    if (!doc.is_discarded()) {
                        processGodotJsonNode(doc, QStringLiteral("json"), rel, nullptr, &dict, rep, skip);
                        if (rep > 0) {
                            if (hadBom) mutated.append("\xEF\xBB\xBF", 3);
                            const std::string dumped = doc.dump(2);
                            mutated.append(dumped.data(), int(dumped.size()));
                        }
                    }
                } else {
                    processLoveLuaFile(raw, rel, nullptr, &dict, &mutated, rep, skip);
                }
                outReport.entriesSkipped += skip;
                if (rep > 0 && !mutated.isEmpty()) {
                    pending.push_back({fp, std::move(mutated)});
                    touched.append(fp);
                    outReport.entriesReplaced += rep;
                }
            }
            if (pending.isEmpty()) return true;

            QString err;
            if (!agt::backup::backupPaths(profile.gameDir, touched, &err)) {
                outReport.error = err;
                if (errorOut) *errorOut = err;
                return false;
            }
            for (const auto &w : pending) {
                if (!writeAtomicBytes(w.first, w.second, &err)) {
                    agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回 (LÖVE)"), QStringLiteral("Offline translation apply (LÖVE)"));
                    outReport.error = err;
                    if (errorOut) *errorOut = err;
                    return false;
                }
                ++outReport.filesModified;
            }
            agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回 (LÖVE)"), QStringLiteral("Offline translation apply (LÖVE)"));
            return true;
        }

        // 2. Standalone .love ZIP
        const QString lovePath = findStandaloneLoveZip(profile.gameDir);
        if (lovePath.isEmpty()) {
            outReport.error = QStringLiteral("No writable loose scripts or standalone .love archive found");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        QHash<QString, QByteArray> replacements;
        {
            agt::archive::ZipReader zip;
            QString openErr;
            if (!zip.openFile(lovePath, &openErr)) {
                outReport.error = openErr.isEmpty() ? QStringLiteral("Failed opening .love archive") : openErr;
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            for (const auto &e : zip.entries()) {
                if (cancelFlag.load()) {
                    outReport.error = QStringLiteral("Cancelled");
                    if (errorOut) *errorOut = outReport.error;
                    return false;
                }
                if (e.isDirectory || !isLoveTargetRelPath(e.name)) continue;
                QByteArray raw;
                if (!zip.readEntry(e, raw)) continue;
                int rep = 0, skip = 0;
                QByteArray mutated;
                if (e.name.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
                    bool hadBom = false;
                    const QByteArray clean = stripUtf8Bom(raw, &hadBom);
                    OJson doc = OJson::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
                    if (!doc.is_discarded()) {
                        processGodotJsonNode(doc, QStringLiteral("json"), e.name, nullptr, &dict, rep, skip);
                        if (rep > 0) {
                            if (hadBom) mutated.append("\xEF\xBB\xBF", 3);
                            const std::string dumped = doc.dump(2);
                            mutated.append(dumped.data(), int(dumped.size()));
                        }
                    }
                } else {
                    processLoveLuaFile(raw, e.name, nullptr, &dict, &mutated, rep, skip);
                }
                outReport.entriesSkipped += skip;
                if (rep > 0 && !mutated.isEmpty()) {
                    replacements.insert(e.name, std::move(mutated));
                    outReport.entriesReplaced += rep;
                }
            }
        } // Close ZipReader handle on lovePath BEFORE backup & atomic rebuild
        if (replacements.isEmpty()) return true;

        QString err;
        if (!agt::backup::backupPaths(profile.gameDir, {lovePath}, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }
        const bool ok = agt::archive::rebuildWithReplacements(lovePath, replacements, &err);
        agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回 (LÖVE)"), QStringLiteral("Offline translation apply (LÖVE)"));
        if (!ok) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }
        outReport.filesModified = 1;
        return true;
    }
};


} // namespace

const IOfflineTextCodec *love2dZipCodec()
{
    static const Love2dZipCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
