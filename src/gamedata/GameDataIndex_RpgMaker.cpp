#include "detail/GameDataIndexInternal.h"

#include "json.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <algorithm>
#include <limits>
#include <string>

namespace gamedata {
namespace detail {
namespace {

using Json = nlohmann::json;

QString rmCompareOp(int opCode)
{
    switch (opCode) {
    case 0: return QStringLiteral("==");
    case 1: return QStringLiteral(">=");
    case 2: return QStringLiteral("<=");
    case 3: return QStringLiteral(">");
    case 4: return QStringLiteral("<");
    case 5: return QStringLiteral("!=");
    default: return QStringLiteral("==");
    }
}

QString rmVarMutOp(int opCode)
{
    switch (opCode) {
    case 0: return QStringLiteral("=");
    case 1: return QStringLiteral("+=");
    case 2: return QStringLiteral("-=");
    case 3: return QStringLiteral("*=");
    case 4: return QStringLiteral("/=");
    case 5: return QStringLiteral("%=");
    default: return QStringLiteral("=");
    }
}

QString jsonStr(const Json &j, const char *key)
{
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return {};
    const auto &s = it->get_ref<const std::string &>();
    return QString::fromUtf8(s.data(), static_cast<int>(s.size()));
}

int jsonInt(const Json &j, const char *key, int defVal = 0)
{
    const auto it = j.find(key);
    if (it == j.end()) return defVal;
    if (it->is_number_integer()) return it->get<int>();
    if (it->is_number_float()) return static_cast<int>(it->get<double>());
    return defVal;
}

bool jsonBool(const Json &j, const char *key, bool defVal = false)
{
    const auto it = j.find(key);
    if (it == j.end() || !it->is_boolean()) return defVal;
    return it->get<bool>();
}

int paramInt(const Json &params, size_t idx, int defVal = 0)
{
    if (!params.is_array() || idx >= params.size()) return defVal;
    const auto &v = params[idx];
    if (v.is_number_integer()) return v.get<int>();
    if (v.is_number_float()) return static_cast<int>(v.get<double>());
    return defVal;
}

QString paramStr(const Json &params, size_t idx)
{
    if (!params.is_array() || idx >= params.size()) return {};
    const auto &v = params[idx];
    if (!v.is_string()) return {};
    const auto &s = v.get_ref<const std::string &>();
    return QString::fromUtf8(s.data(), static_cast<int>(s.size()));
}

bool readJsonFile(const QString &path, Json &out)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    if (f.size() > kMaxLooseFileBytes) return false;
    const QByteArray bytes = f.readAll();
    if (bytes.isEmpty()) return false;
    const char *begin = bytes.constData();
    size_t len = static_cast<size_t>(bytes.size());
    if (len >= 3 && static_cast<uint8_t>(begin[0]) == 0xEF
        && static_cast<uint8_t>(begin[1]) == 0xBB && static_cast<uint8_t>(begin[2]) == 0xBF) {
        begin += 3;
        len -= 3;
    }
    out = Json::parse(begin, begin + len, nullptr, false);
    return !out.is_discarded();
}

// Strip quoted prose/dialogue string literals (containing spaces or sentence punctuation)
// from RPG Maker script commands so localized item/DVD titles or descriptions never trigger
// false-positive demosaic hints, while keeping code identifiers and quoted asset filenames intact.
QString stripScriptQuotedProse(const QString &script)
{
    QString out;
    out.reserve(script.size());
    const int n = script.size();
    int i = 0;
    while (i < n) {
        const QChar ch = script[i];
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
            const QChar quote = ch;
            int j = i + 1;
            bool isProse = false;
            while (j < n) {
                const QChar c = script[j];
                if (c == QLatin1Char('\\') && j + 1 < n) {
                    j += 2;
                    continue;
                }
                if (c == quote) break;
                if (c.isSpace() || c == QLatin1Char(',') || c == QLatin1Char(':')
                    || c == QLatin1Char('!') || c == QLatin1Char('?')
                    || c == QChar(0xFF0C) || c == QChar(0xFF1A) || c == QChar(0x3002)
                    || c == QChar(0x3001) || c == QChar(0xFF01) || c == QChar(0xFF1F)) {
                    isProse = true;
                }
                ++j;
            }
            if (j < n && script[j] == quote) {
                if (isProse) {
                    out.append(quote);
                    out.append(quote);
                } else {
                    out.append(script.mid(i, j - i + 1));
                }
                i = j + 1;
                continue;
            }
        }
        out.append(ch);
        ++i;
    }
    return out;
}

} // namespace

// Shared RPG Maker command decoder for MV/MZ (JSON) and Ruby/RGSS (Marshal)
void decodeRmCommand(GameDatabase &db,
                     HintCollector &hints,
                     EventSummary &ev,
                     QSet<QString> &seenPictures,
                     int code,
                     const QVector<int> &iParams,
                     const QVector<QString> &sParams)
{
    auto pInt = [&](int idx, int defVal = 0) -> int {
        return (idx >= 0 && idx < iParams.size()) ? iParams[idx] : defVal;
    };
    auto pStr = [&](int idx) -> QString {
        return (idx >= 0 && idx < sParams.size()) ? sParams[idx] : QString();
    };

    switch (code) {
    case 111: { // Conditional Branch
        const int type = pInt(0, -1);
        if (type == 0) {
            const int swId = pInt(1, 0);
            const QString val = (pInt(2, 0) == 0) ? QStringLiteral("ON") : QStringLiteral("OFF");
            const QString nm = lookupEntryName(db.switches, db.switchIndexById, swId);
            if (ev.conditions.size() < 64) {
                ev.conditions.push_back(ConditionRef{QStringLiteral("switch"), swId, nm, QStringLiteral("=="), val});
            }
            addSwitchRef(db, swId, ev, QStringLiteral("condition"), QStringLiteral("Switch #%1 == %2").arg(swId).arg(val));
        } else if (type == 1) {
            const int varId = pInt(1, 0);
            const int cmpType = pInt(2, 0);
            const int rhs = pInt(3, 0);
            const QString op = rmCompareOp(pInt(4, 0));
            const QString valStr = (cmpType == 0) ? QString::number(rhs) : QStringLiteral("Var#%1").arg(rhs);
            const QString nm = lookupEntryName(db.variables, db.variableIndexById, varId);
            if (ev.conditions.size() < 64) {
                ev.conditions.push_back(ConditionRef{QStringLiteral("variable"), varId, nm, op, valStr});
            }
            addVariableRef(db, varId, ev, QStringLiteral("condition"),
                           QStringLiteral("Var #%1 %2 %3").arg(varId).arg(op, valStr));
            if (cmpType == 1 && rhs > 0) {
                addVariableRef(db, rhs, ev, QStringLiteral("condition"),
                               QStringLiteral("Compared against Var #%1").arg(varId));
            }
        } else if (type == 4) {
            const int actorId = pInt(1, 0);
            if (ev.conditions.size() < 64) {
                ev.conditions.push_back(ConditionRef{QStringLiteral("actor"), actorId,
                                                     lookupEntryName(db.actors, db.actorIndexById, actorId),
                                                     QStringLiteral("check"), QString::number(pInt(2, 0))});
            }
        } else if (type == 7) {
            if (ev.conditions.size() < 64) {
                ev.conditions.push_back(ConditionRef{QStringLiteral("gold"), 0, QStringLiteral("Gold"),
                                                     pInt(2, 0) == 0 ? QStringLiteral(">=") : QStringLiteral("<="),
                                                     QString::number(pInt(1, 0))});
            }
        } else if (type == 8 || type == 9 || type == 10) {
            const int itemId = pInt(1, 0);
            const QString kind = (type == 8) ? QStringLiteral("item")
                               : (type == 9) ? QStringLiteral("weapon") : QStringLiteral("armor");
            const QString nm = (type == 8) ? lookupEntryName(db.items, db.itemIndexById, itemId)
                             : (type == 9) ? lookupEntryName(db.weapons, db.weaponIndexById, itemId)
                                           : lookupEntryName(db.armors, db.armorIndexById, itemId);
            if (ev.conditions.size() < 64) {
                ev.conditions.push_back(ConditionRef{kind, itemId, nm, QStringLiteral("has"), QStringLiteral("true")});
            }
        } else if (type == 12) {
            const QString script = pStr(1);
            if (!script.isEmpty()) {
                if (ev.conditions.size() < 64) {
                    ev.conditions.push_back(ConditionRef{QStringLiteral("script"), 0, {}, QStringLiteral("eval"), script.left(160)});
                }
                if (ev.scriptSnippets.size() < 16) ev.scriptSnippets.push_back(script.left(200));
                hints.consider(QStringLiteral("script"), ev.id + QStringLiteral(":cond"), ev.name, stripScriptQuotedProse(script),
                               QStringLiteral("Conditional script in %1 (%2)").arg(ev.name, ev.location));
            }
        }
        break;
    }
    case 121: { // Control Switches
        const int startId = pInt(0, 0);
        const int64_t endId64 = std::min<int64_t>(int64_t(pInt(1, startId)), int64_t(startId) + 256);
        const QString val = (pInt(2, 0) == 0) ? QStringLiteral("ON") : QStringLiteral("OFF");
        for (int64_t sid64 = startId; sid64 <= endId64; ++sid64) {
            if (sid64 <= 0 || sid64 > std::numeric_limits<int>::max()) continue;
            const int sid = static_cast<int>(sid64);
            const QString nm = lookupEntryName(db.switches, db.switchIndexById, sid);
            if (ev.mutations.size() < 64) {
                ev.mutations.push_back(MutationRef{QStringLiteral("switch"), sid, nm, QStringLiteral("="), val});
            }
            addSwitchRef(db, sid, ev, QStringLiteral("mutation"), QStringLiteral("Set Switch #%1 = %2").arg(sid).arg(val));
        }
        break;
    }
    case 122: { // Control Variables
        const int startId = pInt(0, 0);
        const int64_t endId64 = std::min<int64_t>(int64_t(pInt(1, startId)), int64_t(startId) + 256);
        const QString op = rmVarMutOp(pInt(2, 0));
        const int operandType = pInt(3, 0);
        const QString valStr = (operandType == 0) ? QString::number(pInt(4, 0))
                             : (operandType == 1) ? QStringLiteral("Var#%1").arg(pInt(4, 0))
                             : (operandType == 4) ? pStr(4).left(80)
                                                  : QStringLiteral("operand(%1)").arg(operandType);
        for (int64_t vid64 = startId; vid64 <= endId64; ++vid64) {
            if (vid64 <= 0 || vid64 > std::numeric_limits<int>::max()) continue;
            const int vid = static_cast<int>(vid64);
            const QString nm = lookupEntryName(db.variables, db.variableIndexById, vid);
            if (ev.mutations.size() < 64) {
                ev.mutations.push_back(MutationRef{QStringLiteral("variable"), vid, nm, op, valStr});
            }
            addVariableRef(db, vid, ev, QStringLiteral("mutation"),
                           QStringLiteral("Var #%1 %2 %3").arg(vid).arg(op, valStr));
        }
        break;
    }
    case 125: { // Change Gold
        const QString op = (pInt(0, 0) == 0) ? QStringLiteral("+=") : QStringLiteral("-=");
        const QString val = (pInt(1, 0) == 0) ? QString::number(pInt(2, 0)) : QStringLiteral("Var#%1").arg(pInt(2, 0));
        if (ev.mutations.size() < 64) {
            ev.mutations.push_back(MutationRef{QStringLiteral("gold"), 0, QStringLiteral("Gold"), op, val});
        }
        break;
    }
    case 126:
    case 127:
    case 128: { // Change Items / Weapons / Armors
        const int itemId = pInt(0, 0);
        const QString op = (pInt(1, 0) == 0) ? QStringLiteral("+=") : QStringLiteral("-=");
        const QString val = (pInt(2, 0) == 0) ? QString::number(pInt(3, 0)) : QStringLiteral("Var#%1").arg(pInt(3, 0));
        const QString kind = (code == 126) ? QStringLiteral("item")
                           : (code == 127) ? QStringLiteral("weapon") : QStringLiteral("armor");
        const QString nm = (code == 126) ? lookupEntryName(db.items, db.itemIndexById, itemId)
                         : (code == 127) ? lookupEntryName(db.weapons, db.weaponIndexById, itemId)
                                         : lookupEntryName(db.armors, db.armorIndexById, itemId);
        if (ev.mutations.size() < 64) {
            ev.mutations.push_back(MutationRef{kind, itemId, nm, op, val});
        }
        break;
    }
    case 231: { // Show Picture
        const QString pic = pStr(1);
        if (!pic.isEmpty()) {
            if (ev.pictureNames.size() < 32 && !seenPictures.contains(pic)) {
                seenPictures.insert(pic);
                ev.pictureNames.push_back(pic);
            }
            hints.consider(QStringLiteral("picture"), pic, pic, pic,
                           QStringLiteral("ShowPicture in %1 (%2)").arg(ev.name, ev.location));
        }
        break;
    }
    case 355:
    case 655: { // Script
        const QString script = pStr(0);
        if (!script.isEmpty()) {
            if (ev.scriptSnippets.size() < 16) ev.scriptSnippets.push_back(script.left(200));
            hints.consider(QStringLiteral("script"), ev.id + QStringLiteral(":script"), ev.name, stripScriptQuotedProse(script),
                           QStringLiteral("Script in %1 (%2): %3").arg(ev.name, ev.location, script.left(120)));
        }
        break;
    }
    default:
        break;
    }
}

void scanRmDemosaicNames(GameDatabase &db, HintCollector &hints)
{
    for (const auto &sw : db.switches) {
        hints.consider(QStringLiteral("switch"), QString::number(sw.id), sw.name, sw.name,
                       QStringLiteral("Switch #%1: %2").arg(sw.id).arg(sw.name));
    }
    for (const auto &v : db.variables) {
        hints.consider(QStringLiteral("variable"), QString::number(v.id), v.name, v.name,
                       QStringLiteral("Variable #%1: %2").arg(v.id).arg(v.name));
    }
}

// =========================================================================
// Engine 1: RPG Maker MV / MZ (JSON)
// =========================================================================
void parseRpgMakerMvMz(const engine::EngineProfile &profile, GameDatabase &db)
{
    const QDir root(profile.gameDir);
    QString dataDirPath = root.filePath(QStringLiteral("data"));
    QString jsDirPath = root.filePath(QStringLiteral("js"));
    QString picturesDirPath = root.filePath(QStringLiteral("img/pictures"));
    if (!QFileInfo::exists(dataDirPath + QStringLiteral("/System.json"))) {
        if (QFileInfo::exists(root.filePath(QStringLiteral("www/data/System.json")))) {
            dataDirPath = root.filePath(QStringLiteral("www/data"));
            jsDirPath = root.filePath(QStringLiteral("www/js"));
            picturesDirPath = root.filePath(QStringLiteral("www/img/pictures"));
        } else {
            db.warnings.push_back(QStringLiteral("RPG Maker System.json not found in data/ or www/data/"));
            return;
        }
    }
    const QDir dataDir(dataDirPath);
    HintCollector hints(db);

    // 1. System.json (switches & variables)
    Json sysJson;
    if (readJsonFile(dataDir.filePath(QStringLiteral("System.json")), sysJson) && sysJson.is_object()) {
        if (auto it = sysJson.find("switches"); it != sysJson.end() && it->is_array()) {
            for (size_t i = 1; i < it->size(); ++i) {
                if (!(*it)[i].is_string()) continue;
                const auto &s = (*it)[i].get_ref<const std::string &>();
                const QString name = QString::fromUtf8(s.data(), static_cast<int>(s.size())).trimmed();
                if (name.isEmpty()) continue;
                db.switches.push_back(NamedEntry{int(i), name, {}, QStringLiteral("switch"), {}});
            }
        }
        if (auto it = sysJson.find("variables"); it != sysJson.end() && it->is_array()) {
            for (size_t i = 1; i < it->size(); ++i) {
                if (!(*it)[i].is_string()) continue;
                const auto &s = (*it)[i].get_ref<const std::string &>();
                const QString name = QString::fromUtf8(s.data(), static_cast<int>(s.size())).trimmed();
                if (name.isEmpty()) continue;
                db.variables.push_back(NamedEntry{int(i), name, {}, QStringLiteral("variable"), {}});
            }
        }
    }

    // 2. Database arrays
    auto loadArrayDb = [&](const QString &fileName, const QString &cat, QVector<NamedEntry> &dst, bool isActor = false, bool isEnemy = false) {
        Json arr;
        if (!readJsonFile(dataDir.filePath(fileName), arr) || !arr.is_array()) return;
        dst.reserve(int(arr.size()));
        for (const auto &obj : arr) {
            if (!obj.is_object()) continue;
            const int id = jsonInt(obj, "id", 0);
            const QString name = jsonStr(obj, "name").trimmed();
            if (id <= 0 || name.isEmpty()) continue;
            QString desc = isActor ? jsonStr(obj, "profile") : jsonStr(obj, "description");
            QJsonObject extra;
            if (obj.contains("price")) extra.insert(QStringLiteral("price"), jsonInt(obj, "price", 0));
            if (isEnemy) {
                extra.insert(QStringLiteral("gold"), jsonInt(obj, "gold", 0));
                extra.insert(QStringLiteral("exp"), jsonInt(obj, "exp", 0));
            }
            dst.push_back(NamedEntry{id, name, desc, cat, extra});
        }
    };
    loadArrayDb(QStringLiteral("Items.json"), QStringLiteral("item"), db.items);
    loadArrayDb(QStringLiteral("Weapons.json"), QStringLiteral("weapon"), db.weapons);
    loadArrayDb(QStringLiteral("Armors.json"), QStringLiteral("armor"), db.armors);
    loadArrayDb(QStringLiteral("Skills.json"), QStringLiteral("skill"), db.skills);
    loadArrayDb(QStringLiteral("Actors.json"), QStringLiteral("actor"), db.actors, true, false);
    loadArrayDb(QStringLiteral("Enemies.json"), QStringLiteral("enemy"), db.enemies, false, true);

    db.rebuildIdIndices();
    scanRmDemosaicNames(db, hints);

    // 3. js/plugins.js demosaic plugin hints
    {
        QFile pf(QDir(jsDirPath).filePath(QStringLiteral("plugins.js")));
        if (pf.open(QIODevice::ReadOnly)) {
            const QByteArray raw = pf.read(2 * 1024 * 1024);
            const int lbr = raw.indexOf('[');
            const int rbr = raw.lastIndexOf(']');
            if (lbr >= 0 && rbr > lbr) {
                const Json pArr = Json::parse(raw.constData() + lbr, raw.constData() + rbr + 1, nullptr, false);
                if (pArr.is_array()) {
                    for (const auto &p : pArr) {
                        if (!p.is_object()) continue;
                        const QString name = jsonStr(p, "name");
                        const QString desc = jsonStr(p, "description");
                        hints.consider(QStringLiteral("plugin"), name, name, name + QLatin1Char(' ') + desc,
                                       QStringLiteral("Plugin %1 (%2): %3")
                                           .arg(name, jsonBool(p, "status") ? QStringLiteral("enabled") : QStringLiteral("disabled"), desc.left(100)));
                    }
                }
            }
        }
    }

    auto processCmdArray = [&](const Json &list, EventSummary &ev) {
        if (!list.is_array()) return;
        QSet<QString> seenPictures(ev.pictureNames.begin(), ev.pictureNames.end());
        for (const auto &cmd : list) {
            if (!cmd.is_object()) continue;
            const int code = jsonInt(cmd, "code", 0);
            if (code != 111 && code != 121 && code != 122 && code != 125
                && code != 126 && code != 127 && code != 128 && code != 231 && code != 355 && code != 655) {
                continue;
            }
            const auto pit = cmd.find("parameters");
            QVector<int> iParams;
            QVector<QString> sParams;
            if (pit != cmd.end() && pit->is_array()) {
                const int n = std::min<int>(int(pit->size()), 8);
                iParams.resize(n);
                sParams.resize(n);
                for (int i = 0; i < n; ++i) {
                    iParams[i] = paramInt(*pit, size_t(i), 0);
                    sParams[i] = paramStr(*pit, size_t(i));
                }
            }
            decodeRmCommand(db, hints, ev, seenPictures, code, iParams, sParams);
        }
    };

    // 4. CommonEvents.json
    Json ceJson;
    if (readJsonFile(dataDir.filePath(QStringLiteral("CommonEvents.json")), ceJson) && ceJson.is_array()) {
        for (const auto &ce : ceJson) {
            if (!ce.is_object()) continue;
            const int id = jsonInt(ce, "id", 0);
            if (id <= 0) continue;
            EventSummary ev;
            ev.id = QStringLiteral("CE:%1").arg(id);
            ev.name = jsonStr(ce, "name").trimmed();
            ev.location = QStringLiteral("CommonEvents");
            const int swId = jsonInt(ce, "switchId", 0);
            if (swId > 0) {
                const QString swName = lookupEntryName(db.switches, db.switchIndexById, swId);
                ev.conditions.push_back(ConditionRef{QStringLiteral("switch"), swId, swName, QStringLiteral("trigger"), QStringLiteral("ON")});
                addSwitchRef(db, swId, ev, QStringLiteral("condition"), QStringLiteral("CommonEvent trigger Switch #%1").arg(swId));
            }
            if (auto lit = ce.find("list"); lit != ce.end()) {
                processCmdArray(*lit, ev);
            }
            if (!ev.name.isEmpty() || !ev.conditions.isEmpty() || !ev.mutations.isEmpty()
                || !ev.pictureNames.isEmpty() || !ev.scriptSnippets.isEmpty()) {
                hints.consider(QStringLiteral("script"), ev.id, ev.name, ev.name,
                               QStringLiteral("CommonEvent #%1: %2").arg(id).arg(ev.name));
                db.events.push_back(std::move(ev));
            }
        }
    }

    // 5. MapInfos.json + MapXXX.json
    QHash<int, QString> mapNames;
    Json mapInfos;
    if (readJsonFile(dataDir.filePath(QStringLiteral("MapInfos.json")), mapInfos) && mapInfos.is_array()) {
        for (const auto &mi : mapInfos) {
            if (!mi.is_object()) continue;
            const int id = jsonInt(mi, "id", 0);
            if (id > 0) mapNames.insert(id, jsonStr(mi, "name"));
        }
    }

    const QFileInfoList mapFiles = dataDir.entryInfoList({QStringLiteral("Map*.json")}, QDir::Files, QDir::Name);
    for (const QFileInfo &mfi : mapFiles) {
        const QString base = mfi.completeBaseName();
        if (base.compare(QStringLiteral("MapInfos"), Qt::CaseInsensitive) == 0) continue;
        bool okId = false;
        const int mapId = base.mid(3).toInt(&okId);
        if (!okId) continue;
        Json mapJson;
        if (!readJsonFile(mfi.absoluteFilePath(), mapJson) || !mapJson.is_object()) continue;
        const auto evIt = mapJson.find("events");
        if (evIt == mapJson.end() || !evIt->is_array()) continue;

        const QString mapLabel = mapNames.contains(mapId) && !mapNames.value(mapId).isEmpty()
            ? QStringLiteral("Map%1 (%2)").arg(mapId, 3, 10, QLatin1Char('0')).arg(mapNames.value(mapId))
            : base;

        for (const auto &mev : *evIt) {
            if (!mev.is_object()) continue;
            const int evId = jsonInt(mev, "id", 0);
            if (evId <= 0) continue;
            EventSummary ev;
            ev.id = QStringLiteral("M%1:E%2").arg(mapId).arg(evId);
            ev.name = jsonStr(mev, "name").trimmed();
            ev.location = mapLabel;

            if (auto pagesIt = mev.find("pages"); pagesIt != mev.end() && pagesIt->is_array()) {
                for (const auto &page : *pagesIt) {
                    if (!page.is_object()) continue;
                    if (auto condIt = page.find("conditions"); condIt != page.end() && condIt->is_object()) {
                        const Json &c = *condIt;
                        if (jsonBool(c, "switch1Valid")) {
                            const int sw = jsonInt(c, "switch1Id", 0);
                            if (sw > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("switch"), sw,
                                                                     lookupEntryName(db.switches, db.switchIndexById, sw),
                                                                     QStringLiteral("=="), QStringLiteral("ON")});
                                addSwitchRef(db, sw, ev, QStringLiteral("condition"), QStringLiteral("Page condition Switch #%1").arg(sw));
                            }
                        }
                        if (jsonBool(c, "switch2Valid")) {
                            const int sw = jsonInt(c, "switch2Id", 0);
                            if (sw > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("switch"), sw,
                                                                     lookupEntryName(db.switches, db.switchIndexById, sw),
                                                                     QStringLiteral("=="), QStringLiteral("ON")});
                                addSwitchRef(db, sw, ev, QStringLiteral("condition"), QStringLiteral("Page condition Switch #%1").arg(sw));
                            }
                        }
                        if (jsonBool(c, "variableValid")) {
                            const int vid = jsonInt(c, "variableId", 0);
                            const int vval = jsonInt(c, "variableValue", 0);
                            if (vid > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("variable"), vid,
                                                                     lookupEntryName(db.variables, db.variableIndexById, vid),
                                                                     QStringLiteral(">="), QString::number(vval)});
                                addVariableRef(db, vid, ev, QStringLiteral("condition"),
                                               QStringLiteral("Page condition Var #%1 >= %2").arg(vid).arg(vval));
                            }
                        }
                        if (jsonBool(c, "itemValid")) {
                            const int iid = jsonInt(c, "itemId", 0);
                            if (iid > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("item"), iid,
                                                                     lookupEntryName(db.items, db.itemIndexById, iid),
                                                                     QStringLiteral("has"), QStringLiteral("true")});
                            }
                        }
                        if (jsonBool(c, "actorValid")) {
                            const int aid = jsonInt(c, "actorId", 0);
                            if (aid > 0) {
                                ev.conditions.push_back(ConditionRef{QStringLiteral("actor"), aid,
                                                                     lookupEntryName(db.actors, db.actorIndexById, aid),
                                                                     QStringLiteral("in_party"), QStringLiteral("true")});
                            }
                        }
                    }
                    if (auto listIt = page.find("list"); listIt != page.end()) {
                        processCmdArray(*listIt, ev);
                    }
                }
            }
            if (!ev.conditions.isEmpty() || !ev.mutations.isEmpty() || !ev.pictureNames.isEmpty() || !ev.scriptSnippets.isEmpty()) {
                db.events.push_back(std::move(ev));
            }
        }
    }

    // 6. Flat O(N) scan of img/pictures/ (zero recursion) for mosaic picture assets
    const QDir picturesDir(picturesDirPath);
    if (picturesDir.exists()) {
        const QStringList picFiles = picturesDir.entryList(QDir::Files | QDir::NoDotAndDotDot);
        for (const QString &fileName : picFiles) {
            const int dot = fileName.lastIndexOf(QLatin1Char('.'));
            const QString baseName = (dot > 0) ? fileName.left(dot) : fileName;
            hints.consider(QStringLiteral("picture"), baseName, fileName, fileName,
                           QStringLiteral("img/pictures/%1").arg(fileName));
        }
    }

    hints.finalize();
}

} // namespace detail
} // namespace gamedata
