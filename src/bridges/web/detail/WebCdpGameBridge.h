// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/IGameBridge.h"
#include "WebCdpBridge.h"
#include "bridges/nwjs/detail/NwjsPluginBridge.h"

#include <QSet>

namespace agt::bridges::detail {

class WebCdpGameBridge final : public agt::spi::IGameBridge
{
    Q_OBJECT
public:
    explicit WebCdpGameBridge(QObject *parent = nullptr);
    ~WebCdpGameBridge() override;

    QString bridgeKey() const override { return QStringLiteral("web-cdp"); }
    engine::BridgeFacets facets() const override
    {
        return engine::BridgeFacet::AgentRpc | engine::BridgeFacet::LiveTranslation | engine::BridgeFacet::SpeedControl;
    }
    agt::spi::EngineCapabilities capabilities() const override { return m_capabilities; }
    agt::spi::BridgeState state() const override { return m_state; }
    GameSession session() const override { return m_session; }

    QString liveBackendTag() const override { return QStringLiteral("web"); }
    bool allowSpeedFallbackOnAttachFailure() const override { return true; }
    bool needsBeforeValueOnAddWrite() const override { return true; }
    bool allowsUnobservedMosaicAction(const QJsonObject &action) const override;
    bool supportsCheatAction(const QString &actionType, const QJsonObject &requestCaps) const override;
    QString agentPromptHint() const override;
    QJsonObject normalizedAgentCapabilities(const QJsonObject &rawOverride = {}) const override;

    agt::spi::BridgeLaunchResult launchAndAttach(const agt::spi::BridgeLaunchParams &params) override;
    void attachExisting(const agt::spi::BridgeAttachParams &params,
                        std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut = nullptr) override;
    void detach(qint64 pid = 0) override;

    bool setTranslationEnabled(bool enabled,
                               QString *errorOut = nullptr,
                               std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool isTranslationEnabled() const override { return m_translationEnabled; }
    void updateTranslationEndpoint(const QString &baseUrl,
                                   const QString &sessionId,
                                   const QString &token,
                                   const QString &targetLang = {}) override;
    bool setDemosaicEnabled(bool enabled, QString *errorOut = nullptr) override;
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

    QString transportTag() const override;

private:
    void setState(agt::spi::BridgeState next);
    void updateCapabilitiesFromRaw(const QJsonObject &raw);
    void cleanupMountArtifacts();

    WebCdpBridge m_web;
    NwjsMountSession m_nwjsMount;
    QString m_patchedGameDir;
    QString m_patchedBackup;
    quint64 m_generation = 0;
    agt::spi::BridgeState m_state = agt::spi::BridgeState::Disconnected;
    agt::spi::EngineCapabilities m_capabilities;
    GameSession m_session;
    bool m_translationEnabled = false;
    double m_currentSpeed = 1.0;
    QSet<QString> m_cancelledRequests;
};

} // namespace agt::bridges::detail
