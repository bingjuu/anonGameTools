#include "Deployment.h"

#include "ConfigManager.h"
#include "ConsolePresentation.h"
#include "EngineDetector.h"
#include "LogManager.h"
#include <QCoreApplication>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QFile>
#include <QSaveFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTimer>
#include <QEventLoop>
#include <QRegularExpression>
#include <memory>

namespace deployment {

static int g_language = 1; // 错误文案语言，随启动页切换
void setLanguage(int language) { g_language = language; }
static QString text(const char *chinese, const char *english) { return consoleui::text(g_language, chinese, english); }

// —— 版本锚定的官方下载直链（仅直连官方发布地址，不走任何镜像；vendor 缺失时的网络回退）——
static const char *URL_BEPINEX[] = {
    "https://github.com/BepInEx/BepInEx/releases/download/v5.4.23.6/BepInEx_win_x64_5.4.23.6.zip",
    "https://github.com/BepInEx/BepInEx/releases/download/v5.4.23.6/BepInEx_win_x86_5.4.23.6.zip"};
static const char *URL_XUAT =
    "https://github.com/bbepis/XUnity.AutoTranslator/releases/download/v5.6.2/XUnity.AutoTranslator-BepInEx-5.6.2.zip";
static const char *URL_RR =
    "https://github.com/bbepis/XUnity.AutoTranslator/releases/download/v5.6.2/XUnity.ResourceRedirector-BepInEx-2.1.0.zip";
static const char *URL_UUD =
    "https://github.com/ManlyMarco/UniversalUnityDemosaics/releases/download/v1.7/UniversalUnityDemosaics_BepInEx5_v1.7.zip";
static const char *URL_BEPINEX_IL2CPP[] = {
    "https://builds.bepinex.dev/projects/bepinex_be/788/BepInEx-Unity.IL2CPP-win-x64-6.0.0-be.788+5b766a3.zip",
    "https://builds.bepinex.dev/projects/bepinex_be/788/BepInEx-Unity.IL2CPP-win-x86-6.0.0-be.788+5b766a3.zip"};
static const char *URL_XUAT_IL2CPP =
    "https://github.com/bbepis/XUnity.AutoTranslator/releases/download/v5.6.2/XUnity.AutoTranslator-BepInEx-IL2CPP-5.6.2.zip";
static const char *URL_RR_IL2CPP =
    "https://github.com/bbepis/XUnity.AutoTranslator/releases/download/v5.6.2/XUnity.ResourceRedirector-BepInEx-IL2CPP-2.1.0.zip";
// TEMPORARY_UPSTREAM_WORKAROUND: UUD v1.7 DumbRendererDemosaic reads renderer.material (cloning/detaching
// materials in Naninovel/Spine/Live2D); replaced by SafeRendererDemosaic (sharedMaterials-only in UnityToolsBridge).
// Eikanya/UnityDemosaic（README 声明 MIT）：仅 IL2CPP 构建，官方发布为裸 DLL（非 zip）；
// Demosaic.IL2CPP.dll 不随发布包提供：vendor/ 里有就用，没有时从下面的官方地址下载并缓存。
// v1.6.0 的程序集版本仍是 1.7.9（v1.5.3 也是），只能按 sha256 认
static const char *URL_EIKANYA_IL2CPP =
    "https://github.com/Eikanya/UnityDemosaic/releases/download/v1.6.0/Demosaic.IL2CPP.dll";
static const char *URL_RUE_IL2CPP =
    "https://github.com/ManlyMarco/RuntimeUnityEditor/releases/download/v6.3.2/RuntimeUnityEditor.Bepin6.IL2CPP_v6.3.2.zip";
static const char *URL_RUE =
    "https://github.com/ManlyMarco/RuntimeUnityEditor/releases/download/v6.3.2/RuntimeUnityEditor.Bepin5_v6.3.2.zip";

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
        if (err) *err = text("无法创建联接目录 %1", "Could not create the junction folder %1").arg(linkRoot);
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
            if (err) *err = text("创建 ASCII 联接目录失败（mklink /J）", "Could not create the ASCII junction (mklink /J)");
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

// 固定用 System32 的 bsdtar（支持 zip）；裸 "tar" 会因 PATH 命中 GNU tar 而无法解 zip；out 收标准输出（列条目用）
static bool runTar(const QStringList &args, QString *out, QString *err)
{
    const QString tarExe = QFile::exists("C:/Windows/System32/tar.exe")
                               ? "C:/Windows/System32/tar.exe" : "tar";
    QProcess process;
    process.start(tarExe, args);
    if (!process.waitForStarted(10000)) {
        if (err) *err = text("无法启动 tar（Windows 10 自带），请检查系统环境", "Could not start tar (built into Windows 10); check the system setup");
        return false;
    }
    if (!process.waitForFinished(120000)) {
        process.kill();
        process.waitForFinished(5000);
        if (err) *err = text("解压超时（120s）", "Unpacking timed out (120 s)");
        return false;
    }
    if (process.exitCode() != 0) {
        if (err) *err = text("解压失败: %1", "Unpacking failed: %1").arg(QString::fromLocal8Bit(process.readAllStandardError().left(200)));
        return false;
    }
    if (out) *out = QString::fromLocal8Bit(process.readAllStandardOutput());
    return true;
}

bool extractZip(const QString &zipPath, const QString &destDir, QString *err)
{
    QDir().mkpath(destDir);
    return runTar({"-xf", QDir::toNativeSeparators(zipPath), "-C", QDir::toNativeSeparators(destDir)}, nullptr, err);
}

// 解压进游戏目录：先按 zip 条目登记备份（会被覆盖的原文件存档，新建的记为本工具安装），再解压
static bool extractIntoGame(const QString &zipPath, const QString &gameDir, QString *err)
{
    QString listing;
    if (!runTar({"-tf", QDir::toNativeSeparators(zipPath)}, &listing, err)) return false;
    QStringList paths;
    for (const QString &entry : listing.split('\n', Qt::SkipEmptyParts))
        if (const QString name = entry.trimmed(); !name.isEmpty()) paths << gameDir + "/" + name;
    return backupPaths(gameDir, paths, err) && extractZip(zipPath, gameDir, err);
}

bool downloadFileSync(const QString &url, const QString &dest, QString *err)
{
    QNetworkAccessManager nam;
    QNetworkReply *reply = nam.get(QNetworkRequest(QUrl(url)));
    QEventLoop loop; // 防下载期间用户输入重入见 exec 处（审查 F1）
    bool timedOut = false;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(180000, &loop, [&]{ timedOut = true; reply->abort(); });
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (timedOut || reply->error() != QNetworkReply::NoError) {
        if (err) *err = timedOut ? text("下载超时（180s）", "Download timed out (180 s)") : reply->errorString();
        reply->deleteLater();
        return false;
    }
    QSaveFile f(dest); // 原子写：落进 vendor 缓存的文件不会是半截
    if (!f.open(QIODevice::WriteOnly)) {
        if (err) *err = f.errorString();
        reply->deleteLater();
        return false;
    }
    f.write(reply->readAll());
    const bool committed = f.commit();
    if (!committed && err) *err = f.errorString();
    reply->deleteLater();
    return committed;
}

static bool downloadToBytes(const QString &url, QByteArray *out, int *httpStatus, QString *err, int timeoutMs = 60000)
{
    if (httpStatus) *httpStatus = 0;
    if (out) out->clear();
    QNetworkAccessManager nam;
    QNetworkRequest req((QUrl(url)));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    std::unique_ptr<QNetworkReply> reply(nam.get(req)); // 请求作用域 RAII：reply 先于 nam 析构
    QEventLoop loop;
    bool timedOut = false;
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(timeoutMs, &loop, [&] {
        timedOut = true;
        reply->abort();
    });
    if (!reply->isFinished())
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    const QVariant statusAttr = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const int status = statusAttr.isValid() ? statusAttr.toInt() : 0;
    if (httpStatus) *httpStatus = status;
    if (timedOut || reply->error() != QNetworkReply::NoError || status >= 400) {
        if (err) {
            *err = timedOut ? text("下载超时（%1s）", "Download timed out (%1 s)").arg(timeoutMs / 1000)
                            : reply->errorString();
        }
        return false;
    }
    if (out) *out = reply->readAll();
    return true;
}

static bool isValidDllZip(const QByteArray &data)
{
    if (data.size() < 30) return false;
    if (data[0] != 'P' || data[1] != 'K' || data[2] != '\x03' || data[3] != '\x04') return false;
    QTemporaryFile tmp(QDir::tempPath() + QStringLiteral("/unitytools-zip-XXXXXX.zip"));
    if (!tmp.open()) return false;
    if (tmp.write(data) != data.size() || !tmp.flush()) return false;
    const QString tempPath = tmp.fileName();
    tmp.close(); // 释放文件句柄后再交由 tar.exe 读取
    QString listing;
    if (!runTar({QStringLiteral("-tf"), QDir::toNativeSeparators(tempPath)}, &listing, nullptr)) return false;
    for (const QString &line : listing.split('\n', Qt::SkipEmptyParts)) {
        if (line.trimmed().endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive))
            return true;
    }
    return false;
}

// 本地 vendor 优先 → 官方直链下载，下载件按原文件名缓存进 vendor（下次启动直接命中），返回最终可用的文件路径
static bool obtainZip(const QString &vendorPrefix, const QString &directUrl,
                      QString *zipOut, QString *err, const QString &suffix = ".zip")
{
    QString zip = findVendorZip(vendorPrefix, suffix);
    if (!zip.isEmpty()) { *zipOut = zip; return true; }
    const QDir vendor = vendorDir();
    QDir().mkpath(vendor.absolutePath());
    const QString dest = vendor.filePath(QUrl(directUrl).fileName());
    if (!downloadFileSync(directUrl, dest, err)) {
        if (err) *err = text("本地 vendor 未找到 %1，且官方地址下载失败（可配置代理后重试）: %2",
                              "%1 is not in the local vendor folder and the official download failed (set up a proxy and retry): %2").arg(vendorPrefix, *err);
        return false;
    }
    *zipOut = dest;
    return true;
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

static QStringList splitIniLines(const QString &raw, QString *eol);
static int findIniKeyLine(const QStringList &lines, const QString &section, const QString &key,
                          int *secLineOut = nullptr, int *lastSectionLineOut = nullptr);
static void listTree(const QString &dir, QStringList *out);
static bool insideGame(const QString &rel);

// 识别是否为 UnityDoorstop 代理 DLL（先查 Win32 VERSIONINFO，再按有界分块流式扫描 ASCII / UTF-16LE "doorstop"）
static bool isDoorstopDll(const QString &path)
{
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) return false;
    for (const char *field : {"ProductName", "FileDescription", "InternalName", "OriginalFilename"}) {
        if (versionString(path, QLatin1String(field)).contains(QStringLiteral("doorstop"), Qt::CaseInsensitive))
            return true;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    constexpr char kNeedle[] = "doorstop";
    constexpr int kLen = 8;
    auto hasDoorstopInBuf = [&](const QByteArray &buf) -> bool {
        const char *p = buf.constData();
        const qsizetype n = buf.size();
        for (qsizetype i = 0; i + kLen <= n; ++i) {
            bool asciiHit = true;
            for (int j = 0; j < kLen; ++j) {
                const unsigned char c = static_cast<unsigned char>(p[i + j]);
                const char lc = (c >= 'A' && c <= 'Z') ? char(c + 32) : char(c);
                if (lc != kNeedle[j]) { asciiHit = false; break; }
            }
            if (asciiHit) return true;
            if (i + kLen * 2 <= n) {
                bool utf16Hit = true;
                for (int j = 0; j < kLen; ++j) {
                    const unsigned char lo = static_cast<unsigned char>(p[i + j * 2]);
                    const unsigned char hi = static_cast<unsigned char>(p[i + j * 2 + 1]);
                    const char lc = (lo >= 'A' && lo <= 'Z') ? char(lo + 32) : char(lo);
                    if (hi != 0 || lc != kNeedle[j]) { utf16Hit = false; break; }
                }
                if (utf16Hit) return true;
            }
        }
        return false;
    };
    QByteArray buf;
    char chunk[65536];
    qint64 readBytes = 0;
    while ((readBytes = f.read(chunk, sizeof(chunk))) > 0) {
        buf.append(chunk, int(readBytes));
        if (hasDoorstopInBuf(buf)) return true;
        if (buf.size() > kLen * 2)
            buf.remove(0, buf.size() - kLen * 2);
    }
    return false;
}

static bool isDoorstopEnabled(const QString &gameDir)
{
    QFile f(gameDir + QStringLiteral("/doorstop_config.ini"));
    if (!f.open(QIODevice::ReadOnly)) return false;
    QString eol;
    const QStringList lines = splitIniLines(QString::fromUtf8(f.readAll()), &eol);
    const int keyLine = findIniKeyLine(lines, QStringLiteral("General"), QStringLiteral("enabled"));
    if (keyLine < 0) return false;
    const QString val = lines[keyLine].trimmed().section(QLatin1Char('='), 1)
                            .section(QLatin1Char('#'), 0, 0).section(QLatin1Char(';'), 0, 0).trimmed();
    return val.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
}

static bool hasDoorstopProxy(const QString &gameDir)
{
    return isDoorstopDll(gameDir + QStringLiteral("/winhttp.dll"))
        || isDoorstopDll(gameDir + QStringLiteral("/version.dll"));
}

static bool repairDoorstopEnabledOnly(const QString &gameDir, QString *err)
{
    if (!hasDoorstopProxy(gameDir)) return false;
    const QString iniPath = gameDir + QStringLiteral("/doorstop_config.ini");
    QFile f(iniPath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return false;
    QString eol;
    const QStringList lines = splitIniLines(QString::fromUtf8(f.readAll()), &eol);
    f.close();
    const int targetLine = findIniKeyLine(lines, QStringLiteral("General"), QStringLiteral("target_assembly"));
    if (targetLine < 0) return false;
    const QString targetVal = lines[targetLine].trimmed().section(QLatin1Char('='), 1)
                                  .section(QLatin1Char('#'), 0, 0).section(QLatin1Char(';'), 0, 0).trimmed();
    if (targetVal.isEmpty())
        return false;
    return setDoorstopIniValue(gameDir, QStringLiteral("General"), QStringLiteral("enabled"), QStringLiteral("true"), err);
}

// 解压 BepInEx zip：若游戏目录已有非 Doorstop 的 winhttp.dll，不覆盖它，改将 Doorstop 释放为 version.dll
static bool extractBepInExIntoGame(const QString &zipPath, const QString &gameDir, QString *err)
{
    const QString existingWinhttp = gameDir + QStringLiteral("/winhttp.dll");
    if (!QFileInfo::exists(existingWinhttp) || isDoorstopDll(existingWinhttp))
        return extractIntoGame(zipPath, gameDir, err);

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        if (err) *err = text("无法创建临时解压目录", "Could not create temporary extraction folder");
        return false;
    }
    if (!extractZip(zipPath, tmp.path(), err)) return false;

    const QString tmpWinhttp = tmp.filePath(QStringLiteral("winhttp.dll"));
    const QString tmpVersion = tmp.filePath(QStringLiteral("version.dll"));
    if (QFile::exists(tmpWinhttp)) {
        QFile::remove(tmpVersion);
        if (!QFile::rename(tmpWinhttp, tmpVersion)) {
            if (err) *err = text("无法将 Doorstop 代理改名为 version.dll", "Could not rename Doorstop proxy to version.dll");
            return false;
        }
    }

    QStringList extracted;
    listTree(tmp.path(), &extracted);
    const QDir srcRoot(tmp.path());
    QStringList backupList;
    for (const QString &srcPath : extracted) {
        const QString rel = srcRoot.relativeFilePath(srcPath);
        if (!insideGame(rel)) continue;
        const bool isDir = QFileInfo(srcPath).isDir();
        backupList << (gameDir + QLatin1Char('/') + rel + (isDir ? QStringLiteral("/") : QString()));
    }
    if (!backupPaths(gameDir, backupList, err)) return false;

    for (const QString &srcPath : extracted) {
        const QString rel = srcRoot.relativeFilePath(srcPath);
        if (!insideGame(rel)) continue;
        const QFileInfo sfi(srcPath);
        const QString dstPath = gameDir + QLatin1Char('/') + rel;
        if (sfi.isDir()) {
            if (!QDir().mkpath(dstPath)) {
                if (err) *err = text("无法创建目录 %1", "Could not create folder %1").arg(QDir::toNativeSeparators(dstPath));
                return false;
            }
            continue;
        }
        QDir().mkpath(QFileInfo(dstPath).absolutePath());
        QFile in(srcPath);
        if (!in.open(QIODevice::ReadOnly)) {
            if (err) *err = in.errorString();
            return false;
        }
        QSaveFile out(dstPath);
        const QByteArray payload = in.readAll();
        if (!out.open(QIODevice::WriteOnly) || out.write(payload) != payload.size() || !out.commit()) {
            if (err) *err = out.errorString();
            return false;
        }
    }
    return true;
}

// —— 部署状态检测（判定条件与各 ensure* 的幂等短路完全一致）——

bool isBepInExDeployed(const QString &gameDir)
{
    const bool hasCore = QFile::exists(gameDir + "/BepInEx/core/BepInEx.dll")               // 5.x Mono
                      || QFile::exists(gameDir + "/BepInEx/core/BepInEx.Core.dll")          // 6.x Mono
                      || QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll"); // 6.x IL2CPP
    return hasCore && isDoorstopEnabled(gameDir) && hasDoorstopProxy(gameDir);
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

// NTFS 目录联接 / 符号链接：遍历与删除都只当叶子，不进入（目标可能在游戏目录外）
static bool isLink(const QFileInfo &fi) { return fi.isSymLink() || fi.isJunction(); }

// 递归列出 dir 下全部条目（含隐藏/系统文件）；链接只列自身
static void listTree(const QString &dir, QStringList *out)
{
    for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        *out << fi.absoluteFilePath();
        if (fi.isDir() && !isLink(fi)) listTree(fi.absoluteFilePath(), out);
    }
}

// 删除文件或整棵目录：链接只删链接本身，只读属性先去掉
static bool removeTree(const QString &path)
{
    const QFileInfo fi(path);
    if (!fi.exists() && !isLink(fi)) return true;
    if (fi.isDir() && !isLink(fi)) {
        bool ok = true;
        for (const QFileInfo &child : QDir(path).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System))
            ok = removeTree(child.absoluteFilePath()) && ok;
        return ok && QDir().rmdir(path);
    }
    if (fi.isDir()) return QDir().rmdir(path); // 目录联接 / 目录符号链接
    QFile::setPermissions(path, fi.permissions() | QFileDevice::WriteOwner);
    return QFile::remove(path);
}

// 相对游戏目录的路径（清单键、zip 条目）：绝对路径或用 .. 走出游戏目录的一律不认
static bool insideGame(const QString &rel)
{
    const QString clean = QDir::cleanPath(rel);
    return !rel.isEmpty() && !QDir::isAbsolutePath(rel) && clean != ".." && !clean.startsWith("../");
}

// 备份清单（store/manifest.json）：不存在 = 空对象（found = false）。存在但读不出 / 解析不成对象（损坏、截断、被独占）
// = 错误，返回 false：调用方不得在它上面写新清单、不得回收 blob，原样保留等用户处理
static bool readManifest(const QString &store, QJsonObject *manifest, QString *err, bool *found = nullptr)
{
    QFile file(store + "/manifest.json");
    *manifest = {};
    if (found) *found = file.exists();
    if (!file.exists()) return true;
    const QJsonDocument doc = file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()) : QJsonDocument();
    if (doc.isObject() && (!doc.object().contains("points") || doc.object()["points"].isArray())) {
        *manifest = doc.object();
        return true;
    }
    const QString message = text("备份清单损坏或读不出：%1（备份已原样保留，本次没有改动游戏）",
                                 "The backup list is damaged or unreadable: %1 (the backup was left as is; the game was not changed)")
                                .arg(QDir::toNativeSeparators(file.fileName()));
    static QSet<QString> logged; // 部署状态反复刷新也读清单：同一路径同一错误只记一行
    if (!logged.contains(message)) {
        logged.insert(message);
        LogManager::instance().addLog("❌ " + message);
    }
    if (err) *err = message;
    return false;
}

// 还原点（旧→新）；round7 早期的单清单（顶层 installed/originals）读作一个「注入」点，时间取清单的修改时间
static QJsonArray pointsOf(const QJsonObject &manifest, const QString &store)
{
    if (manifest.contains("points") || manifest.isEmpty()) return manifest["points"].toArray();
    return {QJsonObject{{"time", QFileInfo(store + "/manifest.json").lastModified().toString(Qt::ISODate)},
                        {"label", QJsonArray{QStringLiteral("注入"), "Injection"}},
                        {"installed", manifest["installed"]}, {"originals", manifest["originals"]}}};
}

// 原子写回清单；一个点都不剩 = 删除该游戏的整个备份（先删清单：删不掉就整个不动，blob 仍被清单引用）。
// 失败时调用方不得回收 blob（磁盘上的清单仍引用它们）
static bool writePoints(const QString &store, QJsonObject manifest, const QJsonArray &points, QString *err)
{
    if (points.isEmpty()) {
        if (!removeTree(store + "/manifest.json")) {
            if (err) *err = text("备份失败：%1", "Backup failed: %1").arg(QDir::toNativeSeparators(store + "/manifest.json"));
            return false;
        }
        removeTree(store); // 清单已删：剩下的 blob 不再被引用，删不净也不影响正确性
        return true;
    }
    manifest.remove("installed");
    manifest.remove("originals");
    manifest["points"] = points;
    QDir().mkpath(store);
    QSaveFile out(store + "/manifest.json");
    if (out.open(QIODevice::WriteOnly) && out.write(QJsonDocument(manifest).toJson()) >= 0 && out.commit()) return true;
    if (err) *err = text("备份失败：%1", "Backup failed: %1").arg(out.errorString());
    return false;
}

// 删掉没有任何还原点引用的 blob
static void collectBlobs(const QString &store, const QJsonArray &points)
{
    QSet<QString> used;
    for (const QJsonValue &point : points)
        for (const QJsonValue &blob : point["originals"].toObject()) used.insert(blob.toString());
    for (const QString &name : QDir(store + "/blobs").entryList(QDir::Files))
        if (!used.contains(name)) removeTree(store + "/blobs/" + name);
    QDir().rmdir(store + "/blobs"); // 空了就不留空目录
}

// 文件内容的 sha256（十六进制）；读不了为空
static QString fileSha256(const QString &path)
{
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return file.open(QIODevice::ReadOnly) && hash.addData(&file) ? QString::fromLatin1(hash.result().toHex()) : QString();
}

// .NET 程序集的 ProductVersion（InformationalVersion），去掉 '+' 之后的提交哈希
static QString productVersion(const QString &path)
{
    return versionString(path, "ProductVersion").section('+', 0, 0);
}

Install bepinexInstall(const QString &gameDir, QString *version)
{
    const QString core = gameDir + "/BepInEx/core/";
    const QStringList found = QDir(core).entryList({"BepInEx*.dll"}, QDir::Files);
    if (found.isEmpty()) return Install::Absent;
    const bool il2cpp = isIl2CppGame(gameDir);
    const QString main = il2cpp ? "BepInEx.Unity.IL2CPP.dll" : "BepInEx.dll";
    const bool hasMain = found.contains(main, Qt::CaseInsensitive);
    const QString v = productVersion(core + (hasMain ? main : found.contains("BepInEx.Core.dll", Qt::CaseInsensitive) ? "BepInEx.Core.dll" : found.first()));
    if (version) *version = v;
    // TEMPORARY_UPSTREAM_PATCH: remove when BepInEx BE merges BepInEx#1434 + Il2CppInterop#292/#297
    const bool il2cppCompatPatched = il2cpp && hasMain
        && QFile::exists(core + QStringLiteral(".v108_compat_patch"))
        && v.startsWith(QStringLiteral("6."));
    return hasMain && (il2cpp ? (v.endsWith("-be.788") || il2cppCompatPatched) : v.startsWith("5.4.")) ? Install::Compatible : Install::Incompatible;
}

Install xuatInstall(const QString &gameDir, QString *version)
{
    if (!hasPluginDll(gameDir, "XUnity.AutoTranslator")) return Install::Absent; // 只认 XUAT 的 DLL（本工具编译的词典目录不算）
    const QString dir = gameDir + "/BepInEx/plugins/XUnity.AutoTranslator/";
    const QString v = productVersion(dir + "XUnity.AutoTranslator.Plugin.Core.dll");
    if (version) *version = v;
    const QString plugin = isIl2CppGame(gameDir) ? "XUnity.AutoTranslator.Plugin.BepInEx-IL2CPP.dll" : "XUnity.AutoTranslator.Plugin.BepInEx.dll";
    return v == "5.6.2" && QFile::exists(dir + plugin) ? Install::Compatible : Install::Incompatible;
}

bool cleanIncompatible(const QString &gameDir, bool bepinex, QString *err)
{
    const QDir game(gameDir);
    QStringList targets;
    if (bepinex) {
        for (const char *name : {"BepInEx", "doorstop_config.ini", ".doorstop_version", "changelog.txt"})
            targets << game.filePath(name);
        for (const char *proxy : {"winhttp.dll", "version.dll"}) {
            const QString p = game.filePath(proxy);
            if (isDoorstopDll(p)) targets << p;
        }
        if (isIl2CppGame(gameDir)) targets << game.filePath("dotnet") << game.filePath("mono"); // BepInEx 6 自带的运行时（新 dotnet / 旧 mono）
    } else { // XUAT（含 ResourceRedirector、XUnity.Common）：core/plugins 顶层的 XUnity.* 与 plugins 里任意层的 XUnity.* 文件，加它的 ini
        for (const char *dir : {"BepInEx/core", "BepInEx/plugins"})
            for (const QFileInfo &fi : QDir(game.filePath(dir)).entryInfoList({"XUnity.*", "README (AutoTranslator).md"}, QDir::AllEntries | QDir::NoDotAndDotDot))
                targets << fi.absoluteFilePath();
        QStringList nested;
        listTree(game.filePath("BepInEx/plugins"), &nested);
        for (const QString &path : nested)
            if (const QFileInfo fi(path); fi.isFile() && !isLink(fi) && fi.fileName().startsWith("XUnity.")) targets << path;
        targets << game.filePath("BepInEx/config/AutoTranslatorConfig.ini");
    }
    // 运行时可再生的内容不备份（删掉后 BepInEx 下次启动自己重建）：IL2CPP interop / 旧版 unhollowed、
    // 下载的 Unity 基础库 unity-libs、程序集缓存 cache、日志 LogOutput.*
    static const QRegularExpression regenerable(R"(^BepInEx/(interop|unhollowed|unity-libs|cache)(/|$)|^BepInEx/LogOutput[^/]*$)",
                                                QRegularExpression::CaseInsensitiveOption);
    QStringList paths;
    for (const QString &target : targets) {
        const QFileInfo fi(target);
        if (!fi.exists() && !isLink(fi)) continue;
        paths << target;
        if (!fi.isDir() || isLink(fi)) continue;
        QStringList tree;
        listTree(target, &tree);
        for (const QString &path : tree)
            if (!regenerable.match(game.relativeFilePath(path)).hasMatch()) paths << path;
    }
    if (!backupPaths(gameDir, paths, err)) return false;
    for (const QString &target : targets) {
        if (removeTree(target)) continue;
        if (err) *err = text("无法删除 %1（游戏是否仍在运行？）", "Could not delete %1 (is the game still running?)").arg(QDir::toNativeSeparators(target));
        return false;
    }
    return true;
}

// manifest.json：installed = 本工具新建的文件/目录（目录键以 / 结尾，还原时整个删掉，连同其中的运行时生成物）；
// originals = 首次改写/删除前就存在的文件 → blobs/<sha256>（同内容只存一份）、目录 → ""
QString backupDir(const QString &gameDir)
{
    const QString root = qEnvironmentVariable("UNITYTOOLS_BACKUP_DIR", QCoreApplication::applicationDirPath() + "/backups");
    const QString normalized = QDir::cleanPath(QFileInfo(gameDir).absoluteFilePath()).toLower();
    const QString exe = QFileInfo(findGameExe(gameDir)).completeBaseName();
    return root + "/" + (exe.isEmpty() ? QFileInfo(normalized).fileName() : exe) + "-"
         + QString::fromLatin1(QCryptographicHash::hash(normalized.toUtf8(), QCryptographicHash::Sha256).toHex().left(12));
}

bool backupPaths(const QString &gameDir, const QStringList &paths, QString *err)
{
    if (paths.isEmpty()) return true;
    const QString store = backupDir(gameDir);
    QJsonObject manifest;
    if (!readManifest(store, &manifest, err)) return false; // 清单损坏：不覆盖它，也不改写游戏文件（调用方据此停下）
    QJsonArray points = pointsOf(manifest, store);
    if (points.isEmpty() || points.last()["label"].isArray()) // 上一个事件已结束：本事件开一个新还原点（本地时间）
        points.append(QJsonObject{{"time", QDateTime::currentDateTime().toString(Qt::ISODate)}});
    QJsonObject point = points.last().toObject();
    QJsonObject installed = point["installed"].toObject(), originals = point["originals"].toObject();
    const qsizetype before = installed.size() + originals.size();
    const QDir game(gameDir);
    for (const QString &path : paths) {
        const QFileInfo fi(path);
        const QString rel = game.relativeFilePath(path);
        if (!insideGame(rel) || isLink(fi)) { // 出游戏目录的路径不登记；链接不复制目标内容（删除时只删链接本身）
            LogManager::instance().addLog(text("备份跳过：%1", "Backup skipped: %1").arg(QDir::toNativeSeparators(path)));
            continue;
        }
        const QString key = rel + (fi.isDir() || path.endsWith('/') ? "/" : "");
        if (!fi.isDir()) removeTree(path + ".unitytools-restore"); // 还原中途崩溃留下的临时副本
        if (installed.contains(key) || originals.contains(key)) continue;
        if (fi.isDir()) { originals.insert(key, QString()); continue; }
        if (!fi.exists()) { // 新建：连同尚不存在的上级目录记为本工具安装
            installed.insert(key, true);
            for (QString up = QFileInfo(rel).path(); up != "." && !game.exists(up); up = QFileInfo(up).path())
                installed.insert(up + "/", true);
            continue;
        }
        // blob 先写 .partial 再改名：崩溃不会在最终名下留半截文件；已有同名 blob 内容对得上才复用（更早崩溃留下的半截不算）
        const QString sha = fileSha256(path);
        const QString blob = store + "/blobs/" + sha, partial = blob + ".partial";
        const bool stored = !sha.isEmpty() && fileSha256(blob) == sha;
        if (sha.isEmpty() || (!stored && !(QDir().mkpath(store + "/blobs") && removeTree(partial) && QFile::copy(path, partial)
                                           && removeTree(blob) && QFile::rename(partial, blob)))) {
            if (err) *err = text("备份失败：%1", "Backup failed: %1").arg(QDir::toNativeSeparators(path));
            return false;
        }
        originals.insert(key, sha);
    }
    if (installed.size() + originals.size() == before) return true; // 本事件都已登记：不动备份
    if (!manifest.contains("earlier")) { // 首次登记时游戏里已有本工具（更早版本）装的文件：还原只能撤销本版本记录的改动
        bool earlier = false;
        for (const char *marker : {"BepInEx/plugins/UnityToolsBridge.dll", "BepInEx/plugins/XUnity.AutoTranslator/Translators/UnityToolsTranslate.dll",
                                   "fonts/MapleMono-NF-CN-Regular.ttf"})
            earlier = earlier || (game.exists(marker) && !installed.contains(marker));
        manifest["earlier"] = earlier;
    }
    manifest["gameDir"] = QDir::toNativeSeparators(gameDir);
    point["installed"] = installed;
    point["originals"] = originals;
    points.replace(points.size() - 1, point);
    return writePoints(store, manifest, points, err);
}

void finishRestorePoint(const QString &gameDir, const QString &chinese, const QString &english)
{
    const QString store = backupDir(gameDir);
    QJsonObject manifest;
    if (!readManifest(store, &manifest, nullptr)) return; // 清单损坏：原样不动、不回收
    QJsonArray points = pointsOf(manifest, store);
    if (points.isEmpty() || points.last()["label"].isArray()) return; // 本事件什么都没登记
    QJsonObject point = points.last().toObject();
    points.removeLast();
    const QDir game(gameDir);
    QJsonObject installed = point["installed"].toObject(), originals = point["originals"].toObject();
    for (const QString &key : installed.keys()) // 当时没有、现在也没有：没变
        if (const QFileInfo fi(game.filePath(key)); !fi.exists() && !isLink(fi)) installed.remove(key);
    for (const QString &key : originals.keys()) { // 当时的目录还在 / 文件内容没变：没变
        const QFileInfo fi(game.filePath(key));
        const QString blob = originals[key].toString();
        if (!isLink(fi) && (blob.isEmpty() ? fi.isDir() : fi.isFile() && fileSha256(fi.filePath()) == blob)) originals.remove(key);
    }
    if (!installed.isEmpty() || !originals.isEmpty()) {
        point["installed"] = installed;
        point["originals"] = originals;
        point["label"] = QJsonArray{chinese, english};
        points.append(point);
    }
    // 写不进去：磁盘上进行中的点留着（下个事件接着登记，仍可还原），它引用的 blob 一个都不回收
    if (writePoints(store, manifest, points, nullptr)) collectBlobs(store, points);
}

QJsonArray restorePoints(const QString &gameDir, QString *err)
{
    const QString store = backupDir(gameDir);
    QJsonObject manifest;
    return readManifest(store, &manifest, err) ? pointsOf(manifest, store) : QJsonArray();
}

int filesAddedSinceInjection(const QString &gameDir, int point)
{
    const QJsonArray points = restorePoints(gameDir);
    QJsonObject installed; // 第 point 个点及之后安装的（还原到 point 之前会删掉）
    for (qsizetype i = point; i < points.size(); ++i) {
        const QJsonObject added = points[i]["installed"].toObject();
        for (auto it = added.begin(); it != added.end(); ++it) installed.insert(it.key(), true);
    }
    const QDir game(gameDir);
    QSet<QString> counted; // 嵌套的新建目录只数一次
    for (auto it = installed.begin(); it != installed.end(); ++it) {
        if (!it.key().endsWith('/') || !insideGame(it.key())) continue;
        QStringList tree;
        listTree(game.filePath(it.key()), &tree);
        for (const QString &path : tree)
            if (const QFileInfo fi(path); (!fi.isDir() || isLink(fi)) && !installed.contains(game.relativeFilePath(path)))
                counted.insert(game.relativeFilePath(path));
    }
    return int(counted.size());
}

bool restoreBackup(const QString &gameDir, QString *err, bool *earlier, int point)
{
    const QString store = backupDir(gameDir);
    bool found = false;
    QJsonObject manifest;
    if (!readManifest(store, &manifest, err, &found)) return false; // 清单损坏：游戏与备份都不动
    if (!found) {
        if (err) *err = text("该游戏没有备份", "There is no backup for this game");
        return false;
    }
    if (earlier) *earlier = manifest["earlier"].toBool();
    const QDir game(gameDir);
    const auto outside = [](const QString &key) {
        if (insideGame(key)) return false;
        LogManager::instance().addLog(text("还原跳过游戏目录外的路径：%1", "Restore skipped a path outside the game folder: %1").arg(key));
        return true;
    };
    QJsonArray points = pointsOf(manifest, store);
    while (points.size() > point) { // 从最新的点倒序撤销到 point
        const QJsonValue undo = points.last();
        QStringList failed;
        const QJsonObject installed = undo["installed"].toObject();
        for (auto it = installed.begin(); it != installed.end(); ++it) // 先删该点装的（新建目录整个删；链接只删自身）
            if (!outside(it.key()) && !removeTree(game.filePath(it.key()))) failed << game.filePath(it.key());
        const QJsonObject originals = undo["originals"].toObject();
        for (auto it = originals.begin(); it != originals.end(); ++it) { // 再放回该点之前的文件/目录
            if (outside(it.key())) continue;
            const QString path = game.filePath(it.key());
            const QString blob = it.value().toString();
            if (blob.isEmpty()) { QDir().mkpath(path); continue; }
            // 先把备份复制成目标旁的临时文件，再原子替换：备份缺失/复制失败时游戏里的文件原样不动
            QDir().mkpath(QFileInfo(path).absolutePath());
            const QString temp = path + ".unitytools-restore";
            const QFileInfo target(path);
            const bool ready = removeTree(temp) && QFile::copy(store + "/blobs/" + blob, temp)
                && fileSha256(temp) == blob // 备份内容坏了（如被清零）：不替换
                && (!(target.isDir() || isLink(target)) || removeTree(path)); // 现在是目录/链接：副本备好后才删
            if (ready && target.exists()) QFile::setPermissions(path, target.permissions() | QFileDevice::WriteOwner); // 只读也能被替换
            if (ready && MoveFileExW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(temp).utf16()),
                                     reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()),
                                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) continue;
            removeTree(temp);
            failed << path;
        }
        if (!failed.isEmpty()) { // 这个点留在清单里（重来时整点重做，各步可重复），更早的点不动
            if (err) *err = text("还原未完成：%1（游戏是否仍在运行？）", "Restore incomplete: %1 (is the game still running?)").arg(QDir::toNativeSeparators(failed.first()));
            return false;
        }
        points.removeLast();
        if (!writePoints(store, manifest, points, err)) return false; // 撤销完一个点就记下：中断后从下一个点接着做
    }
    collectBlobs(store, points);
    return true;
}

// ============ 注入链路判定与 IL2CPP 部署（BepInEx 6 BE） ============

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
    static const QRegularExpression header(R"(^\[(Fatal|Error|Warning|Message|Info|Debug)\s*:)");
    QFile f(gameDir + "/BepInEx/LogOutput.log");
    QStringList lines;
    if (!f.open(QIODevice::ReadOnly)) return lines;
    bool keep = false;
    for (QString line : QString::fromUtf8(f.readAll()).split('\n')) {
        if (line.endsWith('\r')) line.chop(1);
        if (header.match(line).hasMatch()) keep = line.contains("demosaic", Qt::CaseInsensitive) || line.contains("mozaic", Qt::CaseInsensitive);
        if (keep && !line.isEmpty()) lines << line;
    }
    return lines;
}


// Task C: 内置字体部署（复制 + 安装 + ini 写字体键；均幂等）
// XUAT 从 [Behaviour] 读 OverrideFont/FallbackFontTextMeshPro（此前误写 [Font] 段从未生效）。
// 关键约束：Unity 的 Font.GetOSInstalledFontNames 只枚举全机器级字体（HKLM/C:\Windows\Fonts），
// 用户级安装（HKCU）对 Unity 不可见 → XUAT 报 "font is not available"。
// 因此优先把 Maple 安装到机器级（需可写 C:\Windows\Fonts，无管理员权限则失败跳过），
// 安装不上时回退到机器级已存在的 CJK 字体（YaHei/SimHei/Noto/DengXian），保证不出方块。
// 机器级安装内置字体（需可写 C:\Windows\Fonts，通常要求管理员权限）。
// 被 ensureFont（部署时静默尝试）和 --install-font 提权模式（设置页按钮触发）共用
bool installFontMachineWide()
{
    QString fontSrc = findToolFile("fonts/MapleMono-NF-CN-Regular.ttf");
    if (fontSrc.isEmpty()) fontSrc = findToolFile("MapleMono-NF-CN-Regular.ttf"); // 1.0.0 包放在包根目录（在线更新前的旧布局）
    if (fontSrc.isEmpty()) return false;
    const QString machineFont = "C:/Windows/Fonts/MapleMono-NF-CN-Regular.ttf";
    if (!QFile::exists(machineFont) && !QFile::copy(fontSrc, machineFont)) return false;
    QSettings reg(R"(HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion\Fonts)",
                  QSettings::NativeFormat);
    reg.setValue("Maple Mono NF CN (TrueType)", QDir::toNativeSeparators(machineFont));
#ifdef Q_OS_WIN
    AddFontResourceW(reinterpret_cast<const wchar_t *>(machineFont.utf16()));
#endif
    return true;
}

QString pickMachineFontName(const QString &fontsDir)
{
    if (QFile::exists(fontsDir + "/MapleMono-NF-CN-Regular.ttf"))
        return QStringLiteral("Maple Mono NF CN");
    if (QFile::exists(fontsDir + "/msyh.ttc") || QFile::exists(fontsDir + "/msyhbd.ttc"))
        return QStringLiteral("Microsoft YaHei");
    if (QFile::exists(fontsDir + "/simhei.ttf"))
        return QStringLiteral("SimHei");
    if (QDirIterator(fontsDir, {"NotoSansSC*"}, QDir::Files).hasNext())
        return QStringLiteral("Noto Sans SC");
    if (QDirIterator(fontsDir, {"Deng*.ttf", "Deng*.ttc"}, QDir::Files).hasNext())
        return QStringLiteral("DengXian");
    return QStringLiteral("Microsoft YaHei"); // Win10/11 必备，最后兜底
}

static QString readXuatIniValue(const QString &gameDir, const QString &section, const QString &key)
{
    QFile f(gameDir + QStringLiteral("/BepInEx/config/AutoTranslatorConfig.ini"));
    if (!f.open(QIODevice::ReadOnly)) return QString();
    QString eol;
    const QStringList lines = splitIniLines(QString::fromUtf8(f.readAll()), &eol);
    const int keyLine = findIniKeyLine(lines, section, key);
    if (keyLine < 0) return QString();
    return lines[keyLine].trimmed().section(QLatin1Char('='), 1).trimmed();
}

static bool isToolManagedOsFontName(const QString &value, const QString &want, const QString &chosen)
{
    static const QStringList known {
        QStringLiteral("Maple Mono NF CN"),
        QStringLiteral("Microsoft YaHei"),
        QStringLiteral("SimHei"),
        QStringLiteral("Noto Sans SC"),
        QStringLiteral("DengXian")
    };
    if (value.compare(chosen, Qt::CaseInsensitive) == 0 || value.compare(want, Qt::CaseInsensitive) == 0)
        return true;
    for (const QString &name : known)
        if (value.compare(name, Qt::CaseInsensitive) == 0) return true;
    return false;
}

bool ensureFont(const QString &gameDir, const AppConfig &config, QString *err)
{
    QString fontSrc = findToolFile("fonts/MapleMono-NF-CN-Regular.ttf");
    if (fontSrc.isEmpty()) fontSrc = findToolFile("MapleMono-NF-CN-Regular.ttf"); // 1.0.0 包放在包根目录（在线更新前的旧布局）
    // 用户选的字体（默认内置 Maple）
    const QString want = config.font_name.isEmpty() ? QStringLiteral("Maple Mono NF CN") : config.font_name;
    // 找不到内置 ttf 只跳过复制与安装，照样写下面的字体键（机器字体兜底）
    if (!fontSrc.isEmpty()) {
        const QString fontDst = gameDir + "/fonts/MapleMono-NF-CN-Regular.ttf";
        if (!QFile::exists(fontDst)) {
            if (!backupPaths(gameDir, {fontDst}, err)) return false;
            QDir().mkpath(gameDir + "/fonts");
            if (!QFile::copy(fontSrc, fontDst)) {
                if (err) *err = text("字体复制失败", "Copying the font failed");
                return false;
            }
        }

        // 部署时静默尝试机器级安装，失败也无妨
        if (want == QStringLiteral("Maple Mono NF CN"))
            installFontMachineWide(); // 已装则幂等；无权限则跳过，走下面的兜底链

        // 用户级安装保留：GDI 应用可用（Unity 不枚举此层级）
        const QString fontsDir = qEnvironmentVariable("LOCALAPPDATA") + "/Microsoft/Windows/Fonts";
        if (!fontsDir.isEmpty()) {
            QDir().mkpath(fontsDir);
            const QString userFont = fontsDir + "/MapleMono-NF-CN-Regular.ttf";
            if (!QFile::exists(userFont))
                QFile::copy(fontSrc, userFont);
            QSettings reg(R"(HKEY_CURRENT_USER\Software\Microsoft\Windows NT\CurrentVersion\Fonts)",
                          QSettings::NativeFormat);
            const QString native = QDir::toNativeSeparators(userFont);
            if (reg.value("Maple Mono NF CN (TrueType)").toString() != native)
                reg.setValue("Maple Mono NF CN (TrueType)", native);
#ifdef Q_OS_WIN
            AddFontResourceW(reinterpret_cast<const wchar_t *>(userFont.utf16()));
#endif
        }
    }

    // uGUI 字体名必须取 Unity 能枚举到的（机器级）：
    // 指定 Maple → 机器级有就用，没有则按 YaHei/SimHei/Noto/DengXian 兜底；
    // 用户显式选了机器字体 → 原样使用
    const QString chosen = (want == QStringLiteral("Maple Mono NF CN"))
                               ? pickMachineFontName("C:/Windows/Fonts")
                               : want;
    const bool ini1 = setXuatIniValue(gameDir, "Behaviour", "OverrideFont", chosen, err);
    // TMP 字体回退交由 UnityToolsBridge FontFallback 运行时通用注入；
    // 仅清理工具自身写入的系统字体名或指向不存在文件的旧值，必须保留用户手动配置且文件存在的第三方 TMP AssetBundle 路径
    const QString existingFallback = readXuatIniValue(gameDir, QStringLiteral("Behaviour"), QStringLiteral("FallbackFontTextMeshPro"));
    const bool preserveUserBundle = !existingFallback.isEmpty()
        && !isToolManagedOsFontName(existingFallback, want, chosen)
        && QFileInfo(QDir(gameDir).filePath(existingFallback)).isFile();
    const bool ini2 = preserveUserBundle
        ? true
        : setXuatIniValue(gameDir, "Behaviour", "FallbackFontTextMeshPro", QString(), err);
    return ini1 && ini2;
}

QString parseBestMinorPatchFromIndex(const QByteArray &html, int major, int minor)
{
    if (major <= 0 || minor < 0 || html.isEmpty()) return QString();
    const QRegularExpression re(
        QStringLiteral("href=[\"'](?:[^\"']*/)?%1\\.%2\\.(\\d+)\\.zip[\"']").arg(major).arg(minor),
        QRegularExpression::CaseInsensitiveOption);
    const QString content = QString::fromUtf8(html);
    QRegularExpressionMatchIterator it = re.globalMatch(content);
    int bestPatch = -1;
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        bool ok = false;
        const int patch = m.captured(1).toInt(&ok);
        if (ok && patch > bestPatch) bestPatch = patch;
    }
    return bestPatch >= 0 ? QStringLiteral("%1.%2.%3.zip").arg(major).arg(minor).arg(bestPatch) : QString();
}

static QString trimTrailingSlashes(QString s)
{
    while (s.endsWith(QLatin1Char('/'))) s.chop(1);
    return s;
}

static QString resolveCacheDir(const QString &overrideDir, const QString &subDir)
{
    if (!overrideDir.isEmpty()) return overrideDir;
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return appData.isEmpty() ? vendorDir().absoluteFilePath(subDir)
                             : (appData + QStringLiteral("/cache/") + subDir);
}

static bool tryFetchValidZip(const QString &url, QByteArray *out, QString *reason)
{
    int status = 0;
    QString dlErr;
    if (!downloadToBytes(url, out, &status, &dlErr)) {
        if (reason) *reason = status > 0 ? QStringLiteral("HTTP %1").arg(status) : dlErr;
        return false;
    }
    if (!isValidDllZip(*out)) {
        out->clear();
        if (reason) *reason = QStringLiteral("corrupt or non-DLL zip");
        return false;
    }
    return true;
}

static bool fetchSameMinorPatchZip(const QString &baseUrl, const UnityVersion &ver,
                                   QByteArray *out, QString *matchedFile, QString *reason)
{
    QByteArray indexHtml;
    int idxStatus = 0;
    QString idxErr;
    if (!downloadToBytes(baseUrl + QLatin1Char('/'), &indexHtml, &idxStatus, &idxErr)) {
        if (reason) *reason = idxStatus > 0 ? QStringLiteral("index HTTP %1").arg(idxStatus) : idxErr;
        return false;
    }
    const QString bestFile = parseBestMinorPatchFromIndex(indexHtml, ver.major, ver.minor);
    if (bestFile.isEmpty()) {
        if (reason) *reason = QStringLiteral("no %1.%2.* entry in index").arg(ver.major).arg(ver.minor);
        return false;
    }
    if (!tryFetchValidZip(baseUrl + QLatin1Char('/') + bestFile, out, reason))
        return false;
    if (matchedFile) *matchedFile = bestFile;
    return true;
}

static bool readValidCachedZip(const QStringList &candidates, QByteArray *out, QString *hitPath = nullptr)
{
    for (const QString &cand : candidates) {
        QFile f(cand);
        if (!f.exists() || !f.open(QIODevice::ReadOnly)) continue;
        const QByteArray bytes = f.readAll();
        if (isValidDllZip(bytes)) {
            if (out) *out = bytes;
            if (hitPath) *hitPath = cand;
            return true;
        }
    }
    return false;
}

static bool saveCacheZip(const QString &cacheRoot, const QString &cacheZip, const QByteArray &bytes)
{
    if (!QDir().mkpath(cacheRoot)) return false;
    QSaveFile out(cacheZip);
    return out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.commit();
}

bool ensureIl2CppUnityLibs(const QString &gameDir, const UnityVersion &ver,
                           const std::function<void(const QString &)> &log,
                           QString *err, const UnityLibsSources &sources)
{
    if (interopGenerated(gameDir)) return true;
    if (!ver.valid()) {
        const QString msg = text("未能识别 Unity 版本，跳过 unity-libs 预置",
                                 "Could not detect Unity version; skipping unity-libs pre-staging");
        if (log) log(msg);
        if (err) *err = msg;
        return false;
    }
    const QString verStr = ver.shortString();
    const QString destDir = gameDir + QStringLiteral("/BepInEx/unity-libs");
    const QString destZip = destDir + QStringLiteral("/") + verStr + QStringLiteral(".zip");
    if (QFile::exists(destZip)) return true;

    const QString cacheRoot = resolveCacheDir(sources.cacheDir, QStringLiteral("unity-libs"));
    const QString cacheZip = QDir(cacheRoot).absoluteFilePath(verStr + QStringLiteral(".zip"));

    auto stageToGame = [&](const QByteArray &zipBytes) -> bool {
        if (!backupPaths(gameDir, {destZip}, err)) return false;
        if (!QDir().mkpath(destDir)) {
            if (err) *err = text("无法创建 unity-libs 目录", "Could not create the unity-libs folder");
            return false;
        }
        QSaveFile out(destZip);
        if (!out.open(QIODevice::WriteOnly) || out.write(zipBytes) != zipBytes.size() || !out.commit()) {
            if (err) *err = out.errorString();
            return false;
        }
        return true;
    };

    QByteArray cachedBytes;
    if (readValidCachedZip({vendorDir().absoluteFilePath(QStringLiteral("unity-libs/%1.zip").arg(verStr)), cacheZip},
                           &cachedBytes))
        return stageToGame(cachedBytes);

    const QString primary = trimTrailingSlashes(
        sources.primaryBase.isEmpty() ? QStringLiteral("https://unity.bepinex.dev/libraries") : sources.primaryBase);
    const QString melon = trimTrailingSlashes(
        sources.melonBase.isEmpty() ? QStringLiteral("https://github.com/LavaGang/MelonLoader.UnityDependencies/releases/download") : sources.melonBase);

    QByteArray zipBytes;
    QString r1, r2, r3, bestFile;
    bool fetched = tryFetchValidZip(primary + QLatin1Char('/') + verStr + QStringLiteral(".zip"), &zipBytes, &r1);
    if (!fetched)
        fetched = tryFetchValidZip(melon + QLatin1Char('/') + verStr + QStringLiteral("/Managed.zip"), &zipBytes, &r2);
    if (!fetched && fetchSameMinorPatchZip(primary, ver, &zipBytes, &bestFile, &r3)) {
        fetched = true;
        if (log) {
            log(text("unity-libs %1 未命中，已回退同次版本补丁 %2",
                     "unity-libs %1 missing; fell back to same-minor patch %2")
                    .arg(verStr, bestFile));
        }
    }

    if (!fetched) {
        const QString msg = text("未能获取 IL2CPP unity-libs（%1）：主源(%2) / MelonLoader(%3) / 同次版本回退(%4)；将继续启动",
                                 "Could not obtain IL2CPP unity-libs (%1): primary(%2) / MelonLoader(%3) / same-minor(%4); continuing launch")
                                .arg(verStr, r1, r2, r3);
        if (log) log(msg);
        if (err) *err = msg;
        return false;
    }

    saveCacheZip(cacheRoot, cacheZip, zipBytes);
    return stageToGame(zipBytes);
}

static QStringList splitIniLines(const QString &raw, QString *eol)
{
    *eol = (raw.contains(QStringLiteral("\r\n")) || raw.isEmpty())
               ? QStringLiteral("\r\n") : QStringLiteral("\n");
    QStringList lines = raw.split(QLatin1Char('\n'));
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    for (QString &line : lines)
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
    if (!lines.isEmpty() && lines.first().startsWith(QChar(0xFEFF)))
        lines.first().remove(0, 1);
    return lines;
}

static int findIniKeyLine(const QStringList &lines, const QString &section, const QString &key,
                          int *secLineOut, int *lastSectionLineOut)
{
    int sec = -1, lastLine = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const QString trimmed = lines[i].trimmed();
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            if (sec >= 0) break;
            if (trimmed.compare(QLatin1Char('[') + section + QLatin1Char(']'), Qt::CaseInsensitive) == 0) {
                sec = i;
                lastLine = i;
            }
            continue;
        }
        if (sec >= 0) {
            if (!trimmed.isEmpty()) lastLine = i;
            if (!trimmed.startsWith(QLatin1Char('#')) && !trimmed.startsWith(QLatin1Char(';'))
                && trimmed.contains(QLatin1Char('='))
                && trimmed.section(QLatin1Char('='), 0, 0).trimmed().compare(key, Qt::CaseInsensitive) == 0) {
                if (secLineOut) *secLineOut = sec;
                if (lastSectionLineOut) *lastSectionLineOut = lastLine;
                return i;
            }
        }
    }
    if (secLineOut) *secLineOut = sec;
    if (lastSectionLineOut) *lastSectionLineOut = lastLine;
    return -1;
}

bool setDoorstopIniValue(const QString &gameDir, const QString &section, const QString &key,
                         const QString &value, QString *err)
{
    const QString path = gameDir + QStringLiteral("/doorstop_config.ini");
    QFile f(path);
    QString raw;
    if (f.exists()) {
        if (!f.open(QIODevice::ReadOnly)) {
            if (err) *err = f.errorString();
            return false;
        }
        raw = QString::fromUtf8(f.readAll());
        f.close();
    }
    QString eol;
    QStringList lines = raw.isEmpty() ? QStringList{} : splitIniLines(raw, &eol);
    if (raw.isEmpty()) eol = QStringLiteral("\r\n");

    int sec = -1, lastLine = -1;
    const int keyLine = findIniKeyLine(lines, section, key, &sec, &lastLine);
    const QString formatted = key + QStringLiteral(" = ") + value;
    if (keyLine >= 0) {
        const QString currentVal = lines[keyLine].trimmed().section(QLatin1Char('='), 1).trimmed();
        if (currentVal == value) return true;
        lines[keyLine] = formatted;
    } else if (sec >= 0) {
        lines.insert(lastLine + 1, formatted);
    } else {
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty()) lines << QString();
        lines << (QLatin1Char('[') + section + QLatin1Char(']')) << formatted;
    }

    if (!backupPaths(gameDir, {path}, err)) return false;
    QSaveFile out(path);
    const QByteArray payload = (lines.join(eol) + eol).toUtf8();
    if (!out.open(QIODevice::WriteOnly) || out.write(payload) != payload.size() || !out.commit()) {
        if (err) *err = out.errorString();
        return false;
    }
    return true;
}

static bool hasPreloaderMissingMethod(const QString &gameDir)
{
    const QDir d(gameDir);
    for (const QFileInfo &fi : d.entryInfoList({QStringLiteral("preloader_*.log")}, QDir::Files)) {
        QFile f(fi.absoluteFilePath());
        if (f.open(QIODevice::ReadOnly) && f.readAll().contains("MissingMethodException"))
            return true;
    }
    return false;
}

static bool doorstopSearchPathPointsToUnstrippedCorlib(const QString &gameDir)
{
    QFile f(gameDir + QStringLiteral("/doorstop_config.ini"));
    if (!f.open(QIODevice::ReadOnly)) return false;
    QString eol;
    const QStringList lines = splitIniLines(QString::fromUtf8(f.readAll()), &eol);
    const int keyLine = findIniKeyLine(lines, QStringLiteral("UnityMono"), QStringLiteral("dll_search_path_override"));
    if (keyLine < 0) return false;
    QString val = lines[keyLine].trimmed().section(QLatin1Char('='), 1).trimmed();
    val.replace(QLatin1Char('/'), QLatin1Char('\\'));
    return val.compare(QStringLiteral("BepInEx\\unstripped_corlib"), Qt::CaseInsensitive) == 0;
}

bool ensureMonoUnstrippedCorlibs(const QString &gameDir, const UnityVersion &ver,
                                 const std::function<void(const QString &)> &log,
                                 QString *err, const CorlibSources &sources)
{
    if (!isMonoCorlibStripped(gameDir) && !hasPreloaderMissingMethod(gameDir))
        return true;

    const QString destDir = gameDir + QStringLiteral("/BepInEx/unstripped_corlib");
    if (QFile::exists(destDir + QStringLiteral("/mscorlib.dll"))
        && doorstopSearchPathPointsToUnstrippedCorlib(gameDir))
        return true;

    if (!ver.valid()) {
        const QString msg = text("检测到裁剪 mscorlib 但未能识别 Unity 版本，跳过 unstripped_corlib 补齐",
                                 "Stripped mscorlib detected, but Unity version is unknown; skipping unstripped_corlib");
        if (log) log(msg);
        if (err) *err = msg;
        return false;
    }

    const QString verStr = ver.shortString();
    const QString cacheRoot = resolveCacheDir(sources.cacheDir, QStringLiteral("corlibs"));
    const QString cacheZip = QDir(cacheRoot).absoluteFilePath(verStr + QStringLiteral(".zip"));

    QByteArray zipBytes;
    QString zipPath;
    if (!readValidCachedZip({vendorDir().absoluteFilePath(QStringLiteral("corlibs/%1.zip").arg(verStr)), cacheZip},
                            &zipBytes, &zipPath)) {
        const QString base = trimTrailingSlashes(
            sources.baseUrl.isEmpty() ? QStringLiteral("https://unity.bepinex.dev/corlibs") : sources.baseUrl);
        QString r1, r2, bestFile;
        bool fetched = tryFetchValidZip(base + QLatin1Char('/') + verStr + QStringLiteral(".zip"), &zipBytes, &r1);
        if (!fetched && fetchSameMinorPatchZip(base, ver, &zipBytes, &bestFile, &r2)) {
            fetched = true;
            if (log) {
                log(text("Mono corlibs %1 未命中，已回退同次版本补丁 %2",
                         "Mono corlibs %1 missing; fell back to same-minor patch %2")
                        .arg(verStr, bestFile));
            }
        }
        if (!fetched) {
            const QString msg = text("未能获取 Mono 未裁剪 corlibs（%1）：直链(%2) / 同次版本回退(%3)；将继续启动",
                                     "Could not obtain Mono unstripped corlibs (%1): direct(%2) / same-minor(%3); continuing launch")
                                    .arg(verStr, r1, r2);
            if (log) log(msg);
            if (err) *err = msg;
            return false;
        }
        if (saveCacheZip(cacheRoot, cacheZip, zipBytes))
            zipPath = cacheZip;
    }

    std::unique_ptr<QTemporaryFile> tempZip;
    if (zipPath.isEmpty()) {
        tempZip = std::make_unique<QTemporaryFile>(QDir::tempPath() + QStringLiteral("/unitytools-corlib-XXXXXX.zip"));
        if (!tempZip->open() || tempZip->write(zipBytes) != zipBytes.size() || !tempZip->flush()) {
            if (err) *err = tempZip->errorString();
            return false;
        }
        zipPath = tempZip->fileName();
        tempZip->close();
    }

    QString listing;
    if (!runTar({QStringLiteral("-tf"), QDir::toNativeSeparators(zipPath)}, &listing, err))
        return false;
    QStringList backupList;
    for (const QString &rawEntry : listing.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        QString entry = rawEntry.trimmed();
        while (entry.startsWith(QStringLiteral("./"))) entry.remove(0, 2);
        if (entry.isEmpty() || entry == QStringLiteral(".")) continue;
        const QString rel = QStringLiteral("BepInEx/unstripped_corlib/") + entry;
        if (!insideGame(rel)) continue;
        backupList << (gameDir + QLatin1Char('/') + rel);
    }
    if (!backupPaths(gameDir, backupList, err)) return false;
    if (!extractZip(zipPath, destDir, err)) return false;
    if (!QFile::exists(destDir + QStringLiteral("/mscorlib.dll"))) {
        if (err) *err = text("corlibs 解压完成但未找到 mscorlib.dll",
                             "Unpacked corlibs, but mscorlib.dll is missing");
        return false;
    }
    return setDoorstopIniValue(gameDir, QStringLiteral("UnityMono"),
                               QStringLiteral("dll_search_path_override"),
                               QStringLiteral("BepInEx\\unstripped_corlib"), err);
}

bool setXuatIniValue(const QString &gameDir, const QString &section, const QString &key,
                     const QString &value, QString *err)
{
    const QString path = gameDir + "/BepInEx/config/AutoTranslatorConfig.ini";
    QFile f(path);
    QStringList lines;
    if (f.exists()) {
        if (!f.open(QIODevice::ReadOnly)) { if (err) *err = f.errorString(); return false; }
        lines = QString::fromUtf8(f.readAll()).split("\n");
        f.close();
    } else {
        lines << "[" + section + "]";
    }
    // 定位 section 与 key（已存在则原位改写；section 在 key 缺失时紧随节头插入）
    int sec = -1, keyLine = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const QString trimmed = lines[i].trimmed();
        if (trimmed.startsWith("[")) {
            if (sec >= 0) break;
            if (trimmed == "[" + section + "]") sec = i;
            continue;
        }
        if (sec >= 0 && keyLine < 0 && trimmed.startsWith(key) && trimmed.contains('=')) { keyLine = i; break; }
    }
    const QString kv = key + "=" + value;
    if (keyLine >= 0) {
        if (lines[keyLine].trimmed() == kv) return true; // 幂等早退
        lines[keyLine] = kv;
    } else if (sec >= 0) {
        lines.insert(sec + 1, kv);
    } else {
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty()) lines << "";
        lines << "[" + section + "]" << kv;
    }
    if (!backupPaths(gameDir, {path}, err)) return false;
    QDir().mkpath(gameDir + "/BepInEx/config");
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err) *err = f.errorString();
        return false;
    }
    f.write(lines.join("\n").toUtf8());
    return true;
}

static bool setBepInExCfgValue(const QString &gameDir, const QString &sectionName, const QString &key, const QString &value, QString *err);

bool ensureBepInExIl2Cpp(const QString &gameDir, const QString &exePath, QString *err)
{
    const bool hasCore = QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll"); // 6.x IL2CPP 主模块
    if (hasCore && hasDoorstopProxy(gameDir)) {
        if (isDoorstopEnabled(gameDir)) return setConsoleEnabled(gameDir, false, err);
        if (repairDoorstopEnabledOnly(gameDir, err)) return setConsoleEnabled(gameDir, false, err);
    }
    const quint16 machine = readPEMachineType(exePath); // 0/未知 → x64
    const int idx = (machine == 0x014C) ? 1 : 0;
    QString zip;
    if (!obtainZip(QString("BepInEx-Unity.IL2CPP-win-%1-").arg(idx == 1 ? "x86" : "x64"),
                   URL_BEPINEX_IL2CPP[idx], &zip, err))
        return false;
    if (!extractBepInExIntoGame(zip, gameDir, err)) return false;
    if (!QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll")
        || !isDoorstopEnabled(gameDir) || !hasDoorstopProxy(gameDir)) {
        if (err) *err = text("解压完成但未找到完整的 BepInEx 6 IL2CPP 核心或 Doorstop 代理",
                             "Unpacked, but the BepInEx 6 IL2CPP core or Doorstop proxy is incomplete");
        return false;
    }
    return setConsoleEnabled(gameDir, false, err);
}

// TEMPORARY_UPSTREAM_PATCH: remove when BepInEx BE merges BepInEx#1434 + Il2CppInterop#292/#297
bool ensureIl2CppMetadataCompatPatch(const QString &gameDir, int metadataVersion,
                                     QString *err, bool *appliedOut)
{
    if (appliedOut) *appliedOut = false;
    if (metadataVersion < 107) return true;

    const QString coreDir = gameDir + QStringLiteral("/BepInEx/core");
    const QString markerPath = coreDir + QStringLiteral("/.v108_compat_patch");
    const QString cpp2ilPath = coreDir + QStringLiteral("/Cpp2IL.Core.dll");
    const QString il2cppRuntimePath = coreDir + QStringLiteral("/Il2CppInterop.Runtime.dll");
    const QString zip = findVendorZip(QStringLiteral("BepInEx-IL2CPP-Metadata108-Patch"), QStringLiteral(".zip"));
    const QString vendorZipSha = zip.isEmpty() ? QString() : fileSha256(zip);

    if (QFile::exists(markerPath)
        && QFile::exists(cpp2ilPath)
        && QFile::exists(il2cppRuntimePath)
        && QFile::exists(coreDir + QStringLiteral("/TerraFX.Interop.Windows.dll"))) {
        QFile markerIn(markerPath);
        if (markerIn.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QString recordedZipSha;
            QString recordedLegacyZipSha;
            QString recordedCpp2ilSha;
            QString recordedRuntimeSha;
            while (!markerIn.atEnd()) {
                const QString line = QString::fromUtf8(markerIn.readLine()).trimmed();
                if (line.startsWith(QStringLiteral("patch_zip_sha256="))) {
                    recordedZipSha = line.mid(17).trimmed();
                } else if (line.startsWith(QStringLiteral("zip_sha256="))) {
                    recordedLegacyZipSha = line.mid(11).trimmed();
                } else if (line.startsWith(QStringLiteral("cpp2il_sha256="))) {
                    recordedCpp2ilSha = line.mid(14).trimmed();
                } else if (line.startsWith(QStringLiteral("il2cpp_runtime_sha256="))) {
                    recordedRuntimeSha = line.mid(22).trimmed();
                }
            }
            const QString effectiveRecordedZipSha = !recordedZipSha.isEmpty() ? recordedZipSha : recordedLegacyZipSha;
            const QString currentCpp2ilSha = fileSha256(cpp2ilPath);
            const QString currentRuntimeSha = fileSha256(il2cppRuntimePath);
            const bool cpp2ilMatches = !recordedCpp2ilSha.isEmpty() && !currentCpp2ilSha.isEmpty()
                && recordedCpp2ilSha.compare(currentCpp2ilSha, Qt::CaseInsensitive) == 0;
            const bool runtimeMatches = !recordedRuntimeSha.isEmpty() && !currentRuntimeSha.isEmpty()
                && recordedRuntimeSha.compare(currentRuntimeSha, Qt::CaseInsensitive) == 0;
            const bool zipMatches = vendorZipSha.isEmpty()
                || (!effectiveRecordedZipSha.isEmpty()
                    && effectiveRecordedZipSha.compare(vendorZipSha, Qt::CaseInsensitive) == 0);
            if (cpp2ilMatches && runtimeMatches && zipMatches) {
                return true;
            }
        }
    }

    if (zip.isEmpty()) {
        if (err) {
            *err = text("未找到 Unity 6000.5+ (Metadata v%1) 临时兼容补丁包（BepInEx-IL2CPP-Metadata108-Patch.zip）",
                        "Temporary Unity 6000.5+ (Metadata v%1) compatibility patch archive not found (BepInEx-IL2CPP-Metadata108-Patch.zip)")
                       .arg(metadataVersion);
        }
        return false;
    }

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        if (err) *err = text("无法创建临时解压目录", "Could not create temporary extraction folder");
        return false;
    }
    if (!extractZip(zip, tmp.path(), err)) return false;

    const QDir stageRoot(tmp.path());
    const QString stageCore = tmp.filePath(QStringLiteral("BepInEx/core"));
    QList<std::pair<QString, QString>> copies;
    QSet<QString> plannedDst;
    QStringList backupList;

    if (QDir(stageCore).exists()) {
        QDirIterator it(stageCore, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString srcPath = it.next();
            const QFileInfo fi(srcPath);
            if (isLink(fi)) continue;
            const QString rel = stageRoot.relativeFilePath(srcPath);
            if (!insideGame(rel)) continue;
            const QString dstPath = gameDir + QLatin1Char('/') + rel;
            copies.append({srcPath, dstPath});
            plannedDst.insert(rel.toLower());
            backupList << dstPath;
        }
    }

    if (copies.isEmpty()) {
        if (err) {
            *err = text("Unity 6000.5+ 临时兼容补丁包内未找到 BepInEx/core 文件",
                        "No BepInEx/core files found inside the temporary Unity 6000.5+ compatibility patch archive");
        }
        return false;
    }

    const QString noticeSrc = tmp.filePath(QStringLiteral("THIRD-PARTY-PATCH-NOTICE.txt"));
    const QString noticeRel = QStringLiteral("BepInEx/core/THIRD-PARTY-PATCH-NOTICE.txt");
    if (QFileInfo(noticeSrc).isFile() && !isLink(QFileInfo(noticeSrc)) && !plannedDst.contains(noticeRel.toLower())) {
        const QString noticeDst = gameDir + QLatin1Char('/') + noticeRel;
        copies.append({noticeSrc, noticeDst});
        plannedDst.insert(noticeRel.toLower());
        backupList << noticeDst;
    }

    backupList << markerPath;
    if (!backupPaths(gameDir, backupList, err)) return false;

    for (const auto &[srcPath, dstPath] : copies) {
        if (!QDir().mkpath(QFileInfo(dstPath).absolutePath())) {
            if (err) *err = text("无法创建目录 %1", "Could not create folder %1").arg(QDir::toNativeSeparators(QFileInfo(dstPath).absolutePath()));
            return false;
        }
        QFile in(srcPath);
        if (!in.open(QIODevice::ReadOnly)) {
            if (err) *err = in.errorString();
            return false;
        }
        const QByteArray payload = in.readAll();
        QSaveFile out(dstPath);
        if (!out.open(QIODevice::WriteOnly) || out.write(payload) != payload.size() || !out.commit()) {
            if (err) *err = out.errorString();
            return false;
        }
    }

    if (!QDir().mkpath(coreDir)) {
        if (err) *err = text("无法创建目录 %1", "Could not create folder %1").arg(QDir::toNativeSeparators(coreDir));
        return false;
    }
    const QString finalZipSha = !vendorZipSha.isEmpty() ? vendorZipSha : fileSha256(zip);
    const QByteArray markerContent = QStringLiteral(
        "patch=BepInEx-IL2CPP-Metadata108-Patch\n"
        "sources=BepInEx#1434@f456ac7+Il2CppInterop#292@72a5fd3+Il2CppInterop#297@bf8b7ea\n"
        "patch_zip_sha256=%1\n"
        "zip_sha256=%1\n"
        "cpp2il_sha256=%2\n"
        "il2cpp_runtime_sha256=%3\n"
        "metadata_version=%4\n")
        .arg(finalZipSha, fileSha256(cpp2ilPath), fileSha256(il2cppRuntimePath)).arg(metadataVersion).toUtf8();
    QSaveFile markerOut(markerPath);
    if (!markerOut.open(QIODevice::WriteOnly) || markerOut.write(markerContent) != markerContent.size() || !markerOut.commit()) {
        if (err) *err = markerOut.errorString();
        return false;
    }

    if (appliedOut) *appliedOut = true;
    return true;
}

// XUAT 外部端点插件部署：源 = 工具目录 bridge/ 下编译产物，目标 = 游戏 Translators 目录。
// 源缺失（未构建对应变体）静默 false；目标已存在幂等跳过。调用方据返回值决定是否切端点。
bool ensureTranslatorPlugin(const QString &gameDir, const QString &sourceDllName,
                            const QString &deployedName, QString *err)
{
    const QString src = findToolFile("bridge/" + sourceDllName);
    if (src.isEmpty()) return false;
    const QString dir = gameDir + "/BepInEx/plugins/XUnity.AutoTranslator/Translators";
    const QString dst = dir + "/" + deployedName;
    if (!backupPaths(gameDir, {dst}, err)) return false;
    QDir().mkpath(dir);
    QFile source(src);
    if (!source.open(QIODevice::ReadOnly)) {
        if (err) *err = source.errorString();
        return false;
    }
    QSaveFile target(dst);
    if (!target.open(QIODevice::WriteOnly) || target.write(source.readAll()) < 0 || !target.commit()) {
        if (err) *err = target.errorString();
        return false;
    }
    return true;
}

bool ensureBridge(const QString &gameDir, bool il2cpp, QString *err)
{
    const auto sourcePath = findToolFile(il2cpp ? "bridge/UnityToolsBridge-il2cpp.dll" : "bridge/UnityToolsBridge.dll");
    QFile source(sourcePath);
    if (sourcePath.isEmpty() || !source.open(QIODevice::ReadOnly)) {
        if (err) *err = sourcePath.isEmpty() ? text("缺少 %1 Bridge 产物", "The %1 bridge build is missing").arg(il2cpp ? "IL2CPP" : "Mono") : source.errorString();
        return false;
    }
    const auto bytes = source.readAll();
    const auto directory = gameDir + "/BepInEx/plugins";
    const auto path = directory + "/UnityToolsBridge.dll";
    QFile old(path);
    if (old.open(QIODevice::ReadOnly) && old.readAll() == bytes) return true;
    old.close();
    if (!backupPaths(gameDir, {path}, err)) return false;
    if (!QDir().mkpath(directory)) { if (err) *err = text("无法创建 Bridge 插件目录", "Could not create the bridge plugin folder"); return false; }
    QSaveFile target(path);
    if (!target.open(QIODevice::WriteOnly) || target.write(bytes) != bytes.size() || !target.commit()) {
        if (err) *err = target.errorString();
        return false;
    }
    return true;
}

bool configureTranslationLaunch(const QString &gameDir, const AppConfig &config, bool il2cpp, QString *err)
{
    // 无论默认启动翻译开/关都部署受控端点并指向 anonGameToolsTranslate 端点：
    // 关闭时的初始状态由启动环境 UNITYTOOLS_TRANSLATION_DEFAULT 注入端点/Bridge 闸门，可运行中即时开启
    if (!ensureTranslatorPlugin(gameDir, il2cpp ? "UnityToolsTranslate-il2cpp.dll" : "UnityToolsTranslate.dll", "UnityToolsTranslate.dll", err)) {
        if (err && err->isEmpty()) *err = text("缺少翻译端点产物", "The translation endpoint build is missing");
        return false;
    }
    return setXuatIniValue(gameDir, "Service", "Endpoint", "anonGameToolsTranslate", err)
        && setXuatIniValue(gameDir, "Service", "FallbackEndpoint", "", err)
        && setXuatIniValue(gameDir, "General", "MaxConcurrentTranslations", QString::number(config.max_concurrency), err)
        && setXuatIniValue(gameDir, "General", "MaxTranslationsPerRequest", QString::number(config.max_batch_lines), err)
        && setXuatIniValue(gameDir, "Custom", "Url", QStringLiteral("http://127.0.0.1:%1").arg(config.port), err);
}

static QStringList gameAssemblyDirs(const QString &gameDir)
{
    QStringList dirs;
    const QDir root(gameDir);
    for (const QFileInfo &di : root.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        const QString managed = di.absoluteFilePath() + QStringLiteral("/Managed");
        if (QDir(managed).exists() && !QDir(managed).entryList({QStringLiteral("*.dll")}, QDir::Files).isEmpty())
            dirs << managed;
    }
    const QString interop = gameDir + QStringLiteral("/BepInEx/interop");
    if (QDir(interop).exists() && !QDir(interop).entryList({QStringLiteral("*.dll")}, QDir::Files).isEmpty())
        dirs << interop;
    return dirs;
}

static bool anyDirHasAssemblyMatching(const QStringList &dirs, const QStringList &nameFilters)
{
    for (const QString &dir : dirs) {
        if (!QDir(dir).entryList(nameFilters, QDir::Files).isEmpty())
            return true;
    }
    return false;
}

static QString buildSmartTextFrameworksSection(const QString &gameDir)
{
    const QStringList dirs = gameAssemblyDirs(gameDir);
    // 首次部署 IL2CPP 时 BepInEx/interop 尚未生成（且无 *_Data/Managed）：
    // 无法判断游戏是否使用 NGUI / FairyGUI / UIElements，保守开启以免永久丢失翻译
    const bool canInspect = !dirs.isEmpty();
    const bool hasNgui = !canInspect || anyDirHasAssemblyMatching(dirs, {QStringLiteral("*NGUI*.dll")});
    const bool hasFairy = !canInspect || anyDirHasAssemblyMatching(dirs, {QStringLiteral("*FairyGUI*.dll")});
    const bool hasUiElements = !canInspect || anyDirHasAssemblyMatching(dirs, {QStringLiteral("UnityEngine.UIElementsModule.dll")});
    return QStringLiteral(
        "\n[TextFrameworks]\n"
        "EnableUGUI=True\n"
        "EnableNGUI=%1\n"
        "EnableTextMeshPro=True\n"
        "EnableTextMesh=False\n"
        "EnableIMGUI=False\n"
        "EnableFairyGUI=%2\n"
        "EnableUIElements=%3\n")
        .arg(hasNgui ? QStringLiteral("True") : QStringLiteral("False"),
             hasFairy ? QStringLiteral("True") : QStringLiteral("False"),
             hasUiElements ? QStringLiteral("True") : QStringLiteral("False"));
}

static bool writeFreshXuatIni(const QString &gameDir, const AppConfig &config, QString *err)
{
    const QString ini = gameDir + QStringLiteral("/BepInEx/config/AutoTranslatorConfig.ini");
    if (!backupPaths(gameDir, {ini}, err)) return false;
    QDir().mkpath(gameDir + QStringLiteral("/BepInEx/config"));
    QFile f(ini);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err) *err = f.errorString();
        return false;
    }
    const QString content = QStringLiteral(
        "[General]\nMaxConcurrentTranslations=%1\nMaxTranslationsPerRequest=%2\n\n"
        "[Service]\nEndpoint=%3\nFallbackEndpoint=\n\n"
        "[Custom]\nUrl=http://127.0.0.1:6800\n")
        .arg(config.max_concurrency)
        .arg(config.max_batch_lines)
        .arg(QStringLiteral("anonGameToolsTranslate"))
        + buildSmartTextFrameworksSection(gameDir);
    f.write(content.toUtf8());
    return true;
}

bool ensureXUATIl2Cpp(const QString &gameDir, const AppConfig &config, QString *err)
{
    const bool complete = QFile::exists(gameDir + "/BepInEx/core/XUnity.Common.dll")
        && hasPluginDll(gameDir, "BepInEx-IL2CPP")
        && QFile::exists(gameDir + "/BepInEx/config/AutoTranslatorConfig.ini");
    if (complete) {
        ensureFont(gameDir, config, nullptr);
        return configureTranslationLaunch(gameDir, config, true, err)
            && ensureBridge(gameDir, true, err);
    }
    QString xuat, rr;
    if (!obtainZip("XUnity.AutoTranslator-BepInEx-IL2CPP-", URL_XUAT_IL2CPP, &xuat, err)) return false;
    if (!obtainZip("XUnity.ResourceRedirector-BepInEx-IL2CPP-", URL_RR_IL2CPP, &rr, err)) return false;
    if (!extractIntoGame(xuat, gameDir, err)) return false;
    if (!extractIntoGame(rr, gameDir, err)) return false;
    if (!hasPluginDll(gameDir, "BepInEx-IL2CPP")) {
        if (err) *err = text("解压完成但未找到 XUAT IL2CPP 插件", "Unpacked, but the XUAT IL2CPP plugin is missing");
        return false;
    }
    // 接管配置与 Mono 链路相同（键名见 Mono 版 ensureXUAT）
    const QString ini = gameDir + "/BepInEx/config/AutoTranslatorConfig.ini";
    if (!QFile::exists(ini)) {
        if (!writeFreshXuatIni(gameDir, config, err)) return false;
    } else {
        // 已有 ini（旧模板建的）可能缺并发键，补齐防串行
        setXuatIniValue(gameDir, "General", "MaxConcurrentTranslations",
                        QString::number(config.max_concurrency), nullptr);
        setXuatIniValue(gameDir, "General", "MaxTranslationsPerRequest",
                        QString::number(config.max_batch_lines), nullptr);
    }
    // TMP 中文字体回退（IL2CPP 游戏同样可能用 TMP 渲染中文）+ IL2CPP Bridge（提供通用 TMP 字体回退）
    ensureFont(gameDir, config, nullptr);
    // IL2CPP 变体端点插件部署成功才切端点
    return configureTranslationLaunch(gameDir, config, true, err)
        && ensureBridge(gameDir, true, err);
}

QStringList demosaicModules(bool il2cpp)
{
    if (il2cpp) return {"DumbRenderer", "Eikanya"};
    return {"DumbRenderer", "CombinedMesh", "MaterialReplace", "ShaderReplace", "DumbType", "CubismModel"};
}

QStringList defaultDemosaicModules(bool il2cpp)
{
    if (il2cpp) return {"Eikanya"};
    return {"DumbRenderer", "CombinedMesh"};
}

// TEMPORARY_UPSTREAM_WORKAROUND: UUD v1.7 DumbRendererDemosaic reads renderer.material (cloning/detaching
// materials in Naninovel/Spine/Live2D); replaced by SafeRendererDemosaic (sharedMaterials-only in UnityToolsBridge).
static constexpr const char *SAFE_RENDERER_CFG_REL = "config/UnityTools.SafeRendererDemosaic.cfg";
static QByteArray defaultSafeRendererCfg(bool enabled)
{
    return QByteArray(
        "## Settings file was created by plugin SafeRendererDemosaic v1.0.0\r\n"
        "## Plugin GUID: UnityTools.SafeRendererDemosaic\r\n"
        "\r\n"
        "[General]\r\n"
        "\r\n"
        "## Enable safe read-only renderer demosaic (reads sharedMaterials only; avoids cloning materials).\r\n"
        "# Setting type: Boolean\r\n"
        "# Default value: false\r\n"
        "Enabled = ") + (enabled ? "true" : "false") + QByteArray(
        "\r\n"
        "\r\n"
        "## Slash-separated case-insensitive keywords matched against renderer name, sharedMaterial name, and shader name.\r\n"
        "# Setting type: String\r\n"
        "# Default value: mozaic/mosaic/mozaik/mosaik/pixelate/censor/cenzor/masaco\r\n"
        "Mozaic search strings = mozaic/mosaic/mozaik/mosaik/pixelate/censor/cenzor/masaco\r\n");
}

// 全新安装第一步：只删本工具发放的确切文件——UUD 各模块 DLL（含遗留 DumbRendererDemosaic*.dll）、Eikanya，
// 以及它们按插件 GUID 生成的 cfg（UnityTools.SafeRendererDemosaic / manlymarco.<模块>Demosaic / DumbRendererDemosaicPlugin / Eikanya「demosaic」）；
// 仍选着的模块的 cfg 保留（游戏运行时生成、用户可能调过；删了下次运行又生成，相同的重启就不再是改动）；
// 遗留有缺陷的 UUD DumbRendererDemosaic*.dll 及其 cfg 无论是否勾选 DumbRenderer 都清理（由 SafeRendererDemosaic 替代）。
// 用户自己的同类插件不动。删前先备份；被占用（游戏仍在运行）即报错
// 本工具发放的去马赛克模块 → {插件 DLL（可为空，表示随 UnityToolsBridge 启用）, cfg}（BepInEx/ 下的相对路径；cfg 名 = 插件 GUID）
static QList<std::pair<QString, QStringList>> shippedDemosaicFiles()
{
    QList<std::pair<QString, QStringList>> shipped {
        {"DumbRenderer", {"", SAFE_RENDERER_CFG_REL}},
        {"DumbRenderer", {"plugins/DumbRendererDemosaic_Il2Cpp_net6.dll", "config/DumbRendererDemosaicPlugin.cfg"}},
        {"Eikanya", {"plugins/Demosaic.IL2CPP.dll", "config/demosaic.cfg"}}
    };
    for (const QString &module : demosaicModules(false))
        shipped.append({module, {"plugins/" + module + "Demosaic.dll", "config/manlymarco." + module + "Demosaic.cfg"}});
    return shipped;
}

static bool removeDemosaicFiles(const QString &gameDir, const QStringList &modules, QString *err)
{
    QStringList present;
    for (const auto &[module, files] : shippedDemosaicFiles())
        for (const QString &file : files) {
            if (file.isEmpty()) continue;
            const bool keepCfg = file.startsWith("config/") && (
                (modules.contains(module) && (module != "DumbRenderer" || file == QLatin1String(SAFE_RENDERER_CFG_REL)))
                || (!modules.isEmpty() && file == QLatin1String(SAFE_RENDERER_CFG_REL)));
            if (!keepCfg && QFile::exists(gameDir + "/BepInEx/" + file))
                present << gameDir + "/BepInEx/" + file;
        }
    if (!backupPaths(gameDir, present, err)) return false;
    for (const QString &path : present) {
        if (QFile::remove(path)) continue;
        if (err) *err = text("无法删除 %1（游戏是否仍在运行？）", "Could not delete %1 (is the game still running?)").arg(QDir::toNativeSeparators(path));
        return false;
    }
    return true;
}

// cfg 按行读（行尾 \r 去掉），eol 记下原文件的行尾（新文件用 BepInEx 在 Windows 上写的 \r\n）
static QStringList cfgLines(const QString &cfg, QString *eol)
{
    QFile file(cfg);
    const QString text = file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    *eol = text.contains("\r\n") || text.isEmpty() ? "\r\n" : "\n";
    QStringList lines = text.split('\n');
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    for (QString &line : lines) if (line.endsWith('\r')) line.chop(1);
    return lines;
}

// 原位改写 BepInEx 插件 cfg（保留注释与行尾；已全部匹配目标值时幂等早退，不动文件、不登记还原点）
static bool patchBepInExPluginCfg(const QString &gameDir, const QString &cfg,
                                  const QList<std::pair<QString, QString>> &changes, QString *err)
{
    const bool existed = QFile::exists(cfg);
    QString eol;
    QStringList lines = cfgLines(cfg, &eol);
    bool changed = !existed;
    for (const auto &[key, value] : changes) {
        const QString section = key.section('/', 0, 0), name = key.section('/', 1);
        qsizetype begin = lines.indexOf("[" + section + "]"), at = -1, last = begin;
        for (qsizetype i = begin + 1; begin >= 0 && i < lines.size() && !lines[i].trimmed().startsWith('['); ++i) {
            const QString line = lines[i].trimmed();
            if (!line.isEmpty()) last = i;
            if (!line.startsWith('#') && line.indexOf('=') > 0 && line.left(line.indexOf('=')).trimmed() == name) at = i;
        }
        const QString entry = name + " = " + value;
        if (at >= 0) {
            const qsizetype eq = lines[at].indexOf('=');
            if (eq > 0 && lines[at].mid(eq + 1).trimmed() == value) continue;
            lines[at] = entry;
            changed = true;
        } else if (begin >= 0) {
            lines.insert(last + 1, entry);
            changed = true;
        } else {
            if (!lines.isEmpty() && !lines.last().trimmed().isEmpty()) lines << QString();
            lines << "[" + section + "]" << entry;
            changed = true;
        }
    }
    if (!changed) return true;
    if (!backupPaths(gameDir, {cfg}, err)) return false;
    QDir().mkpath(QFileInfo(cfg).absolutePath());
    QSaveFile out(cfg);
    if (out.open(QIODevice::WriteOnly) && out.write((lines.join(eol) + eol).toUtf8()) >= 0 && out.commit())
        return true;
    if (err) *err = text("无法写入 %1（%2）", "Could not write %1 (%2)").arg(QDir::toNativeSeparators(cfg), out.errorString());
    return false;
}

static bool ensureSafeRendererDemosaicCfg(const QString &gameDir, bool enabled, QString *err)
{
    const QString path = gameDir + "/BepInEx/" + QLatin1String(SAFE_RENDERER_CFG_REL);
    if (QFile::exists(path)) {
        return patchBepInExPluginCfg(gameDir, path,
                                     {{QStringLiteral("General/Enabled"), enabled ? QStringLiteral("true") : QStringLiteral("false")}},
                                     err);
    }
    if (!backupPaths(gameDir, {path}, err)) return false;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile out(path);
    if (out.open(QIODevice::WriteOnly) && out.write(defaultSafeRendererCfg(enabled)) >= 0 && out.commit())
        return true;
    if (err) *err = text("无法写入 %1（%2）", "Could not write %1 (%2)").arg(QDir::toNativeSeparators(path), out.errorString());
    return false;
}

static QString readCfgValue(const QStringList &lines, const QString &section, const QString &name)
{
    const QString header = QLatin1Char('[') + section + QLatin1Char(']');
    bool inSection = false;
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
            inSection = (line == header);
            continue;
        }
        if (!inSection || line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
        const qsizetype eq = line.indexOf(QLatin1Char('='));
        if (eq > 0 && line.left(eq).trimmed() == name)
            return line.mid(eq + 1).trimmed();
    }
    return QString();
}

static bool isUntunedEikanyaStockCfg(const QString &cfgPath)
{
    QString eol;
    const QStringList lines = cfgLines(cfgPath, &eol);
    const QString switchOff = readCfgValue(lines, QStringLiteral("Advanced"), QStringLiteral("EnableMosaicSwitchOff"));
    const QString interval = readCfgValue(lines, QStringLiteral("Scan"), QStringLiteral("PeriodicScanInterval"));
    const QString reverify = readCfgValue(lines, QStringLiteral("Scan"), QStringLiteral("ReverifyProcessedRenderers"));
    bool intervalOk = false;
    const double intervalVal = interval.toDouble(&intervalOk);
    return switchOff.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0
        && intervalOk && intervalVal == 10.0
        && reverify.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
}

static bool tuneEikanyaDemosaicCfg(const QString &gameDir, QString *err)
{
    const QString path = gameDir + "/BepInEx/config/demosaic.cfg";
    if (QFile::exists(path) && !isUntunedEikanyaStockCfg(path))
        return true;
    return patchBepInExPluginCfg(gameDir, path, {
        {QStringLiteral("Advanced/EnableMosaicSwitchOff"), QStringLiteral("false")},
        {QStringLiteral("Scan/PeriodicScanInterval"), QStringLiteral("30")},
        {QStringLiteral("Scan/ReverifyProcessedRenderers"), QStringLiteral("false")},
        {QStringLiteral("Scan/WatchlistRecheckInterval"), QStringLiteral("5")}
    }, err);
}

QJsonArray demosaicConfigs(const QString &gameDir)
{
    // 只在加载时生效的键（Eikanya 的 Harmony 补丁在 Load 时装；UUD DumbType 在 Awake 建类型表），其余改了即重扫
    static const QStringList restartOnly {"Advanced/DisableMethods", "Advanced/MethodDisableKeywords", "Advanced/MethodExcludeKeywords",
                                          "Advanced/MethodPatchTargetAssemblies", "Advanced/EnableMaterialSetterHook"};
    QJsonArray modules;
    const QString root = gameDir + "/BepInEx/";
    for (const auto &[module, files] : shippedDemosaicFiles()) {
        const QString dll = files[0].isEmpty() ? QString() : root + files[0];
        const QString cfg = root + files[1];
        if ((dll.isEmpty() || !QFile::exists(dll)) && !QFile::exists(cfg)) continue;
        QJsonObject item{{"module", module}, {"guid", QFileInfo(cfg).completeBaseName()}, {"cfg", QDir::toNativeSeparators(cfg)}, {"cfgExists", QFile::exists(cfg)}};
        if (module == "Eikanya") { // v1.5.3 与 v1.6.0 的程序集版本都是 1.7.9：按 sha256 认
            const QString sha = fileSha256(dll);
            item["build"] = sha == "544e34ce1a3149bf4cd5ad89d504b6a86cc4992ae910ce7ec249ac2f20b21a09" ? "v1.6.0"
                          : sha == "dacb9d4ebb0da1a6b3d18fdca6945edd43e5b627564a6acbd123d7ea93b8b718" ? "v1.5.3" : "unknown";
        }
        // BepInEx 在每个键上方写：## 说明（可多行）/ # Setting type / # Default value / # Acceptable values 或 value range
        QJsonArray entries;
        QString section, eol;
        QJsonObject pending;
        for (const QString &raw : cfgLines(cfg, &eol)) {
            const QString line = raw.trimmed();
            if (line.startsWith("[") && line.endsWith("]")) { section = line.mid(1, line.size() - 2); pending = {}; continue; }
            if (line.startsWith("## ")) { pending["description"] = (pending.contains("description") ? pending["description"].toString() + "\n" : QString()) + line.mid(3); continue; }
            for (const auto &[prefix, field] : {std::pair{"# Setting type: ", "type"}, std::pair{"# Default value: ", "default"},
                                                std::pair{"# Acceptable values: ", "acceptable"}, std::pair{"# Acceptable value range: ", "acceptable"}})
                if (line.startsWith(prefix)) pending[field] = line.mid(int(strlen(prefix)));
            const qsizetype equals = line.indexOf('=');
            if (line.startsWith('#') || equals < 0) continue;
            pending["key"] = section + "/" + line.left(equals).trimmed();
            pending["value"] = line.mid(equals + 1).trimmed();
            pending["applies"] = module == "DumbType" || restartOnly.contains(pending["key"].toString()) ? "restart" : "live";
            entries.append(pending);
            pending = {};
        }
        item["entries"] = entries;
        modules.append(item);
    }
    return modules;
}

QString normalizeDemosaicValue(const QString &key, const QString &value)
{
    // UUD 的 setter 是 ToLower().Split('/')，不修剪也不丢空项：空项 "" 被 Contains 当成处处命中，整个场景都被隐藏
    if (key != "General/Mozaic search strings") return value;
    QStringList items;
    for (const QString &item : value.split('/')) if (!item.trimmed().isEmpty()) items << item.trimmed();
    return items.join('/');
}

bool writeDemosaicConfig(const QString &gameDir, const QString &cfg, const QList<std::pair<QString, QString>> &changes, QString *err)
{
    const bool ok = patchBepInExPluginCfg(gameDir, cfg, changes, err);
    finishRestorePoint(gameDir, QStringLiteral("去马赛克设置"), QStringLiteral("Demosaic settings"));
    return ok;
}

static bool copyPlugin(const QString &gameDir, const QString &src, const QString &dst, QString *err)
{
    if (!backupPaths(gameDir, {dst}, err)) return false;
    QDir().mkpath(QFileInfo(dst).absolutePath());
    if (QFile::copy(src, dst)) return true;
    if (err) *err = text("复制去马赛克模块失败: %1", "Copying the demosaic module failed: %1").arg(QDir::toNativeSeparators(dst));
    return false;
}

// 解压到临时目录，只复制所选 dll（zip 内 dll 平铺）
static bool copyFromZip(const QString &zip, const QStringList &names, const QString &gameDir, QString *err)
{
    QTemporaryDir tmp;
    if (!extractZip(zip, tmp.path(), err)) return false;
    for (const QString &name : names)
        if (!copyPlugin(gameDir, tmp.filePath(name), gameDir + "/BepInEx/plugins/" + name, err)) return false;
    return true;
}

bool ensureDemosaicIl2Cpp(const QString &gameDir, const QStringList &modules, QString *err)
{
    if (!modules.isEmpty() && !QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll")) { // 全不选只做清理，无需框架
        if (err) *err = text("需要先部署 BepInEx 6 IL2CPP 框架", "Install the BepInEx 6 IL2CPP framework first");
        return false;
    }
    // TEMPORARY_UPSTREAM_WORKAROUND: UUD v1.7 DumbRendererDemosaic reads renderer.material (cloning/detaching
    // materials in Naninovel/Spine/Live2D); replaced by SafeRendererDemosaic (sharedMaterials-only in UnityToolsBridge).
    const bool wantSafeRenderer = modules.contains("DumbRenderer");
    if (wantSafeRenderer && findToolFile("bridge/UnityToolsBridge-il2cpp.dll").isEmpty()) {
        if (err) *err = text("缺少 %1 Bridge 产物", "The %1 bridge build is missing").arg("IL2CPP");
        return false;
    }
    // 先取得所选模块再删旧文件：下载失败时已装模块原样保留。Eikanya 官方发布即裸 DLL，直接复制
    QString eikanya;
    if (modules.contains("Eikanya") && !obtainZip("Demosaic.IL2CPP", URL_EIKANYA_IL2CPP, &eikanya, err, ".dll")) return false;
    return removeDemosaicFiles(gameDir, modules, err)
        && (!wantSafeRenderer || ensureBridge(gameDir, true, err))
        && (modules.isEmpty() || ensureSafeRendererDemosaicCfg(gameDir, wantSafeRenderer, err))
        && (eikanya.isEmpty() || (copyPlugin(gameDir, eikanya, gameDir + "/BepInEx/plugins/Demosaic.IL2CPP.dll", err)
                                  && tuneEikanyaDemosaicCfg(gameDir, err)));
}

// 当未勾选可选 RuntimeUnityEditor (F12) 时，干净移除先前部署的 RUE 目录及散落 DLL/XML（带还原点备份），
// 让旧注入的游戏下次启动即刻消除 RUE 每帧 Update/OnGUI/FrameEndCo 开销。
static bool removeRuntimeUnityEditor(const QString &gameDir, QString *err)
{
    const QString pluginsDir = gameDir + QStringLiteral("/BepInEx/plugins");
    if (!QDir(pluginsDir).exists()) return true;

    QStringList targets;
    QSet<QString> seen;
    const QString rueDir = pluginsDir + QStringLiteral("/RuntimeUnityEditor");
    const QFileInfo rueDirFi(rueDir);
    const QString ruePrefix = QDir::cleanPath(rueDir).toLower() + QLatin1Char('/');
    if (rueDirFi.exists() || isLink(rueDirFi)) {
        targets << rueDir;
        seen.insert(QDir::cleanPath(rueDir).toLower());
    }

    QStringList tree;
    listTree(pluginsDir, &tree);
    for (const QString &path : tree) {
        const QString norm = QDir::cleanPath(path).toLower();
        if (seen.contains(norm) || norm.startsWith(ruePrefix)) continue;
        const QFileInfo fi(path);
        if (fi.isDir() && !isLink(fi)) continue;
        const QString name = fi.fileName();
        if (name.startsWith(QStringLiteral("RuntimeUnityEditor"), Qt::CaseInsensitive)
            && (name.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive)
                || name.endsWith(QStringLiteral(".xml"), Qt::CaseInsensitive)
                || name.endsWith(QStringLiteral(".pdb"), Qt::CaseInsensitive))) {
            targets << path;
            seen.insert(norm);
        }
    }
    if (targets.isEmpty()) return true;

    QStringList backupList;
    for (const QString &target : targets) {
        const QFileInfo fi(target);
        backupList << target;
        if (fi.isDir() && !isLink(fi)) {
            QStringList sub;
            listTree(target, &sub);
            backupList << sub;
        }
    }
    if (!backupPaths(gameDir, backupList, err)) return false;
    for (const QString &target : targets) {
        if (removeTree(target)) continue;
        if (err) *err = text("无法删除 %1（游戏是否仍在运行？）", "Could not delete %1 (is the game still running?)").arg(QDir::toNativeSeparators(target));
        return false;
    }
    return true;
}

bool ensureCheatSupportIl2Cpp(const QString &gameDir, QString *err, bool includeRue)
{
    if (includeRue) {
        if (!hasPluginDll(gameDir, "Bepin6.IL2CPP")) {
            if (!QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll")) {
                if (err) *err = text("需要先部署 BepInEx 6 IL2CPP 框架", "Install the BepInEx 6 IL2CPP framework first");
                return false;
            }
            QString zip;
            if (!obtainZip("RuntimeUnityEditor.Bepin6.IL2CPP_", URL_RUE_IL2CPP, &zip, err)) return false;
            if (!extractIntoGame(zip, gameDir, err)) return false; // zip 自带 BepInEx/plugins 前缀
            if (!hasPluginDll(gameDir, "Bepin6.IL2CPP")) {
                if (err) *err = text("解压完成但未找到 RuntimeUnityEditor IL2CPP", "Unpacked, but RuntimeUnityEditor IL2CPP is missing");
                return false;
            }
        }
    } else {
        if (!removeRuntimeUnityEditor(gameDir, err)) return false;
    }
    // IL2CPP chain uses the dedicated BepInEx 6 bridge; never deploy the Mono DLL.
    if (!ensureBridge(gameDir, true, err)) return false;
    return setConsoleEnabled(gameDir, false, err);
}

bool ensureBepInEx(const QString &gameDir, const QString &exePath, QString *err)
{
    const bool hasCore = QFile::exists(gameDir + "/BepInEx/core/BepInEx.dll")
                      || QFile::exists(gameDir + "/BepInEx/core/BepInEx.Core.dll"); // 5.x=BepInEx.dll, 6.x=BepInEx.Core.dll
    if (hasCore && hasDoorstopProxy(gameDir)) {
        if (isDoorstopEnabled(gameDir)) return setConsoleEnabled(gameDir, false, err);
        if (repairDoorstopEnabledOnly(gameDir, err)) return setConsoleEnabled(gameDir, false, err);
    }
    const quint16 machine = readPEMachineType(exePath); // 0/未知 → x64（Review Focus #2）
    const int idx = (machine == 0x014C) ? 1 : 0;
    QString zip;
    if (!obtainZip(QString("BepInEx_win_%1_5.4.23.6").arg(idx == 1 ? "x86" : "x64"), URL_BEPINEX[idx], &zip, err))
        return false;
    if (!extractBepInExIntoGame(zip, gameDir, err)) return false;
    if ((!QFile::exists(gameDir + "/BepInEx/core/BepInEx.dll")
         && !QFile::exists(gameDir + "/BepInEx/core/BepInEx.Core.dll"))
        || !isDoorstopEnabled(gameDir) || !hasDoorstopProxy(gameDir)) {
        if (err) *err = text("解压完成但未找到完整的 BepInEx 核心或 Doorstop 代理，zip 内容异常",
                             "Unpacked, but the BepInEx core or Doorstop proxy is incomplete; the zip looks wrong");
        return false;
    }
    return setConsoleEnabled(gameDir, false, err);
}

bool ensureXUAT(const QString &gameDir, const AppConfig &config, QString *err)
{
    const bool complete = QFile::exists(gameDir + "/BepInEx/core/XUnity.Common.dll")
        && hasPluginDll(gameDir, "ResourceRedirector")
        && QFile::exists(gameDir + "/BepInEx/config/AutoTranslatorConfig.ini");
    if (complete) {
        ensureFont(gameDir, config, nullptr);
        return configureTranslationLaunch(gameDir, config, false, err)
            && ensureBridge(gameDir, false, err);
    }
    QString xuat, rr;
    // 前缀带版本号首位：vendor 缓存里同时有 IL2CPP 包（…-BepInEx-IL2CPP-…）时不会误取（双链路严格分开）
    if (!obtainZip("XUnity.AutoTranslator-BepInEx-5", URL_XUAT, &xuat, err)) return false;
    if (!obtainZip("XUnity.ResourceRedirector-BepInEx-2", URL_RR, &rr, err)) return false;
    if (!extractIntoGame(xuat, gameDir, err)) return false;
    if (!extractIntoGame(rr, gameDir, err)) return false;
    if (!QFile::exists(gameDir + "/BepInEx/core/XUnity.Common.dll")) {
        if (err) *err = text("解压完成但未找到 XUnity.Common.dll", "Unpacked, but XUnity.Common.dll is missing");
        return false;
    }
    // 接管：让 XUAT 走本工具内置翻译代理（键名即 XUAT AutoTranslatorConfig.ini 的标准键）
    const QString ini = gameDir + "/BepInEx/config/AutoTranslatorConfig.ini";
    if (!QFile::exists(ini)) {
        if (!writeFreshXuatIni(gameDir, config, err)) return false;
    }
    // 字体：uGUI 覆盖 + TMP 中文回退（Mono/IL2CPP 共用逻辑，见 ensureFont）+ Mono Bridge（提供通用 TMP 字体回退）
    ensureFont(gameDir, config, nullptr);
    // 真并发端点插件 + ini 端点兜底切换（新装 ini 已写 anonGameToolsTranslate）
    return configureTranslationLaunch(gameDir, config, false, err)
        && ensureBridge(gameDir, false, err);
}

bool ensureDemosaic(const QString &gameDir, const QStringList &modules, QString *err)
{
    // TEMPORARY_UPSTREAM_WORKAROUND: UUD v1.7 DumbRendererDemosaic reads renderer.material (cloning/detaching
    // materials in Naninovel/Spine/Live2D); replaced by SafeRendererDemosaic (sharedMaterials-only in UnityToolsBridge).
    const bool wantSafeRenderer = modules.contains("DumbRenderer");
    QStringList dlls;
    for (const QString &module : modules)
        if (module != "DumbRenderer") dlls << module + "Demosaic.dll"; // UUD zip 内 dll 平铺
    if (wantSafeRenderer && findToolFile("bridge/UnityToolsBridge.dll").isEmpty()) {
        if (err) *err = text("缺少 %1 Bridge 产物", "The %1 bridge build is missing").arg("Mono");
        return false;
    }
    QString zip; // 先取得再删旧文件：下载失败时已装模块原样保留
    if (!dlls.isEmpty() && !obtainZip("UniversalUnityDemosaics_BepInEx5_", URL_UUD, &zip, err)) return false;
    // 有的游戏会清掉场景里的陌生对象，连 BepInEx 管理对象一起（UUD 模块挂在它上面、在 Start() 里才初始化 → 加载无错却不运行，
    // 实机：魔性の少女）。BepInEx 官方排障：「Plugins are loaded without errors but do not work afterwards」→ HideManagerGameObject = true
    // （docs.bepinex.dev/articles/user_guide/troubleshooting.html；它给管理对象设 HideAndDontSave）。只在 Mono 部署去马赛克时设
    return removeDemosaicFiles(gameDir, modules, err)
        && (dlls.isEmpty() || copyFromZip(zip, dlls, gameDir, err))
        && (!wantSafeRenderer || ensureBridge(gameDir, false, err))
        && (modules.isEmpty() || ensureSafeRendererDemosaicCfg(gameDir, wantSafeRenderer, err))
        && (modules.isEmpty() || setBepInExCfgValue(gameDir, "Chainloader", "HideManagerGameObject", "true", err));
}

bool setConsoleEnabled(const QString &gameDir, bool enabled, QString *err)
{
    return setBepInExCfgValue(gameDir, "Logging.Console", "Enabled", enabled ? "true" : "false", err);
}

bool writeConsoleEnabled(const QString &gameDir, QString *err)
{
    return setConsoleEnabled(gameDir, true, err);
}

bool configureMonoBepInExCompat(const QString &gameDir, const UnityVersion &ver,
                                bool enableHideManager, QString *err)
{
    if (enableHideManager) {
        if (!setBepInExCfgValue(gameDir, QStringLiteral("Chainloader"),
                                QStringLiteral("HideManagerGameObject"), QStringLiteral("true"), err))
            return false;
    }
    if (ver.valid() && (ver.major > 6000 || (ver.major == 6000 && ver.minor >= 6))) {
        if (!setBepInExCfgValue(gameDir, QStringLiteral("Preloader.Entrypoint"),
                                QStringLiteral("Assembly"), QStringLiteral("UnityEngine.CoreModule.dll"), err)
            || !setBepInExCfgValue(gameDir, QStringLiteral("Preloader.Entrypoint"),
                                   QStringLiteral("Type"), QStringLiteral("Camera"), err)
            || !setBepInExCfgValue(gameDir, QStringLiteral("Preloader.Entrypoint"),
                                   QStringLiteral("Method"), QStringLiteral(".cctor"), err))
            return false;
    }
    return true;
}

// BepInEx.cfg 的 [section] key = value：已是该值就不动文件（BepInEx 运行时按 CRLF 重写、键值两边带空格）；否则先登记还原点再改，
// 其余行与行尾原样；节存在无键 → 紧跟节头插入；无节 → 追加；没有文件 → 新建
static bool setBepInExCfgValue(const QString &gameDir, const QString &sectionName, const QString &key, const QString &value, QString *err)
{
    const QString path = gameDir + "/BepInEx/config/BepInEx.cfg";
    const QString entry = key + "=" + value;
    QFile f(path);
    if (!f.exists()) {
        if (!backupPaths(gameDir, {path}, err)) return false;
        QDir().mkpath(gameDir + "/BepInEx/config");
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (err) *err = f.errorString();
            return false;
        }
        f.write(QString("[%1]\n\n%2\n").arg(sectionName, entry).toUtf8());
        return true;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = f.errorString();
        return false;
    }
    const QString raw = QString::fromUtf8(f.readAll());
    f.close();
    const QString eol = raw.contains(QStringLiteral("\r\n")) ? QStringLiteral("\r\n") : QStringLiteral("\n");
    QStringList lines = raw.split(QLatin1Char('\n'));
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    for (QString &line : lines)
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);

    // 定位节内的键（兼容 "Enabled=true" / "Enabled = false" 两种真实格式）
    int section = -1, keyLine = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const QString trimmed = lines[i].trimmed();
        if (trimmed == "[" + sectionName + "]") { section = i; continue; }
        if (section >= 0 && keyLine < 0) {
            if (trimmed.startsWith("[")) break; // 进入下一节
            if (!trimmed.startsWith('#') && trimmed.contains('=') && trimmed.section('=', 0, 0).trimmed() == key) { keyLine = i; break; }
        }
    }
    if (section >= 0 && keyLine >= 0) {
        if (QString(lines[keyLine]).remove(' ').trimmed() == entry)
            return true; // 已是目标状态（BepInEx 自己写的是 CRLF）：幂等早退，不动文件、不留还原点（审查 F8）
        lines[keyLine] = entry;
    } else if (section >= 0) {
        lines.insert(section + 1, entry); // 节存在无键 → 紧跟节头插入
    } else {
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty()) lines << QString();
        lines << ("[" + sectionName + "]") << entry; // 无节 → 追加
    }
    if (!backupPaths(gameDir, {path}, err)) return false;
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err) *err = f.errorString();
        return false;
    }
    f.write((lines.join(eol) + eol).toUtf8());
    return true;
}

bool ensureCheatSupport(const QString &gameDir, QString *err, bool includeRue)
{
    if (includeRue) {
        const bool hasRue = hasPluginDll(gameDir, "RuntimeUnityEditor");
        if (!hasRue) {
            QString zip;
            if (!obtainZip("RuntimeUnityEditor.Bepin5_", URL_RUE, &zip, err)) return false;
            if (!extractIntoGame(zip, gameDir, err)) return false; // zip 自带 BepInEx/plugins 前缀
            if (!hasPluginDll(gameDir, "RuntimeUnityEditor")) {
                if (err) *err = text("解压完成但未找到 RuntimeUnityEditor", "Unpacked, but RuntimeUnityEditor is missing");
                return false;
            }
        }
    } else {
        if (!removeRuntimeUnityEditor(gameDir, err)) return false;
    }
    if (!ensureBridge(gameDir, false, err)) return false;
    return setConsoleEnabled(gameDir, false, err);
}

} // namespace deployment
