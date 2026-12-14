// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "bridge_spi/BridgeRegistry.h"

#include <QMutexLocker>

namespace agt::spi {

BridgeRegistry &BridgeRegistry::instance()
{
    static BridgeRegistry reg;
    return reg;
}

void BridgeRegistry::registerFactory(const QString &bridgeKey, BridgeFactory factory)
{
    if (bridgeKey.trimmed().isEmpty() || !factory) return;
    QMutexLocker locker(&m_mutex);
    m_factories.insert(bridgeKey.trimmed().toLower(), std::move(factory));
}

std::unique_ptr<IGameBridge> BridgeRegistry::create(const QString &bridgeKey, QObject *parent) const
{
    BridgeFactory fn;
    {
        QMutexLocker locker(&m_mutex);
        fn = m_factories.value(bridgeKey.trimmed().toLower());
    }
    return fn ? fn(parent) : nullptr;
}

bool BridgeRegistry::hasBridge(const QString &bridgeKey) const
{
    QMutexLocker locker(&m_mutex);
    return m_factories.contains(bridgeKey.trimmed().toLower());
}

QStringList BridgeRegistry::registeredKeys() const
{
    QMutexLocker locker(&m_mutex);
    QStringList keys = m_factories.keys();
    keys.sort();
    return keys;
}

void BridgeRegistry::registerAssetProvider(const QString &key, AssetProvider provider)
{
    if (key.trimmed().isEmpty() || !provider) return;
    QMutexLocker locker(&m_mutex);
    m_assets.insert(key.trimmed().toLower(), std::move(provider));
}

QByteArray BridgeRegistry::runtimeAssetBytes(const QString &key) const
{
    AssetProvider fn;
    {
        QMutexLocker locker(&m_mutex);
        fn = m_assets.value(key.trimmed().toLower());
    }
    return fn ? fn() : QByteArray{};
}

void BridgeRegistry::registerStartupSweeper(const QString &key, SweepHook hook)
{
    if (key.trimmed().isEmpty() || !hook) return;
    QMutexLocker locker(&m_mutex);
    m_sweepers.insert(key.trimmed().toLower(), std::move(hook));
}

QHash<QString, int> BridgeRegistry::runStartupSweepers() const
{
    QHash<QString, SweepHook> copy;
    {
        QMutexLocker locker(&m_mutex);
        copy = m_sweepers;
    }
    QHash<QString, int> counts;
    for (auto it = copy.cbegin(); it != copy.cend(); ++it) {
        if (it.value()) {
            counts.insert(it.key(), it.value()());
        }
    }
    return counts;
}

void BridgeRegistry::registerProfileProbe(const QString &key, PreDetectHook hook)
{
    if (key.trimmed().isEmpty() || !hook) return;
    QMutexLocker locker(&m_mutex);
    m_probes.insert(key.trimmed().toLower(), std::move(hook));
}

void BridgeRegistry::probeDetectedProfile(const engine::EngineProfile &profile) const
{
    QList<PreDetectHook> hooks;
    {
        QMutexLocker locker(&m_mutex);
        hooks = m_probes.values();
    }
    for (const auto &hook : hooks) {
        if (hook) hook(profile);
    }
}

} // namespace agt::spi
