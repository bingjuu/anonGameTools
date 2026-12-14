#pragma once

#include "deployment/Deployment.h"
#include "ui_kit/Theme.h"
#include "foundation/ProcessSupervisor.h"

#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QLayout>
#include <QString>

namespace gamelauncher_detail {

// 文本为空时隐藏，避免拖放区/脚注下方留空白；tone 缺省为 secondary
inline void setLabelText(QLabel *label, const QString &text, const char *tone = "secondary")
{
    label->setText(text);
    Theme::setTone(label, tone);
    label->setVisible(!text.isEmpty());
}

// 路径里没有空格时折行标签无处可断，最小宽度 = 整条路径宽，窄窗口会被撑出横向滚动；
// 在每个分隔符后插零宽空格，给折行留断点（只影响显示）
inline QString breakablePath(const QString &path)
{
    return QString(path).replace(QLatin1Char('\\'), QString(QLatin1Char('\\')) + QChar(0x200B)); // U+200B 零宽空格
}

inline QString normalizedDirKey(const QString &dir)
{
    return dir.isEmpty() ? QString() : QDir::cleanPath(dir).toLower();
}

// 清空存档面板旧行：先隐藏再 deleteLater（下载期间的嵌套事件循环会推迟删除，未隐藏的旧行会与新行重叠）；
// 行可能是嵌套布局（标签 + 打开按钮），其控件挂在卡片上，需递归处理
inline void clearRows(QLayout *layout)
{
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        if (QLayout *child = item->layout()) clearRows(child);
        delete item;
    }
}

// 进程判活：OpenProcess 成功不代表活着（终止后的进程对象在有句柄引用期间仍可打开），
// 必须查退出码；打不开时 ERROR_INVALID_PARAMETER=pid 不存在（已退出），其它错误按活着处理
inline bool isProcessAlive(qint64 pid)
{
    return agt::proc::isProcessAliveWin32(pid);
}

// 已装不兼容版本的提示（D1/D2）：lang 1 = 中文；版本读不到时写「未知」
inline QString incompatiblePrompt(bool bepinex, QString version, int lang)
{
    const QString name = bepinex ? QStringLiteral("BepInEx") : QStringLiteral("XUAT");
    if (version.isEmpty()) version = lang == 1 ? QStringLiteral("未知") : QStringLiteral("unknown");
    return lang == 1 ? QStringLiteral("该游戏已安装不兼容的 %1（版本 %2），请先移除").arg(name, version)
                     : QStringLiteral("This game has an incompatible %1 (version %2) installed; remove it first").arg(name, version);
}

// 将实时日志失败诊断转为中英文可读提示
inline void formatInjectionFailure(const deployment::InjectionFailure &failure, QString *zhOut, QString *enOut)
{
    const bool hasLogFile = !failure.logFile.isEmpty();
    const QString logName = hasLogFile
                                ? QFileInfo(failure.logFile).fileName()
                                : QStringLiteral("BepInEx/LogOutput.log");
    const QString suffix = failure.detail.isEmpty() ? QString() : (QStringLiteral("：") + failure.detail);
    const QString enSuffix = failure.detail.isEmpty() ? QString() : (QStringLiteral(": ") + failure.detail);
    switch (failure.kind) {
    case deployment::InjectionFailureKind::MonoPreloaderCrash:
        *zhOut = QStringLiteral("BepInEx Mono 预加载崩溃（可能是游戏裁剪了 mscorlib 或运行时不兼容），详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("BepInEx Mono preloader crashed (likely stripped mscorlib or runtime mismatch); see %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::Il2CppUnityLibs404:
        *zhOut = QStringLiteral("IL2CPP Unity 基础库下载失败（404），请检查网络/代理或等待社区发布对应 Unity 版本基础库，详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("IL2CPP Unity libraries download failed (404); check network/proxy or wait for upstream support. See %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::Il2CppUnsupportedMetadata:
        *zhOut = QStringLiteral("BepInEx 6 / Cpp2IL 暂不支持该游戏的 IL2CPP Metadata 版本，详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("BepInEx 6 / Cpp2IL does not yet support this game's IL2CPP metadata version. See %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::Il2CppInteropFailed:
        *zhOut = QStringLiteral("IL2CPP Interop 注入组件生成失败，详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("IL2CPP interop generation failed. See %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::Il2CppChainloaderFatal:
        *zhOut = QStringLiteral("BepInEx IL2CPP 加载器发生致命错误，详见 %1%2").arg(logName, suffix);
        *enOut = QStringLiteral("BepInEx IL2CPP chainloader encountered a fatal error. See %1%2").arg(logName, enSuffix);
        break;
    case deployment::InjectionFailureKind::Il2CppEarlyPreloaderCrash:
        if (hasLogFile) {
            *zhOut = QStringLiteral("BepInEx 6 IL2CPP 在引擎初始化阶段提前崩溃（未到达插件加载阶段），请检查兼容补丁或先关闭 BepInEx 注入验证游戏本体，详见 %1").arg(logName);
            *enOut = QStringLiteral("BepInEx 6 IL2CPP crashed early during engine initialization before plugin loading; check compatibility patch updates or disable BepInEx injection to verify the base game. See %1").arg(logName);
        } else {
            *zhOut = QStringLiteral("BepInEx 6 IL2CPP 在引擎初始化阶段提前崩溃（尚未生成 BepInEx 日志），请检查兼容补丁或先关闭 BepInEx 注入验证游戏本体");
            *enOut = QStringLiteral("BepInEx 6 IL2CPP crashed early during engine initialization before any BepInEx log was created; check compatibility patch updates or disable BepInEx injection to verify the base game.");
        }
        break;
    case deployment::InjectionFailureKind::None:
        break;
    }
}

} // namespace gamelauncher_detail
