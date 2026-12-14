// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "agent/IAgentGameBackend.h"
#include "agent/UnityAgentController.h"
#include "detail/AgentBackendImpls.h"
#include "gamedata/GameDataIndex.h"
#include "memory/MemoryCheatEngine.h"

#include <QJsonArray>
#include <QPointer>
#include <QSet>

namespace agt::agent {

namespace {

class UnityGameBackend final : public IAgentGameBackend
{
public:
    explicit UnityGameBackend(agt::spi::IGameBridge *bridge)
        : m_bridge(bridge) {}

    GameBackendKind kind() const override { return GameBackendKind::Unity; }
    QString backendKey() const override { return QStringLiteral("unity"); }

    bool isConnected() const override
    {
        return m_bridge && m_bridge->bridgeKey() == QLatin1String("unity") && m_bridge->isConnected();
    }

    bool matchesSession(const GameSession &session) const override
    {
        if (session.sessionId.isEmpty()) return true;
        if (!isConnected()) return false;
        const GameSession cur = m_bridge->session();
        return session.sessionId == cur.sessionId
            && session.pid == cur.pid
            && session.runtime == cur.runtime
            && session.token == cur.token;
    }

    QJsonObject normalizeCapabilities(const QJsonObject &rawCaps) const override
    {
        return rawCaps;
    }

    void dispatch(const QString &path,
                  const QJsonObject &args,
                  const QString &stage,
                  const QJsonObject &,
                  const QJsonObject &,
                  const BackendDispatchCallbacks &callbacks) override
    {
        const QString ctrlState = stage == QLatin1String("write") ? QStringLiteral("writing")
                                : stage == QLatin1String("verify") ? QStringLiteral("verifying")
                                                                   : QStringLiteral("reading");
        if (callbacks.onStageStarted) callbacks.onStageStarted(stage, ctrlState);
        const QString reqId = m_bridge
            ? m_bridge->invoke(path, path == QLatin1String("/capabilities") ? QByteArrayLiteral("GET") : QByteArrayLiteral("POST"), args)
            : QString();
        if (callbacks.onRequestIssued) callbacks.onRequestIssued(reqId);
        if (reqId.isEmpty() && callbacks.onFail) {
            callbacks.onFail(QStringLiteral("session-disconnected"), QStringLiteral("failed"));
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
};

} // namespace

QJsonObject normalizeBackendCapabilities(GameBackendKind kind, const QJsonObject &rawCaps)
{
    if (kind != GameBackendKind::WebCdp && kind != GameBackendKind::RenPy) {
        return rawCaps;
    }
    QJsonObject out = rawCaps;
    const bool isWeb = (kind == GameBackendKind::WebCdp);
    out[QStringLiteral("runtime")] = isWeb ? QStringLiteral("web-cdp") : QStringLiteral("renpy");

    QSet<QString> capSet;
    for (const QJsonValue &v : rawCaps.value(QStringLiteral("capabilities")).toArray()) {
        capSet.insert(v.toString());
    }
    const auto hasCap = [&](const char *name) {
        return capSet.isEmpty() || capSet.contains(QLatin1String(name));
    };
    const QJsonObject avail{{QStringLiteral("status"), QStringLiteral("available")}};
    if (hasCap("stats.find") || hasCap("values.search")) out[QStringLiteral("values.search")] = avail;
    if (hasCap("object.inspect")) out[QStringLiteral("object.inspect")] = avail;
    if (hasCap("member.read")) out[QStringLiteral("members.read")] = avail;
    if (hasCap("member.write")) out[QStringLiteral("members.write")] = avail;
    if (hasCap("progression.inspect")) out[QStringLiteral("progression")] = avail;
    if (hasCap("cheats.apply")) out[QStringLiteral("cheats.apply")] = avail;
    if (hasCap("mosaic.candidates") || hasCap("mosaic.apply")) out[QStringLiteral("mosaic.basic")] = avail;
    if (hasCap("speed.set")) out[QStringLiteral("timeScale")] = avail;
    return out;
}

std::unique_ptr<IAgentGameBackend> createBridgeBackend(agt::spi::IGameBridge *bridge)
{
    if (!bridge) return nullptr;
    const QString key = bridge->bridgeKey();
    if (key == QLatin1String("unity")) {
        return std::make_unique<UnityGameBackend>(bridge);
    }
    if (key == QLatin1String("web-cdp")) {
        return detail::createWebCdpGameBackend(bridge);
    }
    if (key == QLatin1String("renpy")) {
        return detail::createRenPyGameBackend(bridge);
    }
    return nullptr;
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
