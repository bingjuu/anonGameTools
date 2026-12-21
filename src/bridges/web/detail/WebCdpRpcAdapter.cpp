// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "WebCdpRpcAdapter.h"
#include "WebCdpGameBridge.h"

#include "bridge_spi/BridgeRpcCodec.h"

#include <QJsonArray>
#include <cmath>

namespace agt::bridges::detail {

using namespace agt::spi;

WebCdpTranslatedRequest translateWebCdpRequest(const QString &route,
                                               const QJsonObject &args,
                                               const QJsonObject &capsRaw)
{
    WebCdpTranslatedRequest out;
    if (!route.startsWith(QLatin1Char('/'))) {
        out.isCanonical = false;
        out.wireAction = route;
        out.wireArgs = args;
        return out;
    }
    out.isCanonical = true;

    if (route == QLatin1String("/capabilities")) {
        out.wireAction = QStringLiteral("capabilities");
        return out;
    }
    if (route == QLatin1String("/stats/find")) {
        QString q = args.value(QStringLiteral("query")).toString().trimmed();
        if (q.isEmpty()) q = args.value(QStringLiteral("category")).toString().trimmed();
        const QString curVal = args.value(QStringLiteral("currentValue")).toVariant().toString().trimmed();
        const QString prevId = args.value(QStringLiteral("previousSearchId")).toString(args.value(QStringLiteral("searchId")).toString()).trimmed();
        const int cursorOffset = qMax(0, args.value(QStringLiteral("cursor")).toString().toInt());
        const int pageSize = qBound(1, args.value(QStringLiteral("pageSize")).toInt(args.value(QStringLiteral("limit")).toInt(40)), 256);
        const int reqMax = qMin(257, pageSize + 1);
        if (q.isEmpty() && (!curVal.isEmpty() || !prevId.isEmpty())) {
            out.wireAction = QStringLiteral("values.search");
            if (!curVal.isEmpty()) out.wireArgs[QStringLiteral("value")] = parseScriptLiteralValue(curVal);
            if (!prevId.isEmpty()) out.wireArgs[QStringLiteral("searchId")] = prevId;
            out.wireArgs[QStringLiteral("offset")] = cursorOffset;
            out.wireArgs[QStringLiteral("maxResults")] = reqMax;
            return out;
        }
        out.wireAction = QStringLiteral("stats.find");
        out.wireArgs[QStringLiteral("query")] = q;
        if (!curVal.isEmpty()) out.wireArgs[QStringLiteral("currentValue")] = parseScriptLiteralValue(curVal);
        out.wireArgs[QStringLiteral("offset")] = cursorOffset;
        out.wireArgs[QStringLiteral("maxResults")] = reqMax;
        return out;
    }
    if (route == QLatin1String("/values/search")) {
        out.wireAction = QStringLiteral("values.search");
        out.wireArgs[QStringLiteral("value")] = parseScriptLiteralValue(args.value(QStringLiteral("text")).toString());
        if (!args.value(QStringLiteral("searchId")).toString().isEmpty()) {
            out.wireArgs[QStringLiteral("searchId")] = args.value(QStringLiteral("searchId")).toString();
        }
        out.wireArgs[QStringLiteral("maxResults")] = args.value(QStringLiteral("limit")).toInt(50);
        return out;
    }
    if (route == QLatin1String("/objects/inspect")) {
        out.wireAction = QStringLiteral("object.inspect");
        QString objPath = args.value(QStringLiteral("objectId")).toString().trimmed();
        if (objPath == QLatin1String("window") || objPath == QLatin1String("globalThis")) objPath.clear();
        out.wireArgs[QStringLiteral("path")] = objPath;
        if (args.contains(QStringLiteral("pageSize"))) out.wireArgs[QStringLiteral("pageSize")] = args.value(QStringLiteral("pageSize"));
        if (!args.value(QStringLiteral("cursor")).toString().isEmpty()) out.wireArgs[QStringLiteral("cursor")] = args.value(QStringLiteral("cursor"));
        return out;
    }
    if (route == QLatin1String("/objects/read")) {
        out.wireAction = QStringLiteral("member.read");
        out.wireArgs[QStringLiteral("path")] = joinScriptPath(
            args.value(QStringLiteral("objectId")).toString(),
            args.value(QStringLiteral("member")).toString(),
            args.value(QStringLiteral("path")).toArray());
        return out;
    }
    if (route == QLatin1String("/objects/write")) {
        out.wireAction = QStringLiteral("member.write");
        const QString fullPath = joinScriptPath(
            args.value(QStringLiteral("objectId")).toString(),
            args.value(QStringLiteral("member")).toString(),
            args.value(QStringLiteral("path")).toArray());
        const QString op = args.value(QStringLiteral("operation")).toString(QStringLiteral("set"));
        QJsonValue targetVal = parseTypedWriteValue(args.value(QStringLiteral("value")).toObject());
        if (op == QLatin1String("add")) {
            bool okBefore = false;
            const QJsonObject beforeObj = args.value(QStringLiteral("_beforeValue")).toObject();
            const double beforeNum = beforeObj.value(QStringLiteral("text")).toString().toDouble(&okBefore);
            if (!okBefore || !targetVal.isDouble()) {
                out.valid = false;
                out.validationError = QStringLiteral("invalid-write-contract");
                return out;
            }
            const double sum = beforeNum + targetVal.toDouble();
            targetVal = (std::floor(sum) == sum && sum >= -9007199254740992.0 && sum <= 9007199254740992.0)
                ? QJsonValue(static_cast<qint64>(sum))
                : QJsonValue(sum);
        }
        out.computedWriteTarget = targetVal;
        out.wireArgs[QStringLiteral("path")] = fullPath;
        out.wireArgs[QStringLiteral("value")] = targetVal;
        out.wireArgs[QStringLiteral("refresh")] = true;
        return out;
    }
    if (route == QLatin1String("/progression/inspect")) {
        out.wireAction = QStringLiteral("progression.inspect");
        return out;
    }
    if (route == QLatin1String("/cheats/apply")) {
        out.wireAction = QStringLiteral("cheats.apply");
        QJsonArray batchWrite, freezeArr, unfreezeArr;
        bool unfreezeAll = false;
        const bool isRpgMaker = capsRaw.value(QStringLiteral("adapter")).toString() == QLatin1String("rpgmaker");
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
                const QString op = act.value(QStringLiteral("operation")).toString(QStringLiteral("set")).trimmed().toLower();
                batchWrite.append(QJsonObject{
                    {QStringLiteral("path"), fullPath},
                    {QStringLiteral("operation"), op.isEmpty() ? QStringLiteral("set") : op},
                    {QStringLiteral("value"), v},
                    {QStringLiteral("refresh"), true}
                });
            } else if (t == QLatin1String("freeze")) {
                const QJsonValue v = act.value(QStringLiteral("value")).isObject()
                    ? parseTypedWriteValue(act.value(QStringLiteral("value")).toObject())
                    : act.value(QStringLiteral("value"));
                freezeArr.append(QJsonObject{{QStringLiteral("path"), fullPath}, {QStringLiteral("value"), v}});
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
            } else if (t == QLatin1String("noclip") && isRpgMaker) {
                out.wireArgs[QStringLiteral("noclip")] = act.contains(QStringLiteral("enabled")) ? act.value(QStringLiteral("enabled")).toBool(true) : true;
            } else {
                out.valid = false;
                out.validationError = QStringLiteral("unsupported-cheat-action");
                out.validationExtra = QJsonObject{
                    {QStringLiteral("actionType"), t}, {QStringLiteral("backend"), QStringLiteral("web-cdp")}
                };
                return out;
            }
        }
        if (!batchWrite.isEmpty()) out.wireArgs[QStringLiteral("batchWrite")] = batchWrite;
        if (!freezeArr.isEmpty()) out.wireArgs[QStringLiteral("freeze")] = freezeArr;
        if (!unfreezeArr.isEmpty()) out.wireArgs[QStringLiteral("unfreeze")] = unfreezeArr;
        if (unfreezeAll) out.wireArgs[QStringLiteral("unfreezeAll")] = true;
        if (args.contains(QStringLiteral("gold"))) out.wireArgs[QStringLiteral("gold")] = args.value(QStringLiteral("gold"));
        if (args.contains(QStringLiteral("noclip"))) out.wireArgs[QStringLiteral("noclip")] = args.value(QStringLiteral("noclip"));
        if (out.wireArgs.isEmpty()) {
            out.valid = false;
            out.validationError = QStringLiteral("unsupported-cheat-action");
        }
        return out;
    }
    if (route == QLatin1String("/mosaic/candidates") || route == QLatin1String("/mosaic/inspect")) {
        out.wireAction = QStringLiteral("mosaic.candidates");
        return out;
    }
    if (route == QLatin1String("/mosaic/apply") || route == QLatin1String("/mosaic/revert")) {
        out.wireAction = QStringLiteral("mosaic.apply");
        const bool isRevert = (route == QLatin1String("/mosaic/revert")) || args.value(QStringLiteral("revert")).toBool();
        if (isRevert) {
            out.wireArgs[QStringLiteral("action")] = QStringLiteral("restoreAll");
            return out;
        }
        const QJsonArray rawActions = args.value(QStringLiteral("actions")).toArray();
        bool hasSpecialMode = false;
        QJsonArray batchActions, ids;
        for (const QJsonValue &item : rawActions) {
            const QJsonObject a = item.toObject();
            const QString m = a.value(QStringLiteral("mode")).toString().trimmed().toLower();
            const QString oid = a.value(QStringLiteral("objectId")).toString();
            if (!oid.isEmpty()) ids.append(oid);
            if (m == QLatin1String("set-switch")) {
                hasSpecialMode = true;
                QJsonObject sub{{QStringLiteral("action"), QStringLiteral("set-switch")}, {QStringLiteral("id"), oid}};
                if (a.contains(QStringLiteral("switchId"))) sub[QStringLiteral("switchId")] = a.value(QStringLiteral("switchId"));
                if (a.contains(QStringLiteral("value"))) sub[QStringLiteral("value")] = parseScriptLiteralValue(a.value(QStringLiteral("value")).toVariant().toString());
                batchActions.append(sub);
            } else if (m == QLatin1String("hide-picture")) {
                hasSpecialMode = true;
                QJsonObject sub{{QStringLiteral("action"), QStringLiteral("hide-picture")}, {QStringLiteral("id"), oid}};
                if (a.contains(QStringLiteral("pictureId"))) sub[QStringLiteral("pictureId")] = a.value(QStringLiteral("pictureId"));
                batchActions.append(sub);
            } else {
                batchActions.append(QJsonObject{{QStringLiteral("action"), QStringLiteral("hide")}, {QStringLiteral("id"), oid}});
            }
        }
        if (hasSpecialMode) {
            out.wireArgs[QStringLiteral("actions")] = batchActions;
        } else {
            out.wireArgs[QStringLiteral("action")] = QStringLiteral("hide");
            if (!ids.isEmpty()) out.wireArgs[QStringLiteral("ids")] = ids;
        }
        return out;
    }
    if (route == QLatin1String("/time/scale")) {
        out.wireAction = QStringLiteral("speed.set");
        out.wireArgs[QStringLiteral("multiplier")] = args.value(QStringLiteral("multiplier")).toDouble(1.0);
        return out;
    }

    out.valid = false;
    out.validationError = QStringLiteral("unsupported-web-cdp-route");
    return out;
}

void translateWebCdpResponse(const QString &route,
                             const QJsonObject &originalArgs,
                             const QJsonValue &computedWriteTarget,
                             agt::spi::BridgeRpcEnvelope &env)
{
    if (!env.ok) return;
    const QJsonObject raw = env.result;
    QJsonObject adapted;
    QString envState = QStringLiteral("completed");

    if (route == QLatin1String("/capabilities")) {
        adapted = normalizeScriptBridgeCapabilities(QStringLiteral("web-cdp"), raw);
    } else if (route == QLatin1String("/stats/find")) {
        QJsonArray matches = raw.value(QStringLiteral("matches")).toArray();
        const bool fromValueSearch = raw.contains(QStringLiteral("searchId")) && !raw.value(QStringLiteral("searchId")).toString().isEmpty();
        const bool offsetApplied = raw.value(QStringLiteral("offsetApplied")).toBool(false);
        if (!fromValueSearch && !offsetApplied && originalArgs.contains(QStringLiteral("currentValue")) && !originalArgs.value(QStringLiteral("currentValue")).isNull()) {
            const QString wantText = originalArgs.value(QStringLiteral("currentValue")).toVariant().toString().trimmed();
            bool wantNumOk = false;
            const double wantNum = wantText.toDouble(&wantNumOk);
            if (!wantText.isEmpty()) {
                QJsonArray filtered;
                for (const QJsonValue &m : matches) {
                    const QJsonValue mv = m.toObject().value(QStringLiteral("value"));
                    if (wantNumOk && mv.isDouble() && std::fabs(mv.toDouble() - wantNum) <= 0.01) filtered.append(m);
                    else if (mv.toVariant().toString().compare(wantText, Qt::CaseInsensitive) == 0) filtered.append(m);
                }
                matches = filtered;
            }
        }
        const QJsonArray allCands = adaptScriptCandidates(matches, QStringLiteral("web-cdp"), false);
        const int cursorOffset = qMax(0, originalArgs.value(QStringLiteral("cursor")).toString().toInt());
        const int pageSize = qBound(1, originalArgs.value(QStringLiteral("pageSize")).toInt(originalArgs.value(QStringLiteral("limit")).toInt(40)), 256);
        const int rawTotal = raw.value(QStringLiteral("totalCandidates")).toInt(allCands.size());
        const ScriptStatPageResult paged = pageScriptStatCandidates(
            allCands, cursorOffset, pageSize, offsetApplied, rawTotal, raw.value(QStringLiteral("truncated")).toBool(false));
        adapted = QJsonObject{
            {QStringLiteral("adapter"), raw.value(QStringLiteral("adapter"))},
            {QStringLiteral("totalMatched"), paged.totalMatched},
            {QStringLiteral("candidates"), paged.candidates},
            {QStringLiteral("pageInfo"), paged.pageInfo}
        };
        if (fromValueSearch) {
            adapted[QStringLiteral("searchId")] = raw.value(QStringLiteral("searchId"));
            adapted[QStringLiteral("narrowed")] = !originalArgs.value(QStringLiteral("previousSearchId")).toString().isEmpty();
        }
    } else if (route == QLatin1String("/values/search")) {
        const QJsonArray cands = adaptScriptCandidates(raw.value(QStringLiteral("matches")).toArray(), QStringLiteral("web-cdp"), true);
        adapted = QJsonObject{{QStringLiteral("adapter"), raw.value(QStringLiteral("adapter"))},
                              {QStringLiteral("searchId"), raw.value(QStringLiteral("searchId"))},
                              {QStringLiteral("total"), raw.value(QStringLiteral("totalCandidates")).toInt(cands.size())},
                              {QStringLiteral("candidates"), cands}};
    } else if (route == QLatin1String("/objects/inspect")) {
        QJsonArray members, items;
        const bool isArray = raw.value(QStringLiteral("type")).toString() == QLatin1String("array");
        for (const QJsonValue &item : raw.value(QStringLiteral("items")).toArray()) {
            const QJsonObject m = item.toObject();
            const QString mName = m.value(QStringLiteral("name")).toString();
            const QString mType = m.value(QStringLiteral("type")).toString();
            const bool writable = (mType == QLatin1String("number") || mType == QLatin1String("string")
                                   || mType == QLatin1String("boolean") || mType == QLatin1String("null"));
            if (isArray) {
                bool okIdx = false;
                const int idx = mName.toInt(&okIdx);
                if (okIdx) items.append(QJsonObject{{QStringLiteral("index"), idx}, {QStringLiteral("value"), m.value(QStringLiteral("value"))}});
            }
            QJsonObject row{
                {QStringLiteral("name"), mName}, {QStringLiteral("kind"), QStringLiteral("field")},
                {QStringLiteral("type"), mType}, {QStringLiteral("readable"), true},
                {QStringLiteral("writable"), writable}, {QStringLiteral("value"), m.value(QStringLiteral("value"))}
            };
            if (!writable && !m.value(QStringLiteral("path")).toString().isEmpty()) row[QStringLiteral("objectId")] = m.value(QStringLiteral("path")).toString();
            members.append(row);
        }
        adapted = QJsonObject{
            {QStringLiteral("type"), raw.value(QStringLiteral("type")).toString(QStringLiteral("object"))},
            {QStringLiteral("path"), raw.value(QStringLiteral("path"))},
            {QStringLiteral("members"), members}, {QStringLiteral("items"), items}, {QStringLiteral("methods"), QJsonArray{}}
        };
        if (raw.contains(QStringLiteral("pageInfo"))) adapted[QStringLiteral("pageInfo")] = raw.value(QStringLiteral("pageInfo"));
    } else if (route == QLatin1String("/objects/read")) {
        if (!raw.value(QStringLiteral("exists")).toBool(true)) {
            env.ok = false;
            env.state = QStringLiteral("not-executed");
            env.error = QStringLiteral("member-not-found");
            env.result = {};
            return;
        }
        adapted = makeScriptTypedValue(raw.value(QStringLiteral("value")), raw.value(QStringLiteral("type")).toString());
        adapted[QStringLiteral("snapshotId")] = raw.value(QStringLiteral("path")).toString();
        adapted[QStringLiteral("path")] = raw.value(QStringLiteral("path")).toString();
        adapted[QStringLiteral("frozen")] = raw.value(QStringLiteral("frozen")).toBool();
    } else if (route == QLatin1String("/objects/write")) {
        const bool verified = raw.value(QStringLiteral("verified")).toBool(true);
        envState = verified ? QStringLiteral("verified") : QStringLiteral("executed-unverified");
        adapted = QJsonObject{
            {QStringLiteral("path"), raw.value(QStringLiteral("path"))},
            {QStringLiteral("target"), makeScriptTypedValue(computedWriteTarget)},
            {QStringLiteral("after"), makeScriptTypedValue(raw.value(QStringLiteral("value")))},
            {QStringLiteral("verified"), verified}
        };
    } else if (route == QLatin1String("/mosaic/candidates") || route == QLatin1String("/mosaic/inspect")) {
        adapted = adaptScriptMosaicInspect(raw, originalArgs, true);
    } else if (route == QLatin1String("/mosaic/apply") || route == QLatin1String("/mosaic/revert")) {
        const bool isRevert = (route == QLatin1String("/mosaic/revert")) || originalArgs.value(QStringLiteral("revert")).toBool();
        const int affected = raw.value(QStringLiteral("affectedCount")).toInt();
        adapted = raw;
        adapted[QStringLiteral("applied")] = affected;
        if (!isRevert && affected == 0) {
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
    } else if (route == QLatin1String("/cheats/apply")) {
        const QJsonArray appliedArr = raw.value(QStringLiteral("applied")).toArray();
        const QJsonArray errorsArr = raw.value(QStringLiteral("errors")).toArray();
        adapted = raw;
        adapted[QStringLiteral("appliedCount")] = appliedArr.size();
        adapted[QStringLiteral("failed")] = errorsArr.size();
        const bool nothingApplied = appliedArr.isEmpty();
        adapted[QStringLiteral("state")] = nothingApplied ? QStringLiteral("not-executed") : QStringLiteral("verified");
        if (nothingApplied && !errorsArr.isEmpty()) {
            adapted[QStringLiteral("error")] = errorsArr.first().toObject().value(QStringLiteral("error")).toString(QStringLiteral("all-actions-failed"));
        }
        envState = adapted.value(QStringLiteral("state")).toString();
    } else if (route == QLatin1String("/time/scale")) {
        adapted = raw;
        adapted[QStringLiteral("state")] = QStringLiteral("verified");
        envState = QStringLiteral("verified");
    } else {
        adapted = raw;
    }

    env.state = envState;
    env.result = adapted;
}

QString WebCdpGameBridge::agentPromptHint() const
{
    const QJsonObject &raw = m_capabilities.raw;
    const QString adapter = raw.value(QStringLiteral("adapter")).toString(QStringLiteral("generic-web"));
    const QString hint = raw.value(QStringLiteral("engineHint")).toString(adapter);
    return QStringLiteral("Active backend: Web CDP Bridge (adapter: %1, engine: %2). "
        "Talk directly to the live JavaScript runtime using the compound tools (query_game_database, find_game_stat, inspect_object, read_member, write_member, inspect_game_progression, apply_game_cheats, inspect_demosaic_scene, apply_demosaic_live, set_game_speed) — do NOT use V8 memory scanning (mem_*) while the Web CDP Bridge is connected.\n"
        "Task routing:\n"
        "- Switches, variables, items, event conditions, and demosaic hints: call query_game_database FIRST (0ms host-side index), then read/write directly.\n"
        "- Stats, gold, HP, variables, switches: call find_game_stat (supports query/category, currentValue exact search, previousSearchId narrowing, and cursor pagination) → write_member or apply_game_cheats (confirmation card and readback verification apply).\n"
        "- Progression / map / passage / flags: call inspect_game_progression.\n"
        "- Demosaic: call inspect_demosaic_scene (discovers RPG Maker switches, pictures, PixiJS filters/sprites, and DOM/CSS layers) → apply_demosaic_live (supports set-switch and layer hiding; never modifies image files on disk; use revert:true to restore).\n"
        "- Speed: call set_game_speed.\n")
        .arg(adapter, hint);
}

QJsonObject WebCdpGameBridge::normalizedAgentCapabilities(const QJsonObject &rawOverride) const
{
    return normalizeScriptBridgeCapabilities(
        QStringLiteral("web-cdp"), rawOverride.isEmpty() ? m_capabilities.raw : rawOverride);
}

bool WebCdpGameBridge::allowsUnobservedMosaicAction(const QJsonObject &action) const
{
    const QString mode = action.value(QStringLiteral("mode")).toString().trimmed().toLower();
    return (mode == QLatin1String("set-switch") && action.value(QStringLiteral("switchId")).toInt(0) > 0)
        || (mode == QLatin1String("hide-picture") && action.value(QStringLiteral("pictureId")).toInt(0) > 0);
}

bool WebCdpGameBridge::supportsCheatAction(const QString &actionType, const QJsonObject &requestCaps) const
{
    const QString t = actionType.trimmed().toLower();
    if (t == QLatin1String("batch-write") || t == QLatin1String("freeze")
        || t == QLatin1String("unfreeze") || t == QLatin1String("clear-all")) {
        return true;
    }
    const QString adapter = requestCaps.value(QStringLiteral("adapter")).toString(
        m_capabilities.raw.value(QStringLiteral("adapter")).toString());
    return t == QLatin1String("noclip") && adapter == QLatin1String("rpgmaker");
}

} // namespace agt::bridges::detail
