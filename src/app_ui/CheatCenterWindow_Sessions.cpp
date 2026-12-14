#include "app_ui/CheatCenterWindow.h"
#include "detail/CheatCenterWindowInternal.h"

#include "detect/EngineDescriptor.h"
#include "ui_kit/ConsolePresentation.h"
#include "ui_kit/Theme.h"
#include "offline_workshop/OfflineCodecs.h"

#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>

using namespace cheatcenter_detail;

void CheatCenterWindow::applyCardMode(bool universalNonUnity)
{
    for (QWidget *w : m_unityValuesWidgets) w->setVisible(!universalNonUnity);
    m_capabilityStatus->setVisible(!universalNonUnity);
    m_evidence->setVisible(!universalNonUnity);
    m_quickActionsWidget->setVisible(universalNonUnity);
    const auto *desc = agt::detect::findEngineDescriptor(m_activeProfile.kind);
    const bool isRpgWeb = universalNonUnity
        && desc && QLatin1String(desc->gameDataKey) == QLatin1String("rpgmaker-mv-mz");
    m_rpgQuickWidget->setVisible(isRpgWeb);
    const bool zh = m_lang == 1;
    m_valuesTitle->setText(universalNonUnity
        ? (zh ? QStringLiteral("快捷操作") : QStringLiteral("Quick actions"))
        : (zh ? QStringLiteral("数值修改") : QStringLiteral("Values")));
}

void CheatCenterWindow::openSession(const GameSession &session)
{
    m_universalMode = false;
    m_universalPid = session.pid;
    m_universalTranslationSupported = true;
    m_universalBridgeConnected = false;
    m_nativeLiveHookKind = NativeLiveHookKind::None;
    m_activeProfile = {};
    m_activeProfile.family = engine::RuntimeFamily::Unity;
    applyCardMode(false);
    setRowVisible(m_translationRowWidget, true);
    setRowVisible(m_mtoolRow, !m_gameDir.isEmpty());
    if (m_offlineWorkshopBtn) m_offlineWorkshopBtn->hide();
    setSpeedModeInfo(QStringLiteral("原生调速 (Unity Time.timeScale)"),
                     QStringLiteral("Native speed (Unity Time.timeScale)"),
                     true, "secondary");
    clearObjectView();
    if (auto *bridge = ensureUnityBridge()) {
        agt::spi::BridgeAttachParams ap;
        ap.session = session;
        bridge->attachSync(ap);
    }
    m_capabilities = {};
    m_capabilityStatus->clear();
    m_status->setText(QString("PID %1 · %2 · %3").arg(session.pid).arg(session.runtime, consoleui::text(m_lang, "读取能力中", "Reading capabilities")));
    m_lastTranslationState = {};
    m_translationRecheck = false;
    m_translationError.clear();
    ++m_translationSerial;
    setTranslationWord(Checking);
    m_translationNotDeployed = false;
    m_translationPreference->setEnabled(true);
    send("/capabilities", "capabilities");
    send("/translation/state", "translation");
    setRowVisible(m_speedRow, false);
    if (m_bridge) m_bridge->invoke("/time/scale", "GET"); // 显示游戏实际倍率，不假定 1×
    refreshDemosaicStatus();
    m_demosaicTimer->start();
}

void CheatCenterWindow::openUniversalSession(const engine::EngineProfile &profile,
                                             qint64 pid,
                                             bool translationSupported,
                                             bool bridgeConnected)
{
    m_demosaicTimer->stop();
    if (m_bridge) m_bridge->cancelSession();
    m_capabilities = {};
    clearObjectView();

    m_activeProfile = profile;
    m_universalPid = pid;
    m_universalTranslationSupported = translationSupported;
    m_universalBridgeConnected = bridgeConnected;
    m_nativeLiveHookKind = NativeLiveHookKind::None;
    m_gameDir = profile.gameDir;

    const bool nonUnity = (profile.family != engine::RuntimeFamily::Unity);
    m_universalMode = nonUnity;
    applyCardMode(nonUnity);

    const bool hasOfflineCodec = profile.isValid() && workshop::OfflineCodecRegistry::findCodec(profile) != nullptr;
    setRowVisible(m_translationRowWidget, translationSupported);
    setRowVisible(m_mtoolRow, translationSupported || hasOfflineCodec);
    if (m_offlineWorkshopBtn) m_offlineWorkshopBtn->setVisible(hasOfflineCodec);
    m_translationNotDeployed = !translationSupported;
    m_translationPreference->setEnabled(translationSupported);
    if (translationSupported) {
        setTranslationWord(bridgeConnected ? On : Checking);
    } else {
        setTranslationWord(NotConnected);
    }

    setRowVisible(m_demosaicRow, true);
    if (nonUnity) {
        if (profile.supportsDemosaic) {
            m_demosaicStatus->setText(consoleui::text(m_lang, "支持无损遮罩去码", "Lossless overlay demosaic"));
            Theme::setTone(m_demosaicStatus, "secondary");
        } else {
            m_demosaicStatus->setText(consoleui::text(m_lang, "可由 AnonAgent 诊断", "Diagnosable via AnonAgent"));
            Theme::setTone(m_demosaicStatus, "secondary");
        }
        m_demosaicStatus->setToolTip(QString());
    } else {
        refreshDemosaicStatus();
    }

    setSpeed(100, false);
    const auto *desc = agt::detect::findEngineDescriptor(profile.kind);
    const QLatin1String speedKey(desc && desc->speedStrategyKey ? desc->speedStrategyKey : "");
    if (speedKey == QLatin1String("web-cdp") || speedKey == QLatin1String("renpy")) {
        setSpeedModeInfo(QStringLiteral("原生调速"), QStringLiteral("Native speed"), true,
                         bridgeConnected ? "success" : "secondary");
    } else if (speedKey == QLatin1String("native-speedhack") || profile.family == engine::RuntimeFamily::NativeMemory) {
        if (profile.hasAntiCheat) {
            setSpeedModeInfo(QStringLiteral("反作弊保护：禁用调速"),
                             QStringLiteral("Anti-cheat protection: speed disabled"),
                             false, "warning");
        } else {
            setSpeedModeInfo(QStringLiteral("按需 Speedhack（1× 零注入）"),
                             QStringLiteral("On-demand Speedhack (0 injection at 1×)"),
                             true, "secondary");
        }
    } else {
        setSpeedModeInfo(QStringLiteral("原生调速"), QStringLiteral("Native speed"), true, "secondary");
    }
    setRowVisible(m_speedRow, true);
    emit speedControlChanged(m_speedEnabled);
    setRowVisible(m_hooksStatus->parentWidget(), false);
    setRowVisible(m_gameDataRow, !m_gameDataSummary.isEmpty());
    refreshUniversalHeader();
    refreshMToolLabel();
    {
        QSignalBlocker b(m_rpgNoclipSwitch);
        m_rpgNoclipSwitch->setChecked(false);
    }
    m_rpgGoldEdit->clear();
}

QString CheatCenterWindow::nativeLiveHookReadyText() const
{
    switch (m_nativeLiveHookKind) {
    case NativeLiveHookKind::Rgss:
        return consoleui::text(m_lang, "RGSS 实时钩子已就绪", "RGSS live hook ready");
    case NativeLiveHookKind::Ue4ss:
        return consoleui::text(m_lang, "UE4SS 翻译桥已就绪", "UE4SS translation bridge ready");
    case NativeLiveHookKind::NativeText:
        return consoleui::text(m_lang, "原位文本钩子已就绪", "In-place text hook ready");
    case NativeLiveHookKind::None: {
        const auto *desc = agt::detect::findEngineDescriptor(m_activeProfile.kind);
        if (desc && QLatin1String(desc->bridgeKey) == QLatin1String("rgss")) {
            return consoleui::text(m_lang, "RGSS 实时钩子已就绪", "RGSS live hook ready");
        }
        return {};
    }
    }
    return {};
}

void CheatCenterWindow::setNativeLiveHookKind(NativeLiveHookKind kind)
{
    m_nativeLiveHookKind = kind;
    if (!m_universalMode) return;
    refreshUniversalHeader();
    const QString readyText = nativeLiveHookReadyText();
    if (m_universalTranslationSupported && m_universalBridgeConnected
        && m_translationPreference->isChecked() && !readyText.isEmpty()) {
        m_translationStatus->setText(readyText);
    }
}

void CheatCenterWindow::updateUniversalPid(qint64 pid)
{
    if (!m_universalMode || pid <= 0 || pid == m_universalPid) return;
    m_universalPid = pid;
    refreshUniversalHeader();
}

void CheatCenterWindow::refreshUniversalHeader()
{
    if (!m_universalMode) return;
    const QString eng = m_activeProfile.displayName.isEmpty()
        ? (m_activeProfile.kind != engine::EngineKind::Unknown
               ? agt::detect::descriptorDisplayName(m_activeProfile.kind, m_lang)
               : engine::familyDisplayName(m_activeProfile.family, m_lang))
        : m_activeProfile.displayName;
    QString stateStr;
    const QString nativeReady = nativeLiveHookReadyText();
    if (m_activeProfile.family == engine::RuntimeFamily::NativeMemory && m_universalBridgeConnected && !nativeReady.isEmpty()) {
        stateStr = nativeReady;
    } else if (m_activeProfile.family == engine::RuntimeFamily::NativeMemory) {
        stateStr = consoleui::text(m_lang, "原生进程已附着", "Native process attached");
    } else if (m_universalBridgeConnected) {
        stateStr = consoleui::text(m_lang, "桥接已连接", "Bridge connected");
    } else {
        stateStr = consoleui::text(m_lang, "桥接连接中…", "Connecting bridge…");
    }
    m_status->setText(QStringLiteral("PID %1 · %2 · %3").arg(m_universalPid).arg(eng, stateStr));
}

void CheatCenterWindow::setUniversalTranslationState(bool enabled, bool active)
{
    if (!m_universalMode) return;
    {
        QSignalBlocker b(m_translationPreference);
        m_translationPreference->setChecked(enabled);
    }
    setTranslationWord(enabled ? (active ? On : Checking) : Off);
    if (enabled && active && m_activeProfile.family == engine::RuntimeFamily::NativeMemory) {
        const QString readyText = nativeLiveHookReadyText();
        if (!readyText.isEmpty()) {
            m_translationStatus->setText(readyText);
        }
    }
}

void CheatCenterWindow::setUniversalBridgeConnected(bool connected)
{
    if (!m_universalMode) return;
    m_universalBridgeConnected = connected;
    refreshUniversalHeader();
    if (m_activeProfile.family == engine::RuntimeFamily::WebCdp || m_activeProfile.family == engine::RuntimeFamily::RenPy) {
        setSpeedModeInfo(QStringLiteral("原生调速"), QStringLiteral("Native speed"), true,
                         connected ? "success" : "secondary");
    }
    if (m_universalTranslationSupported) {
        setTranslationWord(m_translationPreference->isChecked() ? (connected ? On : Checking) : Off);
        if (connected && m_translationPreference->isChecked()
            && m_activeProfile.family == engine::RuntimeFamily::NativeMemory) {
            const QString readyText = nativeLiveHookReadyText();
            if (!readyText.isEmpty()) {
                m_translationStatus->setText(readyText);
            }
        }
    }
}

void CheatCenterWindow::setSpeedModeInfo(const QString &zhBadge, const QString &enBadge, bool speedEnabled, const char *tone)
{
    m_speedBadgeZh = zhBadge;
    m_speedBadgeEn = enBadge;
    m_speedBadgeTone = tone ? tone : "secondary";
    m_speedEnabled = speedEnabled;
    m_speedSlider->setEnabled(speedEnabled);
    for (auto *btn : m_speedPresets) btn->setEnabled(speedEnabled);
    refreshSpeedModeLabel();
}

void CheatCenterWindow::refreshSpeedModeLabel()
{
    const QString text = (m_lang == 1) ? m_speedBadgeZh : m_speedBadgeEn;
    m_speedModeBadge->setText(text);
    Theme::setTone(m_speedModeBadge, m_speedBadgeTone);
    m_speedModeBadge->setVisible(!text.isEmpty());
}

void CheatCenterWindow::setMToolStatus(int fileCount, quint64 entryCount, quint64 recordedCount, bool recordingEnabled)
{
    m_mtoolFileCount = fileCount;
    m_mtoolEntryCount = entryCount;
    m_mtoolRecordedCount = recordedCount;
    m_mtoolRecordingEnabled = recordingEnabled;
    {
        QSignalBlocker b(m_mtoolRecordCheck);
        m_mtoolRecordCheck->setChecked(recordingEnabled);
    }
    refreshMToolLabel();
}

void CheatCenterWindow::refreshMToolLabel()
{
    const bool zh = (m_lang == 1);
    QString text;
    const char *tone = "secondary";
    if (m_mtoolEntryCount > 0 && m_mtoolRecordedCount > 0) {
        text = zh
            ? QStringLiteral("已加载 %1 条 · 已录制 %2 条").arg(m_mtoolEntryCount).arg(m_mtoolRecordedCount)
            : QStringLiteral("%1 loaded · %2 recorded").arg(m_mtoolEntryCount).arg(m_mtoolRecordedCount);
        tone = "success";
    } else if (m_mtoolEntryCount > 0) {
        text = zh
            ? QStringLiteral("已加载 %1 条").arg(m_mtoolEntryCount)
            : QStringLiteral("%1 entries loaded").arg(m_mtoolEntryCount);
        tone = "success";
    } else if (m_mtoolRecordedCount > 0) {
        text = zh
            ? QStringLiteral("已录制 %1 条").arg(m_mtoolRecordedCount)
            : QStringLiteral("%1 entries recorded").arg(m_mtoolRecordedCount);
        tone = "success";
    } else if (m_mtoolFileCount > 0) {
        text = zh
            ? QStringLiteral("已绑定 %1 个文件（加载中…）").arg(m_mtoolFileCount)
            : QStringLiteral("%1 file(s) bound (loading…)").arg(m_mtoolFileCount);
    } else {
        text = zh ? QStringLiteral("未导入") : QStringLiteral("Not imported");
    }
    m_mtoolStatus->setText(text);
    Theme::setTone(m_mtoolStatus, tone);
    m_mtoolClearBtn->setEnabled(m_mtoolFileCount > 0 || m_mtoolEntryCount > 0);
    m_mtoolExportBtn->setEnabled(m_mtoolEntryCount > 0 || m_mtoolRecordedCount > 0);
}

void CheatCenterWindow::setGameDataSummary(const QString &summary)
{
    m_gameDataSummary = summary.trimmed();
    m_gameDataStatus->setText(m_gameDataSummary);
    setRowVisible(m_gameDataRow, !m_gameDataSummary.isEmpty());
}

void CheatCenterWindow::closeSession(const QString &reason)
{
    m_demosaicTimer->stop();
    // 换选游戏/等待握手时游戏仍在运行：趁桥还在，把游戏恢复 1× 并撤销钩子再断开
    if (!m_universalMode && m_bridge && m_bridge->isConnected()) {
        m_bridge->detach();
    } else if (m_bridge) {
        m_bridge->cancelSession();
    }
    m_universalMode = false;
    m_universalTranslationSupported = false;
    m_universalBridgeConnected = false;
    m_nativeLiveHookKind = NativeLiveHookKind::None;
    m_universalPid = 0;
    m_activeProfile = {};
    applyCardMode(false);
    setSpeedModeInfo(QString(), QString(), true, "secondary");
    setSpeed(100, false);
    setRowVisible(m_translationRowWidget, true);
    setRowVisible(m_mtoolRow, false);
    if (m_offlineWorkshopBtn) m_offlineWorkshopBtn->hide();
    setRowVisible(m_speedRow, false);
    setRowVisible(m_gameDataRow, false);
    m_hookNames.clear();
    setRowVisible(m_hooksStatus->parentWidget(), false);
    if (m_bridge) m_bridge->cancelSession();
    m_capabilities = {};
    clearObjectView();
    m_capabilityStatus->clear();
    m_status->setText(consoleui::text(m_lang, "游戏控制连接已断开", "Game control disconnected"));
    m_status->setToolTip(reason);
    setTranslationWord(NotConnected);
    updateObjectControls();
    m_translationNotDeployed = false;
    m_translationPreference->setEnabled(true);
}

void CheatCenterWindow::setGameDirectory(const QString &gameDir)
{
    m_gameDir = gameDir;
    m_demosaicScan = {};
    if (!m_universalMode) {
        refreshDemosaicStatus();
    }
}

void CheatCenterWindow::refreshDemosaicStatus()
{
    if (m_universalMode) return;
    if (m_bridge && m_bridge->isConnected()) m_bridge->invoke("/hooks", "GET");
    setRowVisible(m_demosaicRow, !m_gameDir.isEmpty());
    if (m_gameDir.isEmpty()) return;
    deployment::scanDemosaicLog(m_gameDir, m_demosaicScan);
    m_demosaicStatus->setText(deployment::demosaicStatusText(m_demosaicScan, deployment::isDemosaicDeployed(m_gameDir), m_lang));
    m_demosaicStatus->setToolTip(m_demosaicScan.lastPaths.join('\n'));
    Theme::setTone(m_demosaicStatus, m_demosaicScan.removed > 0 ? "success" : m_demosaicScan.error ? "warning" : "secondary");
}

void CheatCenterWindow::setSpeed(int hundredths, bool post)
{
    {
        QSignalBlocker blocker(m_speedSlider);
        m_speedSlider->setValue(hundredths);
    }
    m_speedValue->setText(QString::number(hundredths / 100.0, 'f', hundredths % 10 ? 2 : 1) + QStringLiteral("×"));
    for (auto *button : m_speedPresets) button->setChecked(button->property("speed").toInt() == hundredths);
    if (post) {
        const double mult = hundredths / 100.0;
        if (m_universalMode) {
            if (m_speedEnabled) emit universalSpeedRequested(mult);
        } else if (m_bridge) {
            m_bridge->setSpeedMultiplier(mult);
        }
    }
}

void CheatCenterWindow::stepSpeed(int direction)
{
    if (m_speedRow->isHidden() || !m_speedEnabled) return; // 无 timeScale 能力或反作弊禁用
    const int current = m_speedSlider->value();
    int target = direction == 0 ? 100 : current;
    if (direction > 0) for (const int preset : kSpeedPresets) if (preset > current) { target = preset; break; }
    if (direction < 0) for (const int preset : kSpeedPresets) if (preset < current) target = preset;
    setSpeed(target, true);
}

void CheatCenterWindow::syncSpeedDisplay(double multiplier)
{
    const int hundredths = qBound(m_speedSlider ? m_speedSlider->minimum() : 10,
                                  qRound(multiplier * 100.0),
                                  m_speedSlider ? m_speedSlider->maximum() : 1000);
    setSpeed(hundredths, false);
}
