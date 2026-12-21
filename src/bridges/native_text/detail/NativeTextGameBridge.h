// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/IGameBridge.h"
#include "NativeTextBridge.h"

namespace agt::bridges::detail {

class NativeTextGameBridge final : public agt::spi::IGameBridge
{
    Q_OBJECT
public:
    explicit NativeTextGameBridge(QObject *parent = nullptr);
    ~NativeTextGameBridge() override;

    QString bridgeKey() const override { return QStringLiteral("native-text"); }
    engine::BridgeFacets facets() const override { return engine::BridgeFacet::LiveTranslation; }
    agt::spi::EngineCapabilities capabilities() const override { return m_capabilities; }
    agt::spi::BridgeState state() const override { return m_state; }
    GameSession session() const override { return m_session; }
    QPair<QString, QString> liveReadyBadge() const override
    {
        return {QStringLiteral("原位文本钩子已就绪"), QStringLiteral("In-place text hook ready")};
    }
    bool prefersAsyncDetach() const override { return true; }
    bool usesPidScopedDetach() const override { return true; }
    bool supportsLazyLiveAttach() const override { return true; }

    bool isAttached(qint64 pid = 0) const override;
    bool isAttaching() const override;
    bool isTranslationEnabled() const override { return m_nativeText.isEnabled(); }
    bool isHooksReady() const override { return m_nativeText.isHooksReady(); }

    void attachExisting(const agt::spi::BridgeAttachParams &params,
                        std::function<void(bool ok, const QString &error)> onDone = {}) override;
    bool attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut = nullptr) override;
    void detach(qint64 pid = 0) override;
    void detachAsync(qint64 pid = 0) override;

    bool setTranslationEnabled(bool enabled,
                               QString *errorOut = nullptr,
                               std::function<void(bool ok, const QString &error)> onDone = {}) override;
    QVariantMap diagnostics() const override;

private:
    void setState(agt::spi::BridgeState next);

    NativeTextBridge m_nativeText;
    quint64 m_generation = 0;
    agt::spi::BridgeState m_state = agt::spi::BridgeState::Disconnected;
    agt::spi::EngineCapabilities m_capabilities;
    GameSession m_session;
};

} // namespace agt::bridges::detail
