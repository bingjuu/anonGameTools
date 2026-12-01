#include "GameDataIndex.h"

#include "json.hpp"
#include "parsers/RgssArchive.h"
#include "parsers/RubyMarshal.h"
#include "parsers/WolfDatParser.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QtConcurrent/QtConcurrent>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>

namespace gamedata {
namespace {

using Json = nlohmann::json;

struct DemosaicMatch {
    bool matched = false;
    double confidence = 0.0;
    QString keyword;
};

DemosaicMatch matchDemosaicKeyword(const QString &text)
{
    if (text.isEmpty()) return {};
    const QString lower = text.toLower();

    auto hasStrongExplicit = [&lower]() -> bool {
        static constexpr const char *kStrongAscii[] = {
            "mosaic", "mozaic", "censor", "uncensor", "decensor", "demosaic",
        };
        for (const char *s : kStrongAscii) {
            if (lower.contains(QLatin1String(s))) return true;
        }
        static const QString kStrongCjk[] = {
            QStringLiteral("モザイク"),
            QStringLiteral("無修正"),
            QStringLiteral("无修正"),
            QStringLiteral("马赛克"),
            QStringLiteral("馬賽克"),
            QStringLiteral("去码"),
            QStringLiteral("去马"),
            QStringLiteral("无码"),
        };
        for (const auto &s : kStrongCjk) {
            if (lower.contains(s)) return true;
        }
        return false;
    };

    static const QString kUiBlurNoise[] = {
        QStringLiteral("背景ぼかし"),
        QStringLiteral("shop背景"),
        QStringLiteral("dialogue_blur"),
        QStringLiteral("dialog_blur"),
        QStringLiteral("bg_blur"),
        QStringLiteral("background_blur"),
        QStringLiteral("ui_blur"),
        QStringLiteral("menu_blur"),
        QStringLiteral("screen_blur"),
        QStringLiteral("fade_blur"),
        QStringLiteral("motion_blur"),
    };
    for (const auto &noise : kUiBlurNoise) {
        if (lower.contains(noise) && !hasStrongExplicit()) {
            return {};
        }
    }

    struct Pattern {
        const char *needle;
        double confidence;
    };
    static constexpr Pattern kPatterns[] = {
        {"uncensor",       0.95},
        {"decensor",       0.95},
        {"demosaic",       0.95},
        {"mosaicfilter",   0.95},
        {"pixelatefilter", 0.95},
        {"clearmosaic",    0.95},
        {"censored_blur",  0.95},
        {"censor_blur",    0.95},
        {"mosaic",         0.92},
        {"mozaic",         0.92},
        {"censor",         0.90},
        {"pixelate",       0.85},
        {"blurfilter",     0.85},
        {"xray",           0.78},
        {"x-ray",          0.78},
    };
    for (const auto &p : kPatterns) {
        const QLatin1String needle(p.needle);
        if (lower.contains(needle)) {
            return {true, p.confidence, QString::fromLatin1(p.needle)};
        }
    }

    static const QPair<QString, double> kCjkPatterns[] = {
        {QStringLiteral("局部モザイク"), 0.95},
        {QStringLiteral("モザイク"),     0.95},
        {QStringLiteral("無修正"),       0.95},
        {QStringLiteral("无修正"),       0.95},
        {QStringLiteral("去码"),         0.95},
        {QStringLiteral("去马"),         0.95},
        {QStringLiteral("马赛克"),       0.93},
        {QStringLiteral("馬賽克"),       0.93},
        {QStringLiteral("无码"),         0.93},
        {QStringLiteral("局部修正"),     0.92},
        {QStringLiteral("反和谐"),       0.92},
        {QStringLiteral("局部ぼかし"),   0.90},
        {QStringLiteral("黒海苔"),       0.88},
        {QStringLiteral("白消し"),       0.86},
        {QStringLiteral("圣光"),         0.86},
        {QStringLiteral("聖光"),         0.86},
        {QStringLiteral("ぼかし"),       0.85},
    };
    for (const auto &p : kCjkPatterns) {
        if (lower.contains(p.first)) {
            return {true, p.second, p.first};
        }
    }
    return {};
}

class HintCollector {
public:
    explicit HintCollector(GameDatabase &db) : m_db(db) {}

    void consider(const QString &kind,
                  const QString &target,
                  const QString &name,
                  const QString &textToMatch,
                  const QString &evidence)
    {
        const DemosaicMatch m = matchDemosaicKeyword(textToMatch);
        if (!m.matched) return;
        const QString dedupKey = kind + QLatin1Char('|') + target;
        if (m_seen.contains(dedupKey)) return;

        constexpr int kSoftCap = 300;
        constexpr int kHardCap = 2000;
        if (m_db.demosaicHints.size() >= kHardCap) return;
        // Once past soft cap, still accept high-confidence hints so they are never shadowed by low-confidence ones
        if (m_db.demosaicHints.size() >= kSoftCap && m.confidence < 0.85) return;

        m_seen.insert(dedupKey);
        DemosaicHint h;
        h.kind = kind;
        h.target = target;
        h.name = name;
        h.evidence = evidence.isEmpty() ? (QStringLiteral("keyword:") + m.keyword) : evidence;
        h.confidence = m.confidence;
        m_db.demosaicHints.push_back(std::move(h));
    }

    void finalize()
    {
        std::stable_sort(m_db.demosaicHints.begin(), m_db.demosaicHints.end(),
                         [](const DemosaicHint &a, const DemosaicHint &b) {
                             return a.confidence > b.confidence;
                         });
        if (m_db.demosaicHints.size() > 300) {
            m_db.demosaicHints.resize(300);
        }
    }

private:
    GameDatabase &m_db;
    QSet<QString> m_seen;
};

QString lookupEntryName(const QVector<NamedEntry> &vec, const QHash<int, int> &idxById, int id)
{
    const auto it = idxById.constFind(id);
    if (it != idxById.constEnd() && it.value() >= 0 && it.value() < vec.size()) {
        return vec[it.value()].name;
    }
    return {};
}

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

void addSwitchRef(GameDatabase &db, int switchId, const EventSummary &ev, const QString &role, const QString &detail)
{
    if (switchId <= 0) return;
    auto &refs = db.switchRefs[switchId];
    if (refs.size() >= 128) return;
    refs.push_back(EventRef{ev.id, ev.name, ev.location, role, detail});
}

void addVariableRef(GameDatabase &db, int varId, const EventSummary &ev, const QString &role, const QString &detail)
{
    if (varId <= 0) return;
    auto &refs = db.variableRefs[varId];
    if (refs.size() >= 128) return;
    refs.push_back(EventRef{ev.id, ev.name, ev.location, role, detail});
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

constexpr qint64 kMaxLooseFileBytes = 128LL * 1024LL * 1024LL;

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

// Shared RPG Maker command decoder for MV/MZ (JSON) and Ruby/RGSS (Marshal)
void decodeRmCommand(GameDatabase &db,
                     HintCollector &hints,
                     EventSummary &ev,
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
            if (ev.pictureNames.size() < 32 && !ev.pictureNames.contains(pic)) {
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
            decodeRmCommand(db, hints, ev, code, iParams, sParams);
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
            decodeRmCommand(db, hints, ev, code, iParams, sParams);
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
// Engine 3: Twine / SugarCube HTML (O(1)-buffer streaming chunked scanner)
// =========================================================================
QString unescapeHtmlSimple(std::string_view sv)
{
    std::string out;
    out.reserve(sv.size());
    for (size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == '&') {
            if (sv.substr(i, 4) == "&lt;") { out.push_back('<'); i += 3; continue; }
            if (sv.substr(i, 4) == "&gt;") { out.push_back('>'); i += 3; continue; }
            if (sv.substr(i, 5) == "&amp;") { out.push_back('&'); i += 4; continue; }
            if (sv.substr(i, 6) == "&quot;") { out.push_back('"'); i += 5; continue; }
            if (sv.substr(i, 5) == "&#39;") { out.push_back('\''); i += 4; continue; }
        }
        out.push_back(sv[i]);
    }
    return QString::fromUtf8(out.data(), static_cast<int>(out.size()));
}

bool extractHtmlAttr(std::string_view tag, std::string_view attrName, std::string_view &outVal)
{
    size_t pos = 0;
    while (pos < tag.size()) {
        const size_t found = tag.find(attrName, pos);
        if (found == std::string_view::npos) return false;
        const bool boundaryOk = (found == 0 || std::isspace(static_cast<unsigned char>(tag[found - 1])));
        const size_t after = found + attrName.size();
        if (boundaryOk && after + 1 < tag.size() && tag[after] == '=' && tag[after + 1] == '"') {
            const size_t valStart = after + 2;
            const size_t valEnd = tag.find('"', valStart);
            if (valEnd == std::string_view::npos) return false;
            outVal = tag.substr(valStart, valEnd - valStart);
            return true;
        }
        pos = found + 1;
    }
    return false;
}

inline bool isIdentChar(char c)
{
    const unsigned char u = static_cast<unsigned char>(c);
    return std::isalnum(u) || c == '_';
}

void parseTwineSugarCube(const engine::EngineProfile &profile, GameDatabase &db)
{
    QString htmlPath;
    if (QFileInfo::exists(profile.targetPath)
        && (profile.targetPath.endsWith(QStringLiteral(".html"), Qt::CaseInsensitive)
            || profile.targetPath.endsWith(QStringLiteral(".htm"), Qt::CaseInsensitive))) {
        htmlPath = profile.targetPath;
    } else {
        const QDir dir(profile.gameDir);
        qint64 bestSize = -1;
        for (const QFileInfo &fi : dir.entryInfoList({QStringLiteral("*.html"), QStringLiteral("*.htm")}, QDir::Files)) {
            if (fi.size() > bestSize) {
                bestSize = fi.size();
                htmlPath = fi.absoluteFilePath();
            }
        }
    }
    if (htmlPath.isEmpty()) {
        db.warnings.push_back(QStringLiteral("No HTML story file found for SugarCube pre-parser"));
        return;
    }

    QFile f(htmlPath);
    if (!f.open(QIODevice::ReadOnly)) {
        db.warnings.push_back(QStringLiteral("Failed to open HTML story: %1").arg(htmlPath));
        return;
    }

    HintCollector hints(db);
    std::unordered_map<std::string, int> varIdMap;
    varIdMap.reserve(4096);

    auto internVar = [&](std::string_view varName) -> int {
        std::string key(varName);
        auto it = varIdMap.find(key);
        if (it != varIdMap.end()) return it->second;
        const int id = db.variables.size() + 1;
        const QString qname = QString::fromUtf8(key.data(), static_cast<int>(key.size()));
        db.variables.push_back(NamedEntry{id, qname, {}, QStringLiteral("sugarcube"), {}});
        varIdMap.emplace(std::move(key), id);
        hints.consider(QStringLiteral("variable"), qname, qname, qname, QStringLiteral("SugarCube variable %1").arg(qname));
        return id;
    };

    auto scanPassage = [&](std::string_view openTag, std::string_view body) {
        std::string_view pidSv, nameSv, tagsSv;
        if (!extractHtmlAttr(openTag, "pid", pidSv)) return;
        extractHtmlAttr(openTag, "name", nameSv);
        extractHtmlAttr(openTag, "tags", tagsSv);

        EventSummary ev;
        ev.id = QStringLiteral("P:") + unescapeHtmlSimple(pidSv);
        ev.name = unescapeHtmlSimple(nameSv);
        ev.location = tagsSv.empty() ? QStringLiteral("passage") : unescapeHtmlSimple(tagsSv);

        if (!ev.name.isEmpty()) {
            hints.consider(QStringLiteral("passage"), ev.id, ev.name, ev.name + QLatin1Char(' ') + ev.location,
                           QStringLiteral("Passage %1 [%2]").arg(ev.name, ev.location));
        }

        // Scan SugarCube macros linearly: supports both literal <<...>> and HTML-escaped &lt;&lt;...&gt;&gt;
        size_t pos = 0;
        const size_t n = body.size();
        while (pos + 4 < n) {
            size_t openLen = 0;
            bool escaped = false;
            size_t start = std::string_view::npos;
            for (size_t i = pos; i + 1 < n; ++i) {
                if (body[i] == '<' && body[i + 1] == '<') {
                    start = i;
                    openLen = 2;
                    escaped = false;
                    break;
                }
                if (body[i] == '&' && i + 7 < n && body.substr(i, 8) == "&lt;&lt;") {
                    start = i;
                    openLen = 8;
                    escaped = true;
                    break;
                }
            }
            if (start == std::string_view::npos) break;
            const size_t contentStart = start + openLen;
            const size_t closePos = escaped ? body.find("&gt;&gt;", contentStart) : body.find(">>", contentStart);
            if (closePos == std::string_view::npos) break;
            pos = closePos + (escaped ? 8 : 2);

            std::string_view macro = body.substr(contentStart, closePos - contentStart);
            while (!macro.empty() && std::isspace(static_cast<unsigned char>(macro.front()))) macro.remove_prefix(1);
            if (macro.size() < 3) continue;

            bool isSet = false;
            bool isIf = false;
            size_t exprOff = 0;
            if (macro.size() > 4 && (macro.substr(0, 4) == "set " || macro.substr(0, 4) == "run ")) {
                isSet = true;
                exprOff = 4;
            } else if (macro.size() > 3 && macro.substr(0, 3) == "if ") {
                isIf = true;
                exprOff = 3;
            } else if (macro.size() > 7 && macro.substr(0, 7) == "elseif ") {
                isIf = true;
                exprOff = 7;
            }
            if (!isSet && !isIf) continue;

            const std::string_view expr = macro.substr(exprOff);
            // Extract $varName identifiers linearly
            size_t j = 0;
            bool firstVarInSet = true;
            while (j + 1 < expr.size()) {
                if (expr[j] == '$' && (std::isalpha(static_cast<unsigned char>(expr[j + 1])) || expr[j + 1] == '_')) {
                    size_t k = j + 2;
                    while (k < expr.size() && isIdentChar(expr[k])) ++k;
                    const std::string_view vname = expr.substr(j, k - j);
                    const int vid = internVar(vname);
                    const QString qvname = QString::fromUtf8(vname.data(), static_cast<int>(vname.size()));
                    if (isSet && firstVarInSet) {
                        firstVarInSet = false;
                        if (ev.mutations.size() < 24) {
                            ev.mutations.push_back(MutationRef{QStringLiteral("variable"), vid, qvname,
                                                               QStringLiteral("set"), unescapeHtmlSimple(expr.substr(0, std::min<size_t>(expr.size(), 96)))});
                        }
                        addVariableRef(db, vid, ev, QStringLiteral("mutation"),
                                       unescapeHtmlSimple(expr.substr(0, std::min<size_t>(expr.size(), 96))));
                    } else {
                        if (ev.conditions.size() < 24) {
                            ev.conditions.push_back(ConditionRef{QStringLiteral("variable"), vid, qvname,
                                                                 isIf ? QStringLiteral("if") : QStringLiteral("read"),
                                                                 unescapeHtmlSimple(expr.substr(0, std::min<size_t>(expr.size(), 96)))});
                        }
                        addVariableRef(db, vid, ev, QStringLiteral("condition"),
                                       unescapeHtmlSimple(expr.substr(0, std::min<size_t>(expr.size(), 96))));
                    }
                    j = k;
                } else {
                    ++j;
                }
            }
        }

        db.events.push_back(std::move(ev));
    };

    constexpr qint64 kChunkBytes = 2 * 1024 * 1024;
    constexpr size_t kMaxCarryBytes = 4 * 1024 * 1024;
    constexpr std::string_view kOpenNeedle = "<tw-passagedata ";
    constexpr std::string_view kCloseNeedle = "</tw-passagedata>";

    std::string buf;
    buf.reserve(static_cast<size_t>(kChunkBytes) + 65536);
    QByteArray chunk;
    chunk.resize(int(kChunkBytes));

    while (!f.atEnd()) {
        const qint64 got = f.read(chunk.data(), kChunkBytes);
        if (got <= 0) break;
        buf.append(chunk.constData(), static_cast<size_t>(got));

        size_t cursor = 0;
        while (cursor < buf.size()) {
            const size_t openPos = buf.find(kOpenNeedle, cursor);
            if (openPos == std::string::npos) {
                // Keep trailing 32 bytes in case "<tw-passagedata " straddles chunk boundary
                if (buf.size() > 32) {
                    buf.erase(0, buf.size() - 32);
                }
                cursor = 0;
                break;
            }
            const size_t gtPos = buf.find('>', openPos + kOpenNeedle.size());
            if (gtPos == std::string::npos) {
                // Partial opening tag at end of chunk
                if (openPos > 0) buf.erase(0, openPos);
                if (buf.size() > kMaxCarryBytes) buf.clear();
                cursor = 0;
                break;
            }
            const std::string_view openTag(buf.data() + openPos, gtPos - openPos + 1);
            // Ignore JS string literals containing escaped quotes like pid=\"1\"
            if (openTag.find("pid=\"") == std::string_view::npos) {
                cursor = gtPos + 1;
                continue;
            }
            const size_t closePos = buf.find(kCloseNeedle, gtPos + 1);
            if (closePos == std::string::npos) {
                if (openPos > 0) buf.erase(0, openPos);
                if (buf.size() > kMaxCarryBytes) buf.clear();
                cursor = 0;
                break;
            }
            const std::string_view body(buf.data() + gtPos + 1, closePos - (gtPos + 1));
            scanPassage(openTag, body);
            cursor = closePos + kCloseNeedle.size();
        }
        if (cursor > 0 && cursor <= buf.size()) {
            buf.erase(0, cursor);
        }
    }

    db.rebuildIdIndices();
    hints.finalize();
}

// =========================================================================
// Engine 4: TyranoBuilder / TyranoScript (loose .ks + read-only Electron ASAR)
// =========================================================================
struct AsarEntry {
    QString path;
    uint64_t offset = 0;
    uint64_t size = 0;
};

void collectAsarKsEntries(const Json &node,
                          const QString &prefix,
                          uint64_t baseOffset,
                          uint64_t fileSize,
                          QVector<AsarEntry> &out,
                          int depth = 0)
{
    if (depth > 32 || !node.is_object() || out.size() >= 10000) return;
    const auto fit = node.find("files");
    if (fit == node.end() || !fit->is_object()) return;
    for (auto it = fit->begin(); it != fit->end(); ++it) {
        const QString name = QString::fromUtf8(it.key().data(), static_cast<int>(it.key().size()));
        const QString rel = prefix.isEmpty() ? name : (prefix + QLatin1Char('/') + name);
        const Json &val = it.value();
        if (!val.is_object()) continue;
        if (val.contains("files")) {
            collectAsarKsEntries(val, rel, baseOffset, fileSize, out, depth + 1);
        } else if (rel.endsWith(QStringLiteral(".ks"), Qt::CaseInsensitive)) {
            if (val.contains("unpacked") && val["unpacked"].is_boolean() && val["unpacked"].get<bool>()) continue;
            uint64_t sz = 0;
            if (val.contains("size") && val["size"].is_number_unsigned()) {
                sz = val["size"].get<uint64_t>();
            }
            if (sz > 16u * 1024u * 1024u) continue;

            uint64_t off = 0;
            bool hasValidOffset = false;
            if (val.contains("offset")) {
                if (val["offset"].is_string()) {
                    bool ok = false;
                    const QString offStr = QString::fromStdString(val["offset"].get<std::string>()).trimmed();
                    if (!offStr.startsWith(QLatin1Char('-'))) {
                        off = offStr.toULongLong(&ok);
                        hasValidOffset = ok;
                    }
                } else if (val["offset"].is_number_unsigned()) {
                    off = val["offset"].get<uint64_t>();
                    hasValidOffset = true;
                }
            }
            if (sz > 0 && !hasValidOffset) continue;
            if (baseOffset > fileSize) continue;
            const uint64_t avail = fileSize - baseOffset;
            if (off > avail || sz > avail - off) continue;
            out.push_back(AsarEntry{rel, baseOffset + off, sz});
        }
    }
}

void scanTyranoScript(const QString &relPath,
                      const QByteArray &rawBytes,
                      GameDatabase &db,
                      HintCollector &hints,
                      std::unordered_map<std::string, int> &varIdMap)
{
    auto internTyranoVar = [&](std::string_view vname) -> int {
        std::string key(vname);
        auto it = varIdMap.find(key);
        if (it != varIdMap.end()) return it->second;
        const int id = db.variables.size() + 1;
        const QString qv = QString::fromUtf8(key.data(), static_cast<int>(key.size()));
        db.variables.push_back(NamedEntry{id, qv, {}, QStringLiteral("tyrano"), {}});
        varIdMap.emplace(std::move(key), id);
        hints.consider(QStringLiteral("variable"), qv, qv, qv, QStringLiteral("Tyrano variable %1 (%2)").arg(qv, relPath));
        return id;
    };

    auto extractVarsFromExpr = [&](std::string_view expr, bool isCond, EventSummary &ev) {
        size_t i = 0;
        while (i + 2 < expr.size()) {
            size_t prefLen = 0;
            if (expr[i] == 'f' && expr[i + 1] == '.') {
                if (i == 0 || !isIdentChar(expr[i - 1])) prefLen = 2;
            } else if ((expr[i] == 's' || expr[i] == 't') && expr[i + 1] == 'f' && expr[i + 2] == '.') {
                if (i == 0 || !isIdentChar(expr[i - 1])) prefLen = 3;
            }
            if (prefLen == 0) {
                ++i;
                continue;
            }
            size_t k = i + prefLen;
            while (k < expr.size() && (isIdentChar(expr[k]) || expr[k] == '.')) ++k;
            if (k > i + prefLen) {
                const std::string_view vname = expr.substr(i, k - i);
                const int vid = internTyranoVar(vname);
                const QString qv = QString::fromUtf8(vname.data(), static_cast<int>(vname.size()));
                // Peek ahead for assignment '=' (not '==')
                size_t p = k;
                while (p < expr.size() && std::isspace(static_cast<unsigned char>(expr[p]))) ++p;
                bool isAssign = false;
                if (!isCond && p < expr.size()) {
                    if (expr[p] == '=' && (p + 1 >= expr.size() || expr[p + 1] != '=')) isAssign = true;
                    else if (p + 1 < expr.size() && (expr[p] == '+' || expr[p] == '-' || expr[p] == '*' || expr[p] == '/')
                             && (expr[p + 1] == '=' || expr[p + 1] == expr[p])) isAssign = true;
                }
                const QString snippet = QString::fromUtf8(expr.data(), static_cast<int>(std::min<size_t>(expr.size(), 100))).trimmed();
                if (isAssign) {
                    if (ev.mutations.size() < 48) {
                        ev.mutations.push_back(MutationRef{QStringLiteral("variable"), vid, qv, QStringLiteral("eval"), snippet});
                    }
                    addVariableRef(db, vid, ev, QStringLiteral("mutation"), snippet);
                } else {
                    if (ev.conditions.size() < 48) {
                        ev.conditions.push_back(ConditionRef{QStringLiteral("variable"), vid, qv,
                                                             isCond ? QStringLiteral("if") : QStringLiteral("read"), snippet});
                    }
                    addVariableRef(db, vid, ev, QStringLiteral("condition"), snippet);
                }
                i = k;
            } else {
                ++i;
            }
        }
    };

    auto extractTagAttr = [](std::string_view tag, std::string_view attr) -> std::string_view {
        size_t pos = 0;
        while (pos < tag.size()) {
            const size_t f = tag.find(attr, pos);
            if (f == std::string_view::npos) return {};
            const bool okPrev = (f == 0 || std::isspace(static_cast<unsigned char>(tag[f - 1])));
            size_t p = f + attr.size();
            while (p < tag.size() && std::isspace(static_cast<unsigned char>(tag[p]))) ++p;
            if (okPrev && p < tag.size() && tag[p] == '=') {
                ++p;
                while (p < tag.size() && std::isspace(static_cast<unsigned char>(tag[p]))) ++p;
                if (p < tag.size() && (tag[p] == '"' || tag[p] == '\'')) {
                    const char q = tag[p++];
                    const size_t end = tag.find(q, p);
                    if (end != std::string_view::npos) return tag.substr(p, end - p);
                } else {
                    size_t end = p;
                    while (end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[end])) && tag[end] != ']') ++end;
                    return tag.substr(p, end - p);
                }
            }
            pos = f + 1;
        }
        return {};
    };

    EventSummary currentEv;
    currentEv.id = QStringLiteral("KS:") + relPath;
    currentEv.name = QFileInfo(relPath).fileName();
    currentEv.location = relPath;

    auto flushEvent = [&]() {
        if (!currentEv.conditions.isEmpty() || !currentEv.mutations.isEmpty()
            || !currentEv.pictureNames.isEmpty() || !currentEv.scriptSnippets.isEmpty()
            || currentEv.id.contains(QLatin1Char('*'))) {
            db.events.push_back(std::move(currentEv));
        }
    };

    const std::string_view text(rawBytes.constData(), static_cast<size_t>(rawBytes.size()));
    bool inScript = false;
    size_t lineStart = 0;
    while (lineStart < text.size()) {
        size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string_view::npos) lineEnd = text.size();
        std::string_view line = text.substr(lineStart, lineEnd - lineStart);
        lineStart = (lineEnd < text.size()) ? (lineEnd + 1) : text.size();
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
        if (line.empty() || line.front() == ';') continue;

        if (inScript) {
            if (line.find("[endscript]") != std::string_view::npos || line == "@endscript") {
                inScript = false;
                continue;
            }
            extractVarsFromExpr(line, false, currentEv);
            const QString qline = QString::fromUtf8(line.data(), static_cast<int>(std::min<size_t>(line.size(), 160)));
            hints.consider(QStringLiteral("script"), currentEv.id + QStringLiteral(":iscript"), currentEv.name, qline,
                           QStringLiteral("iscript in %1: %2").arg(relPath, qline));
            continue;
        }

        if (line.front() == '*') {
            flushEvent();
            const size_t pipe = line.find('|');
            const std::string_view lbl = line.substr(1, pipe == std::string_view::npos ? (line.size() - 1) : (pipe - 1));
            const QString qlbl = QString::fromUtf8(lbl.data(), static_cast<int>(lbl.size())).trimmed();
            currentEv = EventSummary{};
            currentEv.id = QStringLiteral("KS:%1*%2").arg(relPath, qlbl);
            currentEv.name = QStringLiteral("*") + qlbl;
            currentEv.location = relPath;
            hints.consider(QStringLiteral("label"), currentEv.id, currentEv.name, currentEv.name,
                           QStringLiteral("Tyrano label %1 in %2").arg(currentEv.name, relPath));
            continue;
        }

        if (line == "[iscript]" || line == "@iscript") {
            inScript = true;
            continue;
        }

        // Scan inline [tag ...] or @tag ...
        auto handleTag = [&](std::string_view tag) {
            if (tag.empty()) return;
            size_t sp = 0;
            while (sp < tag.size() && !std::isspace(static_cast<unsigned char>(tag[sp]))) ++sp;
            const std::string_view cmd = tag.substr(0, sp);
            if (cmd == "iscript") {
                inScript = true;
            } else if (cmd == "eval") {
                const auto exp = extractTagAttr(tag, "exp");
                if (!exp.empty()) extractVarsFromExpr(exp, false, currentEv);
            } else if (cmd == "if" || cmd == "elsif") {
                const auto exp = extractTagAttr(tag, "exp");
                if (!exp.empty()) extractVarsFromExpr(exp, true, currentEv);
            } else if (cmd == "image" || cmd == "chara_show" || cmd == "chara_mod" || cmd == "bg") {
                const auto storage = extractTagAttr(tag, "storage");
                if (!storage.empty()) {
                    const QString qpic = QString::fromUtf8(storage.data(), static_cast<int>(storage.size()));
                    if (currentEv.pictureNames.size() < 32 && !currentEv.pictureNames.contains(qpic)) {
                        currentEv.pictureNames.push_back(qpic);
                    }
                    hints.consider(QStringLiteral("picture"), qpic, qpic, qpic,
                                   QStringLiteral("Tyrano [%1] in %2").arg(QString::fromLatin1(cmd.data(), int(cmd.size())), relPath));
                }
            } else if (cmd == "filter") {
                const QString qtag = QString::fromUtf8(tag.data(), static_cast<int>(std::min<size_t>(tag.size(), 120)));
                hints.consider(QStringLiteral("script"), currentEv.id + QStringLiteral(":filter"),
                               QStringLiteral("filter"), qtag,
                               QStringLiteral("Tyrano [filter] in %1: %2").arg(relPath, qtag));
            }
        };

        if (line.front() == '@') {
            handleTag(line.substr(1));
            continue;
        }

        size_t p = 0;
        while (p < line.size()) {
            const size_t lb = line.find('[', p);
            if (lb == std::string_view::npos) break;
            const size_t rb = line.find(']', lb + 1);
            if (rb == std::string_view::npos) break;
            handleTag(line.substr(lb + 1, rb - lb - 1));
            p = rb + 1;
        }
    }
    flushEvent();
}

void parseTyranoOrElectronAsar(const engine::EngineProfile &profile, GameDatabase &db)
{
    const QDir root(profile.gameDir);
    HintCollector hints(db);
    std::unordered_map<std::string, int> varIdMap;
    varIdMap.reserve(1024);

    // 1. Check loose scenario directories
    QString looseDataDir;
    if (QDir(root.filePath(QStringLiteral("data/scenario"))).exists()) {
        looseDataDir = root.filePath(QStringLiteral("data"));
    } else if (QDir(root.filePath(QStringLiteral("resources/app/data/scenario"))).exists()) {
        looseDataDir = root.filePath(QStringLiteral("resources/app/data"));
    }

    if (!looseDataDir.isEmpty()) {
        QDirIterator it(looseDataDir, {QStringLiteral("*.ks")}, QDir::Files, QDirIterator::Subdirectories);
        const QDir baseDir(looseDataDir);
        while (it.hasNext()) {
            const QString filePath = it.next();
            QFile f(filePath);
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QByteArray bytes = f.read(16 * 1024 * 1024);
            scanTyranoScript(baseDir.relativeFilePath(filePath), bytes, db, hints, varIdMap);
        }
        db.rebuildIdIndices();
        hints.finalize();
        return;
    }

    // 2. Read-only Electron resources/app.asar header + selective .ks extraction
    const QString asarPath = root.filePath(QStringLiteral("resources/app.asar"));
    if (!QFileInfo::exists(asarPath)) {
        return;
    }
    QFile f(asarPath);
    if (!f.open(QIODevice::ReadOnly)) {
        db.warnings.push_back(QStringLiteral("Failed to open Electron ASAR archive: %1").arg(asarPath));
        return;
    }
    const qint64 signedSize = f.size();
    if (signedSize < 16) {
        db.warnings.push_back(QStringLiteral("Electron ASAR archive too small"));
        return;
    }
    const uint64_t fileSize = static_cast<uint64_t>(signedSize);

    uint8_t hdr[16] = {};
    if (f.read(reinterpret_cast<char *>(hdr), 16) != 16) {
        db.warnings.push_back(QStringLiteral("Failed to read Electron ASAR header"));
        return;
    }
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
        db.warnings.push_back(QStringLiteral("Invalid or corrupt Electron ASAR header bounds"));
        return;
    }

    const QByteArray jsonBytes = f.read(jsonLen);
    if (static_cast<uint32_t>(jsonBytes.size()) != jsonLen) {
        db.warnings.push_back(QStringLiteral("Truncated Electron ASAR JSON header"));
        return;
    }
    const Json asarHeader = Json::parse(jsonBytes.constData(), jsonBytes.constData() + jsonBytes.size(), nullptr, false);
    if (asarHeader.is_discarded() || !asarHeader.is_object()) {
        db.warnings.push_back(QStringLiteral("Malformed Electron ASAR JSON header"));
        return;
    }

    QVector<AsarEntry> ksEntries;
    collectAsarKsEntries(asarHeader, {}, baseOffset, fileSize, ksEntries);
    if (!ksEntries.isEmpty() && db.engineKind == engine::EngineKind::Electron) {
        db.engineLabel = QStringLiteral("TyranoBuilder (ASAR)");
    }
    for (const auto &entry : ksEntries) {
        if (!f.seek(static_cast<qint64>(entry.offset))) continue;
        const QByteArray bytes = f.read(static_cast<qint64>(entry.size));
        if (static_cast<uint64_t>(bytes.size()) != entry.size) continue;
        scanTyranoScript(entry.path, bytes, db, hints, varIdMap);
    }

    db.rebuildIdIndices();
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

QJsonObject entryToJson(const NamedEntry &e)
{
    QJsonObject o{
        {QStringLiteral("id"), e.id},
        {QStringLiteral("name"), e.name}
    };
    if (!e.description.isEmpty()) o.insert(QStringLiteral("description"), e.description);
    if (!e.category.isEmpty()) o.insert(QStringLiteral("category"), e.category);
    if (!e.extra.isEmpty()) o.insert(QStringLiteral("extra"), e.extra);
    return o;
}

QJsonObject eventToJson(const EventSummary &ev)
{
    QJsonArray conds;
    for (const auto &c : ev.conditions) {
        conds.append(QJsonObject{
            {QStringLiteral("kind"), c.kind},
            {QStringLiteral("id"), c.id},
            {QStringLiteral("name"), c.name},
            {QStringLiteral("op"), c.op},
            {QStringLiteral("value"), c.value}
        });
    }
    QJsonArray muts;
    for (const auto &m : ev.mutations) {
        muts.append(QJsonObject{
            {QStringLiteral("kind"), m.kind},
            {QStringLiteral("id"), m.id},
            {QStringLiteral("name"), m.name},
            {QStringLiteral("op"), m.op},
            {QStringLiteral("value"), m.value}
        });
    }
    QJsonObject o{
        {QStringLiteral("id"), ev.id},
        {QStringLiteral("name"), ev.name},
        {QStringLiteral("location"), ev.location},
        {QStringLiteral("conditions"), conds},
        {QStringLiteral("mutations"), muts}
    };
    if (!ev.pictureNames.isEmpty()) o.insert(QStringLiteral("pictures"), QJsonArray::fromStringList(ev.pictureNames));
    if (!ev.scriptSnippets.isEmpty()) o.insert(QStringLiteral("scripts"), QJsonArray::fromStringList(ev.scriptSnippets));
    return o;
}

QJsonObject refToJson(const EventRef &r)
{
    return QJsonObject{
        {QStringLiteral("eventId"), r.eventId},
        {QStringLiteral("eventName"), r.eventName},
        {QStringLiteral("location"), r.location},
        {QStringLiteral("role"), r.role},
        {QStringLiteral("detail"), r.detail}
    };
}

QJsonObject hintToJson(const DemosaicHint &h)
{
    return QJsonObject{
        {QStringLiteral("kind"), h.kind},
        {QStringLiteral("target"), h.target},
        {QStringLiteral("name"), h.name},
        {QStringLiteral("evidence"), h.evidence},
        {QStringLiteral("confidence"), h.confidence}
    };
}

} // namespace

void GameDatabase::rebuildIdIndices()
{
    auto build = [](const QVector<NamedEntry> &vec, QHash<int, int> &idx) {
        idx.clear();
        idx.reserve(vec.size());
        for (int i = 0; i < vec.size(); ++i) {
            idx.insert(vec[i].id, i);
        }
    };
    build(switches, switchIndexById);
    build(variables, variableIndexById);
    build(items, itemIndexById);
    build(weapons, weaponIndexById);
    build(armors, armorIndexById);
    build(skills, skillIndexById);
    build(actors, actorIndexById);
    build(enemies, enemyIndexById);
}

bool GameDatabase::hasData() const
{
    return !switches.isEmpty() || !variables.isEmpty() || !items.isEmpty()
        || !weapons.isEmpty() || !armors.isEmpty() || !skills.isEmpty()
        || !actors.isEmpty() || !enemies.isEmpty() || !events.isEmpty()
        || !demosaicHints.isEmpty();
}

QString GameDatabase::compactSummaryText(int lang) const
{
    const bool zh = (lang == 1);
    if (!hasData()) {
        if (!warnings.isEmpty()) {
            return zh ? QStringLiteral("预解析提示：%1").arg(warnings.first())
                      : QStringLiteral("Pre-parse notice: %1").arg(warnings.first());
        }
        return {};
    }
    const int itemTotal = items.size() + weapons.size() + armors.size() + skills.size();
    QStringList parts;
    if (!switches.isEmpty()) parts << (zh ? QStringLiteral("%1 开关").arg(switches.size()) : QStringLiteral("%1 switches").arg(switches.size()));
    if (!variables.isEmpty()) parts << (zh ? QStringLiteral("%1 变量").arg(variables.size()) : QStringLiteral("%1 vars").arg(variables.size()));
    if (itemTotal > 0) parts << (zh ? QStringLiteral("%1 道具/技能").arg(itemTotal) : QStringLiteral("%1 items/skills").arg(itemTotal));
    if (!events.isEmpty()) parts << (zh ? QStringLiteral("%1 事件").arg(events.size()) : QStringLiteral("%1 events").arg(events.size()));
    if (!demosaicHints.isEmpty()) parts << (zh ? QStringLiteral("%1 处去码线索").arg(demosaicHints.size()) : QStringLiteral("%1 demosaic hints").arg(demosaicHints.size()));

    return (zh ? QStringLiteral("已预解析：") : QStringLiteral("Indexed: "))
        + parts.join(QStringLiteral(" · "))
        + QStringLiteral(" (%1ms)").arg(parseMs);
}

GameDataIndex::GameDataIndex(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<std::shared_ptr<const gamedata::GameDatabase>>();
}

GameDataIndex::~GameDataIndex()
{
    m_isClosing.store(true, std::memory_order_release);
    ++m_generation;
    std::vector<QFuture<void>> futures;
    {
        std::lock_guard<std::mutex> lock(m_futuresMutex);
        futures.swap(m_futures);
    }
    for (auto &f : futures) {
        f.waitForFinished();
    }
}

void GameDataIndex::pruneFinishedFuturesLocked()
{
    m_futures.erase(
        std::remove_if(m_futures.begin(), m_futures.end(),
                       [](const QFuture<void> &f) { return f.isFinished(); }),
        m_futures.end());
}

bool GameDataIndex::isEngineSupported(const engine::EngineProfile &profile)
{
    if (!profile.isValid() || profile.gameDir.isEmpty()) return false;
    switch (profile.kind) {
    case engine::EngineKind::RpgMakerMz:
    case engine::EngineKind::RpgMakerMv:
    case engine::EngineKind::RpgMakerRuby:
    case engine::EngineKind::Tyrano:
    case engine::EngineKind::WolfRpg:
        return true;
    case engine::EngineKind::HtmlWeb:
        return profile.isSugarCube
            || profile.targetPath.endsWith(QStringLiteral(".html"), Qt::CaseInsensitive)
            || profile.targetPath.endsWith(QStringLiteral(".htm"), Qt::CaseInsensitive);
    case engine::EngineKind::Electron:
        return QFileInfo::exists(QDir(profile.gameDir).filePath(QStringLiteral("resources/app.asar")));
    default:
        return false;
    }
}

std::shared_ptr<const GameDatabase> GameDataIndex::parseSync(const engine::EngineProfile &profile)
{
    QElapsedTimer timer;
    timer.start();

    auto db = std::make_shared<GameDatabase>();
    db->engineKind = profile.kind;
    db->engineLabel = profile.displayName.isEmpty() ? engine::kindToHintString(profile.kind) : profile.displayName;
    db->gameDir = QDir(profile.gameDir).absolutePath();
    db->targetPath = profile.targetPath;

    switch (profile.kind) {
    case engine::EngineKind::RpgMakerMz:
    case engine::EngineKind::RpgMakerMv:
        parseRpgMakerMvMz(profile, *db);
        break;
    case engine::EngineKind::RpgMakerRuby:
        parseRpgMakerRuby(profile, *db);
        break;
    case engine::EngineKind::HtmlWeb:
        parseTwineSugarCube(profile, *db);
        break;
    case engine::EngineKind::Tyrano:
    case engine::EngineKind::Electron:
        parseTyranoOrElectronAsar(profile, *db);
        break;
    case engine::EngineKind::WolfRpg:
        parseWolfRpg(profile, *db);
        break;
    default:
        break;
    }

    db->parseMs = timer.elapsed();
    return db;
}

void GameDataIndex::buildAsync(const engine::EngineProfile &profile)
{
    if (m_isClosing.load(std::memory_order_acquire)) return;
    const uint64_t gen = ++m_generation;
    if (!isEngineSupported(profile)) {
        m_currentDb.reset();
        return;
    }
    const QString gameDir = QDir(profile.gameDir).absolutePath();
    QFuture<void> fut = QtConcurrent::run([this, profile, gameDir, gen]() {
        if (m_isClosing.load(std::memory_order_acquire) || m_generation.load(std::memory_order_acquire) != gen) {
            return;
        }
        auto db = GameDataIndex::parseSync(profile);
        if (m_isClosing.load(std::memory_order_acquire) || m_generation.load(std::memory_order_acquire) != gen) {
            return;
        }
        QMetaObject::invokeMethod(this, [this, gameDir, db, gen]() {
            if (m_isClosing.load(std::memory_order_acquire) || m_generation.load(std::memory_order_acquire) != gen) {
                return; // stale game selection or destructor in progress
            }
            m_currentDb = db;
            emit indexReady(gameDir, db);
        }, Qt::QueuedConnection);
    });
    std::lock_guard<std::mutex> lock(m_futuresMutex);
    pruneFinishedFuturesLocked();
    m_futures.push_back(std::move(fut));
}

void GameDataIndex::clear()
{
    ++m_generation;
    m_currentDb.reset();
}

std::shared_ptr<const GameDatabase> GameDataIndex::currentDatabase() const
{
    return m_currentDb;
}

QJsonObject GameDataIndex::query(const GameDatabase &db, const QString &mode, const QJsonObject &args)
{
    const QString m = mode.trimmed().toLower();
    const int defaultLimit = (m == QStringLiteral("switches") || m == QStringLiteral("variables") || m == QStringLiteral("items")) ? 50 : 30;
    const int limit = std::clamp(args.value(QStringLiteral("limit")).toInt(defaultLimit), 1, 200);
    const QString q = args.value(QStringLiteral("query")).toString().trimmed();

    QJsonObject res{
        {QStringLiteral("ok"), true},
        {QStringLiteral("mode"), m},
        {QStringLiteral("engine"), db.engineLabel}
    };

    if (m == QStringLiteral("summary")) {
        res.insert(QStringLiteral("gameDir"), db.gameDir);
        res.insert(QStringLiteral("parseMs"), db.parseMs);
        res.insert(QStringLiteral("counts"), QJsonObject{
            {QStringLiteral("switches"), db.switches.size()},
            {QStringLiteral("variables"), db.variables.size()},
            {QStringLiteral("items"), db.items.size()},
            {QStringLiteral("weapons"), db.weapons.size()},
            {QStringLiteral("armors"), db.armors.size()},
            {QStringLiteral("skills"), db.skills.size()},
            {QStringLiteral("actors"), db.actors.size()},
            {QStringLiteral("enemies"), db.enemies.size()},
            {QStringLiteral("events"), db.events.size()},
            {QStringLiteral("demosaicHints"), db.demosaicHints.size()}
        });
        res.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(db.warnings));
        QJsonArray topHints;
        const int previewN = std::min<int>(db.demosaicHints.size(), 10);
        for (int i = 0; i < previewN; ++i) topHints.append(hintToJson(db.demosaicHints[i]));
        res.insert(QStringLiteral("demosaicPreview"), topHints);
        return res;
    }

    if (m == QStringLiteral("switches") || m == QStringLiteral("variables") || m == QStringLiteral("items")) {
        const QString cat = (m == QStringLiteral("items"))
            ? args.value(QStringLiteral("category")).toString(QStringLiteral("items")).trimmed().toLower()
            : m;
        const QVector<NamedEntry> *vec = &db.items;
        const QHash<int, int> *idx = &db.itemIndexById;
        if (cat == QStringLiteral("switches")) { vec = &db.switches; idx = &db.switchIndexById; }
        else if (cat == QStringLiteral("variables")) { vec = &db.variables; idx = &db.variableIndexById; }
        else if (cat == QStringLiteral("weapons")) { vec = &db.weapons; idx = &db.weaponIndexById; }
        else if (cat == QStringLiteral("armors")) { vec = &db.armors; idx = &db.armorIndexById; }
        else if (cat == QStringLiteral("skills")) { vec = &db.skills; idx = &db.skillIndexById; }
        else if (cat == QStringLiteral("actors")) { vec = &db.actors; idx = &db.actorIndexById; }
        else if (cat == QStringLiteral("enemies")) { vec = &db.enemies; idx = &db.enemyIndexById; }

        QJsonArray out;
        if (args.contains(QStringLiteral("id")) && args.value(QStringLiteral("id")).toInt(0) > 0) {
            const int targetId = args.value(QStringLiteral("id")).toInt();
            const auto it = idx->constFind(targetId);
            if (it != idx->constEnd() && it.value() >= 0 && it.value() < vec->size()) {
                out.append(entryToJson((*vec)[it.value()]));
            }
        } else {
            for (const auto &e : *vec) {
                if (!q.isEmpty()
                    && !e.name.contains(q, Qt::CaseInsensitive)
                    && !e.description.contains(q, Qt::CaseInsensitive)) {
                    continue;
                }
                out.append(entryToJson(e));
                if (out.size() >= limit) break;
            }
        }
        res.insert(QStringLiteral("category"), cat);
        res.insert(QStringLiteral("total"), vec->size());
        res.insert(QStringLiteral("items"), out);
        return res;
    }

    if (m == QStringLiteral("events")) {
        const QString idFilter = args.value(QStringLiteral("id")).toString().trimmed();
        const QString locFilter = args.value(QStringLiteral("location")).toString().trimmed();
        QJsonArray out;
        for (const auto &ev : db.events) {
            if (!idFilter.isEmpty() && ev.id.compare(idFilter, Qt::CaseInsensitive) != 0) continue;
            if (!locFilter.isEmpty() && !ev.location.contains(locFilter, Qt::CaseInsensitive)) continue;
            if (!q.isEmpty()
                && !ev.name.contains(q, Qt::CaseInsensitive)
                && !ev.location.contains(q, Qt::CaseInsensitive)
                && !ev.id.contains(q, Qt::CaseInsensitive)) {
                continue;
            }
            out.append(eventToJson(ev));
            if (out.size() >= limit) break;
        }
        res.insert(QStringLiteral("total"), db.events.size());
        res.insert(QStringLiteral("events"), out);
        return res;
    }

    if (m == QStringLiteral("conditions")) {
        QJsonArray refsOut;
        const int swId = args.value(QStringLiteral("switchId")).toInt(0);
        const int varId = args.value(QStringLiteral("variableId")).toInt(0);
        if (swId > 0) {
            res.insert(QStringLiteral("switchId"), swId);
            res.insert(QStringLiteral("switchName"), lookupEntryName(db.switches, db.switchIndexById, swId));
            const auto &refs = db.switchRefs.value(swId);
            for (int i = 0; i < refs.size() && refsOut.size() < limit; ++i) refsOut.append(refToJson(refs[i]));
        } else if (varId > 0) {
            res.insert(QStringLiteral("variableId"), varId);
            res.insert(QStringLiteral("variableName"), lookupEntryName(db.variables, db.variableIndexById, varId));
            const auto &refs = db.variableRefs.value(varId);
            for (int i = 0; i < refs.size() && refsOut.size() < limit; ++i) refsOut.append(refToJson(refs[i]));
        } else if (!q.isEmpty()) {
            for (const auto &sw : db.switches) {
                if (!sw.name.contains(q, Qt::CaseInsensitive)) continue;
                for (const auto &r : db.switchRefs.value(sw.id)) {
                    refsOut.append(refToJson(r));
                    if (refsOut.size() >= limit) break;
                }
                if (refsOut.size() >= limit) break;
            }
            for (const auto &v : db.variables) {
                if (refsOut.size() >= limit) break;
                if (!v.name.contains(q, Qt::CaseInsensitive)) continue;
                for (const auto &r : db.variableRefs.value(v.id)) {
                    refsOut.append(refToJson(r));
                    if (refsOut.size() >= limit) break;
                }
            }
        }
        res.insert(QStringLiteral("refs"), refsOut);
        return res;
    }

    if (m == QStringLiteral("demosaic_hints")) {
        QJsonArray out;
        for (int i = 0; i < db.demosaicHints.size() && out.size() < limit; ++i) {
            out.append(hintToJson(db.demosaicHints[i]));
        }
        res.insert(QStringLiteral("total"), db.demosaicHints.size());
        res.insert(QStringLiteral("hints"), out);
        return res;
    }

    if (m == QStringLiteral("search")) {
        const QString catFilter = args.value(QStringLiteral("category")).toString().trimmed().toLower();
        QJsonArray matches;
        auto scanVec = [&](const char *catName, const QVector<NamedEntry> &vec) {
            if (!catFilter.isEmpty() && catFilter != QLatin1String(catName)) return;
            for (const auto &e : vec) {
                if (matches.size() >= limit) return;
                if (!q.isEmpty()
                    && !e.name.contains(q, Qt::CaseInsensitive)
                    && !e.description.contains(q, Qt::CaseInsensitive)) {
                    continue;
                }
                QJsonObject o = entryToJson(e);
                o.insert(QStringLiteral("category"), QString::fromLatin1(catName));
                matches.append(o);
            }
        };
        scanVec("switches", db.switches);
        scanVec("variables", db.variables);
        scanVec("items", db.items);
        scanVec("weapons", db.weapons);
        scanVec("armors", db.armors);
        scanVec("skills", db.skills);
        scanVec("actors", db.actors);
        scanVec("enemies", db.enemies);
        if (matches.size() < limit && (catFilter.isEmpty() || catFilter == QStringLiteral("events"))) {
            auto eventMatches = [&](const EventSummary &ev) -> bool {
                if (q.isEmpty()) return true;
                if (ev.name.contains(q, Qt::CaseInsensitive)
                    || ev.location.contains(q, Qt::CaseInsensitive)
                    || ev.id.contains(q, Qt::CaseInsensitive)) {
                    return true;
                }
                for (const auto &c : ev.conditions) {
                    if (c.name.contains(q, Qt::CaseInsensitive) || c.value.contains(q, Qt::CaseInsensitive)) return true;
                }
                for (const auto &mref : ev.mutations) {
                    if (mref.name.contains(q, Qt::CaseInsensitive) || mref.value.contains(q, Qt::CaseInsensitive)) return true;
                }
                for (const auto &pic : ev.pictureNames) {
                    if (pic.contains(q, Qt::CaseInsensitive)) return true;
                }
                for (const auto &sc : ev.scriptSnippets) {
                    if (sc.contains(q, Qt::CaseInsensitive)) return true;
                }
                return false;
            };
            for (const auto &ev : db.events) {
                if (matches.size() >= limit) break;
                if (!eventMatches(ev)) continue;
                matches.append(QJsonObject{
                    {QStringLiteral("category"), QStringLiteral("events")},
                    {QStringLiteral("id"), ev.id},
                    {QStringLiteral("name"), ev.name},
                    {QStringLiteral("location"), ev.location}
                });
            }
        }
        res.insert(QStringLiteral("query"), q);
        res.insert(QStringLiteral("matches"), matches);
        return res;
    }

    return QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"), QStringLiteral("Unknown query_game_database mode: %1").arg(mode)}
    };
}

} // namespace gamedata
