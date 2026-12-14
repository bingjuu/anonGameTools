#include "detail/GameDataIndexInternal.h"

#include "parsers/RgssArchive.h"
#include "parsers/RubyMarshal.h"
#include "parsers/WolfDatParser.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <algorithm>

namespace gamedata {
namespace detail {

// =========================================================================
// Engine 2: RPG Maker XP / VX / VX Ace (Ruby Marshal 4.8 + RGSS Archive)
// =========================================================================
void parseRpgMakerRuby(const engine::EngineProfile &profile, GameDatabase &db)
{
    using namespace parsers::ruby;

    const QDir root(profile.gameDir);
    const QDir dataDir(root.filePath(QStringLiteral("Data")));

    QString ext;
    bool useArchive = false;
    parsers::rgss::RgssArchive archive;

    auto detectLooseExt = [&]() -> QString {
        if (!dataDir.exists()) return {};
        if (dataDir.exists(QStringLiteral("System.rvdata2"))) return QStringLiteral("rvdata2");
        if (dataDir.exists(QStringLiteral("System.rvdata"))) return QStringLiteral("rvdata");
        if (dataDir.exists(QStringLiteral("System.rxdata"))) return QStringLiteral("rxdata");
        return {};
    };
    ext = detectLooseExt();

    if (ext.isEmpty()) {
        // Look for Game.rgss3a / Game.rgss2a / Game.rgssad (or any *.rgss*)
        QStringList candidates = {QStringLiteral("Game.rgss3a"), QStringLiteral("Game.rgss2a"), QStringLiteral("Game.rgssad")};
        for (const QFileInfo &fi : root.entryInfoList({QStringLiteral("*.rgss*")}, QDir::Files)) {
            if (!candidates.contains(fi.fileName(), Qt::CaseInsensitive)) candidates.push_back(fi.fileName());
        }
        for (const QString &cand : candidates) {
            const QString fullPath = root.filePath(cand);
            if (!QFileInfo::exists(fullPath)) continue;
            QString arcErr;
            if (archive.open(fullPath, &arcErr)) {
                useArchive = true;
                if (archive.version() == 3) ext = QStringLiteral("rvdata2");
                else {
                    // Check entries for rxdata vs rvdata
                    for (const auto &e : archive.entries()) {
                        if (e.path.endsWith(QStringLiteral(".rvdata"), Qt::CaseInsensitive)) { ext = QStringLiteral("rvdata"); break; }
                        if (e.path.endsWith(QStringLiteral(".rxdata"), Qt::CaseInsensitive)) { ext = QStringLiteral("rxdata"); break; }
                        if (e.path.endsWith(QStringLiteral(".rvdata2"), Qt::CaseInsensitive)) { ext = QStringLiteral("rvdata2"); break; }
                    }
                }
                break;
            } else {
                db.warnings.push_back(QStringLiteral("Skipped %1: %2").arg(cand, arcErr));
            }
        }
    }

    if (ext.isEmpty()) {
        db.warnings.push_back(QStringLiteral("No readable Data/*.rvdata2|.rvdata|.rxdata or standard RGSS archive found"));
        return;
    }

    auto loadMarshal = [&](const QString &relPath, MarshalDoc &doc) -> bool {
        QString parseErr;
        if (useArchive) {
            std::vector<uint8_t> bytes;
            QString err;
            if (!archive.extractByPath(relPath, bytes, &err)) return false;
            if (!MarshalDoc::parse(bytes.data(), bytes.size(), doc, &parseErr)) {
                db.warnings.push_back(QStringLiteral("%1: %2").arg(relPath, parseErr));
                return false;
            }
            return true;
        }
        QFile f(root.filePath(relPath));
        if (!f.open(QIODevice::ReadOnly)) return false;
        if (f.size() > kMaxLooseFileBytes) {
            db.warnings.push_back(QStringLiteral("%1: exceeds 128MB safety cap").arg(relPath));
            return false;
        }
        const QByteArray qa = f.readAll();
        if (!MarshalDoc::parse(reinterpret_cast<const uint8_t *>(qa.constData()),
                               static_cast<size_t>(qa.size()), doc, &parseErr)) {
            db.warnings.push_back(QStringLiteral("%1: %2").arg(relPath, parseErr));
            return false;
        }
        return true;
    };

    auto ivarInt = [](const MarshalDoc &doc, const MarshalValue &obj, uint32_t sym, int defVal = 0) -> int {
        const MarshalValue *v = doc.objectIvar(obj, sym);
        return (v && v->kind == ValueKind::Int) ? static_cast<int>(v->intVal) : defVal;
    };
    auto ivarBool = [](const MarshalDoc &doc, const MarshalValue &obj, uint32_t sym, bool defVal = false) -> bool {
        const MarshalValue *v = doc.objectIvar(obj, sym);
        if (!v) return defVal;
        if (v->kind == ValueKind::Bool) return v->boolVal;
        if (v->kind == ValueKind::Int) return v->intVal != 0;
        return defVal;
    };
    auto ivarStr = [](const MarshalDoc &doc, const MarshalValue &obj, uint32_t sym) -> QString {
        const MarshalValue *v = doc.objectIvar(obj, sym);
        return v ? doc.decodeString(*v) : QString();
    };

    HintCollector hints(db);

    // 1. System
    {
        MarshalDoc doc;
        if (loadMarshal(QStringLiteral("Data/System.") + ext, doc)) {
            if (const MarshalValue *sys = doc.root(); sys && sys->kind == ValueKind::Object) {
                auto readStrArray = [&](std::string_view ivarName, const QString &cat, QVector<NamedEntry> &dst) {
                    const MarshalValue *arr = doc.objectIvar(*sys, ivarName);
                    if (!arr || arr->kind != ValueKind::Array) return;
                    const size_t begin = arr->dataIndex;
                    const size_t end = begin + arr->count;
                    if (end > doc.arrayItems.size()) return;
                    for (uint32_t i = 1; i < arr->count; ++i) {
                        const MarshalValue *elem = doc.resolve(doc.arrayItems[begin + i]);
                        if (!elem || elem->kind != ValueKind::String) continue;
                        const QString name = doc.decodeString(*elem).trimmed();
                        if (!name.isEmpty()) {
                            dst.push_back(NamedEntry{int(i), name, {}, cat, {}});
                        }
                    }
                };
                readStrArray("@switches", QStringLiteral("switch"), db.switches);
                readStrArray("@variables", QStringLiteral("variable"), db.variables);
            }
        }
    }

    // 2. Database arrays (Items, Weapons, Armors, Skills, Actors, Enemies)
    auto loadRubyArrayDb = [&](const QString &baseName, const QString &cat, QVector<NamedEntry> &dst) {
        MarshalDoc doc;
        if (!loadMarshal(QStringLiteral("Data/%1.%2").arg(baseName, ext), doc)) return;
        const MarshalValue *arr = doc.root();
        if (!arr || arr->kind != ValueKind::Array) return;
        const uint32_t symId = doc.findSymbolId("@id");
        const uint32_t symName = doc.findSymbolId("@name");
        const uint32_t symDesc = doc.findSymbolId("@description");
        const uint32_t symPrice = doc.findSymbolId("@price");
        const uint32_t symGold = doc.findSymbolId("@gold");
        const uint32_t symExp = doc.findSymbolId("@exp");
        const size_t begin = arr->dataIndex;
        if (begin + arr->count > doc.arrayItems.size()) return;
        for (uint32_t i = 0; i < arr->count; ++i) {
            const MarshalValue *obj = doc.resolve(doc.arrayItems[begin + i]);
            if (!obj || obj->kind != ValueKind::Object) continue;
            const int id = ivarInt(doc, *obj, symId, int(i));
            const QString name = ivarStr(doc, *obj, symName).trimmed();
            if (id <= 0 || name.isEmpty()) continue;
            QJsonObject extra;
            if (symPrice != kInvalidSymbol) {
                const int price = ivarInt(doc, *obj, symPrice, -1);
                if (price >= 0) extra.insert(QStringLiteral("price"), price);
            }
            if (symGold != kInvalidSymbol) extra.insert(QStringLiteral("gold"), ivarInt(doc, *obj, symGold, 0));
            if (symExp != kInvalidSymbol) extra.insert(QStringLiteral("exp"), ivarInt(doc, *obj, symExp, 0));
            dst.push_back(NamedEntry{id, name, ivarStr(doc, *obj, symDesc), cat, extra});
        }
    };
    loadRubyArrayDb(QStringLiteral("Items"), QStringLiteral("item"), db.items);
    loadRubyArrayDb(QStringLiteral("Weapons"), QStringLiteral("weapon"), db.weapons);
    loadRubyArrayDb(QStringLiteral("Armors"), QStringLiteral("armor"), db.armors);
    loadRubyArrayDb(QStringLiteral("Skills"), QStringLiteral("skill"), db.skills);
    loadRubyArrayDb(QStringLiteral("Actors"), QStringLiteral("actor"), db.actors);
    loadRubyArrayDb(QStringLiteral("Enemies"), QStringLiteral("enemy"), db.enemies);

    db.rebuildIdIndices();
    scanRmDemosaicNames(db, hints);

    auto processRubyCmdList = [&](const MarshalDoc &doc, const MarshalValue *listArr,
                                  uint32_t symCode, uint32_t symParams, EventSummary &ev) {
        if (!listArr || listArr->kind != ValueKind::Array) return;
        QSet<QString> seenPictures(ev.pictureNames.begin(), ev.pictureNames.end());
        const size_t begin = listArr->dataIndex;
        if (begin + listArr->count > doc.arrayItems.size()) return;
        for (uint32_t i = 0; i < listArr->count; ++i) {
            const MarshalValue *cmd = doc.resolve(doc.arrayItems[begin + i]);
            if (!cmd || cmd->kind != ValueKind::Object) continue;
            const int code = ivarInt(doc, *cmd, symCode, 0);
            if (code != 111 && code != 121 && code != 122 && code != 125
                && code != 126 && code != 127 && code != 128 && code != 231 && code != 355 && code != 655) {
                continue;
            }
            const MarshalValue *params = doc.objectIvar(*cmd, symParams);
            QVector<int> iParams;
            QVector<QString> sParams;
            if (params && params->kind == ValueKind::Array && params->dataIndex + params->count <= doc.arrayItems.size()) {
                const uint32_t n = std::min<uint32_t>(params->count, 8);
                iParams.resize(int(n));
                sParams.resize(int(n));
                for (uint32_t k = 0; k < n; ++k) {
                    const MarshalValue *pv = doc.resolve(doc.arrayItems[params->dataIndex + k]);
                    if (!pv) continue;
                    if (pv->kind == ValueKind::Int) iParams[int(k)] = static_cast<int>(pv->intVal);
                    else if (pv->kind == ValueKind::Bool) iParams[int(k)] = pv->boolVal ? 1 : 0;
                    else if (pv->kind == ValueKind::String) sParams[int(k)] = doc.decodeString(*pv);
                }
            }
            decodeRmCommand(db, hints, ev, seenPictures, code, iParams, sParams);
        }
    };

    // 3. CommonEvents
    {
        MarshalDoc doc;
        if (loadMarshal(QStringLiteral("Data/CommonEvents.") + ext, doc)) {
            const MarshalValue *arr = doc.root();
            if (arr && arr->kind == ValueKind::Array && arr->dataIndex + arr->count <= doc.arrayItems.size()) {
                const uint32_t symId = doc.findSymbolId("@id");
                const uint32_t symName = doc.findSymbolId("@name");
                const uint32_t symSwId = doc.findSymbolId("@switch_id");
                const uint32_t symList = doc.findSymbolId("@list");
                const uint32_t symCode = doc.findSymbolId("@code");
                const uint32_t symParams = doc.findSymbolId("@parameters");
                for (uint32_t i = 0; i < arr->count; ++i) {
                    const MarshalValue *ce = doc.resolve(doc.arrayItems[arr->dataIndex + i]);
                    if (!ce || ce->kind != ValueKind::Object) continue;
                    const int id = ivarInt(doc, *ce, symId, int(i));
                    if (id <= 0) continue;
                    EventSummary ev;
                    ev.id = QStringLiteral("CE:%1").arg(id);
                    ev.name = ivarStr(doc, *ce, symName).trimmed();
                    ev.location = QStringLiteral("CommonEvents");
                    const int swId = ivarInt(doc, *ce, symSwId, 0);
                    if (swId > 0) {
                        ev.conditions.push_back(ConditionRef{QStringLiteral("switch"), swId,
                                                             lookupEntryName(db.switches, db.switchIndexById, swId),
                                                             QStringLiteral("trigger"), QStringLiteral("ON")});
                        addSwitchRef(db, swId, ev, QStringLiteral("condition"), QStringLiteral("CommonEvent trigger Switch #%1").arg(swId));
                    }
                    processRubyCmdList(doc, doc.objectIvar(*ce, symList), symCode, symParams, ev);
                    if (!ev.name.isEmpty() || !ev.conditions.isEmpty() || !ev.mutations.isEmpty()
                        || !ev.pictureNames.isEmpty() || !ev.scriptSnippets.isEmpty()) {
                        hints.consider(QStringLiteral("script"), ev.id, ev.name, ev.name,
                                       QStringLiteral("CommonEvent #%1: %2").arg(id).arg(ev.name));
                        db.events.push_back(std::move(ev));
                    }
                }
            }
        }
    }

    // 4. MapInfos + Map*.rvdata2/rvdata/rxdata
    QHash<int, QString> mapNames;
    {
        MarshalDoc doc;
        if (loadMarshal(QStringLiteral("Data/MapInfos.") + ext, doc)) {
            const MarshalValue *h = doc.root();
            if (h && h->kind == ValueKind::Hash && h->dataIndex + h->count <= doc.hashEntries.size()) {
                const uint32_t symName = doc.findSymbolId("@name");
                for (uint32_t i = 0; i < h->count; ++i) {
                    const auto &pair = doc.hashEntries[h->dataIndex + i];
                    const MarshalValue *k = doc.resolve(pair.keyNode);
                    const MarshalValue *v = doc.resolve(pair.valueNode);
                    if (k && k->kind == ValueKind::Int && v && v->kind == ValueKind::Object) {
                        mapNames.insert(static_cast<int>(k->intVal), ivarStr(doc, *v, symName));
                    }
                }
            }
        }
    }

    QVector<QPair<int, QString>> mapPaths;
    if (useArchive) {
        const QString suffix = QLatin1Char('.') + ext;
        for (const auto &e : archive.entries()) {
            if (!e.path.startsWith(QStringLiteral("Data/Map"), Qt::CaseInsensitive)) continue;
            if (!e.path.endsWith(suffix, Qt::CaseInsensitive)) continue;
            const QString base = QFileInfo(e.path).completeBaseName();
            if (base.compare(QStringLiteral("MapInfos"), Qt::CaseInsensitive) == 0) continue;
            bool okId = false;
            const int mid = base.mid(3).toInt(&okId);
            if (okId) mapPaths.push_back({mid, e.path});
        }
    } else {
        for (const QFileInfo &mfi : dataDir.entryInfoList({QStringLiteral("Map*.") + ext}, QDir::Files, QDir::Name)) {
            const QString base = mfi.completeBaseName();
            if (base.compare(QStringLiteral("MapInfos"), Qt::CaseInsensitive) == 0) continue;
            bool okId = false;
            const int mid = base.mid(3).toInt(&okId);
            if (okId) mapPaths.push_back({mid, QStringLiteral("Data/") + mfi.fileName()});
        }
    }
    std::sort(mapPaths.begin(), mapPaths.end(), [](const auto &a, const auto &b) { return a.first < b.first; });

    for (const auto &mp : mapPaths) {
        MarshalDoc doc;
        if (!loadMarshal(mp.second, doc)) continue;
        const MarshalValue *mapObj = doc.root();
        if (!mapObj || mapObj->kind != ValueKind::Object) continue;
        const MarshalValue *eventsHash = doc.objectIvar(*mapObj, "@events");
        if (!eventsHash || eventsHash->kind != ValueKind::Hash
            || eventsHash->dataIndex + eventsHash->count > doc.hashEntries.size()) {
            continue;
        }

        const uint32_t symId = doc.findSymbolId("@id");
        const uint32_t symName = doc.findSymbolId("@name");
        const uint32_t symPages = doc.findSymbolId("@pages");
        const uint32_t symCond = doc.findSymbolId("@condition");
        const uint32_t symSw1V = doc.findSymbolId("@switch1_valid");
        const uint32_t symSw1Id = doc.findSymbolId("@switch1_id");
        const uint32_t symSw2V = doc.findSymbolId("@switch2_valid");
        const uint32_t symSw2Id = doc.findSymbolId("@switch2_id");
        const uint32_t symVarV = doc.findSymbolId("@variable_valid");
        const uint32_t symVarId = doc.findSymbolId("@variable_id");
        const uint32_t symVarVal = doc.findSymbolId("@variable_value");
        const uint32_t symItemV = doc.findSymbolId("@item_valid");
        const uint32_t symItemId = doc.findSymbolId("@item_id");
        const uint32_t symActorV = doc.findSymbolId("@actor_valid");
        const uint32_t symActorId = doc.findSymbolId("@actor_id");
        const uint32_t symList = doc.findSymbolId("@list");
        const uint32_t symCode = doc.findSymbolId("@code");
        const uint32_t symParams = doc.findSymbolId("@parameters");

        const int mapId = mp.first;
        const QString mapLabel = mapNames.contains(mapId) && !mapNames.value(mapId).isEmpty()
            ? QStringLiteral("Map%1 (%2)").arg(mapId, 3, 10, QLatin1Char('0')).arg(mapNames.value(mapId))
            : QStringLiteral("Map%1").arg(mapId, 3, 10, QLatin1Char('0'));

        for (uint32_t i = 0; i < eventsHash->count; ++i) {
            const auto &pair = doc.hashEntries[eventsHash->dataIndex + i];
            const MarshalValue *mev = doc.resolve(pair.valueNode);
            if (!mev || mev->kind != ValueKind::Object) continue;
            const int evId = ivarInt(doc, *mev, symId, 0);
            EventSummary ev;
            ev.id = QStringLiteral("M%1:E%2").arg(mapId).arg(evId);
            ev.name = ivarStr(doc, *mev, symName).trimmed();
            ev.location = mapLabel;

            const MarshalValue *pages = doc.objectIvar(*mev, symPages);
            if (pages && pages->kind == ValueKind::Array && pages->dataIndex + pages->count <= doc.arrayItems.size()) {
                for (uint32_t p = 0; p < pages->count; ++p) {
                    const MarshalValue *page = doc.resolve(doc.arrayItems[pages->dataIndex + p]);
                    if (!page || page->kind != ValueKind::Object) continue;
                    if (const MarshalValue *cond = doc.objectIvar(*page, symCond); cond && cond->kind == ValueKind::Object) {
                        if (ivarBool(doc, *cond, symSw1V)) {
                            const int sw = ivarInt(doc, *cond, symSw1Id, 0);
                            if (sw > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("switch"), sw,
                                                                     lookupEntryName(db.switches, db.switchIndexById, sw),
                                                                     QStringLiteral("=="), QStringLiteral("ON")});
                                addSwitchRef(db, sw, ev, QStringLiteral("condition"), QStringLiteral("Page condition Switch #%1").arg(sw));
                            }
                        }
                        if (ivarBool(doc, *cond, symSw2V)) {
                            const int sw = ivarInt(doc, *cond, symSw2Id, 0);
                            if (sw > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("switch"), sw,
                                                                     lookupEntryName(db.switches, db.switchIndexById, sw),
                                                                     QStringLiteral("=="), QStringLiteral("ON")});
                                addSwitchRef(db, sw, ev, QStringLiteral("condition"), QStringLiteral("Page condition Switch #%1").arg(sw));
                            }
                        }
                        if (ivarBool(doc, *cond, symVarV)) {
                            const int vid = ivarInt(doc, *cond, symVarId, 0);
                            const int vval = ivarInt(doc, *cond, symVarVal, 0);
                            if (vid > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("variable"), vid,
                                                                     lookupEntryName(db.variables, db.variableIndexById, vid),
                                                                     QStringLiteral(">="), QString::number(vval)});
                                addVariableRef(db, vid, ev, QStringLiteral("condition"),
                                               QStringLiteral("Page condition Var #%1 >= %2").arg(vid).arg(vval));
                            }
                        }
                        if (ivarBool(doc, *cond, symItemV)) {
                            const int iid = ivarInt(doc, *cond, symItemId, 0);
                            if (iid > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("item"), iid,
                                                                     lookupEntryName(db.items, db.itemIndexById, iid),
                                                                     QStringLiteral("has"), QStringLiteral("true")});
                            }
                        }
                        if (ivarBool(doc, *cond, symActorV)) {
                            const int aid = ivarInt(doc, *cond, symActorId, 0);
                            if (aid > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("actor"), aid,
                                                                     lookupEntryName(db.actors, db.actorIndexById, aid),
                                                                     QStringLiteral("in_party"), QStringLiteral("true")});
                            }
                        }
                    }
                    processRubyCmdList(doc, doc.objectIvar(*page, symList), symCode, symParams, ev);
                }
            }
            if (!ev.conditions.isEmpty() || !ev.mutations.isEmpty() || !ev.pictureNames.isEmpty() || !ev.scriptSnippets.isEmpty()) {
                db.events.push_back(std::move(ev));
            }
        }
    }

    hints.finalize();
}

// =========================================================================
// Engine 5: WOLF RPG Editor (loose Data/BasicData/*.dat + .project)
// =========================================================================
void parseWolfRpg(const engine::EngineProfile &profile, GameDatabase &db)
{
    parsers::wolf::WolfParseResult wr;
    parsers::wolf::parseBasicDataDir(profile.gameDir, wr);
    db.warnings.append(wr.warnings);
    if (!wr.hasLooseData) return;

    HintCollector hints(db);
    QHash<int, int> wolfRawVarToDbId;

    auto wolfCanonicalVarBase = [](const parsers::wolf::WolfDbType &t) -> int {
        const QString &n = t.name;
        if (n.contains(QStringLiteral("通常変数")) || t.index == 14) return 2000000;
        if (n.contains(QStringLiteral("文字変数")) || t.index == 4) return 3000000;
        if (n.contains(QStringLiteral("システム文字列")) || t.index == 5) return 9900000;
        if (n.contains(QStringLiteral("システム変数")) || t.index == 6) return 9000000;
        if (t.index >= 15 && t.index <= 23) return 2000000 + (t.index - 14) * 100000;
        return -1;
    };

    auto classifyAndAddType = [&](const parsers::wolf::WolfDbType &t, bool isSys, bool isChangeable) {
        const QString tname = t.name;
        const QString tlower = tname.toLower();

        if (isSys) {
            const bool isVarType = tname.contains(QStringLiteral("変数"))
                || tname.contains(QStringLiteral("文字列"))
                || tname.contains(QStringLiteral("スイッチ"))
                || tname.contains(QStringLiteral("フラグ"))
                || tlower.contains(QStringLiteral("var"))
                || tlower.contains(QStringLiteral("switch"))
                || t.index == 4 || t.index == 5 || t.index == 6 || (t.index >= 14 && t.index <= 23);
            if (!isVarType) return;
            const int canonicalBase = wolfCanonicalVarBase(t);
            for (const auto &row : t.rows) {
                const QString rname = row.name.trimmed();
                if (rname.isEmpty()) continue;
                const int id = db.variables.size() + 1;
                const int canonicalId = (canonicalBase >= 0) ? (canonicalBase + row.id) : row.id;
                db.variables.push_back(NamedEntry{id, rname, tname, tname.isEmpty() ? QStringLiteral("sysvar") : tname,
                                                  {{QStringLiteral("wolfType"), t.index},
                                                   {QStringLiteral("wolfId"), row.id},
                                                   {QStringLiteral("wolfVarId"), canonicalId}}});
                if (canonicalBase >= 0) {
                    wolfRawVarToDbId.insert(canonicalId, id);
                }
                if (!wolfRawVarToDbId.contains(row.id)) {
                    wolfRawVarToDbId.insert(row.id, id);
                }
                hints.consider(QStringLiteral("variable"), QString::number(id), rname, rname,
                               QStringLiteral("WOLF SysVar [%1 #%2]: %3").arg(tname).arg(row.id).arg(rname));
            }
            return;
        }

        QVector<NamedEntry> *targetVec = &db.items;
        QString cat = tname.isEmpty() ? QStringLiteral("wolf_item") : tname;
        if (tname.contains(QStringLiteral("武器")) || tlower.contains(QStringLiteral("weapon"))) {
            targetVec = &db.weapons;
            cat = QStringLiteral("weapon");
        } else if (tname.contains(QStringLiteral("防具")) || tlower.contains(QStringLiteral("armor"))) {
            targetVec = &db.armors;
            cat = QStringLiteral("armor");
        } else if (tname.contains(QStringLiteral("技能")) || tname.contains(QStringLiteral("スキル")) || tlower.contains(QStringLiteral("skill"))) {
            targetVec = &db.skills;
            cat = QStringLiteral("skill");
        } else if (tname.contains(QStringLiteral("敵")) || tlower.contains(QStringLiteral("enemy"))) {
            targetVec = &db.enemies;
            cat = QStringLiteral("enemy");
        } else if (tname.contains(QStringLiteral("主人公")) || tname.contains(QStringLiteral("キャラ")) || tlower.contains(QStringLiteral("actor"))
                   || (isChangeable && t.index == 0)) {
            targetVec = &db.actors;
            cat = QStringLiteral("actor");
        } else if (tname.contains(QStringLiteral("道具")) || tname.contains(QStringLiteral("アイテム")) || tlower.contains(QStringLiteral("item"))) {
            targetVec = &db.items;
            cat = QStringLiteral("item");
        } else if (isChangeable) {
            return; // skip internal unnamed changeable helper tables unless named actor/status
        } else {
            // Skip pure media/animation/BGM/SE tables in User DB so items list stays clean
            if (tname.contains(QStringLiteral("アニメ")) || tname.contains(QStringLiteral("BGM"))
                || tname.contains(QStringLiteral("SE")) || tname.contains(QStringLiteral("エフェクト"))) {
                return;
            }
        }

        for (const auto &row : t.rows) {
            const QString rname = row.name.trimmed();
            if (rname.isEmpty() || rname == QStringLiteral("--------------------")) continue;
            const QString desc = (row.strings.size() >= 2) ? row.strings[1] : QString();
            const int id = targetVec->size() + 1;
            targetVec->push_back(NamedEntry{id, rname, desc, cat,
                                            {{QStringLiteral("wolfType"), t.index}, {QStringLiteral("wolfId"), row.id}}});
            hints.consider(QStringLiteral("variable"), QStringLiteral("wolf:%1:%2").arg(t.index).arg(row.id),
                           rname, rname + QLatin1Char(' ') + desc,
                           QStringLiteral("WOLF DB [%1 #%2]: %3").arg(tname).arg(row.id).arg(rname));
        }
    };

    for (const auto &t : wr.sysTypes) classifyAndAddType(t, true, false);
    for (const auto &t : wr.userTypes) classifyAndAddType(t, false, false);
    for (const auto &t : wr.changeableTypes) classifyAndAddType(t, false, true);

    db.rebuildIdIndices();

    auto resolveWolfVarDbId = [&](int rawVar) -> int {
        const auto it = wolfRawVarToDbId.constFind(rawVar);
        if (it != wolfRawVarToDbId.constEnd()) return it.value();
        if (rawVar <= 0) return 0;
        const int newId = db.variables.size() + 1;
        db.variables.push_back(NamedEntry{newId, QStringLiteral("WolfVar_%1").arg(rawVar), {}, QStringLiteral("wolf_var"),
                                          {{QStringLiteral("wolfVarId"), rawVar}}});
        db.variableIndexById.insert(newId, db.variables.size() - 1);
        wolfRawVarToDbId.insert(rawVar, newId);
        return newId;
    };

    for (const auto &ce : wr.commonEvents) {
        const QString cname = ce.name.trimmed();
        if (cname.isEmpty() && ce.pictures.isEmpty() && ce.varReads.isEmpty() && ce.varWrites.isEmpty()) continue;
        EventSummary ev;
        ev.id = QStringLiteral("WCE:%1").arg(ce.id);
        ev.name = cname;
        ev.location = QStringLiteral("CommonEvent.dat");
        if (ce.condOp != 0) {
            const int mappedId = resolveWolfVarDbId(ce.condVar);
            const QString vname = lookupEntryName(db.variables, db.variableIndexById, mappedId);
            ev.conditions.push_back(ConditionRef{QStringLiteral("variable"), mappedId > 0 ? mappedId : ce.condVar, vname,
                                                 QStringLiteral("wolf_cond_%1").arg(ce.condOp), QString::number(ce.condVal)});
            if (mappedId > 0) {
                addVariableRef(db, mappedId, ev, QStringLiteral("condition"),
                               QStringLiteral("WOLF trigger var %1 == %2").arg(ce.condVar).arg(ce.condVal));
            }
        }
        for (int vr : ce.varReads) {
            const int mappedId = resolveWolfVarDbId(vr);
            const QString vname = lookupEntryName(db.variables, db.variableIndexById, mappedId);
            if (ev.conditions.size() < 32) {
                ev.conditions.push_back(ConditionRef{QStringLiteral("variable"), mappedId > 0 ? mappedId : vr, vname, QStringLiteral("check"), {}});
            }
            if (mappedId > 0) addVariableRef(db, mappedId, ev, QStringLiteral("condition"), QStringLiteral("WOLF cmd 111"));
        }
        for (int vw : ce.varWrites) {
            const int mappedId = resolveWolfVarDbId(vw);
            const QString vname = lookupEntryName(db.variables, db.variableIndexById, mappedId);
            if (ev.mutations.size() < 32) {
                ev.mutations.push_back(MutationRef{QStringLiteral("variable"), mappedId > 0 ? mappedId : vw, vname, QStringLiteral("set"), {}});
            }
            if (mappedId > 0) addVariableRef(db, mappedId, ev, QStringLiteral("mutation"), QStringLiteral("WOLF cmd 121"));
        }
        ev.pictureNames = ce.pictures;
        for (const QString &pic : ce.pictures) {
            hints.consider(QStringLiteral("picture"), pic, pic, pic,
                           QStringLiteral("WOLF CommonEvent #%1 (%2)").arg(ce.id).arg(cname));
        }
        hints.consider(QStringLiteral("script"), ev.id, cname, cname + QLatin1Char(' ') + ce.description,
                       QStringLiteral("WOLF CommonEvent #%1: %2").arg(ce.id).arg(cname));
        db.events.push_back(std::move(ev));
    }

    hints.finalize();
}

} // namespace detail
} // namespace gamedata
