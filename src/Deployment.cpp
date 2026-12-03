#include "Deployment.h"
#include "DeploymentInternal.h"

#include "ConfigManager.h"
#include "ConsolePresentation.h"
#include "EngineDetector.h"
#include <QCoreApplication>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <mutex>

namespace deployment {

static int g_language = 1; // 错误文案语言，随启动页切换
void setLanguage(int language) { g_language = language; }

namespace detail {
QString text(const char *chinese, const char *english) { return consoleui::text(g_language, chinese, english); }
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
    };
    for (const auto &entry : kPinned) {
        if (url == QLatin1String(entry.url))
            return QString::fromLatin1(entry.sha256);
    }
    return {};
}

quint16 readPEMachineType(const QString &exePath)
{
    QFile f(exePath);
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    const QByteArray all = f.readAll();
    if (all.size() < 0x40)
        return 0;
    const quint32 eLfanew = quint32(quint8(all[0x3C])) | (quint32(quint8(all[0x3D])) << 8)
                          | (quint32(quint8(all[0x3E])) << 16) | (quint32(quint8(all[0x3F])) << 24);
    if (quint64(eLfanew) + 6 > quint64(all.size())) // 回绕安全：PE 签名(4)+Machine(2) 必须在文件内
        return 0;
    if (!(all[int(eLfanew)] == 'P' && all[int(eLfanew) + 1] == 'E' && all[int(eLfanew) + 2] == 0 && all[int(eLfanew) + 3] == 0))
        return 0;
    const quint16 machine = quint16(quint8(all[int(eLfanew) + 4])) | (quint16(quint8(all[int(eLfanew) + 5])) << 8);
    return (machine == 0x014C || machine == 0x8664) ? machine : quint16(0);
}

// vendor 目录：UNITYTOOLS_VENDOR_DIR > applicationDirPath 向上 6 级已有的 vendor > applicationDirPath/vendor（下载缓存落点）
QDir vendorDir()
{
    const QString env = QString::fromLocal8Bit(qgetenv("UNITYTOOLS_VENDOR_DIR"));
    if (!env.isEmpty() && QDir(env).exists()) return QDir(env);
    QDir dir(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 6; ++i) {
        if (QDir(dir.absoluteFilePath("vendor")).exists()) return QDir(dir.absoluteFilePath("vendor"));
        if (!dir.cdUp()) break;
    }
    return QDir(QCoreApplication::applicationDirPath() + "/vendor");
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
    }
    return false;
}

bool isPureAscii(const QString &s)
{
    for (const QChar c : s)
        if (c.unicode() > 127) return false;
    return true;
}

#ifdef Q_OS_WIN
static QByteArray readVersionResource(const QString &exePath)
{
    const QString native = QDir::toNativeSeparators(exePath);
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(reinterpret_cast<const wchar_t *>(native.utf16()), &handle);
    if (!size) return QByteArray();
    QByteArray data(int(size), 0);
    if (!GetFileVersionInfoW(reinterpret_cast<const wchar_t *>(native.utf16()), 0, size, data.data())) return QByteArray();
    return data;
}
#endif

QString versionString(const QString &exePath, const QString &field)
{
#ifdef Q_OS_WIN
    QByteArray data = readVersionResource(exePath);
    if (data.isEmpty()) return QString();
    struct LangCodePage { WORD lang; WORD codepage; } *tl = nullptr;
    UINT len = 0;
    const wchar_t *transPath = L"\\VarFileInfo\\Translation";
    if (!VerQueryValueW(data.data(), transPath, reinterpret_cast<LPVOID *>(&tl), &len) || !tl) return QString();
    const QString query = QString("\\StringFileInfo\\%1%2\\%3")
                              .arg(tl->lang, 4, 16, QChar('0'))
                              .arg(tl->codepage, 4, 16, QChar('0'))
                              .arg(field);
    wchar_t *value = nullptr;
    if (!VerQueryValueW(data.data(), reinterpret_cast<const wchar_t *>(query.utf16()), reinterpret_cast<LPVOID *>(&value), &len) || !value) return QString();
    return QString::fromWCharArray(value);
#else
    Q_UNUSED(exePath); Q_UNUSED(field);
    return QString();
#endif
}

UnityVersion detectUnityVersion(const QString &gameDir)
{
    if (gameDir.isEmpty()) return {};
    const QDir d(gameDir);
    const QString unityPlayer = d.absoluteFilePath(QStringLiteral("UnityPlayer.dll"));
    if (QFileInfo::exists(unityPlayer)) {
        const QString prodVer = versionString(unityPlayer, QStringLiteral("ProductVersion"));
        static const QRegularExpression reDll(QStringLiteral("^(\\d+)\\.(\\d+)\\.(\\d+)"));
        const QRegularExpressionMatch m = reDll.match(prodVer);
        if (m.hasMatch()) {
            const UnityVersion v{m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt(), prodVer};
            if (v.valid()) return v;
        }
#ifdef Q_OS_WIN
        QByteArray verData = readVersionResource(unityPlayer);
        VS_FIXEDFILEINFO *ffi = nullptr;
        UINT ffiLen = 0;
        if (!verData.isEmpty()
            && VerQueryValueW(verData.data(), L"\\", reinterpret_cast<LPVOID *>(&ffi), &ffiLen)
            && ffi && ffiLen >= sizeof(VS_FIXEDFILEINFO)) {
            const int maj = int(HIWORD(ffi->dwProductVersionMS));
            const int min = int(LOWORD(ffi->dwProductVersionMS));
            const int pat = int(HIWORD(ffi->dwProductVersionLS));
            if (maj > 0) {
                return {maj, min, pat,
                        QStringLiteral("%1.%2.%3.%4").arg(maj).arg(min).arg(pat).arg(LOWORD(ffi->dwProductVersionLS))};
            }
        }
#endif
    }

    static const QRegularExpression reData(QStringLiteral("\\b(\\d{4})\\.(\\d+)\\.(\\d+)[abfp]\\d+\\b"));
    for (const QFileInfo &di : d.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        for (const char *rel : {"globalgamemanagers", "data.unity3d"}) {
            QFile f(di.absoluteFilePath() + QLatin1Char('/') + QLatin1String(rel));
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QString head = QString::fromLatin1(f.read(4096));
            const QRegularExpressionMatch m = reData.match(head);
            if (m.hasMatch())
                return {m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt(), m.captured(0)};
        }
    }
    return {};
}

int detectIl2CppMetadataVersion(const QString &gameDir)
{
    if (gameDir.isEmpty()) return 0;
    return engine::detect(gameDir).il2cppMetadataVersion;
}

bool isMonoCorlibStripped(const QString &gameDir)
{
    if (gameDir.isEmpty()) return false;
    const QByteArray needle("\0GetPEKind\0", 11);
    const QDir d(gameDir);
    for (const QFileInfo &di : d.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        QFile f(di.absoluteFilePath() + QStringLiteral("/Managed/mscorlib.dll"));
        if (!f.exists()) continue;
        if (!f.open(QIODevice::ReadOnly)) return false;
        QByteArray buf;
        char chunk[65536];
        qint64 n = 0;
        while ((n = f.read(chunk, sizeof(chunk))) > 0) {
            buf.append(chunk, int(n));
            if (buf.contains(needle)) return false;
            if (buf.size() > needle.size() - 1)
                buf.remove(0, buf.size() - (needle.size() - 1));
        }
        return true;
    }
    return false;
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
        if (QProcess::execute("cmd", QStringList() << "/c" << "mklink" << "/J"
                              << QDir::toNativeSeparators(linkPath)
                              << QDir::toNativeSeparators(gameDir)) != 0) {
            if (err) *err = detail::text("创建 ASCII 联接目录失败（mklink /J）", "Could not create the ASCII junction (mklink /J)");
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
    const QDir d(gameDir);
    for (const QFileInfo &di : d.entryInfoList(QStringList() << "*_Data", QDir::Dirs)) {
        const QString exe = d.absoluteFilePath(di.fileName().chopped(5) + ".exe");
        if (QFile::exists(exe)) return exe;
    }
    for (const QFileInfo &fi : d.entryInfoList(QStringList() << "*.exe", QDir::Files)) {
        const QString n = fi.fileName();
        if (n.contains("Crash", Qt::CaseInsensitive) || n.startsWith("unins", Qt::CaseInsensitive)
            || n.contains("UnityPlayer", Qt::CaseInsensitive))
            continue;
        return fi.absoluteFilePath();
    }
    return QString();
}

QString findToolFile(const QString &relPath)
{
    QDir dir(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 5; ++i) {
        const QString cand = dir.absoluteFilePath(relPath);
        if (QFile::exists(cand)) return cand;
        if (!dir.cdUp()) break;
    }
    return QString();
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

InjectionFailure inspectInjectionFailure(const QString &gameDir, const QDateTime &sinceUtc)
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
    for (const QString &name : { QStringLiteral("LogOutput.log"), QStringLiteral("LogOutput.txt") }) {
        const QString path = gameDir + QStringLiteral("/BepInEx/") + name;
        const QFileInfo fi(path);
        if (!isFreshLog(fi, sinceUtc)) continue;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QString content = QString::fromUtf8(f.readAll());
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
    return {};
}

void applyProxyEnvironment(QProcessEnvironment &env, const AppConfig &cfg)
{
    if (cfg.proxy_mode != QStringLiteral("custom")) return;
    const QString address = cfg.proxy_address.trimmed();
    if (address.isEmpty() || address.contains(QRegularExpression(QStringLiteral("\\s")))) return;
    const QUrl url(address.contains(QStringLiteral("://")) ? address : (QStringLiteral("http://") + address));
    if (!url.isValid() || url.host().isEmpty() || url.port() <= 0 || url.port() > 65535) return;

    const QString scheme = (cfg.proxy_type.compare(QStringLiteral("socks5"), Qt::CaseInsensitive) == 0)
                               ? QStringLiteral("socks5")
                               : QStringLiteral("http");
    QString host = url.host();
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    const QString proxyUrl = QStringLiteral("%1://%2:%3").arg(scheme, host).arg(url.port());
    const QString noProxy = QStringLiteral("127.0.0.1,localhost");
    env.insert(QStringLiteral("HTTP_PROXY"), proxyUrl);
    env.insert(QStringLiteral("HTTPS_PROXY"), proxyUrl);
    env.insert(QStringLiteral("http_proxy"), proxyUrl);
    env.insert(QStringLiteral("https_proxy"), proxyUrl);
    env.insert(QStringLiteral("NO_PROXY"), noProxy);
    env.insert(QStringLiteral("no_proxy"), noProxy);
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
