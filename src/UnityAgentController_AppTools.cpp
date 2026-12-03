#include "UnityAgentControllerInternal.h"

using namespace unity_agent_detail;

QString UnityAgentController::confirmationKey(const QString &tool, QJsonObject args) const
{
    args.remove("snapshotId"); args.remove("selectionRoot");
    return tool + QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
}

void UnityAgentController::requestConfirmation(const QJsonObject &summary)
{
    const auto tool = summary.value("tool").toString();
    m_pendingConfirmation = summary;
    m_repliedKey.clear(); // 回复授权只对当时那张卡有效，出现新卡即作废
    m_pendingKey = confirmationKey(tool, tool == "write_member" ? m_writeArguments : m_arguments);
    m_stage = "confirm"; m_roundReset = 2;   // 确认卡的决定 / 回复 = 用户输入
    setState("awaiting-confirmation");
    emit confirmationRequired(summary);
}

void UnityAgentController::confirm()
{
    if (m_state != "awaiting-confirmation" && m_state != "awaiting-checkin") return;
    if (!sameSession()) { fail("session-changed"); return; }
    // check-in 卡「继续」= 用户输入：计数清零、note 重新可用，接着问模型
    if (m_state == "awaiting-checkin") {
        m_rounds = m_stalledRounds = m_readOnlyExploreRounds = m_repeatedProgressRounds = 0;
        m_noteSent = false; m_exploreReminderSent = false; m_lastProgressText.clear(); m_networkRetries = 0;
        setState("planning"); askModel(); return;
    }
    const auto tool = m_pendingConfirmation.value("tool").toString();
    m_pendingConfirmation = {}; m_pendingKey.clear();
    if (tool == "write_member") sendBridge("/objects/write", m_writeArguments, "write");
    else if (tool == "set_demosaic_modules") saveDemosaicModules();
    else if (tool == "set_demosaic_config") applyDemosaicConfig();
    else if (tool == "apply_demosaic_live") {
        const bool revert = m_arguments.value("revert").toBool();
        sendBridge(revert ? QStringLiteral("/mosaic/revert") : QStringLiteral("/mosaic/apply"), m_arguments, revert ? QStringLiteral("command") : QStringLiteral("mosaic-apply"));
    }
    else if (tool == "apply_game_cheats") sendBridge(QStringLiteral("/cheats/apply"), m_arguments, QStringLiteral("cheats-apply"));
    else if (tool == "mem_apply_value_cheat") { m_stage = "command"; setState("writing"); applyMemoryCheat(); }
    else if (tool == "mem_apply_code_patch") { m_stage = "command"; setState("writing"); applyMemoryCodePatch(); }
    else if (tool == "set_settings" || tool == "launch_game"
             || (tool == "set_game_speed" && m_turnBackend == ActiveBackend::None)) {
        m_stage = "command"; setState("reading"); applyAppTool(tool);
    }   // 执行中：输入不再当确认回复
    else sendBridge(routeFor(tool), m_arguments, tool == "invoke_method" || tool == "set_method_hook" ? "invoke" : "command");
}

void UnityAgentController::saveDemosaicModules()
{
    QStringList modules;
    for (const auto &item : m_arguments.value("modules").toArray()) modules << item.toString();
    ConfigManager::saveDemosaicModulesForGame(m_gameDir, modules);
    emit demosaicModulesChanged(m_gameDir);
    completeTool({{"confirmed", true}, {"executed", true}, {"state", "completed"}, {"modules", m_arguments.value("modules")}, {"dropped", m_arguments.value("dropped")}, {"takesEffect", "next-launch"}});
}

// 确认后：先记还原点再写 cfg；连着游戏就让插件 Config.Reload() 并读回，否则下次启动生效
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

// 如实报告：读回等于新值 = 当场生效（只在加载时生效的键 = 下次启动）；不等 = 插件拒绝、保留了读回的值；插件没在跑 = 下次启动；
// Reload 本身失败 = reload-failed（附桥的原因）；桥没答复 / 结果不确定 = unknown（让模型用 get_demosaic_config 再读）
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
    if (!m_demosaic.value("ignored").toArray().isEmpty()) result["ignored"] = m_demosaic.value("ignored");   // 不在该 cfg 键表里、没有写入的键
    if (status == "reload-failed") result["reloadError"] = detail;
    if (status == "unknown") result["hint"] = QStringLiteral("The cfg file was written, but the game did not confirm the reload (%1). Check what the running plugin uses with get_demosaic_config.").arg(detail);
    // 已装但下次启动没选的模块：全新安装会删掉它的 cfg
    const bool il2cpp = m_appState.value("game").toObject().value("runtime") == "il2cpp";
    const bool demosaicOn = m_appState.value("deploy").toObject().value("options").toObject().value("demosaic").toBool(true);
    if (!demosaicOn || !ConfigManager::loadDemosaicModulesForGame(m_gameDir, deployment::defaultDemosaicModules(m_gameDir, il2cpp)).contains(m_demosaic.value("module").toString()))
        result["warning"] = QStringLiteral("This module is not selected for the next launch, so anonGameTools' fresh install will remove it and this config then. Select it with set_demosaic_modules (and keep the demosaic switch on) to keep the change.");
    completeTool(result);
}

// 宿主执行应用工具：返回值即工具结果；带 error 的结果按工具错误处理（计入熔断）
void UnityAgentController::applyAppTool(const QString &tool)
{
    const auto generation = m_generation; const auto callId = m_call.value("id");
    const auto result = m_host.apply ? m_host.apply(tool, m_arguments) : QJsonObject{{"ok", false}, {"error", "app-host-unavailable"}};
    if (generation != m_generation || callId != m_call.value("id")) return;   // 宿主处理事件期间任务已取消或换了：旧结果丢弃
    if (result.contains("error") || (result.contains("ok") && !result.value("ok").toBool())) {
        toolError(result.value("error").toString(QStringLiteral("app-tool-failed")), "not-executed", result);
    } else {
        m_roundReset = qMax(m_roundReset, 1);
        if (tool == QLatin1String("set_game_speed")) {
            m_evidence[QStringLiteral("result")] = result;
            m_evidence[QStringLiteral("state")] = result.value(QStringLiteral("state")).toString(QStringLiteral("verified"));
            emit evidenceChanged(m_evidence);
            const double mult = result.value(QStringLiteral("multiplier")).toDouble(0.0);
            if (mult > 0.0 && std::isfinite(mult)) emit gameSpeedSynced(mult);
        }
        completeTool(result);
    }   // 真正执行了的写操作才清零计数
}

void UnityAgentController::rejectConfirmation()
{
    if (m_state == "awaiting-checkin") { cancel(); return; }   // check-in 卡「停止」= 现有取消
    if (m_state != "awaiting-confirmation" && m_state != "awaiting-key-input") return;
    const bool keyInput = m_state == "awaiting-key-input";
    m_pendingConfirmation = {}; m_pendingKey.clear();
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
    if (stored.contains("error")) {   // 保存失败：原因进运行日志（不含密钥），模型只知道失败了
        LogManager::instance().addLog(QStringLiteral("[Agent] store_key: ") + stored.value("error").toString().toHtmlEscaped());
        completeTool({{"state", "failed"}});
        return;
    }
    QJsonObject result{{"state", "saved"}};
    for (const char *field : {"onDisk", "persisted"}) if (stored.contains(field)) result[field] = stored.value(field);   // 是否已落盘如实交给模型
    completeTool(result);
}

void UnityAgentController::replyToConfirmation(const QString &text)
{
    // 先收尾工具行再插入用户气泡，否则聊天流里的"进行中"行会被用户消息隔断而永远不结束
    emit workEvent(QJsonObject{{"phase", "end"}, {"tool", m_pendingConfirmation.value("tool").toString()}, {"state", "awaiting-user"}, {"error", QString()}});
    emit userMessage(text);
    m_repliedKey = m_pendingKey;
    const auto pending = m_pendingConfirmation;
    m_pendingConfirmation = {}; m_pendingKey.clear();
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
    if (id != m_bridgeId || !active() || !sameSession()) return;
    m_bridgeId.clear();
    const auto result = envelope["result"].toObject(); const auto state = envelope["state"].toString();
    rememberReferences(result);
    if (m_stage == "demosaic-get" || m_stage == "demosaic-set") {
        // 桥读不了（旧桥没有这条路由等）= 按插件没在跑处理：读取只给文件里的值，写入如实报下次启动生效
        const bool failed = !errorIn(envelope).isEmpty() || state == "not-executed" || state == "unknown" || state == "executed-unverified";
        const auto configs = failed ? QJsonObject{} : result.value("configs").toObject();
        if (m_stage == "demosaic-set") {
            const auto guid = m_demosaic.value("guid").toString();
            const auto reloadError = result.value("reloadErrors").toObject().value(guid).toString();
            if (state == "unknown" || state == "executed-unverified") completeDemosaicConfig({}, "unknown", errorIn(envelope).isEmpty() ? state : errorIn(envelope));
            else if (!reloadError.isEmpty()) completeDemosaicConfig({}, "reload-failed", reloadError);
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
            m_roundReset = qMax(m_roundReset, 1);
            m_evidence["result"] = result;
            m_evidence["state"] = QStringLiteral("executed-unverified");
            emit evidenceChanged(m_evidence);
            completeTool(result);
            return;
        }
        if (state == "not-executed" || (!errorIn(envelope).isEmpty() && state != "unknown")) {
            QString err = errorIn(envelope);
            if (err.isEmpty()) {
                for (const auto &item : result.value("results").toArray()) {
                    const auto rowErr = item.toObject().value("error").toString();
                    if (!rowErr.isEmpty()) { err = rowErr; break; }
                }
            }
            if (err.isEmpty()) err = QStringLiteral("all-actions-failed");
            QJsonObject extra;
            for (const char *field : {"results", "applied", "verified", "failed", "undoStackDepth", "activeCheats"})
                if (result.contains(field)) extra[field] = result.value(field);
            toolError(err, state.isEmpty() ? QStringLiteral("not-executed") : state, extra);
            return;
        }
        if (state != "unknown") {
            m_roundReset = qMax(m_roundReset, 1);
            m_evidence["result"] = result;
            m_evidence["state"] = result.value("state").toString(state);
            emit evidenceChanged(m_evidence);
            completeTool(result);
            return;
        }
    }
    if (state == "unknown" || state == "executed-unverified") {
        m_evidence["state"] = "unknown"; emit evidenceChanged(m_evidence);
        if (m_stage == "write" && m_turnBackend == ActiveBackend::Unity) { m_uncertainRequest = id; sendBridge("/requests/status", {{"requestId", id}}, "status"); return; }
        if (m_stage == "command" && state == "executed-unverified" && !errorIn(envelope).isEmpty()) {
            // 游戏命令抛异常：作为工具错误交回模型（附截断后的输出），证据保持 unknown，不当作失败结束本轮
            QStringList lines;
            for (const auto &line : result.value("output").toArray()) lines << line.toString();
            m_evidence["result"] = result;
            toolError(errorIn(envelope), "unknown", {{"state", state}, {"executed", "unknown"}, {"retryable", false}, {"output", boundedForModel(lines, QStringLiteral("游戏命令"))},
                {"hint", QStringLiteral("The command threw an exception and may have partly taken effect. Read the current state first (e.g. with read_member), then decide whether to resend; do not retry directly.")}});
            return;
        }
        fail(errorIn(envelope).isEmpty() ? state : errorIn(envelope), "unknown"); return;
    }
    if (!errorIn(envelope).isEmpty() || state == "not-executed") { toolError(errorIn(envelope), state); return; }
    if (m_stage == "mosaic-inspect") {
        // 登记 gameObjectId 并预缓存 renderer / cameraEffect / switch 描述，模型可直接 write_member 或 apply_demosaic_live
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
        // 预缓存 combatMethods 描述，便于后续直接 apply_game_cheats 或 set_method_hook（不覆盖已有完整 inspect_object）
        for (const auto &item : result.value("combatMethods").toArray()) {
            const auto m = item.toObject();
            const auto objId = m.value("objectId").toString();
            const auto methodId = m.value("methodId").toString();
            if (objId.isEmpty() || methodId.isEmpty()) continue;
            m_observedObjects.insert(objId);
            auto insp = m_inspections.value(objId);
            if (!insp.contains("type") && !m.value("type").toString().isEmpty())
                insp["type"] = m.value("type").toString();
            auto methods = insp.value("methods").toArray();
            bool exists = false;
            for (const auto &existing : methods)
                if (existing.toObject().value("methodId").toString() == methodId) { exists = true; break; }
            if (!exists) {
                methods.append(QJsonObject{
                    {"methodId", methodId},
                    {"name", m.value("name")},
                    {"declaringType", m.value("declaringType")},
                    {"parameters", m.value("parameters")},
                    {"static", m.value("static")},
                    {"supported", true}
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
        if (m_turnBackend != ActiveBackend::Unity) {
            if (!m_evidence.contains("target")) m_evidence["state"] = "read";
            completeTool(result);
            return;
        }
        auto merged = result;
        const auto query = m_arguments.value("query").toString().trimmed();
        const int explicitLimit = m_arguments.value("limit").toInt();
        const int limit = explicitLimit > 0 ? explicitLimit : 25;
        const int prefLimit = explicitLimit > 0 ? explicitLimit : 50;
        const bool includePrefs = !m_arguments.contains("includePlayerPrefs") || m_arguments.value("includePlayerPrefs").toBool(true);
        const bool includeFiles = !m_arguments.contains("includeSaveFiles") || m_arguments.value("includeSaveFiles").toBool(true);
        const auto appInfo = hostinspect::readUnityAppInfo(m_gameDir);
        merged["appInfo"] = QJsonObject{
            {"company", appInfo.company},
            {"product", appInfo.product},
            {"valid", appInfo.valid()}
        };
        if (includePrefs) {
            merged["playerPrefs"] = hostinspect::readPlayerPrefs(
                appInfo.company, appInfo.product, query, prefLimit, m_playerPrefsRootOverride);
        }
        if (includeFiles) {
            merged["saveFiles"] = hostinspect::listReadableSaveFiles(
                m_gameDir, appInfo.company, appInfo.product, query, qMin(limit, 25));
        }
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        completeTool(merged);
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
        const auto meta = hostinspect::searchIl2CppMetadataStrings(m_gameDir, q, limit, offset);
        QJsonObject merged{
            {"mode", "find_refs"},
            {"runtime", "il2cpp"},
            {"query", q},
            {"metadataStrings", meta},
            {"types", result.value("types").toArray()},
            {"typesTotal", result.value("total").toInt()},
            {"offset", offset}
        };
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        completeTool(merged);
        return;
    }
    if (m_stage == "code-inspect-il2cpp-method") {
        QJsonObject merged{
            {"mode", "read_method"},
            {"runtime", "il2cpp"},
            {"ilAvailable", false},
            {"type", m_arguments.value("type").toString().trimmed()},
            {"method", m_arguments.value("method").toString().trimmed()},
            {"types", result.value("types").toArray()},
            {"typesTotal", result.value("total").toInt()},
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
        if (confirmationKey("write_member", m_writeArguments) == m_repliedKey) { m_repliedKey.clear(); sendBridge("/objects/write", m_writeArguments, "write"); return; }
        const auto path = m_writeArguments.value("path");
        requestConfirmation({{"tool", "write_member"}, {"operation", m_writeArguments["operation"]},
            {"targetType", shortTypeName(m_inspections.value(m_writeArguments["objectId"].toString()).value("type").toString())},
            {"member", path.isArray() && !path.toArray().isEmpty() ? path : m_writeArguments["member"]},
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
                if (generation == m_generation && active() && sameSession()) sendBridge("/requests/status", {{"requestId", m_uncertainRequest}}, "status");
            });
            return;
        }
        const auto outcome = result["outcome"].toObject();
        if (m_turnBackend == ActiveBackend::Unity && m_client && !m_uncertainRequest.isEmpty()) { m_client->acknowledge(m_uncertainRequest); m_uncertainRequest.clear(); }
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
        m_roundReset = qMax(m_roundReset, 1);   // 写入已执行并读回：清零计数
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
        m_roundReset = qMax(m_roundReset, 1);   // 方法 / 命令 / 变速已执行：清零计数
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
        // 仅为已确认可写的候选预登记最小成员描述，便于下一轮直接 write_member；绝不覆盖完整 inspect_object，同时允许补充 world-inspect 的局部条目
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
            auto merged = result;
            const auto appInfo = hostinspect::readUnityAppInfo(m_gameDir);
            merged["appInfo"] = QJsonObject{
                {"company", appInfo.company},
                {"product", appInfo.product},
                {"valid", appInfo.valid()}
            };
            const auto q = m_arguments.value("query").toString().trimmed();
            const int prefLimit = m_arguments.value("limit").toInt() > 0 ? m_arguments.value("limit").toInt() : 50;
            merged["playerPrefs"] = hostinspect::readPlayerPrefs(
                appInfo.company, appInfo.product, q, prefLimit, m_playerPrefsRootOverride);
            completeTool(merged);
            return;
        }
    }
    if (path == "/cmd" && result.value("output").isArray()) {
        // Task 44：只截断给模型的副本；证据里保留完整 output
        QStringList lines;
        for (const auto &line : result.value("output").toArray()) lines << line.toString();
        auto bounded = result;
        bounded["output"] = boundedForModel(lines, QStringLiteral("游戏命令"));
        completeTool(bounded); return;
    }
    completeTool(result);
}
