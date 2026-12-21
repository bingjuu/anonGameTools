// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/BridgeTypes.h"
#include "bridge_spi/IGameBridge.h"
#include "detect/EngineDescriptor.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

class MemoryCheatEngine;
struct AgentAppHost;
namespace gamedata {
struct GameDatabase;
}

namespace agt::agent {

struct BackendDispatchCallbacks {
    std::function<void(const QString &reqId, const QString &path, const QJsonObject &envelope)> onEnvelope;
    std::function<void(const QString &reqId, const QString &path, const QString &error)> onRpcFailure;
    std::function<void(const QString &reason, const QString &state)> onFail;
    std::function<void(const QString &error, const QString &execution, const QJsonObject &extra)> onToolError;
    std::function<void(const QString &bridgeId)> onRequestIssued;
    std::function<void(const QString &stage, const QString &controllerState)> onStageStarted;
    std::function<bool(const QString &reqId)> isStillCurrent;
    std::function<bool()> isSameSession;
};

class IAgentGameBackend
{
public:
    virtual ~IAgentGameBackend() = default;
    virtual QString backendKey() const = 0;
    virtual engine::BridgeFacets facets() const { return engine::BridgeFacet::None; }
    virtual bool isConnected() const = 0;
    virtual bool matchesSession(const GameSession &session) const = 0;
    virtual QJsonObject normalizeCapabilities(const QJsonObject &rawCaps) const = 0;
    virtual void dispatch(const QString &path,
                          const QJsonObject &args,
                          const QString &stage,
                          const QJsonObject &requestCaps,
                          const QJsonObject &evidence,
                          const BackendDispatchCallbacks &callbacks) = 0;
    virtual void cancelPending(const QString &requestId) = 0;
    virtual void releaseResources(const QStringList &objectIds, const QStringList &snapshotIds)
    {
        Q_UNUSED(objectIds);
        Q_UNUSED(snapshotIds);
    }
    virtual void acknowledgeRequest(const QString &requestId)
    {
        Q_UNUSED(requestId);
    }
};

std::unique_ptr<IAgentGameBackend> createBridgeBackend(agt::spi::IGameBridge *bridge);

class MemoryGameBackend final : public IAgentGameBackend
{
public:
    explicit MemoryGameBackend(MemoryCheatEngine *engine = nullptr);
    void setEngine(MemoryCheatEngine *engine) { m_engine = engine; }
    MemoryCheatEngine *engine() const { return m_engine; }

    QString backendKey() const override { return QStringLiteral("memory"); }
    engine::BridgeFacets facets() const override { return engine::BridgeFacet::MemoryOop; }
    bool isConnected() const override;
    bool matchesSession(const GameSession &session) const override;
    QJsonObject normalizeCapabilities(const QJsonObject &rawCaps) const override { return rawCaps; }
    void dispatch(const QString &, const QJsonObject &, const QString &,
                  const QJsonObject &, const QJsonObject &, const BackendDispatchCallbacks &) override {}
    void cancelPending(const QString &) override {}

private:
    MemoryCheatEngine *m_engine = nullptr;
};

class GameDatabaseBackend final : public IAgentGameBackend
{
public:
    explicit GameDatabaseBackend(std::shared_ptr<const gamedata::GameDatabase> db = {});
    void setDatabase(std::shared_ptr<const gamedata::GameDatabase> db) { m_db = std::move(db); }
    std::shared_ptr<const gamedata::GameDatabase> database() const { return m_db; }
    QJsonObject query(const QString &mode, const QJsonObject &args) const;

    QString backendKey() const override { return QStringLiteral("gamedata"); }
    bool isConnected() const override;
    bool matchesSession(const GameSession &session) const override { Q_UNUSED(session); return true; }
    QJsonObject normalizeCapabilities(const QJsonObject &rawCaps) const override { return rawCaps; }
    void dispatch(const QString &, const QJsonObject &, const QString &,
                  const QJsonObject &, const QJsonObject &, const BackendDispatchCallbacks &) override {}
    void cancelPending(const QString &) override {}

private:
    std::shared_ptr<const gamedata::GameDatabase> m_db;
};

class AppHostBackend final : public IAgentGameBackend
{
public:
    explicit AppHostBackend(const AgentAppHost *host = nullptr);
    void setHost(const AgentAppHost *host) { m_host = host; }
    QJsonObject state() const;
    void applyAsyncOrSync(const QString &tool, const QJsonObject &args,
                          std::function<void(const QJsonObject &)> done) const;

    QString backendKey() const override { return QStringLiteral("app-host"); }
    bool isConnected() const override { return m_host != nullptr; }
    bool matchesSession(const GameSession &session) const override { Q_UNUSED(session); return true; }
    QJsonObject normalizeCapabilities(const QJsonObject &rawCaps) const override { return rawCaps; }
    void dispatch(const QString &, const QJsonObject &, const QString &,
                  const QJsonObject &, const QJsonObject &, const BackendDispatchCallbacks &) override {}
    void cancelPending(const QString &) override {}

private:
    const AgentAppHost *m_host = nullptr;
};

} // namespace agt::agent
