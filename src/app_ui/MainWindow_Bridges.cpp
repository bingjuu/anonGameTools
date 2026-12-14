// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "app_ui/MainWindow.h"
#include "app_ui/AgentPage.h"
#include "app_ui/CheatCenterWindow.h"
#include "app_ui/GameLauncherWidget.h"
#include "foundation/LogManager.h"
#include "memory/MemoryCheatEngine.h"
#include "session/SessionOrchestrator.h"
#include "ui_kit/ThemeOverlays.h"

void MainWindow::initSessionOrchestrator()
{
    m_orchestrator = new agt::session::SessionOrchestrator(m_sessions, m_localModel, this);
    m_orchestrator->setLanguage(m_currentLang);
    m_orchestrator->setConfigProvider([this]() { return getUiConfig(); });
    m_orchestrator->setSessionProviders(
        [this]() { return m_launcher ? m_launcher->sessionId() : QString(); },
        [this]() { return m_launcher ? m_launcher->sessionToken() : QString(); },
        [this]() { return m_launcher ? m_launcher->translationToken() : QString(); },
        [this]() { return m_launcher ? m_launcher->processId() : qint64(0); });
    m_orchestrator->setPidResolver([this](qint64 rootPid, const QString &targetPath) -> qint64 {
        qint64 resolved = m_memCheat ? m_memCheat->resolveRecommendedRendererPid(rootPid) : 0;
        if (resolved <= 0 && !targetPath.isEmpty()) {
            resolved = MemoryCheatEngine::findLiveUnrealShippingPid(rootPid, targetPath);
        }
        return resolved;
    });

    connect(m_orchestrator, &agt::session::SessionOrchestrator::logMessage, this, [](const QString &html) {
        LogManager::instance().addLog(html);
    });
    connect(m_orchestrator, &agt::session::SessionOrchestrator::toastRequested, this,
            [this](const QString &msg, bool isError) { showToast(this, msg, isError); });
    connect(m_orchestrator, &agt::session::SessionOrchestrator::bridgeBoundForAgent, this,
            [this](agt::spi::IGameBridge *bridge, const QJsonObject &caps) {
                if (m_agentPage && (!m_cheatCenter || !m_cheatCenter->isSessionConnected())) {
                    m_agentPage->bindGame(bridge, caps);
                }
            });
    connect(m_orchestrator, &agt::session::SessionOrchestrator::universalBridgeConnectedChanged, this,
            [this](bool connected) {
                if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                    m_cheatCenter->setUniversalBridgeConnected(connected);
                }
            });
    connect(m_orchestrator, &agt::session::SessionOrchestrator::universalTranslationStateChanged, this,
            [this](bool enabled, bool active) {
                if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                    m_cheatCenter->setUniversalTranslationState(enabled, active);
                }
            });
    connect(m_orchestrator, &agt::session::SessionOrchestrator::nativeLiveHookKindChanged, this,
            [this](const QString &kindKey) {
                if (!m_cheatCenter || !m_cheatCenter->isUniversalSession()) return;
                auto kind = CheatCenterWindow::NativeLiveHookKind::None;
                if (kindKey == QLatin1String("rgss")) kind = CheatCenterWindow::NativeLiveHookKind::Rgss;
                else if (kindKey == QLatin1String("ue4ss")) kind = CheatCenterWindow::NativeLiveHookKind::Ue4ss;
                else if (kindKey == QLatin1String("native-text")) kind = CheatCenterWindow::NativeLiveHookKind::NativeText;
                m_cheatCenter->setNativeLiveHookKind(kind);
            });
    connect(m_orchestrator, &agt::session::SessionOrchestrator::speedModeInfoChanged, this,
            [this](const QString &zhBadge, const QString &enBadge, bool speedEnabled, const QString &tone) {
                if (!m_cheatCenter || !m_cheatCenter->isUniversalSession()) return;
                const char *tonePtr = (tone == QLatin1String("success")) ? "success"
                    : (tone == QLatin1String("warning")) ? "warning"
                    : "secondary";
                m_cheatCenter->setSpeedModeInfo(zhBadge, enBadge, speedEnabled, tonePtr);
            });
    connect(m_orchestrator, &agt::session::SessionOrchestrator::speedDisplaySyncRequested, this,
            [this](double multiplier) {
                if (m_cheatCenter) m_cheatCenter->syncSpeedDisplay(multiplier);
            });
    connect(m_orchestrator, &agt::session::SessionOrchestrator::nonUnityPidChanged, this,
            [this](qint64, qint64 newPid, bool reopenUniversal) {
                if (m_launcher) m_launcher->updateNonUnityPid(newPid);
                if (m_agentPage) m_agentPage->controller().setActiveEngineProfile(m_activeEngineProfile, newPid);
                if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                    if (reopenUniversal) {
                        m_cheatCenter->openUniversalSession(m_activeEngineProfile, newPid,
                                                            m_activeEngineProfile.supportsTranslation, false);
                        syncMToolStatusUi();
                    } else {
                        m_cheatCenter->updateUniversalPid(newPid);
                    }
                }
            });

    // Startup sweepers run asynchronously post-first-frame via StartupSweeper in MainWindow.
}

bool MainWindow::applyUniversalSpeed(double multiplier, QString *errorOut, bool showUiToast)
{
    return m_orchestrator && m_orchestrator->applySpeed(multiplier, errorOut, showUiToast);
}

void MainWindow::applyUniversalTranslation(bool enabled)
{
    if (m_orchestrator) m_orchestrator->applyUniversalTranslation(enabled);
}

bool MainWindow::launchNonUnityGame(const engine::EngineProfile &profile,
                                    bool translationEnabled,
                                    bool demosaicEnabled,
                                    qint64 *pidOut,
                                    QString *errZh,
                                    QString *errEn)
{
    if (!m_orchestrator) return false;
    const bool ok = m_orchestrator->launchNonUnity(profile, translationEnabled, demosaicEnabled, pidOut, errZh, errEn);
    if (ok && profile.family == engine::RuntimeFamily::NativeMemory) {
        m_activeEngineProfile = profile;
    }
    return ok;
}

void MainWindow::applyResolvedUnrealPid(qint64 resolvedPid, const engine::EngineProfile &profile)
{
    if (m_orchestrator) m_orchestrator->applyResolvedUnrealPid(resolvedPid, profile);
}
