#include "deployment/Deployment.h"
#include "detail/DeploymentInternal.h"

#include "foundation/ConfigManager.h"
#include "foundation/LogManager.h"
#include "foundation/SafeFs.h"
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>

namespace deployment {

namespace {

QString findManagedPatchZip(const QString &relPath)
{
    if (qEnvironmentVariableIsSet("UNITYTOOLS_PATCH_DIR")) {
        const QString dir = QString::fromLocal8Bit(qgetenv("UNITYTOOLS_PATCH_DIR"));
        if (dir.isEmpty()) return QString();
        const QString cand = QDir(dir).absoluteFilePath(QFileInfo(relPath).fileName());
        return QFile::exists(cand) ? cand : QString();
    }
    return findToolFile(relPath);
}

bool finishIl2CppBepInExCfg(const QString &gameDir, QString *err)
{
    return detail::configureIl2CppUnity6BepInExCfg(gameDir, detectUnityVersion(gameDir), err)
        && setConsoleEnabled(gameDir, false, err);
}

} // namespace

namespace detail {

bool configureIl2CppUnity6BepInExCfg(const QString &gameDir, const UnityVersion &ver, QString *err)
{
    if (!ver.valid() || ver.major < 6000) return true;

    const QString cfgPath = gameDir + QStringLiteral("/BepInEx/config/BepInEx.cfg");
    const QString markerPath = gameDir + QStringLiteral("/BepInEx/config/.unity6_log_configured");

    if (!QFile::exists(cfgPath)) {
        if (!backupPaths(gameDir, {cfgPath, markerPath}, err)) return false;
        return agt::fs::writeAtomic(cfgPath, QByteArray("[Logging]\nUnityLogListening = false\n"), err)
            && agt::fs::writeAtomic(markerPath, QByteArray("unity6_logging_configured=1\n"), err);
    }

    QFile f(cfgPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = f.errorString();
        return false;
    }
    const QByteArray rawBytes = f.readAll();
    f.close();

    const bool hasBom = rawBytes.startsWith("\xEF\xBB\xBF");
    const QString raw = QString::fromUtf8(hasBom ? rawBytes.mid(3) : rawBytes);
    QString eol;
    QStringList lines = raw.isEmpty() ? QStringList{} : splitIniLines(raw, &eol);
    if (raw.isEmpty()) eol = QStringLiteral("\r\n");

    int secLine = -1, lastLine = -1;
    const int keyLine = findIniKeyLine(lines, QStringLiteral("Logging"), QStringLiteral("UnityLogListening"), &secLine, &lastLine);
    if (keyLine >= 0) {
        const QString currentVal = lines[keyLine].trimmed().section(QLatin1Char('='), 1)
                                       .section(QLatin1Char('#'), 0, 0).section(QLatin1Char(';'), 0, 0).trimmed();
        if (currentVal.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0)
            return true;
        if (QFile::exists(markerPath))
            return true;
        if (currentVal.compare(QStringLiteral("true"), Qt::CaseInsensitive) != 0)
            return true;
        lines[keyLine] = QStringLiteral("UnityLogListening = false");
    } else {
        if (QFile::exists(markerPath))
            return true;
        if (secLine >= 0) {
            lines.insert(lastLine + 1, QStringLiteral("UnityLogListening = false"));
        } else {
            if (!lines.isEmpty() && !lines.last().trimmed().isEmpty()) lines << QString();
            lines << QStringLiteral("[Logging]") << QStringLiteral("UnityLogListening = false");
        }
    }

    if (!backupPaths(gameDir, {cfgPath, markerPath}, err)) return false;
    QByteArray payload;
    if (hasBom) payload.append("\xEF\xBB\xBF");
    payload.append((lines.join(eol) + eol).toUtf8());
    return agt::fs::writeAtomic(cfgPath, payload, err)
        && agt::fs::writeAtomic(markerPath, QByteArray("unity6_logging_configured=1\n"), err);
}

} // namespace detail

bool ensureIl2CppUnityLibs(const QString &gameDir, const UnityVersion &ver,
                           const std::function<void(const QString &)> &log,
                           QString *err, const UnityLibsSources &sources)
{
    if (interopGenerated(gameDir)) return true;
    if (!ver.valid()) {
        const QString msg = detail::text("未能识别 Unity 版本，跳过 unity-libs 预置",
                                         "Could not detect Unity version; skipping unity-libs pre-staging");
        if (log) log(msg);
        if (err) *err = msg;
        return false;
    }
    const QString verStr = ver.shortString();
    const QString destDir = gameDir + QStringLiteral("/BepInEx/unity-libs");
    const QString destZip = destDir + QStringLiteral("/") + verStr + QStringLiteral(".zip");
    if (QFile::exists(destZip)) return true;

    const QString cacheRoot = detail::resolveCacheDir(sources.cacheDir, QStringLiteral("unity-libs"));
    const QString cacheZip = QDir(cacheRoot).absoluteFilePath(verStr + QStringLiteral(".zip"));

    auto stageToGame = [&](const QByteArray &zipBytes) -> bool {
        if (!backupPaths(gameDir, {destZip}, err)) return false;
        if (!QDir().mkpath(destDir)) {
            if (err) *err = detail::text("无法创建 unity-libs 目录", "Could not create the unity-libs folder");
            return false;
        }
        return agt::fs::writeAtomic(destZip, zipBytes, err);
    };

    QByteArray cachedBytes;
    if (detail::readValidCachedZip({vendorDir().absoluteFilePath(QStringLiteral("unity-libs/%1.zip").arg(verStr)), cacheZip},
                                   &cachedBytes))
        return stageToGame(cachedBytes);

    const QString primary = detail::trimTrailingSlashes(
        sources.primaryBase.isEmpty() ? QStringLiteral("https://unity.bepinex.dev/libraries") : sources.primaryBase);
    const QString melon = detail::trimTrailingSlashes(
        sources.melonBase.isEmpty() ? QStringLiteral("https://github.com/LavaGang/MelonLoader.UnityDependencies/releases/download") : sources.melonBase);

    QByteArray zipBytes;
    QString r1, r2, r3, bestFile;
    bool fetched = detail::tryFetchValidZip(primary + QLatin1Char('/') + verStr + QStringLiteral(".zip"), &zipBytes, &r1);
    if (!fetched)
        fetched = detail::tryFetchValidZip(melon + QLatin1Char('/') + verStr + QStringLiteral("/Managed.zip"), &zipBytes, &r2);
    if (!fetched && detail::fetchSameMinorPatchZip(primary, ver, &zipBytes, &bestFile, &r3)) {
        fetched = true;
        if (log) {
            log(detail::text("unity-libs %1 未命中，已回退同次版本补丁 %2",
                             "unity-libs %1 missing; fell back to same-minor patch %2")
                    .arg(verStr, bestFile));
        }
    }

    if (!fetched) {
        const QString msg = detail::text("未能获取 IL2CPP unity-libs（%1）：主源(%2) / MelonLoader(%3) / 同次版本回退(%4)；将继续启动",
                                         "Could not obtain IL2CPP unity-libs (%1): primary(%2) / MelonLoader(%3) / same-minor(%4); continuing launch")
                                .arg(verStr, r1, r2, r3);
        if (log) log(msg);
        if (err) *err = msg;
        return false;
    }

    detail::saveCacheZip(cacheRoot, cacheZip, zipBytes);
    return stageToGame(zipBytes);
}

bool ensureBepInExIl2Cpp(const QString &gameDir, const QString &exePath, QString *err)
{
    const bool hasCore = QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll"); // 6.x IL2CPP 主模块
    if (hasCore && detail::hasDoorstopProxy(gameDir)) {
        if (detail::isDoorstopEnabled(gameDir)) return finishIl2CppBepInExCfg(gameDir, err);
        if (detail::repairDoorstopEnabledOnly(gameDir, err)) return finishIl2CppBepInExCfg(gameDir, err);
    }
    const quint16 machine = readPEMachineType(exePath); // 0/未知 → x64
    const int idx = (machine == 0x014C) ? 1 : 0;
    QString zip;
    if (!detail::obtainZip(QString("BepInEx-Unity.IL2CPP-win-%1-").arg(idx == 1 ? "x86" : "x64"),
                           detail::URL_BEPINEX_IL2CPP[idx], &zip, err))
        return false;
    if (!detail::extractBepInExIntoGame(zip, gameDir, err)) return false;
    if (!QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll")
        || !detail::isDoorstopEnabled(gameDir) || !detail::hasDoorstopProxy(gameDir)) {
        if (err) *err = detail::text("解压完成但未找到完整的 BepInEx 6 IL2CPP 核心或 Doorstop 代理",
                                     "Unpacked, but the BepInEx 6 IL2CPP core or Doorstop proxy is incomplete");
        return false;
    }
    return finishIl2CppBepInExCfg(gameDir, err);
}

// TEMPORARY_UPSTREAM_PATCH: remove when BepInEx BE merges BepInEx#1434 + Il2CppInterop#292/#297
bool ensureIl2CppMetadataCompatPatch(const QString &gameDir, int metadataVersion,
                                     QString *err, bool *appliedOut)
{
    if (appliedOut) *appliedOut = false;
    if (metadataVersion < 39) return true;

    const QString coreDir = gameDir + QStringLiteral("/BepInEx/core");
    const QString markerPath = coreDir + QStringLiteral("/.v108_compat_patch");
    const QString cpp2ilPath = coreDir + QStringLiteral("/Cpp2IL.Core.dll");
    const QString il2cppRuntimePath = coreDir + QStringLiteral("/Il2CppInterop.Runtime.dll");
    QString zip = findManagedPatchZip(QStringLiteral("patches/BepInEx-IL2CPP-Metadata108-Patch.zip"));
    if (zip.isEmpty())
        zip = findVendorZip(QStringLiteral("BepInEx-IL2CPP-Metadata108-Patch"), QStringLiteral(".zip"));
    const QString localZipSha = zip.isEmpty() ? QString() : detail::fileSha256(zip);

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
            const QString currentCpp2ilSha = detail::fileSha256(cpp2ilPath);
            const QString currentRuntimeSha = detail::fileSha256(il2cppRuntimePath);
            const bool cpp2ilMatches = !recordedCpp2ilSha.isEmpty() && !currentCpp2ilSha.isEmpty()
                && recordedCpp2ilSha.compare(currentCpp2ilSha, Qt::CaseInsensitive) == 0;
            const bool runtimeMatches = !recordedRuntimeSha.isEmpty() && !currentRuntimeSha.isEmpty()
                && recordedRuntimeSha.compare(currentRuntimeSha, Qt::CaseInsensitive) == 0;
            const QString expectedZipSha = !localZipSha.isEmpty()
                ? localZipSha
                : QLatin1String(detail::EXPECTED_IL2CPP_V108_PATCH_SHA256);
            const bool zipMatches = !effectiveRecordedZipSha.isEmpty()
                && effectiveRecordedZipSha.compare(expectedZipSha, Qt::CaseInsensitive) == 0;
            if (cpp2ilMatches && runtimeMatches && zipMatches) {
                return true;
            }
        }
    }

    if (zip.isEmpty()) {
        QString dlErr;
        if (!detail::obtainZip(QStringLiteral("BepInEx-IL2CPP-Metadata108-Patch"),
                               QLatin1String(detail::URL_IL2CPP_V108_PATCH), &zip, &dlErr)) {
            if (err) {
                *err = detail::text("未找到 Unity 6000.3+ (Metadata v%1) 临时兼容补丁包（BepInEx-IL2CPP-Metadata108-Patch.zip），且下载失败：%2",
                                    "Temporary Unity 6000.3+ (Metadata v%1) compatibility patch archive not found (BepInEx-IL2CPP-Metadata108-Patch.zip), and download failed: %2")
                           .arg(metadataVersion)
                           .arg(dlErr);
            }
            return false;
        }
    }

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        if (err) *err = detail::text("无法创建临时解压目录", "Could not create temporary extraction folder");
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
            if (detail::isLink(fi)) continue;
            const QString rel = stageRoot.relativeFilePath(srcPath);
            if (!detail::insideGame(rel)) continue;
            const QString dstPath = gameDir + QLatin1Char('/') + rel;
            copies.append({srcPath, dstPath});
            plannedDst.insert(rel.toLower());
            backupList << dstPath;
        }
    }

    if (copies.isEmpty()) {
        if (err) {
            *err = detail::text("Unity 6000.3+ 临时兼容补丁包内未找到 BepInEx/core 文件",
                                "No BepInEx/core files found inside the temporary Unity 6000.3+ compatibility patch archive");
        }
        return false;
    }

    const QString noticeSrc = tmp.filePath(QStringLiteral("THIRD-PARTY-PATCH-NOTICE.txt"));
    const QString noticeRel = QStringLiteral("BepInEx/core/THIRD-PARTY-PATCH-NOTICE.txt");
    if (QFileInfo(noticeSrc).isFile() && !detail::isLink(QFileInfo(noticeSrc)) && !plannedDst.contains(noticeRel.toLower())) {
        const QString noticeDst = gameDir + QLatin1Char('/') + noticeRel;
        copies.append({noticeSrc, noticeDst});
        plannedDst.insert(noticeRel.toLower());
        backupList << noticeDst;
    }

    backupList << markerPath;
    if (!backupPaths(gameDir, backupList, err)) return false;

    for (const auto &[srcPath, dstPath] : copies) {
        if (!QDir().mkpath(QFileInfo(dstPath).absolutePath())) {
            if (err) *err = detail::text("无法创建目录 %1", "Could not create folder %1").arg(QDir::toNativeSeparators(QFileInfo(dstPath).absolutePath()));
            return false;
        }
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

    if (!QDir().mkpath(coreDir)) {
        if (err) *err = detail::text("无法创建目录 %1", "Could not create folder %1").arg(QDir::toNativeSeparators(coreDir));
        return false;
    }
    const QString finalZipSha = !localZipSha.isEmpty() ? localZipSha : detail::fileSha256(zip);
    const QByteArray markerContent = QStringLiteral(
        "patch=BepInEx-IL2CPP-Metadata108-Patch\n"
        "sources=BepInEx#1434@f456ac7+Il2CppInterop#292@72a5fd3+Il2CppInterop#297@bf8b7ea+Class_6000_6+Il2CppInterop#284@1.5.3-v108.3\n"
        "patch_zip_sha256=%1\n"
        "zip_sha256=%1\n"
        "cpp2il_sha256=%2\n"
        "il2cpp_runtime_sha256=%3\n"
        "metadata_version=%4\n")
        .arg(finalZipSha, detail::fileSha256(cpp2ilPath), detail::fileSha256(il2cppRuntimePath)).arg(metadataVersion).toUtf8();
    if (!agt::fs::writeAtomic(markerPath, markerContent, err))
        return false;

    if (appliedOut) *appliedOut = true;
    return true;
}

bool setXuatIniValue(const QString &gameDir, const QString &section, const QString &key,
                     const QString &value, QString *err)
{
    const QString path = gameDir + QStringLiteral("/BepInEx/config/AutoTranslatorConfig.ini");
    QFile f(path);
    QByteArray rawBytes;
    if (f.exists()) {
        if (!f.open(QIODevice::ReadOnly)) { if (err) *err = f.errorString(); return false; }
        rawBytes = f.readAll();
        f.close();
    }
    const bool hasBom = rawBytes.startsWith("\xEF\xBB\xBF");
    const QString raw = QString::fromUtf8(hasBom ? rawBytes.mid(3) : rawBytes);
    QString eol = QStringLiteral("\n");
    QStringList lines;
    if (!raw.isEmpty()) {
        lines = detail::splitIniLines(raw, &eol);
    } else {
        lines << (QLatin1Char('[') + section + QLatin1Char(']'));
    }

    int sec = -1, lastLine = -1;
    const int keyLine = detail::findIniKeyLine(lines, section, key, &sec, &lastLine);
    const QString kv = key + QLatin1Char('=') + value;
    if (keyLine >= 0) {
        const QString trimmed = lines[keyLine].trimmed();
        const QString existingKey = trimmed.section(QLatin1Char('='), 0, 0).trimmed();
        const QString existingVal = trimmed.section(QLatin1Char('='), 1).trimmed();
        if (existingKey == key && existingVal == value) return true; // 幂等早退
        lines[keyLine] = kv;
    } else if (sec >= 0) {
        lines.insert(sec + 1, kv);
    } else {
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty()) lines << QString();
        lines << (QLatin1Char('[') + section + QLatin1Char(']')) << kv;
    }

    if (!backupPaths(gameDir, {path}, err)) return false;
    QDir().mkpath(gameDir + QStringLiteral("/BepInEx/config"));
    QByteArray payload;
    if (hasBom) payload.append("\xEF\xBB\xBF");
    payload.append((lines.join(eol) + eol).toUtf8());
    return agt::fs::writeAtomic(path, payload, err);
}

bool readXuatTextureSettings(const QString &gameDir, XuatTextureSettings &out)
{
    out = XuatTextureSettings{};
    out.enableTranslation = false;
    out.enableDumping = false;
    out.enableSpriteHooking = false;
    out.loadUnmodifiedTextures = false;

    if (gameDir.trimmed().isEmpty()) return false;
    const QString path = gameDir + QStringLiteral("/BepInEx/config/AutoTranslatorConfig.ini");
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return false;

    const QByteArray rawBytes = f.readAll();
    const bool hasBom = rawBytes.startsWith("\xEF\xBB\xBF");
    const QString rawText = QString::fromUtf8(hasBom ? rawBytes.mid(3) : rawBytes);
    const QStringList lines = rawText.split(QLatin1Char('\n'));
    bool inTexture = false;
    for (const QString &raw : lines) {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QLatin1Char(';'))) continue;
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            if (inTexture) break;
            inTexture = (trimmed.compare(QStringLiteral("[Texture]"), Qt::CaseInsensitive) == 0);
            continue;
        }
        if (!inTexture) continue;
        const qsizetype eq = trimmed.indexOf(QLatin1Char('='));
        if (eq <= 0) continue;
        const QString k = trimmed.left(eq).trimmed();
        const QString v = trimmed.mid(eq + 1).trimmed();
        auto parseBool = [&v]() {
            return v.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 || v == QLatin1String("1");
        };
        if (k.compare(QStringLiteral("EnableTextureTranslation"), Qt::CaseInsensitive) == 0) {
            out.enableTranslation = parseBool();
        } else if (k.compare(QStringLiteral("EnableTextureDumping"), Qt::CaseInsensitive) == 0) {
            out.enableDumping = parseBool();
        } else if (k.compare(QStringLiteral("EnableSpriteRendererHooking"), Qt::CaseInsensitive) == 0) {
            out.enableSpriteHooking = parseBool();
        } else if (k.compare(QStringLiteral("LoadUnmodifiedTextures"), Qt::CaseInsensitive) == 0) {
            out.loadUnmodifiedTextures = parseBool();
        } else if (k.compare(QStringLiteral("TextureDirectory"), Qt::CaseInsensitive) == 0 && !v.isEmpty()) {
            out.textureDirectory = v;
        } else if (k.compare(QStringLiteral("TextureHashGenerationStrategy"), Qt::CaseInsensitive) == 0 && !v.isEmpty()) {
            out.hashStrategy = v;
        }
    }
    return true;
}

bool isXuatTextureTranslationEnabled(const QString &gameDir)
{
    XuatTextureSettings s;
    return readXuatTextureSettings(gameDir, s) && s.enableTranslation;
}

bool configureXuatTextureTranslation(const QString &gameDir,
                                     const XuatTextureSettings &settings,
                                     QString *err,
                                     bool commitRestorePoint)
{
    if (gameDir.trimmed().isEmpty() || !QFileInfo(gameDir).isDir()) {
        if (err) *err = detail::text("游戏目录不存在。", "Game directory does not exist.");
        return false;
    }
    const QString iniPath = gameDir + QStringLiteral("/BepInEx/config/AutoTranslatorConfig.ini");
    const QFileInfo iniFi(iniPath);
    if (!iniFi.exists() || !iniFi.isFile() || detail::isLink(iniFi)) {
        if (err) {
            *err = detail::text("未找到 BepInEx/config/AutoTranslatorConfig.ini，请先部署并启动一次游戏生成 XUAT 配置。",
                                "AutoTranslatorConfig.ini not found under BepInEx/config/; deploy and launch XUAT first.");
        }
        return false;
    }

    QFile f(iniPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = f.errorString();
        return false;
    }
    const QByteArray rawBytes = f.readAll();
    f.close();

    const bool hasBom = rawBytes.startsWith("\xEF\xBB\xBF");
    const QString rawText = QString::fromUtf8(hasBom ? rawBytes.mid(3) : rawBytes);
    QString eol;
    QStringList lines = rawText.isEmpty() ? QStringList{} : detail::splitIniLines(rawText, &eol);
    if (rawText.isEmpty()) eol = QStringLiteral("\r\n");

    auto boolStr = [](bool v) { return v ? QStringLiteral("True") : QStringLiteral("False"); };
    const QString texDir = settings.textureDirectory.trimmed().isEmpty()
        ? QStringLiteral("Translation\\{Lang}\\Texture")
        : settings.textureDirectory.trimmed();
    const QString strategy = settings.hashStrategy.trimmed().isEmpty()
        ? QStringLiteral("FromImageName")
        : settings.hashStrategy.trimmed();

    struct KvEntry { QString key; QString value; bool seen = false; };
    QList<KvEntry> targets = {
        {QStringLiteral("TextureDirectory"), texDir, false},
        {QStringLiteral("EnableTextureTranslation"), boolStr(settings.enableTranslation), false},
        {QStringLiteral("EnableTextureDumping"), boolStr(settings.enableDumping), false},
        {QStringLiteral("EnableSpriteRendererHooking"), boolStr(settings.enableSpriteHooking), false},
        {QStringLiteral("LoadUnmodifiedTextures"), boolStr(settings.loadUnmodifiedTextures), false},
        {QStringLiteral("TextureHashGenerationStrategy"), strategy, false},
    };

    int secLine = -1;
    int lastSecLine = -1;
    bool changed = false;
    for (int i = 0; i < lines.size(); ++i) {
        const QString trimmed = lines[i].trimmed();
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            if (secLine >= 0) break;
            if (trimmed.compare(QStringLiteral("[Texture]"), Qt::CaseInsensitive) == 0) {
                secLine = i;
                lastSecLine = i;
            }
            continue;
        }
        if (secLine < 0) continue;
        if (!trimmed.isEmpty()) lastSecLine = i;
        if (trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QLatin1Char(';')))
            continue;
        const qsizetype eq = trimmed.indexOf(QLatin1Char('='));
        if (eq <= 0) continue;
        const QString k = trimmed.left(eq).trimmed();
        const QString oldV = trimmed.mid(eq + 1).trimmed();
        for (KvEntry &t : targets) {
            if (!t.seen && k.compare(t.key, Qt::CaseInsensitive) == 0) {
                t.seen = true;
                if (oldV != t.value || k != t.key) {
                    lines[i] = t.key + QLatin1Char('=') + t.value;
                    changed = true;
                }
                break;
            }
        }
    }

    if (secLine < 0) {
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty())
            lines << QString();
        lines << QStringLiteral("[Texture]");
        for (const KvEntry &t : targets)
            lines << (t.key + QLatin1Char('=') + t.value);
        changed = true;
    } else {
        int insertPos = lastSecLine + 1;
        for (const KvEntry &t : targets) {
            if (!t.seen) {
                lines.insert(insertPos++, t.key + QLatin1Char('=') + t.value);
                changed = true;
            }
        }
    }

    if (!changed)
        return true;

    if (!backupPaths(gameDir, {iniPath}, err))
        return false;

    const auto finalizeGuard = qScopeGuard([&]() {
        if (commitRestorePoint) {
            finishRestorePoint(gameDir,
                               QStringLiteral("XUAT 纹理翻译配置"),
                               QStringLiteral("XUAT texture translation config"));
        }
    });

    QByteArray payload;
    if (hasBom)
        payload.append("\xEF\xBB\xBF");
    payload.append((lines.join(eol) + eol).toUtf8());

    return agt::fs::writeAtomic(iniPath, payload, err);
}

bool configureXuatTextureTranslation(const QString &gameDir, bool enable, QString *err)
{
    XuatTextureSettings current;
    readXuatTextureSettings(gameDir, current);
    current.enableTranslation = enable;
    if (enable) {
        current.enableSpriteHooking = true;
        if (current.textureDirectory.trimmed().isEmpty())
            current.textureDirectory = QStringLiteral("Translation\\{Lang}\\Texture");
    }
    return configureXuatTextureTranslation(gameDir, current, err, true);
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

static QString buildSmartTextFrameworksSection(const QStringList &dirs)
{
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

namespace detail {

bool writeFreshXuatIni(const QString &gameDir, const AppConfig &config, QString *err)
{
    const QString ini = gameDir + QStringLiteral("/BepInEx/config/AutoTranslatorConfig.ini");
    if (!backupPaths(gameDir, {ini}, err)) return false;
    const QStringList assemblyDirs = gameAssemblyDirs(gameDir);
    QString content = QStringLiteral(
        "[General]\nMaxConcurrentTranslations=%1\nMaxTranslationsPerRequest=%2\n\n"
        "[Service]\nEndpoint=%3\nFallbackEndpoint=\n\n"
        "[Custom]\nUrl=http://127.0.0.1:6800\n")
        .arg(config.max_concurrency)
        .arg(config.max_batch_lines)
        .arg(QStringLiteral("anonGameToolsTranslate"))
        + buildSmartTextFrameworksSection(assemblyDirs);
    if (anyDirHasAssemblyMatching(assemblyDirs, {QStringLiteral("Elringus.Naninovel.Runtime.dll")}))
        content += QStringLiteral("\n[Behaviour]\nDisableTextMeshProScrollInEffects=True\n");
    return agt::fs::writeAtomic(ini, content.toUtf8(), err);
}

} // namespace detail

bool ensureSmartXuatIni(const QString &gameDir, const AppConfig &config, QString *err)
{
    const QString ini = gameDir + QStringLiteral("/BepInEx/config/AutoTranslatorConfig.ini");
    if (!QFile::exists(ini))
        return detail::writeFreshXuatIni(gameDir, config, err);

    QFile f(ini);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = f.errorString();
        return false;
    }
    const QByteArray rawBytes = f.readAll();
    f.close();

    const bool hasBom = rawBytes.startsWith("\xEF\xBB\xBF");
    const QString rawText = QString::fromUtf8(hasBom ? rawBytes.mid(3) : rawBytes);
    QString eol;
    const QStringList lines = detail::splitIniLines(rawText, &eol);
    bool hasTextFrameworks = false;
    bool hasService = false;
    for (const QString &rawLine : lines) {
        const QString trimmed = rawLine.trimmed();
        if (trimmed.compare(QStringLiteral("[TextFrameworks]"), Qt::CaseInsensitive) == 0)
            hasTextFrameworks = true;
        else if (trimmed.compare(QStringLiteral("[Service]"), Qt::CaseInsensitive) == 0)
            hasService = true;
    }
    if (hasTextFrameworks && hasService)
        return true;

    auto readGeneralKey = [&](const QString &key) -> QString {
        const int idx = detail::findIniKeyLine(lines, QStringLiteral("General"), key);
        return idx >= 0 ? lines[idx].trimmed().section(QLatin1Char('='), 1).trimmed() : QString();
    };
    const QString prevFrom = readGeneralKey(QStringLiteral("FromLanguage"));
    const QString prevLang = readGeneralKey(QStringLiteral("Language"));

    if (!detail::writeFreshXuatIni(gameDir, config, err))
        return false;
    if (!prevFrom.isEmpty() && !setXuatIniValue(gameDir, QStringLiteral("General"), QStringLiteral("FromLanguage"), prevFrom, err))
        return false;
    if (!prevLang.isEmpty() && !setXuatIniValue(gameDir, QStringLiteral("General"), QStringLiteral("Language"), prevLang, err))
        return false;
    return true;
}

bool ensureXUATIl2Cpp(const QString &gameDir, const AppConfig &config, QString *err)
{
    const bool complete = QFile::exists(gameDir + "/BepInEx/core/XUnity.Common.dll")
        && hasPluginDll(gameDir, "BepInEx-IL2CPP")
        && QFile::exists(gameDir + "/BepInEx/config/AutoTranslatorConfig.ini");
    if (complete) {
        if (!ensureSmartXuatIni(gameDir, config, err)) return false;
        QString fontErr;
        if (!ensureFont(gameDir, config, &fontErr)) {
            LogManager::instance().addLog(
                QStringLiteral("⚠ ensureFont: ")
                + (fontErr.isEmpty() ? detail::text("字体部署失败", "Font deployment failed") : fontErr));
        }
        return configureTranslationLaunch(gameDir, config, true, err)
            && ensureBridge(gameDir, true, err);
    }
    QString xuat, rr;
    if (!detail::obtainZip("XUnity.AutoTranslator-BepInEx-IL2CPP-", detail::URL_XUAT_IL2CPP, &xuat, err)) return false;
    if (!detail::obtainZip("XUnity.ResourceRedirector-BepInEx-IL2CPP-", detail::URL_RR_IL2CPP, &rr, err)) return false;
    if (!detail::extractIntoGame(xuat, gameDir, err)) return false;
    if (!detail::extractIntoGame(rr, gameDir, err)) return false;
    if (!hasPluginDll(gameDir, "BepInEx-IL2CPP")) {
        if (err) *err = detail::text("解压完成但未找到 XUAT IL2CPP 插件", "Unpacked, but the XUAT IL2CPP plugin is missing");
        return false;
    }
    // 接管配置与 Mono 链路相同（键名见 Mono 版 ensureXUAT）
    if (!ensureSmartXuatIni(gameDir, config, err)) return false;
    // 已有 ini（旧模板建的）可能缺并发键，补齐防串行
    setXuatIniValue(gameDir, "General", "MaxConcurrentTranslations",
                    QString::number(config.max_concurrency), nullptr);
    setXuatIniValue(gameDir, "General", "MaxTranslationsPerRequest",
                    QString::number(config.max_batch_lines), nullptr);
    // 字体：复制/安装内置字体并清理工具托管的 XUAT 字体键（运行时多引擎字体回退由 UnityToolsBridge 提供）
    QString fontErr;
    if (!ensureFont(gameDir, config, &fontErr)) {
        LogManager::instance().addLog(
            QStringLiteral("⚠ ensureFont: ")
            + (fontErr.isEmpty() ? detail::text("字体部署失败", "Font deployment failed") : fontErr));
    }
    // IL2CPP 变体端点插件部署成功才切端点
    return configureTranslationLaunch(gameDir, config, true, err)
        && ensureBridge(gameDir, true, err);
}

bool ensureDemosaicIl2Cpp(const QString &gameDir, const QStringList &modules, QString *err)
{
    QStringList effectiveModules = modules;
    if (effectiveModules.contains(QStringLiteral("Eikanya")) && isUnity6Il2CppUrpGame(gameDir)) {
        effectiveModules.removeAll(QStringLiteral("Eikanya"));
        if (!effectiveModules.contains(QStringLiteral("DumbRenderer")))
            effectiveModules.prepend(QStringLiteral("DumbRenderer"));
        LogManager::instance().addLog(
            QStringLiteral("⚠ ") + detail::text(
                "检测到 Unity 6 IL2CPP URP 环境（Demosaic.IL2CPP.dll 存在 SRP Camera.GetCommandBuffers 崩溃风险）：已跳过部署 Demosaic.IL2CPP.dll，自动改用内置 SafeRendererDemosaic",
                "Unity 6 IL2CPP URP detected (Demosaic.IL2CPP.dll hits known SRP Camera.GetCommandBuffers crash): skipped Demosaic.IL2CPP.dll and switched to built-in SafeRendererDemosaic"));
    }
    if (!effectiveModules.isEmpty() && !QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll")) { // 全不选只做清理，无需框架
        if (err) *err = detail::text("需要先部署 BepInEx 6 IL2CPP 框架", "Install the BepInEx 6 IL2CPP framework first");
        return false;
    }
    // TEMPORARY_UPSTREAM_WORKAROUND: UUD v1.7 DumbRendererDemosaic reads renderer.material (cloning/detaching
    // materials in Naninovel/Spine/Live2D); replaced by SafeRendererDemosaic (sharedMaterials-only in UnityToolsBridge).
    const bool wantSafeRenderer = effectiveModules.contains("DumbRenderer");
    if (wantSafeRenderer && findToolFile("bridge/UnityToolsBridge-il2cpp.dll").isEmpty()) {
        if (err) *err = detail::text("缺少 %1 Bridge 产物", "The %1 bridge build is missing").arg("IL2CPP");
        return false;
    }
    // 先取得所选模块再删旧文件：下载失败时已装模块原样保留。Eikanya 官方发布即裸 DLL，直接复制
    QString eikanya;
    if (effectiveModules.contains("Eikanya") && !detail::obtainZip("Demosaic.IL2CPP", detail::URL_EIKANYA_IL2CPP, &eikanya, err, ".dll")) return false;
    return detail::removeDemosaicFiles(gameDir, effectiveModules, err)
        && (!wantSafeRenderer || ensureBridge(gameDir, true, err))
        && (effectiveModules.isEmpty() || detail::ensureSafeRendererDemosaicCfg(gameDir, wantSafeRenderer, err))
        && (eikanya.isEmpty() || (detail::copyPlugin(gameDir, eikanya, gameDir + "/BepInEx/plugins/Demosaic.IL2CPP.dll", err)
                                  && detail::tuneEikanyaDemosaicCfg(gameDir, err)));
}

bool ensureCheatSupportIl2Cpp(const QString &gameDir, QString *err, bool includeRue)
{
    if (includeRue) {
        if (!hasPluginDll(gameDir, "Bepin6.IL2CPP")) {
            if (!QFile::exists(gameDir + "/BepInEx/core/BepInEx.Unity.IL2CPP.dll")) {
                if (err) *err = detail::text("需要先部署 BepInEx 6 IL2CPP 框架", "Install the BepInEx 6 IL2CPP framework first");
                return false;
            }
            QString zip;
            if (!detail::obtainZip("RuntimeUnityEditor.Bepin6.IL2CPP_", detail::URL_RUE_IL2CPP, &zip, err)) return false;
            if (!detail::extractIntoGame(zip, gameDir, err)) return false; // zip 自带 BepInEx/plugins 前缀
            if (!hasPluginDll(gameDir, "Bepin6.IL2CPP")) {
                if (err) *err = detail::text("解压完成但未找到 RuntimeUnityEditor IL2CPP", "Unpacked, but RuntimeUnityEditor IL2CPP is missing");
                return false;
            }
        }
    } else {
        if (!detail::removeRuntimeUnityEditor(gameDir, err)) return false;
    }
    // IL2CPP chain uses the dedicated BepInEx 6 bridge; never deploy the Mono DLL.
    if (!ensureBridge(gameDir, true, err)) return false;
    return setConsoleEnabled(gameDir, false, err);
}

} // namespace deployment
