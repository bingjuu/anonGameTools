// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/IGameBridge.h"
#include "CheatBridgeClient.h"

#include <QHash>

namespace agt::bridges::detail {

class UnityGameBridge final : public agt::spi::IGameBridge
{
    Q_OBJECT
public:
    explicit UnityGameBridge(QObject *parent = nullptr);
    ~UnityGameBridge() override;

    QString bridgeKey() const override { return QStringLiteral("unity"); }
    engine::BridgeFacets facets() const override
    {
        return engine::BridgeFacet::AgentRpc | engine::BridgeFacet::LiveTranslation | engine::BridgeFacet::SpeedControl;
    }
    bool noclipRequiresTarget() const override { return true; }
    agt::spi::EngineCapabilities capabilities() const override { return m_capabilities; }
    agt::spi::BridgeState state() const override { return m_state; }
    GameSession session() const override { return m_client.session(); }

    void attachExisting(const agt::spi::BridgeAttachParams &params,
                        std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut = nullptr) override;
    void detach(qint64 pid = 0) override;

    bool setTranslationEnabled(bool enabled,
                               QString *errorOut = nullptr,
                               std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool isTranslationEnabled() const override { return m_translationEnabled; }
    bool setSpeedMultiplier(double multiplier,
                            QString *errorOut = nullptr,
                            std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool restoreSpeedSync(int timeoutMs = 1500) override;
    double currentSpeed(qint64 pid = 0) const override { Q_UNUSED(pid); return m_currentSpeed; }

    QString invoke(const QString &route,
                   const QByteArray &method,
                   const QJsonObject &args,
                   std::function<void(const agt::spi::BridgeRpcEnvelope &)> onDone,
                   int timeoutMs = 15000) override;
    void cancelRequest(const QString &requestId) override;
    void cancelSession() override;

    void releaseResources(const QStringList &objects, const QStringList &snapshots) override;
    void acknowledge(const QString &requestId) override;
    bool acceptResponse(const CheatResponse &response) const override;

private:
    void setState(agt::spi::BridgeState next);
    void updateCapabilitiesFromRaw(const QJsonObject &raw);

    CheatBridgeClient m_client;
    quint64 m_generation = 0;
    bool m_suppressSessionDisconnect = false;
    agt::spi::BridgeState m_state = agt::spi::BridgeState::Disconnected;
    agt::spi::EngineCapabilities m_capabilities;
    bool m_translationEnabled = false;
    double m_currentSpeed = 1.0;
    QHash<QString, std::function<void(const agt::spi::BridgeRpcEnvelope &)>> m_callbacks;
};

} // namespace agt::bridges::detail
