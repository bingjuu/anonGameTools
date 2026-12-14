#pragma once

#include "deployment/Deployment.h"

#include <QByteArray>
#include <QFileInfo>
#include <QString>
#include <QStringList>

namespace deployment {
namespace detail {

inline constexpr const char *URL_BEPINEX[] = {
    "https://github.com/BepInEx/BepInEx/releases/download/v5.4.23.6/BepInEx_win_x64_5.4.23.6.zip",
    "https://github.com/BepInEx/BepInEx/releases/download/v5.4.23.6/BepInEx_win_x86_5.4.23.6.zip"};
inline constexpr const char *URL_XUAT =
    "https://github.com/bbepis/XUnity.AutoTranslator/releases/download/v5.6.2/XUnity.AutoTranslator-BepInEx-5.6.2.zip";
inline constexpr const char *URL_RR =
    "https://github.com/bbepis/XUnity.AutoTranslator/releases/download/v5.6.2/XUnity.ResourceRedirector-BepInEx-2.1.0.zip";
inline constexpr const char *URL_UUD =
    "https://github.com/ManlyMarco/UniversalUnityDemosaics/releases/download/v1.7/UniversalUnityDemosaics_BepInEx5_v1.7.zip";
inline constexpr const char *URL_BEPINEX_IL2CPP[] = {
    "https://builds.bepinex.dev/projects/bepinex_be/788/BepInEx-Unity.IL2CPP-win-x64-6.0.0-be.788+5b766a3.zip",
    "https://builds.bepinex.dev/projects/bepinex_be/788/BepInEx-Unity.IL2CPP-win-x86-6.0.0-be.788+5b766a3.zip"};
inline constexpr const char *URL_XUAT_IL2CPP =
    "https://github.com/bbepis/XUnity.AutoTranslator/releases/download/v5.6.2/XUnity.AutoTranslator-BepInEx-IL2CPP-5.6.2.zip";
inline constexpr const char *URL_RR_IL2CPP =
    "https://github.com/bbepis/XUnity.AutoTranslator/releases/download/v5.6.2/XUnity.ResourceRedirector-BepInEx-IL2CPP-2.1.0.zip";
inline constexpr const char *URL_EIKANYA_IL2CPP =
    "https://github.com/Eikanya/UnityDemosaic/releases/download/v1.6.0/Demosaic.IL2CPP.dll";
inline constexpr const char *URL_RUE_IL2CPP =
    "https://github.com/ManlyMarco/RuntimeUnityEditor/releases/download/v6.3.2/RuntimeUnityEditor.Bepin6.IL2CPP_v6.3.2.zip";
inline constexpr const char *URL_RUE =
    "https://github.com/ManlyMarco/RuntimeUnityEditor/releases/download/v6.3.2/RuntimeUnityEditor.Bepin5_v6.3.2.zip";
inline constexpr const char *URL_IL2CPP_V108_PATCH =
    "https://github.com/bingjuu/anonGameTools/releases/download/v1.3.4/BepInEx-IL2CPP-Metadata108-Patch.zip";
inline constexpr const char *EXPECTED_IL2CPP_V108_PATCH_SHA256 =
    "5acfac51369478ffc38b18b3b3a2fdee4457a9a7096c7a41573790a8373c82ef";

QString text(const char *chinese, const char *english);

// Archive / Download / Cache
bool listAndVerifyZipEntries(const QString &zipPath, QStringList *safeRelPaths, QString *err);
bool extractIntoGame(const QString &zipPath, const QString &gameDir, QString *err);
bool extractBepInExIntoGame(const QString &zipPath, const QString &gameDir, QString *err);
bool downloadToBytes(const QString &url, QByteArray *out, int *httpStatus, QString *err, int timeoutMs = 60000);
bool isValidDllZip(const QByteArray &data);
bool obtainZip(const QString &vendorPrefix, const QString &directUrl,
               QString *zipOut, QString *err, const QString &suffix = QStringLiteral(".zip"));
QString trimTrailingSlashes(QString s);
QString resolveCacheDir(const QString &overrideDir, const QString &subDir);
bool tryFetchValidZip(const QString &url, QByteArray *out, QString *reason);
bool fetchSameMinorPatchZip(const QString &baseUrl, const UnityVersion &ver,
                            QByteArray *out, QString *matchedFile, QString *reason);
bool readValidCachedZip(const QStringList &candidates, QByteArray *out, QString *hitPath = nullptr);
bool saveCacheZip(const QString &cacheRoot, const QString &cacheZip, const QByteArray &bytes);

// Doorstop / INI
bool isDoorstopDll(const QString &path);
bool isDoorstopEnabled(const QString &gameDir);
bool hasDoorstopProxy(const QString &gameDir);
bool repairDoorstopEnabledOnly(const QString &gameDir, QString *err);
QStringList splitIniLines(const QString &raw, QString *eol);
int findIniKeyLine(const QStringList &lines, const QString &section, const QString &key,
                   int *secLineOut = nullptr, int *lastSectionLineOut = nullptr);
bool setBepInExCfgValue(const QString &gameDir, const QString &sectionName, const QString &key,
                        const QString &value, QString *err);
bool configureIl2CppUnity6BepInExCfg(const QString &gameDir, const UnityVersion &ver, QString *err = nullptr);

// Path tree / Hash
bool isLink(const QFileInfo &fi);
void listTree(const QString &dir, QStringList *out);
bool removeTree(const QString &path);
bool hasSafeRelativeSegments(const QString &rel);
bool insideGame(const QString &rel);
QString fileSha256(const QString &path);

// Shared BepInEx / Demosaic / XUAT helpers
bool removeRuntimeUnityEditor(const QString &gameDir, QString *err);
bool removeDemosaicFiles(const QString &gameDir, const QStringList &modules, QString *err);
bool ensureSafeRendererDemosaicCfg(const QString &gameDir, bool enabled, QString *err);
bool copyPlugin(const QString &gameDir, const QString &src, const QString &dst, QString *err);
bool tuneEikanyaDemosaicCfg(const QString &gameDir, QString *err);
bool writeFreshXuatIni(const QString &gameDir, const AppConfig &config, QString *err);

} // namespace detail
} // namespace deployment
