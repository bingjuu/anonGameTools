#include "deployment/Deployment.h"
#include "detail/DeploymentInternal.h"

#include "foundation/ConfigManager.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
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

QString readXuatIniValue(const QString &gameDir, const QString &section, const QString &key)
{
    QFile f(gameDir + QStringLiteral("/BepInEx/config/AutoTranslatorConfig.ini"));
    if (!f.open(QIODevice::ReadOnly)) return QString();
    QString eol;
    const QStringList lines = detail::splitIniLines(QString::fromUtf8(f.readAll()), &eol);
    const int keyLine = detail::findIniKeyLine(lines, section, key);
    if (keyLine < 0) return QString();
    return lines[keyLine].trimmed().section(QLatin1Char('='), 1).trimmed();
}

bool isToolManagedOsFontName(const QString &value, const QString &want, const QString &chosen)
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

} // namespace

// 内置字体部署（复制 + 机器/用户级安装 + 清理工具管理的 XUAT 字体键；均幂等）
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

bool ensureFont(const QString &gameDir, const AppConfig &config, QString *err)
{
    QString fontSrc = findToolFile("fonts/MapleMono-NF-CN-Regular.ttf");
    if (fontSrc.isEmpty()) fontSrc = findToolFile("MapleMono-NF-CN-Regular.ttf"); // 1.0.0 包放在包根目录（在线更新前的旧布局）
    // 用户选的字体（默认内置 Maple），启动时通过 UNITYTOOLS_FONT_NAME 交给 Bridge 运行时字体引擎
    const QString want = config.font_name.isEmpty() ? QStringLiteral("Maple Mono NF CN") : config.font_name;
    // 找不到内置 ttf 只跳过复制与安装，照样清理下方由工具托管的 XUAT 字体键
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

        // 部署时静默尝试机器级安装（让纯 ASCII 路径 C:\Windows\Fonts\MapleMono... 可用于 Tier 1 直建），失败也无妨
        if (want == QStringLiteral("Maple Mono NF CN"))
            installFontMachineWide();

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
    // Bridge 通用多引擎字体注入接管 TMP / UGUI / UI Toolkit 回退；
    // 停止向 XUAT 写入工具管理的 OverrideFont（避免 IL2CPP 触发被裁剪的 Font.CreateDynamicFontFromOSFont 崩溃），
    // 若用户手动配置了非工具管理的自定义 OverrideFont 则原样保留。
    const QString existingOverride = readXuatIniValue(gameDir, QStringLiteral("Behaviour"), QStringLiteral("OverrideFont"));
    const bool preserveUserOverride = !existingOverride.isEmpty()
        && !isToolManagedOsFontName(existingOverride, want, chosen);
    const bool ini1 = preserveUserOverride
        ? true
        : setXuatIniValue(gameDir, "Behaviour", "OverrideFont", QString(), err);
    if (!ini1) return false;

    // 仅清理工具自身写入的系统字体名或指向不存在文件的旧值，保留用户手动配置且文件存在的第三方 TMP AssetBundle 路径
    const QString existingFallback = readXuatIniValue(gameDir, QStringLiteral("Behaviour"), QStringLiteral("FallbackFontTextMeshPro"));
    const bool preserveUserBundle = !existingFallback.isEmpty()
        && !isToolManagedOsFontName(existingFallback, want, chosen)
        && QFileInfo(QDir(gameDir).filePath(existingFallback)).isFile();
    const bool ini2 = preserveUserBundle
        ? true
        : setXuatIniValue(gameDir, "Behaviour", "FallbackFontTextMeshPro", QString(), err);
    return ini2;
}

} // namespace deployment
