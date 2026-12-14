#include "gamedata/GameDataIndex.h"
#include "detail/GameDataIndexInternal.h"

#include <QJsonArray>

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gamedata {

namespace {

inline uint64_t packGram3(char16_t a, char16_t b, char16_t c) noexcept
{
    return (static_cast<uint64_t>(a) << 32) | (static_cast<uint64_t>(b) << 16) | static_cast<uint64_t>(c);
}

inline uint32_t packGram2(char16_t a, char16_t b) noexcept
{
    return (static_cast<uint32_t>(a) << 16) | static_cast<uint32_t>(b);
}

inline void appendUniqueDocId(std::vector<int> &list, int docId)
{
    if (list.empty() || list.back() != docId) {
        list.push_back(docId);
    }
}

struct PostingIndex {
    std::unordered_map<uint64_t, std::vector<int>> grams3;
    std::unordered_map<uint32_t, std::vector<int>> grams2;
    std::unordered_map<char16_t, std::vector<int>> grams1NonAscii;

    void indexLowerText(int docId, const QString &lower)
    {
        const qsizetype n = lower.size();
        if (n <= 0) return;
        const QChar *d = lower.constData();
        for (qsizetype i = 0; i < n; ++i) {
            const char16_t c0 = d[i].unicode();
            if (c0 >= 128) {
                appendUniqueDocId(grams1NonAscii[c0], docId);
            }
            if (i + 1 < n) {
                const char16_t c1 = d[i + 1].unicode();
                appendUniqueDocId(grams2[packGram2(c0, c1)], docId);
                if (i + 2 < n) {
                    const char16_t c2 = d[i + 2].unicode();
                    appendUniqueDocId(grams3[packGram3(c0, c1, c2)], docId);
                }
            }
        }
    }

    // Returns true if index answered the query (out holds ascending candidate docIds, possibly empty);
    // returns false when query is 1-char ASCII requiring fallback scan.
    bool lookupCandidates(const QString &qLower, std::vector<int> &out, uint64_t *postingStepsOut) const
    {
        out.clear();
        const qsizetype qLen = qLower.size();
        if (qLen <= 0) return false;
        const QChar *d = qLower.constData();

        if (qLen == 1) {
            const char16_t c0 = d[0].unicode();
            if (c0 < 128) return false;
            if (postingStepsOut) ++(*postingStepsOut);
            const auto it = grams1NonAscii.find(c0);
            if (it != grams1NonAscii.end()) out = it->second;
            return true;
        }

        if (qLen == 2) {
            if (postingStepsOut) ++(*postingStepsOut);
            const auto it = grams2.find(packGram2(d[0].unicode(), d[1].unicode()));
            if (it != grams2.end()) out = it->second;
            return true;
        }

        // qLen >= 3: sample up to 16 distinct 3-grams and intersect shortest posting lists first
        const qsizetype totalGrams = qLen - 2;
        std::vector<uint64_t> keys;
        keys.reserve(static_cast<size_t>(std::min<qsizetype>(totalGrams, 16)));
        if (totalGrams <= 16) {
            for (qsizetype i = 0; i < totalGrams; ++i) {
                keys.push_back(packGram3(d[i].unicode(), d[i + 1].unicode(), d[i + 2].unicode()));
            }
        } else {
            for (int k = 0; k < 16; ++k) {
                const qsizetype i = (k == 15) ? (totalGrams - 1) : ((totalGrams - 1) * k) / 15;
                keys.push_back(packGram3(d[i].unicode(), d[i + 1].unicode(), d[i + 2].unicode()));
            }
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());

        std::vector<const std::vector<int> *> lists;
        lists.reserve(keys.size());
        for (uint64_t g : keys) {
            if (postingStepsOut) ++(*postingStepsOut);
            const auto it = grams3.find(g);
            if (it == grams3.end() || it->second.empty()) {
                return true; // Guaranteed 0 matches
            }
            lists.push_back(&it->second);
        }

        std::sort(lists.begin(), lists.end(), [](const std::vector<int> *a, const std::vector<int> *b) {
            return a->size() < b->size();
        });

        out = *lists[0];
        std::vector<int> next;
        for (size_t li = 1; li < lists.size() && !out.empty(); ++li) {
            const std::vector<int> &rhs = *lists[li];
            next.clear();
            next.reserve(out.size());
            if (rhs.size() > out.size() * 8u) {
                // Galloping binary search when rhs is much larger than current candidate set
                auto it = rhs.begin();
                for (int docId : out) {
                    if (postingStepsOut) ++(*postingStepsOut);
                    it = std::lower_bound(it, rhs.end(), docId);
                    if (it == rhs.end()) break;
                    if (*it == docId) next.push_back(docId);
                }
            } else {
                size_t a = 0, b = 0;
                while (a < out.size() && b < rhs.size()) {
                    if (postingStepsOut) ++(*postingStepsOut);
                    if (out[a] < rhs[b]) {
                        ++a;
                    } else if (rhs[b] < out[a]) {
                        ++b;
                    } else {
                        next.push_back(out[a]);
                        ++a;
                        ++b;
                    }
                }
            }
            out.swap(next);
        }
        return true;
    }
};

struct NamedTableIndex {
    std::vector<QString> lowerName;
    std::vector<QString> lowerDesc;
    PostingIndex posting;

    void build(const QVector<NamedEntry> &vec)
    {
        const size_t n = static_cast<size_t>(vec.size());
        lowerName.resize(n);
        lowerDesc.resize(n);
        for (int i = 0; i < vec.size(); ++i) {
            const size_t ui = static_cast<size_t>(i);
            lowerName[ui] = vec[i].name.toLower();
            lowerDesc[ui] = vec[i].description.toLower();
            posting.indexLowerText(i, lowerName[ui]);
            if (!lowerDesc[ui].isEmpty()) {
                posting.indexLowerText(i, lowerDesc[ui]);
            }
        }
    }
};

struct EventSearchData {
    std::vector<QString> lowerId;
    std::vector<QString> lowerName;
    std::vector<QString> lowerLocation;
    std::vector<QVector<QString>> lowerExtraFields; // conditions/mutations/pictures/scripts
    QHash<QString, std::vector<int>> idxByLowerId;
    PostingIndex headerPosting; // id + name + location (for mode == "events")
    PostingIndex locPosting;    // location only (for events locFilter)
    PostingIndex fullPosting;   // header + extraFields (for mode == "search")

    void build(const QVector<EventSummary> &events)
    {
        const size_t n = static_cast<size_t>(events.size());
        lowerId.resize(n);
        lowerName.resize(n);
        lowerLocation.resize(n);
        lowerExtraFields.resize(n);
        idxByLowerId.reserve(events.size());

        for (int i = 0; i < events.size(); ++i) {
            const auto &ev = events[i];
            const size_t ui = static_cast<size_t>(i);
            lowerId[ui] = ev.id.toLower();
            lowerName[ui] = ev.name.toLower();
            lowerLocation[ui] = ev.location.toLower();

            if (!lowerId[ui].isEmpty()) {
                idxByLowerId[lowerId[ui]].push_back(i);
                headerPosting.indexLowerText(i, lowerId[ui]);
                fullPosting.indexLowerText(i, lowerId[ui]);
            }
            if (!lowerName[ui].isEmpty()) {
                headerPosting.indexLowerText(i, lowerName[ui]);
                fullPosting.indexLowerText(i, lowerName[ui]);
            }
            if (!lowerLocation[ui].isEmpty()) {
                headerPosting.indexLowerText(i, lowerLocation[ui]);
                locPosting.indexLowerText(i, lowerLocation[ui]);
                fullPosting.indexLowerText(i, lowerLocation[ui]);
            }

            QVector<QString> &extra = lowerExtraFields[ui];
            auto addExtra = [&](const QString &s) {
                if (s.isEmpty()) return;
                QString low = s.toLower();
                fullPosting.indexLowerText(i, low);
                extra.push_back(std::move(low));
            };
            for (const auto &c : ev.conditions) {
                addExtra(c.name);
                addExtra(c.value);
            }
            for (const auto &m : ev.mutations) {
                addExtra(m.name);
                addExtra(m.value);
            }
            for (const auto &p : ev.pictureNames) addExtra(p);
            for (const auto &sc : ev.scriptSnippets) addExtra(sc);
        }
    }
};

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

struct SearchIndex {
    NamedTableIndex switches;
    NamedTableIndex variables;
    NamedTableIndex items;
    NamedTableIndex weapons;
    NamedTableIndex armors;
    NamedTableIndex skills;
    NamedTableIndex actors;
    NamedTableIndex enemies;
    EventSearchData events;
};

void GameDatabase::rebuildSearchIndex()
{
    auto idx = std::make_shared<SearchIndex>();
    idx->switches.build(switches);
    idx->variables.build(variables);
    idx->items.build(items);
    idx->weapons.build(weapons);
    idx->armors.build(armors);
    idx->skills.build(skills);
    idx->actors.build(actors);
    idx->enemies.build(enemies);
    idx->events.build(events);
    searchIndex = std::move(idx);
}

QJsonObject GameDataIndex::query(const GameDatabase &db, const QString &mode, const QJsonObject &args, QueryStats *statsOut)
{
    if (statsOut) *statsOut = {};
    const QString m = mode.trimmed().toLower();
    const int defaultLimit = (m == QStringLiteral("switches") || m == QStringLiteral("variables") || m == QStringLiteral("items")) ? 50 : 30;
    const int limit = std::clamp(args.value(QStringLiteral("limit")).toInt(defaultLimit), 1, 200);
    const QString q = args.value(QStringLiteral("query")).toString().trimmed();
    const QString qLower = q.toLower();
    const SearchIndex *sidx = db.searchIndex.get();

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

    auto visitNamedCandidates = [&](const QVector<NamedEntry> &vec,
                                    const NamedTableIndex *tbl,
                                    bool nameOnly,
                                    const auto &onMatch) {
        if (qLower.isEmpty()) {
            for (int i = 0; i < vec.size(); ++i) {
                if (statsOut) ++statsOut->candidateChecks;
                if (!onMatch(i)) break;
            }
            return;
        }
        if (tbl && tbl->lowerName.size() == static_cast<size_t>(vec.size())) {
            std::vector<int> candidates;
            if (tbl->posting.lookupCandidates(qLower, candidates, statsOut ? &statsOut->postingSteps : nullptr)) {
                for (int i : candidates) {
                    if (statsOut) ++statsOut->candidateChecks;
                    const size_t ui = static_cast<size_t>(i);
                    const bool hit = tbl->lowerName[ui].contains(qLower)
                        || (!nameOnly && tbl->lowerDesc[ui].contains(qLower));
                    if (hit && !onMatch(i)) break;
                }
                return;
            }
            for (int i = 0; i < vec.size(); ++i) {
                if (statsOut) ++statsOut->candidateChecks;
                const size_t ui = static_cast<size_t>(i);
                const bool hit = tbl->lowerName[ui].contains(qLower)
                    || (!nameOnly && tbl->lowerDesc[ui].contains(qLower));
                if (hit && !onMatch(i)) break;
            }
            return;
        }
        for (int i = 0; i < vec.size(); ++i) {
            if (statsOut) ++statsOut->candidateChecks;
            const auto &e = vec[i];
            const bool hit = e.name.contains(q, Qt::CaseInsensitive)
                || (!nameOnly && e.description.contains(q, Qt::CaseInsensitive));
            if (hit && !onMatch(i)) break;
        }
    };

    if (m == QStringLiteral("switches") || m == QStringLiteral("variables") || m == QStringLiteral("items")) {
        const QString cat = (m == QStringLiteral("items"))
            ? args.value(QStringLiteral("category")).toString(QStringLiteral("items")).trimmed().toLower()
            : m;
        const QVector<NamedEntry> *vec = &db.items;
        const QHash<int, int> *idx = &db.itemIndexById;
        const NamedTableIndex *tbl = sidx ? &sidx->items : nullptr;
        if (cat == QStringLiteral("switches")) { vec = &db.switches; idx = &db.switchIndexById; tbl = sidx ? &sidx->switches : nullptr; }
        else if (cat == QStringLiteral("variables")) { vec = &db.variables; idx = &db.variableIndexById; tbl = sidx ? &sidx->variables : nullptr; }
        else if (cat == QStringLiteral("weapons")) { vec = &db.weapons; idx = &db.weaponIndexById; tbl = sidx ? &sidx->weapons : nullptr; }
        else if (cat == QStringLiteral("armors")) { vec = &db.armors; idx = &db.armorIndexById; tbl = sidx ? &sidx->armors : nullptr; }
        else if (cat == QStringLiteral("skills")) { vec = &db.skills; idx = &db.skillIndexById; tbl = sidx ? &sidx->skills : nullptr; }
        else if (cat == QStringLiteral("actors")) { vec = &db.actors; idx = &db.actorIndexById; tbl = sidx ? &sidx->actors : nullptr; }
        else if (cat == QStringLiteral("enemies")) { vec = &db.enemies; idx = &db.enemyIndexById; tbl = sidx ? &sidx->enemies : nullptr; }

        QJsonArray out;
        if (args.contains(QStringLiteral("id")) && args.value(QStringLiteral("id")).toInt(0) > 0) {
            const int targetId = args.value(QStringLiteral("id")).toInt();
            const auto it = idx->constFind(targetId);
            if (it != idx->constEnd() && it.value() >= 0 && it.value() < vec->size()) {
                if (statsOut) ++statsOut->candidateChecks;
                out.append(entryToJson((*vec)[it.value()]));
            }
        } else {
            visitNamedCandidates(*vec, tbl, false, [&](int i) {
                out.append(entryToJson((*vec)[i]));
                return out.size() < limit;
            });
        }
        res.insert(QStringLiteral("category"), cat);
        res.insert(QStringLiteral("total"), vec->size());
        res.insert(QStringLiteral("items"), out);
        return res;
    }

    if (m == QStringLiteral("events")) {
        const QString idFilter = args.value(QStringLiteral("id")).toString().trimmed();
        const QString locFilter = args.value(QStringLiteral("location")).toString().trimmed();
        const QString idLower = idFilter.toLower();
        const QString locLower = locFilter.toLower();
        QJsonArray out;

        const bool hasIndexedEvents = sidx && sidx->events.lowerId.size() == static_cast<size_t>(db.events.size());
        auto checkEventRow = [&](int i) -> bool {
            if (statsOut) ++statsOut->candidateChecks;
            if (hasIndexedEvents) {
                const size_t ui = static_cast<size_t>(i);
                if (!idLower.isEmpty() && sidx->events.lowerId[ui] != idLower) return true;
                if (!locLower.isEmpty() && !sidx->events.lowerLocation[ui].contains(locLower)) return true;
                if (!qLower.isEmpty()
                    && !sidx->events.lowerName[ui].contains(qLower)
                    && !sidx->events.lowerLocation[ui].contains(qLower)
                    && !sidx->events.lowerId[ui].contains(qLower)) {
                    return true;
                }
            } else {
                const auto &ev = db.events[i];
                if (!idFilter.isEmpty() && ev.id.compare(idFilter, Qt::CaseInsensitive) != 0) return true;
                if (!locFilter.isEmpty() && !ev.location.contains(locFilter, Qt::CaseInsensitive)) return true;
                if (!q.isEmpty()
                    && !ev.name.contains(q, Qt::CaseInsensitive)
                    && !ev.location.contains(q, Qt::CaseInsensitive)
                    && !ev.id.contains(q, Qt::CaseInsensitive)) {
                    return true;
                }
            }
            out.append(eventToJson(db.events[i]));
            return out.size() < limit;
        };

        std::vector<int> candidates;
        bool useCandidates = false;
        if (hasIndexedEvents) {
            if (!idLower.isEmpty()) {
                const auto it = sidx->events.idxByLowerId.constFind(idLower);
                if (it != sidx->events.idxByLowerId.constEnd()) candidates = it.value();
                useCandidates = true;
            } else if (!qLower.isEmpty()) {
                useCandidates = sidx->events.headerPosting.lookupCandidates(
                    qLower, candidates, statsOut ? &statsOut->postingSteps : nullptr);
            } else if (!locLower.isEmpty()) {
                useCandidates = sidx->events.locPosting.lookupCandidates(
                    locLower, candidates, statsOut ? &statsOut->postingSteps : nullptr);
            }
        }

        if (useCandidates) {
            for (int i : candidates) {
                if (!checkEventRow(i)) break;
            }
        } else {
            for (int i = 0; i < db.events.size(); ++i) {
                if (!checkEventRow(i)) break;
            }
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
            visitNamedCandidates(db.switches, sidx ? &sidx->switches : nullptr, true, [&](int i) {
                for (const auto &r : db.switchRefs.value(db.switches[i].id)) {
                    refsOut.append(refToJson(r));
                    if (refsOut.size() >= limit) return false;
                }
                return refsOut.size() < limit;
            });
            if (refsOut.size() < limit) {
                visitNamedCandidates(db.variables, sidx ? &sidx->variables : nullptr, true, [&](int i) {
                    for (const auto &r : db.variableRefs.value(db.variables[i].id)) {
                        refsOut.append(refToJson(r));
                        if (refsOut.size() >= limit) return false;
                    }
                    return refsOut.size() < limit;
                });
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
        auto scanVec = [&](const char *catName, const QVector<NamedEntry> &vec, const NamedTableIndex *tbl) {
            if (matches.size() >= limit) return;
            if (!catFilter.isEmpty() && catFilter != QLatin1String(catName)) return;
            visitNamedCandidates(vec, tbl, false, [&](int i) {
                QJsonObject o = entryToJson(vec[i]);
                o.insert(QStringLiteral("category"), QString::fromLatin1(catName));
                matches.append(o);
                return matches.size() < limit;
            });
        };
        scanVec("switches", db.switches, sidx ? &sidx->switches : nullptr);
        scanVec("variables", db.variables, sidx ? &sidx->variables : nullptr);
        scanVec("items", db.items, sidx ? &sidx->items : nullptr);
        scanVec("weapons", db.weapons, sidx ? &sidx->weapons : nullptr);
        scanVec("armors", db.armors, sidx ? &sidx->armors : nullptr);
        scanVec("skills", db.skills, sidx ? &sidx->skills : nullptr);
        scanVec("actors", db.actors, sidx ? &sidx->actors : nullptr);
        scanVec("enemies", db.enemies, sidx ? &sidx->enemies : nullptr);

        if (matches.size() < limit && (catFilter.isEmpty() || catFilter == QStringLiteral("events"))) {
            const bool hasIndexedEvents = sidx && sidx->events.lowerId.size() == static_cast<size_t>(db.events.size());
            auto eventMatches = [&](int i) -> bool {
                if (qLower.isEmpty()) return true;
                if (hasIndexedEvents) {
                    const size_t ui = static_cast<size_t>(i);
                    if (sidx->events.lowerName[ui].contains(qLower)
                        || sidx->events.lowerLocation[ui].contains(qLower)
                        || sidx->events.lowerId[ui].contains(qLower)) {
                        return true;
                    }
                    for (const QString &f : sidx->events.lowerExtraFields[ui]) {
                        if (f.contains(qLower)) return true;
                    }
                    return false;
                }
                const auto &ev = db.events[i];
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
            auto emitEvent = [&](int i) -> bool {
                if (statsOut) ++statsOut->candidateChecks;
                if (!eventMatches(i)) return true;
                const auto &ev = db.events[i];
                matches.append(QJsonObject{
                    {QStringLiteral("category"), QStringLiteral("events")},
                    {QStringLiteral("id"), ev.id},
                    {QStringLiteral("name"), ev.name},
                    {QStringLiteral("location"), ev.location}
                });
                return matches.size() < limit;
            };

            std::vector<int> candidates;
            if (hasIndexedEvents && !qLower.isEmpty()
                && sidx->events.fullPosting.lookupCandidates(qLower, candidates, statsOut ? &statsOut->postingSteps : nullptr)) {
                for (int i : candidates) {
                    if (!emitEvent(i)) break;
                }
            } else {
                for (int i = 0; i < db.events.size(); ++i) {
                    if (!emitEvent(i)) break;
                }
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
