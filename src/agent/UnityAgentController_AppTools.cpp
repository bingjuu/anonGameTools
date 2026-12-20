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
    const QString route = agt::agent::ToolRegistry::instance().routeFor(tool);
    if (!route.isEmpty()) sendBridge(route, m_arguments, QStringLiteral("command"));
}

void UnityAgentController::saveDemosaicModules()
{
    QStringList modules;
    for (const auto &item : m_arguments.value("modules").toArray()) modules << item.toString();
    ConfigManager::saveDemosaicModulesForGame(m_gameDir, modules);
    emit demosaicModulesChanged(m_gameDir);
    completeTool({{"confirmed", true}, {"executed", true}, {"state", "completed"}, {"modules", m_arguments.value("modules")}, {"dropped", m_arguments.value("dropped")}, {"takesEffect", "next-launch"}});
}

void UnityAgentController::applyDemosaicConfig()
{
    QList<std::pair<QString, QString>> changes;
    for (const auto &row : m_demosaic.value("changes").toArray()) changes.append({row.toObject().value("key").toString(), row.toObject().value("new").toString()});
    QString err;
    if (!deployment::writeDemosaicConfig(m_gameDir, QDir::fromNativeSeparators(m_demosaic.value("cfg").toString()), changes, &err)) {
        toolError("demosaic-config-write-failed", "not-executed", {{"hint", err}});
        return;
    }
    if (!m_session.sessionId.isEmpty()) sendBridge("/demosaic/config", {{"guids", QJsonArray{m_demosaic.value("guid")}}, {"reload", true}}, "demosaic-set");
    else completeDemosaicConfig({}, "not-loaded");
}

void UnityAgentController::completeDemosaicConfig(const QJsonObject &live, const QString &status, const QString &detail)
{
    const auto same = [](const QString &a, const QString &b) {
        bool okA = false, okB = false;
        const double x = a.toDouble(&okA), y = b.toDouble(&okB);
        return a.compare(b, Qt::CaseInsensitive) == 0 || (okA && okB && qFuzzyCompare(x + 1, y + 1));
    };
    QJsonArray rows;
    for (const auto &item : m_demosaic.value("changes").toArray()) {
        auto row = item.toObject();
        const auto key = row.value("key").toString();
        if (status == "not-loaded") row["outcome"] = "next-launch";
        else if (status != "read-back") row["outcome"] = status;
        else if (!live.contains(key)) { row["outcome"] = "rejected"; row["reason"] = QStringLiteral("the running plugin has no such setting"); }
        else if (!same(live.value(key).toString(), row.value("new").toString())) { row["outcome"] = "rejected"; row["kept"] = live.value(key); }
        else row["outcome"] = row.value("restart").toBool() ? "next-launch" : "applied-live";
        rows.append(row);
    }
    QJsonObject result{{"executed", true}, {"state", "completed"}, {"module", m_demosaic.value("module")}, {"changes", rows},
                       {"restorePoint", QStringLiteral("recorded as \"Demosaic settings\"; the user can restore to before it with Restore in the launch tab")},
                       {"note", QStringLiteral("Objects a demosaic plugin already hid stay hidden until the scene reloads or the game restarts.")}};
    if (!m_demosaic.value("ignored").toArray().isEmpty()) result["ignored"] = m_demosaic.value("ignored");
    if (status == "reload-failed") result["reloadError"] = detail;
    if (status == "unknown") result["hint"] = QStringLiteral("The cfg file was written, but the game did not confirm the reload (%1). Check what the running plugin uses with get_demosaic_config.").arg(detail);
    const bool il2cpp = m_appState.value("game").toObject().value("runtime") == "il2cpp";
    const bool demosaicOn = m_appState.value("deploy").toObject().value("options").toObject().value("demosaic").toBool(true);
    if (!demosaicOn || !ConfigManager::loadDemosaicModulesForGame(m_gameDir, deployment::defaultDemosaicModules(m_gameDir, il2cpp)).contains(m_demosaic.value("module").toString()))
        result["warning"] = QStringLiteral("This module is not selected for the next launch, so anonGameTools' fresh install will remove it and this config then. Select it with set_demosaic_modules (and keep the demosaic switch on) to keep the change.");
    completeTool(result);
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
    if (m_stage == "demosaic-get" || m_stage == "demosaic-set") {
        const bool failed = !errorIn(envelope).isEmpty() || isFailureState(state) || state == "unknown" || state == "executed-unverified";
        const auto configs = failed ? QJsonObject{} : result.value("configs").toObject();
        if (m_stage == "demosaic-set") {
            const auto guid = m_demosaic.value("guid").toString();
            const auto reloadError = result.value("reloadErrors").toObject().value(guid).toString();
            if (state == "unknown" || state == "executed-unverified") completeDemosaicConfig({}, "unknown", errorIn(envelope).isEmpty() ? state : errorIn(envelope));
            else if (!reloadError.isEmpty()) completeDemosaicConfig({}, "reload-failed", reloadError);
            else if (isFailureState(state) || !errorIn(envelope).isEmpty()) {
                const auto err = errorIn(envelope);
                completeDemosaicConfig({}, "reload-failed", err.isEmpty() ? state : err);
            }
            else completeDemosaicConfig(configs.value(guid).toObject(), configs.contains(guid) ? "read-back" : "not-loaded");
            return;
        }
        QJsonArray modules;
        for (const auto &item : m_demosaic.value("modules").toArray()) {
            auto module = item.toObject();
            const auto live = configs.value(module.value("guid").toString()).toObject();
            if (!failed) module["loaded"] = configs.contains(module.value("guid").toString());
            QJsonArray entries;
            for (const auto &value : module.value("entries").toArray()) {
                auto entry = value.toObject();
                const auto key = entry.value("key").toString();
                if (live.contains(key) && live.value(key) != entry.value("value")) entry["live"] = live.value(key);
                entries.append(entry);
            }
            module["entries"] = entries;
            modules.append(module);
        }
        m_demosaic["modules"] = modules;
        completeTool(m_demosaic);
        return;
    }
    if (m_stage == "mosaic-apply" || m_stage == "cheats-apply") {
        if (m_stage == "cheats-apply" && result.value("activeCheats").toObject().value("hooks").isArray())
            m_hooks = result.value("activeCheats").toObject().value("hooks").toArray();
        if (state == "executed-unverified") {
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
            m_mwState.roundReset = qMax(m_mwState.roundReset, 1);
            m_evidence["result"] = result;
            m_evidence["state"] = result.value("state").toString(state);
            emit evidenceChanged(m_evidence);
            completeTool(result);
            return;
        }
    }
    if (state == "unknown" || state == "executed-unverified") {
        m_evidence["state"] = "unknown"; emit evidenceChanged(m_evidence);
        if (m_stage == "write" && turnBackendKind() == agt::agent::GameBackendKind::Unity) {
            m_uncertainRequest = id;
            sendBridge("/requests/status", {{"requestId", id}}, "status");
            return;
        }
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
    if (m_stage == "mosaic-inspect") {
        const auto cacheMember = [this](const QString &objId, const QString &type, const QString &memberName, bool writable) {
            if (objId.isEmpty() || memberName.isEmpty()) return;
            m_observedObjects.insert(objId);
            auto insp = m_inspections.value(objId);
            if (!insp.contains("type") && !type.isEmpty()) insp["type"] = type;
            auto members = insp.value("members").toArray();
            bool exists = false;
            for (const auto &m : members) if (m.toObject().value("name").toString() == memberName) { exists = true; break; }
            if (!exists) members.append(QJsonObject{{"name", memberName}, {"readable", true}, {"writable", writable}});
            insp["members"] = members;
            m_inspections[objId] = insp;
        };
        for (const auto &item : result.value("renderers").toArray()) {
            const auto obj = item.toObject();
            cacheMember(obj.value("objectId").toString(), obj.value("type").toString(), QStringLiteral("enabled"), true);
            const auto goId = obj.value("gameObjectId").toString();
            if (!goId.isEmpty()) cacheMember(goId, QStringLiteral("UnityEngine.GameObject"), QStringLiteral("activeSelf"), false);
        }
        for (const auto &item : result.value("cameraEffects").toArray()) {
            const auto obj = item.toObject();
            cacheMember(obj.value("objectId").toString(), obj.value("type").toString(), QStringLiteral("enabled"), true);
            const auto goId = obj.value("gameObjectId").toString();
            if (!goId.isEmpty()) m_observedObjects.insert(goId);
        }
        for (const auto &item : result.value("switches").toArray()) {
            const auto obj = item.toObject();
            cacheMember(obj.value("objectId").toString(), obj.value("type").toString(),
                        obj.value("member").toString(), obj.value("writable").toBool(true));
            const auto goId = obj.value("gameObjectId").toString();
            if (!goId.isEmpty()) m_observedObjects.insert(goId);
        }
        auto merged = result;
        const auto liveConfigs = result.value("configs").toObject();
        if (!m_gameDir.isEmpty()) {
            QJsonArray modules;
            for (const auto &item : m_demosaic.value("modules").toArray()) {
                auto module = item.toObject();
                const auto guid = module.value("guid").toString();
                if (result.contains("configs")) {
                    module["loaded"] = liveConfigs.contains(guid);
                    const auto live = liveConfigs.value(guid).toObject();
                    QJsonArray entries;
                    for (const auto &v : module.value("entries").toArray()) {
                        auto entry = v.toObject();
                        const auto key = entry.value("key").toString();
                        if (live.contains(key) && live.value(key) != entry.value("value")) entry["live"] = live.value(key);
                        entries.append(entry);
                    }
                    module["entries"] = entries;
                }
                modules.append(module);
            }
            merged["modules"] = modules;
            merged["log"] = QJsonArray::fromStringList(boundToolOutput(deployment::demosaicLogLines(m_gameDir)));
        }
        merged.remove("configs");
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        completeTool(merged);
        return;
    }
    if (m_stage == "world-inspect") {
        if (result.value("activeCheats").toObject().value("hooks").isArray())
            m_hooks = result.value("activeCheats").toObject().value("hooks").toArray();
        for (const auto &item : result.value("combatMethods").toArray()) {
            const auto m = item.toObject();
            const auto objId = m.value("objectId").toString();
            const auto methodId = m.value("methodId").toString();
            if (objId.isEmpty() || methodId.isEmpty()) continue;
            m_observedObjects.insert(objId);
            auto insp = m_inspections.value(objId);
            if (!insp.contains("type") && !m.value("type").toString().isEmpty()) insp["type"] = m.value("type").toString();
            auto methods = insp.value("methods").toArray();
            bool exists = false;
            for (const auto &existing : methods)
                if (existing.toObject().value("methodId").toString() == methodId) { exists = true; break; }
            if (!exists) {
                methods.append(QJsonObject{
                    {"methodId", methodId}, {"name", m.value("name")}, {"declaringType", m.value("declaringType")},
                    {"parameters", m.value("parameters")}, {"static", m.value("static")}, {"supported", true}
                });
            }
            insp["methods"] = methods;
            m_inspections[objId] = insp;
        }
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        completeTool(result);
        return;
    }
    if (m_stage == "progression-inspect") {
        if (turnBackendKind() != agt::agent::GameBackendKind::Unity) {
            if (!m_evidence.contains("target")) m_evidence["state"] = "read";
            completeTool(result);
            return;
        }
        const auto query = m_arguments.value("query").toString().trimmed();
        const int explicitLimit = m_arguments.value("limit").toInt();
        const int limit = explicitLimit > 0 ? explicitLimit : 25;
        const int prefLimit = explicitLimit > 0 ? explicitLimit : 50;
        const bool includePrefs = !m_arguments.contains("includePlayerPrefs") || m_arguments.value("includePlayerPrefs").toBool(true);
        const bool includeFiles = !m_arguments.contains("includeSaveFiles") || m_arguments.value("includeSaveFiles").toBool(true);
        const QString gameDir = m_gameDir;
        const QString prefsRoot = m_playerPrefsRootOverride;
        runAsyncTool(
            [merged = result, gameDir, query, limit, prefLimit, includePrefs, includeFiles, prefsRoot]() mutable -> QJsonObject {
                const auto appInfo = hostinspect::readUnityAppInfo(gameDir);
                merged["appInfo"] = QJsonObject{{"company", appInfo.company}, {"product", appInfo.product}, {"valid", appInfo.valid()}};
                if (includePrefs) merged["playerPrefs"] = hostinspect::readPlayerPrefs(appInfo.company, appInfo.product, query, prefLimit, prefsRoot);
                if (includeFiles) merged["saveFiles"] = hostinspect::listReadableSaveFiles(gameDir, appInfo.company, appInfo.product, query, qMin(limit, 25));
                return merged;
            },
            [this](const QJsonObject &merged) {
                if (!m_evidence.contains("target")) m_evidence["state"] = "read";
                completeTool(merged);
            });
        return;
    }
    if (m_stage == "code-inspect") {
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        completeTool(result);
        return;
    }
    if (m_stage == "code-inspect-il2cpp-refs") {
        const auto q = m_arguments.value("query").toString().trimmed();
        const int limit = m_arguments.value("limit").toInt() > 0 ? m_arguments.value("limit").toInt() : 25;
        const int offset = qMax(0, m_arguments.value("offset").toInt());
        const QString gameDir = m_gameDir;
        const QJsonArray types = result.value("types").toArray();
        const int typesTotal = result.value("total").toInt();
        runAsyncTool(
            [gameDir, q, limit, offset, types, typesTotal]() -> QJsonObject {
                const auto meta = hostinspect::searchIl2CppMetadataStrings(gameDir, q, limit, offset);
                return QJsonObject{
                    {"mode", "find_refs"}, {"runtime", "il2cpp"}, {"query", q},
                    {"metadataStrings", meta}, {"types", types}, {"typesTotal", typesTotal}, {"offset", offset}
                };
            },
            [this](const QJsonObject &merged) {
                if (!m_evidence.contains("target")) m_evidence["state"] = "read";
                completeTool(merged);
            });
        return;
    }
    if (m_stage == "code-inspect-il2cpp-method") {
        QJsonObject merged{
            {"mode", "read_method"}, {"runtime", "il2cpp"}, {"ilAvailable", false},
            {"type", m_arguments.value("type").toString().trimmed()}, {"method", m_arguments.value("method").toString().trimmed()},
            {"types", result.value("types").toArray()}, {"typesTotal", result.value("total").toInt()},
            {"note", QStringLiteral("Native IL2CPP builds compile C# to native code and do not contain managed IL bodies. Showing matching type, member, and method metadata instead; use inspect_game_code with mode \"find_refs\" (global-metadata.dat string literals) or inspect_game_progression to trace conditions and state.")}
        };
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        completeTool(merged);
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
        if (turnBackendKind() == agt::agent::GameBackendKind::Unity && m_turnBackend && !m_uncertainRequest.isEmpty()) {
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
    if (path == "/objects/find" || path == "/values/search") {
        const auto candidates = result["candidates"].toArray();
        for (const auto &item : candidates) m_observedObjects.insert(item.toObject()["objectId"].toString());
        if (candidates.isEmpty()) {
            m_findResult = result; auto empty = findPage(0);
            empty["reason"] = path == "/values/search" ? QStringLiteral("No field equals this value. Search again with the exact value shown in the game, or find it by name with search_types.")
                                                       : QStringLiteral("No candidates found. Use the actual type name or leave both empty to browse the scene; do not guess and write.");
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
        m_evidence["result"] = result;
        m_evidence["state"] = result.value("state").toString(state);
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
    if (path.startsWith(QLatin1String("/hooks"))) m_hooks = result.value("hooks").toArray();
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
                auto entries = insp.value("entries").toArray();
                bool exists = false;
                for (const auto &e : entries) {
                    const auto eo = e.toObject();
                    if ((step.contains("index") && eo.contains("index") && step["index"] == eo["index"])
                        || (step.contains("key") && eo.contains("key") && step["key"] == eo["key"])) {
                        exists = true;
                        break;
                    }
                }
                if (!exists) entries.append(step);
                insp["entries"] = entries;
            }
            m_inspections[objId] = insp;
        }
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        if (m_arguments.value("includePlayerPrefs").toBool() && !m_gameDir.isEmpty()) {
            const QString gameDir = m_gameDir;
            const auto q = m_arguments.value("query").toString().trimmed();
            const int prefLimit = m_arguments.value("limit").toInt() > 0 ? m_arguments.value("limit").toInt() : 50;
            const QString prefsRoot = m_playerPrefsRootOverride;
            runAsyncTool(
                [merged = result, gameDir, q, prefLimit, prefsRoot]() mutable -> QJsonObject {
                    const auto appInfo = hostinspect::readUnityAppInfo(gameDir);
                    merged["appInfo"] = QJsonObject{{"company", appInfo.company}, {"product", appInfo.product}, {"valid", appInfo.valid()}};
                    merged["playerPrefs"] = hostinspect::readPlayerPrefs(appInfo.company, appInfo.product, q, prefLimit, prefsRoot);
                    return merged;
                },
                [this](const QJsonObject &merged) { completeTool(merged); });
            return;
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
