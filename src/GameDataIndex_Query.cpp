#include "GameDataIndex.h"
#include "GameDataIndexInternal.h"

#include <QJsonArray>

#include <algorithm>

namespace gamedata {
namespace {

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
            res.insert(QStringLiteral("switchName"), detail::lookupEntryName(db.switches, db.switchIndexById, swId));
            const auto &refs = db.switchRefs.value(swId);
            for (int i = 0; i < refs.size() && refsOut.size() < limit; ++i) refsOut.append(refToJson(refs[i]));
        } else if (varId > 0) {
            res.insert(QStringLiteral("variableId"), varId);
            res.insert(QStringLiteral("variableName"), detail::lookupEntryName(db.variables, db.variableIndexById, varId));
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
