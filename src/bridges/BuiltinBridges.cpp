// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "bridges/BuiltinBridges.h"

#include "bridge_spi/BridgeRegistry.h"
#include "bridges/memory_oop/detail/MemoryOopGameBridge.h"
#include "bridges/native_text/detail/NativeTextGameBridge.h"
#include "bridges/nwjs/detail/NwjsPluginBridge.h"
#include "bridges/renpy/detail/RenPyGameBridge.h"
#include "bridges/rgss/detail/RgssGameBridge.h"
#include "bridges/speedhack/detail/NativeSpeedhackBridge.h"
#include "bridges/ue4ss/detail/Ue4ssGameBridge.h"
#include "bridges/unity/detail/UnityGameBridge.h"
#include "bridges/web/detail/WebCdpGameBridge.h"

#include <mutex>

namespace agt::bridges {

void registerBuiltinBridges()
{
    static std::once_flag once;
    std::call_once(once, []() {
        auto &reg = agt::spi::BridgeRegistry::instance();

        reg.registerFactory(QStringLiteral("unity"), [](QObject *parent) {
            return std::make_unique<detail::UnityGameBridge>(parent);
        });
        reg.registerFactory(QStringLiteral("web-cdp"), [](QObject *parent) {
            return std::make_unique<detail::WebCdpGameBridge>(parent);
        });
        reg.registerFactory(QStringLiteral("renpy"), [](QObject *parent) {
            return std::make_unique<detail::RenPyGameBridge>(parent);
        });
        reg.registerFactory(QStringLiteral("rgss"), [](QObject *parent) {
            return std::make_unique<detail::RgssGameBridge>(parent);
        });
        reg.registerFactory(QStringLiteral("ue4ss"), [](QObject *parent) {
            return std::make_unique<detail::Ue4ssGameBridge>(parent);
        });
        reg.registerFactory(QStringLiteral("native-text"), [](QObject *parent) {
            return std::make_unique<detail::NativeTextGameBridge>(parent);
        });
        reg.registerFactory(QStringLiteral("native-speedhack"), [](QObject *parent) {
            return std::make_unique<detail::NativeSpeedhackBridge>(parent);
        });
        reg.registerFactory(QStringLiteral("memory-oop"), [](QObject *parent) {
            return std::make_unique<detail::MemoryOopGameBridge>(parent);
        });

        reg.registerAssetProvider(QStringLiteral("web"), []() {
            return WebCdpBridge::loadRuntimeScript().toUtf8();
        });
        reg.registerAssetProvider(QStringLiteral("nwjs"), []() {
            return NwjsPluginBridge::loadPluginShellScript().toUtf8();
        });
        reg.registerAssetProvider(QStringLiteral("renpy"), []() {
            return RenPyBridge::loadBridgeScript().toUtf8();
        });
        reg.registerAssetProvider(QStringLiteral("ue4ss"), []() {
            return Ue4ssLiveBridge::loadTranslateLuaScript().toUtf8();
        });

        reg.registerStartupSweeper(QStringLiteral("renpy"), []() {
            return RenPyBridge::sweepPendingCleanups();
        });
        reg.registerStartupSweeper(QStringLiteral("nwjs"), []() {
            return NwjsPluginBridge::sweepPendingCleanups();
        });
        reg.registerStartupSweeper(QStringLiteral("ue4ss"), []() {
            return Ue4ssLiveBridge::sweepPendingCleanups();
        });
        reg.registerStartupSweeper(QStringLiteral("web_pkg"), []() {
            return WebCdpBridge::sweepPendingPackageBackups();
        });

        reg.registerProfileProbe(QStringLiteral("nwjs"), [](const engine::EngineProfile &profile) {
            if (profile.family == engine::RuntimeFamily::WebCdp
                && NwjsPluginBridge::detectFlavor(profile) == NwjsFlavor::SdkCandidate) {
                NwjsPluginBridge::probeBinaryAsync(profile);
            }
        });
    });
}

QByteArray runtimeAssetBytes(const QString &key)
{
    registerBuiltinBridges();
    return agt::spi::BridgeRegistry::instance().runtimeAssetBytes(key);
}

} // namespace agt::bridges
