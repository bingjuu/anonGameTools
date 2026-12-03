#include "UnityAgentControllerInternal.h"

using namespace unity_agent_detail;

void UnityAgentController::nextTool()
{
    if (!active() || !sameSession()) return;
    if (m_callIndex >= m_calls.size()) {
        // round8 Task A（用户批准的 note 与 check-in 卡）：轮末记进展。写操作清零轮数与无进展数；用户输入另外让 note 重新可用
        if (m_roundReset) {
            m_rounds = m_stalledRounds = m_readOnlyExploreRounds = m_repeatedProgressRounds = 0;
            m_exploreReminderSent = false;
            m_lastProgressText.clear();
            if (m_roundReset == 2) m_noteSent = false;
        } else {
            ++m_rounds;
            if (m_roundHadTargetedRead) m_readOnlyExploreRounds = 0;
            else if (m_roundHadBroadExplore) ++m_readOnlyExploreRounds;
            m_stalledRounds = m_roundProgress ? 0 : m_stalledRounds + 1;
        }
        const bool shouldStopForExplore = m_readOnlyExploreRounds >= kReadOnlyExploreStopRounds
            || (m_exploreReminderSent && m_repeatedProgressRounds >= 2);
        const bool shouldStopForStall = m_rounds >= 25 || (m_noteSent && m_stalledRounds >= 3);
        if (shouldStopForExplore || shouldStopForStall) {
            // 距上次用户输入达到只读探索上限、重复进度未收敛、25 轮总上限，或 note 之后又 3 轮无进展：发下一个请求前停下，由用户选继续 / 停止或直接输入（不是失败）
            setState("awaiting-checkin");
            emit confirmationRequired(QJsonObject{{"tool", "check-in"}, {"rounds", m_rounds}});
            return;
        }
        const bool needExploreRemind = !m_exploreReminderSent
            && (m_readOnlyExploreRounds >= kReadOnlyExploreRemindRounds || m_repeatedProgressRounds >= 1);
        const bool needStallNote = !m_noteSent && m_stalledRounds >= 3;
        if ((needExploreRemind || needStallNote) && !m_messages.isEmpty()) {
            // 连续只读探索达阈值 / 连续重复进度句 / 连续 3 轮无进展：本轮最后一条工具结果另加 note（不动 hint），每次用户输入后只加一次；不拦任何调用
            auto last = m_messages.last().toObject();
            auto content = QJsonDocument::fromJson(last.value("content").toString().toUtf8()).object();
            if (needExploreRemind) {
                content["note"] = QStringLiteral("Stop exploring and answer now: summarise the confirmed facts you have already found directly. "
                    "If an exact threshold, hidden formula, or hardcoded logic cannot be read directly (for example because IL2CPP compiled it to native code or no matching data exists), "
                    "state that honestly and clearly instead of repeating searches or progress updates. "
                    "(请立刻汇总已查到的事实作答，若某项分界值/硬编码逻辑无法读取请直接如实说明。)");
                m_exploreReminderSent = true;
                if (needStallNote) { m_noteSent = true; m_stalledRounds = 0; }
            } else {
                content["note"] = QStringLiteral("No progress in the last 3 rounds (results were empty, errors or repeats of earlier results). Stop searching now: "
                    "in your reply, summarise in 1-2 sentences what you tried and found, then call ask_user offering: keep searching (say what you would try next), "
                    "give more detail (e.g. the exact name or value shown on screen), or stop.");
                m_noteSent = true; m_stalledRounds = 0;
            }
            last["content"] = QString::fromUtf8(QJsonDocument(content).toJson(QJsonDocument::Compact));
            m_messages[m_messages.size() - 1] = last;
        }
        askModel(); return;
    }
    m_call = m_calls[m_callIndex].toObject();
    const auto function = m_call["function"].toObject(); const auto name = function["name"].toString();
    if (m_call["id"].toString().isEmpty()) { fail("tool-call-id-missing"); return; }
    if (!allowedTools(m_requestCaps).contains(name)) { toolError("tool-not-allowed"); return; }
    // 无参工具的 arguments 常为空串甚至缺失（DeepSeek 实测），视为空对象而非解析失败
    const auto rawArguments = function["arguments"].toString().trimmed();
    if (!rawArguments.isEmpty()) {
        QJsonParseError argumentsParse;
        const auto parsed = QJsonDocument::fromJson(rawArguments.toUtf8(), &argumentsParse);
        if (argumentsParse.error != QJsonParseError::NoError || !parsed.isObject()) { toolError("invalid-tool-arguments"); return; }
        m_arguments = parsed.object();
    } else {
        m_arguments = QJsonObject{};
    }
    // 非法 JSON 的 arguments 视为空对象处理也无效——直接拒绝并给出修正提示
    if (name == "ask_user") {
        const auto question = m_arguments.value("question").toString().trimmed();
        if (question.isEmpty()) { toolError("question-required"); return; }
        m_roundReset = 2;   // 等用户回答 = 用户输入
        setState("awaiting-question");
        emit questionRequired(question);
        return;
    }
    // 6.1-sol 实测会对带 required 参数的工具发空参数（arguments 为空串）；在产品层快速失败并让模型修正，
    // 比打到 Bridge 报 query 缺失再折回一轮更直接
    if (name == "search_types" && m_arguments.value("query").toString().trimmed().isEmpty()) { toolError("query-required"); return; }
    // 工具即将执行：通知 UI（折叠的工具活动行）。等待用户回答/选择的工具不发（无执行动作）
    if (name == "request_key_input") {
        // 密钥输入卡：沿用确认卡机制，但状态单列——密钥只经 submitKeyInput 交给 host，永不进模型、日志或信号
        m_pendingConfirmation = {{"tool", name}, {"target", m_arguments.value("target")}, {"reason", m_arguments.value("reason")}, {"input", "password"}};
        m_pendingKey.clear(); m_repliedKey.clear(); m_stage = "confirm"; m_roundReset = 2;
        setState("awaiting-key-input");
        emit confirmationRequired(m_pendingConfirmation);
        return;
    }
    emit workEvent(QJsonObject{{"phase", "start"}, {"tool", name},
        {"arguments", m_arguments.isEmpty() ? QJsonValue(rawArguments) : maskSecrets(m_arguments)}});
    if (name == "get_app_state") { completeTool(m_host.state ? m_host.state() : QJsonObject{}); return; }
    if (name == "query_game_database") {
        const QString mode = m_arguments.value(QStringLiteral("mode")).toString(QStringLiteral("summary")).trimmed().toLower();
        QJsonObject queryArgs = m_arguments;
        queryArgs[QStringLiteral("mode")] = mode;
        const int reqLimit = m_arguments.value(QStringLiteral("limit")).toInt(30);
        queryArgs[QStringLiteral("limit")] = qBound(1, reqLimit, 100);

        if (m_gameDatabase && m_gameDatabase->hasData()) {
            const QJsonObject res = gamedata::GameDataIndex::query(*m_gameDatabase, mode, queryArgs);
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
        if ((m_turnBackend == ActiveBackend::RenPy || m_activeEngineProfile.family == engine::RuntimeFamily::RenPy)
            && m_renPyBridge && m_renPyBridge->isConnected()) {
            sendRenPyBridge(QStringLiteral("/database/summary"), queryArgs, QStringLiteral("tool"));
            return;
        }
        if (!m_evidence.contains(QStringLiteral("target"))) m_evidence[QStringLiteral("state")] = QStringLiteral("read");
        completeTool(QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("available"), false},
            {QStringLiteral("mode"), mode},
            {QStringLiteral("message"), QStringLiteral("No pre-parsed game database is indexed for this engine; use runtime inspection tools.")}
        });
        return;
    }
    if (name == "capture_game_screenshot") {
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
            if (!self) return;
            self->m_screenshotWatchers.removeAll(QPointer<QFutureWatcher<QJsonObject>>(watcher));
            const QJsonObject payload = watcher->result();
            watcher->deleteLater();
            if (generation != self->m_generation || !self->active()) return;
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
            const CapturedFrame frame = capturer
                ? capturer(pid, maxWidth, 75)
                : captureGameWindowByPid(pid, maxWidth, 75);
            if (!frame.ok) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error"), frame.error},
                    {QStringLiteral("hint"), frame.hint},
                    {QStringLiteral("windowTitle"), frame.windowTitle}
                };
            }
            const QJsonObject meta{
                {QStringLiteral("ok"), true},
                {QStringLiteral("width"), frame.width},
                {QStringLiteral("height"), frame.height},
                {QStringLiteral("origWidth"), frame.origWidth},
                {QStringLiteral("origHeight"), frame.origHeight},
                {QStringLiteral("windowTitle"), frame.windowTitle},
                {QStringLiteral("method"), frame.method},
                {QStringLiteral("bytes"), int(frame.jpegBytes.size())}
            };
            const QJsonObject image{
                {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                {QStringLiteral("base64"), QString::fromLatin1(frame.jpegBytes.toBase64())}
            };
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("meta"), meta},
                {QStringLiteral("image"), image}
            };
        }));
        return;
    }
    if (name == "read_run_log") {
        // 服务商可能在报错里回显密钥或其末 8 位：先遮蔽已配置的密钥（Agent 与翻译密钥环）再按查询词过滤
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
        // 直接用 Task 44 的截断：完整内容本来就在运行日志里，不再写回（否则每读一次日志就复制一遍自己）
        completeTool({{"lines", QJsonArray::fromStringList(boundToolOutput(lines))}});
        return;
    }
    if (name == "set_settings") {
        // 密钥只能经密钥输入卡设置（用户决定）；"" = 删除密钥，走正常确认卡
        const auto changes = m_arguments.value("changes").toObject();
        for (const auto key : {"Settings/api_key", "Agent/api_key"}) {
            const auto value = changes.value(key);   // 只有 "" / null（删除）或不改可以走这里
            if (!value.isUndefined() && !value.isNull() && value != QJsonValue(QString())) { toolError("key-needs-input-card"); return; }
        }
    }
    if (name == "set_settings" || name == "launch_game") {
        if (confirmationKey(name, m_arguments) != m_repliedKey) {
            requestConfirmation(name == "launch_game" ? QJsonObject{{"tool", name}, {"game", m_appState.value("game").toObject().value("name")}}
                                                      : QJsonObject{{"tool", name}, {"changes", maskSecrets(m_arguments.value("changes"))}});
            return;
        }
        m_repliedKey.clear();
    }
    if (name == "set_deploy_options" || name == "set_translation" || name == "set_settings" || name == "launch_game") { applyAppTool(name); return; }
    if (dispatchMemoryTool(name)) return;
    const auto query = m_arguments.value("query").toString().trimmed();
    if (name == "get_capabilities" && !query.isEmpty()) {
        // 按命令名/前缀查（不区分大小写的部分匹配），返回命令与说明，默认最多 8 个；能力快照已在手，不打 Bridge
        const int limit = m_arguments.value("limit").toInt() > 0 ? m_arguments.value("limit").toInt() : 8;
        QStringList matches; int total = 0;
        for (const auto &console : m_requestCaps.value("gameConsoles").toArray())
            for (const auto &item : console.toObject().value("commands").toArray()) {
                const auto command = item.toObject(); const auto commandName = command.value("name").toString();
                if (!commandName.contains(query, Qt::CaseInsensitive) || ++total > limit) continue;
                const auto description = command.value("description").toString();
                matches << QStringLiteral("%1: %2%3").arg(console.toObject().value("consoleId").toString(), commandName,
                    description.isEmpty() ? QString() : QStringLiteral(" — ") + description);
            }
        completeTool({{"query", query}, {"total", total}, {"commands", boundedForModel(matches, QStringLiteral("命令查询"))}});
        return;
    }
    if (name == "get_capabilities" && m_capabilitiesFetched && !m_requestCaps.isEmpty()) {
        // 同一会话已拉取过能力快照：O(1) 直接返回缓存并附带提示，不再重复打 Bridge HTTP
        QJsonObject cached = m_requestCaps;
        cached[QStringLiteral("cached")] = true;
        cached[QStringLiteral("note")] = QStringLiteral("Capabilities were already fetched in this session and are already in the system prompt; do not call get_capabilities again without a query.");
        completeTool(cached);
        return;
    }
    if (name == "find_objects" || name == "search_values") {
        // offset 非非负整数按 0；发往 Bridge 的参数不带 offset。offset>0 且查询未变时直接切缓存快照，offset 0 总是重新查询
        const auto raw = m_arguments.take("offset");
        const double value = raw.toDouble(-1);
        m_findOffset = raw.isDouble() && value >= 0 && value == std::floor(value) && value < 2147483647 ? int(value) : 0;
        const auto key = pagedKey(name, m_arguments);
        if (m_findOffset > 0 && !m_findKey.isEmpty() && key == m_findKey) { completeTool(findPage(m_findOffset)); return; }
    }
    if (name == "read_playdata" || name == "send_game_command") {
        const auto key = name == "read_playdata" ? QString("providerId") : QString("consoleId");
        const auto entries = m_requestCaps.value(name == "read_playdata" ? "playDataProviders" : "gameConsoles").toArray();
        const auto id = m_arguments.value(key).toString();
        bool observed = false;
        for (const auto &item : entries) if (!id.isEmpty() && item.toObject().value(key).toString() == id) observed = true;
        if (!observed) { toolError("entry-not-observed"); return; }
    }
    const auto objectId = m_arguments.value("objectId").toString();
    // 开启钩子同 invoke 只认本任务 inspect 过的方法；取消钩子只凭 methodId（可跨任务，取自 list_hooks）
    const bool hookOn = name == "set_method_hook" && m_arguments.value("enabled").toBool();
    if (name == "inspect_object" || name == "read_member" || name == "write_member" || name == "invoke_method" || hookOn) {
        if (objectId.isEmpty() || !m_observedObjects.contains(objectId)) {
            toolError("target-not-observed", "not-executed", m_releasedObjects.contains(objectId)
                ? QJsonObject{{"hint", QStringLiteral("This objectId came from an earlier request and has been released. Find the object again with find_objects in this request.")}} : QJsonObject{});
            return;
        }
    }
    if (name == "write_member" || name == "invoke_method" || hookOn) {
        if (!m_inspections.contains(objectId)) { toolError("target-inspection-required"); return; }
    }
    if (name == "write_member") {
        const auto operation = m_arguments["operation"].toString("set");
        if (operation != "set" && operation != "add" || !m_arguments["value"].isObject()) { toolError("invalid-write-contract"); return; }
        const auto object = m_arguments["objectId"].toString();
        const auto inspection = m_inspections.value(object);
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
            // 首步须在 inspect 中出现；只有单步路径要求可写，嵌套路径（transform→position→x）由 Bridge 校验末步（Ruling 30）
            const bool nested = path.size() > 1;
            bool allowed = false;
            for (const auto &member : inspection["members"].toArray()) if (member.toObject()["name"] == first && (nested || member.toObject()["writable"].toBool())) allowed = true;
            if (!allowed) { toolError("member-not-observed-or-readonly"); return; }
        }
        m_writeArguments = m_arguments; m_writeArguments["operation"] = operation; sendBridge("/objects/read", readArgs(), "prewrite"); return;
    }
    if (name == "get_demosaic_config" || name == "set_demosaic_config") {
        // 只认本工具在该游戏装的去马赛克模块（cfg 路径由模块表决定，模型给不出别的插件的 cfg）
        const auto wanted = m_arguments.value("module").toString();
        QJsonArray modules, installed;
        for (const auto &item : deployment::demosaicConfigs(m_gameDir)) {
            installed.append(item.toObject().value("module"));
            if (wanted.isEmpty() || item.toObject().value("module").toString() == wanted) modules.append(item);
        }
        const bool connected = !m_session.sessionId.isEmpty();
        if (name == "get_demosaic_config") {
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
            // 值的形状：数组按该键的分隔符拼起来（UUD 搜索词 "/"，其余 ","），数字 / 布尔用其 JSON 文本；对象与 null 没有对应的 cfg 文本
            const bool uud = it.key() == "General/Mozaic search strings";
            QString value;
            if (it.value().isArray()) {
                QStringList items;
                for (const auto &item : it.value().toArray()) items << item.toVariant().toString();
                value = items.join(uud ? "/" : ",");
            } else if (it.value().isBool() || it.value().isDouble()) value = QString::fromUtf8(QJsonDocument(QJsonArray{it.value()}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
            else if (it.value().isString()) value = it.value().toString();
            else {
                toolError("value-must-be-text", "not-executed", {{"key", it.key()},
                    {"hint", QStringLiteral("Give each setting's full new value as text (a number or true/false also works; a keyword list may be an array of strings), e.g. {\"%1\":\"%2\"}.")
                        .arg(it.key(), uud ? QStringLiteral("mozaic/mosaic/censor") : QStringLiteral("mosaic,censored"))}});
                return;
            }
            // cfg 里已有键表时，表里没有的键不写（拼错的键在 BepInEx 里只会成为孤立行），如实列进 ignored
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
        if (confirmationKey(name, m_arguments) != m_repliedKey) { requestConfirmation({{"tool", name}, {"module", module.value("module")}, {"changes", rows}}); return; }
        m_repliedKey.clear(); applyDemosaicConfig(); return;
    }
    if (name == "set_demosaic_modules") {
        // 只保留本运行时可选模块；确认卡与回复授权都按过滤后的参数计算
        const auto known = deployment::demosaicModules(m_session.runtime == "il2cpp");
        QJsonArray modules, dropped;   // dropped：本运行时没有的名字，写进工具结果告诉模型
        for (const auto &item : m_arguments.value("modules").toArray()) (known.contains(item.toString()) ? modules : dropped).append(item);
        m_arguments["modules"] = modules; m_arguments["dropped"] = dropped;
        if (confirmationKey(name, m_arguments) != m_repliedKey) { requestConfirmation({{"tool", name}, {"modules", modules}}); return; }
        m_repliedKey.clear(); saveDemosaicModules(); return;
    }
    if (name == "inspect_demosaic_scene") {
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
        sendBridge("/mosaic/inspect", args, "mosaic-inspect");
        return;
    }
    if (name == "apply_demosaic_live") {
        const bool revert = m_arguments.value("revert").toBool();
        if (!revert) {
            const auto actions = m_arguments.value("actions").toArray();
            if (actions.isEmpty()) { toolError("actions-required"); return; }
            for (const auto &item : actions) {
                const auto a = item.toObject();
                const auto mode = a.value("mode").toString().trimmed().toLower();
                const auto id = a.value("objectId").toString();
                const bool webDirectId = (m_turnBackend == ActiveBackend::WebCdp)
                    && ((mode == QLatin1String("set-switch") && a.value("switchId").toInt(0) > 0)
                        || (mode == QLatin1String("hide-picture") && a.value("pictureId").toInt(0) > 0));
                if (!webDirectId && (id.isEmpty() || !m_observedObjects.contains(id))) {
                    QJsonObject extra;
                    if (m_turnBackend != ActiveBackend::Unity) {
                        extra["hint"] = QStringLiteral("Run find_mosaic_candidates or query_game_database again in this request.");
                    } else if (m_releasedObjects.contains(id)) {
                        extra["hint"] = QStringLiteral("This objectId came from an earlier request and has been released. Run inspect_demosaic_scene again in this request.");
                    }
                    toolError("target-not-observed", "not-executed", extra);
                    return;
                }
            }
        }
        if (confirmationKey(name, m_arguments) != m_repliedKey) {
            QJsonObject summary{{"tool", name}};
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
        m_repliedKey.clear();
        sendBridge(revert ? QStringLiteral("/mosaic/revert") : QStringLiteral("/mosaic/apply"), m_arguments, revert ? QStringLiteral("command") : QStringLiteral("mosaic-apply"));
        return;
    }
    if (name == "inspect_player_and_world") {
        sendBridge(QStringLiteral("/world/inspect"), m_arguments, QStringLiteral("world-inspect"));
        return;
    }
    if (name == "inspect_game_progression") {
        sendBridge(QStringLiteral("/progression/inspect"), m_arguments, QStringLiteral("progression-inspect"));
        return;
    }
    if (name == "inspect_game_code") {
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
            if (!isIl2Cpp) {
                sendBridge(QStringLiteral("/code/inspect"), m_arguments, QStringLiteral("code-inspect"));
                return;
            }
            const int limit = m_arguments.value("limit").toInt() > 0 ? m_arguments.value("limit").toInt() : 25;
            const int offset = qMax(0, m_arguments.value("offset").toInt());
            if (m_requestCaps.value("types.search").toObject().value("status").toString() == "available") {
                sendBridge(QStringLiteral("/types/search"), QJsonObject{{"query", q}, {"offset", offset}}, QStringLiteral("code-inspect-il2cpp-refs"));
                return;
            }
            const auto meta = hostinspect::searchIl2CppMetadataStrings(m_gameDir, q, limit, offset);
            if (!m_evidence.contains("target")) m_evidence["state"] = "read";
            completeTool(QJsonObject{
                {"mode", "find_refs"},
                {"runtime", "il2cpp"},
                {"query", q},
                {"metadataStrings", meta},
                {"types", QJsonArray{}}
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
            {"mode", "read_method"},
            {"runtime", "il2cpp"},
            {"ilAvailable", false},
            {"type", typeName},
            {"method", m_arguments.value("method").toString().trimmed()},
            {"types", QJsonArray{}},
            {"note", QStringLiteral("Native IL2CPP builds compile C# to native code and do not contain managed IL bodies. Use inspect_game_code with mode \"find_refs\" (global-metadata.dat string literals) or inspect_game_progression to trace conditions and state.")}
        });
        return;
    }
    if (name == "apply_game_cheats") {
        const auto actions = m_arguments.value("actions").toArray();
        if (actions.isEmpty()) { toolError("cheat-actions-required"); return; }
        for (const auto &item : actions) {
            const auto action = item.toObject();
            const auto actionType = action.value("type").toString(action.value("mode").toString()).trimmed().toLower();
            const auto id = action.value("objectId").toString();
            const bool enabled = action.contains("enabled") ? action.value("enabled").toBool(true) : true;
            const bool isUnityBackend = (m_turnBackend == ActiveBackend::Unity);
            if (!isUnityBackend) {
                const bool webNoclipOk = (m_turnBackend == ActiveBackend::WebCdp
                    && m_requestCaps.value(QStringLiteral("adapter")).toString() == QLatin1String("rpgmaker"));
                const bool supported = actionType == QLatin1String("batch-write")
                    || actionType == QLatin1String("freeze")
                    || actionType == QLatin1String("unfreeze")
                    || actionType == QLatin1String("clear-all")
                    || (actionType == QLatin1String("noclip") && webNoclipOk);
                if (!supported) {
                    toolError(QStringLiteral("unsupported-cheat-action"), QStringLiteral("not-executed"), QJsonObject{
                        {QStringLiteral("actionType"), actionType},
                        {QStringLiteral("backend"), m_turnBackend == ActiveBackend::WebCdp ? QStringLiteral("web-cdp") : QStringLiteral("renpy")}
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
        if (confirmationKey(name, m_arguments) != m_repliedKey) {
            requestConfirmation({{"tool", name}, {"actions", actions}, {"count", actions.size()}});
            return;
        }
        m_repliedKey.clear();
        sendBridge(QStringLiteral("/cheats/apply"), m_arguments, QStringLiteral("cheats-apply"));
        return;
    }
    const auto route = routeFor(name);
    const bool hook = name == "set_method_hook";
    if (name == "set_game_speed") {
        const double rawMult = m_arguments.value(QStringLiteral("multiplier")).toDouble(-1.0);
        if (!m_arguments.value(QStringLiteral("multiplier")).isDouble() || !std::isfinite(rawMult) || rawMult <= 0.0) {
            toolError(QStringLiteral("invalid-multiplier"), QStringLiteral("not-executed"), QJsonObject{
                {QStringLiteral("hint"), QStringLiteral("set_game_speed requires a positive finite numeric multiplier, e.g. {\"multiplier\":2.0}.")}
            });
            return;
        }
    }
    if (name == "invoke_method" || name == "send_game_command" || name == "set_game_speed" || hook) {
        if (confirmationKey(name, m_arguments) != m_repliedKey) {
            QJsonObject summary{{"tool", name}};
            if (name == "invoke_method" || hook) {
                const auto methodId = m_arguments.value("methodId").toString();
                QString methodName = methodId;
                summary["targetType"] = shortTypeName(m_inspections.value(m_arguments.value("objectId").toString()).value("type").toString());
                for (const auto &item : m_inspections.value(m_arguments.value("objectId").toString()).value("methods").toArray())
                    if (item.toObject().value("methodId").toString() == methodId) {
                        methodName = item.toObject().value("name").toString(methodId);
                        // 钩子作用于声明类型的所有对象：卡片显示方法所属类型（可能是基类），不是被查看的子类
                        if (hook && item.toObject().contains("declaringType")) summary["targetType"] = shortTypeName(item.toObject().value("declaringType").toString());
                    }
                for (const auto &item : m_hooks)   // 取消拦截可能没有本任务的 inspect：用活动钩子列表里的名字
                    if (item.toObject().value("methodId").toString() == methodId) {
                        methodName = item.toObject().value("name").toString(methodId);
                        summary["targetType"] = shortTypeName(item.toObject().value("declaringType").toString());
                    }
                summary["methodName"] = methodName;
                if (hook) summary["enabled"] = m_arguments.value("enabled").toBool();
                else summary["arguments"] = m_arguments.value("arguments");
            } else if (name == "set_game_speed") summary["multiplier"] = m_arguments.value("multiplier");
            else summary["cmd"] = m_arguments.value("cmd");
            requestConfirmation(summary); return;
        }
        m_repliedKey.clear();
    }
    if (name == "set_game_speed" && m_turnBackend == ActiveBackend::None) {
        m_stage = QStringLiteral("command");
        setState(QStringLiteral("reading"));
        applyAppTool(QStringLiteral("set_game_speed"));
        return;
    }
    sendBridge(route, m_arguments, name == "invoke_method" || hook ? "invoke" : name == "send_game_command" || name == "set_game_speed" ? "command" : "tool");
}
