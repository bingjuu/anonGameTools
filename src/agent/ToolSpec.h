// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "detect/EngineDetector.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <functional>

class UnityAgentController;

namespace agt::agent {

class IAgentGameBackend;

enum class ToolDomain : quint8 {
    Bridge = 0,
    Memory,
    App,
    GameData,
    Interaction
};

enum class ProgressKind : quint8 {
    TargetedRead = 0,
    BroadExplore,
    BroadExploreAfterFirst,
    PassiveObservation,
    Mutation,
    Interaction,
    Neutral
};

enum class ConfirmPolicy : quint8 {
    None = 0,
    ConfirmationCard,
    KeyInputCard
};

enum class SafetyTier : quint8 {
    T0 = 0,
    T1 = 1,
    T2 = 2,
    T3 = 3
};

enum class CapabilityMatchMode : quint8 {
    All = 0,
    Any = 1
};

enum class FallbackPolicy : quint8 {
    None = 0,
    MemoryOopOnMissingStatFinder = 1
};

struct BilingualTitle {
    QString en;
    QString zh;
};

struct ToolAvailabilityContext {
    QJsonObject caps;
    QString runtime;
    QString sessionId;
    qint64 sessionPid = 0;
    bool visionEnabled = false;
    QString gameDir;
    bool hasMemoryEngine = false;
    bool hasGameDatabase = false;
    bool supportsDemosaicConfigTools = false;
    bool supportsIl2CppCodeFallback = false;
    bool supportsRuntimeDatabase = false;
    bool supportsGameDatabaseTool = false;
    engine::EngineProfile activeEngineProfile;
    qint64 activeEnginePid = 0;

    bool hasCap(const char *key) const
    {
        return caps.value(QLatin1String(key)).toObject().value(QLatin1String("status"))
            == QLatin1String("available");
    }

    bool hasCap(const QString &key) const
    {
        return caps.value(key).toObject().value(QLatin1String("status"))
            == QLatin1String("available");
    }
};

struct ToolSchemaContext {
    int lang = 1;
    QJsonObject requestCaps;
    QJsonObject appState;

    QString replyLanguage() const
    {
        return lang == 1 ? QStringLiteral("Simplified Chinese") : QStringLiteral("English");
    }
};

struct ToolContext {
    QString toolName;
    QString callId;
    QString rawArguments;
    QJsonObject args;
    int lang = 1;
    UnityAgentController *controller = nullptr;
    IAgentGameBackend *backend = nullptr;
    const QJsonObject *appState = nullptr;

    std::function<void(const QJsonObject &result, bool isError, const QJsonObject &image)> complete;
    std::function<void(const QString &error, const QString &execution, const QJsonObject &extra)> toolError;
    std::function<void(const QString &reason, const QString &state)> fail;
    std::function<void(const QJsonObject &summary)> requestConfirm;
    std::function<void(const QString &question)> requestQuestion;
    std::function<bool()> isActive;
    std::function<bool()> sameSession;
    std::function<bool(const QString &tool, const QJsonObject &args)> isRepliedAuthorized;
    std::function<void()> clearRepliedKey;
    std::function<void(const QString &path, const QJsonObject &args, const QString &stage)> sendBridge;
    std::function<QJsonObject(const QString &objectId)> lookupInspection;
};

using ConfirmSummaryFn = std::function<QJsonObject(const ToolContext &ctx)>;
using ErrorHintFn = std::function<QString(const QString &error, int lang)>;
using ArgMapperFn = std::function<QJsonObject(const QJsonObject &args, QString *validationError, QJsonObject *validationExtra)>;

struct ToolSpec {
    QString name;
    ToolDomain domain = ToolDomain::Bridge;
    int schemaOrder = 500;
    QString displayLabelEn;
    QString displayLabelZh;
    SafetyTier safetyTier = SafetyTier::T1;
    bool mutating = false;
    ConfirmPolicy confirmPolicy = ConfirmPolicy::None;
    bool listInConfirmationPrompt = false;
    bool emitWorkEvents = true;
    ProgressKind progressKind = ProgressKind::Neutral;
    QString bridgeRoute;
    QString bridgeStage = QStringLiteral("tool");
    QStringList requiredCapabilities;
    CapabilityMatchMode capabilityMatchMode = CapabilityMatchMode::All;
    QStringList secretArgKeys;
    FallbackPolicy fallbackPolicy = FallbackPolicy::None;

    std::function<bool(const ToolAvailabilityContext &)> availabilityPred;
    std::function<QString(const ToolSchemaContext &)> descriptionBuilder;
    std::function<QJsonObject(const ToolSchemaContext &)> parametersBuilder;
    std::function<BilingualTitle(const QJsonObject &summary)> confirmTitleBuilder;
    ConfirmSummaryFn confirmSummaryFn;
    ErrorHintFn errorHintFn;
    ArgMapperFn argMapper;
    std::function<bool(const QJsonObject &args, const QJsonObject &result, const QString &backendKey)> isEmptyResultPred;
    std::function<bool(const QJsonObject &args, const QJsonObject &result)> isPassiveObservationPred;
    std::function<void(ToolContext &ctx)> handler;
    std::function<void(ToolContext &ctx)> confirmHandler;

    bool matchesCapabilities(const ToolAvailabilityContext &ctx) const
    {
        if (requiredCapabilities.isEmpty()) return true;
        if (capabilityMatchMode == CapabilityMatchMode::Any) {
            for (const QString &cap : requiredCapabilities) {
                if (ctx.hasCap(cap)) return true;
            }
            return false;
        }
        for (const QString &cap : requiredCapabilities) {
            if (!ctx.hasCap(cap)) return false;
        }
        return true;
    }

    bool isAvailable(const ToolAvailabilityContext &ctx) const
    {
        const bool capOk = matchesCapabilities(ctx)
            || (fallbackPolicy == FallbackPolicy::MemoryOopOnMissingStatFinder && ctx.hasMemoryEngine);
        return capOk && (!availabilityPred || availabilityPred(ctx));
    }

    BilingualTitle resolveConfirmTitle(const QJsonObject &summary) const
    {
        if (confirmTitleBuilder) {
            const BilingualTitle t = confirmTitleBuilder(summary);
            if (!t.en.isEmpty() || !t.zh.isEmpty()) return t;
        }
        return {QStringLiteral("Confirm change"), QStringLiteral("确认修改")};
    }
};

} // namespace agt::agent
