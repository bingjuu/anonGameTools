#pragma once

#include <QString>
#include <QtGlobal>

namespace engine {

enum class RuntimeFamily {
    Unity,
    WebCdp,
    RenPy,
    NativeMemory,
    Unknown
};

enum class EngineKind {
    UnityIl2Cpp,
    UnityMono,
    RpgMakerMz,
    RpgMakerMv,
    Tyrano,
    Electron,
    NwjsWeb,
    HtmlWeb,
    RenPy,
    Godot,
    Unreal,
    KiriKiri,
    WolfRpg,
    RpgMakerRuby,
    GameMaker,
    LoveLua,
    Artemis,
    PixelGameMakerMv,
    Cocos2dx,
    Siglus,
    YuRis,
    AliceSoft,
    BgiAdvHd,
    Java,
    SrpgStudio,
    Native,
    Unknown
};

struct EngineProfile {
    RuntimeFamily family = RuntimeFamily::Unknown;
    EngineKind kind = EngineKind::Unknown;
    QString kindId;
    QString displayName;
    QString targetPath;
    QString gameDir;
    QString engineVersion;
    int il2cppMetadataVersion = 0;
    bool encryptedIl2CppMetadata = false;
    quint32 metadataMagic = 0;
    bool hasAntiCheat = false;
    QString antiCheatName;
    bool supportsTranslation = false;
    bool supportsDemosaic = false;
    bool supportsNativeBridge = false;
    bool isSugarCube = false;
    QString warning;

    bool isValid() const
    {
        return (family != RuntimeFamily::Unknown && kind != EngineKind::Unknown)
            || !kindId.trimmed().isEmpty();
    }
};

EngineProfile detect(const QString &targetPath);
QString kindToHintString(EngineKind kind);
QString familyDisplayName(RuntimeFamily family, int language = 1);
QString familyKey(RuntimeFamily family);

} // namespace engine
