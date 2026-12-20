#include "detail/UnityAgentControllerInternal.h"

namespace unity_agent_detail {

// inspect 结果 type 的短名：去掉程序集（首个逗号之后）与命名空间（最后一个点之前）
QString shortTypeName(const QString &type)
{
    const auto name = type.section(',', 0, 0).trimmed();
    return name.mid(name.lastIndexOf('.') + 1);
}

// find_objects 与 search_values 共用一个分页缓存槽（Ruling 29）；键区分工具与查询参数
QString pagedKey(const QString &tool, const QJsonObject &args)
{
    return tool == "search_values" ? QStringLiteral("values\n%1\n%2").arg(args.value("text").toString(), args.value("searchId").toString())
                                   : args.value("type").toString() + QLatin1Char('\n') + args.value("name").toString();
}

// ask_user 问题示例：按界面语言（即回复语言）给出，参数说明与修正提示共用
QString questionExample(int lang)
{
    return lang == 1 ? QStringLiteral("你说的是存档里的金币（1200），还是商店代币（35）？") : QStringLiteral("Do you mean the gold in your save (1200) or the shop tokens (35)?");
}

QString actionableHint(const QString &error, const QString &tool, int lang)
{
    if (error == "query-required") return tool == "inspect_game_code"
        ? QStringLiteral("inspect_game_code with mode \"find_refs\" requires a non-empty query keyword, e.g. {\"mode\":\"find_refs\",\"query\":\"isKekkon\"}.")
        : QStringLiteral("search_types arguments are missing query. Provide one focused keyword (English, Japanese kanji/kana, or Romaji), e.g. {\"query\":\"Gold\"} or {\"query\":\"koukando\"}.");
    if (error == "invalid-code-inspect-mode") return QStringLiteral("inspect_game_code mode must be \"find_refs\" or \"read_method\".");
    if (error == "type-required") return QStringLiteral("inspect_game_code with mode \"read_method\" requires a non-empty type name, e.g. {\"mode\":\"read_method\",\"type\":\"InventoryManager\",\"method\":\"ItemUse\"}.");
    if (error == "method-required") return QStringLiteral("inspect_game_code with mode \"read_method\" requires a non-empty method name, e.g. {\"mode\":\"read_method\",\"type\":\"InventoryManager\",\"method\":\"ItemUse\"}.");
    if (error == "type-not-found") return QStringLiteral("Target type was not found in loaded game assemblies. Call search_types or inspect_game_code(mode=\"find_refs\") first to confirm the exact type name.");
    if (error == "method-not-found") return QStringLiteral("Target method was not found on that type. Call inspect_game_code(mode=\"find_refs\") or search_types to confirm the method name.");
    if (error == "method-has-no-il-body") return QStringLiteral("This method is abstract, extern, or has no managed IL body to inspect. Pick a concrete implementing method or use inspect_game_code with mode \"find_refs\" instead.");
    if (error == "question-required") return QStringLiteral("ask_user needs a non-empty string argument question, written in the reply language, e.g. {\"question\":\"%1\"}.").arg(questionExample(lang));
    if (error == "invalid-tool-arguments") return QStringLiteral("arguments must be a valid JSON object string, e.g. {} or {\"query\":\"Gold\"}. Fix it and call again.");
    if (error == "target-not-observed") return QStringLiteral("This objectId was not returned by a discovery or read in this session. Find the object with find_objects first and use only the objectIds it returns.");
    if (error == "target-inspection-required") return QStringLiteral("Call inspect_object on this object to see its members before writing.");
    if (error == "member-not-observed-or-readonly") return QStringLiteral("The target member was not confirmed writable in the inspect result, so it cannot be written. Call inspect_object first to confirm the member and whether it is writable.");
    if (error == "invalid-write-contract") return QStringLiteral("write_member needs operation set or add, and value must be one of {\"text\":…} / {\"null\":true} / {\"objectId\":…}.");
    if (error == "collection-entry-not-observed") return QStringLiteral("The first step of a collection path must be a key or index that appeared in the inspect result.");
    if (error == "entry-not-observed") return QStringLiteral("This providerId/consoleId is not in this session's capability list. Use an id from the capability list.");
    if (error == "hook-failed") return QStringLiteral("This method cannot be intercepted (Harmony patching failed). Do not retry the same method; use another way, such as changing the related value with write_member.");
    if (error == "game-method-required") return QStringLiteral("Only the game's own methods can be intercepted, not engine methods such as SetActive. Pick a method with a clear purpose on a game type, or use write_member instead.");
    if (error == "key-needs-input-card") return QStringLiteral("Call request_key_input; never ask the user to paste a key in chat.");
    if (error == "demosaic-module-not-installed") return QStringLiteral("Pass one module name from get_demosaic_config's modules (listed in installed). Only demosaic modules anonGameTools installed in this game can be changed; other plugins' configs cannot.");
    if (error == "eikanya-not-running" || error == "eikanya-not-loaded") return QStringLiteral("Eikanya Demosaic is not running in this game. Use find_mosaic_candidates and get_demosaic_config's log instead.");
    if (error == "actions-required") return QStringLiteral("apply_demosaic_live needs a non-empty actions array or {\"revert\":true}.");
    if (error == "nothing-to-revert" || error == "batch-not-found") return QStringLiteral("There is no matching live demosaic batch in the current session undo stack.");
    if (error == "query-or-value-required") return QStringLiteral("find_game_stat needs at least one of category, query, currentValue, or previousSearchId.");
    if (error == "search-id-not-found") return QStringLiteral("This previousSearchId was not found in the current session. Run a fresh find_game_stat search without previousSearchId.");
    if (error == "cheat-actions-required") return QStringLiteral("apply_game_cheats needs a non-empty actions array.");
    if (error == "unsupported-cheat-action") return QStringLiteral("This apply_game_cheats action type is not supported by the active game backend. Use batch-write, freeze, unfreeze, or clear-all (plus noclip on RPG Maker Web CDP).");
    if (error == "no-teleport-history") return QStringLiteral("There is no previous teleport position in this session to return to.");
    if (error == "unsupported-return-type") return QStringLiteral("Constant return-value hooks only support bool, int, float, double, and string return types; omit returnValue to skip with default return.");
    if (error == "freeze-mode-requires-numeric") return QStringLiteral("Freeze modes min and max require a numeric field; use mode exact for non-numeric values.");
    if (error == "mem-not-attached") return QStringLiteral("No target process is attached yet. Call mem_attach_game with action \"list\" or \"attach\" first.");
    if (error == "invalid-mem-action") return QStringLiteral("Provide a valid action for this memory tool and retry.");
    if (error == "mem-targets-required") return QStringLiteral("mem_apply_value_cheat with set/freeze/unfreeze requires a non-empty targets array with valid hex addresses.");
    if (error == "stale-memory-target" || error == "stale-tagged-slot") return QStringLiteral("One or more target addresses failed live pre-read or no longer hold a valid V8 Smi / Ruby Fixnum (likely relocated by GC into a pointer). Run mem_locate_value(action=\"narrow\") or start a fresh scan and only pass verified live addresses.");
    if (error == "invalid-address") return QStringLiteral("Pass a valid memory address as a hex string copied from mem_locate_value, mem_inspect_memory, or mem_analyze_value_writer, e.g. \"0x7FF612340000\".");
    if (error == "pid-or-filter-required") return QStringLiteral("mem_attach_game with action \"attach\" requires either pid or name_filter.");
    if (error == "invalid-patch-action") return QStringLiteral("mem_apply_code_patch requires action: nop_instruction, custom_asm, revert_patch, revert_all, or list_patches.");
    if (error == "patch-not-found") return QStringLiteral("That patch_id is not active; call mem_apply_code_patch with action \"list_patches\" to see active patch IDs.");
    if (error == "patch-bytes-changed") return QStringLiteral("Live code bytes at that patch address changed externally or the page was remapped; revert was skipped to avoid corrupting unrelated code.");
    if (error == "address-already-patched") return QStringLiteral("An active code patch already overlaps this address; revert that patch_id first before patching here again.");
    if (error == "asm-assemble-failed") return QStringLiteral("Check the Intel x86/x64 assembly syntax in asm_code (separate multiple instructions with ';' or newline) and match the target architecture.");
    if (error == "debug-attach-failed") return QStringLiteral("Could not attach hardware breakpoint debugger to this process (another debugger may be attached or target requires administrator privileges).");
    if (error == "tool-not-allowed") return QStringLiteral("Tool %1 is not in the available tool list for this request; do not call it.").arg(tool);
    if (error == "discovery-cancelled") return QStringLiteral("The broad bridge scan timed out before completing. Do NOT blindly repeat the same broad search_values or discovery call — narrow by specific type/member with find_game_stat or search_types, or use mem_attach_game + mem_locate_value with an on-screen number.");
    return {};
}

QString errorIn(const QJsonObject &envelope)
{
    const QString top = envelope.value(QStringLiteral("error")).toString();
    if (!top.isEmpty()) return top;
    return envelope.value(QStringLiteral("result")).toObject().value(QStringLiteral("error")).toString();
}

} // namespace unity_agent_detail

using namespace unity_agent_detail;

QStringList boundToolOutput(const QStringList &output)
{
    return agt::agent::BoundedOutputMiddleware::boundOutput(output);
}

UnityAgentController::UnityAgentController(QObject *parent)
    : QObject(parent)
    , m_appHostBackend(&m_host)
    , m_middlewares(agt::agent::createDefaultAgentMiddlewares())
{
    agt::agent::ToolRegistry::ensurePresentationBridge();
    m_deltaTimer.setSingleShot(true); m_deltaTimer.setInterval(50);
    connect(&m_deltaTimer, &QTimer::timeout, this, [this] {
        const auto visible = llm::visibleText(m_streamText);
        if (!visible.trimmed().isEmpty()) m_emittedVisibleDelta = true;
        emit assistantDelta(visible);
    });
    m_streamDeadlineTimer.setSingleShot(true);
    connect(&m_streamDeadlineTimer, &QTimer::timeout, this, [this] {
        if (!active() || !m_modelReply) return;
        m_streamTimedOut = true;
        LogManager::instance().addLog(m_lang == 1
            ? QStringLiteral("[Agent] 模型响应总耗时超出上限，主动中止并进入重试/收口。")
            : QStringLiteral("[Agent] Model response exceeded total deadline; aborting request."));
        m_modelReply->abort();
    });
}

UnityAgentController::~UnityAgentController()
{
    shutdownSync();
}

void UnityAgentController::setAppHost(AgentAppHost host)
{
    m_host = std::move(host);
    m_memoryEngine = m_host.memoryEngine;
    m_memoryBackend.setEngine(m_memoryEngine.data());
    m_appHostBackend.setHost(&m_host);
}

void UnityAgentController::setMemoryEngine(MemoryCheatEngine *engine)
{
    m_host.memoryEngine = engine;
    m_memoryEngine = engine;
    m_memoryBackend.setEngine(engine);
}

void UnityAgentController::setGameDatabase(std::shared_ptr<const gamedata::GameDatabase> db)
{
    m_gameDatabase = std::move(db);
    m_gameDbBackend.setDatabase(m_gameDatabase);
}

void UnityAgentController::shutdownSync()
{
    ++m_generation;
    if (m_memAnalyzeCancel) {
        m_memAnalyzeCancel->store(true, std::memory_order_relaxed);
    }
    if (m_memAnalyzeWatcher) {
        disconnect(m_memAnalyzeWatcher, nullptr, this, nullptr);
        if (m_memAnalyzeWatcher->isRunning()) {
            m_memAnalyzeWatcher->waitForFinished();
        }
    }
    m_memAnalyzeCancel.reset();
    for (const auto &watcher : std::as_const(m_screenshotWatchers)) {
        if (!watcher) continue;
        disconnect(watcher, nullptr, this, nullptr);
        if (watcher->isRunning()) {
            watcher->waitForFinished();
        }
        watcher->deleteLater();
    }
    m_screenshotWatchers.clear();
    for (const auto &watcher : std::as_const(m_asyncToolWatchers)) {
        if (!watcher) continue;
        disconnect(watcher, nullptr, this, nullptr);
        if (watcher->isRunning()) {
            watcher->waitForFinished();
        }
        watcher->deleteLater();
    }
    m_asyncToolWatchers.clear();
}

void UnityAgentController::runAsyncTool(std::function<QJsonObject()> work,
                                        std::function<void(const QJsonObject &result)> onFinished)
{
    const quint64 generation = m_generation;
    const QJsonValue callId = m_call.value(QStringLiteral("id"));
    auto *watcher = new QFutureWatcher<QJsonObject>(this);
    m_asyncToolWatchers.append(watcher);
    connect(watcher, &QFutureWatcher<QJsonObject>::finished, this,
            [self = QPointer<UnityAgentController>(this), watcher, generation, callId, onFinished = std::move(onFinished)]() {
                if (!self) {
                    watcher->deleteLater();
                    return;
                }
                self->m_asyncToolWatchers.removeAll(watcher);
                const QJsonObject res = watcher->result();
                watcher->deleteLater();
                if (generation != self->m_generation || callId != self->m_call.value(QStringLiteral("id")) || !self->active()) {
                    return;
                }
                if (!self->sameSession()) {
                    self->fail(QStringLiteral("session-changed"));
                    return;
                }
                if (onFinished) onFinished(res);
            });
    watcher->setFuture(QtConcurrent::run(std::move(work)));
}

bool UnityAgentController::configure(const QString &address, const QString &key, const QString &model,
                                     int contextWindow, double temperature, int timeoutMs, bool sendTemperature,
                                     llm::ApiFormat format, bool stream, bool vision)
{
    const bool switched = address.trimmed() != m_settings.address || model.trimmed() != m_settings.model || format != m_settings.format;
    m_settings = {address.trimmed(), key, model.trimmed(), contextWindow, temperature, qMax(0, timeoutMs), sendTemperature, format, stream, vision};
    if (switched) { m_mwState.compactionFailures = 0; m_mwState.autoCompaction = true; }
    return switched;
}

void UnityAgentController::setReasoningEffort(const QString &reasoningEffort)
{
    m_reasoningEffort = llm::normalizeReasoningEffort(reasoningEffort);
}

void UnityAgentController::bindBridge(agt::spi::IGameBridge *bridge, const QJsonObject &capabilities)
{
    const QString nextKey = bridge ? bridge->bridgeKey() : QString();
    const bool isUnity = (nextKey == QLatin1String("unity"));
    const QString nextSessionId = bridge ? bridge->session().sessionId : QString();

    if (m_bridge != bridge || (isUnity && nextSessionId != m_session.sessionId)) {
        if (active() && !m_session.sessionId.isEmpty()) cancel();
        m_hooks = {};
        m_releasedObjects.clear();
        m_capabilitiesFetched = false;
        m_capsSessionKey.clear();
        if (!active()) m_session = {};
    }
    if (m_bridge) {
        disconnect(m_bridge, nullptr, this, nullptr);
    }
    m_bridge = bridge;
    if (!bridge) {
        m_capabilities = {};
        return;
    }

    if (isUnity) {
        m_capabilities = capabilities;
        connect(bridge, &agt::spi::IGameBridge::sessionChanged, this, [this] {
            if (active() && !m_session.sessionId.isEmpty()) cancel();
        });
        connect(bridge, &agt::spi::IGameBridge::rpcCompleted, this,
                [this](const QString &id, const QString &path, const agt::spi::BridgeRpcEnvelope &env) {
                    handleBridge(id, path, env.toJson());
                });
        connect(bridge, &agt::spi::IGameBridge::rpcFailed, this, [this](const QString &id, const QString &, const QString &error) {
            if (id != m_bridgeId || !active()) return;
            if (m_stage == "write") { m_uncertainRequest = id; m_evidence["state"] = "unknown"; sendBridge("/requests/status", {{"requestId", id}}, "status"); return; }
            if (m_stage == "demosaic-set") { m_bridgeId.clear(); completeDemosaicConfig({}, "unknown", error); return; }
            if (m_stage == "demosaic-get") { m_bridgeId.clear(); completeTool(m_demosaic); return; }
            const bool isReadOnlyDiscovery = m_stage == QLatin1String("tool")
                || m_stage == QLatin1String("mosaic-inspect")
                || m_stage == QLatin1String("world-inspect")
                || m_stage == QLatin1String("progression-inspect")
                || m_stage == QLatin1String("code-inspect")
                || m_stage == QLatin1String("code-inspect-il2cpp-refs")
                || m_stage == QLatin1String("code-inspect-il2cpp-method");
            const bool isTimeout = error.contains(QLatin1String("timed out"), Qt::CaseInsensitive)
                || error.contains(QLatin1String("timeout"), Qt::CaseInsensitive);
            if (isReadOnlyDiscovery && isTimeout && sameSession()) {
                m_bridgeId.clear();
                const QString toolName = m_call.value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString();
                QJsonObject extra{
                    {QStringLiteral("retryable"), true},
                    {QStringLiteral("hint"), QStringLiteral("Bridge scan timed out. Narrow the search with a more specific query, category, or currentValue.")}
                };
                if (!toolName.isEmpty()) extra[QStringLiteral("tool")] = toolName;
                toolError(error, QStringLiteral("timeout"), extra);
                return;
            }
            fail(error, m_stage == "verify" || m_stage == "invoke" || m_stage == "command" || m_stage == "mosaic-apply" || m_stage == "cheats-apply" ? "unknown" : "failed");
        });
        return;
    }

    if (nextKey == QLatin1String("web-cdp") || nextKey == QLatin1String("renpy")) {
        const auto kind = (nextKey == QLatin1String("web-cdp"))
            ? agt::agent::GameBackendKind::WebCdp
            : agt::agent::GameBackendKind::RenPy;
        connect(bridge, &agt::spi::IGameBridge::connectedChanged, this, [this, kind, bridge](bool connected) {
            if (connected) {
                m_capabilities = agt::agent::normalizeBackendCapabilities(kind, bridge->capabilities().raw);
                m_capabilitiesFetched = false;
                m_capsSessionKey.clear();
            } else {
                if (active() && turnBackendKind() == kind) {
                    cancel();
                }
                m_capabilities = {};
                m_capabilitiesFetched = false;
                m_capsSessionKey.clear();
            }
        });
        if (bridge->isConnected()) {
            const QJsonObject raw = capabilities.isEmpty() ? bridge->capabilities().raw : capabilities;
            m_capabilities = agt::agent::normalizeBackendCapabilities(kind, raw);
        } else {
            m_capabilities = {};
        }
        return;
    }

    m_capabilities = capabilities;
}

void UnityAgentController::setCapabilities(const QJsonObject &capabilities) { m_capabilities = capabilities; }

void UnityAgentController::setActiveEngineProfile(const engine::EngineProfile &profile, qint64 pid)
{
    auto hasRunningAsyncMemoryWork = [this]() {
        if (m_memAnalyzeWatcher && m_memAnalyzeWatcher->isRunning()) return true;
        for (const auto &w : std::as_const(m_asyncToolWatchers)) {
            if (w && w->isRunning()) return true;
        }
        return false;
    };

    if ((!profile.isValid() || pid <= 0 || profile.family != engine::RuntimeFamily::NativeMemory || pid != m_activeEnginePid)
        && m_preAttachedPid > 0) {
        if (m_memoryEngine && m_memoryEngine->isAttached()
            && m_memoryEngine->attachedProcess().pid == m_preAttachedPid) {
            if (active() && (m_stage == QLatin1String("mem-analyze") || turnBackendKind() == agt::agent::GameBackendKind::None)) {
                cancel();
            }
            if (hasRunningAsyncMemoryWork()) {
                shutdownSync();
            }
            m_memoryEngine->detach();
        }
        m_preAttachedPid = 0;
    }

    m_activeEngineProfile = profile;
    m_activeEnginePid = pid;

    if (profile.family == engine::RuntimeFamily::NativeMemory && pid > 0 && m_memoryEngine) {
        if (hasRunningAsyncMemoryWork()) {
            shutdownSync();
        }
        qint64 targetPid = pid;
        const qint64 rendererPid = m_memoryEngine->resolveRecommendedRendererPid(pid);
        if (rendererPid > 0) targetPid = rendererPid;
        const QString hintOverride = engine::kindToHintString(profile.kind);
        QString err;
        if (m_memoryEngine->attach(targetPid, &err, hintOverride)) {
            m_preAttachedPid = m_memoryEngine->attachedProcess().pid;
            LogManager::instance().addLog(
                QStringLiteral("[Agent] Pre-attached native memory target PID %1 (%2, engine=%3)")
                    .arg(m_preAttachedPid)
                    .arg(m_memoryEngine->attachedProcess().name, m_memoryEngine->attachedProcess().engineHint));
        } else if (!err.isEmpty()) {
            LogManager::instance().addLog(
                QStringLiteral("[Agent] Native memory pre-attach failed for PID %1: %2").arg(targetPid).arg(err.toHtmlEscaped()));
        }
    }
}

agt::agent::GameBackendKind UnityAgentController::turnBackendKind() const
{
    return m_turnBackend ? m_turnBackend->kind() : agt::agent::GameBackendKind::None;
}

bool UnityAgentController::sameSession() const
{
    if (m_turnBackend) {
        return m_turnBackend->matchesSession(m_session);
    }
    return m_session.sessionId.isEmpty();
}

bool UnityAgentController::active() const
{
    return !m_taskId.isEmpty() && m_state != "completed" && m_state != "failed" && m_state != "cancelled" && m_state != "unknown";
}

void UnityAgentController::emitWorkEvent(QJsonObject event)
{
    const QString tool = event.value(QStringLiteral("tool")).toString();
    if (!tool.isEmpty()) {
        const auto meta = agt::agent::ToolRegistry::instance().resolveDisplayMeta(tool);
        if (!meta.zh.isEmpty()) event[QStringLiteral("toolLabelZh")] = meta.zh;
        if (!meta.en.isEmpty()) event[QStringLiteral("toolLabelEn")] = meta.en;
    }
    emit workEvent(event);
}

void UnityAgentController::emitConfirmationSummary(QJsonObject summary)
{
    const QString tool = summary.value(QStringLiteral("tool")).toString();
    const auto meta = agt::agent::ToolRegistry::instance().resolveDisplayMeta(tool, summary);
    const QString zh = meta.confirmZh.isEmpty() ? QStringLiteral("确认修改") : meta.confirmZh;
    const QString en = meta.confirmEn.isEmpty() ? QStringLiteral("Confirm change") : meta.confirmEn;
    summary[QStringLiteral("confirmTitleZh")] = zh;
    summary[QStringLiteral("confirmTitleEn")] = en;
    summary[QStringLiteral("confirmTitle")] = (m_lang == 1) ? zh : en;
    emit confirmationRequired(summary);
}

void UnityAgentController::cancel(const QString &id) { if (id == m_taskId) cancel(); }

void UnityAgentController::cancel()
{
    const bool wasActive = active(); ++m_generation;
    auto reply = m_modelReply; m_modelReply = nullptr;
    if (reply) reply->abort();
    if (m_memAnalyzeCancel) m_memAnalyzeCancel->store(true, std::memory_order_relaxed);
    m_deltaTimer.stop();
    m_streamDeadlineTimer.stop();
    m_streamTimedOut = false;
    m_networkRetries = 0;
    m_streamText.clear();
    m_emittedVisibleDelta = false;
    m_mwState.overflowCompactionRecordedFail = false;
    if (m_turnBackend && !m_bridgeId.isEmpty()) m_turnBackend->cancelPending(m_bridgeId);
    else if (m_bridge && !m_bridgeId.isEmpty()) m_bridge->cancelRequest(m_bridgeId);
    if (wasActive) {
        const auto uncertain = m_stage == "write" || m_stage == "verify" || m_stage == "invoke" || m_stage == "command" || m_stage == "mosaic-apply" || m_stage == "cheats-apply";
        m_evidence["state"] = uncertain ? "unknown" : "cancelled";
        closePendingTools(uncertain ? "unknown" : "cancelled", "cancelled-by-user");
        emit evidenceChanged(m_evidence);
        setState(uncertain ? "unknown" : "cancelled");
    }
    m_bridgeId.clear();
    m_pendingConfirmation = {}; m_mwState.pendingKey.clear(); clearRepliedKey();
    m_mwState.overflowCompactionRecordedFail = false;
    releaseTaskResources();
}

QString UnityAgentController::state(const QString &id) const { return id == m_taskId ? m_state : QString(); }

void UnityAgentController::setState(const QString &state)
{
    m_state = state; emit stateChanged(state);
    if (state == "completed" || state == "failed" || state == "cancelled" || state == "unknown") {
        retainTurn();
        if (state != "unknown") releaseTaskResources();
        emit finished();
    }
}

void UnityAgentController::fail(const QString &reason, const QString &state)
{
    m_deltaTimer.stop();
    m_streamDeadlineTimer.stop();
    m_streamTimedOut = false;
    m_networkRetries = 0;
    m_streamText.clear();
    m_emittedVisibleDelta = false;
    m_mwState.overflowCompactionRecordedFail = false;
    const bool preserveUnknown = state == "failed" && m_evidence.value("state") == "unknown";
    const QString finalState = preserveUnknown ? QStringLiteral("unknown") : state;
    m_evidence["error"] = reason; m_evidence["state"] = finalState;
    emitWorkEvent(QJsonObject{{"phase", "end"}, {"tool", m_call.value("function").toObject().value("name").toString()},
        {"state", finalState}, {"error", reason}});
    closePendingTools(finalState, reason);
    emit evidenceChanged(m_evidence); emit message(reason); setState(finalState);
}

void UnityAgentController::retainTurn()
{
    if (m_turnRetained) return;
    m_history = m_messages;
    m_turnRetained = true;
}

void UnityAgentController::appendMessage(const QJsonObject &msg)
{
    const bool synced = (m_messagesHeur.size() == int(m_messages.size()));
    m_messages.append(msg);
    if (synced) m_messagesHeur.append(msg);
    else m_messagesHeur.reset(m_messages);
}

int UnityAgentController::messagesHeur()
{
    if (m_messagesHeur.size() != int(m_messages.size()))
        m_messagesHeur.reset(m_messages);
    return m_messagesHeur.total();
}

void UnityAgentController::clearConversation()
{
    cancel(); m_history = {}; m_messages = {}; m_messagesHeur.clear(); m_session = {}; m_hooks = {}; m_releasedObjects.clear();
    m_capabilitiesFetched = false; m_capsSessionKey.clear();
    m_anchorUsage = -1;
    m_mwState.compactionFailures = 0;
    m_mwState.autoCompaction = true;
    m_mwState.overflowCompactionRecordedFail = false;
    m_mwState.resetProgressCounters(/*reenableNote=*/true);
    clearRepliedKey();
}

void UnityAgentController::closePendingTools(const QString &execution, const QString &reason)
{
    for (; m_callIndex < m_calls.size(); ++m_callIndex) {
        const auto call = m_calls[m_callIndex].toObject();
        if (call.value("id").toString().isEmpty()) continue;
        appendMessage(QJsonObject{{"role", "tool"}, {"tool_call_id", call.value("id")},
            {"content", QString::fromUtf8(QJsonDocument(QJsonObject{{"state", execution}, {"error", reason}}).toJson(QJsonDocument::Compact))}});
    }
}

QJsonObject UnityAgentController::findPage(int offset) const
{
    constexpr int pageSize = 20;
    const auto all = m_findResult["candidates"].toArray();
    QJsonArray page;
    for (int i = offset; i < all.size() && i < offset + pageSize; ++i) page.append(all[i]);
    QJsonObject out = m_findResult;
    out["candidates"] = page; out["total"] = int(all.size()); out["offset"] = offset; out["pageSize"] = pageSize;
    out["hasMore"] = offset + pageSize < all.size();
    return out;
}

void UnityAgentController::rememberReferences(const QJsonValue &value)
{
    if (value.isArray()) { for (const auto &item : value.toArray()) rememberReferences(item); return; }
    if (!value.isObject()) return;
    const auto object = value.toObject();
    const auto id = object.value("objectId").toString();
    if (!id.isEmpty()) m_observedObjects.insert(id);
    const auto snapshot = object.value("snapshotId").toString();
    if (!snapshot.isEmpty()) m_snapshots.insert(snapshot);
    for (auto it = object.begin(); it != object.end(); ++it) if (it.value().isObject() || it.value().isArray()) rememberReferences(it.value());
}

void UnityAgentController::releaseTaskResources()
{
    if (turnBackendKind() == agt::agent::GameBackendKind::Unity && m_turnBackend && !m_session.sessionId.isEmpty() && sameSession()) {
        m_turnBackend->releaseResources(m_observedObjects.values(), m_snapshots.values());
    }
    m_releasedObjects.unite(m_observedObjects);
    m_observedObjects.clear(); m_snapshots.clear(); m_inspections.clear();
}
