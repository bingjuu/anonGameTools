#include "detail/UnityAgentControllerInternal.h"

using namespace unity_agent_detail;

agt::agent::ToolContext UnityAgentController::makeToolContext(const QString &name, const QString &callId, const QString &rawArguments)
{
    agt::agent::ToolContext ctx;
    ctx.toolName = name;
    ctx.callId = callId;
    ctx.rawArguments = rawArguments;
    ctx.args = m_arguments;
    ctx.lang = m_lang;
    ctx.controller = this;
    ctx.backend = m_turnBackend.get();
    ctx.appState = &m_appState;
    ctx.complete = [this](const QJsonObject &res, bool isErr, const QJsonObject &img) { completeTool(res, isErr, img); };
    ctx.toolError = [this](const QString &err, const QString &exec, const QJsonObject &extra) { toolError(err, exec, extra); };
    ctx.fail = [this](const QString &reason, const QString &st) { fail(reason, st); };
    ctx.requestConfirm = [this](const QJsonObject &summary) { requestConfirmation(summary); };
    ctx.requestQuestion = [this](const QString &q) { emit questionRequired(q); };
    ctx.isActive = [this]() { return active(); };
    ctx.sameSession = [this]() { return sameSession(); };
    ctx.isRepliedAuthorized = [this](const QString &t, const QJsonObject &a) { return isRepliedAuthorized(t, a); };
    ctx.clearRepliedKey = [this]() { clearRepliedKey(); };
    ctx.sendBridge = [this](const QString &p, const QJsonObject &a, const QString &st) { sendBridge(p, a, st); };
    ctx.lookupInspection = [this](const QString &oid) { return m_inspections.value(oid); };
    return ctx;
}

void UnityAgentController::nextTool()
{
    if (!active()) return;
    if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
    if (m_callIndex >= m_calls.size()) {
        const auto decision = agt::agent::StallAndCheckInMiddleware::evaluateEndOfRound(m_mwState, m_messages);
        if (decision == agt::agent::StallDecision::CheckIn) {
            setState("awaiting-checkin");
            emitConfirmationSummary(QJsonObject{{"tool", "check-in"}, {"rounds", m_mwState.rounds}});
            return;
        }
        askModel();
        return;
    }

    m_call = m_calls[m_callIndex].toObject();
    const auto function = m_call["function"].toObject();
    const auto name = function["name"].toString();
    const auto callId = m_call["id"].toString();
    if (callId.isEmpty()) { fail("tool-call-id-missing"); return; }

    const agt::agent::ToolSpec *spec = agt::agent::ToolRegistry::instance().find(name);
    if (!spec || !spec->isAvailable(buildAvailabilityContext(m_requestCaps))) {
        toolError("tool-not-allowed");
        return;
    }

    const auto rawArguments = function["arguments"].toString().trimmed();
    if (!rawArguments.isEmpty()) {
        QJsonParseError argumentsParse;
        const auto parsed = QJsonDocument::fromJson(rawArguments.toUtf8(), &argumentsParse);
        if (argumentsParse.error != QJsonParseError::NoError || !parsed.isObject()) {
            toolError("invalid-tool-arguments");
            return;
        }
        m_arguments = parsed.object();
    } else {
        m_arguments = QJsonObject{};
    }

    dispatchToolCall(spec, name, callId, rawArguments);
}

void UnityAgentController::dispatchToolCall(const agt::agent::ToolSpec *spec, const QString &name,
                                            const QString &callId, const QString &rawArguments)
{
    agt::agent::ToolCallEnvelope env;
    env.spec = spec;
    env.toolName = name;
    env.callId = callId;
    env.rawArguments = rawArguments;
    env.args = m_arguments;
    env.backendKey = turnBackendKey();

    agt::agent::ToolContext ctx = makeToolContext(name, callId, rawArguments);

    agt::agent::SessionGuardMiddleware sessionGuard;
    const agt::agent::MiddlewareDecision guard = sessionGuard.beforeExecute(env, ctx, m_mwState);
    if (guard.action == agt::agent::MiddlewareAction::FailTurn) {
        fail(guard.reason.isEmpty() ? QStringLiteral("middleware-failed") : guard.reason,
             guard.state.isEmpty() ? QStringLiteral("failed") : guard.state);
        return;
    }
    if (guard.action == agt::agent::MiddlewareAction::Handled) {
        return;
    }

    if (spec->emitWorkEvents) {
        emitWorkEvent(QJsonObject{
            {"phase", "start"},
            {"tool", name},
            {"arguments", m_arguments.isEmpty() ? QJsonValue(rawArguments)
                                                : agt::agent::SecretMaskingMiddleware::maskSecrets(m_arguments, spec->secretArgKeys)}
        });
    }

    const agt::agent::MiddlewareDecision pre = m_middlewares.beforeExecute(env, ctx, m_mwState);
    if (pre.action == agt::agent::MiddlewareAction::FailTurn) {
        fail(pre.reason.isEmpty() ? QStringLiteral("middleware-failed") : pre.reason,
             pre.state.isEmpty() ? QStringLiteral("failed") : pre.state);
        return;
    }
    if (pre.action == agt::agent::MiddlewareAction::Handled) {
        return;
    }

    if (spec->handler) {
        spec->handler(ctx);
        return;
    }
    if (!spec->bridgeRoute.isEmpty()) {
        execDeclarativeBridgeTool(*spec, ctx);
        return;
    }
    toolError("tool-handler-missing");
}

void UnityAgentController::execDeclarativeBridgeTool(const agt::agent::ToolSpec &spec, agt::agent::ToolContext &ctx)
{
    QJsonObject mappedArgs = m_arguments;
    if (spec.argMapper) {
        QString validationError;
        QJsonObject validationExtra;
        mappedArgs = spec.argMapper(m_arguments, &validationError, &validationExtra);
        if (!validationError.isEmpty()) {
            toolError(validationError, QStringLiteral("not-executed"), validationExtra);
            return;
        }
    }
    if (spec.confirmPolicy == agt::agent::ConfirmPolicy::KeyInputCard) {
        toolError(QStringLiteral("key-input-card-requires-custom-handler"));
        return;
    }
    if (spec.confirmPolicy == agt::agent::ConfirmPolicy::ConfirmationCard) {
        if (!isRepliedAuthorized(spec.name, m_arguments)) {
            QJsonObject summary = spec.confirmSummaryFn
                ? spec.confirmSummaryFn(ctx)
                : QJsonObject{{QStringLiteral("tool"), spec.name},
                              {QStringLiteral("arguments"), agt::agent::SecretMaskingMiddleware::maskSecrets(mappedArgs, spec.secretArgKeys)}};
            summary[QStringLiteral("tool")] = spec.name;
            requestConfirmation(summary);
            return;
        }
        clearRepliedKey();
    }
    const QString stage = spec.bridgeStage.isEmpty() ? QStringLiteral("tool") : spec.bridgeStage;
    sendBridge(spec.bridgeRoute, mappedArgs, stage);
}

void UnityAgentController::execFindGameStat()
{
    const auto hasCap = [this](const char *key) {
        return m_requestCaps.value(QLatin1String(key)).toObject().value(QLatin1String("status"))
            == QLatin1String("available");
    };
    if (hasTurnBackend() && (hasCap("stats.find") || hasCap("values.search"))) {
        sendBridge(QStringLiteral("/stats/find"), m_arguments, QStringLiteral("tool"));
        return;
    }

    // Honest T1 -> T0 (memory-oop) fallback: ONLY when ALL 4 preconditions hold.
    if (m_hasUncertainWrite) {
        completeTool(QJsonObject{
            {QStringLiteral("fallbackAvailable"), false},
            {QStringLiteral("reason"), QStringLiteral("memory-oop-blocked-uncertain-write")},
            {QStringLiteral("candidates"), QJsonArray{}}
        });
        return;
    }
    const bool hasAntiCheat = m_activeEngineProfile.hasAntiCheat
        || m_appState.value(QStringLiteral("game")).toObject().value(QStringLiteral("hasAntiCheat")).toBool();
    if (hasAntiCheat) {
        completeTool(QJsonObject{
            {QStringLiteral("fallbackAvailable"), false},
            {QStringLiteral("reason"), QStringLiteral("memory-oop-blocked-anticheat")},
            {QStringLiteral("candidates"), QJsonArray{}}
        });
        return;
    }

    const QString curVal = m_arguments.value(QStringLiteral("currentValue")).toVariant().toString().trimmed();
    const QString compare = m_arguments.value(QStringLiteral("compare")).toString().trimmed().toLower();
    const QString prevId = m_arguments.value(QStringLiteral("previousSearchId")).toString().trimmed();
    const QString cursor = m_arguments.value(QStringLiteral("cursor")).toVariant().toString().trimmed();
    if (!cursor.isEmpty()) {
        completeTool(QJsonObject{
            {QStringLiteral("fallbackAvailable"), false},
            {QStringLiteral("reason"), QStringLiteral("memory-oop-cursor-unsupported-use-narrowing")},
            {QStringLiteral("hint"), QStringLiteral("Out-of-process memory scan does not support cursor pagination. Ask the user to change the value in-game and pass previousSearchId with currentValue or compare instead of cursor.")},
            {QStringLiteral("candidates"), QJsonArray{}}
        });
        return;
    }
    const bool hasValueOrUnknown = !curVal.isEmpty() || compare == QLatin1String("unknown") || !prevId.isEmpty();
    if (!hasValueOrUnknown) {
        completeTool(QJsonObject{
            {QStringLiteral("fallbackAvailable"), false},
            {QStringLiteral("reason"), QStringLiteral("memory-oop-requires-current-value-or-unknown-scan")},
            {QStringLiteral("candidates"), QJsonArray{}}
        });
        return;
    }

    if (!m_memoryEngine) {
        completeTool(QJsonObject{
            {QStringLiteral("fallbackAvailable"), false},
            {QStringLiteral("reason"), QStringLiteral("memory-oop-unavailable")},
            {QStringLiteral("candidates"), QJsonArray{}}
        });
        return;
    }
    const qint64 targetPid = m_activeEnginePid > 0 ? m_activeEnginePid : m_session.pid;
    if (targetPid > 0) {
        QString attachErr;
        if (!attachMemoryEngineForProfile(targetPid, &attachErr)) {
            completeTool(QJsonObject{
                {QStringLiteral("fallbackAvailable"), false},
                {QStringLiteral("reason"), QStringLiteral("memory-oop-no-valid-target-pid")},
                {QStringLiteral("candidates"), QJsonArray{}}
            });
            return;
        }
    } else if (!m_memoryEngine->isAttached()) {
        completeTool(QJsonObject{
            {QStringLiteral("fallbackAvailable"), false},
            {QStringLiteral("reason"), QStringLiteral("memory-oop-no-valid-target-pid")},
            {QStringLiteral("candidates"), QJsonArray{}}
        });
        return;
    }

    const bool isNarrow = !prevId.isEmpty();
    QJsonObject locateArgs;
    locateArgs[QStringLiteral("action")] = isNarrow ? QStringLiteral("narrow") : QStringLiteral("start");
    locateArgs[QStringLiteral("type")] = QStringLiteral("auto");
    const QString effectiveCompare = !compare.isEmpty()
        ? compare
        : (!curVal.isEmpty() ? QStringLiteral("exact") : QStringLiteral("changed"));
    locateArgs[QStringLiteral("compare")] = effectiveCompare;
    if (!curVal.isEmpty()) locateArgs[QStringLiteral("value")] = curVal;
    const int pageSize = qBound(1, m_arguments.value(QStringLiteral("pageSize")).toInt(
        m_arguments.value(QStringLiteral("limit")).toInt(24)), 256);
    locateArgs[QStringLiteral("limit")] = pageSize;

    MemoryCheatEngine *engine = m_memoryEngine.data();
    const QString searchId = isNarrow
        ? prevId
        : QStringLiteral("mem-oop-%1").arg(++m_memFallbackSearchSeq);
    runAsyncTool(
        [engine, locateArgs]() -> QJsonObject {
            return engine->locateValue(locateArgs);
        },
        [this, searchId, isNarrow, effectiveCompare, pageSize](const QJsonObject &raw) {
            if (!raw.value(QStringLiteral("ok")).toBool()) {
                toolError(raw.value(QStringLiteral("error")).toString(QStringLiteral("memory-oop-scan-failed")),
                          QStringLiteral("not-executed"), raw);
                return;
            }
            const qint64 totalHits = raw.value(QStringLiteral("totalHits")).toInteger(0);
            const QString rawNext = raw.value(QStringLiteral("next_action")).toString();
            QString mappedNext = QStringLiteral("ask_user_to_change");
            if (rawNext == QLatin1String("ready_to_apply")) {
                mappedNext = QStringLiteral("mem_apply_value_cheat");
            } else if (rawNext == QLatin1String("escalate_unknown_scan")) {
                mappedNext = QStringLiteral("escalate_unknown_scan");
            }

            QJsonArray cleanCandidates;
            for (const QJsonValue &v : raw.value(QStringLiteral("candidates")).toArray()) {
                const QJsonObject src = v.toObject();
                QJsonObject row;
                row[QStringLiteral("address")] = src.value(QStringLiteral("address"));
                if (src.contains(QStringLiteral("moduleOffset"))) row[QStringLiteral("moduleOffset")] = src.value(QStringLiteral("moduleOffset"));
                if (src.contains(QStringLiteral("type"))) row[QStringLiteral("type")] = src.value(QStringLiteral("type"));
                if (src.contains(QStringLiteral("value"))) row[QStringLiteral("value")] = src.value(QStringLiteral("value"));
                row[QStringLiteral("backend")] = QStringLiteral("memory-oop");
                row[QStringLiteral("idKind")] = QStringLiteral("mem-address");
                row[QStringLiteral("writable")] = true;
                cleanCandidates.append(row);
            }

            const bool requiresNarrowing = (mappedNext != QLatin1String("mem_apply_value_cheat"))
                || (effectiveCompare == QLatin1String("unknown") && !isNarrow)
                || (totalHits > pageSize);

            const bool truncated = totalHits > cleanCandidates.size();
            QJsonObject pageInfo{
                {QStringLiteral("hasNextPage"), false},
                {QStringLiteral("endCursor"), QString()},
                {QStringLiteral("totalKnown"), totalHits}
            };
            if (truncated) {
                pageInfo[QStringLiteral("truncated")] = true;
            }
            QJsonObject out{
                {QStringLiteral("ok"), true},
                {QStringLiteral("backend"), QStringLiteral("memory-oop")},
                {QStringLiteral("idKind"), QStringLiteral("mem-address")},
                {QStringLiteral("searchId"), searchId},
                {QStringLiteral("totalMatched"), totalHits},
                {QStringLiteral("narrowed"), isNarrow},
                {QStringLiteral("requiresNarrowing"), requiresNarrowing},
                {QStringLiteral("nextAction"), mappedNext},
                {QStringLiteral("candidates"), cleanCandidates},
                {QStringLiteral("pageInfo"), pageInfo}
            };
            if (truncated) {
                out[QStringLiteral("truncated")] = true;
            }
            if (raw.contains(QStringLiteral("nearbyMirrors"))) out[QStringLiteral("nearbyMirrors")] = raw.value(QStringLiteral("nearbyMirrors"));
            if (!m_evidence.contains(QStringLiteral("target"))) m_evidence[QStringLiteral("state")] = QStringLiteral("read");
            completeTool(out);
        });
}

void UnityAgentController::execQueryGameDatabase()
{
    const QString mode = m_arguments.value(QStringLiteral("mode")).toString(QStringLiteral("summary")).trimmed().toLower();
    QJsonObject queryArgs = m_arguments;
    queryArgs[QStringLiteral("mode")] = mode;
    const int reqLimit = m_arguments.value(QStringLiteral("limit")).toInt(30);
    queryArgs[QStringLiteral("limit")] = qBound(1, reqLimit, 100);

    if (m_gameDbBackend.isConnected()) {
        const QJsonObject res = m_gameDbBackend.query(mode, queryArgs);
        if (!res.value(QStringLiteral("ok")).toBool()) {
            toolError(res.value(QStringLiteral("error")).toString(QStringLiteral("invalid-query-mode")));
            return;
        }
        for (const char *arrKey : {"hints", "demosaicHints", "demosaicPreview"}) {
            for (const QJsonValue &hv : res.value(QLatin1String(arrKey)).toArray()) {
                const QString target = hv.toObject().value(QStringLiteral("target")).toString().trimmed();
                if (!target.isEmpty()) m_observedObjects.insert(target);
            }
        }
        if (!m_evidence.contains(QStringLiteral("target"))) m_evidence[QStringLiteral("state")] = QStringLiteral("read");
        completeTool(res);
        return;
    }
    if (m_bridge && m_bridge->isConnected() && m_bridge->supportsRuntimeDatabase()) {
        if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
        if (m_turnBackend) {
            sendBridge(QStringLiteral("/database/summary"), queryArgs, QStringLiteral("tool"));
        } else {
            auto tempBackend = agt::agent::createBridgeBackend(m_bridge.data());
            if (!tempBackend) { fail(QStringLiteral("session-disconnected")); return; }
            sendBridgeWithBackend(*tempBackend, QStringLiteral("/database/summary"), queryArgs, QStringLiteral("tool"));
        }
        return;
    }
    if (!m_evidence.contains(QStringLiteral("target"))) m_evidence[QStringLiteral("state")] = QStringLiteral("read");
    completeTool(m_gameDbBackend.query(mode, queryArgs));
}

void UnityAgentController::execCaptureGameScreenshot()
{
    const int rawMaxWidth = m_arguments.value(QStringLiteral("maxWidth")).toInt(1024);
    const int maxWidth = rawMaxWidth > 0 ? rawMaxWidth : 1024;
    const qint64 pid = m_session.pid;
    const ScreenCapturer capturer = m_screenCapturer;
    const quint64 generation = m_generation;
    m_stage = QStringLiteral("screenshot");
    setState(QStringLiteral("reading"));

    auto *watcher = new QFutureWatcher<QJsonObject>(this);
    m_screenshotWatchers.append(watcher);
    QPointer<UnityAgentController> self(this);
    connect(watcher, &QFutureWatcher<QJsonObject>::finished, this, [self, watcher, generation]() {
        if (!self) { watcher->deleteLater(); return; }
        self->m_screenshotWatchers.removeAll(QPointer<QFutureWatcher<QJsonObject>>(watcher));
        const QJsonObject payload = watcher->result();
        watcher->deleteLater();
        if (generation != self->m_generation || !self->active()) return;
        if (!self->sameSession()) { self->fail(QStringLiteral("session-changed")); return; }
        if (!payload.value(QStringLiteral("ok")).toBool()) {
            QJsonObject extra;
            const QString hint = payload.value(QStringLiteral("hint")).toString();
            const QString title = payload.value(QStringLiteral("windowTitle")).toString();
            if (!hint.isEmpty()) extra[QStringLiteral("hint")] = hint;
            if (!title.isEmpty()) extra[QStringLiteral("windowTitle")] = title;
            const QString err = payload.value(QStringLiteral("error")).toString();
            self->toolError(err.isEmpty() ? QStringLiteral("screenshot-failed") : err, QStringLiteral("not-executed"), extra);
            return;
        }
        if (!self->m_evidence.contains(QStringLiteral("target"))) self->m_evidence[QStringLiteral("state")] = QStringLiteral("read");
        self->completeTool(payload.value(QStringLiteral("meta")).toObject(), false, payload.value(QStringLiteral("image")).toObject());
    });

    watcher->setFuture(QtConcurrent::run([capturer, pid, maxWidth]() -> QJsonObject {
        const CapturedFrame frame = capturer ? capturer(pid, maxWidth, 75) : captureGameWindowByPid(pid, maxWidth, 75);
        if (!frame.ok) {
            return QJsonObject{
                {QStringLiteral("ok"), false}, {QStringLiteral("error"), frame.error},
                {QStringLiteral("hint"), frame.hint}, {QStringLiteral("windowTitle"), frame.windowTitle}
            };
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("meta"), QJsonObject{
                {QStringLiteral("ok"), true}, {QStringLiteral("width"), frame.width}, {QStringLiteral("height"), frame.height},
                {QStringLiteral("origWidth"), frame.origWidth}, {QStringLiteral("origHeight"), frame.origHeight},
                {QStringLiteral("windowTitle"), frame.windowTitle}, {QStringLiteral("method"), frame.method},
                {QStringLiteral("bytes"), int(frame.jpegBytes.size())}
            }},
            {QStringLiteral("image"), QJsonObject{
                {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                {QStringLiteral("base64"), QString::fromLatin1(frame.jpegBytes.toBase64())}
            }}
        };
    }));
}

void UnityAgentController::execReadRunLog()
{
    const auto secrets = (m_turnSettings.key + QLatin1Char(',') + ConfigManager::loadConfig().api_key).split(QLatin1Char(','), Qt::SkipEmptyParts);
    QStringList lines;
    for (const auto &line : LogManager::instance().getHistory()) {
        auto text = QTextDocumentFragment::fromHtml(line).toPlainText();
        for (const auto &secret : secrets) {
            const auto key = secret.trimmed();
            if (key.isEmpty()) continue;
            text.replace(key, QStringLiteral("••••"));
            if (key.size() > 8) text.replace(key.right(8), QStringLiteral("••••"));
        }
        if (text.contains(m_arguments.value("query").toString(), Qt::CaseInsensitive)) lines << text;
    }
    completeTool({{"lines", QJsonArray::fromStringList(boundToolOutput(lines))}});
}

void UnityAgentController::execGetCapabilities()
{
    const auto query = m_arguments.value("query").toString().trimmed();
    if (!query.isEmpty()) {
        const int limit = m_arguments.value("limit").toInt() > 0 ? m_arguments.value("limit").toInt() : 8;
        QStringList matches; int total = 0;
        for (const auto &console : m_requestCaps.value("gameConsoles").toArray()) {
            for (const auto &item : console.toObject().value("commands").toArray()) {
                const auto command = item.toObject(); const auto commandName = command.value("name").toString();
                if (!commandName.contains(query, Qt::CaseInsensitive) || ++total > limit) continue;
                const auto description = command.value("description").toString();
                matches << QStringLiteral("%1: %2%3").arg(console.toObject().value("consoleId").toString(), commandName,
                    description.isEmpty() ? QString() : QStringLiteral(" — ") + description);
            }
        }
        completeTool({{"query", query}, {"total", total},
            {"commands", agt::agent::BoundedOutputMiddleware::boundedForModel(matches, QStringLiteral("命令查询"))}});
        return;
    }
    if (m_capabilitiesFetched && !m_requestCaps.isEmpty()) {
        QJsonObject cached = m_requestCaps;
        cached[QStringLiteral("cached")] = true;
        cached[QStringLiteral("note")] = QStringLiteral("Capabilities were already fetched in this session and are already in the system prompt; do not call get_capabilities again without a query.");
        completeTool(cached);
        return;
    }
    sendBridge(QStringLiteral("/capabilities"), m_arguments, QStringLiteral("tool"));
}

void UnityAgentController::execWriteMember()
{
    const auto objectId = m_arguments.value("objectId").toString();
    if (objectId.isEmpty() || !m_observedObjects.contains(objectId)) {
        toolError("target-not-observed", "not-executed", m_releasedObjects.contains(objectId)
            ? QJsonObject{{"hint", QStringLiteral("This objectId came from an earlier request and has been released. Find the object again with find_objects in this request.")}} : QJsonObject{});
        return;
    }
    if (!m_inspections.contains(objectId)) { toolError("target-inspection-required"); return; }
    const auto operation = m_arguments["operation"].toString("set");
    if ((operation != "set" && operation != "add") || !m_arguments["value"].isObject()) { toolError("invalid-write-contract"); return; }
    const auto inspection = m_inspections.value(objectId);
    const auto pathValue = m_arguments.value("path");
    const auto path = pathValue.isArray() ? pathValue.toArray() : QJsonArray{};
    if (!path.isEmpty() && !path.first().isString()) {
        const auto step = path.first().toObject();
        bool observed = false;
        for (const auto &item : inspection["items"].toArray()) {
            const auto entry = item.toObject();
            if (step.contains("index") && entry.contains("index") && step["index"] == entry["index"]) observed = true;
            if (step.contains("key") && entry.contains("key") && step["key"] == entry["key"]) observed = true;
        }
        if (!observed) { toolError("collection-entry-not-observed"); return; }
    } else {
        const auto first = path.isEmpty() ? m_arguments["member"].toString() : path.first().toString();
        const bool nested = path.size() > 1;
        bool allowed = false;
        for (const auto &member : inspection["members"].toArray())
            if (member.toObject()["name"] == first && (nested || member.toObject()["writable"].toBool())) allowed = true;
        if (!allowed) { toolError("member-not-observed-or-readonly"); return; }
    }
    m_writeArguments = m_arguments; m_writeArguments["operation"] = operation;
    sendBridge(QStringLiteral("/objects/read"), readArgs(), QStringLiteral("prewrite"));
}

void UnityAgentController::execDemosaicConfig(bool isSet)
{
    if (const auto *hooks = activeAgentHooks()) {
        auto hctx = makeHooksContext();
        if (hooks->handleDemosaicConfig(hctx, isSet)) return;
    }
    toolError(QStringLiteral("demosaic-config-unsupported"));
}

void UnityAgentController::execSetDemosaicModules()
{
    if (const auto *hooks = activeAgentHooks()) {
        auto hctx = makeHooksContext();
        if (hooks->handleSetDemosaicModules(hctx, m_arguments)) return;
    }
    toolError(QStringLiteral("demosaic-modules-unsupported"));
}

void UnityAgentController::execInspectDemosaicScene()
{
    if (const auto *hooks = activeAgentHooks()) {
        auto hctx = makeHooksContext();
        if (hooks->handleInspectDemosaicScene(hctx)) return;
    }
    sendBridge(QStringLiteral("/mosaic/inspect"), m_arguments, QStringLiteral("mosaic-inspect"));
}

void UnityAgentController::execApplyDemosaicLive()
{
    const bool revert = m_arguments.value("revert").toBool();
    const auto *hooks = activeAgentHooks();
    if (!revert) {
        const auto actions = m_arguments.value("actions").toArray();
        if (actions.isEmpty()) { toolError("actions-required"); return; }
        for (const auto &item : actions) {
            const auto a = item.toObject();
            const auto id = a.value("objectId").toString();
            const bool directAllowed = m_bridge && m_bridge->allowsUnobservedMosaicAction(a);
            if (!directAllowed && (id.isEmpty() || !m_observedObjects.contains(id))) {
                QJsonObject extra;
                if (!hooks || !hooks->releasesBridgeResourcesOnTaskEnd()) {
                    extra["hint"] = QStringLiteral("Run inspect_demosaic_scene or query_game_database again in this request.");
                } else if (m_releasedObjects.contains(id)) {
                    extra["hint"] = QStringLiteral("This objectId came from an earlier request and has been released. Run inspect_demosaic_scene again in this request.");
                }
                toolError("target-not-observed", "not-executed", extra);
                return;
            }
        }
    }
    if (!isRepliedAuthorized(QStringLiteral("apply_demosaic_live"), m_arguments)) {
        const auto *spec = agt::agent::ToolRegistry::instance().find(QStringLiteral("apply_demosaic_live"));
        const auto callId = m_call.value(QStringLiteral("id")).toString();
        const auto rawArgs = m_call.value(QStringLiteral("function")).toObject().value(QStringLiteral("arguments")).toString();
        auto ctx = makeToolContext(QStringLiteral("apply_demosaic_live"), callId, rawArgs);
        QJsonObject summary = (spec && spec->confirmSummaryFn)
            ? spec->confirmSummaryFn(ctx)
            : QJsonObject{{QStringLiteral("tool"), QStringLiteral("apply_demosaic_live")}};
        requestConfirmation(summary);
        return;
    }
    clearRepliedKey();
    sendBridge(revert ? QStringLiteral("/mosaic/revert") : QStringLiteral("/mosaic/apply"), m_arguments,
               revert ? QStringLiteral("command") : QStringLiteral("mosaic-apply"));
}

void UnityAgentController::execInspectGameCode()
{
    if (const auto *hooks = activeAgentHooks()) {
        auto hctx = makeHooksContext();
        if (hooks->handleInspectGameCode(hctx)) return;
    }
    sendBridge(QStringLiteral("/code/inspect"), m_arguments, QStringLiteral("code-inspect"));
}

void UnityAgentController::execApplyGameCheats()
{
    const auto actions = m_arguments.value("actions").toArray();
    if (actions.isEmpty()) { toolError("cheat-actions-required"); return; }
    const bool noclipNeedsTarget = m_bridge && m_bridge->noclipRequiresTarget();
    for (const auto &item : actions) {
        const auto action = item.toObject();
        const auto actionType = action.value("type").toString(action.value("mode").toString()).trimmed().toLower();
        const auto id = action.value("objectId").toString();
        const bool enabled = action.contains("enabled") ? action.value("enabled").toBool(true) : true;
        if (m_bridge && !m_bridge->supportsCheatAction(actionType, m_requestCaps)) {
            toolError(QStringLiteral("unsupported-cheat-action"), QStringLiteral("not-executed"), QJsonObject{
                {QStringLiteral("actionType"), actionType},
                {QStringLiteral("backend"), m_bridge->bridgeKey()}
            });
            return;
        }
        const bool needsTarget = actionType == "batch-write" || actionType == "freeze" || actionType == "teleport"
            || (actionType == "noclip" && noclipNeedsTarget && enabled)
            || (actionType == "hook" && enabled);
        if (needsTarget && (id.isEmpty() || !m_observedObjects.contains(id))) {
            toolError("target-not-observed", "not-executed", m_releasedObjects.contains(id)
                ? QJsonObject{{"hint", QStringLiteral("This objectId came from an earlier request and has been released. Run inspect_player_and_world or find_game_stat again in this request.")}} : QJsonObject{});
            return;
        }
        if (actionType == "teleport") {
            const auto destId = action.value("targetObjectId").toString();
            if (!destId.isEmpty() && !m_observedObjects.contains(destId)) {
                toolError("target-not-observed", "not-executed", m_releasedObjects.contains(destId)
                    ? QJsonObject{{"hint", QStringLiteral("This targetObjectId came from an earlier request and has been released. Run inspect_player_and_world again in this request.")}} : QJsonObject{});
                return;
            }
        }
    }
    if (!isRepliedAuthorized(QStringLiteral("apply_game_cheats"), m_arguments)) {
        const auto *spec = agt::agent::ToolRegistry::instance().find(QStringLiteral("apply_game_cheats"));
        const auto callId = m_call.value(QStringLiteral("id")).toString();
        const auto rawArgs = m_call.value(QStringLiteral("function")).toObject().value(QStringLiteral("arguments")).toString();
        auto ctx = makeToolContext(QStringLiteral("apply_game_cheats"), callId, rawArgs);
        QJsonObject summary = (spec && spec->confirmSummaryFn)
            ? spec->confirmSummaryFn(ctx)
            : QJsonObject{{QStringLiteral("tool"), QStringLiteral("apply_game_cheats")}, {QStringLiteral("actions"), actions}, {QStringLiteral("count"), actions.size()}};
        requestConfirmation(summary);
        return;
    }
    clearRepliedKey();
    sendBridge(QStringLiteral("/cheats/apply"), m_arguments, QStringLiteral("cheats-apply"));
}

void UnityAgentController::execBridgeRoutedTool(const QString &name, const QString &route)
{
    const auto *spec = agt::agent::ToolRegistry::instance().find(name);
    if (name == QLatin1String("find_objects")) {
        const auto raw = m_arguments.take("offset");
        const double value = raw.toDouble(-1);
        m_findOffset = raw.isDouble() && value >= 0 && value == std::floor(value) && value < 2147483647 ? int(value) : 0;
        const auto key = pagedKey(name, m_arguments);
        if (m_findOffset > 0 && !m_findKey.isEmpty() && key == m_findKey) { completeTool(findPage(m_findOffset)); return; }
    }
    if (name == QLatin1String("read_playdata") || name == QLatin1String("send_game_command")) {
        const auto key = name == QLatin1String("read_playdata") ? QStringLiteral("providerId") : QStringLiteral("consoleId");
        const auto entries = m_requestCaps.value(name == QLatin1String("read_playdata") ? "playDataProviders" : "gameConsoles").toArray();
        const auto id = m_arguments.value(key).toString();
        bool observed = false;
        for (const auto &item : entries) if (!id.isEmpty() && item.toObject().value(key).toString() == id) observed = true;
        if (!observed) { toolError("entry-not-observed"); return; }
    }
    const auto objectId = m_arguments.value("objectId").toString();
    if (name == QLatin1String("inspect_object") || name == QLatin1String("read_member") || name == QLatin1String("invoke_method")) {
        if (objectId.isEmpty() || !m_observedObjects.contains(objectId)) {
            toolError("target-not-observed", "not-executed", m_releasedObjects.contains(objectId)
                ? QJsonObject{{"hint", QStringLiteral("This objectId came from an earlier request and has been released. Find the object again with find_objects in this request.")}} : QJsonObject{});
            return;
        }
    }
    if (name == QLatin1String("invoke_method") && !m_inspections.contains(objectId)) {
        toolError("target-inspection-required");
        return;
    }

    QJsonObject mappedArgs = m_arguments;
    if (spec && spec->argMapper) {
        QString validationError;
        QJsonObject validationExtra;
        mappedArgs = spec->argMapper(m_arguments, &validationError, &validationExtra);
        if (!validationError.isEmpty()) {
            toolError(validationError, QStringLiteral("not-executed"), validationExtra);
            return;
        }
    }

    if (spec && spec->confirmPolicy == agt::agent::ConfirmPolicy::ConfirmationCard) {
        if (!isRepliedAuthorized(name, m_arguments)) {
            const auto callId = m_call.value(QStringLiteral("id")).toString();
            const auto rawArgs = m_call.value(QStringLiteral("function")).toObject().value(QStringLiteral("arguments")).toString();
            auto ctx = makeToolContext(name, callId, rawArgs);
            QJsonObject summary = spec->confirmSummaryFn
                ? spec->confirmSummaryFn(ctx)
                : QJsonObject{{QStringLiteral("tool"), name}};
            summary[QStringLiteral("tool")] = name;
            requestConfirmation(summary);
            return;
        }
        clearRepliedKey();
    }
    if (name == QLatin1String("set_game_speed") && !hasTurnBackend()) {
        m_stage = QStringLiteral("command");
        setState(QStringLiteral("reading"));
        applyAppTool(QStringLiteral("set_game_speed"));
        return;
    }
    const QString stage = (spec && !spec->bridgeStage.isEmpty()) ? spec->bridgeStage : QStringLiteral("tool");
    sendBridge(route, mappedArgs, stage);
}
