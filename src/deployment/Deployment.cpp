#include "deployment/Deployment.h"
#include "detail/DeploymentInternal.h"

#include "foundation/ConfigManager.h"
#include "detect/EngineDetector.h"
#include "detect/UnityVersionProbe.h"
#include "foundation/AppPaths.h"
#include "foundation/BackupStore.h"
#include "foundation/BilingualText.h"
#include "foundation/ProcessSupervisor.h"
#include "foundation/SafeFs.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <cstring>
#include <mutex>
#include <vector>

namespace deployment {

static int g_language = 1; // 错误文案语言，随启动页切换
void setLanguage(int language)
{
    g_language = language;
    agt::backup::setLanguage(language);
}

namespace detail {
QString text(const char *chinese, const char *english) { return agt::bilingual(g_language, chinese, english); }
} // namespace detail

static std::mutex g_shaOverrideMutex;
static QHash<QString, QString> g_shaOverridesForTest;

void setDownloadSha256OverrideForTest(const QString &url, const QString &sha256)
{
    std::lock_guard<std::mutex> lock(g_shaOverrideMutex);
    if (url.isEmpty()) {
        g_shaOverridesForTest.clear();
    } else if (sha256.isEmpty()) {
        g_shaOverridesForTest.remove(url);
    } else {
        g_shaOverridesForTest.insert(url, sha256.trimmed().toLower());
    }
}

QString expectedSha256ForPinnedUrl(const QString &url)
{
    {
        std::lock_guard<std::mutex> lock(g_shaOverrideMutex);
        const auto it = g_shaOverridesForTest.constFind(url);
        if (it != g_shaOverridesForTest.constEnd())
            return it.value();
    }
    struct PinnedEntry {
        const char *url;
        const char *sha256;
    };
    static const PinnedEntry kPinned[] = {
        {detail::URL_BEPINEX[0],        "6c57a714a892efb4e9e1fef63d608a3391f30ec984031c465404e4ee381a0755"},
        {detail::URL_BEPINEX[1],        "a4024dafaca5d3784097e34b3c2921415030c0b461e52f30053ed8914be9622d"},
        {detail::URL_XUAT,              "836a4066b9369b0d23dc1b0ef6336ad7fe7ae16880931259ec4d157aff7a81c0"},
        {detail::URL_RR,                "93c86ffc1d6d849b9964732a2c44594689990515d02cb2a78bd6aaa4cec0bf0e"},
        {detail::URL_UUD,               "b1bf1c575659de330a75083dbd4297e54b362caf492abe38da53b43e86010d3d"},
        {detail::URL_BEPINEX_IL2CPP[0], "f4cc496bd098a0df4164b81e3737297707f13a47c2478dba2f60eefab784817a"},
        {detail::URL_BEPINEX_IL2CPP[1], "d5954a5993ec39cd1133603d85bff93875d30b6411b712cc13dcf03c8e08a4d3"},
        {detail::URL_XUAT_IL2CPP,       "639392d3ee3c7542cca98c6c04b384deee4961fe965f3d80a4d9c8413884a0f3"},
        {detail::URL_RR_IL2CPP,         "7571fea3f3dc5acc80a804ee34bfc828c3dede7139adaf727ccc6a74096b37ea"},
        {detail::URL_EIKANYA_IL2CPP,    "544e34ce1a3149bf4cd5ad89d504b6a86cc4992ae910ce7ec249ac2f20b21a09"},
        {detail::URL_RUE_IL2CPP,        "c515afda1d0f71da853e3d9294b47fcca9eec953a76925d7b927d63597f0dcd9"},
        {detail::URL_RUE,               "7cdb195fe9f3a0ae0d6d05f92125eac79977a3900ae4a8d8a625d9be7c2028a9"},
        {detail::URL_IL2CPP_V108_PATCH, detail::EXPECTED_IL2CPP_V108_PATCH_SHA256},
    };
    for (const auto &entry : kPinned) {
        if (url == QLatin1String(entry.url))
            return QString::fromLatin1(entry.sha256);
    }
    return {};
}

const char *expectedIl2CppMetadataPatchSha256()
{
    return detail::EXPECTED_IL2CPP_V108_PATCH_SHA256;
}

quint16 readPEMachineType(const QString &exePath)
{
    return agt::detect::readPEMachineType(exePath);
}

// vendor 目录：UNITYTOOLS_VENDOR_DIR > applicationDirPath 向上 6 级已有的 vendor > applicationDirPath/vendor（下载缓存落点）
QDir vendorDir()
{
    return QDir(agt::paths::vendorDir());
}

QString findVendorZip(const QString &prefix, const QString &suffix)
{
    for (const QFileInfo &fi : vendorDir().entryInfoList(QStringList() << (prefix + "*" + suffix), QDir::Files))
        return fi.absoluteFilePath();
    return QString();
}

bool isIl2CppGame(const QString &gameDir)
{
    if (gameDir.isEmpty()) return false;
    return engine::detect(gameDir).kind == engine::EngineKind::UnityIl2Cpp;
}

bool isUrpUnityGame(const QString &gameDir)
{
    if (gameDir.isEmpty()) return false;
    static constexpr const char *kUrpDll = "Unity.RenderPipelines.Universal.Runtime.dll";
    if (QFile::exists(gameDir + QStringLiteral("/BepInEx/interop/") + QLatin1String(kUrpDll)))
        return true;
    const QDir d(gameDir);
    for (const QFileInfo &di : d.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        if (QFile::exists(di.absoluteFilePath() + QStringLiteral("/Managed/") + QLatin1String(kUrpDll)))
            return true;
        QFile sa(di.absoluteFilePath() + QStringLiteral("/ScriptingAssemblies.json"));
        if (sa.open(QIODevice::ReadOnly)) {
            const QByteArray body = sa.read(2 * 1024 * 1024);
            if (body.contains(kUrpDll))
                return true;
        }
    }
    return false;
}

bool isUnity6Il2CppUrpGame(const QString &gameDir)
{
    if (gameDir.isEmpty()) return false;
    if (!isIl2CppGame(gameDir) || !isUrpUnityGame(gameDir)) return false;
    const UnityVersion ver = detectUnityVersion(gameDir);
    return ver.valid() && ver.major >= 6000;
}

bool isPureAscii(const QString &s)
{
    for (const QChar c : s)
        if (c.unicode() > 127) return false;
    return true;
}

QString versionString(const QString &exePath, const QString &field)
{
    return agt::paths::exeVersionString(exePath, field);
}

UnityVersion detectUnityVersion(const QString &gameDir)
{
    return agt::detect::detectUnityVersion(gameDir);
}

int detectIl2CppMetadataVersion(const QString &gameDir)
{
    return agt::detect::detectIl2CppMetadataVersion(gameDir);
}

bool isMonoCorlibStripped(const QString &gameDir)
{
    return agt::detect::isMonoCorlibStripped(gameDir);
}

QStringList locateSaveDirs(const QString &gameDir, const QString &exePath)
{
    QStringList out;
    QSet<QString> seen;
    auto add = [&out, &seen](const QString &p) {
        if (p.isEmpty() || !QDir(p).exists()) return;
        const qsizetype before = seen.size();
        seen.insert(QFileInfo(p).canonicalFilePath().toLower());
        if (seen.size() != before) out << p;
    };
    // 1) 游戏目录内常见存档目录（galgame/Unity 命名习惯，含日文）
    const QDir d(gameDir);
    const QStringList names = {
        QStringLiteral("Save"), QStringLiteral("save"), QStringLiteral("saves"),
        QStringLiteral("SaveData"), QStringLiteral("Savedata"), QStringLiteral("SAVE"),
        QStringLiteral("SavingGames"), QStringLiteral("SaveGame"), QStringLiteral("SavingLoadData"),
        QString::fromUtf8("\xe3\x82\xbb\xe3\x83\xbc\xe3\x83\x96"),
        QString::fromUtf8("\xe3\x82\xbb\xe3\x83\xbc\xe3\x83\x96\xe3\x83\x87\xe3\x83\xbc\xe3\x82\xbf") };
    for (const QString &name : names)
        add(d.absoluteFilePath(name));
    // 2) Unity persistentDataPath：AppData/LocalLow/<公司>/<产品>
    const QString lowRoot = QDir::homePath() + "/AppData/LocalLow";
    const QString company = versionString(exePath, "CompanyName");
    const QString product = versionString(exePath, "ProductName");
    if (!company.isEmpty()) {
        const QString c = lowRoot + "/" + company;
        if (!product.isEmpty()) add(c + "/" + product);
        if (QDir(c).exists()) { // 公司目录下扫含 exe 名的产品目录
            const QString base = QFileInfo(exePath).completeBaseName();
            for (const QFileInfo &di : QDir(c).entryInfoList(QDir::Dirs))
                if (di.fileName().contains(base, Qt::CaseInsensitive)) add(di.absoluteFilePath());
        }
    }
    if (QDir(lowRoot).exists()) { // 公司名未知：模糊匹配 LocalLow 两级中含 exe 名的目录
        const QString base = QFileInfo(exePath).completeBaseName();
        for (const QFileInfo &ci : QDir(lowRoot).entryInfoList(QDir::Dirs))
            for (const QFileInfo &pi : QDir(ci.absoluteFilePath()).entryInfoList(QDir::Dirs))
                if (pi.fileName().contains(base, Qt::CaseInsensitive)) add(pi.absoluteFilePath());
    }
    return out;
}

QString asciiLaunchPath(const QString &exePath, QString *err)
{
    const QFileInfo linkFi(exePath);
    const QString gameDir = linkFi.absolutePath();
    if (isPureAscii(exePath) && gameDir.size() <= 160) return exePath;
#ifdef Q_OS_WIN
    // junction 目录联接：整个游戏目录原样映射到卷根的纯 ASCII 路径——exe 文件名
    // 与全部按名字的相对查找（<exe名>_Data、BepInEx/、UnityPlayer.dll 等）保持
    // 原名不变。不用 8.3 短路径：它会把 exe 文件名截断成 XXXXXX~1，导致 Unity
    // 找不到数据目录而报 "Data folder not found"
    QString volume = QDir(gameDir).absolutePath().left(3); // 形如 "E:/"
    if (!volume.contains(':')) volume = "C:/";
    const QString linkRoot = volume + "anonGameTools_links";
    if (!QDir().mkpath(linkRoot)) {
        if (err) *err = detail::text("无法创建联接目录 %1", "Could not create the junction folder %1").arg(linkRoot);
        return QString();
    }
    const QString normalized = QDir::cleanPath(gameDir).replace(QLatin1Char('\\'), QLatin1Char('/')).toLower();
    const QString hash12 = QString::fromLatin1(
        QCryptographicHash::hash(normalized.toUtf8(), QCryptographicHash::Sha256).toHex().left(12));
    const QString linkPath = linkRoot + QStringLiteral("/g") + hash12;
    const QFileInfo linkPathFi(linkPath);
    if (!linkPathFi.exists() && linkPathFi.isJunction())
        QDir().rmdir(linkPath); // 清理指向已删除目标的悬空 junction
    if (!QFileInfo(linkPath).exists()) {
        if (!agt::fs::createJunction(linkPath, gameDir)) {
            if (err) *err = detail::text("创建 ASCII 联接目录失败（FSCTL_SET_REPARSE_POINT）",
                                         "Could not create the ASCII junction (FSCTL_SET_REPARSE_POINT)");
            return QString();
        }
    }
    return linkPath + "/" + linkFi.fileName();
#else
    Q_UNUSED(err);
    return exePath;
#endif
}

QString findGameExe(const QString &gameDir)
{
    return agt::paths::findGameExe(gameDir);
}

QString findToolFile(const QString &relPath)
{
    return agt::paths::findToolFile(relPath);
}

bool hasPluginDll(const QString &gameDir, const QString &nameContains)
{
    const QString plugins = gameDir + "/BepInEx/plugins";
    if (!QDir(plugins).exists()) return false;
    QDirIterator it(plugins, QStringList() << "*.dll", QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
        if (QFileInfo(it.next()).fileName().contains(nameContains, Qt::CaseInsensitive))
            return true;
    return false;
}

bool isBepInExDeployed(const QString &gameDir)
{
    const bool hasCore = QFile::exists(gameDir + "/BepInEx/core/BepInEx.dll")               // 5.x Mono
                      || QFile::exists(gameDir + "/BepInEx/core/BepInEx.Core.dll")          // 6.x Mono
                      || QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll"); // 6.x IL2CPP
    return hasCore && detail::isDoorstopEnabled(gameDir) && detail::hasDoorstopProxy(gameDir);
}

bool isXuatDeployed(const QString &gameDir)
{
    return QFile::exists(gameDir + "/BepInEx/core/XUnity.Common.dll")
        && hasPluginDll(gameDir, "ResourceRedirector")
        && QFile::exists(gameDir + "/BepInEx/config/AutoTranslatorConfig.ini");
}

static bool isSafeRendererDemosaicEnabled(const QString &gameDir)
{
    QFile f(gameDir + "/BepInEx/config/UnityTools.SafeRendererDemosaic.cfg");
    if (!f.open(QIODevice::ReadOnly)) return false;
    bool inGeneral = false;
    for (const QByteArray &raw : f.readAll().split('\n')) {
        const QString line = QString::fromUtf8(raw).trimmed();
        if (line.startsWith('[') && line.endsWith(']')) {
            inGeneral = (line.compare(QStringLiteral("[General]"), Qt::CaseInsensitive) == 0);
            continue;
        }
        if (!inGeneral || line.startsWith('#')) continue;
        const qsizetype eq = line.indexOf('=');
        if (eq > 0 && line.left(eq).trimmed().compare(QStringLiteral("Enabled"), Qt::CaseInsensitive) == 0)
            return line.mid(eq + 1).trimmed().compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
    }
    return false;
}

bool isDemosaicDeployed(const QString &gameDir)
{
    return hasPluginDll(gameDir, "Demosaic")
        || (QFile::exists(gameDir + "/BepInEx/plugins/UnityToolsBridge.dll")
            && isSafeRendererDemosaicEnabled(gameDir));
}

bool isCheatDeployed(const QString &gameDir)
{
    if (isIl2CppGame(gameDir)) return QFile::exists(gameDir + "/BepInEx/plugins/UnityToolsBridge.dll");
    return hasPluginDll(gameDir, "RuntimeUnityEditor") || QFile::exists(gameDir + "/BepInEx/plugins/UnityToolsBridge.dll");
}

Injector detectInjector(const QString &gameDir)
{
    return isIl2CppGame(gameDir) ? Injector::Il2Cpp : Injector::Mono;
}

bool interopGenerated(const QString &gameDir)
{
    QDirIterator it(gameDir + "/BepInEx/interop", QStringList() << "*.dll", QDir::Files);
    return it.hasNext(); // 至少 1 个 dll 即视为已生成（功能必需的最小判定）
}

static bool isFreshLog(const QFileInfo &fi, const QDateTime &sinceUtc)
{
    if (!fi.exists() || !fi.isFile()) return false;
    if (!sinceUtc.isValid()) return true;
    return fi.lastModified().toUTC() >= sinceUtc.toUTC().addSecs(-2);
}

bool chainloaderSucceeded(const QString &gameDir, const QDateTime &sinceUtc)
{
    for (const QString &name : { QStringLiteral("LogOutput.log"), QStringLiteral("LogOutput.txt") }) {
        const QString path = gameDir + QStringLiteral("/BepInEx/") + name;
        if (!isFreshLog(QFileInfo(path), sinceUtc)) continue;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const bool ok = f.readAll().contains("Chainloader startup complete");
        f.close();
        if (ok) return true;
    }
    return false;
}

InjectionFailure inspectInjectionFailure(const QString &gameDir, const QDateTime &sinceUtc, bool processExited)
{
    if (gameDir.isEmpty()) return {};

    // 1. Mono preloader 崩溃日志（preloader_*.log 写在游戏根目录，崩溃时往往还没创建 LogOutput.log）
    const QDir root(gameDir);
    for (const QFileInfo &fi : root.entryInfoList({QStringLiteral("preloader_*.log")}, QDir::Files, QDir::Time)) {
        if (!isFreshLog(fi, sinceUtc)) continue;
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
        for (QString line : lines) {
            line = line.trimmed();
            if (line.isEmpty()) continue;
            if (line.contains(QStringLiteral("MissingMethodException"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("TypeLoadException"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("EntryPointNotFoundException"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("BadImageFormatException"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("Could not load file or assembly"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("Unhandled Exception"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("Failed to run preloader"), Qt::CaseInsensitive)
                || line.contains(QStringLiteral("[Fatal"), Qt::CaseInsensitive)) {
                return {InjectionFailureKind::MonoPreloaderCrash, line, fi.absoluteFilePath()};
            }
        }
    }

    // 2. BepInEx/LogOutput.log / LogOutput.txt（按根因优先级：UnsupportedMetadata > UnityLibs404 > InteropFailed > ChainloaderFatal）
    bool anyFreshLogHasPluginLoad = false;
    bool anyFreshLogHasChainloaderComplete = false;
    QString firstFreshLogPath;
    for (const QString &name : { QStringLiteral("LogOutput.log"), QStringLiteral("LogOutput.txt") }) {
        const QString path = gameDir + QStringLiteral("/BepInEx/") + name;
        const QFileInfo fi(path);
        if (!isFreshLog(fi, sinceUtc)) continue;
        if (firstFreshLogPath.isEmpty()) firstFreshLogPath = path;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QString content = QString::fromUtf8(f.readAll());
        if (content.contains(QStringLiteral("Chainloader startup complete")))
            anyFreshLogHasChainloaderComplete = true;
        if (content.contains(QStringLiteral("Loading [")))
            anyFreshLogHasPluginLoad = true;
        const QStringList lines = content.split(QLatin1Char('\n'));

        QString metaLine, libs404Line, interopLine, fatalLine, monoFatalLine;
        const bool mentionsInterop = content.contains(QStringLiteral("InteropManager"), Qt::CaseInsensitive)
                                  || content.contains(QStringLiteral("unity-libs"), Qt::CaseInsensitive)
                                  || content.contains(QStringLiteral("DownloadUnityLibs"), Qt::CaseInsensitive)
                                  || content.contains(QStringLiteral("unity.bepinex.dev"), Qt::CaseInsensitive);
        for (QString line : lines) {
            line = line.trimmed();
            if (line.isEmpty()) continue;
            if (metaLine.isEmpty()
                && (line.contains(QStringLiteral("Unsupported metadata version"), Qt::CaseInsensitive)
                    || (line.contains(QStringLiteral("metadata version"), Qt::CaseInsensitive)
                        && (line.contains(QStringLiteral("unsupported"), Qt::CaseInsensitive)
                            || line.contains(QStringLiteral("not supported"), Qt::CaseInsensitive))))) {
                metaLine = line;
            }
            if (libs404Line.isEmpty() && mentionsInterop
                && (line.contains(QStringLiteral("404 (Not Found)"), Qt::CaseInsensitive)
                    || line.contains(QStringLiteral("404 Not Found"), Qt::CaseInsensitive)
                    || line.contains(QStringLiteral("status code does not indicate success: 404"), Qt::CaseInsensitive)
                    || (line.contains(QStringLiteral("InteropManager"), Qt::CaseInsensitive)
                        && line.contains(QStringLiteral("404"))))) {
                libs404Line = line;
            }
            if (interopLine.isEmpty()
                && (line.contains(QStringLiteral("Failed to generate Il2Cpp interop"), Qt::CaseInsensitive)
                    || (line.contains(QStringLiteral("InteropManager"), Qt::CaseInsensitive)
                        && (line.contains(QStringLiteral("[Error"), Qt::CaseInsensitive)
                            || line.contains(QStringLiteral("[Fatal"), Qt::CaseInsensitive))))) {
                interopLine = line;
            }
            if (fatalLine.isEmpty()
                && (line.contains(QStringLiteral("Unable to execute IL2CPP chainloader"), Qt::CaseInsensitive)
                    || (line.contains(QStringLiteral("[Fatal"), Qt::CaseInsensitive)
                        && (line.contains(QStringLiteral("IL2CPP"), Qt::CaseInsensitive)
                            || line.contains(QStringLiteral("Chainloader"), Qt::CaseInsensitive))))) {
                fatalLine = line;
            }
            if (monoFatalLine.isEmpty()
                && line.contains(QStringLiteral("[Fatal"), Qt::CaseInsensitive)
                && line.contains(QStringLiteral("MissingMethodException"), Qt::CaseInsensitive)) {
                monoFatalLine = line;
            }
        }

        if (!metaLine.isEmpty())
            return {InjectionFailureKind::Il2CppUnsupportedMetadata, metaLine, path};
        if (!libs404Line.isEmpty())
            return {InjectionFailureKind::Il2CppUnityLibs404, libs404Line, path};
        if (!interopLine.isEmpty())
            return {InjectionFailureKind::Il2CppInteropFailed, interopLine, path};
        if (!fatalLine.isEmpty())
            return {InjectionFailureKind::Il2CppChainloaderFatal, fatalLine, path};
        if (!monoFatalLine.isEmpty())
            return {InjectionFailureKind::MonoPreloaderCrash, monoFatalLine, path};
    }
    if (processExited
        && isIl2CppGame(gameDir)
        && QFile::exists(gameDir + QStringLiteral("/BepInEx/core/BepInEx.Unity.IL2CPP.dll"))
        && detail::hasDoorstopProxy(gameDir)
        && detail::isDoorstopEnabled(gameDir)
        && !anyFreshLogHasChainloaderComplete
        && !anyFreshLogHasPluginLoad
        && !chainloaderSucceeded(gameDir, sinceUtc)) {
        return {
            InjectionFailureKind::Il2CppEarlyPreloaderCrash,
            detail::text(
                "BepInEx 6 IL2CPP 在引擎初始化阶段即提前崩溃（未到达插件加载阶段），建议检查兼容补丁升级，或暂时关闭 BepInEx 注入后验证游戏本体。",
                "BepInEx 6 IL2CPP crashed early during engine initialization before plugin loading; check for compatibility patch updates or temporarily disable injection to verify the base game."),
            firstFreshLogPath
        };
    }
    return {};
}

static bool isSafeAppInfoSegment(const QString &segment)
{
    if (segment.isEmpty() || segment == QLatin1String(".") || segment == QLatin1String(".."))
        return false;
    if (segment.contains(QStringLiteral("..")))
        return false;
    for (const QChar ch : segment) {
        const ushort u = ch.unicode();
        if (u < 0x20 || ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QLatin1Char(':'))
            return false;
    }
    return true;
}

QString resolveUnityPlayerLogPath(const QString &gameDir)
{
    if (gameDir.isEmpty()) return {};
    const QDir dir(gameDir);
    if (!dir.exists()) return {};

    for (const QFileInfo &di : dir.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        QFile f(di.absoluteFilePath() + QStringLiteral("/app.info"));
        if (!f.exists() || !f.open(QIODevice::ReadOnly)) continue;
        QByteArray raw = f.read(4096);
        if (raw.startsWith("\xEF\xBB\xBF")) raw.remove(0, 3);
        const QStringList rawLines = QString::fromUtf8(raw).split(QLatin1Char('\n'));
        QStringList clean;
        for (QString line : rawLines) {
            if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
            line = line.trimmed();
            if (!line.isEmpty()) clean << line;
            if (clean.size() >= 2) break;
        }
        if (clean.size() >= 2) {
            if (!isSafeAppInfoSegment(clean[0]) || !isSafeAppInfoSegment(clean[1]))
                return {};
            return QDir::homePath() + QStringLiteral("/AppData/LocalLow/")
                + clean[0] + QLatin1Char('/') + clean[1] + QStringLiteral("/Player.log");
        }
    }
    return {};
}

PlayerLogBridgeError inspectPlayerLogBridgeErrorDetail(const QString &gameDir,
                                                       const QString &explicitPlayerLog,
                                                       const QDateTime &sinceUtc)
{
    const QString logPath = explicitPlayerLog.isEmpty() ? resolveUnityPlayerLogPath(gameDir) : explicitPlayerLog;
    if (logPath.isEmpty()) return {};

    const QFileInfo fi(logPath);
    if (!isFreshLog(fi, sinceUtc)) return {};

    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly)) return {};

    // O(1) bounded memory read: head 512 KB (startup Chainloader:Start()) + tail 512 KB.
    constexpr qint64 kHalfBudget = 512 * 1024;
    const qint64 fileSize = f.size();
    QByteArray raw;
    if (fileSize <= kHalfBudget * 2) {
        raw = f.readAll();
    } else {
        raw = f.read(kHalfBudget);
        raw.append('\n');
        f.seek(fileSize - kHalfBudget);
        QByteArray tail = f.readAll();
        const qsizetype nl = tail.indexOf('\n');
        if (nl >= 0) tail.remove(0, nl + 1);
        raw.append(tail);
    }

    const QStringList lines = QString::fromUtf8(raw).split(QLatin1Char('\n'));
    const auto isExceptionLine = [](const QString &line) {
        return line.contains(QStringLiteral("MissingMethodException"), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("TypeLoadException"), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("MissingFieldException"), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("BadImageFormatException"), Qt::CaseInsensitive);
    };
    const auto isBridgeContext = [](const QString &line) {
        return line.contains(QStringLiteral("UnityToolsBridge"), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("UnityTools."), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("BepInEx.Bootstrap.Chainloader:Start"), Qt::CaseInsensitive)
            || line.contains(QStringLiteral("BepInEx.Bootstrap.Chainloader.Start"), Qt::CaseInsensitive)
            || (line.contains(QStringLiteral("Chainloader"), Qt::CaseInsensitive)
                && line.contains(QStringLiteral("AddComponent"), Qt::CaseInsensitive));
    };

    const qsizetype n = lines.size();
    for (qsizetype i = 0; i < n; ++i) {
        const QString line = lines[i].trimmed();
        if (line.isEmpty() || !isExceptionLine(line)) continue;
        const qsizetype lo = qMax<qsizetype>(0, i - 4);
        const qsizetype hi = qMin<qsizetype>(n - 1, i + 12);
        bool nearBridge = false;
        for (qsizetype j = lo; j <= hi; ++j) {
            if (isBridgeContext(lines[j])) {
                nearBridge = true;
                break;
            }
        }
        if (!nearBridge) continue;

        QString exLine = line;
        if (exLine.size() > 320) exLine = exLine.left(320) + QStringLiteral("...");
        PlayerLogBridgeError err;
        err.exceptionLine = exLine;
        err.playerLogPath = logPath;
        err.messageZh = QStringLiteral("检测到桥接插件加载异常（%1），游戏控制桥接未就绪；详见 Unity 日志：%2")
                            .arg(exLine, logPath);
        err.messageEn = QStringLiteral("Bridge plugin failed to load (%1); live game control is unavailable. See Unity log: %2")
                            .arg(exLine, logPath);
        return err;
    }
    return {};
}

QString inspectPlayerLogBridgeError(const QString &gameDir,
                                    const QString &explicitPlayerLog,
                                    const QDateTime &sinceUtc)
{
    const PlayerLogBridgeError err = inspectPlayerLogBridgeErrorDetail(gameDir, explicitPlayerLog, sinceUtc);
    if (!err.detected()) return {};
    return g_language == 1 ? err.messageZh : err.messageEn;
}

void applyProxyEnvironment(QProcessEnvironment &env, const AppConfig &cfg)
{
    agt::proc::applyProxyEnvironment(env, cfg);
}

void scanDemosaicLog(const QString &gameDir, DemosaicScan &scan)
{
    QFile f(gameDir + "/BepInEx/LogOutput.log"); // BepInEx 以 FileShare.Read 持有并每 2s 刷盘；QFile 只读打开共享读写
    if (!f.open(QIODevice::ReadOnly)) return;
    if (f.size() < scan.offset) scan = {};
    f.seek(scan.offset);
    const QByteArray chunk = f.readAll();
    const qsizetype end = chunk.lastIndexOf('\n') + 1; // 未写完的末行留到下次
    scan.offset += end;
    for (const QByteArray &line : chunk.left(end).split('\n')) {
        if (line.contains("Removing mozaic material") || line.contains("Disabling mozaic renderer") || line.contains("Disabling mosaic renderer") || line.contains("Replacing shared material")) {
            ++scan.removed;
            qsizetype at = 0; // 路径 = "from renderer " 之后，否则 "material " / "renderer " 之后
            for (const QByteArray &marker : {QByteArray("from renderer "), QByteArray("material "), QByteArray("renderer ")})
                if (const qsizetype i = line.indexOf(marker); i >= 0) { at = i + marker.size(); break; }
            scan.lastPaths << QString::fromUtf8(line.mid(at)).trimmed();
            if (scan.lastPaths.size() > 3) scan.lastPaths.removeFirst();
        } else if ((line.contains("Demosaic") && line.contains("Loading [")) || line.contains("[SafeRendererDemosaic] Enabled")) {
            scan.loaded = true;
        } else if (line.contains("Demosaic") && line.contains("[Error")) {
            scan.error = true;
        } else if (line.contains("Could not find any replacement shaders")) {
            scan.inactive = true;
        } else if (line.contains("No potential mozaic types found")) {
            scan.notFound = true;
        }
    }
}

QString demosaicStatusText(const DemosaicScan &scan, bool deployed, int lang)
{
    const bool zh = lang == 1;
    if (!deployed) return zh ? QStringLiteral("未部署") : QStringLiteral("Not deployed");
    if (scan.removed > 0) return (zh ? QStringLiteral("已去除 %1 处") : QStringLiteral("Removed %1")).arg(scan.removed);
    if (scan.error) return zh ? QStringLiteral("加载异常") : QStringLiteral("Load error");
    if (scan.inactive) return zh ? QStringLiteral("部分模块未生效") : QStringLiteral("Some modules inactive");
    if (scan.loaded || scan.notFound) return zh ? QStringLiteral("已加载·暂未发现（按名称匹配）") : QStringLiteral("Loaded · nothing found yet (name match)");
    return zh ? QStringLiteral("已部署·未加载") : QStringLiteral("Deployed · not loaded");
}

QStringList demosaicLogLines(const QString &gameDir)
{
    // 条目头 "[级别:来源] …"；头里提到 demosaic / mozaic（Eikanya、UUD、加载行、桥的降级行）的条目连同续行（F8/F11 的多行输出）都留下
    // O(1) 有界尾部读取：仅读取最后 512 KB，避免 50MB+ 日志在 UI 主线程全量 readAll 导致卡顿
    static const QRegularExpression header(R"(^\[(Fatal|Error|Warning|Message|Info|Debug)\s*:)");
    constexpr qint64 kMaxTailBytes = 512 * 1024;
    QFile f(gameDir + "/BepInEx/LogOutput.log");
    QStringList lines;
    if (!f.open(QIODevice::ReadOnly)) return lines;
    const qint64 size = f.size();
    bool truncated = false;
    if (size > kMaxTailBytes) {
        f.seek(size - kMaxTailBytes);
        truncated = true;
    }
    QByteArray raw = f.readAll();
    if (truncated) {
        const qsizetype firstNewline = raw.indexOf('\n');
        if (firstNewline < 0) return lines;
        raw.remove(0, firstNewline + 1);
    }
    bool keep = false;
    for (QString line : QString::fromUtf8(raw).split('\n')) {
        if (line.endsWith('\r')) line.chop(1);
        if (header.match(line).hasMatch()) keep = line.contains("demosaic", Qt::CaseInsensitive) || line.contains("mozaic", Qt::CaseInsensitive);
        if (keep && !line.isEmpty()) lines << line;
    }
    return lines;
}

} // namespace deployment
