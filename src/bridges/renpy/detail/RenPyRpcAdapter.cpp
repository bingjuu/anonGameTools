// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "RenPyRpcAdapter.h"
#include "RenPyGameBridge.h"

#include "bridge_spi/BridgeRpcCodec.h"

#include <QJsonArray>
#include <QUrlQuery>

namespace agt::bridges::detail {

using namespace agt::spi;

namespace {

bool isCanonicalRenPyRoute(const QString &route)
{
    return route == QLatin1String("/capabilities")
        || route == QLatin1String("/stats/find")
        || route == QLatin1String("/values/search")
        || route == QLatin1String("/objects/inspect")
        || route == QLatin1String("/objects/read")
        || route == QLatin1String("/objects/write")
        || route == QLatin1String("/progression/inspect")
        || route == QLatin1String("/cheats/apply")
        || route == QLatin1String("/mosaic/candidates")
        || route == QLatin1String("/mosaic/inspect")
        || route == QLatin1String("/mosaic/apply")
        || route == QLatin1String("/mosaic/revert")
        || route == QLatin1String("/time/scale")
        || route == QLatin1String("/database/summary");
}

} // namespace

RenPyTranslatedRequest translateRenPyRequest(const QString &route,
                                             const QByteArray &method,
                                             const QJsonObject &args)
{
    RenPyTranslatedRequest out;
    if (!isCanonicalRenPyRoute(route)) {
        out.isCanonical = false;
        out.wireMethod = method.isEmpty() ? QByteArrayLiteral("POST") : method;
        out.wirePath = route;
        out.wireBody = args;
        return out;
    }
    out.isCanonical = true;
    out.wireMethod = QByteArrayLiteral("POST");

    if (route == QLatin1String("/capabilities")) {
        out.wireMethod = QByteArrayLiteral("GET");
        out.wirePath = QStringLiteral("/capabilities");
        return out;
    }
    if (route == QLatin1String("/stats/find")) {
        out.wirePath = QStringLiteral("/stats/find");
        QString q = args.value(QStringLiteral("query")).toString().trimmed();
        if (q.isEmpty()) q = args.value(QStringLiteral("category")).toString().trimmed();
        out.wireBody[QStringLiteral("query")] = q;
        if (args.contains(QStringLiteral("currentValue")) && !args.value(QStringLiteral("currentValue")).isNull()) {
            const QString curText = args.value(QStringLiteral("currentValue")).toVariant().toString().trimmed();
            if (!curText.isEmpty()) out.wireBody[QStringLiteral("currentValue")] = parseScriptLiteralValue(curText);
        }
        const QString prevId = args.value(QStringLiteral("previousSearchId")).toString(args.value(QStringLiteral("searchId")).toString()).trimmed();
        if (!prevId.isEmpty()) {
            out.wireBody[QStringLiteral("previousSearchId")] = prevId;
        }
        const int cursorOffset = qMax(0, args.value(QStringLiteral("cursor")).toString().toInt());
        const int pageSize = qBound(1, args.value(QStringLiteral("pageSize")).toInt(args.value(QStringLiteral("limit")).toInt(50)), 256);
        out.wireBody[QStringLiteral("offset")] = cursorOffset;
        out.wireBody[QStringLiteral("maxResults")] = qMin(257, pageSize + 1);
        return out;
    }
    if (route == QLatin1String("/values/search")) {
        out.wirePath = QStringLiteral("/values/search");
        out.wireBody[QStringLiteral("value")] = parseScriptLiteralValue(args.value(QStringLiteral("text")).toString());
        if (!args.value(QStringLiteral("searchId")).toString().isEmpty()) {
            out.wireBody[QStringLiteral("previousSearchId")] = args.value(QStringLiteral("searchId"));
        }
        out.wireBody[QStringLiteral("maxResults")] = args.value(QStringLiteral("limit")).toInt(100);
        return out;
    }
    if (route == QLatin1String("/objects/inspect")) {
        out.wirePath = QStringLiteral("/objects/inspect");
        QString objPath = args.value(QStringLiteral("objectId")).toString().trimmed();
        if (objPath.isEmpty() || objPath == QLatin1String("window")) objPath = QStringLiteral("store");
        out.wireBody[QStringLiteral("path")] = objPath;
        if (args.contains(QStringLiteral("pageSize"))) out.wireBody[QStringLiteral("pageSize")] = args.value(QStringLiteral("pageSize"));
        if (!args.value(QStringLiteral("cursor")).toString().isEmpty()) out.wireBody[QStringLiteral("cursor")] = args.value(QStringLiteral("cursor"));
        return out;
    }
    if (route == QLatin1String("/objects/read")) {
        out.wirePath = QStringLiteral("/members/read");
        out.wireBody[QStringLiteral("path")] = joinScriptPath(
            args.value(QStringLiteral("objectId")).toString(),
            args.value(QStringLiteral("member")).toString(),
            args.value(QStringLiteral("path")).toArray());
        return out;
    }
    if (route == QLatin1String("/objects/write")) {
        out.wirePath = QStringLiteral("/members/write");
        out.wireBody[QStringLiteral("path")] = joinScriptPath(
            args.value(QStringLiteral("objectId")).toString(),
            args.value(QStringLiteral("member")).toString(),
            args.value(QStringLiteral("path")).toArray());
        out.wireBody[QStringLiteral("mode")] = args.value(QStringLiteral("operation")).toString(QStringLiteral("set"));
        out.wireBody[QStringLiteral("value")] = parseTypedWriteValue(args.value(QStringLiteral("value")).toObject());
        return out;
    }
    if (route == QLatin1String("/progression/inspect")) {
        out.wirePath = QStringLiteral("/progression/inspect");
        return out;
    }
    if (route == QLatin1String("/cheats/apply")) {
        out.wirePath = QStringLiteral("/cheats/apply");
        QJsonArray ops, unfreezeArr;
        bool unfreezeAll = false;
        for (const QJsonValue &item : args.value(QStringLiteral("actions")).toArray()) {
            const QJsonObject act = item.toObject();
            const QString t = act.value(QStringLiteral("type")).toString(act.value(QStringLiteral("mode")).toString()).trimmed().toLower();
            const QString fullPath = joinScriptPath(
                act.value(QStringLiteral("objectId")).toString(),
                act.value(QStringLiteral("member")).toString(),
                act.value(QStringLiteral("path")).toArray());
            if (t == QLatin1String("batch-write")) {
                const QJsonValue v = act.value(QStringLiteral("value")).isObject()
                    ? parseTypedWriteValue(act.value(QStringLiteral("value")).toObject())
                    : act.value(QStringLiteral("value"));
                ops.append(QJsonObject{
                    {QStringLiteral("path"), fullPath},
                    {QStringLiteral("mode"), act.value(QStringLiteral("operation")).toString(QStringLiteral("set"))},
                    {QStringLiteral("value"), v}
                });
            } else if (t == QLatin1String("freeze")) {
                const QJsonValue v = act.value(QStringLiteral("value")).isObject()
                    ? parseTypedWriteValue(act.value(QStringLiteral("value")).toObject())
                    : act.value(QStringLiteral("value"));
                ops.append(QJsonObject{
                    {QStringLiteral("path"), fullPath}, {QStringLiteral("mode"), QStringLiteral("set")},
                    {QStringLiteral("value"), v}, {QStringLiteral("freeze"), true}
                });
            } else if (t == QLatin1String("unfreeze")) {
                if (act.value(QStringLiteral("all")).toBool()) {
                    unfreezeAll = true;
                } else {
                    const QString id = act.value(QStringLiteral("freezeId")).toString(fullPath).trimmed();
                    if (id.isEmpty()) {
                        out.valid = false;
                        out.validationError = QStringLiteral("invalid-cheat-action");
                        out.validationExtra = QJsonObject{
                            {QStringLiteral("hint"), QStringLiteral("unfreeze requires all:true, freezeId, or objectId + member/path.")}
                        };
                        return out;
                    }
                    unfreezeArr.append(id);
                }
            } else if (t == QLatin1String("clear-all")) {
                unfreezeAll = true;
            } else {
                out.valid = false;
                out.validationError = QStringLiteral("unsupported-cheat-action");
                out.validationExtra = QJsonObject{
                    {QStringLiteral("actionType"), t}, {QStringLiteral("backend"), QStringLiteral("renpy")}
                };
                return out;
            }
        }
        if (!ops.isEmpty()) out.wireBody[QStringLiteral("operations")] = ops;
        if (!unfreezeArr.isEmpty()) out.wireBody[QStringLiteral("unfreeze")] = unfreezeArr;
        if (unfreezeAll) out.wireBody[QStringLiteral("unfreezeAll")] = true;
        if (out.wireBody.isEmpty()) {
            out.valid = false;
            out.validationError = QStringLiteral("unsupported-cheat-action");
        }
        return out;
    }
    if (route == QLatin1String("/mosaic/candidates") || route == QLatin1String("/mosaic/inspect")) {
        out.wirePath = QStringLiteral("/mosaic/candidates");
        return out;
    }
    if (route == QLatin1String("/mosaic/apply") || route == QLatin1String("/mosaic/revert")) {
        out.wirePath = QStringLiteral("/mosaic/apply");
        const bool isRevert = (route == QLatin1String("/mosaic/revert")) || args.value(QStringLiteral("revert")).toBool();
        if (isRevert) {
            out.wireBody[QStringLiteral("action")] = QStringLiteral("restore");
            return out;
        }
        auto resolveRenPySwitchPath = [](const QJsonObject &a) -> QString {
            const QString oid = a.value(QStringLiteral("objectId")).toString().trimmed();
            const QString mem = a.value(QStringLiteral("member")).toString().trimmed();
            if (mem.isEmpty()) return oid;
            if (oid.isEmpty()) return mem;
            if (oid == mem || oid.endsWith(QLatin1Char('.') + mem)) return oid;
            return joinScriptPath(oid, mem, QJsonArray{});
        };
        const QJsonArray rawActions = args.value(QStringLiteral("actions")).toArray();
        bool hasSwitchMode = false;
        for (const QJsonValue &item : rawActions) {
            const QString m = item.toObject().value(QStringLiteral("mode")).toString().trimmed().toLower();
            if (m == QLatin1String("set-switch") || m == QLatin1String("set-var")) { hasSwitchMode = true; break; }
        }
        if (rawActions.size() > 1 || hasSwitchMode) {
            QJsonArray batchActions;
            for (const QJsonValue &item : rawActions) {
                const QJsonObject a = item.toObject();
                const QString m = a.value(QStringLiteral("mode")).toString().trimmed().toLower();
                if (m == QLatin1String("set-switch") || m == QLatin1String("set-var")) {
                    QJsonObject sub{{QStringLiteral("action"), QStringLiteral("set-switch")}, {QStringLiteral("path"), resolveRenPySwitchPath(a)}};
                    if (a.contains(QStringLiteral("value"))) sub[QStringLiteral("value")] = parseScriptLiteralValue(a.value(QStringLiteral("value")).toVariant().toString());
                    batchActions.append(sub);
                } else {
                    batchActions.append(QJsonObject{{QStringLiteral("action"), QStringLiteral("hide")}, {QStringLiteral("id"), a.value(QStringLiteral("objectId")).toString()}});
                }
            }
            out.wireBody[QStringLiteral("actions")] = batchActions;
        } else {
            out.wireBody[QStringLiteral("action")] = QStringLiteral("hide");
            QJsonArray ids;
            for (const QJsonValue &item : rawActions) {
                const QString oid = item.toObject().value(QStringLiteral("objectId")).toString();
                if (!oid.isEmpty()) ids.append(oid);
            }
            if (!ids.isEmpty()) out.wireBody[QStringLiteral("ids")] = ids;
        }
        return out;
    }
    if (route == QLatin1String("/time/scale")) {
        out.wirePath = QStringLiteral("/speed/set");
        out.wireBody[QStringLiteral("multiplier")] = args.value(QStringLiteral("multiplier")).toDouble(1.0);
        return out;
    }
    if (route == QLatin1String("/database/summary")) {
        out.wireMethod = QByteArrayLiteral("GET");
        QUrlQuery q;
        const QString mode = args.value(QStringLiteral("mode")).toString(QStringLiteral("summary")).trimmed();
        if (!mode.isEmpty()) q.addQueryItem(QStringLiteral("mode"), mode);
        const QString kw = args.value(QStringLiteral("query")).toString().trimmed();
        if (!kw.isEmpty()) q.addQueryItem(QStringLiteral("query"), kw);
        const QString cat = args.value(QStringLiteral("category")).toString().trimmed();
        if (!cat.isEmpty()) q.addQueryItem(QStringLiteral("category"), cat);
        if (args.contains(QStringLiteral("limit"))) {
            q.addQueryItem(QStringLiteral("limit"), QString::number(qBound(1, args.value(QStringLiteral("limit")).toInt(30), 100)));
        }
        QString qs = q.toString(QUrl::FullyEncoded);
        qs.replace(QLatin1Char('+'), QStringLiteral("%2B"));
        out.wirePath = qs.isEmpty() ? QStringLiteral("/database/summary") : (QStringLiteral("/database/summary?") + qs);
        return out;
    }

    out.valid = false;
    out.validationError = QStringLiteral("unsupported-renpy-route");
    return out;
}

void translateRenPyResponse(const QString &route,
                            const QJsonObject &originalArgs,
                            agt::spi::BridgeRpcEnvelope &env)
{
    if (!env.ok) return;
    const QJsonObject raw = env.result;
    QJsonObject adapted;
    QString envState = QStringLiteral("completed");

    if (route == QLatin1String("/capabilities")) {
        adapted = normalizeScriptBridgeCapabilities(QStringLiteral("renpy"), raw);
    } else if (route == QLatin1String("/stats/find")) {
        const QJsonArray allCands = adaptScriptCandidates(raw.value(QStringLiteral("matches")).toArray(), QStringLiteral("renpy"), false);
        const int cursorOffset = qMax(0, originalArgs.value(QStringLiteral("cursor")).toString().toInt());
        const int pageSize = qBound(1, originalArgs.value(QStringLiteral("pageSize")).toInt(originalArgs.value(QStringLiteral("limit")).toInt(50)), 256);
        const bool offsetApplied = raw.value(QStringLiteral("offsetApplied")).toBool(false);
        const int rawTotal = raw.value(QStringLiteral("total")).toInt(allCands.size());
        const ScriptStatPageResult paged = pageScriptStatCandidates(
            allCands, cursorOffset, pageSize, offsetApplied, rawTotal, raw.value(QStringLiteral("truncated")).toBool(false));
        adapted = QJsonObject{
            {QStringLiteral("searchId"), raw.value(QStringLiteral("searchId"))},
            {QStringLiteral("totalMatched"), paged.totalMatched},
            {QStringLiteral("candidates"), paged.candidates},
            {QStringLiteral("pageInfo"), paged.pageInfo}
        };
    } else if (route == QLatin1String("/values/search")) {
        const QJsonArray cands = adaptScriptCandidates(raw.value(QStringLiteral("matches")).toArray(), QStringLiteral("renpy"), true);
        adapted = QJsonObject{{QStringLiteral("searchId"), raw.value(QStringLiteral("searchId"))},
                              {QStringLiteral("total"), raw.value(QStringLiteral("total")).toInt(cands.size())},
                              {QStringLiteral("candidates"), cands}};
    } else if (route == QLatin1String("/objects/inspect")) {
        QJsonArray members, items;
        const QString rawType = raw.value(QStringLiteral("type")).toString();
        const bool isList = (rawType == QLatin1String("list"));
        const bool isDict = (rawType == QLatin1String("dict"));
        for (const QJsonValue &item : raw.value(QStringLiteral("items")).toArray()) {
            const QJsonObject e = item.toObject();
            const QString eName = e.value(QStringLiteral("name")).toString();
            const QString eType = e.value(QStringLiteral("type")).toString();
            const bool writable = (eType == QLatin1String("int") || eType == QLatin1String("float")
                                   || eType == QLatin1String("bool") || eType == QLatin1String("str")
                                   || eType == QLatin1String("null"));
            if (isList && eName.startsWith(QLatin1Char('[')) && eName.endsWith(QLatin1Char(']'))) {
                bool okIdx = false;
                const int idx = eName.mid(1, eName.size() - 2).toInt(&okIdx);
                if (okIdx) items.append(QJsonObject{{QStringLiteral("index"), idx}, {QStringLiteral("value"), e.value(QStringLiteral("value"))}});
            } else if (isDict) {
                items.append(QJsonObject{{QStringLiteral("key"), eName}, {QStringLiteral("value"), e.value(QStringLiteral("value"))}});
            }
            QJsonObject row{
                {QStringLiteral("name"), eName}, {QStringLiteral("kind"), QStringLiteral("field")},
                {QStringLiteral("type"), eType}, {QStringLiteral("readable"), true},
                {QStringLiteral("writable"), writable}, {QStringLiteral("value"), e.value(QStringLiteral("value"))}
            };
            if (!writable && !e.value(QStringLiteral("path")).toString().isEmpty()) row[QStringLiteral("objectId")] = e.value(QStringLiteral("path")).toString();
            members.append(row);
        }
        adapted = QJsonObject{
            {QStringLiteral("type"), raw.value(QStringLiteral("type")).toString(QStringLiteral("store"))},
            {QStringLiteral("path"), raw.value(QStringLiteral("path"))},
            {QStringLiteral("members"), members}, {QStringLiteral("items"), items}, {QStringLiteral("methods"), QJsonArray{}}
        };
        if (raw.contains(QStringLiteral("pageInfo"))) adapted[QStringLiteral("pageInfo")] = raw.value(QStringLiteral("pageInfo"));
    } else if (route == QLatin1String("/objects/read")) {
        adapted = makeScriptTypedValue(raw.value(QStringLiteral("value")), raw.value(QStringLiteral("type")).toString());
        adapted[QStringLiteral("snapshotId")] = raw.value(QStringLiteral("path")).toString();
        adapted[QStringLiteral("path")] = raw.value(QStringLiteral("path")).toString();
        adapted[QStringLiteral("frozen")] = raw.value(QStringLiteral("frozen")).toBool();
    } else if (route == QLatin1String("/objects/write")) {
        const bool verified = raw.value(QStringLiteral("verified")).toBool(true);
        envState = verified ? QStringLiteral("verified") : QStringLiteral("executed-unverified");
        adapted = QJsonObject{
            {QStringLiteral("path"), raw.value(QStringLiteral("path"))},
            {QStringLiteral("target"), makeScriptTypedValue(raw.value(QStringLiteral("target")))},
            {QStringLiteral("after"), makeScriptTypedValue(raw.value(QStringLiteral("after")))},
            {QStringLiteral("verified"), verified}
        };
    } else if (route == QLatin1String("/mosaic/candidates") || route == QLatin1String("/mosaic/inspect")) {
        adapted = adaptScriptMosaicInspect(raw, originalArgs, false);
    } else if (route == QLatin1String("/mosaic/apply") || route == QLatin1String("/mosaic/revert")) {
        const bool isRevert = (route == QLatin1String("/mosaic/revert")) || originalArgs.value(QStringLiteral("revert")).toBool();
        adapted = raw;
        const int appliedCount = raw.contains(QStringLiteral("affectedCount"))
            ? raw.value(QStringLiteral("affectedCount")).toInt()
            : (raw.value(QStringLiteral("hiddenCount")).toInt()
               + raw.value(QStringLiteral("restoredCount")).toInt()
               + raw.value(QStringLiteral("toggledCount")).toInt());
        adapted[QStringLiteral("applied")] = appliedCount;
        if (!isRevert && appliedCount == 0) {
            if (isAlreadyInTargetState(raw)) {
                adapted[QStringLiteral("alreadyInTargetState")] = true;
                adapted[QStringLiteral("state")] = QStringLiteral("verified");
                envState = QStringLiteral("verified");
            } else {
                const QString firstErr = firstFailedResultError(raw);
                adapted[QStringLiteral("state")] = QStringLiteral("not-executed");
                adapted[QStringLiteral("error")] = firstErr.isEmpty() ? QStringLiteral("no-mosaic-affected") : firstErr;
                envState = QStringLiteral("not-executed");
            }
        } else {
            adapted[QStringLiteral("state")] = QStringLiteral("verified");
            envState = QStringLiteral("verified");
        }
    } else if (route == QLatin1String("/time/scale")) {
        adapted = raw;
        adapted[QStringLiteral("multiplier")] = raw.value(QStringLiteral("multiplier")).toDouble(raw.value(QStringLiteral("scale")).toDouble(1.0));
        adapted[QStringLiteral("state")] = QStringLiteral("verified");
        envState = QStringLiteral("verified");
    } else if (route == QLatin1String("/cheats/apply")) {
        const QJsonArray appliedArr = raw.value(QStringLiteral("applied")).toArray();
        const QJsonArray errorsArr = raw.value(QStringLiteral("errors")).toArray();
        const int count = raw.value(QStringLiteral("count")).toInt(appliedArr.size());
        const bool nothingApplied = (count == 0 && appliedArr.isEmpty());
        adapted = raw;
        adapted[QStringLiteral("appliedCount")] = appliedArr.size();
        adapted[QStringLiteral("failed")] = errorsArr.size();
        adapted[QStringLiteral("state")] = nothingApplied ? QStringLiteral("not-executed") : QStringLiteral("verified");
        if (nothingApplied && !errorsArr.isEmpty()) {
            adapted[QStringLiteral("error")] = errorsArr.first().toObject().value(QStringLiteral("error")).toString(QStringLiteral("all-actions-failed"));
        }
        envState = adapted.value(QStringLiteral("state")).toString();
    } else {
        adapted = raw;
    }

    env.state = envState;
    env.result = adapted;
}

QString RenPyGameBridge::agentPromptHint() const
{
    const QString pyVer = m_capabilities.raw.value(QStringLiteral("pythonVersion")).toString(QStringLiteral("unknown"));
    return QStringLiteral("Active backend: Ren'Py Bridge (Python %1). "
        "Talk directly to renpy.store and persistent variables using the compound tools (query_game_database, find_game_stat, inspect_object, read_member, write_member, inspect_game_progression, apply_game_cheats, inspect_demosaic_scene, apply_demosaic_live) — do NOT use memory scanning (mem_*) while the Ren'Py Bridge is connected.\n"
        "Task routing:\n"
        "- Script labels, store/persistent overview, and demosaic hints: call query_game_database FIRST.\n"
        "- Stats, money, affection, flags in renpy.store / persistent: call find_game_stat first (supports query/category, currentValue exact search, previousSearchId narrowing, and cursor pagination) → write_member or apply_game_cheats (confirmation card and readback verification apply).\n"
        "- Script location, active screen, store/persistent flags: call inspect_game_progression.\n"
        "- Demosaic: call inspect_demosaic_scene (discovers both overlay image tags and mosaic/censor switches in store/persistent) → apply_demosaic_live (supports set-switch and overlay hiding; never modifies image files on disk; use revert:true to restore).\n"
        "- Speed: call set_game_speed (when available).\n")
        .arg(pyVer);
}

QJsonObject RenPyGameBridge::normalizedAgentCapabilities(const QJsonObject &rawOverride) const
{
    return normalizeScriptBridgeCapabilities(
        QStringLiteral("renpy"), rawOverride.isEmpty() ? m_capabilities.raw : rawOverride);
}

bool RenPyGameBridge::supportsCheatAction(const QString &actionType, const QJsonObject &) const
{
    const QString t = actionType.trimmed().toLower();
    return t == QLatin1String("batch-write") || t == QLatin1String("freeze")
        || t == QLatin1String("unfreeze") || t == QLatin1String("clear-all");
}

} // namespace agt::bridges::detail
