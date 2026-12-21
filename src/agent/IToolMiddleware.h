// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "agent/ToolSpec.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QString>
#include <QStringList>
#include <memory>
#include <vector>

namespace agt::agent {

enum class MiddlewareAction : quint8 {
    Continue = 0,
    Handled,
    FailTurn
};

struct MiddlewareDecision {
    MiddlewareAction action = MiddlewareAction::Continue;
    QString reason;
    QString state;
    QJsonObject payload;
};

struct ToolCallEnvelope {
    const ToolSpec *spec = nullptr;
    QString toolName;
    QString callId;
    QString rawArguments;
    QJsonObject args;
    bool isError = false;
    QString errorCode;
    QJsonObject result;
    QJsonObject image;
    QString backendKey;
};

struct MiddlewareState {
    // Policy 1: 3-round identical-error circuit breaker
    QString repeatError;
    int repeatErrorRounds = 0;
    bool errorThisTurn = false;

    // Policies 3 & 4: 3x compaction fail stop + 1x context overflow retry
    int compactionFailures = 0;
    bool autoCompaction = true;
    bool overflowRetried = false;
    bool overflowCompactionRecordedFail = false;

    // Policy 5: single-use replied confirmation authorization
    QString pendingKey;
    QString repliedKey;
    quint64 modelTurnSeq = 0;
    quint64 repliedTurnSeq = 0;

    // Policy 7: stall note & 25-round / note+3-round check-in (+ explore/repeat progress tracking)
    QSet<size_t> seenResults;
    int rounds = 0;
    int stalledRounds = 0;
    int roundReset = 0;
    int readOnlyExploreRounds = 0;
    int repeatedProgressRounds = 0;
    bool roundProgress = false;
    bool noteSent = false;
    bool exploreReminderSent = false;
    bool roundHadTargetedRead = false;
    bool roundHadBroadExplore = false;
    QString lastProgressText;

    static constexpr int kReadOnlyExploreRemindRounds = 8;
    static constexpr int kReadOnlyExploreStopRounds = 10;

    void resetForNewTask();
    void resetForNewModelTurn();
    void clearRepliedKey();
    void resetProgressCounters(bool reenableNote);
};

class IToolMiddleware
{
public:
    virtual ~IToolMiddleware() = default;
    virtual QString name() const = 0;
    virtual MiddlewareDecision beforeExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state);
    virtual MiddlewareDecision afterExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state);
};

class SessionGuardMiddleware final : public IToolMiddleware
{
public:
    QString name() const override { return QStringLiteral("SessionGuard"); }
    MiddlewareDecision beforeExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state) override;
};

class SecretMaskingMiddleware final : public IToolMiddleware
{
public:
    QString name() const override { return QStringLiteral("SecretMasking"); }
    MiddlewareDecision beforeExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state) override;

    static QJsonValue maskSecrets(const QJsonValue &value);
    static QJsonValue maskSecrets(const QJsonValue &value, const QStringList &secretArgKeys);
    static QString maskRawArguments(const QString &rawArguments, const QStringList &secretArgKeys = {});
};

class ConfirmationGateMiddleware final : public IToolMiddleware
{
public:
    QString name() const override { return QStringLiteral("ConfirmationGate"); }
    MiddlewareDecision beforeExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state) override;

    static QString confirmationKey(const QString &tool, QJsonObject args);
    static bool isRepliedAuthorized(const QString &tool, const QJsonObject &args, const MiddlewareState &state);
    static bool isExplicitRejectionReply(const QString &text);
};

class BoundedOutputMiddleware final : public IToolMiddleware
{
public:
    QString name() const override { return QStringLiteral("BoundedOutput"); }
    static QStringList boundOutput(const QStringList &output);
    static QJsonArray boundedForModel(const QStringList &lines, const QString &label);
    static QString formatCommandListWithinBudget(QStringList commands, int budget = 4000);
};

class IdenticalErrorCircuitBreakerMiddleware final : public IToolMiddleware
{
public:
    QString name() const override { return QStringLiteral("IdenticalErrorCircuitBreaker"); }
    MiddlewareDecision afterExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state) override;

    // Returns true when the 3-round identical-error breaker trips.
    static bool recordError(const QString &error, MiddlewareState &state);
    static void recordSuccess(MiddlewareState &state);
};

enum class StallDecision : quint8 {
    Continue = 0,
    AttachNote,
    CheckIn
};

class StallAndCheckInMiddleware final : public IToolMiddleware
{
public:
    QString name() const override { return QStringLiteral("StallAndCheckIn"); }
    MiddlewareDecision afterExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state) override;

    static void recordToolResult(const ToolSpec *spec,
                                 const QString &toolName,
                                 const QJsonObject &args,
                                 const QJsonObject &result,
                                 const QString &compactContent,
                                 bool isError,
                                 const QString &backendKey,
                                 MiddlewareState &state);
    static StallDecision evaluateEndOfRound(MiddlewareState &state, QJsonArray &messages);
    static void recordAssistantProgressText(const QString &answer, MiddlewareState &state);
};

class CompactionOverflowMiddleware final : public IToolMiddleware
{
public:
    QString name() const override { return QStringLiteral("CompactionOverflow"); }

    // Returns true on the transition that disables auto-compaction (exact 3rd failure).
    static bool recordFailure(MiddlewareState &state);
    static void recordSuccess(MiddlewareState &state);
    static bool canRetryOverflow(const MiddlewareState &state);
    static void markOverflowRetried(MiddlewareState &state);
};

class ToolMiddlewarePipeline
{
public:
    void add(std::unique_ptr<IToolMiddleware> mw);
    MiddlewareDecision beforeExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state) const;
    MiddlewareDecision afterExecute(ToolCallEnvelope &env, ToolContext &ctx, MiddlewareState &state) const;

private:
    std::vector<std::unique_ptr<IToolMiddleware>> m_middlewares;
};

ToolMiddlewarePipeline createDefaultAgentMiddlewares();

} // namespace agt::agent
