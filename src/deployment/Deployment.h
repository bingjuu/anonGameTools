#pragma once
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <functional>
#include "detect/UnityVersionProbe.h"
#include "foundation/BackupStore.h"

struct AppConfig;

// ==========================================
// anonGameTools 部署引擎：PE 架构检测 + 幂等一键部署
// ensure* 均为幂等：已部署返回 true 且不改动任何文件（例外：去马赛克每次启动按所选模块全新安装）。
// 真实测试：tests/test_deployment.cpp（设 UNITYTOOLS_VENDOR_DIR 走本地 vendor）
// ==========================================
namespace deployment {

void setLanguage(int language); // 部署错误文案：1 = 中文，其它 = English（启动页 setLanguage 同步）

// PE 头机器类型：0x014C=x86, 0x8664=x64, 0=读取失败/非 PE（调用方默认按 x64 处理）
quint16 readPEMachineType(const QString &exePath);

// 在 applicationDirPath 向上最多 6 级查找 vendor 目录（可用环境变量
// UNITYTOOLS_VENDOR_DIR 强制指定，供测试与便携布局使用），返回其中
// 文件名以 prefix 开头且以 suffix（默认 .zip；裸 DLL 组件传 .dll）结尾的第一个文件；找不到返回空串。
QString findVendorZip(const QString &prefix, const QString &suffix = ".zip");

// 从 gameDir 定位游戏主 exe（*_Data 同名 exe 优先，其次首个 exe）；找不到返回空串。
bool isIl2CppGame(const QString &gameDir); // *_Data 下存在 il2cpp_data

// 注入链路：Mono 用 BepInEx 5（一次启动），IL2CPP 用 BepInEx 6 BE（首次需生成 interop 后二次启动）
enum class Injector { Mono, Il2Cpp };
Injector detectInjector(const QString &gameDir);
bool interopGenerated(const QString &gameDir);     // BepInEx/interop 含 dll（IL2CPP 首启完成标志）
bool chainloaderSucceeded(const QString &gameDir, const QDateTime &sinceUtc = {}); // 日志含 "Chainloader startup complete"
enum class InjectionFailureKind {
    None,
    MonoPreloaderCrash,
    Il2CppUnityLibs404,
    Il2CppUnsupportedMetadata,
    Il2CppInteropFailed,
    Il2CppChainloaderFatal,
    Il2CppEarlyPreloaderCrash
};
struct InjectionFailure {
    InjectionFailureKind kind = InjectionFailureKind::None;
    QString detail;
    QString logFile;
};
InjectionFailure inspectInjectionFailure(const QString &gameDir, const QDateTime &sinceUtc, bool processExited = false);
struct PlayerLogBridgeError {
    QString exceptionLine;
    QString playerLogPath;
    QString messageZh;
    QString messageEn;
    bool detected() const { return !exceptionLine.isEmpty(); }
};
QString resolveUnityPlayerLogPath(const QString &gameDir);
PlayerLogBridgeError inspectPlayerLogBridgeErrorDetail(const QString &gameDir,
                                                       const QString &explicitPlayerLog = {},
                                                       const QDateTime &sinceUtc = {});
QString inspectPlayerLogBridgeError(const QString &gameDir,
                                    const QString &explicitPlayerLog = {},
                                    const QDateTime &sinceUtc = {});
void applyProxyEnvironment(QProcessEnvironment &env, const AppConfig &cfg);
// 去马赛克状态：调用方持有 scan，从 offset 增量读 BepInEx/LogOutput.log（文件变短 = 新一次启动重写 → 重置）
// inactive = 某模块自行停用（如 CombinedMesh 找不到替换着色器），不算加载错误
struct DemosaicScan { qint64 offset = 0; bool loaded = false, error = false, inactive = false, notFound = false; int removed = 0; QStringList lastPaths; };
void scanDemosaicLog(const QString &gameDir, DemosaicScan &scan);
// 未部署 / 已部署·未加载 / 已加载·暂未发现（按名称匹配）/ 已去除 N 处 / 加载异常 / 部分模块未生效（lang: 1=中文，其它=English）
QString demosaicStatusText(const DemosaicScan &scan, bool deployed, int lang);

// —— 启动辅助 ——
bool isPureAscii(const QString &s);                      // 是否纯 ASCII（中文/日文/全角符号均 false）
QString versionString(const QString &exePath, const QString &field);  // exe VERSIONINFO 字段
// Unity 引擎版本 / IL2CPP Metadata 版本 / Mono 裁剪库只读探测（缺失或非法输入返回 !valid()/0/false）
using UnityVersion = agt::detect::UnityVersion;
UnityVersion detectUnityVersion(const QString &gameDir);
int detectIl2CppMetadataVersion(const QString &gameDir);
bool isMonoCorlibStripped(const QString &gameDir);
QStringList locateSaveDirs(const QString &gameDir, const QString &exePath); // 常见存档目录定位
QString asciiLaunchPath(const QString &exePath, QString *err); // 非 ASCII 路径 → junction 联接到卷根纯 ASCII 路径（保留 exe 名与数据目录）；失败返回空串
QString findGameExe(const QString &gameDir);

// —— 幂等部署入口 ——
struct CorlibSources {
    QString baseUrl = QStringLiteral("https://unity.bepinex.dev/corlibs");
    QString cacheDir;
};
bool ensureBepInEx(const QString &gameDir, const QString &exePath, QString *err);
bool ensureMonoUnstrippedCorlibs(const QString &gameDir, const UnityVersion &ver,
                                 const std::function<void(const QString &)> &log = nullptr,
                                 QString *err = nullptr,
                                 const CorlibSources &sources = {});
bool configureMonoBepInExCompat(const QString &gameDir, const UnityVersion &ver,
                                bool enableHideManager, QString *err = nullptr);
bool ensureXUAT(const QString &gameDir, const AppConfig &config, QString *err);
// 去马赛克模块（按运行时可选）：Mono = SafeRendererDemosaic(DumbRenderer) + UUD 其余 5 个；IL2CPP = SafeRendererDemosaic(DumbRenderer) + Eikanya/UnityDemosaic（默认 Eikanya）
bool isUrpUnityGame(const QString &gameDir);
bool isUnity6Il2CppUrpGame(const QString &gameDir);
QStringList demosaicModules(bool il2cpp);
QStringList defaultDemosaicModules(bool il2cpp);
QStringList defaultDemosaicModules(const QString &gameDir, bool il2cpp);
// 每次启动全新安装：只删本工具发放的确切文件（各模块 DLL 及其 cfg），再只装所选模块（DLL 被占用 → 报错）
bool ensureDemosaic(const QString &gameDir, const QStringList &modules, QString *err);
// —— 去马赛克插件配置（Agent get/set_demosaic_config；只碰本工具发放的模块的 cfg）——
// 已装模块（插件 DLL 或其 cfg 在）：{module, guid, cfg, cfgExists, build（仅 Eikanya，按 sha256：v1.6.0 / v1.5.3 / unknown）,
//   entries:[{key "Section/Key", value, type, default, acceptable, description, applies "live"|"restart"}]}（取自 BepInEx 写在键上方的注释）
QJsonArray demosaicConfigs(const QString &gameDir);
// UUD「General/Mozaic search strings」：按 / 切分、去空白、丢空项（空项会匹配一切，整个场景被隐藏）；其它键原样
QString normalizeDemosaicValue(const QString &key, const QString &value);
// 只改这些键的值行（说明注释原样；节里没有的键接在该节末尾，没有的节追加到末尾，没有文件就新建）；
// 写前登记、写后结束还原点「去马赛克设置」。changes 是 "Section/Key" → 序列化后的值
bool writeDemosaicConfig(const QString &gameDir, const QString &cfg, const QList<std::pair<QString, QString>> &changes, QString *err);
// BepInEx/LogOutput.log 里去马赛克相关的条目（含多行条目的续行）
QStringList demosaicLogLines(const QString &gameDir);
bool ensureCheatSupport(const QString &gameDir, QString *err, bool includeRue = false);
bool ensureBridge(const QString &gameDir, bool il2cpp, QString *err);

// —— 部署状态检测（与 ensure* 的幂等判定一致，供启动页拖入后 ✓/✗ 展示）——
bool isBepInExDeployed(const QString &gameDir);
bool isXuatDeployed(const QString &gameDir);
bool isDemosaicDeployed(const QString &gameDir);
bool isCheatDeployed(const QString &gameDir);

// —— 已有安装的版本判定（读 ProductVersion）：Compatible = 本工具发布的版本，沿用不覆盖；
//    Incompatible = 其它版本/布局，不部署，等用户「一键清理」；version 取 '+' 之前（读不到为空）——
enum class Install { Absent, Compatible, Incompatible };
// Mono：core/BepInEx.dll 5.4.x；IL2CPP：core/BepInEx.Unity.IL2CPP.dll be.788；core 里有其它 BepInEx*.dll = 不兼容
Install bepinexInstall(const QString &gameDir, QString *version = nullptr);
// plugins/XUnity.AutoTranslator* 存在即已装；Core 5.6.2 + 本运行时的 BepInEx 插件在标准位置 = 兼容
Install xuatInstall(const QString &gameDir, QString *version = nullptr);
// 一键清理：先备份再删除。BepInEx = 整个 BepInEx 目录 + 加载器文件（IL2CPP 另含 dotnet/mono）；XUAT = 只删 XUAT 自己的文件
bool cleanIncompatible(const QString &gameDir, bool bepinex, QString *err);

// —— 备份与还原：<程序目录>/backups/<exe 名>-<游戏目录哈希>/（UNITYTOOLS_BACKUP_DIR 只供测试改指向）——
QString backupDir(const QString &gameDir);
// 改写/删除/新建游戏目录里的文件前调用：登记进当前事件的还原点（没有进行中的点就新开一个）——本事件首次遇到的原文件按内容存一份
// （blob 按 sha256 跨还原点共用），新建的文件与目录记为本工具安装；本事件已登记的路径不再处理
bool backupPaths(const QString &gameDir, const QStringList &paths, QString *err);
using BackupBatchStats = agt::backup::BackupBatchStats;
bool backupBatch(const QString &gameDir, const QStringList &paths, QString *err, BackupBatchStats *statsOut = nullptr);
// 一次事件（一键清理 / 一次启动的部署）结束：去掉其中实际没变的登记，全没变就不留这个点；有变化则以 [中文, English] 标签结束这个点；
// 随后删掉没有还原点引用的 blob
void finishRestorePoint(const QString &gameDir, const QString &chinese, const QString &english);
// 还原点，旧→新：{time（本地时间 ISO）, label [中文, English], installed, originals}；进行中（部署未结束）的点没有 label。
// round7 早期的单清单读作一个「注入」点；清单损坏 = 空数组，err 给出本地化原因
QJsonArray restorePoints(const QString &gameDir, QString *err = nullptr);
// 还原到第 point 个还原点之前（0 = 注入前）：从最新的点倒序撤销到 point——删除该点安装的（新建目录整个删，含运行时生成物）、放回原文件；
// 每撤销完一个点就从清单去掉（中断后重来从没撤销完的点接着做），之后回收不再引用的 blob，一个点都不剩就删除该游戏的备份。
// 联接/符号链接只删链接本身；清单里出游戏目录的路径跳过。earlier = 首次登记时游戏里已有本工具（更早版本）装的文件，
// 只能还原本版本记录的改动
bool restoreBackup(const QString &gameDir, QString *err, bool *earlier = nullptr, int point = 0);
// 还原到第 point 个点之前会整个删掉的、那之后本工具新建的文件夹里，不是本工具装的文件数（用户之后放入的插件、翻译缓存、运行时生成物；链接算 1 个）
int filesAddedSinceInjection(const QString &gameDir, int point = 0);

// —— IL2CPP 链路（BepInEx 6 BE，与 Mono 链路严格分开）——
struct UnityLibsSources {
    QString primaryBase = QStringLiteral("https://unity.bepinex.dev/libraries");
    QString melonBase = QStringLiteral("https://github.com/LavaGang/MelonLoader.UnityDependencies/releases/download");
    QString cacheDir;
};
bool ensureIl2CppUnityLibs(const QString &gameDir, const UnityVersion &ver,
                           const std::function<void(const QString &)> &log = nullptr,
                           QString *err = nullptr,
                           const UnityLibsSources &sources = {});
QString parseBestMinorPatchFromIndex(const QByteArray &html, int major, int minor);
bool ensureBepInExIl2Cpp(const QString &gameDir, const QString &exePath, QString *err);
// TEMPORARY_UPSTREAM_PATCH: remove when BepInEx BE merges BepInEx#1434 + Il2CppInterop#292/#297
bool ensureIl2CppMetadataCompatPatch(const QString &gameDir, int metadataVersion,
                                     QString *err = nullptr, bool *appliedOut = nullptr);
bool ensureXUATIl2Cpp(const QString &gameDir, const AppConfig &config, QString *err);
bool ensureDemosaicIl2Cpp(const QString &gameDir, const QStringList &modules, QString *err);
bool ensureCheatSupportIl2Cpp(const QString &gameDir, QString *err, bool includeRue = false);

// —— XUAT 外部端点插件（真并发）部署：把 bridge 产物复制进游戏 Translators 目录 ——
bool ensureTranslatorPlugin(const QString &gameDir, const QString &sourceDllName,
                            const QString &deployedName, QString *err);
// 端点插件 + ini 路由（Endpoint/并发/每请求行数/[Custom] Url 端口）
bool configureTranslationLaunch(const QString &gameDir, const AppConfig &config, bool il2cpp, QString *err);

// —— XUAT [Texture] 图片纹理翻译配置（不触碰其它节与用户键） ——
struct XuatTextureSettings {
    bool enableTranslation = true;
    bool enableDumping = false;
    bool enableSpriteHooking = false;
    bool loadUnmodifiedTextures = false;
    QString textureDirectory = QStringLiteral("Translation\\{Lang}\\Texture");
    QString hashStrategy = QStringLiteral("FromImageName");
};
bool readXuatTextureSettings(const QString &gameDir, XuatTextureSettings &out);
bool isXuatTextureTranslationEnabled(const QString &gameDir);
bool configureXuatTextureTranslation(const QString &gameDir,
                                     const XuatTextureSettings &settings,
                                     QString *err = nullptr,
                                     bool commitRestorePoint = true);
bool configureXuatTextureTranslation(const QString &gameDir, bool enable, QString *err = nullptr);

// —— 以下供内部复用与单元测试 ——
QDir vendorDir();
bool isSafeArchiveEntry(const QString &entry);
QString expectedSha256ForPinnedUrl(const QString &url);
const char *expectedIl2CppMetadataPatchSha256();
bool tuneEikanyaDemosaicCfg(const QString &gameDir, QString *err);
void setDownloadSha256OverrideForTest(const QString &url, const QString &sha256);
bool extractZip(const QString &zipPath, const QString &destDir, QString *err = nullptr);
bool downloadFileSync(const QString &url, const QString &dest, QString *err);
bool hasPluginDll(const QString &gameDir, const QString &nameContains); // BepInEx/plugins 递归查找
QString findToolFile(const QString &relPath); // 从 applicationDirPath 向上找随包工具文件（如 bridge/UnityToolsBridge.dll）
bool setConsoleEnabled(const QString &gameDir, bool enabled, QString *err); // BepInEx.cfg [Logging.Console] Enabled=true/false
bool writeConsoleEnabled(const QString &gameDir, QString *err); // 兼容旧测试：等价于 setConsoleEnabled(gameDir, true, err)
bool ensureFont(const QString &gameDir, const AppConfig &config, QString *err); // 内置字体部署（复制+安装+清理工具管理的 XUAT 字体键；运行时回退由 Bridge 接管）
QString pickMachineFontName(const QString &fontsDir);  // 机器级字体名选择（Unity 只枚举机器级；测试用可传自定义目录）
bool installFontMachineWide(); // Maple 机器级安装（需管理员；--install-font 提权模式与部署时静默尝试共用）
bool setXuatIniValue(const QString &gameDir, const QString &section, const QString &key,
                      const QString &value, QString *err); // AutoTranslatorConfig.ini 幂等键写入（文件存在也更新）
bool ensureSmartXuatIni(const QString &gameDir, const AppConfig &config, QString *err = nullptr); // 缺失或残缺空壳时生成完整智能探测配置并保留预设语言
bool setDoorstopIniValue(const QString &gameDir, const QString &section, const QString &key,
                         const QString &value, QString *err); // doorstop_config.ini 幂等键写入（保留注释与 CRLF，写前备份）

} // namespace deployment
