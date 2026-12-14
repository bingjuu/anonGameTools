// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"
#include "foundation/BackupStore.h"
#include "parsers/GameMakerDataWin.h"
#include "parsers/GodotPck.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace workshop::detail {
namespace {
bool isGodotLocalizationJsonPath(const QString &resPath)
{
    const QString low = resPath.toLower();
    if (!low.endsWith(QStringLiteral(".json"))) return false;
    if (low.startsWith(QStringLiteral("anims/"))
        || low.contains(QStringLiteral("/anims/"))
        || low.startsWith(QStringLiteral("stage/"))
        || low.startsWith(QStringLiteral("sounds/"))) {
        return false;
    }
    static constexpr const char *kHints[] = {
        "locale", "i18n", "lang", "localization", "translation", "text", "dialog", "story"
    };
    for (const char *h : kHints) {
        if (low.contains(QLatin1String(h))) return true;
    }
    const QString stem = QFileInfo(low).completeBaseName();
    static const QSet<QString> kLocaleStems = {
        QStringLiteral("en"), QStringLiteral("ja"), QStringLiteral("jp"),
        QStringLiteral("zh"), QStringLiteral("cn"), QStringLiteral("ko"),
        QStringLiteral("zh_cn"), QStringLiteral("zh_tw"), QStringLiteral("en_us"), QStringLiteral("ja_jp")
    };
    return kLocaleStems.contains(stem);
}


} // namespace

void processGodotJsonNode(OJson &node,
                          const QString &prefix,
                          const QString &relPath,
                          EntryCollector *collector,
                          const MToolDictionary *dict,
                          int &replaced,
                          int &skipped,
                          int depth)
{
    if (depth > 24) return;
    if (node.is_string()) {
        const QString src = toQString(node.get_ref<const std::string &>());
        if (!hasTranslatableContent(src) || looksLikeAssetOrCodeToken(src)) return;
        if (collector) collector->add(src, prefix, QStringLiteral("ui"), relPath);
        if (dict) {
            QString tr;
            if (dict->lookup(src, tr) && !tr.isEmpty() && tr != src) {
                node = toStdUtf8(tr);
                ++replaced;
            } else {
                ++skipped;
            }
        }
        return;
    }
    if (node.is_array()) {
        for (size_t i = 0; i < node.size(); ++i) {
            processGodotJsonNode(node[i], QStringLiteral("%1[%2]").arg(prefix).arg(i), relPath, collector, dict, replaced, skipped, depth + 1);
        }
        return;
    }
    if (node.is_object()) {
        for (auto it = node.begin(); it != node.end(); ++it) {
            const QString k = toQString(it.key());
            const QString kl = k.toLower();
            if (kl == QLatin1String("id") || kl == QLatin1String("key") || kl == QLatin1String("file")
                || kl == QLatin1String("path") || kl == QLatin1String("sprite") || kl == QLatin1String("image")
                || kl == QLatin1String("audio") || kl == QLatin1String("sound") || kl == QLatin1String("uid")) {
                continue;
            }
            processGodotJsonNode(it.value(), prefix + QLatin1Char('.') + k, relPath, collector, dict, replaced, skipped, depth + 1);
        }
    }
}

namespace {
bool processGodotPoText(const QByteArray &raw,
                        const QString &relPath,
                        EntryCollector *collector,
                        const MToolDictionary *dict,
                        QByteArray *outBytes,
                        int &replaced,
                        int &skipped)
{
    bool hadBom = false;
    const QByteArray clean = stripUtf8Bom(raw, &hadBom);
    const bool useCrlf = clean.contains("\r\n");
    const QString eol = useCrlf ? QStringLiteral("\r\n") : QStringLiteral("\n");
    QString text = QString::fromUtf8(clean);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QStringList lines = text.split(QLatin1Char('\n'));

    QStringList outLines;
    if (outBytes) outLines.reserve(lines.size());

    auto extractQuoted = [](const QString &s, QString &innerOut) -> bool {
        const QString tr = s.trimmed();
        if (tr.size() < 2 || tr.front() != QLatin1Char('"') || tr.back() != QLatin1Char('"')) return false;
        innerOut = unescapeCQuoted(tr.mid(1, tr.size() - 2));
        return true;
    };

    int entryIdx = 0;
    for (int i = 0; i < lines.size(); ) {
        const QString trimmed = lines[i].trimmed();
        if (trimmed.startsWith(QStringLiteral("msgid "))) {
            QString idVal;
            QString part;
            int idStart = i;
            if (extractQuoted(trimmed.mid(6), part)) idVal += part;
            ++i;
            while (i < lines.size() && lines[i].trimmed().startsWith(QLatin1Char('"'))) {
                if (extractQuoted(lines[i], part)) idVal += part;
                ++i;
            }
            if (outBytes) {
                for (int k = idStart; k < i; ++k) outLines.append(lines[k]);
            }
            if (i < lines.size() && lines[i].trimmed().startsWith(QStringLiteral("msgstr "))) {
                int strStart = i;
                QString strVal;
                if (extractQuoted(lines[i].trimmed().mid(7), part)) strVal += part;
                ++i;
                while (i < lines.size() && lines[i].trimmed().startsWith(QLatin1Char('"'))) {
                    if (extractQuoted(lines[i], part)) strVal += part;
                    ++i;
                }
                const QString sourceKey = !idVal.isEmpty() ? idVal : QString();
                if (!sourceKey.isEmpty() && hasTranslatableContent(sourceKey)) {
                    if (collector) {
                        collector->add(sourceKey, QStringLiteral("po#%1").arg(entryIdx), QStringLiteral("ui"), relPath);
                    }
                    bool wrote = false;
                    if (dict) {
                        QString tr;
                        if (dict->lookup(sourceKey, tr) && !tr.isEmpty() && tr != strVal) {
                            if (outBytes) outLines.append(QStringLiteral("msgstr \"%1\"").arg(escapeCQuoted(tr)));
                            ++replaced;
                            wrote = true;
                        } else {
                            ++skipped;
                        }
                    }
                    if (!wrote && outBytes) {
                        for (int k = strStart; k < i; ++k) outLines.append(lines[k]);
                    }
                } else if (outBytes) {
                    for (int k = strStart; k < i; ++k) outLines.append(lines[k]);
                }
                ++entryIdx;
                continue;
            }
            continue;
        }
        if (outBytes) outLines.append(lines[i]);
        ++i;
    }

    if (outBytes && replaced > 0) {
        QByteArray rebuilt;
        if (hadBom) rebuilt.append("\xEF\xBB\xBF", 3);
        rebuilt.append(outLines.join(eol).toUtf8());
        *outBytes = std::move(rebuilt);
    }
    return true;
}

QStringList parseCsvRow(const QString &line)
{
    QStringList cols;
    QString cur;
    bool inQuotes = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar c = line[i];
        if (inQuotes) {
            if (c == QLatin1Char('"')) {
                if (i + 1 < line.size() && line[i + 1] == QLatin1Char('"')) {
                    cur += QLatin1Char('"');
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                cur += c;
            }
        } else {
            if (c == QLatin1Char('"')) {
                inQuotes = true;
            } else if (c == QLatin1Char(',')) {
                cols.append(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
    }
    cols.append(cur);
    return cols;
}

QString formatCsvCell(const QString &val)
{
    if (val.contains(QLatin1Char(',')) || val.contains(QLatin1Char('"'))
        || val.contains(QLatin1Char('\n')) || val.contains(QLatin1Char('\r'))) {
        QString esc = val;
        esc.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + esc + QLatin1Char('"');
    }
    return val;
}

QStringList splitCsvRecords(const QString &text)
{
    QStringList records;
    QString cur;
    bool inQuotes = false;
    const int n = text.size();
    for (int i = 0; i < n; ++i) {
        const QChar c = text[i];
        if (inQuotes) {
            cur += c;
            if (c == QLatin1Char('"')) {
                if (i + 1 < n && text[i + 1] == QLatin1Char('"')) {
                    cur += text[++i];
                } else {
                    inQuotes = false;
                }
            }
        } else {
            if (c == QLatin1Char('"')) {
                inQuotes = true;
                cur += c;
            } else if (c == QLatin1Char('\n')) {
                records.append(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
    }
    records.append(cur);
    return records;
}

bool processGodotCsvText(const QByteArray &raw,
                         const QString &relPath,
                         EntryCollector *collector,
                         const MToolDictionary *dict,
                         QByteArray *outBytes,
                         int &replaced,
                         int &skipped)
{
    bool hadBom = false;
    const QByteArray clean = stripUtf8Bom(raw, &hadBom);
    const bool useCrlf = clean.contains("\r\n");
    const QString eol = useCrlf ? QStringLiteral("\r\n") : QStringLiteral("\n");
    QString text = QString::fromUtf8(clean);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QStringList lines = splitCsvRecords(text);
    if (lines.size() < 2) return true;

    QStringList outLines;
    if (outBytes) {
        outLines.reserve(lines.size());
        outLines.append(lines[0]); // keep header row intact
    }

    for (int r = 1; r < lines.size(); ++r) {
        const QString &line = lines[r];
        if (line.trimmed().isEmpty()) {
            if (outBytes) outLines.append(line);
            continue;
        }
        QStringList cols = parseCsvRow(line);
        bool rowChanged = false;
        const int startCol = (cols.size() >= 2) ? 1 : 0;
        for (int c = startCol; c < cols.size(); ++c) {
            const QString &val = cols[c];
            if (!hasTranslatableContent(val) || looksLikeAssetOrCodeToken(val)) continue;
            if (collector) {
                collector->add(val, QStringLiteral("csv:r%1:c%2").arg(r).arg(c), QStringLiteral("ui"), relPath);
            }
            if (dict) {
                QString tr;
                if (dict->lookup(val, tr) && !tr.isEmpty() && tr != val) {
                    cols[c] = tr;
                    rowChanged = true;
                    ++replaced;
                } else {
                    ++skipped;
                }
            }
        }
        if (outBytes) {
            if (rowChanged) {
                QStringList formatted;
                formatted.reserve(cols.size());
                for (const QString &cell : cols) formatted.append(formatCsvCell(cell));
                outLines.append(formatted.join(QLatin1Char(',')));
            } else {
                outLines.append(line);
            }
        }
    }

    if (outBytes && replaced > 0) {
        QByteArray rebuilt;
        if (hadBom) rebuilt.append("\xEF\xBB\xBF", 3);
        rebuilt.append(outLines.join(eol).toUtf8());
        *outBytes = std::move(rebuilt);
    }
    return true;
}

bool processGodotSceneResText(const QByteArray &raw,
                              const QString &relPath,
                              EntryCollector *collector,
                              const MToolDictionary *dict,
                              QByteArray *outBytes,
                              int &replaced,
                              int &skipped)
{
    bool hadBom = false;
    const QByteArray clean = stripUtf8Bom(raw, &hadBom);
    const QString text = QString::fromUtf8(clean);

    // Matches:
    // 1) Godot property assignments: text = "...", dialog_text = "...", tooltip_text = "...", title = "...", placeholder_text = "..."
    // 2) DialogueManager .tres dict entries: &"text": "...", "text": "...", &"character": "..."
    static const QRegularExpression kPropRe(QString::fromLatin1(
        R"RE((?:^\s*(?:text|dialog_text|tooltip_text|title|placeholder_text|caption)\s*=\s*|&?"(?:text|character)"\s*:\s*)"((?:\\.|[^"\\])*)")RE"),
        QRegularExpression::MultilineOption);

    QString rebuilt;
    int lastPos = 0;
    int matchIdx = 0;
    auto it = kPropRe.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString inner = m.captured(1);
        const QString val = unescapeCQuoted(inner);
        if (hasTranslatableContent(val) && !looksLikeAssetOrCodeToken(val)) {
            if (collector) {
                collector->add(val, QStringLiteral("tres#%1").arg(matchIdx), QStringLiteral("dialogue"), relPath);
            }
            if (dict) {
                QString tr;
                if (dict->lookup(val, tr) && !tr.isEmpty() && tr != val) {
                    if (outBytes) {
                        rebuilt += text.mid(lastPos, m.capturedStart(1) - lastPos);
                        rebuilt += escapeCQuoted(tr);
                        lastPos = m.capturedEnd(1);
                    }
                    ++replaced;
                } else {
                    ++skipped;
                }
            }
        }
        ++matchIdx;
    }

    if (outBytes && replaced > 0) {
        rebuilt += text.mid(lastPos);
        QByteArray bytes;
        if (hadBom) bytes.append("\xEF\xBB\xBF", 3);
        bytes.append(rebuilt.toUtf8());
        *outBytes = std::move(bytes);
    }
    return true;
}

struct GodotPackTarget {
    QString path;
    bool isEmbeddedExe = false;
};

GodotPackTarget findGodotPackTarget(const engine::EngineProfile &profile)
{
    const QDir dir(profile.gameDir);
    QStringList pcks = dir.entryList({QStringLiteral("*.pck")}, QDir::Files, QDir::Name);
    const QString exeStem = !profile.targetPath.isEmpty() ? QFileInfo(profile.targetPath).completeBaseName() : QString();
    // Prefer .pck matching the selected .exe stem
    for (const QString &fn : pcks) {
        if (!exeStem.isEmpty() && QFileInfo(fn).completeBaseName().compare(exeStem, Qt::CaseInsensitive) == 0) {
            const QString full = dir.filePath(fn);
            QFile f(full);
            if (f.open(QIODevice::ReadOnly) && f.read(4) == "GDPC") {
                return {full, false};
            }
        }
    }
    for (const QString &fn : pcks) {
        const QString full = dir.filePath(fn);
        QFile f(full);
        if (f.open(QIODevice::ReadOnly) && f.read(4) == "GDPC") {
            return {full, false};
        }
    }
    // Check embedded .exe trailer
    QStringList exes;
    if (!profile.targetPath.isEmpty() && profile.targetPath.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive)) {
        exes.append(profile.targetPath);
    }
    for (const QString &fn : dir.entryList({QStringLiteral("*.exe")}, QDir::Files, QDir::Name)) {
        const QString full = dir.filePath(fn);
        if (!exes.contains(full)) exes.append(full);
    }
    for (const QString &exe : exes) {
        QFile f(exe);
        if (f.open(QIODevice::ReadOnly) && f.size() >= 96 && f.seek(f.size() - 4) && f.read(4) == "GDPC") {
            return {exe, true};
        }
    }
    return {};
}

class GodotPckCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("godot-pck"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("Godot Engine (.pck)") : QStringLiteral("Godot Engine (.pck)");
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

        const GodotPackTarget target = findGodotPackTarget(profile);
        if (target.path.isEmpty()) {
            out.supportsDirectApply = false;
            out.applyDisabledReason = QStringLiteral(
                "未找到有效的 Godot .pck 或嵌入式 GDPC 包 / No valid Godot .pck or embedded GDPC pack found.");
            out.elapsedMs = timer.elapsed();
            return true;
        }

        parsers::godot::GodotPck pck;
        QString openErr;
        const auto st = parsers::godot::GodotPck::open(target.path, pck, &openErr);
        if (st == parsers::godot::PckStatus::EncryptedDirectory) {
            out.supportsDirectApply = false;
            out.applyDisabledReason = openErr;
            out.warnings.append(openErr);
            out.elapsedMs = timer.elapsed();
            return true;
        }
        if (st != parsers::godot::PckStatus::Ok) {
            out.supportsDirectApply = false;
            out.applyDisabledReason = openErr;
            out.warnings.append(openErr);
            out.elapsedMs = timer.elapsed();
            return true;
        }

        if (target.isEmbeddedExe) {
            out.supportsDirectApply = false;
            out.applyDisabledReason = QStringLiteral(
                "当前为单文件嵌入式 Godot .exe（无独立 .pck），仅支持只读提取；请改用原位文本钩子实时翻译 / "
                "Embedded single-exe Godot pack (read-only); use in-place live text hook for translation.");
        }

        EntryCollector collector(out);
        for (const auto &entry : pck.entries()) {
            if (cancelFlag.load()) return false;
            const QString low = entry.resPath.toLower();
            const bool isPo = low.endsWith(QStringLiteral(".po"));
            const bool isCsv = low.endsWith(QStringLiteral(".csv"));
            const bool isJson = isGodotLocalizationJsonPath(entry.resPath);
            const bool isScene = low.endsWith(QStringLiteral(".tscn")) || low.endsWith(QStringLiteral(".tres"));
            if (!isPo && !isCsv && !isJson && !isScene) continue;

            QByteArray raw;
            QString readErr;
            if (pck.readEntry(entry, raw, &readErr) != parsers::godot::PckStatus::Ok) {
                out.warnings.append(readErr);
                continue;
            }
            int dummyRep = 0, dummySkip = 0;
            if (isPo) {
                processGodotPoText(raw, entry.resPath, &collector, nullptr, nullptr, dummyRep, dummySkip);
            } else if (isCsv) {
                processGodotCsvText(raw, entry.resPath, &collector, nullptr, nullptr, dummyRep, dummySkip);
            } else if (isJson) {
                const QByteArray clean = stripUtf8Bom(raw);
                OJson doc = OJson::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
                if (!doc.is_discarded()) {
                    processGodotJsonNode(doc, QStringLiteral("json"), entry.resPath, &collector, nullptr, dummyRep, dummySkip);
                }
            } else if (isScene) {
                processGodotSceneResText(raw, entry.resPath, &collector, nullptr, nullptr, dummyRep, dummySkip);
            }
        }

        if (out.entries.isEmpty() && out.supportsDirectApply) {
            out.supportsDirectApply = false;
            out.applyDisabledReason = QStringLiteral(
                "未在 .pck 中发现可直接离线写回的明文 .po/.json/.csv/.tscn/.tres 文本，请改用原位文本钩子实时翻译 / "
                "No plaintext .po/.json/.csv/.tscn/.tres text found in .pck; use in-place live text hook instead.");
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
        const GodotPackTarget target = findGodotPackTarget(profile);
        if (target.path.isEmpty() || target.isEmbeddedExe) {
            outReport.error = QStringLiteral("No standalone writable Godot .pck found");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        parsers::godot::GodotPck pck;
        QString err;
        if (parsers::godot::GodotPck::open(target.path, pck, &err) != parsers::godot::PckStatus::Ok) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        QHash<QString, QByteArray> replacements;
        for (const auto &entry : pck.entries()) {
            if (cancelFlag.load()) {
                outReport.error = QStringLiteral("Cancelled");
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            const QString low = entry.resPath.toLower();
            const bool isPo = low.endsWith(QStringLiteral(".po"));
            const bool isCsv = low.endsWith(QStringLiteral(".csv"));
            const bool isJson = isGodotLocalizationJsonPath(entry.resPath);
            const bool isScene = low.endsWith(QStringLiteral(".tscn")) || low.endsWith(QStringLiteral(".tres"));
            if (!isPo && !isCsv && !isJson && !isScene) continue;

            QByteArray raw;
            if (pck.readEntry(entry, raw, nullptr) != parsers::godot::PckStatus::Ok) continue;

            int rep = 0, skip = 0;
            QByteArray mutated;
            if (isPo) {
                processGodotPoText(raw, entry.resPath, nullptr, &dict, &mutated, rep, skip);
            } else if (isCsv) {
                processGodotCsvText(raw, entry.resPath, nullptr, &dict, &mutated, rep, skip);
            } else if (isJson) {
                bool hadBom = false;
                const QByteArray clean = stripUtf8Bom(raw, &hadBom);
                OJson doc = OJson::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
                if (!doc.is_discarded()) {
                    processGodotJsonNode(doc, QStringLiteral("json"), entry.resPath, nullptr, &dict, rep, skip);
                    if (rep > 0) {
                        if (hadBom) mutated.append("\xEF\xBB\xBF", 3);
                        const std::string dumped = doc.dump(2);
                        mutated.append(dumped.data(), int(dumped.size()));
                    }
                }
            } else if (isScene) {
                processGodotSceneResText(raw, entry.resPath, nullptr, &dict, &mutated, rep, skip);
            }
            outReport.entriesSkipped += skip;
            if (rep > 0 && !mutated.isEmpty()) {
                replacements.insert(entry.resPath, std::move(mutated));
                outReport.entriesReplaced += rep;
            }
        }

        if (replacements.isEmpty()) return true;

        if (!agt::backup::backupPaths(profile.gameDir, {target.path}, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }
        const auto rst = parsers::godot::GodotPck::rebuildWithReplacements(target.path, target.path, replacements, cancelFlag, &err);
        agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回 (Godot PCK)"), QStringLiteral("Offline translation apply (Godot PCK)"));
        if (rst != parsers::godot::PckStatus::Ok) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }
        outReport.filesModified = 1;
        return true;
    }
};

// =========================================================================
// Codec 9: GameMakerDataWinCodec (IFF FORM/STRG Append-Tail 128B-Aligned Rewriter)
// =========================================================================

QString findGameMakerDataPath(const QString &gameDir)
{
    const QDir dir(gameDir);
    if (dir.exists(QStringLiteral("data.win"))) return dir.filePath(QStringLiteral("data.win"));
    if (dir.exists(QStringLiteral("game.unx"))) return dir.filePath(QStringLiteral("game.unx"));
    return {};
}

class GameMakerDataWinCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("gamemaker-datawin"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("GameMaker (data.win)") : QStringLiteral("GameMaker (data.win)");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        return matchesOfflineCodec(profile, codecId()) && !findGameMakerDataPath(profile.gameDir).isEmpty();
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

        const QString dataPath = findGameMakerDataPath(profile.gameDir);
        if (dataPath.isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("GameMaker data.win not found");
            return false;
        }

        QVector<parsers::gamemaker::StrgEntry> entries;
        parsers::gamemaker::DataWinStatus st = parsers::gamemaker::DataWinStatus::Ok;
        QString err;
        if (!parsers::gamemaker::extractStrgEntries(dataPath, entries, &st, &err)) {
            if (errorOut) *errorOut = err;
            return false;
        }

        EntryCollector collector(out);
        const QString fileName = QFileInfo(dataPath).fileName();
        for (const auto &e : entries) {
            if (cancelFlag.load()) {
                if (errorOut) *errorOut = QStringLiteral("Cancelled");
                return false;
            }
            if (!e.translatable) continue;
            collector.add(e.text, QStringLiteral("STRG[%1]").arg(e.index), QStringLiteral("dialogue"), fileName);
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
        const QString dataPath = findGameMakerDataPath(profile.gameDir);
        if (dataPath.isEmpty()) {
            outReport.error = QStringLiteral("GameMaker data.win not found");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        QVector<parsers::gamemaker::StrgEntry> entries;
        parsers::gamemaker::DataWinStatus st = parsers::gamemaker::DataWinStatus::Ok;
        QString err;
        if (!parsers::gamemaker::extractStrgEntries(dataPath, entries, &st, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        QHash<uint32_t, QString> indexTranslations;
        for (const auto &e : entries) {
            if (cancelFlag.load()) {
                outReport.error = QStringLiteral("Cancelled");
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            if (!e.translatable) continue;
            QString tr;
            if (dict.lookup(e.text, tr) && !tr.isEmpty() && tr != e.text) {
                indexTranslations.insert(e.index, tr);
            } else {
                ++outReport.entriesSkipped;
            }
        }

        if (indexTranslations.isEmpty()) return true;

        if (!agt::backup::backupPaths(profile.gameDir, {dataPath}, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        int replaced = 0;
        const bool ok = parsers::gamemaker::rewriteDataWinAppendTail(
            dataPath, dataPath, indexTranslations, &replaced, &st, &err);
        agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回 (GameMaker)"), QStringLiteral("Offline translation apply (GameMaker)"));
        if (!ok) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }
        outReport.filesModified = (replaced > 0) ? 1 : 0;
        outReport.entriesReplaced = replaced;
        return true;
    }
};


} // namespace

const IOfflineTextCodec *godotPckCodec()
{
    static const GodotPckCodec kInstance;
    return &kInstance;
}

const IOfflineTextCodec *gameMakerDataWinCodec()
{
    static const GameMakerDataWinCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
