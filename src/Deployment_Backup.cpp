#include "Deployment.h"
#include "DeploymentInternal.h"

#include "LogManager.h"
#include <QCoreApplication>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

namespace deployment {
namespace detail {

// NTFS 目录联接 / 符号链接：遍历与删除都只当叶子，不进入（目标可能在游戏目录外）
bool isLink(const QFileInfo &fi) { return fi.isSymLink() || fi.isJunction(); }

// 递归列出 dir 下全部条目（含隐藏/系统文件）；链接只列自身
void listTree(const QString &dir, QStringList *out)
{
    for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        *out << fi.absoluteFilePath();
        if (fi.isDir() && !isLink(fi)) listTree(fi.absoluteFilePath(), out);
    }
}

// 删除文件或整棵目录：链接只删链接本身，只读属性先去掉
bool removeTree(const QString &path)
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

bool hasSafeRelativeSegments(const QString &rel)
{
    if (rel.isEmpty() || rel.startsWith(QLatin1Char('/')) || QDir::isAbsolutePath(rel))
        return false;
    for (const QChar ch : rel) {
        const ushort u = ch.unicode();
        if (u < 0x20 || u == 0x7F || ch == QLatin1Char('\\') || ch == QLatin1Char(':'))
            return false;
    }
    const QStringList parts = rel.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    for (const QString &part : parts) {
        if (part == QLatin1String(".."))
            return false;
    }
    return true;
}

// 相对游戏目录的路径（清单键、zip 条目）：绝对路径、特殊字符或用 .. 走出游戏目录的一律不认
bool insideGame(const QString &rel)
{
    if (!hasSafeRelativeSegments(rel))
        return false;
    const QString clean = QDir::cleanPath(rel);
    return !clean.isEmpty() && clean != QLatin1String(".") && clean != QLatin1String("..")
        && !clean.startsWith(QLatin1String("../"));
}

// 文件内容的 sha256（十六进制）；读不了为空
QString fileSha256(const QString &path)
{
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return file.open(QIODevice::ReadOnly) && hash.addData(&file) ? QString::fromLatin1(hash.result().toHex()) : QString();
}

} // namespace detail

bool isSafeArchiveEntry(const QString &entry)
{
    QString s = entry;
    if (s.endsWith(QLatin1Char('\r')))
        s.chop(1);
    if (!detail::hasSafeRelativeSegments(s))
        return false;
    while (s.startsWith(QLatin1String("./")))
        s.remove(0, 2);
    if (s.isEmpty() || s == QLatin1String("."))
        return true;
    return detail::insideGame(s);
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
    const QString message = detail::text("备份清单损坏或读不出：%1（备份已原样保留，本次没有改动游戏）",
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
        if (!detail::removeTree(store + "/manifest.json")) {
            if (err) *err = detail::text("备份失败：%1", "Backup failed: %1").arg(QDir::toNativeSeparators(store + "/manifest.json"));
            return false;
        }
        detail::removeTree(store); // 清单已删：剩下的 blob 不再被引用，删不净也不影响正确性
        return true;
    }
    manifest.remove("installed");
    manifest.remove("originals");
    manifest["points"] = points;
    QDir().mkpath(store);
    QSaveFile out(store + "/manifest.json");
    if (out.open(QIODevice::WriteOnly) && out.write(QJsonDocument(manifest).toJson()) >= 0 && out.commit()) return true;
    if (err) *err = detail::text("备份失败：%1", "Backup failed: %1").arg(out.errorString());
    return false;
}

// 删掉没有任何还原点引用的 blob
static void collectBlobs(const QString &store, const QJsonArray &points)
{
    QSet<QString> used;
    for (const QJsonValue &point : points)
        for (const QJsonValue &blob : point["originals"].toObject()) used.insert(blob.toString());
    for (const QString &name : QDir(store + "/blobs").entryList(QDir::Files))
        if (!used.contains(name)) detail::removeTree(store + "/blobs/" + name);
    QDir().rmdir(store + "/blobs"); // 空了就不留空目录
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
            if (detail::isDoorstopDll(p)) targets << p;
        }
        if (isIl2CppGame(gameDir)) targets << game.filePath("dotnet") << game.filePath("mono"); // BepInEx 6 自带的运行时（新 dotnet / 旧 mono）
    } else { // XUAT（含 ResourceRedirector、XUnity.Common）：core/plugins 顶层的 XUnity.* 与 plugins 里任意层的 XUnity.* 文件，加它的 ini
        for (const char *dir : {"BepInEx/core", "BepInEx/plugins"})
            for (const QFileInfo &fi : QDir(game.filePath(dir)).entryInfoList({"XUnity.*", "README (AutoTranslator).md"}, QDir::AllEntries | QDir::NoDotAndDotDot))
                targets << fi.absoluteFilePath();
        QStringList nested;
        detail::listTree(game.filePath("BepInEx/plugins"), &nested);
        for (const QString &path : nested)
            if (const QFileInfo fi(path); fi.isFile() && !detail::isLink(fi) && fi.fileName().startsWith("XUnity.")) targets << path;
        targets << game.filePath("BepInEx/config/AutoTranslatorConfig.ini");
    }
    // 运行时可再生的内容不备份（删掉后 BepInEx 下次启动自己重建）：IL2CPP interop / 旧版 unhollowed、
    // 下载的 Unity 基础库 unity-libs、程序集缓存 cache、日志 LogOutput.*
    static const QRegularExpression regenerable(R"(^BepInEx/(interop|unhollowed|unity-libs|cache)(/|$)|^BepInEx/LogOutput[^/]*$)",
                                                QRegularExpression::CaseInsensitiveOption);
    QStringList paths;
    for (const QString &target : targets) {
        const QFileInfo fi(target);
        if (!fi.exists() && !detail::isLink(fi)) continue;
        paths << target;
        if (!fi.isDir() || detail::isLink(fi)) continue;
        QStringList tree;
        detail::listTree(target, &tree);
        for (const QString &path : tree)
            if (!regenerable.match(game.relativeFilePath(path)).hasMatch()) paths << path;
    }
    if (!backupPaths(gameDir, paths, err)) return false;
    for (const QString &target : targets) {
        if (detail::removeTree(target)) continue;
        if (err) *err = detail::text("无法删除 %1（游戏是否仍在运行？）", "Could not delete %1 (is the game still running?)").arg(QDir::toNativeSeparators(target));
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
        if (!detail::insideGame(rel) || detail::isLink(fi)) { // 出游戏目录的路径不登记；链接不复制目标内容（删除时只删链接本身）
            LogManager::instance().addLog(detail::text("备份跳过：%1", "Backup skipped: %1").arg(QDir::toNativeSeparators(path)));
            continue;
        }
        const QString key = rel + (fi.isDir() || path.endsWith('/') ? "/" : "");
        if (!fi.isDir()) detail::removeTree(path + ".unitytools-restore"); // 还原中途崩溃留下的临时副本
        if (installed.contains(key) || originals.contains(key)) continue;
        if (fi.isDir()) { originals.insert(key, QString()); continue; }
        if (!fi.exists()) { // 新建：连同尚不存在的上级目录记为本工具安装
            installed.insert(key, true);
            for (QString up = QFileInfo(rel).path(); up != "." && !game.exists(up); up = QFileInfo(up).path())
                installed.insert(up + "/", true);
            continue;
        }
        // blob 先写 .partial 再改名：崩溃不会在最终名下留半截文件；已有同名 blob 内容对得上才复用（更早崩溃留下的半截不算）
        const QString sha = detail::fileSha256(path);
        const QString blob = store + "/blobs/" + sha, partial = blob + ".partial";
        const bool stored = !sha.isEmpty() && detail::fileSha256(blob) == sha;
        if (sha.isEmpty() || (!stored && !(QDir().mkpath(store + "/blobs") && detail::removeTree(partial) && QFile::copy(path, partial)
                                           && detail::removeTree(blob) && QFile::rename(partial, blob)))) {
            if (err) *err = detail::text("备份失败：%1", "Backup failed: %1").arg(QDir::toNativeSeparators(path));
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
        if (const QFileInfo fi(game.filePath(key)); !fi.exists() && !detail::isLink(fi)) installed.remove(key);
    for (const QString &key : originals.keys()) { // 当时的目录还在 / 文件内容没变：没变
        const QFileInfo fi(game.filePath(key));
        const QString blob = originals[key].toString();
        if (!detail::isLink(fi) && (blob.isEmpty() ? fi.isDir() : fi.isFile() && detail::fileSha256(fi.filePath()) == blob)) originals.remove(key);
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
        if (!it.key().endsWith('/') || !detail::insideGame(it.key())) continue;
        QStringList tree;
        detail::listTree(game.filePath(it.key()), &tree);
        for (const QString &path : tree)
            if (const QFileInfo fi(path); (!fi.isDir() || detail::isLink(fi)) && !installed.contains(game.relativeFilePath(path)))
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
        if (err) *err = detail::text("该游戏没有备份", "There is no backup for this game");
        return false;
    }
    if (earlier) *earlier = manifest["earlier"].toBool();
    const QDir game(gameDir);
    const auto outside = [](const QString &key) {
        if (detail::insideGame(key)) return false;
        LogManager::instance().addLog(detail::text("还原跳过游戏目录外的路径：%1", "Restore skipped a path outside the game folder: %1").arg(key));
        return true;
    };
    QJsonArray points = pointsOf(manifest, store);
    while (points.size() > point) { // 从最新的点倒序撤销到 point
        const QJsonValue undo = points.last();
        QStringList failed;
        const QJsonObject installed = undo["installed"].toObject();
        for (auto it = installed.begin(); it != installed.end(); ++it) // 先删该点装的（新建目录整个删；链接只删自身）
            if (!outside(it.key()) && !detail::removeTree(game.filePath(it.key()))) failed << game.filePath(it.key());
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
            const bool ready = detail::removeTree(temp) && QFile::copy(store + "/blobs/" + blob, temp)
                && detail::fileSha256(temp) == blob // 备份内容坏了（如被清零）：不替换
                && (!(target.isDir() || detail::isLink(target)) || detail::removeTree(path)); // 现在是目录/链接：副本备好后才删
            if (ready && target.exists()) QFile::setPermissions(path, target.permissions() | QFileDevice::WriteOwner); // 只读也能被替换
            if (ready && MoveFileExW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(temp).utf16()),
                                     reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()),
                                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) continue;
            detail::removeTree(temp);
            failed << path;
        }
        if (!failed.isEmpty()) { // 这个点留在清单里（重来时整点重做，各步可重复），更早的点不动
            if (err) *err = detail::text("还原未完成：%1（游戏是否仍在运行？）", "Restore incomplete: %1 (is the game still running?)").arg(QDir::toNativeSeparators(failed.first()));
            return false;
        }
        points.removeLast();
        if (!writePoints(store, manifest, points, err)) return false; // 撤销完一个点就记下：中断后从下一个点接着做
    }
    collectBlobs(store, points);
    return true;
}

} // namespace deployment
