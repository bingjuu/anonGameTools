// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/IGameBridge.h"
#include "Ue4ssLiveBridge.h"

#include <optional>

namespace agt::bridges::detail {

class Ue4ssGameBridge final : public agt::spi::IGameBridge
{
    Q_OBJECT
public:
    explicit Ue4ssGameBridge(QObject *parent = nullptr);
    ~Ue4ssGameBridge() override;

    QString bridgeKey() const override { return QStringLiteral("ue4ss"); }
    engine::BridgeFacets facets() const override { return engine::BridgeFacet::LiveTranslation; }
    agt::spi::EngineCapabilities capabilities() const override { return m_capabilities; }
    agt::spi::BridgeState state() const override { return m_state; }
    GameSession session() const override { return m_session; }
    QPair<QString, QString> liveReadyBadge() const override
    {
        return {QStringLiteral("UE4SS 翻译桥已就绪"), QStringLiteral("UE4SS translation bridge ready")};
    }
    bool reportsConfigUpdateFailure() const override { return true; }
    bool lastAttachSkippedOptional() const override { return m_lastAttachSkippedOptional; }

    bool isAttached(qint64 pid = 0) const override;
    bool isTranslationEnabled() const override { return m_enabled; }
    bool isHooksReady() const override { return m_mount.has_value() && m_mount->isMounted(); }

    void attachExisting(const agt::spi::BridgeAttachParams &params,
                        std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut = nullptr) override;
    void detach(qint64 pid = 0) override;
    void redirectPid(qint64 newPid) override;

    bool setTranslationEnabled(bool enabled,
                               QString *errorOut = nullptr,
                               std::function<void(bool ok, const QString &error)> onDone = {}) override;
    QVariantMap diagnostics() const override;

private:
    void setState(agt::spi::BridgeState next);

    std::optional<Ue4ssMountSession> m_mount;
    bool m_enabled = false;
    bool m_lastAttachSkippedOptional = false;
    agt::spi::BridgeState m_state = agt::spi::BridgeState::Disconnected;
    agt::spi::EngineCapabilities m_capabilities;
    GameSession m_session;
};

} // namespace agt::bridges::detail
