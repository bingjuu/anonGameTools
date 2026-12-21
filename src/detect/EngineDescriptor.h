// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "detect/EngineDetector.h"

#include <QFlags>
#include <QList>
#include <QString>
#include <QtGlobal>

namespace engine {

enum class BridgeFacet : quint32 {
    None            = 0u,
    AgentRpc        = 1u << 0,
    LiveTranslation = 1u << 1,
    SpeedControl    = 1u << 2,
    MemoryOop       = 1u << 3
};
Q_DECLARE_FLAGS(BridgeFacets, BridgeFacet)
Q_DECLARE_OPERATORS_FOR_FLAGS(BridgeFacets)

inline constexpr bool hasFacet(BridgeFacets facets, BridgeFacet facet)
{
    return (facets & facet) == facet;
}

} // namespace engine

namespace agt::detect {

enum class EngineLaunchMode : quint8 {
    UnityManaged = 0,
    BridgeManaged = 1,
    DirectNative = 2
};

struct EngineDescriptor {
    engine::EngineKind kind = engine::EngineKind::Unknown;
    engine::RuntimeFamily family = engine::RuntimeFamily::Unknown;
    const char *kindId = "";
    const char *displayNameZh = "";
    const char *displayNameEn = "";
    const char *hintString = "";
    const char *bridgeKey = "";
    const char *gameDataKey = "";
    const char *offlineCodecKey = "";
    const char *imageScannerKey = "";
    const char *saveFinderKey = "";
    const char *speedStrategyKey = "";
    bool supportsTranslation = false;
    bool supportsDemosaic = false;
    bool supportsNativeBridge = false;
    bool supportsSpeedhack = false;
    bool isNwjsCandidate = false;
    bool usesExternalBrowser = false;

    // Wave 2 SPI & facet metadata (single owner for all engines).
    // BridgeFacet::MemoryOop denotes universal out-of-process memory fallback eligibility.
    engine::BridgeFacets facets = engine::BridgeFacet::MemoryOop;
    EngineLaunchMode launchMode = EngineLaunchMode::DirectNative;
    const char *memoryScanTypes = "i32,f32,f64,i64";
    const char *memoryEncodingHint = "standard (i32 / f32 / f64 / i64)";
    const char *fallbackTranslationBridgeKey = "";
    const char *defaultCapabilities = "";
    bool requiresPreLaunchDeploy = false;
    bool supportsPreLaunchAttach = false;
    bool supportsShippingPidRedirect = false;
    bool usesWebViewLauncher = false;
    bool allowNativeSpeedFallback = false;
    bool gameDataKeyUsesTargetPath = false;
    bool isIl2CppRuntime = false;
    bool needsPeArchProbe = false;
    bool omitFamilyInBadge = false;
    bool supportsRuntimeDatabase = false;
    bool supportsGameDatabaseTool = true;
    bool supportsRpgQuickActions = false;
    bool usesNativeMemoryConsoleMode = false;
    bool usesManagedAssetImageScanner = false;
    const char *liveTranslationLabelZh = "";
    const char *liveTranslationLabelEn = "";
    const char *demosaicOptionLabelZh = "";
    const char *demosaicOptionLabelEn = "";
    const char *launchNoteZh = "";
    const char *launchNoteEn = "";
    const char *defaultLiveHookBadgeZh = "";
    const char *defaultLiveHookBadgeEn = "";
};

struct ExternalEngineDescriptorSpec {
    QString kindId;
    QString displayNameZh;
    QString displayNameEn;
    QString hintString;
    QString bridgeKey;
    QString gameDataKey;
    QString offlineCodecKey;
    QString imageScannerKey = QStringLiteral("generic");
    QString saveFinderKey = QStringLiteral("generic");
    QString speedStrategyKey = QStringLiteral("native-speedhack");
    QString fallbackTranslationBridgeKey;
    QString defaultCapabilities;
    QString memoryScanTypes = QStringLiteral("i32,f32,f64,i64");
    QString memoryEncodingHint = QStringLiteral("standard (i32 / f32 / f64 / i64)");
    QString liveTranslationLabelZh;
    QString liveTranslationLabelEn;
    QString demosaicOptionLabelZh;
    QString demosaicOptionLabelEn;
    QString launchNoteZh;
    QString launchNoteEn;
    QString defaultLiveHookBadgeZh;
    QString defaultLiveHookBadgeEn;
    engine::BridgeFacets facets = engine::BridgeFacet::MemoryOop;
    EngineLaunchMode launchMode = EngineLaunchMode::DirectNative;
    bool supportsTranslation = false;
    bool supportsDemosaic = false;
    bool supportsNativeBridge = false;
    bool supportsSpeedhack = false;
    bool isNwjsCandidate = false;
    bool usesExternalBrowser = false;
    bool requiresPreLaunchDeploy = false;
    bool supportsPreLaunchAttach = false;
    bool supportsShippingPidRedirect = false;
    bool usesWebViewLauncher = false;
    bool allowNativeSpeedFallback = false;
    bool gameDataKeyUsesTargetPath = false;
    bool isIl2CppRuntime = false;
    bool needsPeArchProbe = false;
    bool omitFamilyInBadge = true;
    bool supportsRuntimeDatabase = false;
    bool supportsGameDatabaseTool = true;
    bool supportsRpgQuickActions = false;
    bool usesNativeMemoryConsoleMode = false;
    bool usesManagedAssetImageScanner = false;
};

const QList<EngineDescriptor> &allEngineDescriptors();
const EngineDescriptor *findEngineDescriptor(engine::EngineKind kind);
const EngineDescriptor *findEngineDescriptorById(const QString &kindId);
const EngineDescriptor *findEngineDescriptorByHint(const QString &hint);
const EngineDescriptor *findEngineDescriptorForProfile(const engine::EngineProfile &profile);
QString descriptorDisplayName(engine::EngineKind kind, int language);
QString profileDisplayName(const engine::EngineProfile &profile, int language);

bool registerExternalEngineDescriptor(const ExternalEngineDescriptorSpec &spec);
void unregisterExternalEngineDescriptor(const QString &kindId);

class ScopedExternalEngineDescriptor
{
public:
    explicit ScopedExternalEngineDescriptor(const ExternalEngineDescriptorSpec &spec);
    ~ScopedExternalEngineDescriptor();
    ScopedExternalEngineDescriptor(const ScopedExternalEngineDescriptor &) = delete;
    ScopedExternalEngineDescriptor &operator=(const ScopedExternalEngineDescriptor &) = delete;

private:
    QString m_kindId;
    bool m_registered = false;
};

} // namespace agt::detect
