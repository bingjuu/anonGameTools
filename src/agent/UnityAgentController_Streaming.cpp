#include "detail/UnityAgentControllerInternal.h"
#include "net/HttpTransport.h"
#include "net/ResiliencePolicy.h"

#include <QDateTime>
#include <QNetworkProxy>

using namespace unity_agent_detail;

QNetworkReply *UnityAgentController::postModel(const QJsonArray &messages, const QJsonArray &tools, bool stream, const QString &reasoningEffort)
{
    const auto format = m_turnSettings.format;
    const QUrl url = llm::endpointUrl(format, m_turnSettings.address, m_turnSettings.model, stream);
    const QNetworkProxy desiredProxy = agt::net::HttpTransport::isLoopbackUrl(url)
        ? QNetworkProxy(QNetworkProxy::NoProxy)
        : QNetworkProxy(QNetworkProxy::DefaultProxy);
    if (m_network.proxy() != desiredProxy) {
        m_network.setProxy(desiredProxy);
    }
    QNetworkRequest request{url};
    const int effectiveTimeoutMs = (m_turnSettings.timeoutMs > 0) ? m_turnSettings.timeoutMs : 120000;
    request.setTransferTimeout(effectiveTimeoutMs);
    llm::applyAuth(format, request, m_turnSettings.key);
    auto payload = llm::buildBody(format, m_turnSettings.model, m_system, messages, tools,
        m_turnSettings.sendTemperature ? std::optional<double>(m_turnSettings.temperature) : std::nullopt, stream, reasoningEffort);
    if (!tools.isEmpty() && (format == llm::ApiFormat::Chat || format == llm::ApiFormat::Responses)) payload["tool_choice"] = "auto";
    m_modelReply = m_network.post(request, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    return m_modelReply;
}

void UnityAgentController::compactionFailed()
{
    if (agt::agent::CompactionOverflowMiddleware::recordFailure(m_mwState)) {
        emit compactionStopped();
    }
}

void UnityAgentController::compactThen(bool overflow, std::function<void()> next)
{
    const auto budget = agentctx::budget(m_turnSettings.contextWindow);
    const auto tools = toolDefinitions();
    const int fixed = agentctx::heur(m_system) + agentctx::heur(tools);
    const auto estimate = [this, fixed] { return agentctx::estimate(m_anchorUsage, m_heurAtAnchor, fixed + messagesHeur()); };
    const int before = estimate();
    if (!m_mwState.autoCompaction || (!overflow && before < budget.trigger)) { next(); return; }

    const int protectFrom = overflow ? agentctx::tailStart(m_messages, 1, 0, &m_messagesHeur)
                                     : agentctx::tailStart(m_messages, 3, budget.retainTokens, &m_messagesHeur);
    const auto unmasked = m_messages;
    int masked = 0;
    if (agentctx::maskOld(m_messages, protectFrom, overflow ? 0 : budget.minReclaim, &m_messagesHeur) > 0)
        for (int i = 0; i < m_messages.size(); ++i) masked += m_messages.at(i) != unmasked.at(i);

    const auto finish = [this, before, masked, estimate, next](int summary) {
        if (masked > 0 || summary > 0) m_mwState.seenResults.clear();
        LogManager::instance().addLog((m_lang == 1 ? QStringLiteral("[Agent] 上下文整理：%1 → %2 tokens（遮蔽 %3 条，摘要 %4）")
                                                   : QStringLiteral("[Agent] Context compaction: %1 → %2 tokens (masked %3, summary %4)"))
            .arg(before).arg(estimate()).arg(masked)
            .arg(m_lang == 1 ? (summary < 0 ? QStringLiteral("无") : summary ? QStringLiteral("成功") : QStringLiteral("失败"))
                             : (summary < 0 ? QStringLiteral("none") : summary ? QStringLiteral("ok") : QStringLiteral("failed"))));
        next();
    };

    const int afterMask = estimate();
    const int cut = overflow ? protectFrom : agentctx::chooseCut(m_messages, protectFrom, afterMask - budget.target, &m_messagesHeur);
    if ((!overflow && afterMask <= budget.target) || cut <= 0) {
        if (overflow && cut <= 0 && masked == 0) compactionFailed();
        finish(-1); return;
    }

    QJsonArray head;
    int spanHeur = 0;
    const bool heurSynced = (m_messagesHeur.size() == int(m_messages.size()));
    for (int i = 0; i < cut; ++i) {
        const QJsonObject msg = m_messages.at(i).toObject();
        spanHeur += heurSynced ? m_messagesHeur.at(i) : agentctx::heur(msg);
        head.append(msg);
    }
    head.append(QJsonObject{{"role", "user"}, {"content", agentctx::summaryInstruction()}});
    setState("compacting");
    auto *reply = postModel(head, tools, false);
    connect(reply, &QNetworkReply::finished, this, [this, reply, cut, spanHeur, finish, generation = m_generation] {
        const auto bytes = reply->isOpen() ? reply->readAll() : QByteArray();
        const bool ok = reply->error() == QNetworkReply::NoError;
        if (m_modelReply == reply) m_modelReply = nullptr;
        reply->deleteLater();
        if (generation != m_generation || !active()) return;
        if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
        const auto result = llm::parse(m_turnSettings.format, bytes);
        const auto text = result.text.trimmed();
        if (!ok || !result.ok || text.isEmpty()) { compactionFailed(); finish(0); return; }
        const QJsonObject checkpoint = agentctx::checkpointMessage(text);
        if (spanHeur > 0 && qint64(agentctx::heur(checkpoint)) * 10 >= qint64(spanHeur) * 8) {
            compactionFailed();
            finish(0);
            return;
        }
        agentctx::replaceHead(m_messages, cut, checkpoint, &m_messagesHeur);
        agt::agent::CompactionOverflowMiddleware::recordSuccess(m_mwState);
        finish(1);
    });
}

void UnityAgentController::askModel()
{
    if (!active()) return;
    if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
    compactThen(false, [this] { sendModelRequest(); });
}

void UnityAgentController::sendModelRequest()
{
    if (!active()) return;
    if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
    setState("planning");
    const auto format = m_turnSettings.format; const bool stream = m_turnSettings.stream;
    const auto tools = toolDefinitions();
    m_streamDeadlineTimer.stop();
    m_streamTimedOut = false;
    auto *reply = postModel(m_messages, tools, stream, m_turnReasoningEffort);
    const int toolsHeur = agentctx::heur(tools);
    m_stream = llm::SseAccumulator(format); m_streamText.clear(); m_emittedVisibleDelta = false;
    if (stream) {
        const int effectiveTimeoutMs = (m_turnSettings.timeoutMs > 0) ? m_turnSettings.timeoutMs : 120000;
        const qint64 deadlineMs = qMin<qint64>(qMax<qint64>(qint64(effectiveTimeoutMs) * 2, qint64(180000)), qint64(2147483647));
        m_streamDeadlineTimer.start(int(deadlineMs));
        connect(reply, &QNetworkReply::metaDataChanged, this, [this, reply] {
            if (reply == m_modelReply) m_stream.setEventStream(reply->header(QNetworkRequest::ContentTypeHeader).toString().contains("text/event-stream", Qt::CaseInsensitive));
        });
        connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
            if (reply != m_modelReply) return;
            const auto text = m_stream.feed(reply->readAll());
            m_streamText += text;
            if (llm::visibleText(m_streamText).isEmpty()) emit assistantThinking({}, true);
            if (text.isEmpty()) return;
            if (!m_deltaTimer.isActive()) m_deltaTimer.start();
        });
    }
    connect(reply, &QNetworkReply::finished, this, [this, reply, stream, toolsHeur, generation = m_generation] {
        const auto bytes = reply->isOpen() ? reply->readAll() : QByteArray();
        const auto error = reply->error();
        const auto reason = reply->errorString();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray retryAfterRaw = reply->rawHeader("Retry-After");
        const bool streamTimedOut = m_streamTimedOut;
        m_streamTimedOut = false;
        if (m_modelReply == reply) m_modelReply = nullptr;
        reply->deleteLater();
        if (generation == m_generation) { m_deltaTimer.stop(); m_streamDeadlineTimer.stop(); }
        if (generation != m_generation || !active()) return;
        if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
        const bool timedOut = streamTimedOut
            || error == QNetworkReply::TimeoutError
            || error == QNetworkReply::OperationCanceledError;
        if (error != QNetworkReply::NoError) {
            const qint64 nowEpochMs = QDateTime::currentMSecsSinceEpoch();
            const bool isLoopback = agt::net::HttpTransport::isLoopbackUrl(m_turnSettings.address);
            const agt::net::AttemptOutcome outcome = agt::net::classifyHttpOutcome(
                status, int(error), timedOut, false, false, isLoopback, false, retryAfterRaw, nowEpochMs, false, false);
            if (outcome.decision == agt::net::RetryDecision::RetryBackoff) {
                if (!m_streamText.isEmpty()) {
                    const auto partial = llm::visibleText(m_streamText);
                    if (!partial.trimmed().isEmpty()) emit assistantDelta(partial + QStringLiteral("…"));
                }
                m_streamText.clear();
                const bool hadPartialDelta = m_emittedVisibleDelta;
                m_emittedVisibleDelta = false;
                emit assistantThinking({}, false);
                const qint64 monoNow = agt::net::BackoffEngine::monotonicMs();
                if (m_networkRetries == 0 || m_networkRetryStartMs <= 0) m_networkRetryStartMs = monoNow;
                const int effectiveTimeoutMs = (m_turnSettings.timeoutMs > 0) ? m_turnSettings.timeoutMs : 120000;
                const qint64 totalRetryBudgetMs = qMax<qint64>(180000, qint64(effectiveTimeoutMs) * 2);
                const qint64 remainBudgetMs = totalRetryBudgetMs - (monoNow - m_networkRetryStartMs);
                if (m_networkRetries >= kMaxNetworkRetries || remainBudgetMs <= 0) {
                    m_networkRetryStartMs = 0;
                    if (hadPartialDelta) emit assistantResponse(QString());
                    emit message(m_lang == 1
                        ? (timedOut
                            ? QStringLiteral("模型流式响应超时（已连续重试 %1 次仍未完成），任务已停止，请稍后重试或检查模型服务。").arg(kMaxNetworkRetries)
                            : QStringLiteral("模型连接连续失败（HTTP %1，已重试 %2 次），任务已停止，请检查网络或模型接口后重试。").arg(status).arg(kMaxNetworkRetries))
                        : (timedOut
                            ? QStringLiteral("Model streaming timed out after %1 retries; task stopped. Please check the model service and retry.").arg(kMaxNetworkRetries)
                            : QStringLiteral("Model connection failed after %2 retries (HTTP %1); task stopped. Check network or model endpoint.").arg(status).arg(kMaxNetworkRetries)));
                    fail(timedOut ? QStringLiteral("model-stream-timeout") : (reason.isEmpty() ? QStringLiteral("network-retries-exhausted") : reason));
                    return;
                }
                const int attemptIdx = m_networkRetries++;
                const qint64 jitterDelay = agt::net::computeFullJitterDelayMs(attemptIdx, 250, 30000, outcome.recommendedDelayMs);
                const int delay = static_cast<int>(std::clamp<qint64>(std::min(jitterDelay, remainBudgetMs), 0, 30000));
                m_retryDelay = delay;
                setState("recovering-network");
                emit message(m_lang == 1 ? QStringLiteral("模型连接暂时失败，保留当前任务，稍后重试；不会重复已经执行的游戏操作。")
                                         : QStringLiteral("Model connection failed temporarily; the task is kept and will retry shortly. Game actions already done will not be repeated."));
                QTimer::singleShot(delay, this, [this, generation] {
                    if (generation != m_generation || !active()) return;
                    if (!sameSession()) { fail(QStringLiteral("session-changed")); return; }
                    askModel();
                });
                return;
            }
            QByteArray errorBody = bytes;
            if (stream) { m_stream.feed(bytes); errorBody = m_stream.finish(); }
            const auto surface = [this, errorBody, status, reason] {
                m_streamText.clear();
                if (m_emittedVisibleDelta) { m_emittedVisibleDelta = false; emit assistantResponse(QString()); }
                if (!errorBody.isEmpty()) {
                    auto body = QString::fromUtf8(errorBody);
                    if (!m_turnSettings.key.isEmpty()) body.replace(m_turnSettings.key, QStringLiteral("••••"));
                    LogManager::instance().addLog(QStringLiteral("[Agent] HTTP %1: %2").arg(status).arg(body.toHtmlEscaped()));
                }
                emit message((m_lang == 1 ? QStringLiteral("模型配置或接口请求失败（HTTP %1），请检查地址、模型或认证。当前任务未继续执行。")
                                          : QStringLiteral("Model request failed (HTTP %1); check the address, model and authentication. The task did not continue.")).arg(status));
                fail(reason);
            };
            if (llm::isVisionUnsupported(status, errorBody) && !m_visionStripRetried) {
                int lastImageIdx = -1;
                for (int i = int(m_messages.size()) - 1; i >= 0; --i) {
                    const QJsonObject obj = m_messages[i].toObject();
                    if (obj.contains(QStringLiteral("_image")) || obj.contains(QStringLiteral("_images"))) { lastImageIdx = i; break; }
                }
                if (lastImageIdx >= 0) {
                    m_visionStripRetried = true;
                    m_turnSettings.vision = false;
                    agentctx::stripExcessImages(m_messages, 0, &m_messagesHeur);
                    QJsonObject lastShot = m_messages[lastImageIdx].toObject();
                    const QString note = QStringLiteral("Note: this model rejected image inputs; rely on text inspection tools instead.");
                    const QString content = lastShot.value(QStringLiteral("content")).toString();
                    QJsonParseError err;
                    const QJsonDocument doc = QJsonDocument::fromJson(content.toUtf8(), &err);
                    if (err.error == QJsonParseError::NoError && doc.isObject()) {
                        QJsonObject obj = doc.object();
                        obj[QStringLiteral("note")] = note;
                        lastShot[QStringLiteral("content")] = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
                    } else {
                        lastShot[QStringLiteral("content")] = content + QLatin1Char('\n') + note;
                    }
                    m_messages[lastImageIdx] = lastShot;
                    if (m_messagesHeur.size() == int(m_messages.size()))
                        m_messagesHeur.updateAt(lastImageIdx, lastShot);
                    else
                        m_messagesHeur.reset(m_messages);
                    LogManager::instance().addLog(
                        (m_lang == 1 ? QStringLiteral("[Agent] 模型拒收图片输入（HTTP %1），已自动移除截图并改为纯文本重试一次")
                                     : QStringLiteral("[Agent] Model rejected image input (HTTP %1); stripped screenshots and retrying once in text-only mode"))
                        .arg(status));
                    sendModelRequest();
                    return;
                }
            }
            if (llm::isContextOverflow(status, errorBody) && m_mwState.autoCompaction) {
                if (!agt::agent::CompactionOverflowMiddleware::canRetryOverflow(m_mwState)) {
                    if (!m_mwState.overflowCompactionRecordedFail) compactionFailed();
                } else {
                    agt::agent::CompactionOverflowMiddleware::markOverflowRetried(m_mwState);
                    const int failsBefore = m_mwState.compactionFailures;
                    compactThen(true, [this, surface, failsBefore, before = agentctx::fingerprint(m_messages)] {
                        m_mwState.overflowCompactionRecordedFail = (m_mwState.compactionFailures > failsBefore);
                        if (agentctx::fingerprint(m_messages) != before) sendModelRequest();
                        else surface();
                    });
                    return;
                }
            }
            surface(); return;
        }
        m_retryDelay = 250;
        m_networkRetries = 0;
        m_networkRetryStartMs = 0;
        if (stream) m_stream.feed(bytes);
        m_streamText.clear();
        const bool hadVisibleDelta = m_emittedVisibleDelta;
        m_emittedVisibleDelta = false;
        const auto result = llm::parse(m_turnSettings.format, stream ? m_stream.finish() : bytes);
        if (!result.ok) {
            if (hadVisibleDelta) emit assistantResponse(QString());
            fail("invalid-model-response-or-tools-unsupported");
            return;
        }
        const auto answer = llm::visibleText(result.text);
        static const QRegularExpression thinkStart(QStringLiteral(R"(^\s*<think(?:ing)?>)"), QRegularExpression::CaseInsensitiveOption);
        const auto reasoning = result.reasoning.isEmpty() && answer.isEmpty() ? QString(result.text).remove(thinkStart).trimmed() : result.reasoning;
        emit assistantThinking(reasoning, false);
        if (!answer.trimmed().isEmpty() || hadVisibleDelta) emit assistantResponse(answer);
        appendMessage(result.message);
        if (result.usageTokens >= 0) { m_anchorUsage = result.usageTokens; m_heurAtAnchor = agentctx::heur(m_system) + toolsHeur + messagesHeur(); }
        m_mwState.resetForNewModelTurn();
        m_calls = result.message["tool_calls"].toArray(); m_callIndex = 0;
        if (m_calls.isEmpty()) {
            clearRepliedKey();
            if (m_evidence.isEmpty()) m_evidence["state"] = "no-modification";
            emit evidenceChanged(m_evidence);
            setState("completed");
            return;
        }
        agt::agent::StallAndCheckInMiddleware::recordAssistantProgressText(answer, m_mwState);
        nextTool();
    });
}

void UnityAgentController::toolError(const QString &error, const QString &execution, const QJsonObject &extra)
{
    m_toolErrors = true;
    const auto function = m_call.value("function").toObject();
    const auto name = function.value("name").toString();
    const auto *spec = agt::agent::ToolRegistry::instance().find(name);
    const QString rawArguments = agt::agent::SecretMaskingMiddleware::maskRawArguments(
        function.value("arguments").toString(),
        spec ? spec->secretArgKeys : QStringList{});
    const auto detail = name.isEmpty() ? error
        : (m_lang == 1 ? QStringLiteral("%1（工具 %2，模型参数 %3）") : QStringLiteral("%1 (tool %2, model arguments %3)")).arg(error, name, rawArguments);
    const auto hint = actionableHint(error, name, m_lang);
    if (agt::agent::IdenticalErrorCircuitBreakerMiddleware::recordError(error, m_mwState)) {
        fail(error);
        return;
    }
    if (m_evidence.value("state") != "verified") {
        m_evidence["error"] = error; m_evidence["state"] = execution;
        emit evidenceChanged(m_evidence);
    }
    emit message(detail);
    QJsonObject toolResult{{"error", error}, {"state", execution}, {"executed", false}, {"retryable", error != "discovery-cancelled"}};
    if (!hint.isEmpty()) toolResult["hint"] = hint;
    for (auto it = extra.begin(); it != extra.end(); ++it) toolResult[it.key()] = it.value();
    completeTool(toolResult, true);
}

void UnityAgentController::answerQuestion(const QString &answer)
{
    if (m_state != "awaiting-question" || answer.trimmed().isEmpty()) return;
    emit userMessage(answer);
    completeTool({{"answer", answer}});
}

void UnityAgentController::completeTool(const QJsonObject &result, bool isError, const QJsonObject &image)
{
    const auto name = m_call.value("function").toObject().value("name").toString();
    emitWorkEvent(QJsonObject{{"phase", "end"}, {"tool", name},
        {"state", result.value("state").toString(result.value("executed").toBool() ? "executed" : "completed")},
        {"error", result.value("error").toString()}});
    const QString compactContent = QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
    QJsonObject toolMessage{{"role", "tool"}, {"tool_call_id", m_call["id"]}, {"content", compactContent}};
    if (!image.isEmpty()) toolMessage[QStringLiteral("_image")] = image;
    if (isError) toolMessage["is_error"] = true;
    else agt::agent::IdenticalErrorCircuitBreakerMiddleware::recordSuccess(m_mwState);

    const agt::agent::ToolSpec *spec = agt::agent::ToolRegistry::instance().find(name);
    agt::agent::StallAndCheckInMiddleware::recordToolResult(
        spec, name, m_arguments, result, compactContent, isError, turnBackendKey(), m_mwState);

    appendMessage(toolMessage);
    if (!image.isEmpty()) agentctx::stripExcessImages(m_messages, 2, &m_messagesHeur);
    ++m_callIndex; m_stage.clear();
    nextTool();
}
