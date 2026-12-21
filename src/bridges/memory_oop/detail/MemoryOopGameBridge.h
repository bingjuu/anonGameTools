// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/IGameBridge.h"
#include "memory/MemoryCheatEngine.h"

#include <atomic>

namespace agt::bridges::detail {

class MemoryOopGameBridge final : public agt::spi::IGameBridge
{
    Q_OBJECT
public:
    explicit MemoryOopGameBridge(QObject *parent = nullptr);
    ~MemoryOopGameBridge() override;

    QString bridgeKey() const override { return QStringLiteral("memory-oop"); }
    engine::BridgeFacets facets() const override { return engine::BridgeFacet::MemoryOop; }
    agt::spi::EngineCapabilities capabilities() const override { return m_capabilities; }
    agt::spi::BridgeState state() const override { return m_state; }
    GameSession session() const override { return m_session; }

    bool isAttached(qint64 pid = 0) const override;
    void attachExisting(const agt::spi::BridgeAttachParams &params,
                        std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut = nullptr) override;
    void detach(qint64 pid = 0) override;

    QString invoke(const QString &route,
                   const QByteArray &method,
                   const QJsonObject &args,
                   std::function<void(const agt::spi::BridgeRpcEnvelope &)> onDone,
                   int timeoutMs = 15000) override;

    QVariantMap diagnostics() const override;
    MemoryCheatEngine *memoryEngine() { return &m_engine; }

private:
    void setState(agt::spi::BridgeState next);
    void refreshCapabilities();

    MemoryCheatEngine m_engine;
    agt::spi::BridgeState m_state = agt::spi::BridgeState::Disconnected;
    agt::spi::EngineCapabilities m_capabilities;
    GameSession m_session;
    std::atomic<quint64> m_reqSeq{0};
};

} // namespace agt::bridges::detail
