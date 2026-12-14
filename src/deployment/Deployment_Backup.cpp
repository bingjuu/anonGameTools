#include "deployment/Deployment.h"
#include "detail/DeploymentInternal.h"

#include "foundation/AppPaths.h"
#include "foundation/BackupStore.h"
#include "foundation/SafeFs.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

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
    if (rel.contains(QLatin1Char('\\')))
        return false;
    if (rel == QLatin1String(".") || rel == QLatin1String("./"))
        return true;
    return agt::fs::isSafeRelativePath(rel);
}

// 相对游戏目录的路径（清单键、zip 条目）：绝对路径、特殊字符或用 .. 走出游戏目录的一律不认
bool insideGame(const QString &rel)
{
    if (rel.contains(QLatin1Char('\\')))
        return false;
    return agt::fs::isSafeRelativePath(rel);
}

// 文件内容的 sha256（十六进制）；读不了为空
QString fileSha256(const QString &path)
{
    return agt::fs::fileSha256(path);
}

} // namespace detail

bool isSafeArchiveEntry(const QString &entry)
{
    QString s = entry;
    if (s.endsWith(QLatin1Char('\r')))
        s.chop(1);
    if (s.contains(QLatin1Char('\\')))
        return false;
    if (s == QLatin1String(".") || s == QLatin1String("./"))
        return true;
    return agt::fs::isSafeRelativePath(s);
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

QString backupDir(const QString &gameDir)
{
    return agt::backup::backupDir(gameDir);
}

bool backupPaths(const QString &gameDir, const QStringList &paths, QString *err)
{
    return agt::backup::backupPaths(gameDir, paths, err);
}

bool backupBatch(const QString &gameDir, const QStringList &paths, QString *err, BackupBatchStats *statsOut)
{
    return agt::backup::backupBatch(gameDir, paths, err, statsOut);
}

void finishRestorePoint(const QString &gameDir, const QString &chinese, const QString &english)
{
    agt::backup::finishRestorePoint(gameDir, chinese, english);
}

QJsonArray restorePoints(const QString &gameDir, QString *err)
{
    return agt::backup::restorePoints(gameDir, err);
}

int filesAddedSinceInjection(const QString &gameDir, int point)
{
    return agt::backup::filesAddedSinceInjection(gameDir, point);
}

bool restoreBackup(const QString &gameDir, QString *err, bool *earlier, int point)
{
    return agt::backup::restoreBackup(gameDir, err, earlier, point);
}

} // namespace deployment
