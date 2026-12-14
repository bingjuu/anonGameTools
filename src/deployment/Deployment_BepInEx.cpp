#include "deployment/Deployment.h"
#include "detail/DeploymentInternal.h"

#include "foundation/ConfigManager.h"
#include "foundation/SafeFs.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QVersionNumber>
#include <memory>
#include <string>

namespace deployment {

namespace {

#ifdef Q_OS_WIN
bool writeWin32FontRegistryValue(HKEY rootKey, const QString &valueName, const QString &nativePath)
{
    static constexpr wchar_t kFontsSubKey[] = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Fonts";
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(rootKey, kFontsSubKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const auto nameW = reinterpret_cast<LPCWSTR>(valueName.utf16());
    const auto valW = reinterpret_cast<LPCWSTR>(nativePath.utf16());

    DWORD type = 0;
    DWORD cbData = 0;
    bool alreadyMatches = false;
    if (RegQueryValueExW(hKey, nameW, nullptr, &type, nullptr, &cbData) == ERROR_SUCCESS
        && (type == REG_SZ || type == REG_EXPAND_SZ) && cbData >= sizeof(wchar_t)) {
        std::wstring existing(cbData / sizeof(wchar_t), L'\0');
        if (RegQueryValueExW(hKey, nameW, nullptr, &type,
                             reinterpret_cast<LPBYTE>(existing.data()), &cbData) == ERROR_SUCCESS) {
            while (!existing.empty() && existing.back() == L'\0')
                existing.pop_back();
            alreadyMatches = (QString::fromWCharArray(existing.c_str(), int(existing.size())) == nativePath);
        }
    }

    bool ok = true;
    if (!alreadyMatches) {
        const DWORD bytes = static_cast<DWORD>((nativePath.size() + 1) * sizeof(wchar_t));
        ok = (RegSetValueExW(hKey, nameW, 0, REG_SZ,
                             reinterpret_cast<const BYTE *>(valW), bytes) == ERROR_SUCCESS);
    }
    RegCloseKey(hKey);
    return ok;
}
#endif

} // namespace

// Task C: 内置字体部署（复制 + 安装 + ini 写字体键；均幂等）
bool installFontMachineWide()
{
    QString fontSrc = findToolFile("fonts/MapleMono-NF-CN-Regular.ttf");
    if (fontSrc.isEmpty()) fontSrc = findToolFile("MapleMono-NF-CN-Regular.ttf"); // 1.0.0 包放在包根目录（在线更新前的旧布局）
    if (fontSrc.isEmpty()) return false;
    const QString machineFont = "C:/Windows/Fonts/MapleMono-NF-CN-Regular.ttf";
    if (!QFile::exists(machineFont) && !QFile::copy(fontSrc, machineFont)) return false;
#ifdef Q_OS_WIN
    writeWin32FontRegistryValue(HKEY_LOCAL_MACHINE,
                                QStringLiteral("Maple Mono NF CN (TrueType)"),
                                QDir::toNativeSeparators(machineFont));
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
    const QStringList lines = detail::splitIniLines(QString::fromUtf8(f.readAll()), &eol);
    const int keyLine = detail::findIniKeyLine(lines, section, key);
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
                if (err) *err = detail::text("字体复制失败", "Copying the font failed");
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
#ifdef Q_OS_WIN
            writeWin32FontRegistryValue(HKEY_CURRENT_USER,
                                        QStringLiteral("Maple Mono NF CN (TrueType)"),
                                        QDir::toNativeSeparators(userFont));
            AddFontResourceW(reinterpret_cast<const wchar_t *>(userFont.utf16()));
#endif
        }
    }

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
    const QStringList lines = detail::splitIniLines(QString::fromUtf8(f.readAll()), &eol);
    const int keyLine = detail::findIniKeyLine(lines, QStringLiteral("UnityMono"), QStringLiteral("dll_search_path_override"));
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
        const QString msg = detail::text("检测到裁剪 mscorlib 但未能识别 Unity 版本，跳过 unstripped_corlib 补齐",
                                         "Stripped mscorlib detected, but Unity version is unknown; skipping unstripped_corlib");
        if (log) log(msg);
        if (err) *err = msg;
        return false;
    }

    const QString verStr = ver.shortString();
    const QString cacheRoot = detail::resolveCacheDir(sources.cacheDir, QStringLiteral("corlibs"));
    const QString cacheZip = QDir(cacheRoot).absoluteFilePath(verStr + QStringLiteral(".zip"));

    QByteArray zipBytes;
    QString zipPath;
    if (!detail::readValidCachedZip({vendorDir().absoluteFilePath(QStringLiteral("corlibs/%1.zip").arg(verStr)), cacheZip},
                                    &zipBytes, &zipPath)) {
        const QString base = detail::trimTrailingSlashes(
            sources.baseUrl.isEmpty() ? QStringLiteral("https://unity.bepinex.dev/corlibs") : sources.baseUrl);
        QString r1, r2, bestFile;
        bool fetched = detail::tryFetchValidZip(base + QLatin1Char('/') + verStr + QStringLiteral(".zip"), &zipBytes, &r1);
        if (!fetched && detail::fetchSameMinorPatchZip(base, ver, &zipBytes, &bestFile, &r2)) {
            fetched = true;
            if (log) {
                log(detail::text("Mono corlibs %1 未命中，已回退同次版本补丁 %2",
                                 "Mono corlibs %1 missing; fell back to same-minor patch %2")
                        .arg(verStr, bestFile));
            }
        }
        if (!fetched) {
            const QString msg = detail::text("未能获取 Mono 未裁剪 corlibs（%1）：直链(%2) / 同次版本回退(%3)；将继续启动",
                                             "Could not obtain Mono unstripped corlibs (%1): direct(%2) / same-minor(%3); continuing launch")
                                    .arg(verStr, r1, r2);
            if (log) log(msg);
            if (err) *err = msg;
            return false;
        }
        if (detail::saveCacheZip(cacheRoot, cacheZip, zipBytes))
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

    QStringList safeEntries;
    if (!detail::listAndVerifyZipEntries(zipPath, &safeEntries, err))
        return false;
    QStringList backupList;
    for (const QString &entry : safeEntries) {
        const QString rel = QStringLiteral("BepInEx/unstripped_corlib/") + entry;
        if (!detail::insideGame(rel)) continue;
        backupList << (gameDir + QLatin1Char('/') + rel);
    }
    if (!backupPaths(gameDir, backupList, err)) return false;
    if (!extractZip(zipPath, destDir, err)) return false;
    if (!QFile::exists(destDir + QStringLiteral("/mscorlib.dll"))) {
        if (err) *err = detail::text("corlibs 解压完成但未找到 mscorlib.dll",
                                     "Unpacked corlibs, but mscorlib.dll is missing");
        return false;
    }
    return setDoorstopIniValue(gameDir, QStringLiteral("UnityMono"),
                               QStringLiteral("dll_search_path_override"),
                               QStringLiteral("BepInEx\\unstripped_corlib"), err);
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
    const QByteArray payload = source.readAll();
    source.close();
    return agt::fs::writeAtomic(dst, payload, err);
}

bool ensureBridge(const QString &gameDir, bool il2cpp, QString *err)
{
    const auto sourcePath = findToolFile(il2cpp ? "bridge/UnityToolsBridge-il2cpp.dll" : "bridge/UnityToolsBridge.dll");
    QFile source(sourcePath);
    if (sourcePath.isEmpty() || !source.open(QIODevice::ReadOnly)) {
        if (err) *err = sourcePath.isEmpty() ? detail::text("缺少 %1 Bridge 产物", "The %1 bridge build is missing").arg(il2cpp ? "IL2CPP" : "Mono") : source.errorString();
        return false;
    }
    const auto bytes = source.readAll();
    const auto directory = gameDir + "/BepInEx/plugins";
    const auto path = directory + "/UnityToolsBridge.dll";
    QFile old(path);
    if (old.open(QIODevice::ReadOnly) && old.readAll() == bytes) return true;
    old.close();
    if (!backupPaths(gameDir, {path}, err)) return false;
    if (!QDir().mkpath(directory)) { if (err) *err = detail::text("无法创建 Bridge 插件目录", "Could not create the bridge plugin folder"); return false; }
    return agt::fs::writeAtomic(path, bytes, err);
}

bool configureTranslationLaunch(const QString &gameDir, const AppConfig &config, bool il2cpp, QString *err)
{
    // 无论默认启动翻译开/关都部署受控端点并指向 anonGameToolsTranslate 端点：
    // 关闭时的初始状态由启动环境 UNITYTOOLS_TRANSLATION_DEFAULT 注入端点/Bridge 闸门，可运行中即时开启
    if (!ensureTranslatorPlugin(gameDir, il2cpp ? "UnityToolsTranslate-il2cpp.dll" : "UnityToolsTranslate.dll", "UnityToolsTranslate.dll", err)) {
        if (err && err->isEmpty()) *err = detail::text("缺少翻译端点产物", "The translation endpoint build is missing");
        return false;
    }
    return setXuatIniValue(gameDir, "Service", "Endpoint", "anonGameToolsTranslate", err)
        && setXuatIniValue(gameDir, "Service", "FallbackEndpoint", "", err)
        && setXuatIniValue(gameDir, "General", "MaxConcurrentTranslations", QString::number(config.max_concurrency), err)
        && setXuatIniValue(gameDir, "General", "MaxTranslationsPerRequest", QString::number(config.max_batch_lines), err)
        && setXuatIniValue(gameDir, "Custom", "Url", QStringLiteral("http://127.0.0.1:%1").arg(config.port), err);
}

QStringList demosaicModules(bool il2cpp)
{
    if (il2cpp) return {"DumbRenderer", "Eikanya"};
    return {"DumbRenderer", "CombinedMesh", "MaterialReplace", "ShaderReplace", "DumbType", "CubismModel"};
}

QStringList defaultDemosaicModules(bool il2cpp)
{
    if (il2cpp) return {"Eikanya"};
    return {"DumbRenderer"};
}

QStringList defaultDemosaicModules(const QString &gameDir, bool il2cpp)
{
    Q_UNUSED(gameDir);
    return defaultDemosaicModules(il2cpp);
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

namespace detail {

bool removeDemosaicFiles(const QString &gameDir, const QStringList &modules, QString *err)
{
    QStringList present;
    QSet<QString> seen;
    auto addPresent = [&](const QString &path) {
        const QString key = QDir::cleanPath(path).toLower();
        if (!seen.contains(key) && QFile::exists(path)) {
            seen.insert(key);
            present << path;
        }
    };
    for (const auto &[module, files] : shippedDemosaicFiles())
        for (const QString &file : files) {
            if (file.isEmpty()) continue;
            const bool keepCfg = file.startsWith("config/") && (
                (modules.contains(module) && (module != "DumbRenderer" || file == QLatin1String(SAFE_RENDERER_CFG_REL)))
                || (!modules.isEmpty() && file == QLatin1String(SAFE_RENDERER_CFG_REL)));
            if (!keepCfg)
                addPresent(gameDir + "/BepInEx/" + file);
        }
    const QString pluginsDir = gameDir + QStringLiteral("/BepInEx/plugins");
    if (QDir(pluginsDir).exists()) {
        QDirIterator it(pluginsDir, {QStringLiteral("DumbRendererDemosaic_Il2Cpp_net6.dll")},
                        QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext())
            addPresent(it.next());
    }
    if (!backupPaths(gameDir, present, err)) return false;
    for (const QString &path : present) {
        if (QFile::remove(path)) continue;
        if (err) *err = text("无法删除 %1（游戏是否仍在运行？）", "Could not delete %1 (is the game still running?)").arg(QDir::toNativeSeparators(path));
        return false;
    }
    return true;
}

} // namespace detail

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
    QString writeErr;
    if (agt::fs::writeAtomic(cfg, (lines.join(eol) + eol).toUtf8(), &writeErr))
        return true;
    if (err) *err = detail::text("无法写入 %1（%2）", "Could not write %1 (%2)").arg(QDir::toNativeSeparators(cfg), writeErr);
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

static bool needsEikanyaRecheckZeroUpgrade(const QString &cfgPath)
{
    QString eol;
    const QStringList lines = cfgLines(cfgPath, &eol);
    const QString switchOff = readCfgValue(lines, QStringLiteral("Advanced"), QStringLiteral("EnableMosaicSwitchOff"));
    const QString recheck = readCfgValue(lines, QStringLiteral("Advanced"), QStringLiteral("MosaicSwitchRecheckInterval"));
    bool recheckOk = false;
    const double recheckVal = recheck.toDouble(&recheckOk);
    return switchOff.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0
        && recheckOk && recheckVal == 1.0;
}

namespace detail {

bool ensureSafeRendererDemosaicCfg(const QString &gameDir, bool enabled, QString *err)
{
    const QString path = gameDir + "/BepInEx/" + QLatin1String(SAFE_RENDERER_CFG_REL);
    if (QFile::exists(path)) {
        return patchBepInExPluginCfg(gameDir, path,
                                     {{QStringLiteral("General/Enabled"), enabled ? QStringLiteral("true") : QStringLiteral("false")}},
                                     err);
    }
    if (!backupPaths(gameDir, {path}, err)) return false;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QString writeErr;
    if (agt::fs::writeAtomic(path, defaultSafeRendererCfg(enabled), &writeErr))
        return true;
    if (err) *err = text("无法写入 %1（%2）", "Could not write %1 (%2)").arg(QDir::toNativeSeparators(path), writeErr);
    return false;
}

bool tuneEikanyaDemosaicCfg(const QString &gameDir, QString *err)
{
    const QString path = gameDir + "/BepInEx/config/demosaic.cfg";
    if (!QFile::exists(path) || isUntunedEikanyaStockCfg(path)) {
        return patchBepInExPluginCfg(gameDir, path, {
            {QStringLiteral("Advanced/EnableMosaicSwitchOff"), QStringLiteral("false")},
            {QStringLiteral("Advanced/MosaicSwitchRecheckInterval"), QStringLiteral("0")},
            {QStringLiteral("Scan/PeriodicScanInterval"), QStringLiteral("30")},
            {QStringLiteral("Scan/ReverifyProcessedRenderers"), QStringLiteral("false")},
            {QStringLiteral("Scan/WatchlistRecheckInterval"), QStringLiteral("5")}
        }, err);
    }
    if (needsEikanyaRecheckZeroUpgrade(path)) {
        return patchBepInExPluginCfg(gameDir, path, {
            {QStringLiteral("Advanced/MosaicSwitchRecheckInterval"), QStringLiteral("0")}
        }, err);
    }
    return true;
}

bool copyPlugin(const QString &gameDir, const QString &src, const QString &dst, QString *err)
{
    if (!backupPaths(gameDir, {dst}, err)) return false;
    QDir().mkpath(QFileInfo(dst).absolutePath());
    if (QFile::copy(src, dst)) return true;
    if (err) *err = text("复制去马赛克模块失败: %1", "Copying the demosaic module failed: %1").arg(QDir::toNativeSeparators(dst));
    return false;
}

// 当未勾选可选 RuntimeUnityEditor (F12) 时，干净移除先前部署的 RUE 目录及散落 DLL/XML（带还原点备份），
// 让旧注入的游戏下次启动即刻消除 RUE 每帧 Update/OnGUI/FrameEndCo 开销。
bool removeRuntimeUnityEditor(const QString &gameDir, QString *err)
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

} // namespace detail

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
            const QString sha = detail::fileSha256(dll);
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

// 解压到临时目录，只复制所选 dll（zip 内 dll 平铺）
static bool copyFromZip(const QString &zip, const QStringList &names, const QString &gameDir, QString *err)
{
    QTemporaryDir tmp;
    if (!extractZip(zip, tmp.path(), err)) return false;
    for (const QString &name : names)
        if (!detail::copyPlugin(gameDir, tmp.filePath(name), gameDir + "/BepInEx/plugins/" + name, err)) return false;
    return true;
}

static bool needsMonoBepInExUpgrade(const QString &gameDir)
{
    if (!QFile::exists(gameDir + QStringLiteral("/BepInEx/core/BepInEx.dll")))
        return false;
    QString verStr;
    if (bepinexInstall(gameDir, &verStr) != Install::Compatible)
        return false;
    if (!verStr.startsWith(QStringLiteral("5.4.")))
        return false;
    const QVersionNumber ver = QVersionNumber::fromString(verStr);
    return !ver.isNull() && ver < QVersionNumber({5, 4, 23, 6});
}

static bool upgradeMonoBepInExFromZip(const QString &zipPath, const QString &gameDir, QString *err)
{
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        if (err) *err = detail::text("无法创建临时解压目录", "Could not create temporary extraction folder");
        return false;
    }
    if (!extractZip(zipPath, tmp.path(), err)) return false;

    const QString existingWinhttp = gameDir + QStringLiteral("/winhttp.dll");
    if (QFileInfo::exists(existingWinhttp) && !detail::isDoorstopDll(existingWinhttp)) {
        const QString tmpWinhttp = tmp.filePath(QStringLiteral("winhttp.dll"));
        const QString tmpVersion = tmp.filePath(QStringLiteral("version.dll"));
        if (QFile::exists(tmpWinhttp)) {
            QFile::remove(tmpVersion);
            if (!QFile::rename(tmpWinhttp, tmpVersion)) {
                if (err) *err = detail::text("无法将 Doorstop 代理改名为 version.dll", "Could not rename Doorstop proxy to version.dll");
                return false;
            }
        }
    }

    const QString existingIniPath = gameDir + QStringLiteral("/doorstop_config.ini");
    bool keepDoorstopIni = false;
    QList<std::tuple<QString, QString, QString>> legacyDoorstopOverrides; // {section, newKey, value}
    if (QFile::exists(existingIniPath)) {
        QFile iniFile(existingIniPath);
        if (iniFile.open(QIODevice::ReadOnly)) {
            QString eol;
            const QStringList lines = detail::splitIniLines(QString::fromUtf8(iniFile.readAll()), &eol);
            if (detail::findIniKeyLine(lines, QStringLiteral("General"), QStringLiteral("target_assembly")) >= 0) {
                keepDoorstopIni = true;
            } else {
                // Doorstop 3.x ([UnityDoorstop]): replace with 4.x doorstop_config.ini and migrate user keys
                auto readLegacyKey = [&](const QString &oldKey) -> QString {
                    const int idx = detail::findIniKeyLine(lines, QStringLiteral("UnityDoorstop"), oldKey);
                    if (idx < 0) return QString();
                    return lines[idx].trimmed().section(QLatin1Char('='), 1)
                        .section(QLatin1Char('#'), 0, 0).section(QLatin1Char(';'), 0, 0).trimmed();
                };
                struct LegacyKeyMap { const char *oldKey; const char *newSec; const char *newKey; };
                static constexpr LegacyKeyMap kLegacyKeys[] = {
                    {"enabled", "General", "enabled"},
                    {"redirectOutputLog", "General", "redirect_output_log"},
                    {"ignoreDisableSwitch", "General", "ignore_disable_switch"},
                    {"dllSearchPathOverride", "UnityMono", "dll_search_path_override"},
                };
                for (const auto &entry : kLegacyKeys) {
                    const QString val = readLegacyKey(QLatin1String(entry.oldKey));
                    if (!val.isEmpty())
                        legacyDoorstopOverrides.append({QLatin1String(entry.newSec), QLatin1String(entry.newKey), val});
                }
            }
        }
    }
    QStringList extracted;
    detail::listTree(tmp.path(), &extracted);
    const QDir srcRoot(tmp.path());
    QStringList backupList;
    QList<std::pair<QString, QString>> fileCopies;
    QStringList dirsToCreate;

    for (const QString &srcPath : extracted) {
        const QString rel = srcRoot.relativeFilePath(srcPath);
        if (!detail::insideGame(rel)) continue;
        const QString lower = rel.toLower();
        if (lower == QLatin1String("bepinex/plugins") || lower.startsWith(QLatin1String("bepinex/plugins/"))
            || lower == QLatin1String("bepinex/config") || lower.startsWith(QLatin1String("bepinex/config/")))
            continue;
        if (keepDoorstopIni && lower == QLatin1String("doorstop_config.ini"))
            continue;
        const bool isDir = QFileInfo(srcPath).isDir();
        const QString dstPath = gameDir + QLatin1Char('/') + rel;
        backupList << (dstPath + (isDir ? QStringLiteral("/") : QString()));
        if (isDir) dirsToCreate << dstPath;
        else fileCopies.append({srcPath, dstPath});
    }

    if (!backupPaths(gameDir, backupList, err)) return false;
    for (const QString &dstDir : dirsToCreate) {
        if (!QDir().mkpath(dstDir)) {
            if (err) *err = detail::text("无法创建目录 %1", "Could not create folder %1").arg(QDir::toNativeSeparators(dstDir));
            return false;
        }
    }
    for (const auto &[srcPath, dstPath] : fileCopies) {
        QDir().mkpath(QFileInfo(dstPath).absolutePath());
        QFile in(srcPath);
        if (!in.open(QIODevice::ReadOnly)) {
            if (err) *err = in.errorString();
            return false;
        }
        const QByteArray payload = in.readAll();
        in.close();
        if (!agt::fs::writeAtomic(dstPath, payload, err))
            return false;
    }
    for (const auto &[section, key, val] : legacyDoorstopOverrides) {
        if (!setDoorstopIniValue(gameDir, section, key, val, err)) return false;
    }
    return true;
}

bool ensureBepInEx(const QString &gameDir, const QString &exePath, QString *err)
{
    const bool hasCore = QFile::exists(gameDir + "/BepInEx/core/BepInEx.dll")
                      || QFile::exists(gameDir + "/BepInEx/core/BepInEx.Core.dll"); // 5.x=BepInEx.dll, 6.x=BepInEx.Core.dll
    const bool upgrade = needsMonoBepInExUpgrade(gameDir);
    if (hasCore && !upgrade && detail::hasDoorstopProxy(gameDir)) {
        if (detail::isDoorstopEnabled(gameDir)) return setConsoleEnabled(gameDir, false, err);
        if (detail::repairDoorstopEnabledOnly(gameDir, err)) return setConsoleEnabled(gameDir, false, err);
    }
    const quint16 machine = readPEMachineType(exePath); // 0/未知 → x64（Review Focus #2）
    const int idx = (machine == 0x014C) ? 1 : 0;
    QString zip;
    if (!detail::obtainZip(QString("BepInEx_win_%1_5.4.23.6").arg(idx == 1 ? "x86" : "x64"), detail::URL_BEPINEX[idx], &zip, err))
        return false;
    if (upgrade ? !upgradeMonoBepInExFromZip(zip, gameDir, err)
                : !detail::extractBepInExIntoGame(zip, gameDir, err))
        return false;
    if (upgrade && !detail::isDoorstopEnabled(gameDir)) {
        if (!detail::repairDoorstopEnabledOnly(gameDir, err)) {
            if (err && err->isEmpty())
                *err = detail::text("无法修复 doorstop_config.ini 启用状态", "Could not repair doorstop_config.ini enabled state");
            return false;
        }
    }
    if ((!QFile::exists(gameDir + "/BepInEx/core/BepInEx.dll")
         && !QFile::exists(gameDir + "/BepInEx/core/BepInEx.Core.dll"))
        || !detail::isDoorstopEnabled(gameDir) || !detail::hasDoorstopProxy(gameDir)) {
        if (err) *err = detail::text("解压完成但未找到完整的 BepInEx 核心或 Doorstop 代理，zip 内容异常",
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
        if (!ensureSmartXuatIni(gameDir, config, err)) return false;
        ensureFont(gameDir, config, nullptr);
        return configureTranslationLaunch(gameDir, config, false, err)
            && ensureBridge(gameDir, false, err);
    }
    QString xuat, rr;
    // 前缀带版本号首位：vendor 缓存里同时有 IL2CPP 包（…-BepInEx-IL2CPP-…）时不会误取（双链路严格分开）
    if (!detail::obtainZip("XUnity.AutoTranslator-BepInEx-5", detail::URL_XUAT, &xuat, err)) return false;
    if (!detail::obtainZip("XUnity.ResourceRedirector-BepInEx-2", detail::URL_RR, &rr, err)) return false;
    if (!detail::extractIntoGame(xuat, gameDir, err)) return false;
    if (!detail::extractIntoGame(rr, gameDir, err)) return false;
    if (!QFile::exists(gameDir + "/BepInEx/core/XUnity.Common.dll")) {
        if (err) *err = detail::text("解压完成但未找到 XUnity.Common.dll", "Unpacked, but XUnity.Common.dll is missing");
        return false;
    }
    // 接管：让 XUAT 走本工具内置翻译代理（键名即 XUAT AutoTranslatorConfig.ini 的标准键）
    if (!ensureSmartXuatIni(gameDir, config, err)) return false;
    // 字体：uGUI 覆盖 + TMP 中文回退（Mono/IL2CPP 共用逻辑，见 ensureFont）+ Mono Bridge（提供通用 TMP 字体回退）
    ensureFont(gameDir, config, nullptr);
    // 真并发端点插件 + ini 端点兜底切换（新装 ini 已写 anonGameToolsTranslate）
    return configureTranslationLaunch(gameDir, config, false, err)
        && ensureBridge(gameDir, false, err);
}

static bool hasModernLive2DCubism(const QString &gameDir)
{
    const QDir root(gameDir);
    for (const QFileInfo &di : root.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        if (QFile::exists(di.absoluteFilePath() + QStringLiteral("/Managed/Live2D.Cubism.dll")))
            return true;
    }
    return false;
}

bool ensureDemosaic(const QString &gameDir, const QStringList &modules, QString *err)
{
    // TEMPORARY_UPSTREAM_WORKAROUND: UUD v1.7 DumbRendererDemosaic reads renderer.material (cloning/detaching
    // materials in Naninovel/Spine/Live2D); replaced by SafeRendererDemosaic (sharedMaterials-only in UnityToolsBridge).
    const bool modernLive2D = hasModernLive2DCubism(gameDir);
    QStringList effectiveModules = modules;
    if (modernLive2D && effectiveModules.removeAll(QStringLiteral("CubismModel")) > 0) {
        if (!effectiveModules.contains(QStringLiteral("DumbRenderer")))
            effectiveModules.prepend(QStringLiteral("DumbRenderer"));
    }
    const bool wantSafeRenderer = effectiveModules.contains("DumbRenderer");
    QStringList dlls;
    for (const QString &module : effectiveModules)
        if (module != "DumbRenderer") dlls << module + "Demosaic.dll"; // UUD zip 内 dll 平铺
    if (wantSafeRenderer && findToolFile("bridge/UnityToolsBridge.dll").isEmpty()) {
        if (err) *err = detail::text("缺少 %1 Bridge 产物", "The %1 bridge build is missing").arg("Mono");
        return false;
    }
    QString zip; // 先取得再删旧文件：下载失败时已装模块原样保留
    if (!dlls.isEmpty() && !detail::obtainZip("UniversalUnityDemosaics_BepInEx5_", detail::URL_UUD, &zip, err)) return false;
    return detail::removeDemosaicFiles(gameDir, effectiveModules, err)
        && (dlls.isEmpty() || copyFromZip(zip, dlls, gameDir, err))
        && (!wantSafeRenderer || ensureBridge(gameDir, false, err))
        && (effectiveModules.isEmpty() || detail::ensureSafeRendererDemosaicCfg(gameDir, wantSafeRenderer, err))
        && (effectiveModules.isEmpty() || detail::setBepInExCfgValue(gameDir, "Chainloader", "HideManagerGameObject", "true", err));
}

bool configureMonoBepInExCompat(const QString &gameDir, const UnityVersion &ver,
                                bool enableHideManager, QString *err)
{
    if (enableHideManager) {
        if (!detail::setBepInExCfgValue(gameDir, QStringLiteral("Chainloader"),
                                        QStringLiteral("HideManagerGameObject"), QStringLiteral("true"), err))
            return false;
    }
    if (ver.valid() && (ver.major > 6000 || (ver.major == 6000 && ver.minor >= 6))) {
        if (!detail::setBepInExCfgValue(gameDir, QStringLiteral("Preloader.Entrypoint"),
                                        QStringLiteral("Assembly"), QStringLiteral("UnityEngine.CoreModule.dll"), err)
            || !detail::setBepInExCfgValue(gameDir, QStringLiteral("Preloader.Entrypoint"),
                                           QStringLiteral("Type"), QStringLiteral("Camera"), err)
            || !detail::setBepInExCfgValue(gameDir, QStringLiteral("Preloader.Entrypoint"),
                                           QStringLiteral("Method"), QStringLiteral(".cctor"), err))
            return false;
    }
    return true;
}

bool ensureCheatSupport(const QString &gameDir, QString *err, bool includeRue)
{
    if (includeRue) {
        const bool hasRue = hasPluginDll(gameDir, "RuntimeUnityEditor");
        if (!hasRue) {
            QString zip;
            if (!detail::obtainZip("RuntimeUnityEditor.Bepin5_", detail::URL_RUE, &zip, err)) return false;
            if (!detail::extractIntoGame(zip, gameDir, err)) return false; // zip 自带 BepInEx/plugins 前缀
            if (!hasPluginDll(gameDir, "RuntimeUnityEditor")) {
                if (err) *err = detail::text("解压完成但未找到 RuntimeUnityEditor", "Unpacked, but RuntimeUnityEditor is missing");
                return false;
            }
        }
    } else {
        if (!detail::removeRuntimeUnityEditor(gameDir, err)) return false;
    }
    if (!ensureBridge(gameDir, false, err)) return false;
    return setConsoleEnabled(gameDir, false, err);
}

bool tuneEikanyaDemosaicCfg(const QString &gameDir, QString *err)
{
    return detail::tuneEikanyaDemosaicCfg(gameDir, err);
}

} // namespace deployment
