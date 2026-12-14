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
    env.backendKind = turnBackendKind();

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

    if (name == QLatin1String("search_types") && m_arguments.value("query").toString().trimmed().isEmpty()) {
        toolError("query-required");
        return;
    }

    if (spec->emitWorkEvents) {
        emitWorkEvent(QJsonObject{
            {"phase", "start"},
            {"tool", name},
            {"arguments", m_arguments.isEmpty() ? QJsonValue(rawArguments)
                                                : agt::agent::SecretMaskingMiddleware::maskSecrets(m_arguments)}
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

    if (!spec->handler) {
        toolError("tool-handler-missing");
        return;
    }
    spec->handler(ctx);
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
    if ((turnBackendKind() == agt::agent::GameBackendKind::RenPy || m_activeEngineProfile.family == engine::RuntimeFamily::RenPy)
        && m_bridge && m_bridge->bridgeKey() == QLatin1String("renpy") && m_bridge->isConnected()) {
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
        for (const auto &item : inspection["entries"].toArray()) {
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
    const auto wanted = m_arguments.value("module").toString();
    QJsonArray modules, installed;
    for (const auto &item : deployment::demosaicConfigs(m_gameDir)) {
        installed.append(item.toObject().value("module"));
        if (wanted.isEmpty() || item.toObject().value("module").toString() == wanted) modules.append(item);
    }
    const bool connected = !m_session.sessionId.isEmpty();
    if (!isSet) {
        m_demosaic = {{"modules", modules}, {"log", QJsonArray::fromStringList(boundToolOutput(deployment::demosaicLogLines(m_gameDir)))}};
        QJsonArray guids;
        for (const auto &item : modules) guids.append(item.toObject().value("guid"));
        if (connected && !guids.isEmpty()) sendBridge("/demosaic/config", {{"guids", guids}}, "demosaic-get");
        else completeTool(m_demosaic);
        return;
    }
    if (wanted.isEmpty() || modules.size() != 1) { toolError("demosaic-module-not-installed", "not-executed", {{"installed", installed}}); return; }
    const auto module = modules.first().toObject();
    QHash<QString, QJsonObject> entries;
    for (const auto &entry : module.value("entries").toArray()) entries.insert(entry.toObject().value("key").toString(), entry.toObject());
    const auto changes = m_arguments.value("changes").toObject();
    QJsonArray rows, ignored;
    for (auto it = changes.begin(); it != changes.end(); ++it) {
        const bool uud = it.key() == "General/Mozaic search strings";
        QString value;
        if (it.value().isArray()) {
            QStringList items;
            for (const auto &item : it.value().toArray()) items << item.toVariant().toString();
            value = items.join(uud ? "/" : ",");
        } else if (it.value().isBool() || it.value().isDouble()) {
            value = QString::fromUtf8(QJsonDocument(QJsonArray{it.value()}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
        } else if (it.value().isString()) {
            value = it.value().toString();
        } else {
            toolError("value-must-be-text", "not-executed", {{"key", it.key()},
                {"hint", QStringLiteral("Give each setting's full new value as text (a number or true/false also works; a keyword list may be an array of strings), e.g. {\"%1\":\"%2\"}.")
                    .arg(it.key(), uud ? QStringLiteral("mozaic/mosaic/censor") : QStringLiteral("mosaic,censored"))}});
            return;
        }
        if (!entries.isEmpty() && !entries.contains(it.key())) { ignored.append(it.key()); continue; }
        const auto entry = entries.value(it.key());
        rows.append(QJsonObject{{"key", it.key()}, {"old", entry.value("value")}, {"new", deployment::normalizeDemosaicValue(it.key(), value)},
                                {"restart", entry.value("applies") == "restart" || (entry.isEmpty() && module.value("module") == "DumbType")}});
    }
    if (rows.isEmpty()) {
        completeTool({{"executed", false}, {"state", "not-executed"}, {"module", module.value("module")}, {"ignored", ignored},
                      {"hint", QStringLiteral("None of these keys is in this module's config; use the Section/Key names from get_demosaic_config.")}});
        return;
    }
    m_demosaic = {{"module", module.value("module")}, {"guid", module.value("guid")}, {"cfg", module.value("cfg")}, {"changes", rows}, {"ignored", ignored}};
    if (!isRepliedAuthorized(QStringLiteral("set_demosaic_config"), m_arguments)) {
        requestConfirmation({{"tool", "set_demosaic_config"}, {"module", module.value("module")}, {"changes", rows}});
        return;
    }
    clearRepliedKey(); applyDemosaicConfig();
}

void UnityAgentController::execSetDemosaicModules()
{
    const auto known = deployment::demosaicModules(m_session.runtime == "il2cpp");
    QJsonArray modules, dropped;
    for (const auto &item : m_arguments.value("modules").toArray()) (known.contains(item.toString()) ? modules : dropped).append(item);
    m_arguments["modules"] = modules; m_arguments["dropped"] = dropped;
    if (!isRepliedAuthorized(QStringLiteral("set_demosaic_modules"), m_arguments)) {
        requestConfirmation({{"tool", "set_demosaic_modules"}, {"modules", modules}});
        return;
    }
    clearRepliedKey(); saveDemosaicModules();
}

void UnityAgentController::execInspectDemosaicScene()
{
    auto args = m_arguments;
    QJsonArray modules, guids;
    if (!m_gameDir.isEmpty()) {
        modules = deployment::demosaicConfigs(m_gameDir);
        for (const auto &item : modules) {
            const auto guid = item.toObject().value("guid").toString();
            if (!guid.isEmpty()) guids.append(guid);
        }
    }
    m_demosaic = {{"modules", modules}};
    if (!guids.isEmpty()) args["configGuids"] = guids;
    sendBridge(QStringLiteral("/mosaic/inspect"), args, QStringLiteral("mosaic-inspect"));
}

void UnityAgentController::execApplyDemosaicLive()
{
    const bool revert = m_arguments.value("revert").toBool();
    const auto backendKind = turnBackendKind();
    if (!revert) {
        const auto actions = m_arguments.value("actions").toArray();
        if (actions.isEmpty()) { toolError("actions-required"); return; }
        for (const auto &item : actions) {
            const auto a = item.toObject();
            const auto mode = a.value("mode").toString().trimmed().toLower();
            const auto id = a.value("objectId").toString();
            const bool webDirectId = (backendKind == agt::agent::GameBackendKind::WebCdp)
                && ((mode == QLatin1String("set-switch") && a.value("switchId").toInt(0) > 0)
                    || (mode == QLatin1String("hide-picture") && a.value("pictureId").toInt(0) > 0));
            if (!webDirectId && (id.isEmpty() || !m_observedObjects.contains(id))) {
                QJsonObject extra;
                if (backendKind != agt::agent::GameBackendKind::Unity) {
                    extra["hint"] = QStringLiteral("Run find_mosaic_candidates or query_game_database again in this request.");
                } else if (m_releasedObjects.contains(id)) {
                    extra["hint"] = QStringLiteral("This objectId came from an earlier request and has been released. Run inspect_demosaic_scene again in this request.");
                }
                toolError("target-not-observed", "not-executed", extra);
                return;
            }
        }
    }
    if (!isRepliedAuthorized(QStringLiteral("apply_demosaic_live"), m_arguments)) {
        QJsonObject summary{{"tool", "apply_demosaic_live"}};
        if (revert) {
            summary["revert"] = true;
            if (!m_arguments.value("batchId").toString().isEmpty()) summary["batchId"] = m_arguments.value("batchId");
            if (m_arguments.value("all").toBool()) summary["all"] = true;
        } else {
            const auto actions = m_arguments.value("actions").toArray();
            summary["actions"] = actions;
            summary["count"] = actions.size();
        }
        requestConfirmation(summary);
        return;
    }
    clearRepliedKey();
    sendBridge(revert ? QStringLiteral("/mosaic/revert") : QStringLiteral("/mosaic/apply"), m_arguments,
               revert ? QStringLiteral("command") : QStringLiteral("mosaic-apply"));
}

void UnityAgentController::execInspectGameCode()
{
    const auto mode = m_arguments.value("mode").toString().trimmed().toLower();
    if (mode != "find_refs" && mode != "read_method") { toolError("invalid-code-inspect-mode"); return; }
    const bool hasMonoCodeCap = m_requestCaps.value("code").toObject().value("status").toString() == "available";
    const bool isIl2Cpp = !hasMonoCodeCap && (
        m_session.runtime.compare(QStringLiteral("il2cpp"), Qt::CaseInsensitive) == 0
        || m_requestCaps.value("runtime").toString().compare(QStringLiteral("il2cpp"), Qt::CaseInsensitive) == 0
        || (!m_gameDir.isEmpty() && deployment::isIl2CppGame(m_gameDir)));
    if (mode == "find_refs") {
        const auto q = m_arguments.value("query").toString().trimmed();
        if (q.isEmpty()) { toolError("query-required"); return; }
        if (!isIl2Cpp) { sendBridge(QStringLiteral("/code/inspect"), m_arguments, QStringLiteral("code-inspect")); return; }
        const int limit = m_arguments.value("limit").toInt() > 0 ? m_arguments.value("limit").toInt() : 25;
        const int offset = qMax(0, m_arguments.value("offset").toInt());
        if (m_requestCaps.value("types.search").toObject().value("status").toString() == "available") {
            sendBridge(QStringLiteral("/types/search"), QJsonObject{{"query", q}, {"offset", offset}}, QStringLiteral("code-inspect-il2cpp-refs"));
            return;
        }
        const QString gameDir = m_gameDir;
        runAsyncTool(
            [gameDir, q, limit, offset]() -> QJsonObject {
                const auto meta = hostinspect::searchIl2CppMetadataStrings(gameDir, q, limit, offset);
                return QJsonObject{{"mode", "find_refs"}, {"runtime", "il2cpp"}, {"query", q}, {"metadataStrings", meta}, {"types", QJsonArray{}}};
            },
            [this](const QJsonObject &out) {
                if (!m_evidence.contains("target")) m_evidence["state"] = "read";
                completeTool(out);
            });
        return;
    }
    const auto typeName = m_arguments.value("type").toString().trimmed();
    if (typeName.isEmpty()) { toolError("type-required"); return; }
    if (!isIl2Cpp) {
        if (m_arguments.value("method").toString().trimmed().isEmpty()) { toolError("method-required"); return; }
        sendBridge(QStringLiteral("/code/inspect"), m_arguments, QStringLiteral("code-inspect"));
        return;
    }
    if (m_requestCaps.value("types.search").toObject().value("status").toString() == "available") {
        sendBridge(QStringLiteral("/types/search"), QJsonObject{{"query", typeName}, {"offset", 0}}, QStringLiteral("code-inspect-il2cpp-method"));
        return;
    }
    if (!m_evidence.contains("target")) m_evidence["state"] = "read";
    completeTool(QJsonObject{
        {"mode", "read_method"}, {"runtime", "il2cpp"}, {"ilAvailable", false},
        {"type", typeName}, {"method", m_arguments.value("method").toString().trimmed()}, {"types", QJsonArray{}},
        {"note", QStringLiteral("Native IL2CPP builds compile C# to native code and do not contain managed IL bodies. Use inspect_game_code with mode \"find_refs\" (global-metadata.dat string literals) or inspect_game_progression to trace conditions and state.")}
    });
}

void UnityAgentController::execApplyGameCheats()
{
    const auto actions = m_arguments.value("actions").toArray();
    if (actions.isEmpty()) { toolError("cheat-actions-required"); return; }
    const auto backendKind = turnBackendKind();
    const bool isUnityBackend = (backendKind == agt::agent::GameBackendKind::Unity);
    for (const auto &item : actions) {
        const auto action = item.toObject();
        const auto actionType = action.value("type").toString(action.value("mode").toString()).trimmed().toLower();
        const auto id = action.value("objectId").toString();
        const bool enabled = action.contains("enabled") ? action.value("enabled").toBool(true) : true;
        if (!isUnityBackend) {
            const bool webNoclipOk = (backendKind == agt::agent::GameBackendKind::WebCdp
                && m_requestCaps.value(QStringLiteral("adapter")).toString() == QLatin1String("rpgmaker"));
            const bool supported = actionType == QLatin1String("batch-write")
                || actionType == QLatin1String("freeze")
                || actionType == QLatin1String("unfreeze")
                || actionType == QLatin1String("clear-all")
                || (actionType == QLatin1String("noclip") && webNoclipOk);
            if (!supported) {
                toolError(QStringLiteral("unsupported-cheat-action"), QStringLiteral("not-executed"), QJsonObject{
                    {QStringLiteral("actionType"), actionType},
                    {QStringLiteral("backend"), backendKind == agt::agent::GameBackendKind::WebCdp ? QStringLiteral("web-cdp") : QStringLiteral("renpy")}
                });
                return;
            }
        }
        const bool needsTarget = actionType == "batch-write" || actionType == "freeze" || actionType == "teleport"
            || ((actionType == "noclip" && isUnityBackend) && enabled)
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
        requestConfirmation({{"tool", "apply_game_cheats"}, {"actions", actions}, {"count", actions.size()}});
        return;
    }
    clearRepliedKey();
    sendBridge(QStringLiteral("/cheats/apply"), m_arguments, QStringLiteral("cheats-apply"));
}

void UnityAgentController::execBridgeRoutedTool(const QString &name, const QString &route)
{
    if (name == QLatin1String("find_objects") || name == QLatin1String("search_values")) {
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
    const bool hookOn = name == QLatin1String("set_method_hook") && m_arguments.value("enabled").toBool();
    if (name == QLatin1String("inspect_object") || name == QLatin1String("read_member") || name == QLatin1String("invoke_method") || hookOn) {
        if (objectId.isEmpty() || !m_observedObjects.contains(objectId)) {
            toolError("target-not-observed", "not-executed", m_releasedObjects.contains(objectId)
                ? QJsonObject{{"hint", QStringLiteral("This objectId came from an earlier request and has been released. Find the object again with find_objects in this request.")}} : QJsonObject{});
            return;
        }
    }
    if (name == QLatin1String("invoke_method") || hookOn) {
        if (!m_inspections.contains(objectId)) { toolError("target-inspection-required"); return; }
    }
    const bool hook = name == QLatin1String("set_method_hook");
    if (name == QLatin1String("set_game_speed")) {
        const double rawMult = m_arguments.value(QStringLiteral("multiplier")).toDouble(-1.0);
        if (!m_arguments.value(QStringLiteral("multiplier")).isDouble() || !std::isfinite(rawMult) || rawMult <= 0.0) {
            toolError(QStringLiteral("invalid-multiplier"), QStringLiteral("not-executed"), QJsonObject{
                {QStringLiteral("hint"), QStringLiteral("set_game_speed requires a positive finite numeric multiplier, e.g. {\"multiplier\":2.0}.")}
            });
            return;
        }
    }
    if (name == QLatin1String("invoke_method") || name == QLatin1String("send_game_command") || name == QLatin1String("set_game_speed") || hook) {
        if (!isRepliedAuthorized(name, m_arguments)) {
            QJsonObject summary{{"tool", name}};
            if (name == QLatin1String("invoke_method") || hook) {
                const auto methodId = m_arguments.value("methodId").toString();
                QString methodName = methodId;
                summary["targetType"] = shortTypeName(m_inspections.value(objectId).value("type").toString());
                for (const auto &item : m_inspections.value(objectId).value("methods").toArray()) {
                    if (item.toObject().value("methodId").toString() == methodId) {
                        methodName = item.toObject().value("name").toString(methodId);
                        if (hook && item.toObject().contains("declaringType"))
                            summary["targetType"] = shortTypeName(item.toObject().value("declaringType").toString());
                    }
                }
                for (const auto &item : m_hooks) {
                    if (item.toObject().value("methodId").toString() == methodId) {
                        methodName = item.toObject().value("name").toString(methodId);
                        summary["targetType"] = shortTypeName(item.toObject().value("declaringType").toString());
                    }
                }
                summary["methodName"] = methodName;
                if (hook) summary["enabled"] = m_arguments.value("enabled").toBool();
                else summary["arguments"] = m_arguments.value("arguments");
            } else if (name == QLatin1String("set_game_speed")) {
                summary["multiplier"] = m_arguments.value("multiplier");
            } else {
                summary["cmd"] = m_arguments.value("cmd");
            }
            requestConfirmation(summary);
            return;
        }
        clearRepliedKey();
    }
    if (name == QLatin1String("set_game_speed") && turnBackendKind() == agt::agent::GameBackendKind::None) {
        m_stage = QStringLiteral("command");
        setState(QStringLiteral("reading"));
        applyAppTool(QStringLiteral("set_game_speed"));
        return;
    }
    sendBridge(route, m_arguments,
               name == QLatin1String("invoke_method") || hook ? QStringLiteral("invoke")
             : name == QLatin1String("send_game_command") || name == QLatin1String("set_game_speed") ? QStringLiteral("command")
             : QStringLiteral("tool"));
}
