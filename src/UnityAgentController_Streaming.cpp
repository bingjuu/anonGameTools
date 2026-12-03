#include "UnityAgentControllerInternal.h"

using namespace unity_agent_detail;

namespace {

QString normalizeProgressText(const QString &text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar ch : text) {
        if (ch.isLetterOrNumber()) out.append(ch.toLower());
    }
    return out;
}

bool isSimilarProgressText(const QString &normA, const QString &normB)
{
    if (normA.size() < 4 || normB.size() < 4) return false;
    if (normA == normB) return true;
    const int minLen = qMin(normA.size(), normB.size());
    const int maxLen = qMax(normA.size(), normB.size());
    if ((normA.contains(normB) || normB.contains(normA)) && minLen * 5 >= maxLen * 3) return true;
    if (minLen < 6) return false;
    QSet<QString> biA, biB;
    biA.reserve(normA.size());
    biB.reserve(normB.size());
    for (int i = 0; i + 1 < normA.size(); ++i) biA.insert(normA.mid(i, 2));
    for (int i = 0; i + 1 < normB.size(); ++i) biB.insert(normB.mid(i, 2));
    int overlap = 0;
    for (const auto &g : biA) {
        if (biB.contains(g)) ++overlap;
    }
    return overlap * 40 >= (biA.size() + biB.size()) * 13;
}

} // namespace

QNetworkReply *UnityAgentController::postModel(const QJsonArray &messages, const QJsonArray &tools, bool stream, const QString &reasoningEffort)
{
    const auto format = m_turnSettings.format;
    QNetworkRequest request{llm::endpointUrl(format, m_turnSettings.address, m_turnSettings.model, stream)};
    request.setTransferTimeout(m_turnSettings.timeoutMs);
    llm::applyAuth(format, request, m_turnSettings.key);
    auto payload = llm::buildBody(format, m_turnSettings.model, m_system, messages, tools,
        m_turnSettings.sendTemperature ? std::optional<double>(m_turnSettings.temperature) : std::nullopt, stream, reasoningEffort);
    // tool_choice 只发 Chat/Responses 的 auto；Anthropic 不发（any/tool 在 Opus/Sonnet 5.5 上 400），Gemini 无此字段
    if (!tools.isEmpty() && (format == llm::ApiFormat::Chat || format == llm::ApiFormat::Responses)) payload["tool_choice"] = "auto";
    m_modelReply = m_network.post(request, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    return m_modelReply;
}

void UnityAgentController::compactionFailed()
{
    if (++m_compactionFailures < 3 || !m_autoCompaction) return;
    m_autoCompaction = false;
    emit compactionStopped();
}

void UnityAgentController::compactThen(bool overflow, std::function<void()> next)
{
    const auto budget = agentctx::budget(m_turnSettings.contextWindow);
    const auto tools = toolDefinitions();
    const int fixed = agentctx::heur(m_system) + agentctx::heur(tools);
    const auto estimate = [this, fixed] { return agentctx::estimate(m_anchorUsage, m_heurAtAnchor, fixed + agentctx::heur(m_messages)); };
    const int before = estimate();
    if (!m_autoCompaction || (!overflow && before < budget.trigger)) { next(); return; }
    // Tier 2：受保护尾部之前的旧工具结果换成桩，一次成批；溢出时尾部只留 1 轮、不设回收下限
    const int protectFrom = overflow ? agentctx::tailStart(m_messages, 1, 0) : agentctx::tailStart(m_messages, 3, budget.retainTokens);
    const auto unmasked = m_messages;
    int masked = 0;
    if (agentctx::maskOld(m_messages, protectFrom, overflow ? 0 : budget.minReclaim) > 0)
        for (int i = 0; i < m_messages.size(); ++i) masked += m_messages.at(i) != unmasked.at(i);
    const auto finish = [this, before, masked, estimate, next](int summary) {   // summary：-1 未做，0 失败，1 成功
        if (masked > 0 || summary > 0) m_seenResults.clear();   // 旧结果被遮蔽/摘要后重读是合法的，不算重复
        LogManager::instance().addLog((m_lang == 1 ? QStringLiteral("[Agent] 上下文整理：%1 → %2 tokens（遮蔽 %3 条，摘要 %4）")
                                                   : QStringLiteral("[Agent] Context compaction: %1 → %2 tokens (masked %3, summary %4)"))
            .arg(before).arg(estimate()).arg(masked)
            .arg(m_lang == 1 ? (summary < 0 ? QStringLiteral("无") : summary ? QStringLiteral("成功") : QStringLiteral("失败"))
                             : (summary < 0 ? QStringLiteral("none") : summary ? QStringLiteral("ok") : QStringLiteral("failed"))));
        next();
    };
    // Tier 3：最旧一段换成同模型的结构化摘要；请求原样重放上一请求的前缀（同 system/tools）再加整理指令，便于命中缓存
    const int afterMask = estimate();
    const int cut = overflow ? protectFrom : agentctx::chooseCut(m_messages, protectFrom, afterMask - budget.target);
    if ((!overflow && afterMask <= budget.target) || cut <= 0) {
        if (overflow && cut <= 0 && masked == 0) compactionFailed();   // 溢出却无可整理：指纹不变
        finish(-1); return;
    }
    QJsonArray head;
    for (int i = 0; i < cut; ++i) head.append(m_messages.at(i));
    head.append(QJsonObject{{"role", "user"}, {"content", agentctx::summaryInstruction()}});
    setState("compacting");
    auto *reply = postModel(head, tools, false);
    connect(reply, &QNetworkReply::finished, this, [this, reply, cut, finish, generation = m_generation] {
        const auto bytes = reply->isOpen() ? reply->readAll() : QByteArray(); const bool ok = reply->error() == QNetworkReply::NoError;
        if (m_modelReply == reply) m_modelReply = nullptr;
        reply->deleteLater();
        if (generation != m_generation || !active()) return;   // 已取消（Esc / ■）
        const auto result = llm::parse(m_turnSettings.format, bytes);   // 回复里的工具调用忽略
        const auto text = result.text.trimmed();
        if (!ok || !result.ok || text.isEmpty()) { compactionFailed(); finish(0); return; }
        agentctx::replaceHead(m_messages, cut, agentctx::checkpointMessage(text));
        m_compactionFailures = 0;
        finish(1);
    });
}

void UnityAgentController::askModel()
{
    if (!active() || !sameSession()) return;
    compactThen(false, [this] { sendModelRequest(); });
}

void UnityAgentController::sendModelRequest()
{
    if (!active() || !sameSession()) return;
    setState("planning");
    const auto format = m_turnSettings.format; const bool stream = m_turnSettings.stream;
    const auto tools = toolDefinitions();
    m_streamDeadlineTimer.stop();
    m_streamTimedOut = false;
    auto *reply = postModel(m_messages, tools, stream, m_turnReasoningEffort);
    const int toolsHeur = agentctx::heur(tools);
    m_stream = llm::SseAccumulator(format); m_streamText.clear(); m_emittedVisibleDelta = false;
    if (stream) {
        const qint64 deadlineMs = qMin<qint64>(qMax<qint64>(qint64(m_turnSettings.timeoutMs) * 2, qint64(180000)), qint64(2147483647));
        m_streamDeadlineTimer.start(int(deadlineMs));
        // 回复头先于正文：按 Content-Type 决定 SSE 累加或原样保留（Ruling 11）；只流式展示正文，工具调用等 finish 后解析
        connect(reply, &QNetworkReply::metaDataChanged, this, [this, reply] {
            if (reply == m_modelReply) m_stream.setEventStream(reply->header(QNetworkRequest::ContentTypeHeader).toString().contains("text/event-stream", Qt::CaseInsensitive));
        });
        connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
            if (reply != m_modelReply) return;
            const auto text = m_stream.feed(reply->readAll());
            m_streamText += text;
            if (llm::visibleText(m_streamText).isEmpty()) emit assistantThinking({}, true);   // 推理中：只显示「思考中…」，不显示推理原文
            if (text.isEmpty()) return;
            if (!m_deltaTimer.isActive()) m_deltaTimer.start();
        });
    }
    connect(reply, &QNetworkReply::finished, this, [this, reply, stream, toolsHeur, generation = m_generation] {
        const auto bytes = reply->isOpen() ? reply->readAll() : QByteArray(); const auto error = reply->error(); const auto reason = reply->errorString();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto retryAfter = reply->rawHeader("Retry-After").toInt();
        const bool timedOut = m_streamTimedOut;
        m_streamTimedOut = false;
        if (m_modelReply == reply) m_modelReply = nullptr;
        reply->deleteLater();
        if (generation == m_generation) { m_deltaTimer.stop(); m_streamDeadlineTimer.stop(); }   // 定稿由 assistantResponse 完成
        if (generation != m_generation || !active() || !sameSession()) return;
        if (error != QNetworkReply::NoError) {
            if (status == 429 || status >= 500 || status == 0 || timedOut) {
                if (!m_streamText.isEmpty()) {
                    const auto partial = llm::visibleText(m_streamText);
                    if (!partial.trimmed().isEmpty()) emit assistantDelta(partial + QStringLiteral("…"));   // 标出被截断的部分正文
                }
                m_streamText.clear();
                const bool hadPartialDelta = m_emittedVisibleDelta;
                m_emittedVisibleDelta = false;
                emit assistantThinking({}, false);
                if (m_networkRetries >= kMaxNetworkRetries) {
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
                ++m_networkRetries;
                const int delay = retryAfter > 0 ? retryAfter * 1000 : m_retryDelay;
                m_retryDelay = qMin(m_retryDelay * 2, 30000);
                setState("recovering-network");
                emit message(m_lang == 1 ? QStringLiteral("模型连接暂时失败，保留当前任务，稍后重试；不会重复已经执行的游戏操作。")
                                         : QStringLiteral("Model connection failed temporarily; the task is kept and will retry shortly. Game actions already done will not be repeated."));
                QTimer::singleShot(delay, this, [this, generation] {
                    if (generation == m_generation && active() && sameSession()) askModel();
                });
                return;
            }
            // 流式时 4xx 正文已经经 readyRead 进了累加器；非 SSE 正文 finish() 原样返回
            QByteArray errorBody = bytes;
            if (stream) { m_stream.feed(bytes); errorBody = m_stream.finish(); }
            const auto surface = [this, errorBody, status, reason] {
                m_streamText.clear();
                if (m_emittedVisibleDelta) { m_emittedVisibleDelta = false; emit assistantResponse(QString()); }
                // 响应体（如"密钥错误"）进运行日志便于排查；服务商可能回显密钥，先遮蔽再转义
                if (!errorBody.isEmpty()) {
                    auto body = QString::fromUtf8(errorBody);
                    if (!m_turnSettings.key.isEmpty()) body.replace(m_turnSettings.key, QStringLiteral("••••"));
                    LogManager::instance().addLog(QStringLiteral("[Agent] HTTP %1: %2").arg(status).arg(body.toHtmlEscaped()));
                }
                emit message((m_lang == 1 ? QStringLiteral("模型配置或接口请求失败（HTTP %1），请检查地址、模型或认证。当前任务未继续执行。")
                                          : QStringLiteral("Model request failed (HTTP %1); check the address, model and authentication. The task did not continue.")).arg(status));
                fail(reason);
            };
            // 纯文本模型误开视觉：HTTP 400/422 指示不支持图片/视觉且历史中有 _image 时，剥离本轮所有 _image 并附说明重试一次
            if (llm::isVisionUnsupported(status, errorBody) && !m_visionStripRetried) {
                int lastImageIdx = -1;
                for (int i = int(m_messages.size()) - 1; i >= 0; --i) {
                    if (m_messages[i].toObject().contains(QStringLiteral("_image"))) { lastImageIdx = i; break; }
                }
                if (lastImageIdx >= 0) {
                    m_visionStripRetried = true;
                    m_turnSettings.vision = false;
                    agentctx::stripExcessImages(m_messages, 0);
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
                    LogManager::instance().addLog(
                        (m_lang == 1 ? QStringLiteral("[Agent] 模型拒收图片输入（HTTP %1），已自动移除截图并改为纯文本重试一次")
                                     : QStringLiteral("[Agent] Model rejected image input (HTTP %1); stripped screenshots and retrying once in text-only mode"))
                        .arg(status));
                    sendModelRequest();
                    return;
                }
            }
            // 上下文溢出：整理（尾部 1 轮）后只重发一次；历史没变就照常报错。重发又溢出计一次整理失败
            if (llm::isContextOverflow(status, errorBody) && m_autoCompaction) {
                if (m_overflowRetried) compactionFailed();
                else {
                    m_overflowRetried = true;
                    compactThen(true, [this, surface, before = agentctx::fingerprint(m_messages)] {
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
        // 推理（reasoning_content / 内联 <think> / 结构化 thinking）从不当回答：只进折叠的「思考过程」行；只有真正的正文才是回答。
        // 历史原样保留 reasoning_content：带工具时 DeepSeek 要求回传（Ruling 16）。
        // 回答按流式同一规则取（llm::visibleText）：截断的流里 <think> 没闭合 = 全是推理，去掉开头标签后进思考行，不出回答气泡
        const auto answer = llm::visibleText(result.text);
        static const QRegularExpression thinkStart(QStringLiteral(R"(^\s*<think(?:ing)?>)"), QRegularExpression::CaseInsensitiveOption);
        const auto reasoning = result.reasoning.isEmpty() && answer.isEmpty() ? QString(result.text).remove(thinkStart).trimmed() : result.reasoning;
        emit assistantThinking(reasoning, false);
        if (!answer.trimmed().isEmpty() || hadVisibleDelta) emit assistantResponse(answer);
        m_messages.append(result.message);
        if (result.usageTokens >= 0) { m_anchorUsage = result.usageTokens; m_heurAtAnchor = agentctx::heur(m_system) + toolsHeur + agentctx::heur(m_messages); }
        m_calls = result.message["tool_calls"].toArray(); m_callIndex = 0; m_errorThisTurn = false; m_roundProgress = false; m_roundReset = 0;
        m_roundHadTargetedRead = false; m_roundHadBroadExplore = false;
        if (m_calls.isEmpty()) {
            if (m_evidence.isEmpty()) m_evidence["state"] = "no-modification";
            emit evidenceChanged(m_evidence);
            setState("completed");
            return;
        }
        const QString normProgress = normalizeProgressText(answer);
        if (!normProgress.isEmpty()) {
            if (!m_lastProgressText.isEmpty() && isSimilarProgressText(m_lastProgressText, normProgress)) {
                ++m_repeatedProgressRounds;
            } else {
                m_repeatedProgressRounds = 0;
            }
            m_lastProgressText = normProgress;
        }
        nextTool();
    });
}

void UnityAgentController::toolError(const QString &error, const QString &execution, const QJsonObject &extra)
{
    m_toolErrors = true;
    // 错误必须让用户看到"错在哪、模型当时发了什么"：带上工具名与模型原始参数摘录
    const auto function = m_call.value("function").toObject();
    auto rawArguments = function.value("arguments").toString().trimmed();
    if (rawArguments.isEmpty()) rawArguments = QStringLiteral("{}");
    const auto parsedArguments = QJsonDocument::fromJson(rawArguments.toUtf8());   // 明细行会进聊天与运行日志：密钥先遮蔽
    if (parsedArguments.isObject()) rawArguments = QString::fromUtf8(QJsonDocument(maskSecrets(parsedArguments.object()).toObject()).toJson(QJsonDocument::Compact));
    else {   // 解析不了的原始串：同样只遮 api_key / */api_key 的非空字符串值
        static const QRegularExpression secret(QStringLiteral(R"(("(?:[^"]*/)?api_key"\s*:\s*")[^"]+)"));
        rawArguments.replace(secret, QStringLiteral("\\1••••"));
    }
    if (rawArguments.size() > 200) rawArguments = rawArguments.left(200) + QStringLiteral("…");
    const auto name = function.value("name").toString();
    const auto detail = name.isEmpty() ? error
        : (m_lang == 1 ? QStringLiteral("%1（工具 %2，模型参数 %3）") : QStringLiteral("%1 (tool %2, model arguments %3)")).arg(error, name, rawArguments);
    // 给模型的反馈必须可操作：协议类错误附修正提示，模型下一轮即可自纠而不是原样重发
    const auto hint = actionableHint(error, name, m_lang);
    // 熔断按"模型轮数"计：同轮并行多个相同错误只算一次（6.1-sol 实测会单轮并行 3 个同错调用），
    // 连续 3 个模型轮次同一错误码才终止，避免无限循环也避免误杀
    if (error != m_repeatError) { m_repeatError = error; m_repeatErrorRounds = 0; }
    if (!m_errorThisTurn) { ++m_repeatErrorRounds; m_errorThisTurn = true; }
    if (m_repeatErrorRounds >= 3) { fail(error); return; }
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
    emit workEvent(QJsonObject{{"phase", "end"}, {"tool", name},
        {"state", result.value("state").toString(result.value("executed").toBool() ? "executed" : "completed")},
        {"error", result.value("error").toString()}});
    QJsonObject toolMessage{{"role", "tool"}, {"tool_call_id", m_call["id"]},
        {"content", QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact))}};
    if (!image.isEmpty()) toolMessage[QStringLiteral("_image")] = image;
    if (isError) toolMessage["is_error"] = true;   // Anthropic tool_result.is_error / Gemini response.error；Chat/Responses 由 buildBody 去掉
    else { m_repeatError.clear(); m_repeatErrorRounds = 0; }   // 熔断只数连续错误轮：任何成功的工具调用都清零
    const auto isDemosaicActionEmpty = [&]() -> bool {
        if (name != "run_demosaic_action") return false;
        const QJsonArray output = result.value("output").toArray();
        if (output.isEmpty()) return true;
        static const QRegularExpression kZeroResultLine(
            QStringLiteral(R"(\b0\s+(?:candidates|switches)\b)"), QRegularExpression::CaseInsensitiveOption);
        for (const QJsonValue &v : output) {
            const QString line = v.toString().trimmed();
            if (line.isEmpty()) continue;
            if (line.contains(kZeroResultLine)
                || line.contains(QStringLiteral("no candidates"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("no mosaic switches"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("nothing found"), Qt::CaseInsensitive)) {
                continue;
            }
            return false;
        }
        return true;
    };
    const auto isDemosaicInspectEmpty = [&]() -> bool {
        if (name != "inspect_demosaic_scene") return false;
        if (result.contains(QStringLiteral("strongCount")))
            return result.value(QStringLiteral("strongCount")).toInt(0) == 0;
        const bool listsEmpty = result.value(QStringLiteral("renderers")).toArray().isEmpty()
            && result.value(QStringLiteral("cameraEffects")).toArray().isEmpty()
            && result.value(QStringLiteral("switches")).toArray().isEmpty();
        if (!listsEmpty) return false;
        for (const QJsonValue &v : result.value(QStringLiteral("log")).toArray()) {
            const QString line = v.toString();
            if (line.contains(QStringLiteral("Removing mozaic"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("Disabling"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("Replacing shared material"), Qt::CaseInsensitive))
                return false;
        }
        return true;
    };
    const bool passiveObservation = (name == QLatin1String("capture_game_screenshot"))
        || (name == QLatin1String("get_capabilities") && m_arguments.value(QStringLiteral("query")).toString().trimmed().isEmpty())
        || (name == QLatin1String("inspect_game_code")
            && result.contains(QStringLiteral("ilAvailable"))
            && !result.value(QStringLiteral("ilAvailable")).toBool());
    // round8 Task A：错误、空搜索、本任务出现过的同一「工具+参数+结果」= 无进展；其余都是进展
    const bool empty = isError || (name == "search_types" && result.value("total").toInt(-1) == 0)
        || ((name == "find_objects" || name == "search_values" || name == "find_game_stat") && result.value("candidates").toArray().isEmpty()
            && result.value("playerPrefs").toObject().value("entries").toArray().isEmpty()
            && result.value("uiMatches").toArray().isEmpty())
        || isDemosaicInspectEmpty()
        || (name == "find_mosaic_candidates"
            && (result.value("total").toInt(-1) == 0 || result.value("candidates").toArray().isEmpty()))
        || isDemosaicActionEmpty()
        || (name == "inspect_game_progression"
            && m_turnBackend == ActiveBackend::Unity
            && result.value("playData").toArray().isEmpty()
            && result.value("progressionStates").toArray().isEmpty()
            && result.value("conditionAssets").toArray().isEmpty()
            && result.value("textAssets").toArray().isEmpty()
            && result.value("playerPrefs").toObject().value("entries").toArray().isEmpty()
            && result.value("saveFiles").toObject().value("files").toArray().isEmpty())
        || (name == "inspect_game_code"
            && result.value("matches").toArray().isEmpty()
            && result.value("instructions").toArray().isEmpty()
            && result.value("metadataStrings").toObject().value("matches").toArray().isEmpty()
            && result.value("types").toArray().isEmpty())
        || (name == "mem_locate_value"
            && m_arguments.value("action").toString() != "reset"
            && result.value("totalHits").toInteger(-1) == 0);
    const auto seen = m_seenResults.size();
    if (!empty && !passiveObservation) m_seenResults.insert(qHash(confirmationKey(name, m_arguments) + toolMessage.value("content").toString()));
    m_roundProgress |= m_seenResults.size() > seen;
    if (!isError) {
        if (name == QLatin1String("inspect_object") || name == QLatin1String("read_member")
            || name == QLatin1String("get_app_state") || name == QLatin1String("read_playdata")
            || name == QLatin1String("inspect_player_and_world") || name == QLatin1String("inspect_game_progression")
            || name == QLatin1String("inspect_demosaic_scene") || name == QLatin1String("list_hooks")
            || name == QLatin1String("mem_read") || name == QLatin1String("mem_find_writers")) {
            m_roundHadTargetedRead = true;
        } else if (name == QLatin1String("get_capabilities") || name == QLatin1String("find_objects")
            || name == QLatin1String("inspect_game_code") || name == QLatin1String("search_values")
            || name == QLatin1String("find_game_stat") || name == QLatin1String("capture_game_screenshot")
            || (name == QLatin1String("search_types") && m_readOnlyExploreRounds > 0)) {
            m_roundHadBroadExplore = true;
        }
    }
    m_messages.append(toolMessage);
    if (!image.isEmpty()) agentctx::stripExcessImages(m_messages, 2);
    ++m_callIndex; m_stage.clear();
    nextTool();
}
