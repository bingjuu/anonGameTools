#include "Deployment.h"

#include "ConfigManager.h"
#include "ConsolePresentation.h"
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
#include <QTimer>
#include <QEventLoop>
#include <QRegularExpression>

namespace deployment {

static int g_language = 1; // 错误文案语言，随启动页切换
void setLanguage(int language) { g_language = language; }
static QString text(const char *chinese, const char *english) { return consoleui::text(g_language, chinese, english); }

// —— 版本锚定的官方下载直链（仅直连官方发布地址，不走任何镜像；vendor 缺失时的网络回退）——
static const char *URL_BEPINEX[] = {
    "https://github.com/BepInEx/BepInEx/releases/download/v5.4.23.5/BepInEx_win_x64_5.4.23.5.zip",
    "https://github.com/BepInEx/BepInEx/releases/download/v5.4.23.5/BepInEx_win_x86_5.4.23.5.zip"};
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
static const char *URL_UUD_IL2CPP =
    "https://github.com/ManlyMarco/UniversalUnityDemosaics/releases/download/v1.7/UniversalUnityDemosaics_BepInEx6_IL2CPP_net6_v1.7.zip";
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
static QDir vendorDir()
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
    const QDir d(gameDir);
    for (const QFileInfo &di : d.entryInfoList(QStringList() << "*_Data", QDir::Dirs))
        if (QDir(di.absoluteFilePath()).exists("il2cpp_data")) return true;
    return false;
}

bool isPureAscii(const QString &s)
{
    for (const QChar c : s)
        if (c.unicode() > 127) return false;
    return true;
}

QString versionString(const QString &exePath, const QString &field)
{
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(exePath);
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(reinterpret_cast<const wchar_t *>(native.utf16()), &handle);
    if (!size) return QString();
    QByteArray data(int(size), 0);
    if (!GetFileVersionInfoW(reinterpret_cast<const wchar_t *>(native.utf16()), 0, size, data.data())) return QString();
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
    if (isPureAscii(exePath)) return exePath;
#ifdef Q_OS_WIN
    // junction 目录联接：整个游戏目录原样映射到卷根的纯 ASCII 路径——exe 文件名
    // 与全部按名字的相对查找（<exe名>_Data、BepInEx/、UnityPlayer.dll 等）保持
    // 原名不变。不用 8.3 短路径：它会把 exe 文件名截断成 XXXXXX~1，导致 Unity
    // 找不到数据目录而报 "Data folder not found"
    QFileInfo linkFi(exePath);
    QString volume = QDir(linkFi.absolutePath()).absolutePath().left(3); // 形如 "E:/"
    if (!volume.contains(':')) volume = "C:/";
    const QString linkRoot = volume + "anonGameTools_links";
    if (!QDir().mkpath(linkRoot)) {
        if (err) *err = text("无法创建联接目录 %1", "Could not create the junction folder %1").arg(linkRoot);
        return QString();
    }
    const QString linkPath = linkRoot + "/g" + QString::number(qHash(exePath), 36);
    if (!QFileInfo(linkPath).exists()) {
        if (QProcess::execute("cmd", QStringList() << "/c" << "mklink" << "/J"
                              << QDir::toNativeSeparators(linkPath)
                              << QDir::toNativeSeparators(QFileInfo(exePath).absolutePath())) != 0) {
            if (err) *err = text("创建 ASCII 联接目录失败（mklink /J）", "Could not create the ASCII junction (mklink /J)");
            return QString();
        }
    }
    return linkPath + "/" + QFileInfo(exePath).fileName();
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

// —— 部署状态检测（判定条件与各 ensure* 的幂等短路完全一致）——

bool isBepInExDeployed(const QString &gameDir)
{
    return QFile::exists(gameDir + "/BepInEx/core/BepInEx.dll")                // 5.x Mono
        || QFile::exists(gameDir + "/BepInEx/core/BepInEx.Core.dll")           // 6.x Mono
        || QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll");  // 6.x IL2CPP
}

bool isXuatDeployed(const QString &gameDir)
{
    return QFile::exists(gameDir + "/BepInEx/core/XUnity.Common.dll")
        && hasPluginDll(gameDir, "ResourceRedirector")
        && QFile::exists(gameDir + "/BepInEx/config/AutoTranslatorConfig.ini");
}

bool isDemosaicDeployed(const QString &gameDir)
{
    return hasPluginDll(gameDir, "Demosaic");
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
    return hasMain && (il2cpp ? v.endsWith("-be.788") : v.startsWith("5.4.")) ? Install::Compatible : Install::Incompatible;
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
        for (const char *name : {"BepInEx", "winhttp.dll", "doorstop_config.ini", ".doorstop_version", "changelog.txt"})
            targets << game.filePath(name);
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

bool chainloaderSucceeded(const QString &gameDir)
{
    for (const QString &name : { QStringLiteral("LogOutput.log"), QStringLiteral("LogOutput.txt") }) {
        QFile f(gameDir + "/BepInEx/" + name);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const bool ok = f.readAll().contains("Chainloader startup complete");
        f.close();
        if (ok) return true;
    }
    return false;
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
        if (line.contains("Removing mozaic material") || line.contains("Disabling mozaic renderer") || line.contains("Replacing shared material")) {
            ++scan.removed;
            qsizetype at = 0; // 路径 = "from renderer " 之后，否则 "material " / "renderer " 之后
            for (const QByteArray &marker : {QByteArray("from renderer "), QByteArray("material "), QByteArray("renderer ")})
                if (const qsizetype i = line.indexOf(marker); i >= 0) { at = i + marker.size(); break; }
            scan.lastPaths << QString::fromUtf8(line.mid(at)).trimmed();
            if (scan.lastPaths.size() > 3) scan.lastPaths.removeFirst();
        } else if (line.contains("Demosaic") && line.contains("Loading [")) {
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

bool ensureFont(const QString &gameDir, const AppConfig &config, QString *err)
{
    QString fontSrc = findToolFile("fonts/MapleMono-NF-CN-Regular.ttf");
    if (fontSrc.isEmpty()) fontSrc = findToolFile("MapleMono-NF-CN-Regular.ttf"); // 1.0.0 包放在包根目录（在线更新前的旧布局）
    // 用户选的字体（默认内置 Maple）
    const QString want = config.font_name.isEmpty() ? QStringLiteral("Maple Mono NF CN") : config.font_name;
    // 找不到内置 ttf 只跳过复制与安装，照样写下面的字体键（机器字体兜底）；否则两个键全空，TMP 中文全是 □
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

    // 字体名必须取 Unity 能枚举到的（机器级）：
    // 指定 Maple → 机器级有就用，没有则按 YaHei/SimHei/Noto/DengXian 兜底；
    // 用户显式选了机器字体 → 原样使用
    const QString chosen = (want == QStringLiteral("Maple Mono NF CN"))
                               ? pickMachineFontName("C:/Windows/Fonts")
                               : want;
    const bool ini1 = setXuatIniValue(gameDir, "Behaviour", "OverrideFont", chosen, err);
    const bool ini2 = setXuatIniValue(gameDir, "Behaviour", "FallbackFontTextMeshPro", chosen, err);
    return ini1 && ini2;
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

bool ensureBepInExIl2Cpp(const QString &gameDir, const QString &exePath, QString *err)
{
    if (QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll")) // 6.x IL2CPP 主模块
        return true;
    const quint16 machine = readPEMachineType(exePath); // 0/未知 → x64
    const int idx = (machine == 0x014C) ? 1 : 0;
    QString zip;
    if (!obtainZip(QString("BepInEx-Unity.IL2CPP-win-%1-").arg(idx == 1 ? "x86" : "x64"),
                   URL_BEPINEX_IL2CPP[idx], &zip, err))
        return false;
    if (!extractIntoGame(zip, gameDir, err)) return false;
    if (!QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll")) {
        if (err) *err = text("解压完成但未找到 BepInEx 6 IL2CPP 主模块", "Unpacked, but the BepInEx 6 IL2CPP core module is missing");
        return false;
    }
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

bool ensureXUATIl2Cpp(const QString &gameDir, const AppConfig &config, QString *err)
{
    const bool complete = QFile::exists(gameDir + "/BepInEx/core/XUnity.Common.dll")
        && hasPluginDll(gameDir, "BepInEx-IL2CPP")
        && QFile::exists(gameDir + "/BepInEx/config/AutoTranslatorConfig.ini");
    if (complete) {
        ensureFont(gameDir, config, nullptr);
        return configureTranslationLaunch(gameDir, config, true, err);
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
        if (!backupPaths(gameDir, {ini}, err)) return false;
        QDir().mkpath(gameDir + "/BepInEx/config");
        QFile f(ini);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (err) *err = f.errorString();
            return false;
        }
        f.write(QString("[General]\nMaxConcurrentTranslations=%1\nMaxTranslationsPerRequest=%2\n\n[Service]\nEndpoint=%3\nFallbackEndpoint=\n\n[Custom]\nUrl=http://127.0.0.1:6800\n")
                    .arg(config.max_concurrency)
                    .arg(config.max_batch_lines)
                    .arg("anonGameToolsTranslate").toUtf8());
    } else {
        // 已有 ini（旧模板建的）可能缺并发键，补齐防串行
        setXuatIniValue(gameDir, "General", "MaxConcurrentTranslations",
                        QString::number(config.max_concurrency), nullptr);
        setXuatIniValue(gameDir, "General", "MaxTranslationsPerRequest",
                        QString::number(config.max_batch_lines), nullptr);
    }
    // TMP 中文字体回退（IL2CPP 游戏同样可能用 TMP 渲染中文）
    ensureFont(gameDir, config, nullptr);
    // IL2CPP 变体端点插件部署成功才切端点
    return configureTranslationLaunch(gameDir, config, true, err);
}

QStringList demosaicModules(bool il2cpp)
{
    if (il2cpp) return {"DumbRenderer", "Eikanya"};
    return {"DumbRenderer", "CombinedMesh", "MaterialReplace", "ShaderReplace", "DumbType", "CubismModel"};
}

QStringList defaultDemosaicModules(bool il2cpp)
{
    if (il2cpp) return {"DumbRenderer"};
    return {"DumbRenderer", "CombinedMesh"};
}

// 全新安装第一步：只删本工具发放的确切文件——UUD 各模块 DLL（Mono 平铺 / IL2CPP net6）、Eikanya，
// 以及它们按插件 GUID 生成的 cfg（manlymarco.<模块>Demosaic / DumbRendererDemosaicPlugin / Eikanya 的 GUID「demosaic」）；
// 仍选着的模块的 cfg 保留（游戏运行时生成、用户可能调过；删了下次运行又生成，相同的重启就不再是改动）。
// 用户自己的同类插件不动。删前先备份；被占用（游戏仍在运行）即报错
// 本工具发放的去马赛克模块 → {插件 DLL, cfg}（BepInEx/ 下的相对路径；cfg 名 = 插件 GUID）
static QList<std::pair<QString, QStringList>> shippedDemosaicFiles()
{
    QList<std::pair<QString, QStringList>> shipped {{"DumbRenderer", {"plugins/DumbRendererDemosaic_Il2Cpp_net6.dll", "config/DumbRendererDemosaicPlugin.cfg"}},
                                                    {"Eikanya", {"plugins/Demosaic.IL2CPP.dll", "config/demosaic.cfg"}}};
    for (const QString &module : demosaicModules(false))
        shipped.append({module, {"plugins/" + module + "Demosaic.dll", "config/manlymarco." + module + "Demosaic.cfg"}});
    return shipped;
}

static bool removeDemosaicFiles(const QString &gameDir, const QStringList &modules, QString *err)
{
    QStringList present;
    for (const auto &[module, files] : shippedDemosaicFiles())
        for (const QString &file : files)
            if (!(file.startsWith("config/") && modules.contains(module)) && QFile::exists(gameDir + "/BepInEx/" + file))
                present << gameDir + "/BepInEx/" + file;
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
    if (lines.last().isEmpty()) lines.removeLast();
    for (QString &line : lines) if (line.endsWith('\r')) line.chop(1);
    return lines;
}

QJsonArray demosaicConfigs(const QString &gameDir)
{
    // 只在加载时生效的键（Eikanya 的 Harmony 补丁在 Load 时装；UUD DumbType 在 Awake 建类型表），其余改了即重扫
    static const QStringList restartOnly {"Advanced/DisableMethods", "Advanced/MethodDisableKeywords", "Advanced/MethodExcludeKeywords",
                                          "Advanced/MethodPatchTargetAssemblies", "Advanced/EnableMaterialSetterHook"};
    QJsonArray modules;
    const QString root = gameDir + "/BepInEx/";
    for (const auto &[module, files] : shippedDemosaicFiles()) {
        const QString cfg = root + files[1];
        if (!QFile::exists(root + files[0]) && !QFile::exists(cfg)) continue;
        QJsonObject item{{"module", module}, {"guid", QFileInfo(cfg).completeBaseName()}, {"cfg", QDir::toNativeSeparators(cfg)}, {"cfgExists", QFile::exists(cfg)}};
        if (module == "Eikanya") { // v1.5.3 与 v1.6.0 的程序集版本都是 1.7.9：按 sha256 认
            const QString sha = fileSha256(root + files[0]);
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
    if (!backupPaths(gameDir, {cfg}, err)) return false; // 还原点「去马赛克设置」：还原到它之前 = 改之前的 cfg（原来没有就删掉）
    QString eol;
    QStringList lines = cfgLines(cfg, &eol);
    for (const auto &[key, value] : changes) {
        const QString section = key.section('/', 0, 0), name = key.section('/', 1);
        qsizetype begin = lines.indexOf("[" + section + "]"), at = -1, last = begin;
        for (qsizetype i = begin + 1; begin >= 0 && i < lines.size() && !lines[i].trimmed().startsWith('['); ++i) {
            const QString line = lines[i].trimmed();
            if (!line.isEmpty()) last = i;
            if (!line.startsWith('#') && line.indexOf('=') > 0 && line.left(line.indexOf('=')).trimmed() == name) at = i;
        }
        const QString entry = name + " = " + value;
        if (at >= 0) lines[at] = entry;                      // 只换值这一行，说明注释原样
        else if (begin >= 0) lines.insert(last + 1, entry);  // 节里没有这个键：接在该节最后一行后
        else lines << "[" + section + "]" << entry;          // 没有这个节：追加到文件末尾
    }
    QDir().mkpath(QFileInfo(cfg).absolutePath());
    QSaveFile out(cfg);
    const bool ok = out.open(QIODevice::WriteOnly) && out.write((lines.join(eol) + eol).toUtf8()) >= 0 && out.commit();
    finishRestorePoint(gameDir, QStringLiteral("去马赛克设置"), QStringLiteral("Demosaic settings"));
    if (!ok && err) *err = text("无法写入 %1（%2）", "Could not write %1 (%2)").arg(QDir::toNativeSeparators(cfg), out.errorString());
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
    // 先取得所选模块再删旧文件：下载失败时已装模块原样保留。Eikanya 官方发布即裸 DLL，直接复制
    QString uud, eikanya;
    if (modules.contains("DumbRenderer") && !obtainZip("UniversalUnityDemosaics_BepInEx6_IL2CPP_net6_", URL_UUD_IL2CPP, &uud, err)) return false;
    if (modules.contains("Eikanya") && !obtainZip("Demosaic.IL2CPP", URL_EIKANYA_IL2CPP, &eikanya, err, ".dll")) return false;
    return removeDemosaicFiles(gameDir, modules, err)
        && (uud.isEmpty() || copyFromZip(uud, {"DumbRendererDemosaic_Il2Cpp_net6.dll"}, gameDir, err))
        && (eikanya.isEmpty() || copyPlugin(gameDir, eikanya, gameDir + "/BepInEx/plugins/Demosaic.IL2CPP.dll", err));
}

bool ensureCheatSupportIl2Cpp(const QString &gameDir, QString *err)
{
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
    // IL2CPP chain uses the dedicated BepInEx 6 bridge; never deploy the Mono DLL.
    if (!ensureBridge(gameDir, true, err)) return false;
    return writeConsoleEnabled(gameDir, err);
}

bool ensureBepInEx(const QString &gameDir, const QString &exePath, QString *err)
{
    if (QFile::exists(gameDir + "/BepInEx/core/BepInEx.dll")
        || QFile::exists(gameDir + "/BepInEx/core/BepInEx.Core.dll")) // 5.x=BepInEx.dll, 6.x=BepInEx.Core.dll
        return true;
    const quint16 machine = readPEMachineType(exePath); // 0/未知 → x64（Review Focus #2）
    const int idx = (machine == 0x014C) ? 1 : 0;
    QString zip;
    if (!obtainZip(QString("BepInEx_win_%1_").arg(idx == 1 ? "x86" : "x64"), URL_BEPINEX[idx], &zip, err))
        return false;
    if (!extractIntoGame(zip, gameDir, err)) return false;
    if (!QFile::exists(gameDir + "/BepInEx/core/BepInEx.dll")
        && !QFile::exists(gameDir + "/BepInEx/core/BepInEx.Core.dll")) {
        if (err) *err = text("解压完成但未找到 BepInEx 核心，zip 内容异常", "Unpacked, but the BepInEx core is missing; the zip looks wrong");
        return false;
    }
    return true;
}

bool ensureXUAT(const QString &gameDir, const AppConfig &config, QString *err)
{
    const bool complete = QFile::exists(gameDir + "/BepInEx/core/XUnity.Common.dll")
        && hasPluginDll(gameDir, "ResourceRedirector")
        && QFile::exists(gameDir + "/BepInEx/config/AutoTranslatorConfig.ini");
    if (complete) {
        ensureFont(gameDir, config, nullptr);
        return configureTranslationLaunch(gameDir, config, false, err);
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
        if (!backupPaths(gameDir, {ini}, err)) return false;
        QDir().mkpath(gameDir + "/BepInEx/config");
        QFile f(ini);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (err) *err = f.errorString();
            return false;
        }
        f.write(QString("[General]\nMaxConcurrentTranslations=%1\nMaxTranslationsPerRequest=%2\n\n[Service]\nEndpoint=%3\nFallbackEndpoint=\n\n[Custom]\nUrl=http://127.0.0.1:6800\n")
                    .arg(config.max_concurrency)
                    .arg(config.max_batch_lines)
                    .arg("anonGameToolsTranslate").toUtf8());
    }
    // 字体：uGUI 覆盖 + TMP 中文回退（Mono/IL2CPP 共用逻辑，见 ensureFont）
    ensureFont(gameDir, config, nullptr);
    // 真并发端点插件 + ini 端点兜底切换（新装 ini 已写 anonGameToolsTranslate）
    return configureTranslationLaunch(gameDir, config, false, err);
}

static bool setBepInExCfgValue(const QString &gameDir, const QString &sectionName, const QString &key, const QString &value, QString *err);

bool ensureDemosaic(const QString &gameDir, const QStringList &modules, QString *err)
{
    QStringList dlls;
    for (const QString &module : modules) dlls << module + "Demosaic.dll"; // UUD zip 内 dll 平铺
    QString zip; // 先取得再删旧文件：下载失败时已装模块原样保留
    if (!dlls.isEmpty() && !obtainZip("UniversalUnityDemosaics_BepInEx5_", URL_UUD, &zip, err)) return false;
    // 有的游戏会清掉场景里的陌生对象，连 BepInEx 管理对象一起（UUD 模块挂在它上面、在 Start() 里才初始化 → 加载无错却不运行，
    // 实机：魔性の少女）。BepInEx 官方排障：「Plugins are loaded without errors but do not work afterwards」→ HideManagerGameObject = true
    // （docs.bepinex.dev/articles/user_guide/troubleshooting.html；它给管理对象设 HideAndDontSave）。只在 Mono 部署去马赛克时设
    return removeDemosaicFiles(gameDir, modules, err) && (dlls.isEmpty() || copyFromZip(zip, dlls, gameDir, err))
        && (dlls.isEmpty() || setBepInExCfgValue(gameDir, "Chainloader", "HideManagerGameObject", "true", err));
}

bool writeConsoleEnabled(const QString &gameDir, QString *err)
{
    return setBepInExCfgValue(gameDir, "Logging.Console", "Enabled", "true", err);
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
    QStringList lines = QString::fromUtf8(f.readAll()).split("\n");
    f.close();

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
        lines[keyLine] = entry + (lines[keyLine].endsWith('\r') ? "\r" : ""); // 行尾不变
    } else if (section >= 0) {
        lines.insert(section + 1, entry + (lines[section].endsWith('\r') ? "\r" : "")); // 节存在无键 → 紧跟节头插入
    } else {
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty()) lines << "";
        lines << "[" + sectionName + "]" << entry; // 无节 → 追加
    }
    if (!backupPaths(gameDir, {path}, err)) return false;
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err) *err = f.errorString();
        return false;
    }
    f.write(lines.join("\n").toUtf8());
    return true;
}

bool ensureCheatSupport(const QString &gameDir, QString *err)
{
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
    if (!ensureBridge(gameDir, false, err)) return false;
    return writeConsoleEnabled(gameDir, err);
}

} // namespace deployment
