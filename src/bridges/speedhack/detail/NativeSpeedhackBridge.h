// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/IGameBridge.h"
#include "NativeSpeedhack.h"

namespace agt::bridges::detail {

class NativeSpeedhackBridge final : public agt::spi::IGameBridge
{
    Q_OBJECT
public:
    explicit NativeSpeedhackBridge(QObject *parent = nullptr);
    ~NativeSpeedhackBridge() override;

    QString bridgeKey() const override { return QStringLiteral("native-speedhack"); }
    engine::BridgeFacets facets() const override { return engine::BridgeFacet::SpeedControl; }
    agt::spi::EngineCapabilities capabilities() const override { return m_capabilities; }
    agt::spi::BridgeState state() const override { return m_state; }
    GameSession session() const override { return m_session; }

    void attachExisting(const agt::spi::BridgeAttachParams &params,
                        std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut = nullptr) override;
    void detach(qint64 pid = 0) override;
    void redirectPid(qint64 newPid) override;

    bool setSpeedMultiplier(double multiplier,
                            QString *errorOut = nullptr,
                            std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool restoreSpeedSync(int timeoutMs = 1500) override;
    double currentSpeed(qint64 pid = 0) const override;
    bool isSpeedInjected(qint64 pid = 0) const override;
    QVariantMap diagnostics() const override;

private:
    void setState(agt::spi::BridgeState next);

    NativeSpeedhack m_speedhack;
    qint64 m_pid = 0;
    bool m_hasAntiCheat = false;
    agt::spi::BridgeState m_state = agt::spi::BridgeState::Disconnected;
    agt::spi::EngineCapabilities m_capabilities;
    GameSession m_session;
};

} // namespace agt::bridges::detail
