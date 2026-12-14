#include "detect/EngineDetector.h"

#include "detect/EngineDescriptor.h"
#include "detect/UnityVersionProbe.h"
#include "foundation/BilingualText.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

namespace engine {
namespace {

bool hasFileWithMagic4(const QString &path, const char magic[4])
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    char buf[4] = {};
    if (f.read(buf, 4) != 4) return false;
    return buf[0] == magic[0] && buf[1] == magic[1] && buf[2] == magic[2] && buf[3] == magic[3];
}

bool hasTrailerMagic4(const QString &path, const char magic[4])
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const qint64 sz = f.size();
    if (sz < 16) return false;
    if (!f.seek(sz - 4)) return false;
    char buf[4] = {};
    if (f.read(buf, 4) != 4) return false;
    return buf[0] == magic[0] && buf[1] == magic[1] && buf[2] == magic[2] && buf[3] == magic[3];
}

bool hasAnyFileMatching(const QDir &dir, const QStringList &patterns)
{
    if (!dir.exists()) return false;
    return !dir.entryList(patterns, QDir::Files).isEmpty();
}

bool sniffSugarCubeHtml(const QString &htmlPath)
{
    QFile f(htmlPath);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray head = f.read(65536);
    const QString text = QString::fromUtf8(head);
    if (text.contains(QStringLiteral("SugarCube"), Qt::CaseInsensitive)
        || text.contains(QStringLiteral("tw-storydata"), Qt::CaseInsensitive)
        || text.contains(QStringLiteral("tw-story"), Qt::CaseInsensitive)) {
        return true;
    }
    static const QRegularExpression reTwee(QStringLiteral("\\b(?:twee|tweego|twee2|twee3)\\b"),
                                           QRegularExpression::CaseInsensitiveOption);
    return reTwee.match(text).hasMatch();
}

bool hasLaunch4jMarker(const QString &exePath)
{
    if (exePath.isEmpty()) return false;
    QFile f(exePath);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray head = f.read(65536);
    if (head.contains("Launch4j") || head.contains("launch4j")) return true;
    const qint64 sz = f.size();
    if (sz > 65536 && f.seek(sz - 65536)) {
        const QByteArray tail = f.read(65536);
        if (tail.contains("Launch4j") || tail.contains("launch4j")) return true;
    }
    return false;
}

QStringList findUnityDataDirs(const QDir &dir, const QString &exeBaseName)
{
    QStringList dirs;
    const QFileInfoList entries = dir.entryInfoList(QStringList{QStringLiteral("*_Data")}, QDir::Dirs | QDir::NoDotAndDotDot);
    const QString preferred = exeBaseName.isEmpty() ? QString() : (exeBaseName + QStringLiteral("_Data"));
    for (const QFileInfo &fi : entries) {
        if (!preferred.isEmpty() && fi.fileName().compare(preferred, Qt::CaseInsensitive) == 0) {
            dirs.prepend(fi.absoluteFilePath());
        } else {
            dirs.append(fi.absoluteFilePath());
        }
    }
    return dirs;
}

void appendWarning(QString &target, const QString &msg)
{
    if (msg.isEmpty()) return;
    if (!target.isEmpty()) target += QStringLiteral("; ");
    target += msg;
}

void inspectIl2CppMetadata(const QString &metadataPath, EngineProfile &profile)
{
    const agt::detect::Il2CppMetadataProbe probe = agt::detect::inspectIl2CppMetadata(metadataPath);
    if (!probe.validHeader)
        return;
    profile.metadataMagic = probe.magic;
    profile.encryptedIl2CppMetadata = probe.encrypted;
    profile.il2cppMetadataVersion = probe.version;
    if (!probe.warning.isEmpty())
        appendWarning(profile.warning, probe.warning);
}

void detectAntiCheat(const QDir &dir, EngineProfile &profile)
{
    const QDir aceDir(dir.filePath(QStringLiteral("AntiCheatExpert")));
    if (aceDir.exists()
        || hasAnyFileMatching(dir, {QStringLiteral("ACE-Guard*")})
        || hasAnyFileMatching(aceDir, {QStringLiteral("ACE-Guard*")})) {
        profile.hasAntiCheat = true;
        profile.antiCheatName = QStringLiteral("AntiCheatExpert");
    } else if (QFileInfo(dir.filePath(QStringLiteral("EasyAntiCheat"))).isDir()
               || dir.exists(QStringLiteral("EasyAntiCheat_EOS.exe"))
               || dir.exists(QStringLiteral("EasyAntiCheat.dll"))
               || dir.exists(QStringLiteral("EasyAntiCheat_x64.dll"))
               || dir.exists(QStringLiteral("EasyAntiCheat_x86.dll"))) {
        profile.hasAntiCheat = true;
        profile.antiCheatName = QStringLiteral("EasyAntiCheat");
    } else if (QFileInfo(dir.filePath(QStringLiteral("BattlEye"))).isDir()
               || dir.exists(QStringLiteral("BEService.exe"))
               || dir.exists(QStringLiteral("BEClient_x64.dll"))
               || dir.exists(QStringLiteral("BEClient.dll"))) {
        profile.hasAntiCheat = true;
        profile.antiCheatName = QStringLiteral("BattlEye");
    }

    if (profile.hasAntiCheat) {
        appendWarning(profile.warning,
                      QStringLiteral("Anti-cheat detected (%1); injection and memory access may be blocked").arg(profile.antiCheatName));
    }
}

bool isElectronPackageJson(const QString &pkgPath)
{
    QFile f(pkgPath);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray head = f.read(16384);
    return head.contains("electron") || head.contains("Electron");
}

void applyDescriptor(EngineProfile &profile, EngineKind kind)
{
    const auto *desc = agt::detect::findEngineDescriptor(kind);
    if (!desc) return;
    profile.family = desc->family;
    profile.kind = desc->kind;
    profile.kindId = QString::fromUtf8(desc->kindId);
    profile.displayName = QString::fromUtf8(desc->displayNameEn);
    profile.supportsTranslation = desc->supportsTranslation;
    profile.supportsDemosaic = desc->supportsDemosaic;
    profile.supportsNativeBridge = desc->supportsNativeBridge;
}

} // namespace

EngineProfile detect(const QString &targetPath)
{
    EngineProfile profile;
    const QString trimmed = targetPath.trimmed();
    if (trimmed.isEmpty()) return profile;

    const QFileInfo fi(trimmed);
    if (!fi.exists()) return profile;

    const bool isFile = fi.isFile();
    const bool isDir = fi.isDir();
    const QString suffix = fi.suffix().toLower();

    // Directory masquerading as a game file (.exe/.html/.htm) must be rejected.
    if (isDir && (suffix == QStringLiteral("exe") || suffix == QStringLiteral("html") || suffix == QStringLiteral("htm"))) {
        return profile;
    }
    if (isFile && suffix != QStringLiteral("exe") && suffix != QStringLiteral("html") && suffix != QStringLiteral("htm")) {
        return profile;
    }

    profile.targetPath = fi.absoluteFilePath();
    profile.gameDir = isDir ? fi.absoluteFilePath() : fi.absolutePath();
    const QDir dir(profile.gameDir);
    const QString exeBaseName = isFile ? fi.completeBaseName() : QString();
    const QString fileName = isFile ? fi.fileName() : QString();

    // 1. HTML / Twine / SugarCube (.html / .htm)
    if (isFile && (suffix == QStringLiteral("html") || suffix == QStringLiteral("htm"))) {
        applyDescriptor(profile, EngineKind::HtmlWeb);
        profile.isSugarCube = sniffSugarCubeHtml(profile.targetPath);
        if (profile.isSugarCube) {
            profile.displayName = QStringLiteral("HTML / SugarCube");
        }
        return profile;
    }

    // 2. Unity IL2CPP
    const QStringList unityDataDirs = findUnityDataDirs(dir, exeBaseName);
    QString foundMetadataPath;
    bool hasIl2CppDataDir = false;
    for (const QString &dataDir : unityDataDirs) {
        const QString meta = dataDir + QStringLiteral("/il2cpp_data/Metadata/global-metadata.dat");
        if (QFileInfo::exists(meta)) {
            foundMetadataPath = meta;
            hasIl2CppDataDir = true;
            break;
        }
        if (QFileInfo(dataDir + QStringLiteral("/il2cpp_data")).isDir()) {
            hasIl2CppDataDir = true;
        }
    }
    const bool hasGameAssembly = dir.exists(QStringLiteral("GameAssembly.dll"));
    const bool hasUnityPlayer = dir.exists(QStringLiteral("UnityPlayer.dll"));
    if (hasIl2CppDataDir || (hasGameAssembly && (!unityDataDirs.isEmpty() || hasUnityPlayer))) {
        applyDescriptor(profile, EngineKind::UnityIl2Cpp);
        const auto ver = agt::detect::detectUnityVersion(profile.gameDir);
        if (ver.valid()) profile.engineVersion = ver.raw.isEmpty() ? ver.shortString() : ver.raw;
        if (!foundMetadataPath.isEmpty()) inspectIl2CppMetadata(foundMetadataPath, profile);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 3. Unity Mono (requires Managed/Assembly-CSharp.dll, Managed/UnityEngine*.dll, or UnityPlayer.dll;
    //    never matches arbitrary non-Unity *_Data directories)
    bool isUnityMono = hasUnityPlayer;
    if (!isUnityMono) {
        for (const QString &dataDir : unityDataDirs) {
            const QDir managedDir(dataDir + QStringLiteral("/Managed"));
            if (!managedDir.exists()) continue;
            if (managedDir.exists(QStringLiteral("Assembly-CSharp.dll"))
                || hasAnyFileMatching(managedDir, {QStringLiteral("UnityEngine*.dll")})) {
                isUnityMono = true;
                break;
            }
        }
    }
    if (isUnityMono) {
        applyDescriptor(profile, EngineKind::UnityMono);
        const auto ver = agt::detect::detectUnityVersion(profile.gameDir);
        if (ver.valid()) profile.engineVersion = ver.raw.isEmpty() ? ver.shortString() : ver.raw;
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 4. RPG Maker MZ
    if (dir.exists(QStringLiteral("js/rmmz_core.js"))
        || dir.exists(QStringLiteral("www/js/rmmz_core.js"))
        || dir.exists(QStringLiteral("js/rmmz_managers.js"))
        || dir.exists(QStringLiteral("www/js/rmmz_managers.js"))) {
        applyDescriptor(profile, EngineKind::RpgMakerMz);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 5. RPG Maker MV
    if (dir.exists(QStringLiteral("www/js/rpg_core.js"))
        || dir.exists(QStringLiteral("js/rpg_core.js"))) {
        applyDescriptor(profile, EngineKind::RpgMakerMv);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 6. TyranoBuilder (checked before Electron because Tyrano packages often use Electron)
    if (QFileInfo(dir.filePath(QStringLiteral("tyrano"))).isDir()
        || dir.exists(QStringLiteral("resources/app/tyrano/tyrano.js"))
        || QFileInfo(dir.filePath(QStringLiteral("resources/app/tyrano"))).isDir()) {
        applyDescriptor(profile, EngineKind::Tyrano);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 7. Electron
    const QString electronPkg = dir.filePath(QStringLiteral("resources/app/package.json"));
    if (dir.exists(QStringLiteral("resources/app.asar"))
        || dir.exists(QStringLiteral("resources/electron.asar"))
        || (QFileInfo::exists(electronPkg)
            && (isElectronPackageJson(electronPkg)
                || dir.exists(QStringLiteral("resources/default_app.asar"))
                || dir.exists(QStringLiteral("chrome_100_percent.pak"))
                || dir.exists(QStringLiteral("v8_context_snapshot.bin"))))) {
        applyDescriptor(profile, EngineKind::Electron);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 8. NW.js Web
    if (dir.exists(QStringLiteral("nw_100_percent.pak"))
        || dir.exists(QStringLiteral("nw.dll"))
        || dir.exists(QStringLiteral("nw_elf.dll"))
        || (dir.exists(QStringLiteral("icudtl.dat")) && dir.exists(QStringLiteral("package.json")))) {
        applyDescriptor(profile, EngineKind::NwjsWeb);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 9. Ren'Py
    const bool hasRenPyDir = QFileInfo(dir.filePath(QStringLiteral("renpy"))).isDir();
    const QDir renpyGameDir(dir.filePath(QStringLiteral("game")));
    const bool hasRenPyGameScripts = renpyGameDir.exists()
        && hasAnyFileMatching(renpyGameDir, {QStringLiteral("*.rpa"), QStringLiteral("*.rpyc"), QStringLiteral("*.rpy")});
    if (hasRenPyDir || (hasRenPyGameScripts && QFileInfo(dir.filePath(QStringLiteral("lib"))).isDir())) {
        applyDescriptor(profile, EngineKind::RenPy);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 10. Godot (MUST verify "GDPC" 4-byte magic to avoid misclassifying SiglusEngine Scene.pck!)
    static constexpr char kGodotMagic[4] = {'G', 'D', 'P', 'C'};
    bool isGodot = false;
    for (const QFileInfo &pck : dir.entryInfoList({QStringLiteral("*.pck")}, QDir::Files)) {
        if (hasFileWithMagic4(pck.absoluteFilePath(), kGodotMagic)) {
            isGodot = true;
            break;
        }
    }
    if (!isGodot && isFile && hasTrailerMagic4(profile.targetPath, kGodotMagic)) {
        isGodot = true;
    }
    if (isGodot) {
        applyDescriptor(profile, EngineKind::Godot);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 11. Unreal Engine
    bool isUnreal = QFileInfo(dir.filePath(QStringLiteral("Engine/Binaries"))).isDir()
        || QFileInfo(dir.filePath(QStringLiteral("../../../Engine/Binaries"))).isDir()
        || fileName.endsWith(QStringLiteral("-Win64-Shipping.exe"), Qt::CaseInsensitive)
        || fileName.endsWith(QStringLiteral("-Win32-Shipping.exe"), Qt::CaseInsensitive)
        || hasAnyFileMatching(QDir(dir.filePath(QStringLiteral("Content/Paks"))), {QStringLiteral("*.pak")});
    if (!isUnreal) {
        for (const QFileInfo &sub : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            if (hasAnyFileMatching(QDir(sub.absoluteFilePath() + QStringLiteral("/Content/Paks")), {QStringLiteral("*.pak")})) {
                isUnreal = true;
                break;
            }
        }
    }
    if (isUnreal) {
        // Normalize profile.gameDir when targetPath is <Root>/<Project>/Binaries/Win{64,32}/*-Win{64,32}-Shipping.exe
        // so UnrealLocresCodec, Ue4ssLiveBridge, and agt::backup::backupPaths/restoreBackup share one root.
        const QString leafName = QFileInfo(profile.gameDir).fileName();
        if (leafName.compare(QStringLiteral("Win64"), Qt::CaseInsensitive) == 0
            || leafName.compare(QStringLiteral("Win32"), Qt::CaseInsensitive) == 0) {
            QDir up(profile.gameDir);
            if (up.cdUp()
                && QFileInfo(up.absolutePath()).fileName().compare(QStringLiteral("Binaries"), Qt::CaseInsensitive) == 0
                && up.cdUp()) {
                const QString projDir = QDir::cleanPath(up.absolutePath());
                QDir rootUp(projDir);
                if (rootUp.cdUp() && QFileInfo(rootUp.filePath(QStringLiteral("Engine/Binaries"))).isDir()) {
                    profile.gameDir = QDir::cleanPath(rootUp.absolutePath());
                } else if (QFileInfo(projDir + QStringLiteral("/Content")).isDir()) {
                    profile.gameDir = projDir;
                }
            }
        }
        applyDescriptor(profile, EngineKind::Unreal);
        detectAntiCheat(QDir(profile.gameDir), profile);
        return profile;
    }

    // 12. KiriKiri
    if (hasAnyFileMatching(dir, {QStringLiteral("*.xp3")})
        || hasAnyFileMatching(QDir(dir.filePath(QStringLiteral("data"))), {QStringLiteral("*.xp3")})
        || dir.exists(QStringLiteral("krmovie.dll"))
        || dir.exists(QStringLiteral("krdevui.dll"))) {
        applyDescriptor(profile, EngineKind::KiriKiri);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 13. WOLF RPG
    const QDir dataSubDir(dir.filePath(QStringLiteral("Data")));
    if (dir.exists(QStringLiteral("Data.wolf"))
        || hasAnyFileMatching(dataSubDir, {QStringLiteral("*.wolf")})
        || dir.exists(QStringLiteral("Data/BasicData/SysDatabase.dat"))
        || QFileInfo(dir.filePath(QStringLiteral("Data/BasicData"))).isDir()) {
        applyDescriptor(profile, EngineKind::WolfRpg);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 14. RPG Maker VX Ace / VX / XP (Ruby / RGSS)
    if (hasAnyFileMatching(dir, {QStringLiteral("RGSS*.dll"), QStringLiteral("Game.rgss*")})
        || hasAnyFileMatching(QDir(dir.filePath(QStringLiteral("System"))), {QStringLiteral("RGSS*.dll")})
        || hasAnyFileMatching(dataSubDir, {QStringLiteral("*.rvdata2"), QStringLiteral("*.rvdata"), QStringLiteral("*.rxdata")})) {
        applyDescriptor(profile, EngineKind::RpgMakerRuby);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 15. GameMaker
    if (dir.exists(QStringLiteral("data.win")) || dir.exists(QStringLiteral("game.unx"))) {
        applyDescriptor(profile, EngineKind::GameMaker);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 16. Artemis
    if (hasAnyFileMatching(dir, {QStringLiteral("*.pfs"), QStringLiteral("*.pfs.000")})) {
        applyDescriptor(profile, EngineKind::Artemis);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 17. Pixel Game Maker MV (checked before Cocos2d-x because PGMMV bundles libcocos2d.dll)
    if (dir.exists(QStringLiteral("Resources/data/project.json"))) {
        applyDescriptor(profile, EngineKind::PixelGameMakerMv);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 18. Cocos2d-x (checked before generic Lua DLLs because Cocos2d-x games often bundle lua51/luajit)
    if (dir.exists(QStringLiteral("libcocos2d.dll"))) {
        applyDescriptor(profile, EngineKind::Cocos2dx);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 19. LÖVE / Lua
    if (dir.exists(QStringLiteral("love.dll"))
        || dir.exists(QStringLiteral("lua51.dll"))
        || dir.exists(QStringLiteral("lua53.dll"))
        || dir.exists(QStringLiteral("lua54.dll"))
        || dir.exists(QStringLiteral("luajit.dll"))) {
        applyDescriptor(profile, EngineKind::LoveLua);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 20. SiglusEngine (checked after Godot; Scene.pck without GDPC + Gameexe.dat)
    if (fileName.compare(QStringLiteral("SiglusEngine.exe"), Qt::CaseInsensitive) == 0
        || dir.exists(QStringLiteral("SiglusEngine.exe"))
        || (dir.exists(QStringLiteral("Gameexe.dat"))
            && dir.exists(QStringLiteral("Scene.pck"))
            && !hasFileWithMagic4(dir.filePath(QStringLiteral("Scene.pck")), kGodotMagic))) {
        applyDescriptor(profile, EngineKind::Siglus);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 21. YU-RIS
    if (hasAnyFileMatching(dir, {QStringLiteral("*.ypf")})
        || hasAnyFileMatching(QDir(dir.filePath(QStringLiteral("pac"))), {QStringLiteral("*.ypf")})) {
        applyDescriptor(profile, EngineKind::YuRis);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 22. AliceSoft
    if (fileName.compare(QStringLiteral("System40.exe"), Qt::CaseInsensitive) == 0
        || dir.exists(QStringLiteral("System40.exe"))
        || dir.exists(QStringLiteral("AliceStart.ini"))
        || (hasAnyFileMatching(dir, {QStringLiteral("*.ain")}) && hasAnyFileMatching(dir, {QStringLiteral("*.afa")}))) {
        applyDescriptor(profile, EngineKind::AliceSoft);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 23. BGI / AdvHD
    if (fileName.compare(QStringLiteral("AdvHD.exe"), Qt::CaseInsensitive) == 0
        || fileName.compare(QStringLiteral("BGI.exe"), Qt::CaseInsensitive) == 0
        || dir.exists(QStringLiteral("AdvHD.exe"))
        || dir.exists(QStringLiteral("AdvHDLang.dll"))
        || dir.exists(QStringLiteral("BGI.exe"))) {
        applyDescriptor(profile, EngineKind::BgiAdvHd);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 24. Java
    const bool hasJar = hasAnyFileMatching(dir, {QStringLiteral("*.jar")})
        || hasAnyFileMatching(QDir(dir.filePath(QStringLiteral("lib"))), {QStringLiteral("*.jar")});
    if (hasJar
        && (QFileInfo(dir.filePath(QStringLiteral("jre"))).isDir()
            || QFileInfo(dir.filePath(QStringLiteral("runtime"))).isDir()
            || QFileInfo(dir.filePath(QStringLiteral("jdk"))).isDir()
            || (isFile && hasLaunch4jMarker(profile.targetPath)))) {
        applyDescriptor(profile, EngineKind::Java);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 25. SRPG Studio (data.dts starts with "SDTS" magic alongside runtime.rts or system.dat)
    static constexpr char kSrpgMagic[4] = {'S', 'D', 'T', 'S'};
    if (hasFileWithMagic4(dir.filePath(QStringLiteral("data.dts")), kSrpgMagic)
        && (dir.exists(QStringLiteral("runtime.rts")) || dir.exists(QStringLiteral("system.dat")))) {
        applyDescriptor(profile, EngineKind::SrpgStudio);
        detectAntiCheat(dir, profile);
        return profile;
    }

    // 26. Native fallback for any valid existing .exe
    if (isFile && suffix == QStringLiteral("exe")) {
        applyDescriptor(profile, EngineKind::Native);
        detectAntiCheat(dir, profile);
        return profile;
    }

    return profile;
}

QString kindToHintString(EngineKind kind)
{
    if (const auto *desc = agt::detect::findEngineDescriptor(kind)) {
        return QString::fromUtf8(desc->hintString);
    }
    return QStringLiteral("native");
}

QString familyDisplayName(RuntimeFamily family, int language)
{
    struct FamilyInfo {
        RuntimeFamily family;
        const char *zh;
        const char *en;
    };
    static constexpr FamilyInfo kFamilies[] = {
        {RuntimeFamily::Unity,        "Unity",      "Unity"},
        {RuntimeFamily::WebCdp,       "Web CDP",    "Web CDP"},
        {RuntimeFamily::RenPy,        "Ren'Py",     "Ren'Py"},
        {RuntimeFamily::NativeMemory, "原生内存",   "Native Memory"},
        {RuntimeFamily::Unknown,      "未知",       "Unknown"},
    };
    for (const auto &entry : kFamilies) {
        if (entry.family == family) {
            return agt::bilingual(language, entry.zh, entry.en);
        }
    }
    return agt::bilingual(language, "未知", "Unknown");
}

QString familyKey(RuntimeFamily family)
{
    struct FamilyKeyInfo {
        RuntimeFamily family;
        const char *key;
    };
    static constexpr FamilyKeyInfo kKeys[] = {
        {RuntimeFamily::Unity,        "unity"},
        {RuntimeFamily::WebCdp,       "web-cdp"},
        {RuntimeFamily::RenPy,        "renpy"},
        {RuntimeFamily::NativeMemory, "native-memory"},
        {RuntimeFamily::Unknown,      "unknown"},
    };
    for (const auto &entry : kKeys) {
        if (entry.family == family) {
            return QString::fromUtf8(entry.key);
        }
    }
    return QStringLiteral("unknown");
}

} // namespace engine
