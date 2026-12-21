#include "detail/UnityAgentControllerInternal.h"

using namespace unity_agent_detail;

QString UnityAgentController::confirmationKey(const QString &tool, QJsonObject args) const
{
    return agt::agent::ConfirmationGateMiddleware::confirmationKey(tool, std::move(args));
}

bool UnityAgentController::isRepliedAuthorized(const QString &tool, const QJsonObject &args) const
{
    return agt::agent::ConfirmationGateMiddleware::isRepliedAuthorized(tool, args, m_mwState);
}

void UnityAgentController::clearRepliedKey()
{
    m_mwState.clearRepliedKey();
}

void UnityAgentController::requestConfirmation(const QJsonObject &summary)
{
    const auto tool = summary.value("tool").toString();
    m_pendingConfirmation = summary;
    clearRepliedKey();
    m_mwState.pendingKey = confirmationKey(tool, tool == "write_member" ? m_writeArguments : m_arguments);
    m_stage = "confirm";
    m_mwState.roundReset = 2;
    setState("awaiting-confirmation");
    emitConfirmationSummary(summary);
}

void UnityAgentController::confirm()
{
    if (m_state != "awaiting-confirmation" && m_state != "awaiting-checkin") return;
    if (!sameSession()) { fail("session-changed"); return; }
    if (m_state == "awaiting-checkin") {
        m_mwState.resetProgressCounters(/*reenableNote=*/true);
        m_networkRetries = 0;
        setState("planning"); askModel(); return;
    }
    const auto tool = m_pendingConfirmation.value("tool").toString();
    m_pendingConfirmation = {};
    m_mwState.pendingKey.clear();
    const auto *spec = agt::agent::ToolRegistry::instance().find(tool);
    if (spec && spec->confirmHandler) {
        const auto callId = m_call.value("id").toString();
        const auto rawArgs = m_call.value("function").toObject().value("arguments").toString();
        auto ctx = makeToolContext(tool, callId, rawArgs);
        spec->confirmHandler(ctx);
        return;
    }
    if (spec && !spec->bridgeRoute.isEmpty()) {
        QJsonObject mappedArgs = m_arguments;
        if (spec->argMapper) {
            QString validationError;
            QJsonObject validationExtra;
            mappedArgs = spec->argMapper(m_arguments, &validationError, &validationExtra);
            if (!validationError.isEmpty()) {
                toolError(validationError, QStringLiteral("not-executed"), validationExtra);
                return;
            }
        }
        const QString stage = spec->bridgeStage.isEmpty() ? QStringLiteral("command") : spec->bridgeStage;
        sendBridge(spec->bridgeRoute, mappedArgs, stage);
    }
}

void UnityAgentController::saveDemosaicModules()
{
    if (const auto *hooks = activeAgentHooks()) {
        auto hctx = makeHooksContext();
        if (hooks->saveDemosaicModules(hctx)) return;
    }
    toolError(QStringLiteral("demosaic-modules-unsupported"));
}

void UnityAgentController::applyDemosaicConfig()
{
    if (const auto *hooks = activeAgentHooks()) {
        auto hctx = makeHooksContext();
        if (hooks->applyDemosaicConfig(hctx)) return;
    }
    toolError(QStringLiteral("demosaic-config-unsupported"));
}

void UnityAgentController::completeDemosaicConfig(const QJsonObject &live, const QString &status, const QString &detail)
{
    if (const auto *hooks = activeAgentHooks()) {
        auto hctx = makeHooksContext();
        if (hooks->completeDemosaicConfig(hctx, live, status, detail)) return;
    }
    completeTool(m_demosaic);
}

void UnityAgentController::applyAppTool(const QString &tool)
{
    const auto generation = m_generation;
    const auto callId = m_call.value("id");
    auto settled = std::make_shared<bool>(false);
    auto finish = [self = QPointer<UnityAgentController>(this), tool, generation, callId, settled](const QJsonObject &result) {
        if (*settled) return;
        *settled = true;
        if (!self || generation != self->m_generation || callId != self->m_call.value("id") || !self->active()) return;
        if (!self->sameSession()) {
            self->fail(QStringLiteral("session-changed"));
            return;
        }
        if (result.contains("error") || (result.contains("ok") && !result.value("ok").toBool())) {
            self->toolError(result.value("error").toString(QStringLiteral("app-tool-failed")), "not-executed", result);
        } else {
            self->m_mwState.roundReset = qMax(self->m_mwState.roundReset, 1);
            if (tool == QLatin1String("set_game_speed")) {
                self->m_evidence[QStringLiteral("result")] = result;
                self->m_evidence[QStringLiteral("state")] = result.value(QStringLiteral("state")).toString(QStringLiteral("verified"));
                emit self->evidenceChanged(self->m_evidence);
                const double mult = result.value(QStringLiteral("multiplier")).toDouble(0.0);
                if (mult > 0.0 && std::isfinite(mult)) emit self->gameSpeedSynced(mult);
            }
            self->completeTool(result);
        }
    };

    m_appHostBackend.applyAsyncOrSync(tool, m_arguments, std::move(finish));
}

void UnityAgentController::rejectConfirmation()
{
    if (m_state == "awaiting-checkin") { cancel(); return; }
    if (m_state != "awaiting-confirmation" && m_state != "awaiting-key-input") return;
    const bool keyInput = m_state == "awaiting-key-input";
    m_pendingConfirmation = {}; m_mwState.pendingKey.clear(); clearRepliedKey();
    completeTool(keyInput ? QJsonObject{{"state", "cancelled"}}
                          : QJsonObject{{"confirmed", false}, {"cancelledByUser", true}, {"executed", false}, {"state", "cancelled"}});
}

void UnityAgentController::submitKeyInput(const QString &key)
{
    if (m_state != "awaiting-key-input") return;
    const auto target = m_pendingConfirmation.value("target");
    m_pendingConfirmation = {};
    if (key.trimmed().isEmpty()) { completeTool({{"state", "cancelled"}}); return; }
    const auto stored = m_host.apply ? m_host.apply(QStringLiteral("store_key"), {{"target", target}, {"key", key}}) : QJsonObject{{"error", "app-host-unavailable"}};
    if (stored.contains("error")) {
        LogManager::instance().addLog(QStringLiteral("[Agent] store_key: ") + stored.value("error").toString().toHtmlEscaped());
        completeTool({{"state", "failed"}});
        return;
    }
    QJsonObject result{{"state", "saved"}};
    for (const char *field : {"onDisk", "persisted"}) if (stored.contains(field)) result[field] = stored.value(field);
    completeTool(result);
}

void UnityAgentController::replyToConfirmation(const QString &text)
{
    emitWorkEvent(QJsonObject{{"phase", "end"}, {"tool", m_pendingConfirmation.value("tool").toString()}, {"state", "awaiting-user"}, {"error", QString()}});
    emit userMessage(text);
    if (agt::agent::ConfirmationGateMiddleware::isExplicitRejectionReply(text)) {
        clearRepliedKey();
    } else {
        m_mwState.repliedKey = m_mwState.pendingKey;
        m_mwState.repliedTurnSeq = m_mwState.modelTurnSeq;
    }
    const auto pending = m_pendingConfirmation;
    m_pendingConfirmation = {}; m_mwState.pendingKey.clear();
    completeTool({{"confirmed", false}, {"awaitingUserDecision", true}, {"userReply", text}, {"pending", pending}, {"executed", false}, {"state", "awaiting-user"}});
}

QJsonObject UnityAgentController::readArgs() const
{
    QJsonObject args{{"objectId", m_writeArguments["objectId"]}};
    if (m_writeArguments.value("path").isArray() && !m_writeArguments.value("path").toArray().isEmpty()) args["path"] = m_writeArguments.value("path");
    else args["member"] = m_writeArguments.value("member");
    return args;
}

void UnityAgentController::handleBridge(const QString &id, const QString &path, const QJsonObject &envelope)
{
    if (id != m_bridgeId || !active()) return;
    if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
    m_bridgeId.clear();
    const auto result = envelope["result"].toObject(); const auto state = envelope["state"].toString();
    const auto isFailureState = [](const QString &s) {
        return s == QLatin1String("not-executed")
            || s == QLatin1String("faulted")
            || s == QLatin1String("error")
            || s == QLatin1String("failed")
            || s == QLatin1String("cancelled");
    };
    rememberReferences(result);
    const auto *hooks = activeAgentHooks();
    if ((m_stage == QLatin1String("demosaic-get") || m_stage == QLatin1String("demosaic-set")) && hooks) {
        auto hctx = makeHooksContext();
        if (hooks->onBridgeResult(hctx, path, m_stage, state, envelope, result)) return;
    }
    if (m_stage == "mosaic-apply" || m_stage == "cheats-apply") {
        if (m_stage == "cheats-apply" && result.value("activeCheats").toObject().value("hooks").isArray())
            m_hooks = result.value("activeCheats").toObject().value("hooks").toArray();
        if (state == "executed-unverified") {
            m_hasUncertainWrite = true;
            m_mwState.roundReset = qMax(m_mwState.roundReset, 1);
            m_evidence["result"] = result;
            m_evidence["state"] = QStringLiteral("executed-unverified");
            emit evidenceChanged(m_evidence);
            completeTool(result);
            return;
        }
        if (isFailureState(state) || (!errorIn(envelope).isEmpty() && state != "unknown")) {
            QString err = errorIn(envelope);
            if (err.isEmpty() || err == state) {
                for (const auto &item : result.value("results").toArray()) {
                    const auto rowErr = item.toObject().value("error").toString();
                    if (!rowErr.isEmpty()) { err = rowErr; break; }
                }
            }
            if (err.isEmpty()) err = (state.isEmpty() || state == QLatin1String("not-executed")) ? QStringLiteral("all-actions-failed") : state;
            QJsonObject extra;
            for (const char *field : {"results", "applied", "verified", "failed", "undoStackDepth", "activeCheats", "exceptionType", "route"})
                if (result.contains(field)) extra[field] = result.value(field);
            toolError(err, state.isEmpty() ? QStringLiteral("not-executed") : state, extra);
            return;
        }
        if (state != "unknown") {
            const QString batchState = result.value("state").toString(state);
            bool hasUnverifiedRow = (batchState == QLatin1String("executed-unverified")
                                     || batchState == QLatin1String("unknown"));
            if (!hasUnverifiedRow) {
                for (const auto &item : result.value("results").toArray()) {
                    const QString rs = item.toObject().value("state").toString();
                    if (rs == QLatin1String("executed-unverified") || rs == QLatin1String("unknown")) {
                        hasUnverifiedRow = true;
                        break;
                    }
                }
            }
            if (!hasUnverifiedRow && batchState == QLatin1String("partial")
                && result.contains(QStringLiteral("applied")) && result.contains(QStringLiteral("verified"))
                && result.value(QStringLiteral("applied")).toInt() > result.value(QStringLiteral("verified")).toInt()) {
                hasUnverifiedRow = true;
            }
            if (hasUnverifiedRow) m_hasUncertainWrite = true;
            m_mwState.roundReset = qMax(m_mwState.roundReset, 1);
            m_evidence["result"] = result;
            m_evidence["state"] = batchState;
            emit evidenceChanged(m_evidence);
            completeTool(result);
            return;
        }
    }
    if (state == "unknown" || state == "executed-unverified") {
        m_evidence["state"] = "unknown"; emit evidenceChanged(m_evidence);
        if (m_stage == "write" && hooks && hooks->supportsRequestStatusReconcile()) {
            m_uncertainRequest = id;
            sendBridge("/requests/status", {{"requestId", id}}, "status");
            return;
        }
        m_hasUncertainWrite = true;
        if (m_stage == "command" && state == "executed-unverified" && !errorIn(envelope).isEmpty()) {
            QStringList lines;
            for (const auto &line : result.value("output").toArray()) lines << line.toString();
            m_evidence["result"] = result;
            toolError(errorIn(envelope), "unknown", {
                {"state", state}, {"executed", "unknown"}, {"retryable", false},
                {"output", agt::agent::BoundedOutputMiddleware::boundedForModel(lines, QStringLiteral("游戏命令"))},
                {"hint", QStringLiteral("The command threw an exception and may have partly taken effect. Read the current state first (e.g. with read_member), then decide whether to resend; do not retry directly.")}
            });
            return;
        }
        fail(errorIn(envelope).isEmpty() ? state : errorIn(envelope), "unknown"); return;
    }
    if (!errorIn(envelope).isEmpty() || isFailureState(state)) {
        const QString rawErr = errorIn(envelope);
        const QString err = rawErr.isEmpty() ? (state.isEmpty() ? QStringLiteral("bridge-fault") : state) : rawErr;
        QJsonObject extra;
        for (const char *field : {"exceptionType", "route"})
            if (result.contains(field)) extra[field] = result.value(field);
        toolError(err, state.isEmpty() ? QStringLiteral("faulted") : state, extra);
        return;
    }
    if (hooks && m_stage != QLatin1String("tool") && m_stage != QLatin1String("prewrite")
        && m_stage != QLatin1String("write") && m_stage != QLatin1String("status")
        && m_stage != QLatin1String("reconcile") && m_stage != QLatin1String("verify")
        && m_stage != QLatin1String("command") && m_stage != QLatin1String("invoke")) {
        auto hctx = makeHooksContext();
        if (hooks->onBridgeResult(hctx, path, m_stage, state, envelope, result)) return;
    }
    if (m_stage == QLatin1String("progression-inspect") || m_stage == QLatin1String("code-inspect")
        || m_stage == QLatin1String("mosaic-inspect") || m_stage == QLatin1String("world-inspect")) {
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        completeTool(result);
        return;
    }
    if (m_stage == "prewrite") {
        m_evidence = {{"sessionId", m_session.sessionId}, {"objectId", m_writeArguments["objectId"]},
            {"path", m_writeArguments.contains("path") ? m_writeArguments["path"] : QJsonValue(m_writeArguments["member"])},
            {"before", result}, {"requested", m_writeArguments["value"]}, {"operation", m_writeArguments["operation"]}};
        m_writeArguments["snapshotId"] = result["snapshotId"];
        if (isRepliedAuthorized(QStringLiteral("write_member"), m_writeArguments)) { clearRepliedKey(); sendBridge("/objects/write", m_writeArguments, "write"); return; }
        const auto pathVal = m_writeArguments.value("path");
        requestConfirmation({{"tool", "write_member"}, {"operation", m_writeArguments["operation"]},
            {"targetType", shortTypeName(m_inspections.value(m_writeArguments["objectId"].toString()).value("type").toString())},
            {"member", pathVal.isArray() && !pathVal.toArray().isEmpty() ? pathVal : m_writeArguments["member"]},
            {"before", result}, {"value", m_writeArguments["value"]}});
        return;
    }
    if (m_stage == "write") {
        m_evidence["target"] = result["target"];
        m_evidence["bridgeAfter"] = result["after"];
        if (state != "verified") { fail("write-not-verified", "unknown"); return; }
        sendBridge("/objects/read", readArgs(), "verify"); return;
    }
    if (m_stage == "status") {
        if (result["executing"].toBool()) {
            setState("verifying");
            QTimer::singleShot(250, this, [this, generation = m_generation] {
                if (generation != m_generation || !active()) return;
                if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
                sendBridge("/requests/status", {{"requestId", m_uncertainRequest}}, "status");
            });
            return;
        }
        const auto outcome = result["outcome"].toObject();
        if (hooks && hooks->supportsRequestStatusReconcile() && m_turnBackend && !m_uncertainRequest.isEmpty()) {
            m_turnBackend->acknowledgeRequest(m_uncertainRequest);
            m_uncertainRequest.clear();
        }
        if (outcome["state"] == "verified") {
            m_evidence["target"] = outcome["result"].toObject()["target"];
            sendBridge("/objects/read", readArgs(), "verify");
        } else sendBridge("/objects/read", readArgs(), "reconcile");
        return;
    }
    if (m_stage == "reconcile") {
        m_evidence["after"] = result;
        fail("write-result-unknown; actual-value-read-without-replay", "unknown");
        return;
    }
    if (m_stage == "verify") {
        m_evidence["after"] = result;
        const auto target = m_evidence["target"].toObject();
        const bool verified = sameTypedUnityValue(target, result);
        m_evidence["state"] = verified ? "verified" : "executed-unverified";
        emit evidenceChanged(m_evidence);
        if (!verified) { fail("read-back-mismatch", "unknown"); return; }
        m_mwState.roundReset = qMax(m_mwState.roundReset, 1);
        completeTool(m_evidence); return;
    }
    if (path == "/capabilities") { m_capabilities = m_requestCaps = result; m_capabilitiesFetched = true; if (!m_evidence.contains("target")) m_evidence["state"] = "read"; }
    if (path == "/objects/find") {
        const auto candidates = result["candidates"].toArray();
        for (const auto &item : candidates) m_observedObjects.insert(item.toObject()["objectId"].toString());
        if (candidates.isEmpty()) {
            m_findResult = result; auto empty = findPage(0);
            empty["reason"] = QStringLiteral("No candidates found. Use the actual type name or leave both empty to browse the scene; do not guess and write.");
            completeTool(empty); return;
        }
        m_findKey = pagedKey(m_call.value("function").toObject().value("name").toString(), m_arguments);
        m_findResult = result;
        completeTool(findPage(m_findOffset)); return;
    }
    if (path == "/objects/read" && m_stage == "tool") {
        if (m_evidence.value("state") == "verified") m_evidence["latestRead"] = result;
        else { m_evidence["value"] = result; m_evidence["state"] = "read"; }
        emit evidenceChanged(m_evidence);
    }
    if (path == "/playdata") {
        if (m_evidence.value("state") == "verified") m_evidence["latestRead"] = result;
        else { m_evidence["snapshot"] = result; m_evidence["state"] = "read"; }
        emit evidenceChanged(m_evidence);
    }
    if (m_stage == "command" || m_stage == "invoke") {
        m_mwState.roundReset = qMax(m_mwState.roundReset, 1);
        const QString cmdState = result.value("state").toString(state);
        if (cmdState == QLatin1String("executed-unverified") || cmdState == QLatin1String("unknown")) {
            m_hasUncertainWrite = true;
        }
        m_evidence["result"] = result;
        m_evidence["state"] = cmdState;
        emit evidenceChanged(m_evidence);
        if (path == QLatin1String("/time/scale")) {
            const double mult = result.value(QStringLiteral("multiplier")).toDouble(result.value(QStringLiteral("scale")).toDouble(0.0));
            if (mult > 0.0 && std::isfinite(mult)) emit gameSpeedSynced(mult);
        }
    }
    if (path == QLatin1String("/database/summary")) {
        for (const char *arrKey : {"hints", "demosaicHints", "demosaicPreview"}) {
            for (const QJsonValue &hv : result.value(QLatin1String(arrKey)).toArray()) {
                const QString target = hv.toObject().value(QStringLiteral("target")).toString().trimmed();
                if (!target.isEmpty()) m_observedObjects.insert(target);
            }
        }
        if (!m_evidence.contains(QStringLiteral("target"))) m_evidence[QStringLiteral("state")] = QStringLiteral("read");
    }
    if (path == "/objects/inspect") {
        auto full = result;
        full["_full"] = true;
        m_inspections[m_arguments.value("objectId").toString()] = full;
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
    }
    if (path == "/stats/find") {
        for (const auto &item : result.value("candidates").toArray()) {
            const auto cand = item.toObject();
            const auto objId = cand.value("objectId").toString();
            const auto candPath = cand.value("path").toArray();
            if (objId.isEmpty() || candPath.isEmpty() || !cand.value("writable").toBool()) continue;
            auto insp = m_inspections.value(objId);
            if (insp.value("_full").toBool()) continue;
            if (!insp.contains("type") && !cand.value("type").toString().isEmpty())
                insp["type"] = cand.value("type").toString();
            const auto first = candPath.first();
            if (first.isString()) {
                const auto memberName = first.toString();
                const bool singleStep = candPath.size() == 1;
                auto members = insp.value("members").toArray();
                bool updated = false;
                for (int i = 0; i < members.size(); ++i) {
                    auto m = members[i].toObject();
                    if (m.value("name").toString() == memberName) {
                        if (singleStep) m["writable"] = true;
                        members[i] = m;
                        updated = true;
                        break;
                    }
                }
                if (!updated)
                    members.append(QJsonObject{{"name", memberName}, {"readable", true}, {"writable", singleStep}});
                insp["members"] = members;
            } else if (first.isObject()) {
                const auto step = first.toObject();
                auto items = insp.value("items").toArray();
                bool exists = false;
                for (const auto &e : items) {
                    const auto eo = e.toObject();
                    if ((step.contains("index") && eo.contains("index") && step["index"] == eo["index"])
                        || (step.contains("key") && eo.contains("key") && step["key"] == eo["key"])) {
                        exists = true;
                        break;
                    }
                }
                if (!exists) items.append(step);
                insp["items"] = items;
            }
            m_inspections[objId] = insp;
        }
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        if (hooks) {
            auto hctx = makeHooksContext();
            if (hooks->onBridgeResult(hctx, path, m_stage, state, envelope, result)) return;
        }
    }
    if (path == "/cmd" && result.value("output").isArray()) {
        QStringList lines;
        for (const auto &line : result.value("output").toArray()) lines << line.toString();
        auto bounded = result;
        bounded["output"] = agt::agent::BoundedOutputMiddleware::boundedForModel(lines, QStringLiteral("游戏命令"));
        completeTool(bounded); return;
    }
    completeTool(result);
}
