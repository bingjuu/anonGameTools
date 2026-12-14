// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QJsonObject>
#include <QMetaType>
#include <QString>

namespace agt::spi {

struct EngineCapabilities {
    bool translationLive = false;
    bool speedhack = false;
    bool demosaic = false;
    bool memoryInspect = false;
    bool scriptObjects = false;
    bool playData = false;
    bool methodHooks = false;
    QString runtime;
    QJsonObject raw;
};

enum class BridgeState {
    Disconnected,
    Attaching,
    Connected,
    Degraded,
    Detaching
};

inline QString bridgeStateName(BridgeState state)
{
    switch (state) {
    case BridgeState::Disconnected: return QStringLiteral("disconnected");
    case BridgeState::Attaching:    return QStringLiteral("attaching");
    case BridgeState::Connected:    return QStringLiteral("connected");
    case BridgeState::Degraded:     return QStringLiteral("degraded");
    case BridgeState::Detaching:    return QStringLiteral("detaching");
    }
    return QStringLiteral("disconnected");
}

} // namespace agt::spi

Q_DECLARE_METATYPE(agt::spi::EngineCapabilities)
Q_DECLARE_METATYPE(agt::spi::BridgeState)
