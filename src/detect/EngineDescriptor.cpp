// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detect/EngineDescriptor.h"

#include "foundation/BilingualText.h"

#include <QHash>

#include <array>

namespace agt::detect {
namespace {

constexpr int kKnownEngineCount = static_cast<int>(engine::EngineKind::Unknown);
static_assert(kKnownEngineCount == 26, "Update EngineDescriptor table when EngineKind enum changes");

const QList<EngineDescriptor> &descriptorTable()
{
    using K = engine::EngineKind;
    using F = engine::RuntimeFamily;

    static const QList<EngineDescriptor> kDescriptors = {
        {K::UnityIl2Cpp,      F::Unity,        "unity-il2cpp",  "Unity IL2CPP",        "Unity IL2CPP",        "unity",         "unity",       "",                "",                  "unity",          "unity",           "unity",            true,  true,  true,  true,  false, false},
        {K::UnityMono,        F::Unity,        "unity-mono",    "Unity Mono",          "Unity Mono",          "unity",         "unity",       "",                "",                  "unity",          "unity",           "unity",            true,  true,  true,  true,  false, false},
        {K::RpgMakerMz,       F::WebCdp,       "rpgmaker-mz",   "RPG Maker MZ",        "RPG Maker MZ",        "rpgmaker-mz",   "web-cdp",     "rpgmaker-mv-mz",  "mvmz-json",         "rpgmaker-mv-mz", "rpgmaker-web",    "web-cdp",          true,  true,  true,  true,  true,  false},
        {K::RpgMakerMv,       F::WebCdp,       "rpgmaker-mv",   "RPG Maker MV",        "RPG Maker MV",        "rpgmaker-mv",   "web-cdp",     "rpgmaker-mv-mz",  "mvmz-json",         "rpgmaker-mv-mz", "rpgmaker-web",    "web-cdp",          true,  true,  true,  true,  true,  false},
        {K::Tyrano,           F::WebCdp,       "tyrano",        "TyranoBuilder",       "TyranoBuilder",       "tyrano",        "web-cdp",     "tyrano",          "tyrano-ks",         "tyrano",         "generic",         "web-cdp",          true,  true,  true,  true,  false, false},
        {K::Electron,         F::WebCdp,       "electron",      "Electron",            "Electron",            "nwjs-electron", "web-cdp",     "electron-asar",   "tyrano-ks",         "generic",        "generic",         "web-cdp",          true,  true,  true,  true,  false, false},
        {K::NwjsWeb,          F::WebCdp,       "nwjs-web",      "NW.js Web",           "NW.js Web",           "nwjs-electron", "web-cdp",     "",                "",                  "generic",        "generic",         "web-cdp",          true,  true,  true,  true,  true,  false},
        {K::HtmlWeb,          F::WebCdp,       "html-web",      "HTML Web",            "HTML Web",            "html-web",      "web-cdp",     "twine-sugarcube", "twine-html",        "generic",        "browser-profile", "web-cdp",          true,  true,  true,  true,  false, true },
        {K::RenPy,            F::RenPy,        "renpy",         "Ren'Py",              "Ren'Py",              "renpy",         "renpy",       "",                "",                  "renpy",          "renpy",           "renpy",            true,  true,  true,  true,  false, false},
        {K::Godot,            F::NativeMemory, "godot",         "Godot",               "Godot",               "godot",         "native-text", "",                "godot-pck",         "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::Unreal,           F::NativeMemory, "unreal",        "Unreal Engine",       "Unreal Engine",       "unreal",        "ue4ss",       "",                "unreal-locres",     "generic",        "unreal",          "native-speedhack", true,  false, false, true,  false, false},
        {K::KiriKiri,         F::NativeMemory, "kirikiri",      "KiriKiri",            "KiriKiri",            "kirikiri",      "native-text", "",                "",                  "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::WolfRpg,          F::NativeMemory, "wolf-rpg",      "WOLF RPG",            "WOLF RPG",            "wolf-rpg",      "native-text", "wolf-rpg",        "wolf-offline",      "wolf-rpg",       "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::RpgMakerRuby,     F::NativeMemory, "rpgmaker-ruby", "RPG Maker (Ruby)",    "RPG Maker (Ruby)",    "rpgmaker-ruby", "rgss",        "rpgmaker-ruby",   "rgss-marshal",      "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::GameMaker,        F::NativeMemory, "gamemaker",     "GameMaker",           "GameMaker",           "gamemaker",     "native-text", "",                "gamemaker-datawin", "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::LoveLua,          F::NativeMemory, "love-lua",      "L\xC3\x96VE / Lua",   "L\xC3\x96VE / Lua",   "love-lua",      "native-text", "",                "love2d-zip",        "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::Artemis,          F::NativeMemory, "artemis",       "Artemis",             "Artemis",             "artemis",       "native-text", "",                "artemis-script",    "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::PixelGameMakerMv, F::NativeMemory, "pgmmv",         "Pixel Game Maker MV", "Pixel Game Maker MV", "pgmmv",         "native-text", "",                "pgmmv-json",        "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::Cocos2dx,         F::NativeMemory, "cocos2dx",      "Cocos2d-x",           "Cocos2d-x",           "cocos2dx",      "native-text", "",                "",                  "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::Siglus,           F::NativeMemory, "siglus",        "SiglusEngine",        "SiglusEngine",        "siglus",        "native-text", "",                "",                  "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::YuRis,            F::NativeMemory, "yuris",         "YU-RIS",              "YU-RIS",              "yuris",         "native-text", "",                "",                  "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::AliceSoft,        F::NativeMemory, "alicesoft",     "AliceSoft",           "AliceSoft",           "alicesoft",     "native-text", "",                "",                  "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::BgiAdvHd,         F::NativeMemory, "bgi-advhd",     "BGI / AdvHD",         "BGI / AdvHD",         "bgi-advhd",     "native-text", "",                "",                  "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::Java,             F::NativeMemory, "java",          "Java",                "Java",                "java",          "native-text", "",                "java-xml",          "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::SrpgStudio,       F::NativeMemory, "srpg-studio",   "SRPG Studio",         "SRPG Studio",         "srpg-studio",   "native-text", "",                "",                  "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
        {K::Native,           F::NativeMemory, "native",        "\xE5\x8E\x9F\xE7\x94\x9F\xE7\xA8\x8B\xE5\xBA\x8F", "Native", "native", "native-text", "",          "",                  "generic",        "generic",         "native-speedhack", true,  false, false, true,  false, false},
    };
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
    return idIndex().value(key, nullptr);
}

const EngineDescriptor *findEngineDescriptorByHint(const QString &hint)
{
    const QString key = hint.trimmed().toLower();
    if (key.isEmpty()) {
        return nullptr;
    }
    return hintIndex().value(key, nullptr);
}

QString descriptorDisplayName(engine::EngineKind kind, int language)
{
    if (const EngineDescriptor *desc = findEngineDescriptor(kind)) {
        return agt::bilingual(language, desc->displayNameZh, desc->displayNameEn);
    }
    return agt::bilingual(language, "未知", "Unknown");
}

} // namespace agt::detect
