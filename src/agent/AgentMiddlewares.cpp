// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "agent/IToolMiddleware.h"
#include "foundation/LogManager.h"

#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>

namespace agt::agent {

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

// ---- MiddlewareState ----

void MiddlewareState::resetForNewTask()
{
    repeatError.clear();
    repeatErrorRounds = 0;
    errorThisTurn = false;
    overflowRetried = false;
    overflowCompactionRecordedFail = false;
    pendingKey.clear();
    clearRepliedKey();
    seenResults.clear();
    resetProgressCounters(/*reenableNote=*/true);
}

void MiddlewareState::resetForNewModelTurn()
{
    ++modelTurnSeq;
    errorThisTurn = false;
    roundProgress = false;
    roundReset = 0;
    roundHadTargetedRead = false;
    roundHadBroadExplore = false;
}

void MiddlewareState::clearRepliedKey()
{
    repliedKey.clear();
    repliedTurnSeq = 0;
}

void MiddlewareState::resetProgressCounters(bool reenableNote)
{
    rounds = 0;
    stalledRounds = 0;
    readOnlyExploreRounds = 0;
    repeatedProgressRounds = 0;
    exploreReminderSent = false;
    lastProgressText.clear();
    if (reenableNote) noteSent = false;
}

// ---- IToolMiddleware defaults ----

MiddlewareDecision IToolMiddleware::beforeExecute(ToolCallEnvelope &, ToolContext &, MiddlewareState &)
{
    return {};
}

MiddlewareDecision IToolMiddleware::afterExecute(ToolCallEnvelope &, ToolContext &, MiddlewareState &)
{
    return {};
}

// ---- 1. SessionGuardMiddleware ----

MiddlewareDecision SessionGuardMiddleware::beforeExecute(ToolCallEnvelope &, ToolContext &ctx, MiddlewareState &)
{
    if (ctx.isActive && !ctx.isActive()) {
        return {MiddlewareAction::Handled, QString(), QString(), {}};
    }
    if (ctx.sameSession && !ctx.sameSession()) {
        return {MiddlewareAction::FailTurn, QStringLiteral("session-changed"), QStringLiteral("failed"), {}};
    }
    return {};
}

// ---- 2. SecretMaskingMiddleware ----

namespace {

QJsonValue lookupSecretArgValue(const QJsonObject &obj, const QString &keyPath)
{
    if (obj.contains(keyPath)) return obj.value(keyPath);
    const int dot = keyPath.indexOf(QLatin1Char('.'));
    if (dot > 0) {
        const QString head = keyPath.left(dot);
        const QString tail = keyPath.mid(dot + 1);
        const QJsonValue child = obj.value(head);
        if (child.isObject()) {
            return lookupSecretArgValue(child.toObject(), tail);
        }
    }
    return QJsonValue::Undefined;
}

QJsonValue maskSecretsImpl(const QJsonValue &value, const QString &currentPath, const QSet<QString> &secretPaths)
{
    if (value.isArray()) {
        QJsonArray out;
        for (const auto &item : value.toArray()) out.append(maskSecretsImpl(item, currentPath, secretPaths));
        return out;
    }
    if (!value.isObject()) return value;
    auto object = value.toObject();
    for (auto it = object.begin(); it != object.end(); ++it) {
        const QString fullPath = currentPath.isEmpty() ? it.key() : (currentPath + QLatin1Char('.') + it.key());
        const bool isDefaultSecret = it.key() == QLatin1String("api_key") || it.key().endsWith(QLatin1String("/api_key"));
        const bool isDeclaredSecret = secretPaths.contains(fullPath);
        const bool hasNonEmptyValue = !it.value().isNull() && it.value() != QJsonValue(QString()) && !it.value().isObject() && !it.value().isArray();
        it.value() = (isDefaultSecret || isDeclaredSecret) && hasNonEmptyValue
            ? QJsonValue(QStringLiteral("••••"))
            : maskSecretsImpl(it.value(), fullPath, secretPaths);
    }
    return object;
}

} // namespace

MiddlewareDecision SecretMaskingMiddleware::beforeExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &)
{
    if (!env.spec || env.spec->secretArgKeys.isEmpty()) return {};
    for (const QString &keyPath : env.spec->secretArgKeys) {
        const QJsonValue value = lookupSecretArgValue(env.args, keyPath);
        if (!value.isUndefined() && !value.isNull() && value != QJsonValue(QString())) {
            if (ctx.toolError) ctx.toolError(QStringLiteral("key-needs-input-card"), QStringLiteral("not-executed"), {});
            return {MiddlewareAction::Handled, QStringLiteral("key-needs-input-card"), QStringLiteral("not-executed"), {}};
        }
    }
    return {};
}

QJsonValue SecretMaskingMiddleware::maskSecrets(const QJsonValue &value)
{
    return maskSecrets(value, {});
}

QJsonValue SecretMaskingMiddleware::maskSecrets(const QJsonValue &value, const QStringList &secretArgKeys)
{
    QSet<QString> paths;
    for (const QString &k : secretArgKeys) {
        if (!k.isEmpty()) paths.insert(k);
    }
    return maskSecretsImpl(value, QString(), paths);
}

QString SecretMaskingMiddleware::maskRawArguments(const QString &rawArguments, const QStringList &secretArgKeys)
{
    QString raw = rawArguments.trimmed();
    if (raw.isEmpty()) raw = QStringLiteral("{}");
    const auto parsed = QJsonDocument::fromJson(raw.toUtf8());
    if (parsed.isObject()) {
        raw = QString::fromUtf8(QJsonDocument(maskSecrets(parsed.object(), secretArgKeys).toObject()).toJson(QJsonDocument::Compact));
    } else {
        static const QRegularExpression secret(QStringLiteral(R"(("(?:[^"]*/)?api_key"\s*:\s*")[^"]+)"));
        raw.replace(secret, QStringLiteral("\\1••••"));
        for (const QString &keyPath : secretArgKeys) {
            if (keyPath.isEmpty()) continue;
            const int dot = keyPath.lastIndexOf(QLatin1Char('.'));
            const QString leaf = dot >= 0 ? keyPath.mid(dot + 1) : keyPath;
            if (leaf.isEmpty()) continue;
            const QRegularExpression re(QStringLiteral(R"(("%1"\s*:\s*")[^"]+)").arg(QRegularExpression::escape(leaf)));
            raw.replace(re, QStringLiteral("\\1••••"));
        }
    }
    if (raw.size() > 200) raw = raw.left(200) + QStringLiteral("…");
    return raw;
}

// ---- 3. ConfirmationGateMiddleware ----

MiddlewareDecision ConfirmationGateMiddleware::beforeExecute(ToolCallEnvelope &env, ToolContext &, MiddlewareState &state)
{
    if (!state.repliedKey.isEmpty() && state.modelTurnSeq > state.repliedTurnSeq
        && !state.repliedKey.startsWith(env.toolName + QLatin1Char('{'))) {
        state.clearRepliedKey();
    }
    return {};
}

QString ConfirmationGateMiddleware::confirmationKey(const QString &tool, QJsonObject args)
{
    args.remove(QStringLiteral("snapshotId"));
    args.remove(QStringLiteral("selectionRoot"));
    return tool + QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
}

bool ConfirmationGateMiddleware::isRepliedAuthorized(const QString &tool, const QJsonObject &args, const MiddlewareState &state)
{
    return !state.repliedKey.isEmpty()
        && state.modelTurnSeq == state.repliedTurnSeq + 1
        && confirmationKey(tool, args) == state.repliedKey;
}

bool ConfirmationGateMiddleware::isExplicitRejectionReply(const QString &text)
{
    QString core = text.trimmed().toLower();
    while (!core.isEmpty() && (core.back().isPunct() || core.back().isSpace())) {
        core.chop(1);
    }
    if (core.isEmpty()) return true;
    static const QSet<QString> kExactRefusals{
        QStringLiteral("no"), QStringLiteral("nope"), QStringLiteral("nah"),
        QStringLiteral("cancel"), QStringLiteral("stop"), QStringLiteral("abort"),
        QStringLiteral("reject"), QStringLiteral("deny"), QStringLiteral("decline"),
        QStringLiteral("never mind"), QStringLiteral("nevermind"), QStringLiteral("don't"),
        QStringLiteral("do not"), QStringLiteral("dont"),
        QStringLiteral("不"), QStringLiteral("不要"), QStringLiteral("不行"), QStringLiteral("不用"),
        QStringLiteral("不是"), QStringLiteral("不改"), QStringLiteral("别"), QStringLiteral("别改"),
        QStringLiteral("取消"), QStringLiteral("拒绝"), QStringLiteral("停止"), QStringLiteral("算了"),
        QStringLiteral("不同意"), QStringLiteral("放弃")
    };
    if (kExactRefusals.contains(core)) return true;
    static const QRegularExpression kPrefixRefusal(
        QStringLiteral(R"(^(?:no\b|nope\b|cancel\b|stop\b|abort\b|reject\b|don'?t\b|do\s+not\b|不要|不行|不用|不改|别|取消|拒绝|停止|算了|不同意))"),
        QRegularExpression::CaseInsensitiveOption);
    return kPrefixRefusal.match(core).hasMatch();
}

// ---- 4. BoundedOutputMiddleware ----

QStringList BoundedOutputMiddleware::boundOutput(const QStringList &output)
{
    constexpr int lineCap = 2000, headLines = 50, tailLines = 150, totalCap = 20000;
    const auto lines = output.join(QLatin1Char('\n')).split(QLatin1Char('\n'));
    const int count = lines.size();
    const auto size = [&](int i) { return qMin<int>(lines[i].size(), lineCap); };
    const auto capped = [&](int i) {
        return lines[i].size() > lineCap
            ? lines[i].left(lineCap) + QStringLiteral("… (%1 chars omitted from this line)").arg(lines[i].size() - lineCap)
            : lines[i];
    };
    int total = 0, cappedTotal = 0;
    bool longLine = false;
    for (int i = 0; i < count; ++i) {
        total += lines[i].size();
        cappedTotal += size(i);
        longLine |= lines[i].size() > lineCap;
    }
    QStringList bounded;
    if (count <= headLines + tailLines && cappedTotal <= totalCap) {
        if (!longLine) return output;
        for (int i = 0; i < count; ++i) bounded << capped(i);
        return bounded;
    }
    int used = 0, head = 0, tail = count;
    while (head < qMin(headLines, count) && used + size(head) <= totalCap / 4) used += size(head++);
    const int tailBegin = qMax(head, count - tailLines);
    while (tail > tailBegin && used + size(tail - 1) <= totalCap) used += size(--tail);
    for (int i = 0; i < head; ++i) bounded << capped(i);
    bounded << QStringLiteral("(%1 lines / %2 chars omitted from the middle, %3 chars in total; the full output was written to the run log. Retry with a narrower command if you need it.)")
        .arg(tail - head).arg(total - used).arg(total);
    for (int i = tail; i < count; ++i) bounded << capped(i);
    return bounded;
}

QJsonArray BoundedOutputMiddleware::boundedForModel(const QStringList &lines, const QString &label)
{
    const auto bounded = boundOutput(lines);
    if (bounded != lines) {
        LogManager::instance().addLog(
            QStringLiteral("[Agent] %1完整输出：<br>").arg(label)
            + lines.join(QLatin1Char('\n')).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")));
    }
    return QJsonArray::fromStringList(bounded);
}

QString BoundedOutputMiddleware::formatCommandListWithinBudget(QStringList commands, int budget)
{
    commands.removeDuplicates();
    commands.sort();
    QString listed = commands.join(QStringLiteral(", "));
    if (listed.size() <= budget) return listed;

    static const QRegularExpression separator(QStringLiteral("[._ ]"));
    QMap<QString, QStringList> groups;
    const auto regroup = [&](bool firstThree) {
        groups.clear();
        for (const auto &command : commands) {
            const int cut = firstThree ? 3 : command.indexOf(separator);
            groups[cut > 0 ? command.left(cut) : command] << command;
        }
        QStringList parts;
        for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
            parts << (it.value().size() == 1 ? it.value().first()
                                             : QStringLiteral("%1 (%2)").arg(it.key()).arg(it.value().size()));
        }
        return parts.join(QStringLiteral(", "));
    };
    listed = regroup(false);
    if (listed.size() > budget) listed = regroup(true);
    if (!groups.isEmpty()) {
        listed += QStringLiteral(" (%1 commands in total, grouped by prefix and shown as prefix (count); for exact command names and descriptions call get_capabilities with query, e.g. {\"query\":\"%2\"})")
            .arg(commands.size()).arg(groups.firstKey());
    }
    return listed;
}

// ---- 5. IdenticalErrorCircuitBreakerMiddleware ----

MiddlewareDecision IdenticalErrorCircuitBreakerMiddleware::afterExecute(ToolCallEnvelope &env, ToolContext &, MiddlewareState &state)
{
    if (!env.isError) {
        recordSuccess(state);
    }
    return {};
}

bool IdenticalErrorCircuitBreakerMiddleware::recordError(const QString &error, MiddlewareState &state)
{
    if (error != state.repeatError) {
        state.repeatError = error;
        state.repeatErrorRounds = 0;
    }
    if (!state.errorThisTurn) {
        ++state.repeatErrorRounds;
        state.errorThisTurn = true;
    }
    return state.repeatErrorRounds >= 3;
}

void IdenticalErrorCircuitBreakerMiddleware::recordSuccess(MiddlewareState &state)
{
    state.repeatError.clear();
    state.repeatErrorRounds = 0;
}

// ---- 6. StallAndCheckInMiddleware ----

MiddlewareDecision StallAndCheckInMiddleware::afterExecute(ToolCallEnvelope &env, ToolContext &, MiddlewareState &state)
{
    const QString compact = QString::fromUtf8(QJsonDocument(env.result).toJson(QJsonDocument::Compact));
    recordToolResult(env.spec, env.toolName, env.args, env.result, compact, env.isError, env.backendKey, state);
    return {};
}

void StallAndCheckInMiddleware::recordToolResult(const ToolSpec *spec,
                                                 const QString &toolName,
                                                 const QJsonObject &args,
                                                 const QJsonObject &result,
                                                 const QString &compactContent,
                                                 bool isError,
                                                 const QString &backendKey,
                                                 MiddlewareState &state)
{
    const bool passiveObservation = spec && (
        spec->progressKind == ProgressKind::PassiveObservation
        || (spec->isPassiveObservationPred && spec->isPassiveObservationPred(args, result)));
    const bool empty = isError || (spec && spec->isEmptyResultPred && spec->isEmptyResultPred(args, result, backendKey));

    const auto seenBefore = state.seenResults.size();
    if (!empty && !passiveObservation) {
        state.seenResults.insert(qHash(ConfirmationGateMiddleware::confirmationKey(toolName, args) + compactContent));
    }
    state.roundProgress |= (state.seenResults.size() > seenBefore);

    if (!isError && spec) {
        if (spec->progressKind == ProgressKind::TargetedRead) {
            state.roundHadTargetedRead = true;
        } else if (spec->progressKind == ProgressKind::BroadExplore
                   || spec->progressKind == ProgressKind::PassiveObservation
                   || (spec->progressKind == ProgressKind::BroadExploreAfterFirst && state.readOnlyExploreRounds > 0)) {
            state.roundHadBroadExplore = true;
        }
    }
}

StallDecision StallAndCheckInMiddleware::evaluateEndOfRound(MiddlewareState &state, QJsonArray &messages)
{
    if (state.modelTurnSeq > state.repliedTurnSeq) state.clearRepliedKey();
    if (state.roundReset) {
        state.resetProgressCounters(/*reenableNote=*/state.roundReset == 2);
    } else {
        ++state.rounds;
        if (state.roundHadTargetedRead) state.readOnlyExploreRounds = 0;
        else if (state.roundHadBroadExplore) ++state.readOnlyExploreRounds;
        state.stalledRounds = state.roundProgress ? 0 : state.stalledRounds + 1;
    }

    const bool shouldStopForExplore = state.readOnlyExploreRounds >= MiddlewareState::kReadOnlyExploreStopRounds
        || (state.exploreReminderSent && state.repeatedProgressRounds >= 2);
    const bool shouldStopForStall = state.rounds >= 25 || (state.noteSent && state.stalledRounds >= 3);
    if (shouldStopForExplore || shouldStopForStall) {
        return StallDecision::CheckIn;
    }

    const bool needExploreRemind = !state.exploreReminderSent
        && (state.readOnlyExploreRounds >= MiddlewareState::kReadOnlyExploreRemindRounds || state.repeatedProgressRounds >= 1);
    const bool needStallNote = !state.noteSent && state.stalledRounds >= 3;
    if ((needExploreRemind || needStallNote) && !messages.isEmpty()) {
        auto last = messages.last().toObject();
        auto content = QJsonDocument::fromJson(last.value(QStringLiteral("content")).toString().toUtf8()).object();
        if (needExploreRemind) {
            content[QStringLiteral("note")] = QStringLiteral(
                "Stop exploring and answer now: summarise the confirmed facts you have already found directly. "
                "If an exact threshold, hidden formula, or hardcoded logic cannot be read directly (for example because IL2CPP compiled it to native code or no matching data exists), "
                "state that honestly and clearly instead of repeating searches or progress updates. "
                "(请立刻汇总已查到的事实作答，若某项分界值/硬编码逻辑无法读取请直接如实说明。)");
            state.exploreReminderSent = true;
            if (needStallNote) { state.noteSent = true; state.stalledRounds = 0; }
        } else {
            content[QStringLiteral("note")] = QStringLiteral(
                "No progress in the last 3 rounds (results were empty, errors or repeats of earlier results). Stop searching now: "
                "in your reply, summarise in 1-2 sentences what you tried and found, then call ask_user offering: keep searching (say what you would try next), "
                "give more detail (e.g. the exact name or value shown on screen), or stop.");
            state.noteSent = true;
            state.stalledRounds = 0;
        }
        last[QStringLiteral("content")] = QString::fromUtf8(QJsonDocument(content).toJson(QJsonDocument::Compact));
        messages[messages.size() - 1] = last;
        return StallDecision::AttachNote;
    }
    return StallDecision::Continue;
}

void StallAndCheckInMiddleware::recordAssistantProgressText(const QString &answer, MiddlewareState &state)
{
    const QString normProgress = normalizeProgressText(answer);
    if (normProgress.isEmpty()) return;
    if (!state.lastProgressText.isEmpty() && isSimilarProgressText(state.lastProgressText, normProgress)) {
        ++state.repeatedProgressRounds;
    } else {
        state.repeatedProgressRounds = 0;
    }
    state.lastProgressText = normProgress;
}

// ---- 7. CompactionOverflowMiddleware ----

bool CompactionOverflowMiddleware::recordFailure(MiddlewareState &state)
{
    if (++state.compactionFailures < 3 || !state.autoCompaction) return false;
    state.autoCompaction = false;
    return true;
}

void CompactionOverflowMiddleware::recordSuccess(MiddlewareState &state)
{
    state.compactionFailures = 0;
}

bool CompactionOverflowMiddleware::canRetryOverflow(const MiddlewareState &state)
{
    return state.autoCompaction && !state.overflowRetried;
}

void CompactionOverflowMiddleware::markOverflowRetried(MiddlewareState &state)
{
    state.overflowRetried = true;
    state.overflowCompactionRecordedFail = false;
}

// ---- Pipeline ----

void ToolMiddlewarePipeline::add(std::unique_ptr<IToolMiddleware> mw)
{
    if (mw) m_middlewares.push_back(std::move(mw));
}

MiddlewareDecision ToolMiddlewarePipeline::beforeExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state) const
{
    for (const auto &mw : m_middlewares) {
        const MiddlewareDecision dec = mw->beforeExecute(env, ctx, state);
        if (dec.action != MiddlewareAction::Continue) return dec;
    }
    return {};
}

MiddlewareDecision ToolMiddlewarePipeline::afterExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state) const
{
    for (auto it = m_middlewares.rbegin(); it != m_middlewares.rend(); ++it) {
        const MiddlewareDecision dec = (*it)->afterExecute(env, ctx, state);
        if (dec.action != MiddlewareAction::Continue) return dec;
    }
    return {};
}

ToolMiddlewarePipeline createDefaultAgentMiddlewares()
{
    ToolMiddlewarePipeline pipeline;
    pipeline.add(std::make_unique<SessionGuardMiddleware>());
    pipeline.add(std::make_unique<ConfirmationGateMiddleware>());
    pipeline.add(std::make_unique<SecretMaskingMiddleware>());
    pipeline.add(std::make_unique<BoundedOutputMiddleware>());
    pipeline.add(std::make_unique<IdenticalErrorCircuitBreakerMiddleware>());
    pipeline.add(std::make_unique<StallAndCheckInMiddleware>());
    pipeline.add(std::make_unique<CompactionOverflowMiddleware>());
    return pipeline;
}

} // namespace agt::agent
