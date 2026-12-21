// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/BridgeTypes.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

namespace agt::agent {

struct AgentHooksContext {
    const QString &gameDir;
    const QString &playerPrefsRootOverride;
    const GameSession &session;
    const QJsonObject &appState;
    const QJsonObject &requestCaps;
    const QJsonObject &arguments;
    QJsonObject &demosaicState;
    QJsonObject &evidence;
    QSet<QString> &observedObjects;
    QHash<QString, QJsonObject> &inspections;
    QJsonArray &hooks;
    std::function<void(const QString &path, const QJsonObject &args, const QString &stage)> sendBridge;
    std::function<void(const QJsonObject &result)> completeTool;
    std::function<void(const QString &error, const QString &execution, const QJsonObject &extra)> toolError;
    std::function<void(const QJsonObject &summary)> requestConfirmation;
    std::function<bool(const QString &tool, const QJsonObject &args)> isRepliedAuthorized;
    std::function<void()> clearRepliedKey;
    std::function<void(std::function<QJsonObject()> work, std::function<void(const QJsonObject &)> onDone)> runAsyncTool;
    std::function<void(const QString &gameDir)> emitDemosaicModulesChanged;
};

class IBackendAgentHooks
{
public:
    virtual ~IBackendAgentHooks() = default;

    virtual QString hookKey() const = 0;
    virtual bool requiresExplicitSessionStart() const { return false; }
    virtual bool supportsDemosaicConfigTools() const { return false; }
    virtual bool supportsIl2CppCodeFallback() const { return false; }
    virtual bool supportsRequestStatusReconcile() const { return false; }
    virtual bool releasesBridgeResourcesOnTaskEnd() const { return false; }
    virtual bool isEmptyProgressionResult(const QJsonObject &) const { return false; }
    virtual QStringList availableDemosaicModules(const QJsonObject &appState) const
    {
        Q_UNUSED(appState);
        return {};
    }

    virtual void enrichPrompt(const QJsonObject &appState,
                              const QJsonObject &requestCaps,
                              const QString &gameDir,
                              const QStringList &allowedNow,
                              const GameSession &session,
                              QString &demosaicSectionOut,
                              QString &routingSectionOut) const
    {
        Q_UNUSED(appState); Q_UNUSED(requestCaps); Q_UNUSED(gameDir);
        Q_UNUSED(allowedNow); Q_UNUSED(session);
        Q_UNUSED(demosaicSectionOut); Q_UNUSED(routingSectionOut);
    }

    virtual bool handleDemosaicConfig(AgentHooksContext &ctx, bool isSet) const
    {
        Q_UNUSED(ctx); Q_UNUSED(isSet); return false;
    }
    virtual bool applyDemosaicConfig(AgentHooksContext &ctx) const
    {
        Q_UNUSED(ctx); return false;
    }
    virtual bool completeDemosaicConfig(AgentHooksContext &ctx,
                                        const QJsonObject &live,
                                        const QString &status,
                                        const QString &detail) const
    {
        Q_UNUSED(ctx); Q_UNUSED(live); Q_UNUSED(status); Q_UNUSED(detail); return false;
    }
    virtual bool handleSetDemosaicModules(AgentHooksContext &ctx, QJsonObject &mutableArgs) const
    {
        Q_UNUSED(ctx); Q_UNUSED(mutableArgs); return false;
    }
    virtual bool saveDemosaicModules(AgentHooksContext &ctx) const
    {
        Q_UNUSED(ctx); return false;
    }
    virtual bool handleInspectDemosaicScene(AgentHooksContext &ctx) const
    {
        Q_UNUSED(ctx); return false;
    }
    virtual bool handleInspectGameCode(AgentHooksContext &ctx) const
    {
        Q_UNUSED(ctx); return false;
    }
    virtual bool onBridgeResult(AgentHooksContext &ctx,
                                const QString &path,
                                const QString &stage,
                                const QString &state,
                                const QJsonObject &envelope,
                                const QJsonObject &result) const
    {
        Q_UNUSED(ctx); Q_UNUSED(path); Q_UNUSED(stage); Q_UNUSED(state);
        Q_UNUSED(envelope); Q_UNUSED(result); return false;
    }
    virtual bool onBridgeFailure(AgentHooksContext &ctx,
                                 const QString &stage,
                                 const QString &error) const
    {
        Q_UNUSED(ctx); Q_UNUSED(stage); Q_UNUSED(error); return false;
    }
};

class BackendHooksRegistry
{
public:
    static BackendHooksRegistry &instance();

    void registerHooks(const QString &bridgeKey, std::shared_ptr<IBackendAgentHooks> hooks);
    void registerDefaultPreLaunchHooks(std::shared_ptr<IBackendAgentHooks> hooks);
    const IBackendAgentHooks *find(const QString &bridgeKey) const;
    const IBackendAgentHooks *defaultPreLaunchHooks() const;

private:
    BackendHooksRegistry() = default;
    void ensureBuiltinRegistered() const;

    mutable QMutex m_mutex;
    QHash<QString, std::shared_ptr<IBackendAgentHooks>> m_hooks;
    std::shared_ptr<IBackendAgentHooks> m_defaultPreLaunch;
};

void registerBuiltinAgentHooks();

} // namespace agt::agent
