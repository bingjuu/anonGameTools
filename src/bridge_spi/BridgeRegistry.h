// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/IGameBridge.h"
#include "detect/EngineDetector.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

namespace agt::spi {

using BridgeFactory = std::function<std::unique_ptr<IGameBridge>(QObject *parent)>;
using AssetProvider = std::function<QByteArray()>;
using SweepHook = std::function<int()>;
using PreDetectHook = std::function<void(const engine::EngineProfile &)>;

class BridgeRegistry
{
public:
    static BridgeRegistry &instance();

    void registerFactory(const QString &bridgeKey, BridgeFactory factory);
    std::unique_ptr<IGameBridge> create(const QString &bridgeKey, QObject *parent = nullptr) const;
    bool hasBridge(const QString &bridgeKey) const;
    QStringList registeredKeys() const;

    void registerAssetProvider(const QString &key, AssetProvider provider);
    QByteArray runtimeAssetBytes(const QString &key) const;

    void registerStartupSweeper(const QString &key, SweepHook hook);
    QHash<QString, int> runStartupSweepers() const;

    void registerProfileProbe(const QString &key, PreDetectHook hook);
    void probeDetectedProfile(const engine::EngineProfile &profile) const;

private:
    BridgeRegistry() = default;

    mutable QMutex m_mutex;
    QHash<QString, BridgeFactory> m_factories;
    QHash<QString, AssetProvider> m_assets;
    QHash<QString, SweepHook> m_sweepers;
    QHash<QString, PreDetectHook> m_probes;
};

} // namespace agt::spi
