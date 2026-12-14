// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"
#include "foundation/BackupStore.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <cstring>

namespace workshop::detail {
namespace {
// Codec 4: TyranoKsCodec (Loose .ks + Read-only Electron app.asar)
// =========================================================================

struct AsarKsEntry {
    QString path;
    uint64_t offset = 0;
    uint64_t size = 0;
};

void collectAsarKsEntriesRec(const Json &node,
                             const QString &prefix,
                             uint64_t baseOffset,
                             uint64_t fileSize,
                             QVector<AsarKsEntry> &out,
                             int depth = 0)
{
    if (depth > 32 || !node.is_object() || out.size() >= 10000) return;
    const auto fit = node.find("files");
    if (fit == node.end() || !fit->is_object()) return;
    for (auto it = fit->begin(); it != fit->end(); ++it) {
        const QString name = QString::fromUtf8(it.key().data(), int(it.key().size()));
        const QString rel = prefix.isEmpty() ? name : (prefix + QLatin1Char('/') + name);
        const Json &val = it.value();
        if (!val.is_object()) continue;
        if (val.contains("files")) {
            collectAsarKsEntriesRec(val, rel, baseOffset, fileSize, out, depth + 1);
        } else if (rel.endsWith(QStringLiteral(".ks"), Qt::CaseInsensitive)) {
            if (val.contains("unpacked") && val["unpacked"].is_boolean() && val["unpacked"].get<bool>()) continue;
            uint64_t sz = 0;
            if (val.contains("size") && val["size"].is_number_unsigned()) sz = val["size"].get<uint64_t>();
            if (sz > 16u * 1024u * 1024u) continue;
            uint64_t off = 0;
            bool okOff = false;
            if (val.contains("offset")) {
                if (val["offset"].is_string()) {
                    bool ok = false;
                    const QString s = QString::fromStdString(val["offset"].get<std::string>()).trimmed();
                    if (!s.startsWith(QLatin1Char('-'))) { off = s.toULongLong(&ok); okOff = ok; }
                } else if (val["offset"].is_number_unsigned()) {
                    off = val["offset"].get<uint64_t>();
                    okOff = true;
                }
            }
            if (sz > 0 && !okOff) continue;
            if (baseOffset > fileSize) continue;
            const uint64_t avail = fileSize - baseOffset;
            if (off > avail || sz > avail - off) continue;
            out.push_back(AsarKsEntry{rel, baseOffset + off, sz});
        }
    }
}

bool readAsarKsDirectory(const QString &asarPath, QVector<AsarKsEntry> &outEntries, QString *errOut = nullptr)
{
    QFile f(asarPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Failed to open ASAR: %1").arg(f.errorString());
        return false;
    }
    const qint64 signedSz = f.size();
    if (signedSz < 16) return false;
    const uint64_t fileSize = uint64_t(signedSz);
    uint8_t hdr[16] = {};
    if (f.read(reinterpret_cast<char *>(hdr), 16) != 16) return false;
    auto u32 = [&](int off) -> uint32_t {
        return uint32_t(hdr[off]) | (uint32_t(hdr[off + 1]) << 8)
             | (uint32_t(hdr[off + 2]) << 16) | (uint32_t(hdr[off + 3]) << 24);
    };
    const uint32_t sizeField = u32(0);
    const uint32_t headerPickleSize = u32(4);
    const uint32_t innerPickleSize = u32(8);
    const uint32_t jsonLen = u32(12);
    const uint64_t baseOffset = 8ULL + uint64_t(headerPickleSize);
    if (sizeField != 4u || headerPickleSize < innerPickleSize || innerPickleSize < jsonLen
        || jsonLen == 0 || jsonLen > 64u * 1024u * 1024u || baseOffset > fileSize || 16ULL + jsonLen > fileSize) {
        return false;
    }
    const QByteArray jsonBytes = f.read(jsonLen);
    if (uint32_t(jsonBytes.size()) != jsonLen) return false;
    const Json header = Json::parse(jsonBytes.constData(), jsonBytes.constData() + jsonBytes.size(), nullptr, false);
    if (header.is_discarded() || !header.is_object()) return false;
    collectAsarKsEntriesRec(header, {}, baseOffset, fileSize, outEntries);
    return !outEntries.isEmpty();
}

QString locateTyranoLooseScenarioDir(const QString &gameDir)
{
    const QDir root(gameDir);
    if (QDir(root.filePath(QStringLiteral("data/scenario"))).exists()) {
        return root.filePath(QStringLiteral("data/scenario"));
    }
    if (QDir(root.filePath(QStringLiteral("resources/app/data/scenario"))).exists()) {
        return root.filePath(QStringLiteral("resources/app/data/scenario"));
    }
    return {};
}

// Processes one .ks file preserving BOM & CRLF/LF. Returns true if modified during apply().
bool processTyranoKsFile(const QString &relPath,
                         const QByteArray &rawBytes,
                         EntryCollector *collector,
                         const MToolDictionary *dict,
                         QByteArray &outBytes,
                         int &replaced,
                         int &skipped)
{
    bool hadBom = false;
    const QByteArray clean = stripUtf8Bom(rawBytes, &hadBom);
    const QString text = QString::fromUtf8(clean);
    const bool useCrlf = text.contains(QStringLiteral("\r\n"));
    const QString eol = useCrlf ? QStringLiteral("\r\n") : QStringLiteral("\n");

    QStringList lines;
    {
        int start = 0;
        while (start <= text.size()) {
            int nl = text.indexOf(QLatin1Char('\n'), start);
            if (nl < 0) {
                lines.append(text.mid(start));
                break;
            }
            int end = nl;
            if (end > start && text[end - 1] == QLatin1Char('\r')) --end;
            lines.append(text.mid(start, end - start));
            start = nl + 1;
        }
    }
    // Note: if original text ended with newline, split produces a trailing empty line which rejoins cleanly with eol!

    static const QRegularExpression kTextAttrRe(
        QString::fromLatin1(R"RE(\btext\s*=\s*("([^"]*)"|'([^']*)'))RE"),
        QRegularExpression::CaseInsensitiveOption);

    bool inRawBlock = false;
    QString rawBlockEnd;
    bool fileModified = false;

    auto processTagDisplayText = [&](QString &tagContent, int lineNum, int tagNum) -> bool {
        const QString trimmed = tagContent.trimmed();
        int sp = 0;
        while (sp < trimmed.size() && !trimmed[sp].isSpace()) ++sp;
        const QString cmd = trimmed.left(sp).toLower();
        if (cmd != QStringLiteral("glink") && cmd != QStringLiteral("ptext")) return false;

        auto m = kTextAttrRe.match(tagContent);
        if (!m.hasMatch()) return false;
        const bool singleQuoted = m.captured(2).isNull();
        const int valGroup = singleQuoted ? 3 : 2;
        const QChar delim = singleQuoted ? QLatin1Char('\'') : QLatin1Char('"');
        const QChar altDelim = singleQuoted ? QLatin1Char('"') : QLatin1Char('\'');
        const QString val = m.captured(valGroup);
        if (!hasTranslatableContent(val)) return false;

        const QString ctx = QStringLiteral("%1:L%2:%3#%4").arg(relPath).arg(lineNum).arg(cmd).arg(tagNum);
        if (collector) collector->add(val, ctx, cmd == QStringLiteral("glink") ? QStringLiteral("choice") : QStringLiteral("ui"), relPath);
        if (dict) {
            QString tr;
            if (dict->lookup(val, tr) && !tr.isEmpty() && tr != val) {
                QString safeTr = tr;
                safeTr.replace(delim, altDelim);
                tagContent.replace(m.capturedStart(valGroup), m.capturedLength(valGroup), safeTr);
                ++replaced;
                return true;
            } else {
                ++skipped;
            }
        }
        return false;
    };

    for (int li = 0; li < lines.size(); ++li) {
        QString &line = lines[li];
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) continue;

        if (inRawBlock) {
            const QString lower = trimmed.toLower();
            if (lower.contains(rawBlockEnd)) {
                inRawBlock = false;
                rawBlockEnd.clear();
            }
            continue;
        }

        if (trimmed.startsWith(QLatin1Char(';')) || trimmed.startsWith(QLatin1Char('*'))) {
            continue;
        }

        const QString lowerTrim = trimmed.toLower();
        if (lowerTrim == QStringLiteral("[iscript]") || lowerTrim == QStringLiteral("@iscript")) {
            inRawBlock = true; rawBlockEnd = QStringLiteral("endscript"); continue;
        }
        if (lowerTrim == QStringLiteral("[html]") || lowerTrim == QStringLiteral("@html")) {
            inRawBlock = true; rawBlockEnd = QStringLiteral("endhtml"); continue;
        }
        if (lowerTrim.startsWith(QStringLiteral("[macro")) || lowerTrim.startsWith(QStringLiteral("@macro"))) {
            if (!lowerTrim.contains(QStringLiteral("endmacro"))) {
                inRawBlock = true; rawBlockEnd = QStringLiteral("endmacro");
            }
            continue;
        }

        // #SpeakerName
        if (trimmed.startsWith(QLatin1Char('#'))) {
            const int hashPos = line.indexOf(QLatin1Char('#'));
            const QString speaker = line.mid(hashPos + 1).trimmed();
            if (hasTranslatableContent(speaker)) {
                if (collector) collector->add(speaker, QStringLiteral("%1:L%2:speaker").arg(relPath).arg(li + 1),
                                              QStringLiteral("name"), relPath);
                if (dict) {
                    QString tr;
                    if (dict->lookup(speaker, tr) && !tr.isEmpty() && tr != speaker) {
                        line = line.left(hashPos + 1) + tr;
                        fileModified = true;
                        ++replaced;
                    } else {
                        ++skipped;
                    }
                }
            }
            continue;
        }

        // @command line: only check @glink / @ptext text="..."
        if (trimmed.startsWith(QLatin1Char('@'))) {
            const int atPos = line.indexOf(QLatin1Char('@'));
            QString rest = line.mid(atPos + 1);
            if (processTagDisplayText(rest, li + 1, 0)) {
                line = line.left(atPos + 1) + rest;
                fileModified = true;
            }
            continue;
        }

        // Dialogue/mixed line: split into [tag] tokens and visible text segments between tags
        QString rebuilt;
        if (dict) rebuilt.reserve(line.size() + 16);
        bool lineChanged = false;
        int pos = 0;
        int segIdx = 0;
        const int len = line.size();
        while (pos < len) {
            if (line[pos] == QLatin1Char('[')) {
                // Find matching ']' respecting quotes
                int p = pos + 1;
                QChar qch;
                while (p < len) {
                    if (!qch.isNull()) {
                        if (line[p] == qch) qch = QChar();
                    } else {
                        if (line[p] == QLatin1Char('"') || line[p] == QLatin1Char('\'')) qch = line[p];
                        else if (line[p] == QLatin1Char(']')) break;
                    }
                    ++p;
                }
                if (p < len && line[p] == QLatin1Char(']')) {
                    QString tagInner = line.mid(pos + 1, p - pos - 1);
                    const QString tagLower = tagInner.trimmed().toLower();
                    QString inlineEndToken;
                    if (tagLower == QStringLiteral("iscript")) inlineEndToken = QStringLiteral("endscript");
                    else if (tagLower == QStringLiteral("html")) inlineEndToken = QStringLiteral("endhtml");
                    else if (tagLower == QStringLiteral("macro") || tagLower.startsWith(QStringLiteral("macro "))
                             || tagLower.startsWith(QStringLiteral("macro\t"))) {
                        inlineEndToken = QStringLiteral("endmacro");
                    }
                    if (!inlineEndToken.isEmpty()) {
                        const QString closeBracket = QStringLiteral("[%1]").arg(inlineEndToken);
                        const int endPos = line.indexOf(closeBracket, p + 1, Qt::CaseInsensitive);
                        if (endPos >= 0) {
                            const int afterClose = endPos + closeBracket.size();
                            if (dict) rebuilt += line.mid(pos, afterClose - pos);
                            pos = afterClose;
                            continue;
                        }
                        if (dict) rebuilt += line.mid(pos);
                        inRawBlock = true;
                        rawBlockEnd = inlineEndToken;
                        break;
                    }
                    if (processTagDisplayText(tagInner, li + 1, segIdx++)) {
                        lineChanged = true;
                    }
                    if (dict) {
                        rebuilt += QLatin1Char('[');
                        rebuilt += tagInner;
                        rebuilt += QLatin1Char(']');
                    }
                    pos = p + 1;
                    continue;
                }
            }

            // Visible text run until next '[' (if current char is an unclosed '[', advance past it so loop always progresses)
            int nextTag = line.indexOf(QLatin1Char('['), pos + (line[pos] == QLatin1Char('[') ? 1 : 0));
            if (nextTag < 0) nextTag = len;
            const QString run = line.mid(pos, nextTag - pos);
            int lead = 0;
            while (lead < run.size() && run[lead].isSpace()) ++lead;
            int trail = run.size();
            while (trail > lead && run[trail - 1].isSpace()) --trail;
            const QString core = run.mid(lead, trail - lead);
            if (hasTranslatableContent(core)) {
                if (collector) {
                    collector->add(core, QStringLiteral("%1:L%2#%3").arg(relPath).arg(li + 1).arg(segIdx++),
                                   QStringLiteral("dialogue"), relPath);
                }
                if (dict) {
                    QString tr;
                    if (dict->lookup(core, tr) && !tr.isEmpty() && tr != core) {
                        rebuilt += run.left(lead);
                        rebuilt += tr;
                        rebuilt += run.mid(trail);
                        lineChanged = true;
                        ++replaced;
                    } else {
                        rebuilt += run;
                        ++skipped;
                    }
                }
            } else if (dict) {
                rebuilt += run;
            }
            pos = nextTag;
        }
        if (lineChanged) {
            line = rebuilt;
            fileModified = true;
        }
    }

    if (dict && fileModified) {
        outBytes.clear();
        if (hadBom) outBytes.append("\xEF\xBB\xBF", 3);
        outBytes.append(lines.join(eol).toUtf8());
    }
    return fileModified;
}

class TyranoKsCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("tyrano-ks"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("TyranoBuilder 脚本 (.ks)") : QStringLiteral("TyranoBuilder Script (.ks)");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        const auto *desc = agt::detect::findEngineDescriptor(profile.kind);
        if (!desc || !desc->offlineCodecKey || QLatin1String(desc->offlineCodecKey) != codecId()) {
            return false;
        }
        if (QLatin1String(desc->gameDataKey) == QLatin1String("electron-asar")) {
            const QString asarPath = QDir(profile.gameDir).filePath(QStringLiteral("resources/app.asar"));
            if (QFileInfo::exists(asarPath)) {
                QVector<AsarKsEntry> entries;
                return readAsarKsDirectory(asarPath, entries);
            }
            return false;
        }
        return true;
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

        EntryCollector collector(out);
        const QDir root(profile.gameDir);
        const QString looseDir = locateTyranoLooseScenarioDir(profile.gameDir);
        if (!looseDir.isEmpty()) {
            out.supportsDirectApply = true;
            QStringList ksFiles;
            QDirIterator it(looseDir, {QStringLiteral("*.ks")}, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) ksFiles.append(it.next());
            std::sort(ksFiles.begin(), ksFiles.end());

            for (const QString &fp : ksFiles) {
                if (cancelFlag.load()) {
                    if (errorOut) *errorOut = QStringLiteral("Cancelled");
                    return false;
                }
                QByteArray raw;
                if (!readAllBytes(fp, raw)) continue;
                QByteArray dummy;
                int replaced = 0, skipped = 0;
                processTyranoKsFile(root.relativeFilePath(fp), raw, &collector, nullptr, dummy, replaced, skipped);
            }
            out.elapsedMs = timer.elapsed();
            return true;
        }

        // Packed Electron app.asar (read-only extract)
        const QString asarPath = root.filePath(QStringLiteral("resources/app.asar"));
        QVector<AsarKsEntry> entries;
        if (!QFileInfo::exists(asarPath) || !readAsarKsDirectory(asarPath, entries)) {
            if (errorOut) *errorOut = QStringLiteral("No Tyrano .ks scenario files found");
            return false;
        }
        out.supportsDirectApply = false;
        out.applyDisabledReason = QStringLiteral("当前 Tyrano 游戏脚本打包在 resources/app.asar 中，仅支持提取并导出词典供实时翻译使用（不改写 app.asar）。 / Scenarios are packed in resources/app.asar; read-only extraction & dictionary export only.");

        QFile f(asarPath);
        if (!f.open(QIODevice::ReadOnly)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to open app.asar: %1").arg(f.errorString());
            return false;
        }
        for (const auto &e : entries) {
            if (cancelFlag.load()) {
                if (errorOut) *errorOut = QStringLiteral("Cancelled");
                return false;
            }
            if (!f.seek(qint64(e.offset))) continue;
            const QByteArray raw = f.read(qint64(e.size));
            if (uint64_t(raw.size()) != e.size) continue;
            QByteArray dummy;
            int replaced = 0, skipped = 0;
            processTyranoKsFile(e.path, raw, &collector, nullptr, dummy, replaced, skipped);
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
        const QString looseDir = locateTyranoLooseScenarioDir(profile.gameDir);
        if (looseDir.isEmpty()) {
            outReport.error = QStringLiteral("Direct apply is disabled for app.asar-packed Tyrano games; export ManualTransFile.json instead.");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        const QDir root(profile.gameDir);
        QStringList ksFiles;
        QDirIterator it(looseDir, {QStringLiteral("*.ks")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) ksFiles.append(it.next());
        std::sort(ksFiles.begin(), ksFiles.end());

        QVector<QPair<QString, QByteArray>> pendingWrites;
        QStringList touchedPaths;
        for (const QString &fp : ksFiles) {
            if (cancelFlag.load()) {
                outReport.error = QStringLiteral("Cancelled");
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            QByteArray raw;
            if (!readAllBytes(fp, raw)) continue;
            QByteArray outBytes;
            int replaced = 0, skipped = 0;
            const bool changed = processTyranoKsFile(root.relativeFilePath(fp), raw, nullptr, &dict, outBytes, replaced, skipped);
            outReport.entriesSkipped += skipped;
            if (changed) {
                pendingWrites.push_back({fp, std::move(outBytes)});
                touchedPaths.append(fp);
                outReport.entriesReplaced += replaced;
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
};


} // namespace

const IOfflineTextCodec *tyranoKsCodec()
{
    static const TyranoKsCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
