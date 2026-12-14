// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"
#include "foundation/BackupStore.h"
#include "parsers/RgssArchive.h"
#include "parsers/RubyMarshal.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QSet>
#include <algorithm>
#include <unordered_map>

namespace workshop::detail {
namespace {
// Codec 2: RgssMarshalCodec (RPG Maker XP / VX / VX Ace)
// =========================================================================

bool isRgssDataFile(const QString &fileName)
{
    const QString lower = fileName.toLower();
    if (!lower.endsWith(QStringLiteral(".rxdata"))
        && !lower.endsWith(QStringLiteral(".rvdata"))
        && !lower.endsWith(QStringLiteral(".rvdata2"))) {
        return false;
    }
    const QString stem = QFileInfo(fileName).completeBaseName().toLower();
    if (stem == QStringLiteral("scripts") || stem == QStringLiteral("tilesets") || stem == QStringLiteral("animations")) {
        return false;
    }
    if (stem.startsWith(QStringLiteral("map"))) return true;
    static const QSet<QString> kTargets = {
        QStringLiteral("system"), QStringLiteral("actors"), QStringLiteral("classes"),
        QStringLiteral("skills"), QStringLiteral("items"), QStringLiteral("weapons"),
        QStringLiteral("armors"), QStringLiteral("enemies"), QStringLiteral("states"),
        QStringLiteral("mapinfos"), QStringLiteral("commonevents"), QStringLiteral("troops")
    };
    return kTargets.contains(stem);
}

QString findRgssArchivePath(const QString &gameDir)
{
    const QDir dir(gameDir);
    for (const char *name : {"Game.rgss3a", "Game.rgss2a", "Game.rgssad"}) {
        const QString p = dir.filePath(QLatin1String(name));
        if (QFileInfo::exists(p)) return p;
    }
    const QStringList arcs = dir.entryList({QStringLiteral("*.rgss3a"), QStringLiteral("*.rgss2a"), QStringLiteral("*.rgssad")}, QDir::Files);
    return arcs.isEmpty() ? QString() : dir.filePath(arcs.first());
}

struct RgssDataSource {
    QString relPath;     // "Data/System.rvdata2"
    QString fileName;    // "System.rvdata2"
    QString loosePath;   // non-empty if loaded from disk
    bool fromArchive = false;
    parsers::rgss::Entry archiveEntry;
};

QVector<RgssDataSource> discoverRgssSources(const QString &gameDir, parsers::rgss::RgssArchive &archiveOut)
{
    QVector<RgssDataSource> sources;
    QSet<QString> seenLowerNames;

    const QDir dataDir(QDir(gameDir).filePath(QStringLiteral("Data")));
    if (dataDir.exists()) {
        const QStringList files = dataDir.entryList(
            {QStringLiteral("*.rxdata"), QStringLiteral("*.rvdata"), QStringLiteral("*.rvdata2")},
            QDir::Files, QDir::Name);
        for (const QString &fn : files) {
            if (!isRgssDataFile(fn)) continue;
            seenLowerNames.insert(fn.toLower());
            sources.push_back(RgssDataSource{
                QStringLiteral("Data/") + fn, fn, dataDir.filePath(fn), false, {}
            });
        }
    }

    const QString arcPath = findRgssArchivePath(gameDir);
    if (!arcPath.isEmpty() && archiveOut.open(arcPath)) {
        for (const auto &e : archiveOut.entries()) {
            const QString norm = QString(e.path).replace(QLatin1Char('\\'), QLatin1Char('/'));
            if (!norm.startsWith(QStringLiteral("Data/"), Qt::CaseInsensitive)) continue;
            const QString fn = QFileInfo(norm).fileName();
            if (!isRgssDataFile(fn)) continue;
            if (seenLowerNames.contains(fn.toLower())) continue;
            seenLowerNames.insert(fn.toLower());
            sources.push_back(RgssDataSource{
                QStringLiteral("Data/") + fn, fn, QString(), true, e
            });
        }
    }
    return sources;
}

class RgssMarshalCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("rgss-marshal"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("RPG Maker XP/VX/VX Ace (Marshal)") : QStringLiteral("RPG Maker XP/VX/VX Ace (Marshal)");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        if (!matchesOfflineCodec(profile, codecId())) return false;
        const QDir dataDir(QDir(profile.gameDir).filePath(QStringLiteral("Data")));
        if (dataDir.exists() && !dataDir.entryList({QStringLiteral("*.rxdata"), QStringLiteral("*.rvdata"), QStringLiteral("*.rvdata2")}, QDir::Files).isEmpty()) {
            return true;
        }
        return !findRgssArchivePath(profile.gameDir).isEmpty();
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

        parsers::rgss::RgssArchive arc;
        const auto sources = discoverRgssSources(profile.gameDir, arc);
        if (sources.isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("No RGSS Data files or archive found");
            return false;
        }

        EntryCollector collector(out);
        for (const auto &src : sources) {
            if (cancelFlag.load()) {
                if (errorOut) *errorOut = QStringLiteral("Cancelled");
                return false;
            }
            std::vector<uint8_t> bytes;
            QString err;
            if (src.fromArchive) {
                if (!arc.extractEntry(src.archiveEntry, bytes, &err)) {
                    out.warnings.append(QStringLiteral("Archive read skipped %1: %2").arg(src.relPath, err));
                    continue;
                }
            } else {
                QByteArray raw;
                if (!readAllBytes(src.loosePath, raw, &err)) continue;
                bytes.assign(reinterpret_cast<const uint8_t *>(raw.constData()),
                             reinterpret_cast<const uint8_t *>(raw.constData()) + raw.size());
            }

            parsers::ruby::MarshalDoc doc;
            if (!parsers::ruby::MarshalDoc::parse(bytes.data(), bytes.size(), doc, &err)) {
                out.warnings.append(QStringLiteral("Marshal parse skipped %1: %2").arg(src.relPath, err));
                continue;
            }
            int replaced = 0, skipped = 0;
            const bool isRvdata2 = src.fileName.endsWith(QStringLiteral(".rvdata2"), Qt::CaseInsensitive);
            processMarshalDoc(src.fileName, src.relPath, doc, isRvdata2, &collector, nullptr, replaced, skipped);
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
        parsers::rgss::RgssArchive arc;
        const auto sources = discoverRgssSources(profile.gameDir, arc);
        if (sources.isEmpty()) {
            outReport.error = QStringLiteral("No RGSS Data files or archive found");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        QVector<QPair<QString, QByteArray>> pendingWrites;
        QStringList touchedPaths;
        const QDir gameRoot(profile.gameDir);

        for (const auto &src : sources) {
            if (cancelFlag.load()) {
                outReport.error = QStringLiteral("Cancelled");
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            std::vector<uint8_t> bytes;
            QString err;
            if (src.fromArchive) {
                if (!arc.extractEntry(src.archiveEntry, bytes, &err)) {
                    outReport.warnings.append(QStringLiteral("Archive read skipped %1: %2").arg(src.relPath, err));
                    continue;
                }
            } else {
                QByteArray raw;
                if (!readAllBytes(src.loosePath, raw, &err)) continue;
                bytes.assign(reinterpret_cast<const uint8_t *>(raw.constData()),
                             reinterpret_cast<const uint8_t *>(raw.constData()) + raw.size());
            }

            parsers::ruby::MarshalDoc doc;
            if (!parsers::ruby::MarshalDoc::parse(bytes.data(), bytes.size(), doc, &err)) {
                outReport.warnings.append(QStringLiteral("Marshal parse skipped %1: %2").arg(src.relPath, err));
                continue;
            }

            int replaced = 0, skipped = 0;
            const bool isRvdata2 = src.fileName.endsWith(QStringLiteral(".rvdata2"), Qt::CaseInsensitive);
            processMarshalDoc(src.fileName, src.relPath, doc, isRvdata2, nullptr, &dict, replaced, skipped);
            outReport.entriesSkipped += skipped;
            if (replaced > 0) {
                std::vector<uint8_t> serialized;
                if (!doc.serialize(serialized, &err)) {
                    outReport.error = QStringLiteral("Marshal serialize failed on %1: %2").arg(src.relPath, err);
                    if (errorOut) *errorOut = outReport.error;
                    return false;
                }
                const QString targetPath = gameRoot.filePath(src.relPath);
                pendingWrites.push_back({targetPath, QByteArray(reinterpret_cast<const char *>(serialized.data()), int(serialized.size()))});
                touchedPaths.append(targetPath);
                outReport.entriesReplaced += replaced;
            }
        }

        if (pendingWrites.isEmpty()) return true;

        QString err;
        // Register overlay paths BEFORE creating Data/ so restoreBackup deletes newly created Data/ cleanly!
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

private:
    static uint32_t resolveNodeIdx(const parsers::ruby::MarshalDoc &doc, uint32_t idx)
    {
        for (int hops = 0; hops < 16 && idx < doc.nodes.size(); ++hops) {
            if (doc.nodes[idx].kind == parsers::ruby::ValueKind::Link) {
                idx = doc.nodes[idx].dataIndex;
            } else {
                return idx;
            }
        }
        return parsers::ruby::kInvalidNode;
    }

    static void handleStringNode(parsers::ruby::MarshalDoc &doc,
                                 uint32_t rawIdx,
                                 bool isRvdata2,
                                 const QString &ctxKey,
                                 const QString &category,
                                 const QString &relPath,
                                 EntryCollector *collector,
                                 const MToolDictionary *dict,
                                 std::unordered_set<uint32_t> &mutatedNodes,
                                 int &replaced,
                                 int &skipped)
    {
        const uint32_t idx = resolveNodeIdx(doc, rawIdx);
        if (idx == parsers::ruby::kInvalidNode) return;
        const auto &node = doc.nodes[idx];
        if (node.kind != parsers::ruby::ValueKind::String) return;
        const QString src = doc.decodeString(node);
        if (!hasTranslatableContent(src)) return;
        if (collector) {
            collector->add(src, ctxKey, category, relPath);
        }
        if (dict) {
            if (mutatedNodes.count(idx)) return;
            QString tr;
            if (dict->lookup(src, tr) && !tr.isEmpty() && tr != src) {
                if (doc.setStringValue(idx, tr, isRvdata2)) {
                    mutatedNodes.insert(idx);
                    ++replaced;
                }
            } else {
                ++skipped;
            }
        }
    }

    static void handleStringArrayNode(parsers::ruby::MarshalDoc &doc,
                                      uint32_t rawIdx,
                                      bool isRvdata2,
                                      const QString &prefix,
                                      const QString &category,
                                      const QString &relPath,
                                      EntryCollector *collector,
                                      const MToolDictionary *dict,
                                      std::unordered_set<uint32_t> &mutatedNodes,
                                      int &replaced,
                                      int &skipped)
    {
        const uint32_t idx = resolveNodeIdx(doc, rawIdx);
        if (idx == parsers::ruby::kInvalidNode || doc.nodes[idx].kind != parsers::ruby::ValueKind::Array) return;
        const uint32_t start = doc.nodes[idx].dataIndex;
        const uint32_t count = doc.nodes[idx].count;
        for (uint32_t i = 0; i < count && start + i < doc.arrayItems.size(); ++i) {
            handleStringNode(doc, doc.arrayItems[start + i], isRvdata2,
                             QStringLiteral("%1[%2]").arg(prefix).arg(i), category, relPath,
                             collector, dict, mutatedNodes, replaced, skipped);
        }
    }

    static void handleEventCommandList(parsers::ruby::MarshalDoc &doc,
                                       uint32_t listRawIdx,
                                       bool isRvdata2,
                                       const QString &prefix,
                                       const QString &relPath,
                                       EntryCollector *collector,
                                       const MToolDictionary *dict,
                                       std::unordered_set<uint32_t> &mutatedNodes,
                                       int &replaced,
                                       int &skipped)
    {
        const uint32_t listIdx = resolveNodeIdx(doc, listRawIdx);
        if (listIdx == parsers::ruby::kInvalidNode || doc.nodes[listIdx].kind != parsers::ruby::ValueKind::Array) return;
        const uint32_t start = doc.nodes[listIdx].dataIndex;
        const uint32_t count = doc.nodes[listIdx].count;

        auto cmdInfo = [&](uint32_t pos, int &codeOut, uint32_t &paramsArrOut) -> bool {
            if (start + pos >= doc.arrayItems.size()) return false;
            const uint32_t cIdx = resolveNodeIdx(doc, doc.arrayItems[start + pos]);
            if (cIdx == parsers::ruby::kInvalidNode || doc.nodes[cIdx].kind != parsers::ruby::ValueKind::Object) return false;
            const auto *codeNode = doc.objectIvar(doc.nodes[cIdx], "@code");
            const uint32_t pRaw = doc.objectIvarNode(doc.nodes[cIdx], "@parameters");
            const uint32_t pIdx = resolveNodeIdx(doc, pRaw);
            if (!codeNode || codeNode->kind != parsers::ruby::ValueKind::Int) return false;
            if (pIdx == parsers::ruby::kInvalidNode || doc.nodes[pIdx].kind != parsers::ruby::ValueKind::Array) return false;
            codeOut = int(codeNode->intVal);
            paramsArrOut = pIdx;
            return true;
        };

        for (uint32_t i = 0; i < count; ) {
            int code = 0;
            uint32_t pIdx = parsers::ruby::kInvalidNode;
            if (!cmdInfo(i, code, pIdx)) {
                ++i;
                continue;
            }
            if (code == 401 || code == 405) {
                uint32_t j = i;
                QVector<uint32_t> strNodes;
                QStringList blockLines;
                while (j < count) {
                    int c2 = 0;
                    uint32_t p2 = parsers::ruby::kInvalidNode;
                    if (!cmdInfo(j, c2, p2) || c2 != code) break;
                    if (doc.nodes[p2].count == 0 || doc.nodes[p2].dataIndex >= doc.arrayItems.size()) break;
                    const uint32_t sIdx = resolveNodeIdx(doc, doc.arrayItems[doc.nodes[p2].dataIndex]);
                    if (sIdx == parsers::ruby::kInvalidNode || doc.nodes[sIdx].kind != parsers::ruby::ValueKind::String) break;
                    strNodes.push_back(sIdx);
                    blockLines.append(doc.decodeString(doc.nodes[sIdx]));
                    ++j;
                }
                if (strNodes.isEmpty()) {
                    ++i;
                    continue;
                }
                if (collector) {
                    for (int k = 0; k < blockLines.size(); ++k) {
                        collector->add(blockLines[k], QStringLiteral("%1:c%2#%3").arg(prefix).arg(code).arg(i + uint32_t(k)),
                                       QStringLiteral("dialogue"), relPath);
                    }
                }
                if (dict) {
                    bool blockMatched = false;
                    if (blockLines.size() > 1) {
                        const QString joined = blockLines.join(QLatin1Char('\n'));
                        QString trBlock;
                        if (hasTranslatableContent(joined) && dict->lookup(joined, trBlock)
                            && !trBlock.isEmpty() && trBlock != joined) {
                            const QStringList trLines = splitTranslatedBlock(trBlock, blockLines.size());
                            for (int k = 0; k < strNodes.size(); ++k) {
                                if (!mutatedNodes.count(strNodes[k]) && doc.setStringValue(strNodes[k], trLines[k], isRvdata2)) {
                                    mutatedNodes.insert(strNodes[k]);
                                }
                            }
                            replaced += strNodes.size();
                            blockMatched = true;
                        }
                    }
                    if (!blockMatched) {
                        for (int k = 0; k < strNodes.size(); ++k) {
                            handleStringNode(doc, strNodes[k], isRvdata2,
                                             QStringLiteral("%1:c%2#%3").arg(prefix).arg(code).arg(i + uint32_t(k)),
                                             QStringLiteral("dialogue"), relPath, nullptr, dict, mutatedNodes, replaced, skipped);
                        }
                    }
                }
                i = j;
                continue;
            }

            const uint32_t pStart = doc.nodes[pIdx].dataIndex;
            const uint32_t pCount = doc.nodes[pIdx].count;
            if (code == 102 && pCount >= 1 && pStart < doc.arrayItems.size()) {
                handleStringArrayNode(doc, doc.arrayItems[pStart], isRvdata2,
                                      QStringLiteral("%1:c102#%2").arg(prefix).arg(i), QStringLiteral("choice"),
                                      relPath, collector, dict, mutatedNodes, replaced, skipped);
            } else if (code == 402 && pCount >= 2 && pStart + 1 < doc.arrayItems.size()) {
                handleStringNode(doc, doc.arrayItems[pStart + 1], isRvdata2,
                                 QStringLiteral("%1:c402#%2").arg(prefix).arg(i), QStringLiteral("choice"),
                                 relPath, collector, dict, mutatedNodes, replaced, skipped);
            } else if ((code == 320 || code == 324 || code == 325) && pCount >= 2 && pStart + 1 < doc.arrayItems.size()) {
                handleStringNode(doc, doc.arrayItems[pStart + 1], isRvdata2,
                                 QStringLiteral("%1:c%2#%3").arg(prefix).arg(code).arg(i),
                                 code == 325 ? QStringLiteral("description") : QStringLiteral("name"),
                                 relPath, collector, dict, mutatedNodes, replaced, skipped);
            }
            ++i;
        }
    }

    static void processMarshalDoc(const QString &fileName,
                                  const QString &relPath,
                                  parsers::ruby::MarshalDoc &doc,
                                  bool isRvdata2,
                                  EntryCollector *collector,
                                  const MToolDictionary *dict,
                                  int &replaced,
                                  int &skipped)
    {
        std::unordered_set<uint32_t> mutatedNodes;
        std::vector<uint8_t> visited(doc.nodes.size(), 0);
        const QString stem = QFileInfo(fileName).completeBaseName();

        std::function<void(uint32_t, const QString &, int)> walk = [&](uint32_t rawIdx, const QString &path, int depth) {
            if (depth > 48) return;
            const uint32_t idx = resolveNodeIdx(doc, rawIdx);
            if (idx == parsers::ruby::kInvalidNode || visited[idx]) return;
            visited[idx] = 1;

            const auto &node = doc.nodes[idx];
            if (node.kind == parsers::ruby::ValueKind::Array) {
                const uint32_t start = node.dataIndex;
                const uint32_t count = node.count;
                for (uint32_t i = 0; i < count && start + i < doc.arrayItems.size(); ++i) {
                    walk(doc.arrayItems[start + i], QStringLiteral("%1[%2]").arg(path).arg(i), depth + 1);
                }
                return;
            }
            if (node.kind == parsers::ruby::ValueKind::Hash) {
                const uint32_t start = node.dataIndex;
                const uint32_t count = node.count;
                for (uint32_t i = 0; i < count && start + i < doc.hashEntries.size(); ++i) {
                    const auto &he = doc.hashEntries[start + i];
                    walk(he.valueNode, QStringLiteral("%1{%2}").arg(path).arg(i), depth + 1);
                }
                return;
            }
            if (node.kind != parsers::ruby::ValueKind::Object) return;

            const std::string_view cls = doc.objectClassName(node);
            if (cls == "RPG::System") {
                for (const char *iv : {"@game_title", "@currency_unit"}) {
                    const uint32_t v = doc.objectIvarNode(node, iv);
                    if (v != parsers::ruby::kInvalidNode)
                        handleStringNode(doc, v, isRvdata2, path + QLatin1String(iv), QStringLiteral("system"),
                                         relPath, collector, dict, mutatedNodes, replaced, skipped);
                }
                for (const char *iv : {"@elements", "@skill_types", "@weapon_types", "@armor_types", "@equip_types"}) {
                    const uint32_t v = doc.objectIvarNode(node, iv);
                    if (v != parsers::ruby::kInvalidNode)
                        handleStringArrayNode(doc, v, isRvdata2, path + QLatin1String(iv), QStringLiteral("system"),
                                              relPath, collector, dict, mutatedNodes, replaced, skipped);
                }
                for (const char *iv : {"@terms", "@words"}) {
                    const uint32_t tRaw = doc.objectIvarNode(node, iv);
                    const uint32_t tIdx = resolveNodeIdx(doc, tRaw);
                    if (tIdx != parsers::ruby::kInvalidNode && doc.nodes[tIdx].kind == parsers::ruby::ValueKind::Object) {
                        const auto &tObj = doc.nodes[tIdx];
                        for (uint32_t k = 0; k < tObj.count && tObj.dataIndex + k < doc.ivars.size(); ++k) {
                            const auto &ivEntry = doc.ivars[tObj.dataIndex + k];
                            const std::string_view ivName = doc.symbolName(ivEntry.symId);
                            const QString keyStr = path + QLatin1String(iv) + QString::fromUtf8(ivName.data(), int(ivName.size()));
                            const uint32_t vIdx = resolveNodeIdx(doc, ivEntry.valueNode);
                            if (vIdx == parsers::ruby::kInvalidNode) continue;
                            if (doc.nodes[vIdx].kind == parsers::ruby::ValueKind::String) {
                                handleStringNode(doc, vIdx, isRvdata2, keyStr, QStringLiteral("ui"),
                                                 relPath, collector, dict, mutatedNodes, replaced, skipped);
                            } else if (doc.nodes[vIdx].kind == parsers::ruby::ValueKind::Array) {
                                handleStringArrayNode(doc, vIdx, isRvdata2, keyStr, QStringLiteral("ui"),
                                                      relPath, collector, dict, mutatedNodes, replaced, skipped);
                            }
                        }
                    }
                }
                return;
            }
            if (cls == "RPG::Actor") {
                for (const char *iv : {"@name", "@nickname", "@profile"}) {
                    const uint32_t v = doc.objectIvarNode(node, iv);
                    if (v != parsers::ruby::kInvalidNode)
                        handleStringNode(doc, v, isRvdata2, path + QLatin1String(iv),
                                         std::strcmp(iv, "@profile") == 0 ? QStringLiteral("description") : QStringLiteral("name"),
                                         relPath, collector, dict, mutatedNodes, replaced, skipped);
                }
                return;
            }
            if (cls == "RPG::Class" || cls == "RPG::Enemy" || cls == "RPG::MapInfo") {
                const uint32_t v = doc.objectIvarNode(node, "@name");
                if (v != parsers::ruby::kInvalidNode)
                    handleStringNode(doc, v, isRvdata2, path + QStringLiteral("@name"), QStringLiteral("name"),
                                     relPath, collector, dict, mutatedNodes, replaced, skipped);
                return;
            }
            if (cls == "RPG::Item" || cls == "RPG::Weapon" || cls == "RPG::Armor") {
                for (const char *iv : {"@name", "@description"}) {
                    const uint32_t v = doc.objectIvarNode(node, iv);
                    if (v != parsers::ruby::kInvalidNode)
                        handleStringNode(doc, v, isRvdata2, path + QLatin1String(iv),
                                         std::strcmp(iv, "@name") == 0 ? QStringLiteral("name") : QStringLiteral("description"),
                                         relPath, collector, dict, mutatedNodes, replaced, skipped);
                }
                return;
            }
            if (cls == "RPG::Skill" || cls == "RPG::State") {
                for (const char *iv : {"@name", "@description", "@message1", "@message2", "@message3", "@message4"}) {
                    const uint32_t v = doc.objectIvarNode(node, iv);
                    if (v != parsers::ruby::kInvalidNode)
                        handleStringNode(doc, v, isRvdata2, path + QLatin1String(iv),
                                         std::strcmp(iv, "@name") == 0 ? QStringLiteral("name") : QStringLiteral("dialogue"),
                                         relPath, collector, dict, mutatedNodes, replaced, skipped);
                }
                return;
            }
            if (cls == "RPG::Map") {
                const uint32_t dn = doc.objectIvarNode(node, "@display_name");
                if (dn != parsers::ruby::kInvalidNode)
                    handleStringNode(doc, dn, isRvdata2, path + QStringLiteral("@display_name"), QStringLiteral("name"),
                                     relPath, collector, dict, mutatedNodes, replaced, skipped);
                const uint32_t evs = doc.objectIvarNode(node, "@events");
                if (evs != parsers::ruby::kInvalidNode) walk(evs, path + QStringLiteral(":events"), depth + 1);
                return;
            }
            if (cls == "RPG::Event" || cls == "RPG::Troop") {
                const uint32_t pages = doc.objectIvarNode(node, "@pages");
                if (pages != parsers::ruby::kInvalidNode) walk(pages, path + QStringLiteral(":pages"), depth + 1);
                return;
            }
            if (cls == "RPG::Event::Page" || cls == "RPG::Troop::Page" || cls == "RPG::CommonEvent") {
                const uint32_t lst = doc.objectIvarNode(node, "@list");
                if (lst != parsers::ruby::kInvalidNode) {
                    handleEventCommandList(doc, lst, isRvdata2, path, relPath, collector, dict, mutatedNodes, replaced, skipped);
                }
                return;
            }
        };

        walk(doc.rootNode, stem, 0);
    }
};


} // namespace

const IOfflineTextCodec *rgssMarshalCodec()
{
    static const RgssMarshalCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
