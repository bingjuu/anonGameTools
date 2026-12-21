// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detect/EngineDescriptor.h"

#include "foundation/BilingualText.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>

#include <array>
#include <memory>

namespace agt::detect {
namespace {

constexpr int kKnownEngineCount = static_cast<int>(engine::EngineKind::Unknown);
static_assert(kKnownEngineCount == 26, "Update EngineDescriptor table when EngineKind enum changes");

constexpr const char *kTypesStandard   = "i32,f32,f64,i64";
constexpr const char *kTypesWeb        = "v8_smi,f64,i32";
constexpr const char *kTypesRuby       = "ruby_fixnum,i32,f64";
constexpr const char *kTypesDoubleInt  = "f64,i32";
constexpr const char *kTypesGodot      = "i64,f64,i32,f32";
constexpr const char *kTypesJava       = "i32,f64";
constexpr const char *kTypesNative32   = "i32,f32,f64";

constexpr const char *kHintStandard    = "standard (i32 / f32 / f64 / i64)";
constexpr const char *kHintWeb         = "v8_smi (2*n) / f64 / i32 (handled automatically by type=\"auto\")";
constexpr const char *kHintRuby        = "ruby_fixnum (2*n+1) / i32 / f64 (handled automatically by type=\"auto\")";
constexpr const char *kHintDoubleInt   = "f64 (double) / i32 (handled automatically by type=\"auto\")";
constexpr const char *kHintGodot       = "i64 / f64 / i32 / f32 (handled automatically by type=\"auto\")";
constexpr const char *kHintJava        = "i32 / f64 (handled automatically by type=\"auto\")";
constexpr const char *kHintNative32    = "i32 / f32 / f64 (handled automatically by type=\"auto\")";

constexpr const char *kCapsFullAgent   = "translation.live,speedhack,script.objects,demosaic,memory.oop";
constexpr const char *kCapsNativeLive  = "translation.live,speedhack,memory.oop";

constexpr const char *kTrWebZh         = "实时翻译（Web CDP 桥接，连接设置页的翻译接口）";
constexpr const char *kTrWebEn         = "Live translation (Web CDP bridge, uses Settings endpoint)";
constexpr const char *kDmWebZh         = "无损去马赛克（隐藏独立遮罩层 / 滤镜）";
constexpr const char *kDmWebEn         = "Lossless demosaic (hide overlay layers / filters)";
constexpr const char *kNoteWebZh       = "启动时自动连接 Web CDP 桥接（支持实时翻译、数值修改与无损图层去码）";
constexpr const char *kNoteWebEn       = "Web CDP bridge attaches on launch (live translation, value cheats, lossless overlay demosaic)";

constexpr const char *kTrRenPyZh       = "实时翻译（Ren'Py 桥接，连接设置页的翻译接口）";
constexpr const char *kTrRenPyEn       = "Live translation (Ren'Py bridge, uses Settings endpoint)";
constexpr const char *kDmRenPyZh       = "无损去马赛克（隐藏独立遮罩图层）";
constexpr const char *kDmRenPyEn       = "Lossless demosaic (hide independent mosaic layers)";
constexpr const char *kNoteRenPyZh     = "启动时临时部署 .rpy 桥接脚本，游戏退出自动清理零残留";
constexpr const char *kNoteRenPyEn     = "Deploys a temporary .rpy bridge on launch and cleans it up automatically on exit";

constexpr const char *kTrRgssZh        = "实时翻译（RGSS 钩子，连接设置页的翻译接口）";
constexpr const char *kTrRgssEn        = "Live translation (RGSS hook, uses Settings endpoint)";
constexpr const char *kNoteRgssZh      = "启动时按需挂载 RGSS 32 位实时翻译钩子（零改盘、退出自动卸载），同时支持原生调速与 AnonAgent";
constexpr const char *kNoteRgssEn      = "Attaches the 32-bit RGSS live translation hook on launch (zero disk writes, clean detach) with Speedhack and AnonAgent";
constexpr const char *kBadgeRgssZh     = "RGSS 实时钩子已就绪";
constexpr const char *kBadgeRgssEn     = "RGSS live hook ready";

constexpr const char *kTrUe4ssZh       = "实时翻译（UE4SS 协作桥 / 原位文本钩子）";
constexpr const char *kTrUe4ssEn       = "Live translation (UE4SS bridge / in-place text hook)";

constexpr const char *kTrNativeZh      = "实时翻译（原位文本钩子，连接设置页的翻译接口）";
constexpr const char *kTrNativeEn      = "Live translation (in-place text hook, uses Settings endpoint)";
constexpr const char *kNoteNativeZh    = "启动时按需启用原位实时翻译（零外挂浮窗、退出自动卸载），同时支持离线工坊、原生调速与 AnonAgent";
constexpr const char *kNoteNativeEn    = "Enables in-place live translation on launch (zero floating overlay, clean detach) with Offline Workshop, Speedhack and AnonAgent";

EngineDescriptor makeUnityDesc(engine::EngineKind kind, const char *kindId,
                               const char *nameZh, const char *nameEn,
                               bool isIl2Cpp)
{
    EngineDescriptor d;
    d.kind = kind;
    d.family = engine::RuntimeFamily::Unity;
    d.kindId = kindId;
    d.displayNameZh = nameZh;
    d.displayNameEn = nameEn;
    d.hintString = "unity";
    d.bridgeKey = "unity";
    d.imageScannerKey = "unity";
    d.saveFinderKey = "unity";
    d.speedStrategyKey = "unity-timescale";
    d.supportsTranslation = true;
    d.supportsDemosaic = true;
    d.supportsNativeBridge = true;
    d.supportsSpeedhack = true;
    d.facets = engine::BridgeFacet::AgentRpc | engine::BridgeFacet::LiveTranslation
             | engine::BridgeFacet::SpeedControl | engine::BridgeFacet::MemoryOop;
    d.launchMode = EngineLaunchMode::UnityManaged;
    d.memoryScanTypes = kTypesStandard;
    d.memoryEncodingHint = kHintStandard;
    d.defaultCapabilities = kCapsFullAgent;
    d.requiresPreLaunchDeploy = true;
    d.allowNativeSpeedFallback = true;
    d.isIl2CppRuntime = isIl2Cpp;
    d.needsPeArchProbe = !isIl2Cpp;
    d.supportsGameDatabaseTool = false;
    d.usesManagedAssetImageScanner = true;
    d.launchNoteZh = "勾选的组件会在启动时自动部署";
    d.launchNoteEn = "Checked components are installed when the game launches";
    return d;
}

EngineDescriptor makeWebDesc(engine::EngineKind kind, const char *kindId,
                             const char *nameZh, const char *nameEn,
                             const char *hint, const char *gdKey, const char *codecKey,
                             const char *imgKey, const char *saveKey,
                             bool nwjs, bool extBrowser, bool rpgQuick)
{
    EngineDescriptor d;
    d.kind = kind;
    d.family = engine::RuntimeFamily::WebCdp;
    d.kindId = kindId;
    d.displayNameZh = nameZh;
    d.displayNameEn = nameEn;
    d.hintString = hint;
    d.bridgeKey = "web-cdp";
    d.gameDataKey = gdKey;
    d.offlineCodecKey = codecKey;
    d.imageScannerKey = imgKey;
    d.saveFinderKey = saveKey;
    d.speedStrategyKey = "web-cdp";
    d.supportsTranslation = true;
    d.supportsDemosaic = true;
    d.supportsNativeBridge = true;
    d.supportsSpeedhack = true;
    d.isNwjsCandidate = nwjs;
    d.usesExternalBrowser = extBrowser;
    d.facets = engine::BridgeFacet::AgentRpc | engine::BridgeFacet::LiveTranslation
             | engine::BridgeFacet::SpeedControl | engine::BridgeFacet::MemoryOop;
    d.launchMode = EngineLaunchMode::BridgeManaged;
    d.memoryScanTypes = kTypesWeb;
    d.memoryEncodingHint = kHintWeb;
    d.defaultCapabilities = kCapsFullAgent;
    d.usesWebViewLauncher = extBrowser;
    d.gameDataKeyUsesTargetPath = extBrowser;
    d.supportsRpgQuickActions = rpgQuick;
    d.liveTranslationLabelZh = kTrWebZh;
    d.liveTranslationLabelEn = kTrWebEn;
    d.demosaicOptionLabelZh = kDmWebZh;
    d.demosaicOptionLabelEn = kDmWebEn;
    d.launchNoteZh = kNoteWebZh;
    d.launchNoteEn = kNoteWebEn;
    return d;
}

EngineDescriptor makeNativeDesc(engine::EngineKind kind, const char *kindId,
                                const char *nameZh, const char *nameEn,
                                const char *bridgeKey, const char *gdKey, const char *codecKey,
                                const char *imgKey, const char *saveKey,
                                const char *scanTypes, const char *encHint)
{
    EngineDescriptor d;
    d.kind = kind;
    d.family = engine::RuntimeFamily::NativeMemory;
    d.kindId = kindId;
    d.displayNameZh = nameZh;
    d.displayNameEn = nameEn;
    d.hintString = kindId;
    d.bridgeKey = bridgeKey;
    d.gameDataKey = gdKey;
    d.offlineCodecKey = codecKey;
    d.imageScannerKey = imgKey;
    d.saveFinderKey = saveKey;
    d.speedStrategyKey = "native-speedhack";
    d.supportsTranslation = true;
    d.supportsDemosaic = false;
    d.supportsNativeBridge = false;
    d.supportsSpeedhack = true;
    d.facets = engine::BridgeFacet::LiveTranslation
             | engine::BridgeFacet::SpeedControl
             | engine::BridgeFacet::MemoryOop;
    d.launchMode = EngineLaunchMode::DirectNative;
    d.memoryScanTypes = scanTypes;
    d.memoryEncodingHint = encHint;
    d.defaultCapabilities = kCapsNativeLive;
    d.allowNativeSpeedFallback = true;
    d.usesNativeMemoryConsoleMode = true;
    d.liveTranslationLabelZh = kTrNativeZh;
    d.liveTranslationLabelEn = kTrNativeEn;
    d.launchNoteZh = kNoteNativeZh;
    d.launchNoteEn = kNoteNativeEn;
    return d;
}

const QList<EngineDescriptor> &descriptorTable()
{
    using K = engine::EngineKind;
    using F = engine::RuntimeFamily;

    static const QList<EngineDescriptor> kDescriptors = [] {
        QList<EngineDescriptor> list;
        list.reserve(kKnownEngineCount);

        list.append(makeUnityDesc(K::UnityIl2Cpp, "unity-il2cpp", "Unity IL2CPP", "Unity IL2CPP", true));
        list.append(makeUnityDesc(K::UnityMono, "unity-mono", "Unity Mono", "Unity Mono", false));

        list.append(makeWebDesc(K::RpgMakerMz, "rpgmaker-mz", "RPG Maker MZ", "RPG Maker MZ",
                                "rpgmaker-mz", "rpgmaker-mv-mz", "mvmz-json", "rpgmaker-mv-mz", "rpgmaker-web", true, false, true));
        list.append(makeWebDesc(K::RpgMakerMv, "rpgmaker-mv", "RPG Maker MV", "RPG Maker MV",
                                "rpgmaker-mv", "rpgmaker-mv-mz", "mvmz-json", "rpgmaker-mv-mz", "rpgmaker-web", true, false, true));
        list.append(makeWebDesc(K::Tyrano, "tyrano", "TyranoBuilder", "TyranoBuilder",
                                "tyrano", "tyrano", "tyrano-ks", "tyrano", "generic", false, false, false));
        list.append(makeWebDesc(K::Electron, "electron", "Electron", "Electron",
                                "nwjs-electron", "electron-asar", "tyrano-ks", "generic", "generic", false, false, false));
        list.append(makeWebDesc(K::NwjsWeb, "nwjs-web", "NW.js Web", "NW.js Web",
                                "nwjs-electron", "", "", "generic", "generic", true, false, false));
        list.append(makeWebDesc(K::HtmlWeb, "html-web", "HTML Web", "HTML Web",
                                "html-web", "twine-sugarcube", "twine-html", "generic", "browser-profile", false, true, false));

        {
            EngineDescriptor rp;
            rp.kind = K::RenPy;
            rp.family = F::RenPy;
            rp.kindId = "renpy";
            rp.displayNameZh = "Ren'Py";
            rp.displayNameEn = "Ren'Py";
            rp.hintString = "renpy";
            rp.bridgeKey = "renpy";
            rp.imageScannerKey = "renpy";
            rp.saveFinderKey = "renpy";
            rp.speedStrategyKey = "renpy";
            rp.supportsTranslation = true;
            rp.supportsDemosaic = true;
            rp.supportsNativeBridge = true;
            rp.supportsSpeedhack = true;
            rp.facets = engine::BridgeFacet::AgentRpc | engine::BridgeFacet::LiveTranslation
                      | engine::BridgeFacet::SpeedControl | engine::BridgeFacet::MemoryOop;
            rp.launchMode = EngineLaunchMode::BridgeManaged;
            rp.memoryScanTypes = kTypesStandard;
            rp.memoryEncodingHint = kHintStandard;
            rp.defaultCapabilities = kCapsFullAgent;
            rp.omitFamilyInBadge = true;
            rp.supportsRuntimeDatabase = true;
            rp.liveTranslationLabelZh = kTrRenPyZh;
            rp.liveTranslationLabelEn = kTrRenPyEn;
            rp.demosaicOptionLabelZh = kDmRenPyZh;
            rp.demosaicOptionLabelEn = kDmRenPyEn;
            rp.launchNoteZh = kNoteRenPyZh;
            rp.launchNoteEn = kNoteRenPyEn;
            list.append(rp);
        }

        list.append(makeNativeDesc(K::Godot, "godot", "Godot", "Godot",
                                   "native-text", "", "godot-pck", "generic", "generic", kTypesGodot, kHintGodot));
        {
            EngineDescriptor ue = makeNativeDesc(K::Unreal, "unreal", "Unreal Engine", "Unreal Engine",
                                                 "ue4ss", "", "unreal-locres", "generic", "unreal", kTypesNative32, kHintNative32);
            ue.fallbackTranslationBridgeKey = "native-text";
            ue.supportsPreLaunchAttach = true;
            ue.supportsShippingPidRedirect = true;
            ue.liveTranslationLabelZh = kTrUe4ssZh;
            ue.liveTranslationLabelEn = kTrUe4ssEn;
            list.append(ue);
        }
        list.append(makeNativeDesc(K::KiriKiri, "kirikiri", "KiriKiri", "KiriKiri",
                                   "native-text", "", "", "generic", "generic", kTypesNative32, kHintNative32));
        list.append(makeNativeDesc(K::WolfRpg, "wolf-rpg", "WOLF RPG", "WOLF RPG",
                                   "native-text", "wolf-rpg", "wolf-offline", "wolf-rpg", "generic", kTypesNative32, kHintNative32));
        {
            EngineDescriptor rgss = makeNativeDesc(K::RpgMakerRuby, "rpgmaker-ruby", "RPG Maker (Ruby)", "RPG Maker (Ruby)",
                                                   "rgss", "rpgmaker-ruby", "rgss-marshal", "generic", "generic", kTypesRuby, kHintRuby);
            rgss.liveTranslationLabelZh = kTrRgssZh;
            rgss.liveTranslationLabelEn = kTrRgssEn;
            rgss.launchNoteZh = kNoteRgssZh;
            rgss.launchNoteEn = kNoteRgssEn;
            rgss.defaultLiveHookBadgeZh = kBadgeRgssZh;
            rgss.defaultLiveHookBadgeEn = kBadgeRgssEn;
            list.append(rgss);
        }
        list.append(makeNativeDesc(K::GameMaker, "gamemaker", "GameMaker", "GameMaker",
                                   "native-text", "", "gamemaker-datawin", "generic", "generic", kTypesDoubleInt, kHintDoubleInt));
        list.append(makeNativeDesc(K::LoveLua, "love-lua", "L\xC3\x96VE / Lua", "L\xC3\x96VE / Lua",
                                   "native-text", "", "love2d-zip", "generic", "generic", kTypesDoubleInt, kHintDoubleInt));
        list.append(makeNativeDesc(K::Artemis, "artemis", "Artemis", "Artemis",
                                   "native-text", "", "artemis-script", "generic", "generic", kTypesNative32, kHintNative32));
        list.append(makeNativeDesc(K::PixelGameMakerMv, "pgmmv", "Pixel Game Maker MV", "Pixel Game Maker MV",
                                   "native-text", "", "pgmmv-json", "generic", "generic", kTypesNative32, kHintNative32));
        list.append(makeNativeDesc(K::Cocos2dx, "cocos2dx", "Cocos2d-x", "Cocos2d-x",
                                   "native-text", "", "", "generic", "generic", kTypesNative32, kHintNative32));
        list.append(makeNativeDesc(K::Siglus, "siglus", "SiglusEngine", "SiglusEngine",
                                   "native-text", "", "", "generic", "generic", kTypesNative32, kHintNative32));
        list.append(makeNativeDesc(K::YuRis, "yuris", "YU-RIS", "YU-RIS",
                                   "native-text", "", "", "generic", "generic", kTypesNative32, kHintNative32));
        list.append(makeNativeDesc(K::AliceSoft, "alicesoft", "AliceSoft", "AliceSoft",
                                   "native-text", "", "", "generic", "generic", kTypesNative32, kHintNative32));
        list.append(makeNativeDesc(K::BgiAdvHd, "bgi-advhd", "BGI / AdvHD", "BGI / AdvHD",
                                   "native-text", "", "", "generic", "generic", kTypesNative32, kHintNative32));
        list.append(makeNativeDesc(K::Java, "java", "Java", "Java",
                                   "native-text", "", "java-xml", "generic", "generic", kTypesJava, kHintJava));
        list.append(makeNativeDesc(K::SrpgStudio, "srpg-studio", "SRPG Studio", "SRPG Studio",
                                   "native-text", "", "", "generic", "generic", kTypesNative32, kHintNative32));
        list.append(makeNativeDesc(K::Native, "native", "\xE5\x8E\x9F\xE7\x94\x9F\xE7\xA8\x8B\xE5\xBA\x8F", "Native",
                                   "native-text", "", "", "generic", "generic", kTypesStandard, kHintStandard));
        return list;
    }();
    return kDescriptors;
}

const std::array<const EngineDescriptor *, kKnownEngineCount> &kindIndex()
{
    static const std::array<const EngineDescriptor *, kKnownEngineCount> kIndex = [] {
        std::array<const EngineDescriptor *, kKnownEngineCount> arr{};
        for (const EngineDescriptor &desc : descriptorTable()) {
            const int idx = static_cast<int>(desc.kind);
            if (idx >= 0 && idx < kKnownEngineCount) {
                arr[static_cast<size_t>(idx)] = &desc;
            }
        }
        return arr;
    }();
    return kIndex;
}

const QHash<QString, const EngineDescriptor *> &idIndex()
{
    static const QHash<QString, const EngineDescriptor *> kMap = [] {
        QHash<QString, const EngineDescriptor *> map;
        map.reserve(kKnownEngineCount);
        for (const EngineDescriptor &desc : descriptorTable()) {
            map.insert(QString::fromUtf8(desc.kindId).toLower(), &desc);
        }
        return map;
    }();
    return kMap;
}

const QHash<QString, const EngineDescriptor *> &hintIndex()
{
    static const QHash<QString, const EngineDescriptor *> kMap = [] {
        QHash<QString, const EngineDescriptor *> map;
        map.reserve(kKnownEngineCount * 2);
        for (const EngineDescriptor &desc : descriptorTable()) {
            const QString idKey = QString::fromUtf8(desc.kindId).toLower();
            map.insert(idKey, &desc);
            const QString hintKey = QString::fromUtf8(desc.hintString).toLower();
            if (!map.contains(hintKey)) {
                map.insert(hintKey, &desc);
            }
        }
        return map;
    }();
    return kMap;
}

struct OwnedExternalDescriptor {
    QByteArray kindId;
    QByteArray displayNameZh;
    QByteArray displayNameEn;
    QByteArray hintString;
    QByteArray bridgeKey;
    QByteArray gameDataKey;
    QByteArray offlineCodecKey;
    QByteArray imageScannerKey;
    QByteArray saveFinderKey;
    QByteArray speedStrategyKey;
    QByteArray fallbackTranslationBridgeKey;
    QByteArray defaultCapabilities;
    QByteArray memoryScanTypes;
    QByteArray memoryEncodingHint;
    QByteArray liveTranslationLabelZh;
    QByteArray liveTranslationLabelEn;
    QByteArray demosaicOptionLabelZh;
    QByteArray demosaicOptionLabelEn;
    QByteArray launchNoteZh;
    QByteArray launchNoteEn;
    QByteArray defaultLiveHookBadgeZh;
    QByteArray defaultLiveHookBadgeEn;
    EngineDescriptor desc;
};

struct ExternalRegistry {
    QMutex mutex;
    QHash<QString, std::shared_ptr<OwnedExternalDescriptor>> byId;
    QHash<QString, const EngineDescriptor *> byHint;
};

ExternalRegistry &externalRegistry()
{
    static ExternalRegistry reg;
    return reg;
}

} // namespace

const QList<EngineDescriptor> &allEngineDescriptors()
{
    return descriptorTable();
}

const EngineDescriptor *findEngineDescriptor(engine::EngineKind kind)
{
    const int idx = static_cast<int>(kind);
    if (idx < 0 || idx >= kKnownEngineCount) {
        return nullptr;
    }
    return kindIndex()[static_cast<size_t>(idx)];
}

const EngineDescriptor *findEngineDescriptorById(const QString &kindId)
{
    const QString key = kindId.trimmed().toLower();
    if (key.isEmpty()) {
        return nullptr;
    }
    if (const EngineDescriptor *builtIn = idIndex().value(key, nullptr)) {
        return builtIn;
    }
    auto &ext = externalRegistry();
    QMutexLocker locker(&ext.mutex);
    const auto it = ext.byId.constFind(key);
    return (it != ext.byId.constEnd() && it.value()) ? &it.value()->desc : nullptr;
}

const EngineDescriptor *findEngineDescriptorByHint(const QString &hint)
{
    const QString key = hint.trimmed().toLower();
    if (key.isEmpty()) {
        return nullptr;
    }
    if (const EngineDescriptor *builtIn = hintIndex().value(key, nullptr)) {
        return builtIn;
    }
    auto &ext = externalRegistry();
    QMutexLocker locker(&ext.mutex);
    if (const EngineDescriptor *found = ext.byHint.value(key, nullptr)) {
        return found;
    }
    const auto it = ext.byId.constFind(key);
    return (it != ext.byId.constEnd() && it.value()) ? &it.value()->desc : nullptr;
}

const EngineDescriptor *findEngineDescriptorForProfile(const engine::EngineProfile &profile)
{
    if (const EngineDescriptor *byKind = findEngineDescriptor(profile.kind)) {
        return byKind;
    }
    if (!profile.kindId.trimmed().isEmpty()) {
        return findEngineDescriptorById(profile.kindId);
    }
    switch (profile.family) {
    case engine::RuntimeFamily::Unity:        return findEngineDescriptor(engine::EngineKind::UnityMono);
    case engine::RuntimeFamily::WebCdp:       return findEngineDescriptor(engine::EngineKind::NwjsWeb);
    case engine::RuntimeFamily::RenPy:        return findEngineDescriptor(engine::EngineKind::RenPy);
    case engine::RuntimeFamily::NativeMemory: return findEngineDescriptor(engine::EngineKind::Native);
    case engine::RuntimeFamily::Unknown:      break;
    }
    return nullptr;
}

QString descriptorDisplayName(engine::EngineKind kind, int language)
{
    if (const EngineDescriptor *desc = findEngineDescriptor(kind)) {
        return agt::bilingual(language, desc->displayNameZh, desc->displayNameEn);
    }
    return agt::bilingual(language, "未知", "Unknown");
}

QString profileDisplayName(const engine::EngineProfile &profile, int language)
{
    if (!profile.displayName.trimmed().isEmpty()) {
        return profile.displayName;
    }
    if (const EngineDescriptor *desc = findEngineDescriptorForProfile(profile)) {
        return agt::bilingual(language, desc->displayNameZh, desc->displayNameEn);
    }
    return engine::familyDisplayName(profile.family, language);
}

bool registerExternalEngineDescriptor(const ExternalEngineDescriptorSpec &spec)
{
    const QString key = spec.kindId.trimmed().toLower();
    if (key.isEmpty() || idIndex().contains(key)) {
        return false;
    }
    auto owned = std::make_shared<OwnedExternalDescriptor>();
    owned->kindId = key.toUtf8();
    owned->displayNameZh = (spec.displayNameZh.isEmpty() ? key : spec.displayNameZh).toUtf8();
    owned->displayNameEn = (spec.displayNameEn.isEmpty() ? key : spec.displayNameEn).toUtf8();
    const QString hintKey = (spec.hintString.trimmed().isEmpty() ? key : spec.hintString.trimmed().toLower());
    owned->hintString = hintKey.toUtf8();
    owned->bridgeKey = spec.bridgeKey.trimmed().toLower().toUtf8();
    owned->gameDataKey = spec.gameDataKey.trimmed().toLower().toUtf8();
    owned->offlineCodecKey = spec.offlineCodecKey.trimmed().toLower().toUtf8();
    owned->imageScannerKey = spec.imageScannerKey.trimmed().toLower().toUtf8();
    owned->saveFinderKey = spec.saveFinderKey.trimmed().toLower().toUtf8();
    owned->speedStrategyKey = spec.speedStrategyKey.trimmed().toLower().toUtf8();
    owned->fallbackTranslationBridgeKey = spec.fallbackTranslationBridgeKey.trimmed().toLower().toUtf8();
    owned->defaultCapabilities = spec.defaultCapabilities.toUtf8();
    owned->memoryScanTypes = (spec.memoryScanTypes.isEmpty() ? QString::fromLatin1(kTypesStandard) : spec.memoryScanTypes).toUtf8();
    owned->memoryEncodingHint = (spec.memoryEncodingHint.isEmpty() ? QString::fromLatin1(kHintStandard) : spec.memoryEncodingHint).toUtf8();
    owned->liveTranslationLabelZh = spec.liveTranslationLabelZh.toUtf8();
    owned->liveTranslationLabelEn = spec.liveTranslationLabelEn.toUtf8();
    owned->demosaicOptionLabelZh = spec.demosaicOptionLabelZh.toUtf8();
    owned->demosaicOptionLabelEn = spec.demosaicOptionLabelEn.toUtf8();
    owned->launchNoteZh = spec.launchNoteZh.toUtf8();
    owned->launchNoteEn = spec.launchNoteEn.toUtf8();
    owned->defaultLiveHookBadgeZh = spec.defaultLiveHookBadgeZh.toUtf8();
    owned->defaultLiveHookBadgeEn = spec.defaultLiveHookBadgeEn.toUtf8();

    EngineDescriptor &d = owned->desc;
    d.kind = engine::EngineKind::Unknown;
    d.family = engine::RuntimeFamily::Unknown;
    d.kindId = owned->kindId.constData();
    d.displayNameZh = owned->displayNameZh.constData();
    d.displayNameEn = owned->displayNameEn.constData();
    d.hintString = owned->hintString.constData();
    d.bridgeKey = owned->bridgeKey.constData();
    d.gameDataKey = owned->gameDataKey.constData();
    d.offlineCodecKey = owned->offlineCodecKey.constData();
    d.imageScannerKey = owned->imageScannerKey.constData();
    d.saveFinderKey = owned->saveFinderKey.constData();
    d.speedStrategyKey = owned->speedStrategyKey.constData();
    d.supportsTranslation = spec.supportsTranslation;
    d.supportsDemosaic = spec.supportsDemosaic;
    d.supportsNativeBridge = spec.supportsNativeBridge;
    d.supportsSpeedhack = spec.supportsSpeedhack;
    d.isNwjsCandidate = spec.isNwjsCandidate;
    d.usesExternalBrowser = spec.usesExternalBrowser;
    d.facets = spec.facets | engine::BridgeFacet::MemoryOop;
    d.launchMode = spec.launchMode;
    d.memoryScanTypes = owned->memoryScanTypes.constData();
    d.memoryEncodingHint = owned->memoryEncodingHint.constData();
    d.fallbackTranslationBridgeKey = owned->fallbackTranslationBridgeKey.constData();
    d.defaultCapabilities = owned->defaultCapabilities.constData();
    d.requiresPreLaunchDeploy = spec.requiresPreLaunchDeploy;
    d.supportsPreLaunchAttach = spec.supportsPreLaunchAttach;
    d.supportsShippingPidRedirect = spec.supportsShippingPidRedirect;
    d.usesWebViewLauncher = spec.usesWebViewLauncher;
    d.allowNativeSpeedFallback = spec.allowNativeSpeedFallback;
    d.gameDataKeyUsesTargetPath = spec.gameDataKeyUsesTargetPath;
    d.isIl2CppRuntime = spec.isIl2CppRuntime;
    d.needsPeArchProbe = spec.needsPeArchProbe;
    d.omitFamilyInBadge = spec.omitFamilyInBadge;
    d.supportsRuntimeDatabase = spec.supportsRuntimeDatabase;
    d.supportsGameDatabaseTool = spec.supportsGameDatabaseTool;
    d.supportsRpgQuickActions = spec.supportsRpgQuickActions;
    d.usesNativeMemoryConsoleMode = spec.usesNativeMemoryConsoleMode;
    d.usesManagedAssetImageScanner = spec.usesManagedAssetImageScanner;
    d.liveTranslationLabelZh = owned->liveTranslationLabelZh.constData();
    d.liveTranslationLabelEn = owned->liveTranslationLabelEn.constData();
    d.demosaicOptionLabelZh = owned->demosaicOptionLabelZh.constData();
    d.demosaicOptionLabelEn = owned->demosaicOptionLabelEn.constData();
    d.launchNoteZh = owned->launchNoteZh.constData();
    d.launchNoteEn = owned->launchNoteEn.constData();
    d.defaultLiveHookBadgeZh = owned->defaultLiveHookBadgeZh.constData();
    d.defaultLiveHookBadgeEn = owned->defaultLiveHookBadgeEn.constData();

    const EngineDescriptor *ptr = &owned->desc;
    auto &ext = externalRegistry();
    QMutexLocker locker(&ext.mutex);
    ext.byId.insert(key, std::move(owned));
    ext.byHint.insert(key, ptr);
    ext.byHint.insert(hintKey, ptr);
    return true;
}

void unregisterExternalEngineDescriptor(const QString &kindId)
{
    const QString key = kindId.trimmed().toLower();
    if (key.isEmpty()) return;
    auto &ext = externalRegistry();
    QMutexLocker locker(&ext.mutex);
    auto it = ext.byId.find(key);
    if (it == ext.byId.end()) return;
    const EngineDescriptor *ptr = it.value() ? &it.value()->desc : nullptr;
    for (auto hit = ext.byHint.begin(); hit != ext.byHint.end();) {
        if (hit.value() == ptr) {
            hit = ext.byHint.erase(hit);
        } else {
            ++hit;
        }
    }
    ext.byId.erase(it);
}

ScopedExternalEngineDescriptor::ScopedExternalEngineDescriptor(const ExternalEngineDescriptorSpec &spec)
    : m_kindId(spec.kindId.trimmed().toLower())
    , m_registered(registerExternalEngineDescriptor(spec))
{
}

ScopedExternalEngineDescriptor::~ScopedExternalEngineDescriptor()
{
    if (m_registered) {
        unregisterExternalEngineDescriptor(m_kindId);
    }
}

} // namespace agt::detect
