// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "OfflineCodecHelpers.h"
#include "Deployment.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>

namespace workshop::detail {
namespace {
// Codec 1: MvMzJsonCodec (RPG Maker MV / MZ)
// =========================================================================

QString locateMvMzDataDir(const QString &gameDir)
{
    const QDir root(gameDir);
    if (QDir(root.filePath(QStringLiteral("www/data"))).exists()) {
        return root.filePath(QStringLiteral("www/data"));
    }
    if (QDir(root.filePath(QStringLiteral("data"))).exists()) {
        return root.filePath(QStringLiteral("data"));
    }
    return {};
}

bool unescapeJsStringLiteral(const QString &quoted, QString &outVal, QChar &quoteChar)
{
    if (quoted.size() < 2) return false;
    quoteChar = quoted.front();
    if ((quoteChar != QLatin1Char('"') && quoteChar != QLatin1Char('\'')) || quoted.back() != quoteChar) {
        return false;
    }
    outVal.clear();
    outVal.reserve(quoted.size() - 2);
    for (int i = 1; i + 1 < quoted.size(); ++i) {
        const QChar c = quoted[i];
        if (c == QLatin1Char('\\') && i + 2 < quoted.size()) {
            const QChar nxt = quoted[++i];
            switch (nxt.unicode()) {
            case 'n': outVal += QLatin1Char('\n'); break;
            case 'r': outVal += QLatin1Char('\r'); break;
            case 't': outVal += QLatin1Char('\t'); break;
            case '\\': outVal += QLatin1Char('\\'); break;
            case '"': outVal += QLatin1Char('"'); break;
            case '\'': outVal += QLatin1Char('\''); break;
            default:
                outVal += QLatin1Char('\\');
                outVal += nxt;
                break;
            }
        } else {
            outVal += c;
        }
    }
    return true;
}

QString escapeJsStringLiteral(const QString &val, QChar quoteChar)
{
    QString out;
    out.reserve(val.size() + 8);
    out += quoteChar;
    for (const QChar c : val) {
        if (c == QLatin1Char('\\')) out += QStringLiteral("\\\\");
        else if (c == quoteChar) { out += QLatin1Char('\\'); out += quoteChar; }
        else if (c == QLatin1Char('\n')) out += QStringLiteral("\\n");
        else if (c == QLatin1Char('\r')) out += QStringLiteral("\\r");
        else if (c == QLatin1Char('\t')) out += QStringLiteral("\\t");
        else out += c;
    }
    out += quoteChar;
    return out;
}

class MvMzJsonCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("mvmz-json"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("RPG Maker MV/MZ JSON") : QStringLiteral("RPG Maker MV/MZ JSON");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        return (profile.kind == engine::EngineKind::RpgMakerMv || profile.kind == engine::EngineKind::RpgMakerMz)
               && !locateMvMzDataDir(profile.gameDir).isEmpty();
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

        const QString dataDirPath = locateMvMzDataDir(profile.gameDir);
        if (dataDirPath.isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("RPG Maker MV/MZ data directory not found");
            return false;
        }

        EntryCollector collector(out);
        const QDir root(profile.gameDir);
        const QStringList files = collectTargetJsonFiles(dataDirPath);
        for (const QString &fullPath : files) {
            if (cancelFlag.load()) {
                if (errorOut) *errorOut = QStringLiteral("Cancelled");
                return false;
            }
            QByteArray raw;
            if (!readAllBytes(fullPath, raw)) continue;
            const QByteArray clean = stripUtf8Bom(raw);
            OJson doc = OJson::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
            if (doc.is_discarded()) {
                out.warnings.append(QStringLiteral("Malformed JSON skipped: %1").arg(root.relativeFilePath(fullPath)));
                continue;
            }
            const QString fileName = QFileInfo(fullPath).fileName();
            const QString relPath = root.relativeFilePath(fullPath);
            int replaced = 0;
            int skipped = 0;
            processJsonFile(fileName, relPath, doc, &collector, nullptr, replaced, skipped);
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
        const QString dataDirPath = locateMvMzDataDir(profile.gameDir);
        if (dataDirPath.isEmpty()) {
            outReport.error = QStringLiteral("RPG Maker MV/MZ data directory not found");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        const QDir root(profile.gameDir);
        const QStringList files = collectTargetJsonFiles(dataDirPath);
        QVector<QPair<QString, QByteArray>> pendingWrites;
        QStringList touchedPaths;

        for (const QString &fullPath : files) {
            if (cancelFlag.load()) {
                outReport.error = QStringLiteral("Cancelled");
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            QByteArray raw;
            if (!readAllBytes(fullPath, raw)) continue;
            const QByteArray clean = stripUtf8Bom(raw);
            OJson doc = OJson::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
            if (doc.is_discarded()) {
                outReport.warnings.append(QStringLiteral("Malformed JSON skipped: %1").arg(root.relativeFilePath(fullPath)));
                continue;
            }
            const QString fileName = QFileInfo(fullPath).fileName();
            const QString relPath = root.relativeFilePath(fullPath);
            int replaced = 0;
            int skipped = 0;
            processJsonFile(fileName, relPath, doc, nullptr, &dict, replaced, skipped);
            outReport.entriesSkipped += skipped;
            if (replaced > 0) {
                const std::string dumped = doc.dump();
                pendingWrites.push_back({fullPath, QByteArray(dumped.data(), int(dumped.size()))});
                touchedPaths.append(fullPath);
                outReport.entriesReplaced += replaced;
            }
        }

        if (pendingWrites.isEmpty()) {
            return true;
        }

        QString err;
        if (!deployment::backupPaths(profile.gameDir, touchedPaths, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        for (const auto &w : pendingWrites) {
            if (!writeAtomicBytes(w.first, w.second, &err)) {
                deployment::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
                outReport.error = err;
                if (errorOut) *errorOut = err;
                return false;
            }
            ++outReport.filesModified;
        }

        deployment::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
        return true;
    }

private:
    static QStringList collectTargetJsonFiles(const QString &dataDirPath)
    {
        static const QStringList kFixedNames = {
            QStringLiteral("System.json"),
            QStringLiteral("Actors.json"),
            QStringLiteral("Classes.json"),
            QStringLiteral("Skills.json"),
            QStringLiteral("Items.json"),
            QStringLiteral("Weapons.json"),
            QStringLiteral("Armors.json"),
            QStringLiteral("Enemies.json"),
            QStringLiteral("States.json"),
            QStringLiteral("MapInfos.json"),
            QStringLiteral("CommonEvents.json"),
            QStringLiteral("Troops.json"),
        };
        const QDir dir(dataDirPath);
        QStringList result;
        for (const QString &fn : kFixedNames) {
            const QString p = dir.filePath(fn);
            if (QFileInfo::exists(p)) result.append(p);
        }
        static const QRegularExpression kMapRe(QStringLiteral("^Map\\d+\\.json$"), QRegularExpression::CaseInsensitiveOption);
        QStringList mapFiles = dir.entryList({QStringLiteral("Map*.json")}, QDir::Files, QDir::Name);
        for (const QString &fn : mapFiles) {
            if (kMapRe.match(fn).hasMatch()) {
                result.append(dir.filePath(fn));
            }
        }
        return result;
    }

    static void visitString(OJson &node,
                            const QString &ctxKey,
                            const QString &category,
                            const QString &relPath,
                            EntryCollector *collector,
                            const MToolDictionary *dict,
                            int &replaced,
                            int &skipped)
    {
        if (!node.is_string()) return;
        const QString src = toQString(node.get_ref<const std::string &>());
        if (!hasTranslatableContent(src)) return;
        if (collector) {
            collector->add(src, ctxKey, category, relPath);
        }
        if (dict) {
            QString tr;
            if (dict->lookup(src, tr) && !tr.isEmpty() && tr != src) {
                node = toStdUtf8(tr);
                ++replaced;
            } else {
                ++skipped;
            }
        }
    }

    static void visitStringArray(OJson &arr,
                                 const QString &prefix,
                                 const QString &category,
                                 const QString &relPath,
                                 EntryCollector *collector,
                                 const MToolDictionary *dict,
                                 int &replaced,
                                 int &skipped)
    {
        if (!arr.is_array()) return;
        for (size_t i = 0; i < arr.size(); ++i) {
            visitString(arr[i], QStringLiteral("%1[%2]").arg(prefix).arg(i), category, relPath, collector, dict, replaced, skipped);
        }
    }

    static void visitEventList(OJson &list,
                               const QString &prefix,
                               const QString &relPath,
                               EntryCollector *collector,
                               const MToolDictionary *dict,
                               int &replaced,
                               int &skipped)
    {
        if (!list.is_array()) return;
        static const QRegularExpression kMsgAddRe(
            QString::fromLatin1(R"RE(\$gameMessage\.add\s*\(\s*("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')\s*\))RE"));

        const size_t n = list.size();
        for (size_t i = 0; i < n; ) {
            OJson &cmd = list[i];
            if (!cmd.is_object() || !cmd.contains("code") || !cmd["code"].is_number_integer()
                || !cmd.contains("parameters") || !cmd["parameters"].is_array()) {
                ++i;
                continue;
            }
            const int code = cmd["code"].get<int>();
            OJson &params = cmd["parameters"];

            if (code == 401 || code == 405) {
                // Group consecutive 401 / 405 commands
                size_t j = i;
                QStringList blockLines;
                while (j < n && list[j].is_object() && list[j].contains("code")
                       && list[j]["code"].is_number_integer() && list[j]["code"].get<int>() == code
                       && list[j].contains("parameters") && list[j]["parameters"].is_array()
                       && !list[j]["parameters"].empty() && list[j]["parameters"][0].is_string()) {
                    blockLines.append(toQString(list[j]["parameters"][0].get_ref<const std::string &>()));
                    ++j;
                }
                const int blockLen = int(j - i);
                if (blockLen == 0) {
                    ++i;
                    continue;
                }
                if (collector) {
                    for (int k = 0; k < blockLen; ++k) {
                        collector->add(blockLines[k],
                                       QStringLiteral("%1:c%2#%3").arg(prefix).arg(code).arg(i + size_t(k)),
                                       QStringLiteral("dialogue"), relPath);
                    }
                }
                if (dict) {
                    bool blockMatched = false;
                    if (blockLen > 1) {
                        const QString joined = blockLines.join(QLatin1Char('\n'));
                        QString trBlock;
                        if (hasTranslatableContent(joined) && dict->lookup(joined, trBlock)
                            && !trBlock.isEmpty() && trBlock != joined) {
                            const QStringList trLines = splitTranslatedBlock(trBlock, blockLen);
                            for (int k = 0; k < blockLen; ++k) {
                                list[i + size_t(k)]["parameters"][0] = toStdUtf8(trLines[k]);
                            }
                            replaced += blockLen;
                            blockMatched = true;
                        }
                    }
                    if (!blockMatched) {
                        for (int k = 0; k < blockLen; ++k) {
                            visitString(list[i + size_t(k)]["parameters"][0],
                                        QStringLiteral("%1:c%2#%3").arg(prefix).arg(code).arg(i + size_t(k)),
                                        QStringLiteral("dialogue"), relPath, nullptr, dict, replaced, skipped);
                        }
                    }
                }
                i = j;
                continue;
            }

            if (code == 101) {
                // MZ speaker name at parameters[4]; NEVER touch parameters[0] (face image)
                if (params.size() > 4 && params[4].is_string()) {
                    visitString(params[4], QStringLiteral("%1:c101#%2").arg(prefix).arg(i),
                                QStringLiteral("name"), relPath, collector, dict, replaced, skipped);
                }
            } else if (code == 102) {
                if (!params.empty() && params[0].is_array()) {
                    visitStringArray(params[0], QStringLiteral("%1:c102#%2").arg(prefix).arg(i),
                                     QStringLiteral("choice"), relPath, collector, dict, replaced, skipped);
                }
            } else if (code == 402) {
                if (params.size() > 1 && params[1].is_string()) {
                    visitString(params[1], QStringLiteral("%1:c402#%2").arg(prefix).arg(i),
                                QStringLiteral("choice"), relPath, collector, dict, replaced, skipped);
                }
            } else if (code == 320 || code == 324 || code == 325) {
                if (params.size() > 1 && params[1].is_string()) {
                    visitString(params[1], QStringLiteral("%1:c%2#%3").arg(prefix).arg(code).arg(i),
                                code == 325 ? QStringLiteral("description") : QStringLiteral("name"),
                                relPath, collector, dict, replaced, skipped);
                }
            } else if (code == 355 || code == 655) {
                // Only safe literal inside $gameMessage.add("...")
                if (!params.empty() && params[0].is_string()) {
                    const QString scriptLine = toQString(params[0].get_ref<const std::string &>());
                    if (scriptLine.contains(QStringLiteral("$gameMessage.add"))) {
                        auto it = kMsgAddRe.globalMatch(scriptLine);
                        QString rebuilt;
                        int lastPos = 0;
                        bool lineChanged = false;
                        int matchIdx = 0;
                        while (it.hasNext()) {
                            const auto m = it.next();
                            const QString quoted = m.captured(1);
                            QString lit;
                            QChar qch;
                            if (unescapeJsStringLiteral(quoted, lit, qch) && hasTranslatableContent(lit)) {
                                if (collector) {
                                    collector->add(lit, QStringLiteral("%1:c%2#%3.%4").arg(prefix).arg(code).arg(i).arg(matchIdx),
                                                   QStringLiteral("dialogue"), relPath);
                                }
                                if (dict) {
                                    QString tr;
                                    if (dict->lookup(lit, tr) && !tr.isEmpty() && tr != lit) {
                                        rebuilt += scriptLine.mid(lastPos, m.capturedStart(1) - lastPos);
                                        rebuilt += escapeJsStringLiteral(tr, qch);
                                        lastPos = m.capturedEnd(1);
                                        lineChanged = true;
                                        ++replaced;
                                    } else {
                                        ++skipped;
                                    }
                                }
                            }
                            ++matchIdx;
                        }
                        if (lineChanged) {
                            rebuilt += scriptLine.mid(lastPos);
                            params[0] = toStdUtf8(rebuilt);
                        }
                    }
                }
            }
            ++i;
        }
    }

    static void processJsonFile(const QString &fileName,
                                const QString &relPath,
                                OJson &doc,
                                EntryCollector *collector,
                                const MToolDictionary *dict,
                                int &replaced,
                                int &skipped)
    {
        const QString lower = fileName.toLower();
        if (lower == QStringLiteral("system.json") && doc.is_object()) {
            for (const char *k : {"gameTitle", "currencyUnit"}) {
                if (doc.contains(k)) visitString(doc[k], QStringLiteral("System:%1").arg(QLatin1String(k)),
                                                 QStringLiteral("system"), relPath, collector, dict, replaced, skipped);
            }
            for (const char *k : {"elements", "skillTypes", "weaponTypes", "armorTypes", "equipTypes"}) {
                if (doc.contains(k)) visitStringArray(doc[k], QStringLiteral("System:%1").arg(QLatin1String(k)),
                                                      QStringLiteral("system"), relPath, collector, dict, replaced, skipped);
            }
            if (doc.contains("terms") && doc["terms"].is_object()) {
                OJson &terms = doc["terms"];
                for (const char *k : {"basic", "commands", "params"}) {
                    if (terms.contains(k)) visitStringArray(terms[k], QStringLiteral("System:terms.%1").arg(QLatin1String(k)),
                                                            QStringLiteral("ui"), relPath, collector, dict, replaced, skipped);
                }
                if (terms.contains("messages") && terms["messages"].is_object()) {
                    for (auto it = terms["messages"].begin(); it != terms["messages"].end(); ++it) {
                        visitString(it.value(), QStringLiteral("System:terms.messages.%1").arg(toQString(it.key())),
                                    QStringLiteral("ui"), relPath, collector, dict, replaced, skipped);
                    }
                }
            }
            return;
        }

        if (lower == QStringLiteral("actors.json") && doc.is_array()) {
            for (size_t i = 0; i < doc.size(); ++i) {
                if (!doc[i].is_object()) continue;
                for (const char *k : {"name", "nickname", "profile"}) {
                    if (doc[i].contains(k)) {
                        visitString(doc[i][k], QStringLiteral("Actors[%1].%2").arg(i).arg(QLatin1String(k)),
                                    std::strcmp(k, "profile") == 0 ? QStringLiteral("description") : QStringLiteral("name"),
                                    relPath, collector, dict, replaced, skipped);
                    }
                }
            }
            return;
        }

        if ((lower == QStringLiteral("classes.json") || lower == QStringLiteral("enemies.json")
             || lower == QStringLiteral("mapinfos.json")) && doc.is_array()) {
            const QString stem = QFileInfo(fileName).completeBaseName();
            for (size_t i = 0; i < doc.size(); ++i) {
                if (doc[i].is_object() && doc[i].contains("name")) {
                    visitString(doc[i]["name"], QStringLiteral("%1[%2].name").arg(stem).arg(i),
                                QStringLiteral("name"), relPath, collector, dict, replaced, skipped);
                }
            }
            return;
        }

        if ((lower == QStringLiteral("items.json") || lower == QStringLiteral("weapons.json")
             || lower == QStringLiteral("armors.json")) && doc.is_array()) {
            const QString stem = QFileInfo(fileName).completeBaseName();
            for (size_t i = 0; i < doc.size(); ++i) {
                if (!doc[i].is_object()) continue;
                if (doc[i].contains("name"))
                    visitString(doc[i]["name"], QStringLiteral("%1[%2].name").arg(stem).arg(i),
                                QStringLiteral("name"), relPath, collector, dict, replaced, skipped);
                if (doc[i].contains("description"))
                    visitString(doc[i]["description"], QStringLiteral("%1[%2].description").arg(stem).arg(i),
                                QStringLiteral("description"), relPath, collector, dict, replaced, skipped);
            }
            return;
        }

        if (lower == QStringLiteral("skills.json") && doc.is_array()) {
            for (size_t i = 0; i < doc.size(); ++i) {
                if (!doc[i].is_object()) continue;
                for (const char *k : {"name", "description", "message1", "message2"}) {
                    if (doc[i].contains(k))
                        visitString(doc[i][k], QStringLiteral("Skills[%1].%2").arg(i).arg(QLatin1String(k)),
                                    std::strcmp(k, "name") == 0 ? QStringLiteral("name") : QStringLiteral("description"),
                                    relPath, collector, dict, replaced, skipped);
                }
            }
            return;
        }

        if (lower == QStringLiteral("states.json") && doc.is_array()) {
            for (size_t i = 0; i < doc.size(); ++i) {
                if (!doc[i].is_object()) continue;
                for (const char *k : {"name", "message1", "message2", "message3", "message4"}) {
                    if (doc[i].contains(k))
                        visitString(doc[i][k], QStringLiteral("States[%1].%2").arg(i).arg(QLatin1String(k)),
                                    std::strcmp(k, "name") == 0 ? QStringLiteral("name") : QStringLiteral("dialogue"),
                                    relPath, collector, dict, replaced, skipped);
                }
            }
            return;
        }

        if (lower == QStringLiteral("commonevents.json") && doc.is_array()) {
            for (size_t i = 0; i < doc.size(); ++i) {
                if (doc[i].is_object() && doc[i].contains("list")) {
                    visitEventList(doc[i]["list"], QStringLiteral("CommonEvents[%1]").arg(i),
                                   relPath, collector, dict, replaced, skipped);
                }
            }
            return;
        }

        if (lower == QStringLiteral("troops.json") && doc.is_array()) {
            for (size_t i = 0; i < doc.size(); ++i) {
                if (!doc[i].is_object() || !doc[i].contains("pages") || !doc[i]["pages"].is_array()) continue;
                OJson &pages = doc[i]["pages"];
                for (size_t p = 0; p < pages.size(); ++p) {
                    if (pages[p].is_object() && pages[p].contains("list")) {
                        visitEventList(pages[p]["list"], QStringLiteral("Troops[%1]:p%2").arg(i).arg(p),
                                       relPath, collector, dict, replaced, skipped);
                    }
                }
            }
            return;
        }

        // Map*.json
        if (doc.is_object()) {
            const QString stem = QFileInfo(fileName).completeBaseName();
            if (doc.contains("displayName")) {
                visitString(doc["displayName"], QStringLiteral("%1:displayName").arg(stem),
                            QStringLiteral("name"), relPath, collector, dict, replaced, skipped);
            }
            if (doc.contains("events") && doc["events"].is_array()) {
                OJson &events = doc["events"];
                for (size_t e = 0; e < events.size(); ++e) {
                    if (!events[e].is_object() || !events[e].contains("pages") || !events[e]["pages"].is_array()) continue;
                    OJson &pages = events[e]["pages"];
                    for (size_t p = 0; p < pages.size(); ++p) {
                        if (pages[p].is_object() && pages[p].contains("list")) {
                            visitEventList(pages[p]["list"], QStringLiteral("%1:ev%2:p%3").arg(fileName).arg(e).arg(p),
                                           relPath, collector, dict, replaced, skipped);
                        }
                    }
                }
            }
        }
    }
};


} // namespace

const IOfflineTextCodec *mvMzJsonCodec()
{
    static const MvMzJsonCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
