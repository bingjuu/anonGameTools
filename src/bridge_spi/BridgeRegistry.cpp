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

void BridgeRegistry::unregisterFactory(const QString &bridgeKey)
{
    if (bridgeKey.trimmed().isEmpty()) return;
    QMutexLocker locker(&m_mutex);
    m_factories.remove(bridgeKey.trimmed().toLower());
}

void BridgeRegistry::registerLaunchHook(const QString &bridgeKey, BridgeLaunchHook hook)
{
    if (bridgeKey.trimmed().isEmpty()) return;
    QMutexLocker locker(&m_mutex);
    const QString key = bridgeKey.trimmed().toLower();
    if (!hook) m_launchHooks.remove(key);
    else m_launchHooks.insert(key, std::move(hook));
}

BridgeLaunchHook BridgeRegistry::launchHook(const QString &bridgeKey) const
{
    QMutexLocker locker(&m_mutex);
    return m_launchHooks.value(bridgeKey.trimmed().toLower());
}

void BridgeRegistry::registerAttachHook(const QString &bridgeKey, BridgeAttachHook hook)
{
    if (bridgeKey.trimmed().isEmpty()) return;
    QMutexLocker locker(&m_mutex);
    const QString key = bridgeKey.trimmed().toLower();
    if (!hook) m_attachHooks.remove(key);
    else m_attachHooks.insert(key, std::move(hook));
}

BridgeAttachHook BridgeRegistry::attachHook(const QString &bridgeKey) const
{
    QMutexLocker locker(&m_mutex);
    return m_attachHooks.value(bridgeKey.trimmed().toLower());
}

BridgeRegistry::ScopedFactory::ScopedFactory(const QString &bridgeKey, BridgeFactory factory)
    : m_key(bridgeKey.trimmed().toLower())
{
    auto &reg = BridgeRegistry::instance();
    if (m_key.isEmpty() || !factory) return;
    QMutexLocker locker(&reg.m_mutex);
    if (reg.m_factories.contains(m_key)) {
        m_hadPrevious = true;
        m_previous = reg.m_factories.value(m_key);
    }
    reg.m_factories.insert(m_key, std::move(factory));
}

BridgeRegistry::ScopedFactory::~ScopedFactory()
{
    if (m_key.isEmpty()) return;
    auto &reg = BridgeRegistry::instance();
    QMutexLocker locker(&reg.m_mutex);
    if (m_hadPrevious && m_previous) {
        reg.m_factories.insert(m_key, std::move(m_previous));
    } else {
        reg.m_factories.remove(m_key);
    }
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
