// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "agent/IAgentGameBackend.h"
#include "agent/IBackendAgentHooks.h"
#include "agent/UnityAgentController.h"
#include "bridge_spi/BridgeRpcCodec.h"
#include "gamedata/GameDataIndex.h"
#include "memory/MemoryCheatEngine.h"

#include <QPointer>

namespace agt::agent {

namespace {

bool isUncertainStage(const QString &stage)
{
    return stage == QLatin1String("write")
        || stage == QLatin1String("verify")
        || stage == QLatin1String("invoke")
        || stage == QLatin1String("command")
        || stage == QLatin1String("mosaic-apply")
        || stage == QLatin1String("cheats-apply");
}

class SpiGameBackend final : public IAgentGameBackend
{
public:
    explicit SpiGameBackend(agt::spi::IGameBridge *bridge)
        : m_bridge(bridge)
        , m_key(bridge ? bridge->bridgeKey() : QString()) {}

    QString backendKey() const override
    {
        return m_bridge ? m_bridge->bridgeKey() : m_key;
    }

    engine::BridgeFacets facets() const override
    {
        return m_bridge ? m_bridge->facets() : engine::BridgeFacets(engine::BridgeFacet::None);
    }

    bool isConnected() const override
    {
        return m_bridge && m_bridge->isConnected();
    }

    bool matchesSession(const GameSession &session) const override
    {
        if (!m_bridge) return false;
        const auto *hooks = BackendHooksRegistry::instance().find(backendKey());
        if (hooks && hooks->requiresExplicitSessionStart() && session.sessionId.isEmpty()) {
            return true;
        }
        return m_bridge->matchesSession(session);
    }

    QJsonObject normalizeCapabilities(const QJsonObject &rawCaps) const override
    {
        return m_bridge ? m_bridge->normalizedAgentCapabilities(rawCaps) : rawCaps;
    }

    void dispatch(const QString &path,
                  const QJsonObject &args,
                  const QString &stage,
                  const QJsonObject &,
                  const QJsonObject &evidence,
                  const BackendDispatchCallbacks &callbacks) override
    {
        if (!isConnected()) {
            if (callbacks.onFail) {
                callbacks.onFail(QStringLiteral("session-disconnected"),
                                 isUncertainStage(stage) ? QStringLiteral("unknown") : QStringLiteral("failed"));
            }
            return;
        }

        const QString ctrlState = stage == QLatin1String("write") ? QStringLiteral("writing")
                                : stage == QLatin1String("verify") ? QStringLiteral("verifying")
                                                                   : QStringLiteral("reading");
        if (callbacks.onStageStarted) callbacks.onStageStarted(stage, ctrlState);

        QJsonObject wireArgs = args;
        if (path == QLatin1String("/objects/write")
            && wireArgs.value(QStringLiteral("operation")).toString() == QLatin1String("add")
            && m_bridge->needsBeforeValueOnAddWrite()
            && !wireArgs.contains(QStringLiteral("_beforeValue"))
            && evidence.contains(QStringLiteral("before"))) {
            wireArgs.insert(QStringLiteral("_beforeValue"), evidence.value(QStringLiteral("before")));
        }

        const QByteArray method = (path == QLatin1String("/capabilities") || path == QLatin1String("/database/summary"))
            ? QByteArrayLiteral("GET")
            : QByteArrayLiteral("POST");

        struct InvokeState {
            bool returned = false;
            bool inlineFired = false;
            QString reqId;
            agt::spi::BridgeRpcEnvelope inlineEnv;
        };
        auto invokeState = std::make_shared<InvokeState>();
        const QString key = backendKey();

        auto dispatchEnv = [invokeState, path, stage, key, callbacks](const agt::spi::BridgeRpcEnvelope &env) {
            const QString reqId = !invokeState->reqId.isEmpty() ? invokeState->reqId : env.requestId;
            if (callbacks.isStillCurrent && !callbacks.isStillCurrent(reqId)) return;

            if (!env.ok) {
                if (env.result.value(QStringLiteral("_toolError")).toBool()) {
                    QJsonObject extra = env.result;
                    extra.remove(QStringLiteral("_toolError"));
                    if (callbacks.onToolError) {
                        callbacks.onToolError(env.error.isEmpty() ? QStringLiteral("bridge-error") : env.error,
                                              QStringLiteral("not-executed"), extra);
                    }
                    return;
                }
                if (callbacks.isSameSession && !callbacks.isSameSession()) {
                    if (callbacks.onFail) callbacks.onFail(QStringLiteral("session-changed"), QStringLiteral("failed"));
                    return;
                }
                const QString err = env.error.isEmpty() ? (key + QStringLiteral("-error")) : env.error;
                const auto *hooks = BackendHooksRegistry::instance().find(key);
                if (hooks && hooks->supportsRequestStatusReconcile()) {
                    if (callbacks.onRpcFailure && env.state == QLatin1String("error")) {
                        callbacks.onRpcFailure(reqId, path, err);
                        return;
                    }
                    if (callbacks.onEnvelope) {
                        callbacks.onEnvelope(reqId, path, env.toJson());
                    }
                    return;
                }
                if (agt::spi::isTransportFailureCode(err) && isUncertainStage(stage)) {
                    if (callbacks.onFail) callbacks.onFail(err, QStringLiteral("unknown"));
                    return;
                }
                if (callbacks.onEnvelope) {
                    callbacks.onEnvelope(reqId, path, QJsonObject{
                        {QStringLiteral("state"), QStringLiteral("not-executed")},
                        {QStringLiteral("error"), err},
                        {QStringLiteral("result"), env.result}
                    });
                }
                return;
            }

            if (callbacks.onEnvelope) {
                callbacks.onEnvelope(reqId, path, env.toJson());
            }
        };

        const QString issuedId = m_bridge->invoke(
            path, method, wireArgs,
            [invokeState, dispatchEnv](const agt::spi::BridgeRpcEnvelope &env) {
                if (!invokeState->returned) {
                    invokeState->inlineFired = true;
                    invokeState->inlineEnv = env;
                    return;
                }
                dispatchEnv(env);
            });
        invokeState->returned = true;
        invokeState->reqId = issuedId;
        if (callbacks.onRequestIssued) callbacks.onRequestIssued(issuedId);
        if (issuedId.isEmpty()) {
            if (callbacks.onFail) callbacks.onFail(QStringLiteral("session-disconnected"), QStringLiteral("failed"));
            return;
        }
        if (invokeState->inlineFired) {
            dispatchEnv(invokeState->inlineEnv);
        }
    }

    void cancelPending(const QString &requestId) override
    {
        if (m_bridge && !requestId.isEmpty()) {
            m_bridge->cancelRequest(requestId);
        }
    }

    void releaseResources(const QStringList &objectIds, const QStringList &snapshotIds) override
    {
        if (m_bridge) {
            m_bridge->releaseResources(objectIds, snapshotIds);
        }
    }

    void acknowledgeRequest(const QString &requestId) override
    {
        if (m_bridge && !requestId.isEmpty()) {
            m_bridge->acknowledge(requestId);
        }
    }

private:
    QPointer<agt::spi::IGameBridge> m_bridge;
    QString m_key;
};

} // namespace

std::unique_ptr<IAgentGameBackend> createBridgeBackend(agt::spi::IGameBridge *bridge)
{
    if (!bridge) return nullptr;
    if (!engine::hasFacet(bridge->facets(), engine::BridgeFacet::AgentRpc)) return nullptr;
    return std::make_unique<SpiGameBackend>(bridge);
}

// ---- MemoryGameBackend ----

MemoryGameBackend::MemoryGameBackend(MemoryCheatEngine *engine)
    : m_engine(engine) {}

bool MemoryGameBackend::isConnected() const
{
    return m_engine && m_engine->isAttached();
}

bool MemoryGameBackend::matchesSession(const GameSession &session) const
{
    if (!m_engine || !m_engine->isAttached()) return false;
    return session.pid <= 0 || m_engine->attachedProcess().pid == session.pid;
}

// ---- GameDatabaseBackend ----

GameDatabaseBackend::GameDatabaseBackend(std::shared_ptr<const gamedata::GameDatabase> db)
    : m_db(std::move(db)) {}

bool GameDatabaseBackend::isConnected() const
{
    return m_db && m_db->hasData();
}

QJsonObject GameDatabaseBackend::query(const QString &mode, const QJsonObject &args) const
{
    if (!m_db || !m_db->hasData()) {
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("available"), false},
            {QStringLiteral("mode"), mode},
            {QStringLiteral("message"), QStringLiteral("No pre-parsed game database is indexed for this engine; use runtime inspection tools.")}
        };
    }
    return gamedata::GameDataIndex::query(*m_db, mode, args);
}

// ---- AppHostBackend ----

AppHostBackend::AppHostBackend(const AgentAppHost *host)
    : m_host(host) {}

QJsonObject AppHostBackend::state() const
{
    return (m_host && m_host->state) ? m_host->state() : QJsonObject{};
}

void AppHostBackend::applyAsyncOrSync(const QString &tool, const QJsonObject &args,
                                      std::function<void(const QJsonObject &)> done) const
{
    if (m_host && m_host->applyAsync) {
        m_host->applyAsync(tool, args, std::move(done));
        return;
    }
    const QJsonObject res = (m_host && m_host->apply)
        ? m_host->apply(tool, args)
        : QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("app-host-unavailable")}};
    if (done) done(res);
}

} // namespace agt::agent
