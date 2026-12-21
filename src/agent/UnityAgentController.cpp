#include "detail/UnityAgentControllerInternal.h"

namespace unity_agent_detail {

// inspect 结果 type 的短名：去掉程序集（首个逗号之后）与命名空间（最后一个点之前）
QString shortTypeName(const QString &type)
{
    const auto name = type.section(',', 0, 0).trimmed();
    return name.mid(name.lastIndexOf('.') + 1);
}

// find_objects 分页缓存键
QString pagedKey(const QString &, const QJsonObject &args)
{
    return args.value("type").toString() + QLatin1Char('\n') + args.value("name").toString();
}

// ask_user 问题示例：按界面语言（即回复语言）给出，参数说明与修正提示共用
QString questionExample(int lang)
{
    return lang == 1 ? QStringLiteral("你说的是存档里的金币（1200），还是商店代币（35）？") : QStringLiteral("Do you mean the gold in your save (1200) or the shop tokens (35)?");
}

QString actionableHint(const QString &error, const QString &tool, int lang)
{
    if (const auto *spec = agt::agent::ToolRegistry::instance().find(tool)) {
        if (spec->errorHintFn) {
            const QString hint = spec->errorHintFn(error, lang);
            if (!hint.isEmpty()) return hint;
        }
    }
    if (error == "invalid-tool-arguments") return QStringLiteral("arguments must be a valid JSON object string, e.g. {} or {\"query\":\"Gold\"}. Fix it and call again.");
    if (error == "target-not-observed") return QStringLiteral("This objectId was not returned by a discovery or read in this session. Find the object with find_objects or find_game_stat first and use only the objectIds it returns.");
    if (error == "target-inspection-required") return QStringLiteral("Call inspect_object on this object to see its members before writing.");
    if (error == "key-needs-input-card") return QStringLiteral("Call request_key_input; never ask the user to paste a key in chat.");
    if (error == "tool-not-allowed") return QStringLiteral("Tool %1 is not in the available tool list for this request; do not call it.").arg(tool);
    if (error == "discovery-cancelled") return QStringLiteral("The broad bridge scan timed out before completing. Do NOT blindly repeat the same broad discovery call — narrow by specific type/member with find_game_stat or search_types, or use mem_attach_game + mem_locate_value with an on-screen number.");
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
    if (m_memoryEngine != host.memoryEngine) {
        if (active()) cancel();
        shutdownSync();
    }
    m_host = std::move(host);
    m_memoryEngine = m_host.memoryEngine;
    m_memoryBackend.setEngine(m_memoryEngine.data());
    m_appHostBackend.setHost(&m_host);
}

void UnityAgentController::setMemoryEngine(MemoryCheatEngine *engine)
{
    if (m_memoryEngine != engine) {
        if (active()) cancel();
        shutdownSync();
    }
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
    const auto *nextHooks = !nextKey.isEmpty() ? agt::agent::BackendHooksRegistry::instance().find(nextKey) : nullptr;
    const bool strictSession = nextHooks && nextHooks->requiresExplicitSessionStart();
    const QString nextSessionId = bridge ? bridge->session().sessionId : QString();

    if (m_bridge != bridge || (strictSession && nextSessionId != m_boundSessionId)) {
        if (active() && !m_session.sessionId.isEmpty()) cancel();
        m_hooks = {};
        m_releasedObjects.clear();
        m_capabilitiesFetched = false;
        m_capsSessionKey.clear();
        m_hasUncertainWrite = false;
        m_memFallbackSearchSeq = 0;
        if (!active()) m_session = {};
    }
    if (m_bridge) {
        disconnect(m_bridge, nullptr, this, nullptr);
    }
    m_bridge = bridge;
    m_boundSessionId = nextSessionId;
    if (!bridge) {
        m_capabilities = {};
        return;
    }

    if (strictSession) {
        connect(bridge, &agt::spi::IGameBridge::sessionChanged, this, [this] {
            if (active() && !m_session.sessionId.isEmpty()) cancel();
        });
    } else {
        connect(bridge, &agt::spi::IGameBridge::connectedChanged, this, [this, bridge](bool connected) {
            if (connected) {
                m_capabilities = bridge->normalizedAgentCapabilities();
                m_capabilitiesFetched = false;
                m_capsSessionKey.clear();
            } else {
                if (active() && m_turnBackend && m_turnBackend->backendKey() == bridge->bridgeKey()) {
                    cancel();
                }
                m_capabilities = {};
                m_capabilitiesFetched = false;
                m_capsSessionKey.clear();
            }
        });
    }
    connect(bridge, &agt::spi::IGameBridge::rpcCompleted, this,
            [this](const QString &id, const QString &path, const agt::spi::BridgeRpcEnvelope &env) {
                if (m_settledBridgeIds.remove(id)) return;
                handleBridge(id, path, env.toJson());
            });
    connect(bridge, &agt::spi::IGameBridge::rpcFailed, this,
            [this](const QString &id, const QString &path, const QString &error) {
                if (m_settledBridgeIds.remove(id)) return;
                handleBridgeFailure(id, path, error);
            });

    if (bridge->isConnected() || !capabilities.isEmpty()) {
        m_capabilities = bridge->normalizedAgentCapabilities(capabilities);
    } else {
        m_capabilities = {};
    }
}

void UnityAgentController::handleBridgeFailure(const QString &id, const QString &, const QString &error)
{
    if (id != m_bridgeId || !active()) return;
    const auto *hooks = activeAgentHooks();
    if (m_stage == QLatin1String("write") && hooks && hooks->supportsRequestStatusReconcile()) {
        m_uncertainRequest = id;
        m_evidence[QStringLiteral("state")] = QStringLiteral("unknown");
        sendBridge(QStringLiteral("/requests/status"), {{QStringLiteral("requestId"), id}}, QStringLiteral("status"));
        return;
    }
    if (hooks) {
        auto hctx = makeHooksContext();
        if (hooks->onBridgeFailure(hctx, m_stage, error)) {
            m_bridgeId.clear();
            return;
        }
    }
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
    fail(error, m_stage == QLatin1String("write") || m_stage == QLatin1String("verify")
        || m_stage == QLatin1String("status") || m_stage == QLatin1String("reconcile")
        || m_stage == QLatin1String("invoke") || m_stage == QLatin1String("command")
        || m_stage == QLatin1String("mosaic-apply") || m_stage == QLatin1String("cheats-apply")
        ? QStringLiteral("unknown") : QStringLiteral("failed"));
}

void UnityAgentController::sendBridge(const QString &path, const QJsonObject &args, const QString &stage)
{
    if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
    if (!m_turnBackend) { fail(QStringLiteral("session-disconnected")); return; }
    sendBridgeWithBackend(*m_turnBackend, path, args, stage);
}

void UnityAgentController::sendBridgeWithBackend(agt::agent::IAgentGameBackend &backend,
                                                 const QString &path,
                                                 const QJsonObject &args,
                                                 const QString &stage)
{
    agt::agent::BackendDispatchCallbacks callbacks;
    const quint64 gen = m_generation;
    QPointer<UnityAgentController> self(this);
    callbacks.onStageStarted = [this](const QString &st, const QString &ctrlState) {
        m_stage = st;
        setState(ctrlState);
    };
    callbacks.onRequestIssued = [this](const QString &id) {
        m_bridgeId = id;
    };
    callbacks.isStillCurrent = [self, gen](const QString &reqId) {
        return self && gen == self->m_generation && reqId == self->m_bridgeId && self->active();
    };
    callbacks.isSameSession = [self]() {
        return self && self->sameSession();
    };
    callbacks.onEnvelope = [self](const QString &reqId, const QString &p, const QJsonObject &env) {
        if (!self) return;
        if (!reqId.isEmpty()) self->m_settledBridgeIds.insert(reqId);
        self->handleBridge(reqId, p, env);
    };
    callbacks.onRpcFailure = [self](const QString &reqId, const QString &p, const QString &err) {
        if (!self) return;
        if (!reqId.isEmpty()) self->m_settledBridgeIds.insert(reqId);
        self->handleBridgeFailure(reqId, p, err);
    };
    callbacks.onFail = [self](const QString &reason, const QString &st) {
        if (!self) return;
        if (!self->m_bridgeId.isEmpty()) self->m_settledBridgeIds.insert(self->m_bridgeId);
        self->m_bridgeId.clear();
        self->fail(reason, st);
    };
    callbacks.onToolError = [self](const QString &err, const QString &exec, const QJsonObject &extra) {
        if (!self) return;
        if (!self->m_bridgeId.isEmpty()) self->m_settledBridgeIds.insert(self->m_bridgeId);
        self->m_bridgeId.clear();
        self->toolError(err, exec, extra);
    };
    backend.dispatch(path, args, stage, m_requestCaps, m_evidence, callbacks);
}

void UnityAgentController::setCapabilities(const QJsonObject &capabilities) { m_capabilities = capabilities; }

bool UnityAgentController::hasRunningAsyncMemoryWork() const
{
    if (m_memAnalyzeWatcher && m_memAnalyzeWatcher->isRunning()) return true;
    for (const auto &w : std::as_const(m_asyncToolWatchers)) {
        if (w && w->isRunning()) return true;
    }
    return false;
}

bool UnityAgentController::attachMemoryEngineForProfile(qint64 pid, QString *errorOut, bool cancelActiveOnDrain)
{
    if (!m_memoryEngine || pid <= 0) {
        if (errorOut) *errorOut = QStringLiteral("memory-oop-no-valid-target-pid");
        return false;
    }
    qint64 targetPid = pid;
    const qint64 rendererPid = m_memoryEngine->resolveRecommendedRendererPid(pid);
    if (rendererPid > 0) targetPid = rendererPid;

    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeEngineProfile);
    QString hintOverride;
    if (desc && desc->hintString && desc->hintString[0] != '\0') {
        hintOverride = QString::fromUtf8(desc->hintString);
    } else if (!m_activeEngineProfile.kindId.isEmpty()) {
        hintOverride = m_activeEngineProfile.kindId;
    } else {
        hintOverride = engine::kindToHintString(m_activeEngineProfile.kind);
    }
    const QString normalizedHint = hintOverride.trimmed().toLower();
    const bool meaningfulHint = !normalizedHint.isEmpty()
        && normalizedHint != QLatin1String("native")
        && normalizedHint != QLatin1String("unknown");

    if (m_memoryEngine->isAttached()
        && m_memoryEngine->attachedProcess().pid == targetPid
        && (!meaningfulHint || m_memoryEngine->attachedProcess().engineHint == normalizedHint)) {
        return true;
    }
    if (hasRunningAsyncMemoryWork()) {
        if (cancelActiveOnDrain && active()) cancel();
        shutdownSync();
    }
    return m_memoryEngine->attach(targetPid, errorOut, hintOverride);
}

void UnityAgentController::setActiveEngineProfile(const engine::EngineProfile &profile, qint64 pid)
{
    const auto *desc = agt::detect::findEngineDescriptorForProfile(profile);
    const bool isNativeMem = desc && desc->usesNativeMemoryConsoleMode;
    const qint64 oldActivePid = m_activeEnginePid;
    const bool switchedNativePid = (!m_bridge && pid > 0 && oldActivePid > 0 && pid != oldActivePid);
    const bool closedNativeSession = (!m_bridge && (!profile.isValid() || pid <= 0));

    if (!m_bridge && active() && !hasTurnBackend()
        && (switchedNativePid || (oldActivePid > 0 && closedNativeSession))) {
        cancel();
    }

    if ((!profile.isValid() || pid <= 0 || !isNativeMem || pid != oldActivePid)
        && m_preAttachedPid > 0) {
        if (m_memoryEngine && m_memoryEngine->isAttached()
            && m_memoryEngine->attachedProcess().pid == m_preAttachedPid) {
            const bool runningAsync = hasRunningAsyncMemoryWork();
            if (active() && (runningAsync || m_stage == QLatin1String("mem-analyze") || !hasTurnBackend())) {
                cancel();
            }
            if (runningAsync) {
                shutdownSync();
            }
            m_memoryEngine->detach();
        }
        m_preAttachedPid = 0;
    }

    m_activeEngineProfile = profile;
    m_activeEnginePid = pid;

    if (isNativeMem && pid > 0 && m_memoryEngine) {
        QString err;
        if (attachMemoryEngineForProfile(pid, &err, /*cancelActiveOnDrain=*/true)) {
            m_preAttachedPid = m_memoryEngine->attachedProcess().pid;
            LogManager::instance().addLog(
                QStringLiteral("[Agent] Pre-attached native memory target PID %1 (%2, engine=%3)")
                    .arg(m_preAttachedPid)
                    .arg(m_memoryEngine->attachedProcess().name, m_memoryEngine->attachedProcess().engineHint));
        } else if (!err.isEmpty()) {
            LogManager::instance().addLog(
                QStringLiteral("[Agent] Native memory pre-attach failed for PID %1: %2").arg(pid).arg(err.toHtmlEscaped()));
        }
    }

    if (switchedNativePid || closedNativeSession) {
        m_hasUncertainWrite = false;
    }
}

QString UnityAgentController::turnBackendKey() const
{
    return m_turnBackend ? m_turnBackend->backendKey() : QString();
}

const agt::agent::IBackendAgentHooks *UnityAgentController::activeAgentHooks() const
{
    auto &reg = agt::agent::BackendHooksRegistry::instance();
    if (m_turnBackend) return reg.find(m_turnBackend->backendKey());
    if (m_bridge) return reg.find(m_bridge->bridgeKey());
    if (const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeEngineProfile)) {
        return reg.find(QString::fromUtf8(desc->bridgeKey));
    }
    const QString appEngineKind = m_appState.value(QStringLiteral("game")).toObject().value(QStringLiteral("engineKind")).toString();
    if (!appEngineKind.isEmpty()) {
        if (const auto *desc = agt::detect::findEngineDescriptorById(appEngineKind)) {
            return reg.find(QString::fromUtf8(desc->bridgeKey));
        }
    }
    return reg.defaultPreLaunchHooks();
}

agt::agent::AgentHooksContext UnityAgentController::makeHooksContext()
{
    return agt::agent::AgentHooksContext{
        m_gameDir,
        m_playerPrefsRootOverride,
        m_session,
        m_appState,
        m_requestCaps,
        m_arguments,
        m_demosaic,
        m_evidence,
        m_observedObjects,
        m_inspections,
        m_hooks,
        [this](const QString &p, const QJsonObject &a, const QString &st) { sendBridge(p, a, st); },
        [this](const QJsonObject &res) { completeTool(res); },
        [this](const QString &err, const QString &exec, const QJsonObject &extra) { toolError(err, exec, extra); },
        [this](const QJsonObject &summary) { requestConfirmation(summary); },
        [this](const QString &t, const QJsonObject &a) { return isRepliedAuthorized(t, a); },
        [this]() { clearRepliedKey(); },
        [this](std::function<QJsonObject()> work, std::function<void(const QJsonObject &)> done) {
            runAsyncTool(std::move(work), std::move(done));
        },
        [this](const QString &gd) { emit demosaicModulesChanged(gd); }
    };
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
        const auto uncertain = m_stage == "write" || m_stage == "verify" || m_stage == "status" || m_stage == "reconcile"
            || m_stage == "invoke" || m_stage == "command" || m_stage == "mosaic-apply" || m_stage == "cheats-apply";
        if (uncertain) m_hasUncertainWrite = true;
        m_evidence["state"] = uncertain ? "unknown" : "cancelled";
        closePendingTools(uncertain ? "unknown" : "cancelled", "cancelled-by-user");
        emit evidenceChanged(m_evidence);
        setState(uncertain ? "unknown" : "cancelled");
    }
    m_bridgeId.clear();
    m_settledBridgeIds.clear();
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
    if (finalState == QLatin1String("unknown")) m_hasUncertainWrite = true;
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
    m_memFallbackSearchSeq = 0;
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
    const auto *hooks = activeAgentHooks();
    if (hooks && hooks->releasesBridgeResourcesOnTaskEnd() && m_turnBackend && !m_session.sessionId.isEmpty() && sameSession()) {
        m_turnBackend->releaseResources(m_observedObjects.values(), m_snapshots.values());
    }
    m_releasedObjects.unite(m_observedObjects);
    m_observedObjects.clear(); m_snapshots.clear(); m_inspections.clear();
}
