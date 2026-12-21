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
using BridgeLaunchHook = std::function<BridgeLaunchResult(IGameBridge &, const BridgeLaunchParams &)>;
using BridgeAttachHook = std::function<void(IGameBridge &, const BridgeAttachParams &,
                                            std::function<void(bool ok, const QString &error)>)>;

class BridgeRegistry
{
public:
    static BridgeRegistry &instance();

    void registerFactory(const QString &bridgeKey, BridgeFactory factory);
    void unregisterFactory(const QString &bridgeKey);
    std::unique_ptr<IGameBridge> create(const QString &bridgeKey, QObject *parent = nullptr) const;
    bool hasBridge(const QString &bridgeKey) const;
    QStringList registeredKeys() const;

    void registerLaunchHook(const QString &bridgeKey, BridgeLaunchHook hook);
    BridgeLaunchHook launchHook(const QString &bridgeKey) const;

    void registerAttachHook(const QString &bridgeKey, BridgeAttachHook hook);
    BridgeAttachHook attachHook(const QString &bridgeKey) const;

    void registerAssetProvider(const QString &key, AssetProvider provider);
    QByteArray runtimeAssetBytes(const QString &key) const;

    void registerStartupSweeper(const QString &key, SweepHook hook);
    QHash<QString, int> runStartupSweepers() const;

    void registerProfileProbe(const QString &key, PreDetectHook hook);
    void probeDetectedProfile(const engine::EngineProfile &profile) const;

    class ScopedFactory
    {
    public:
        ScopedFactory(const QString &bridgeKey, BridgeFactory factory);
        ~ScopedFactory();
        ScopedFactory(const ScopedFactory &) = delete;
        ScopedFactory &operator=(const ScopedFactory &) = delete;

    private:
        QString m_key;
        BridgeFactory m_previous;
        bool m_hadPrevious = false;
    };

private:
    BridgeRegistry() = default;

    mutable QMutex m_mutex;
    QHash<QString, BridgeFactory> m_factories;
    QHash<QString, BridgeLaunchHook> m_launchHooks;
    QHash<QString, BridgeAttachHook> m_attachHooks;
    QHash<QString, AssetProvider> m_assets;
    QHash<QString, SweepHook> m_sweepers;
    QHash<QString, PreDetectHook> m_probes;
};

} // namespace agt::spi
