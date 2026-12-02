#include "MainWindow.h"
#include "AgentPage.h"
#include "CheatBridgeClient.h"
#include "CheatCenterWindow.h"
#include "Deployment.h"
#include "GameLauncherWidget.h"
#include "GameSessionCoordinator.h"
#include "LogManager.h"
#include "MemoryCheatEngine.h"
#include "NativeSpeedhack.h"
#include "NativeTextBridge.h"
#include "RenPyBridge.h"
#include "RgssLiveBridge.h"
#include "ThemeOverlays.h"
#include "WebCdpBridge.h"
#include <QElapsedTimer>
#include <QFile>
#include <QPointer>
#include <QTimer>
#include <windows.h>

bool MainWindow::applyUniversalSpeed(double multiplier, QString *errorOut, bool showUiToast)
{
    const auto family = m_activeEngineProfile.family;
    if (family == engine::RuntimeFamily::Unity) {
        if (m_cheatCenter && m_cheatCenter->isSessionConnected()) {
            m_cheatCenter->client()->request(QStringLiteral("/time/scale"), QByteArrayLiteral("POST"),
                                             QJsonObject{{QStringLiteral("multiplier"), multiplier}});
            return true;
        }
        if (errorOut) *errorOut = QStringLiteral("Unity bridge is not connected");
        return false; // Unity 始终走原生 Time.timeScale，绝不注入 Speedhack DLL
    }
    if (family == engine::RuntimeFamily::WebCdp) {
        if (m_webCdpBridge && m_webCdpBridge->isConnected()) {
            m_webCdpBridge->request(QStringLiteral("speed.set"),
                                    QJsonObject{{QStringLiteral("multiplier"), multiplier}},
                                    {});
            return true;
        }
        if (m_webCdpSpeedFallbackNative) {
            const qint64 pid = m_activeNonUnityPid > 0 ? m_activeNonUnityPid : (m_launcher ? m_launcher->processId() : 0);
            if (pid > 0 && m_nativeSpeedhack) {
                QString err;
                if (!m_nativeSpeedhack->setSpeed(pid, multiplier, m_activeEngineProfile.hasAntiCheat, &err)) {
                    const QString reason = err.isEmpty() ? QStringLiteral("Native Speedhack fallback failed") : err;
                    if (errorOut) *errorOut = reason;
                    LogManager::instance().addLog(t("⚠ 调速失败：%1", "⚠ Speed change failed: %1").arg(reason.toHtmlEscaped()));
                    if (showUiToast) showToast(this, reason, true);
                    return false;
                }
                if (m_cheatCenter && m_cheatCenter->isUniversalSession() && m_nativeSpeedhack->isInjected(pid)) {
                    m_cheatCenter->setSpeedModeInfo(
                        QStringLiteral("按需 Speedhack（已激活 · %1×）").arg(multiplier, 0, 'f', 1),
                        QStringLiteral("On-demand Speedhack (active · %1×)").arg(multiplier, 0, 'f', 1),
                        true, "success");
                }
                return true;
            }
        }
        const QString msg = t("Web CDP 桥接连接中，请稍候调速", "Web CDP bridge is still connecting; try again in a moment");
        if (errorOut) *errorOut = msg;
        if (showUiToast) showToast(this, msg, true);
        return false; // CDP 握手进行中绝不提前回退原生注入
    }
    if (family == engine::RuntimeFamily::RenPy) {
        if (m_renPyBridge && m_renPyBridge->isConnected()) {
            m_renPyBridge->setSpeed(multiplier);
            return true;
        }
        const QString msg = t("Ren'Py 桥接连接中，请稍候调速", "Ren'Py bridge is still connecting; try again in a moment");
        if (errorOut) *errorOut = msg;
        if (showUiToast) showToast(this, msg, true);
        return false; // Ren'Py 阵营永不回退到原生 DLL 注入
    }
    if (family != engine::RuntimeFamily::NativeMemory) {
        if (errorOut) *errorOut = QStringLiteral("No active game session for speed control");
        return false;
    }
    const qint64 pid = resolveEffectiveNativePid();
    if (pid <= 0 || !m_nativeSpeedhack) {
        if (errorOut) *errorOut = QStringLiteral("Native game process is not running");
        return false;
    }
    QString err;
    if (!m_nativeSpeedhack->setSpeed(pid, multiplier, m_activeEngineProfile.hasAntiCheat, &err)) {
        const QString reason = err.isEmpty() ? QStringLiteral("Native Speedhack failed") : err;
        if (errorOut) *errorOut = reason;
        LogManager::instance().addLog(t("⚠ 调速失败：%1", "⚠ Speed change failed: %1").arg(reason.toHtmlEscaped()));
        if (showUiToast) showToast(this, reason, true);
        return false;
    }
    if (m_cheatCenter && m_cheatCenter->isUniversalSession() && m_nativeSpeedhack->isInjected(pid)) {
        m_cheatCenter->setSpeedModeInfo(QStringLiteral("原生 Speedhack（已激活）"),
                                        QStringLiteral("Native Speedhack (active)"),
                                        true, "success");
    }
    return true;
}

void MainWindow::restoreNonUnitySpeedSync()
{
    if (m_webCdpBridge && m_webCdpBridge->isConnected()) {
        m_webCdpBridge->requestSync(QStringLiteral("speed.set"),
                                    QJsonObject{{QStringLiteral("multiplier"), 1.0}},
                                    1500);
    }
    if (m_renPyBridge && m_renPyBridge->isConnected()) {
        m_renPyBridge->setSpeedSync(1.0, 1500);
    }
}

void MainWindow::applyUniversalTranslation(bool enabled)
{
    const auto family = m_activeEngineProfile.family;
    if (family == engine::RuntimeFamily::WebCdp) {
        const QString sid = m_launcher ? m_launcher->sessionId() : QString();
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (enabled && !m_sessions->hasEnabledOwner()) return; // translationStartFailed fired synchronously
        }
        if (m_webCdpBridge && m_webCdpBridge->isConnected()) {
            m_webCdpBridge->setTranslationEnabled(enabled);
        }
        if (!enabled && m_sessions && !sid.isEmpty()) {
            m_sessions->translationOffConfirmed(sid);
        }
        return;
    }
    if (family == engine::RuntimeFamily::RenPy) {
        const QString sid = m_renPyTranslationSessionId;
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (enabled && !m_sessions->hasEnabledOwner()) return; // translationStartFailed fired synchronously
        }
        if (m_renPyBridge && m_renPyBridge->isConnected()) {
            QPointer<MainWindow> self(this);
            m_renPyBridge->request(
                QStringLiteral("POST"),
                QStringLiteral("/config/update"),
                QJsonObject{{QStringLiteral("translationEnabled"), enabled}},
                [self, enabled, sid](const QJsonObject &) {
                    if (!self || enabled || !self->m_sessions || sid.isEmpty()) return;
                    self->m_sessions->translationOffConfirmed(sid);
                });
        } else if (!enabled && m_sessions && !sid.isEmpty()) {
            m_sessions->translationOffConfirmed(sid);
        }
        return;
    }
    if (m_activeEngineProfile.kind == engine::EngineKind::RpgMakerRuby) {
        const QString sid = !m_rgssTranslationSessionId.isEmpty()
                                ? m_rgssTranslationSessionId
                                : (m_launcher ? m_launcher->sessionId() : QString());
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (enabled && !m_sessions->hasEnabledOwner()) return; // translationStartFailed fired synchronously
        }
        if (enabled) {
            const qint64 pid = m_activeNonUnityPid > 0 ? m_activeNonUnityPid : (m_launcher ? m_launcher->processId() : 0);
            if (m_rgssBridge && pid > 0 && !m_rgssBridge->isAttached(pid)) {
                const AppConfig uiCfg = getUiConfig();
                const QString translationToken = m_launcher ? m_launcher->translationToken() : QString();
                QPointer<MainWindow> self(this);
                m_rgssBridge->attachAsync(
                    pid, m_activeEngineProfile.gameDir, uiCfg.port, sid,
                    translationToken, true, m_activeEngineProfile.hasAntiCheat,
                    [self, sid](bool ok, const QString &err) {
                        if (!self || self->m_isClosing) return;
                        if (!ok) {
                            LogManager::instance().addLog(self->t("⚠ RGSS 实时翻译钩子挂载失败：%1",
                                                                  "⚠ RGSS live translation hook attach failed: %1")
                                                              .arg(err.toHtmlEscaped()));
                            showToast(self, err, true);
                            if (self->m_cheatCenter && self->m_cheatCenter->isUniversalSession()) {
                                self->m_cheatCenter->setUniversalTranslationState(false, false);
                            }
                            if (self->m_sessions && !sid.isEmpty()) {
                                self->m_sessions->translationPreferenceChanged(false, sid);
                                self->m_sessions->translationOffConfirmed(sid);
                            }
                            return;
                        }
                        if (self->m_cheatCenter && self->m_cheatCenter->isUniversalSession()) {
                            self->m_cheatCenter->setUniversalTranslationState(true, self->m_rgssBridge->isHooksReady());
                        }
                    });
            } else if (m_rgssBridge) {
                m_rgssBridge->setEnabled(true);
                if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                    m_cheatCenter->setUniversalTranslationState(true, m_rgssBridge->isHooksReady());
                }
            }
        } else {
            if (m_rgssBridge) {
                m_rgssBridge->setEnabled(false);
            }
            if (m_sessions && !sid.isEmpty()) {
                m_sessions->translationOffConfirmed(sid);
            }
        }
        return;
    }
    if (family == engine::RuntimeFamily::NativeMemory) {
        const QString sid = !m_nativeTranslationSessionId.isEmpty()
                                ? m_nativeTranslationSessionId
                                : (m_launcher ? m_launcher->sessionId() : QString());
        // Track A: Unreal Engine with cooperative UE4SS Lua mod mounted
        if (m_activeEngineProfile.kind == engine::EngineKind::Unreal
            && m_ue4ssSession.has_value() && m_ue4ssSession->isMounted()) {
            QString err;
            if (!Ue4ssLiveBridge::updateRuntimeEnabled(*m_ue4ssSession, enabled, &err)) {
                LogManager::instance().addLog(t("⚠ UE4SS 实时翻译开关切换失败：%1",
                                                "⚠ UE4SS live translation toggle failed: %1")
                                                  .arg(err.toHtmlEscaped()));
                showToast(this, err, true);
                m_nativeTranslationDesired = m_ue4ssEnabled;
                if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                    m_cheatCenter->setNativeLiveHookKind(CheatCenterWindow::NativeLiveHookKind::Ue4ss);
                    m_cheatCenter->setUniversalBridgeConnected(true);
                    m_cheatCenter->setUniversalTranslationState(m_ue4ssEnabled, m_ue4ssEnabled);
                }
                return;
            }
            m_ue4ssEnabled = enabled;
            m_nativeTranslationDesired = enabled;
            if (m_sessions && !sid.isEmpty()) {
                m_sessions->translationPreferenceChanged(enabled, sid);
                if (!enabled) {
                    m_sessions->translationOffConfirmed(sid);
                } else if (!m_ue4ssEnabled) {
                    return; // translationStartFailed fired synchronously and already reverted UE4SS + UI
                }
            }
            if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                m_cheatCenter->setNativeLiveHookKind(CheatCenterWindow::NativeLiveHookKind::Ue4ss);
                m_cheatCenter->setUniversalBridgeConnected(true);
                m_cheatCenter->setUniversalTranslationState(enabled, true);
            }
            return;
        }
        // Track B: Universal in-place Win32 GDI/DirectWrite text hook (all other NativeMemory engines + UE without UE4SS)
        m_nativeTranslationDesired = enabled;
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (enabled && !m_sessions->hasEnabledOwner()) return; // translationStartFailed fired synchronously
        }
        if (enabled) {
            const qint64 pid = resolveEffectiveNativePid();
            if (m_nativeTextBridge && pid > 0 && m_nativeTextBridge->isAttached(pid)) {
                m_nativeTextBridge->setEnabled(true);
                if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                    const bool ready = m_nativeTextBridge->isHooksReady();
                    m_cheatCenter->setNativeLiveHookKind(ready ? CheatCenterWindow::NativeLiveHookKind::NativeText
                                                               : CheatCenterWindow::NativeLiveHookKind::None);
                    m_cheatCenter->setUniversalBridgeConnected(ready);
                    m_cheatCenter->setUniversalTranslationState(true, ready);
                }
            } else {
                const QString translationToken = m_launcher ? m_launcher->translationToken() : QString();
                attachNativeTextAndSyncUi(pid, sid, translationToken, true,
                                          m_activeEngineProfile.hasAntiCheat, /*showUiToast=*/true);
            }
        } else {
            if (m_nativeTextBridge) {
                m_nativeTextBridge->setEnabled(false);
            }
            if (m_sessions && !sid.isEmpty()) {
                m_sessions->translationOffConfirmed(sid);
            }
            if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                m_cheatCenter->setUniversalTranslationState(false, false);
            }
        }
    }
}

void MainWindow::cleanupWebCdpSession()
{
    ++m_webCdpLaunchGen;
    m_webCdpSpeedFallbackNative = false;
    if (m_webCdpBridge) {
        m_webCdpBridge->detach();
    }
    if (m_nwjsMountSession.isMounted()) {
        NwjsMountSession session = std::move(m_nwjsMountSession);
        m_nwjsMountSession = NwjsMountSession{};
        QString err;
        if (!NwjsPluginBridge::unmountSession(session, &err) && !err.isEmpty()) {
            LogManager::instance().addLog(QStringLiteral("⚠ ") + err.toHtmlEscaped());
        }
    }
    if (!m_webCdpPatchedGameDir.isEmpty() && !m_webCdpPatchedBackup.isEmpty()) {
        QString err;
        if (!WebCdpBridge::restorePackageJson(m_webCdpPatchedGameDir, m_webCdpPatchedBackup, &err) && !err.isEmpty()) {
            LogManager::instance().addLog(QStringLiteral("⚠ ") + err.toHtmlEscaped());
        }
        m_webCdpPatchedGameDir.clear();
        m_webCdpPatchedBackup.clear();
    }
}

void MainWindow::activateWebCdpNativeSpeedFallback(qint64 pid, const engine::EngineProfile &profile)
{
    if (pid <= 0 || m_activeEngineProfile.family != engine::RuntimeFamily::WebCdp) return;
#ifdef Q_OS_WIN
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!hProc) return;
    DWORD exitCode = 0;
    const bool alive = GetExitCodeProcess(hProc, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(hProc);
    if (!alive) return;
#endif
    m_webCdpSpeedFallbackNative = true;
    LogManager::instance().addLog(t(
        "ℹ 未检测到可用的 Web CDP 调试口（如 NW.js Normal 构建），已优雅降级为按需原生调速（1× 零注入）",
        "ℹ No Web CDP debugging port available (e.g. NW.js normal build); gracefully degraded to on-demand native speedhack (0 injection at 1×)"));
    if (m_cheatCenter && m_cheatCenter->isUniversalSession()
        && m_cheatCenter->activeRuntimeFamily() == engine::RuntimeFamily::WebCdp) {
        if (profile.hasAntiCheat) {
            m_cheatCenter->setSpeedModeInfo(
                QStringLiteral("反作弊保护：禁用调速"),
                QStringLiteral("Anti-cheat protection: speed disabled"),
                false, "warning");
        } else {
            m_cheatCenter->setSpeedModeInfo(
                QStringLiteral("按需 Speedhack（NW.js 无调试口，已降级原生调速）"),
                QStringLiteral("On-demand Speedhack (NW.js no CDP port, native fallback)"),
                true, "secondary");
        }
    }
}

void MainWindow::cleanupRenPySession()
{
    if (m_renPyBridge) {
        m_renPyBridge->disconnectBridge();
    }
    if (!m_renPyGameDir.isEmpty()) {
        const QString gameDir = m_renPyGameDir;
        m_renPyGameDir.clear();
        const bool cleaned = RenPyBridge::cleanupBridgeScript(gameDir);
        if (cleaned) {
            RenPyBridge::clearPendingCleanup(gameDir);
        }
        deployment::finishRestorePoint(gameDir, QStringLiteral("Ren'Py 桥接"), QStringLiteral("Ren'Py bridge"));
    }
    if (!m_renPyHandshakePath.isEmpty()) {
        QFile::remove(m_renPyHandshakePath);
        m_renPyHandshakePath.clear();
    }
    if (!m_renPyTranslationSessionId.isEmpty()) {
        if (m_sessions) {
            m_sessions->gameSessionEnded(m_renPyTranslationSessionId);
        }
        m_renPyTranslationSessionId.clear();
    }
}

void MainWindow::cleanupRgssSession()
{
    if (m_rgssBridge) {
        m_rgssBridge->detachAsync(0);
    }
    m_rgssTranslationSessionId.clear();
}

void MainWindow::cleanupUe4ssSession()
{
    ++m_unrealPidPollGen;
    m_ue4ssEnabled = false;
    if (m_ue4ssSession.has_value()) {
        Ue4ssMountSession session = std::move(*m_ue4ssSession);
        m_ue4ssSession.reset();
        QString err;
        if (session.isMounted() && !Ue4ssLiveBridge::unmountSession(session, &err) && !err.isEmpty()) {
            LogManager::instance().addLog(QStringLiteral("⚠ ") + err.toHtmlEscaped());
        }
    }
}

void MainWindow::cleanupNativeTextSession()
{
    ++m_unrealPidPollGen;
    m_nativeTranslationDesired = false;
    if (m_nativeTextBridge) {
        m_nativeTextBridge->detachAsync(0);
    }
    m_nativeTranslationSessionId.clear();
}

void MainWindow::rollbackFailedNativeTranslation(const QString &sid, const QString &reason, bool showUiToast)
{
    m_nativeTranslationDesired = false;
    if (!reason.isEmpty()) {
        LogManager::instance().addLog(t("⚠ 原位文本钩子挂载失败：%1",
                                        "⚠ In-place text hook attach failed: %1")
                                          .arg(reason.toHtmlEscaped()));
        if (showUiToast) showToast(this, reason, true);
    }
    if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
        m_cheatCenter->setNativeLiveHookKind(CheatCenterWindow::NativeLiveHookKind::None);
        m_cheatCenter->setUniversalBridgeConnected(false);
        m_cheatCenter->setUniversalTranslationState(false, false);
    }
    if (m_sessions && !sid.isEmpty()) {
        m_sessions->translationPreferenceChanged(false, sid);
        m_sessions->translationOffConfirmed(sid);
    }
}

void MainWindow::attachNativeTextAndSyncUi(qint64 pid,
                                           const QString &sid,
                                           const QString &translationToken,
                                           bool initiallyEnabled,
                                           bool hasAntiCheat,
                                           bool showUiToast,
                                           std::function<void(bool ok)> onDone)
{
    if (!m_nativeTextBridge || pid <= 0) {
        rollbackFailedNativeTranslation(sid,
                                        t("原生游戏进程未就绪，无法挂载原位文本钩子",
                                          "Native game process is not running; cannot attach in-place text hook"),
                                        showUiToast);
        if (onDone) onDone(false);
        return;
    }
    const AppConfig uiCfg = getUiConfig();
    QPointer<MainWindow> self(this);
    m_nativeTextBridge->attachAsync(
        pid, uiCfg.port, sid, translationToken,
        initiallyEnabled, hasAntiCheat,
        NativeTextBridge::kDefaultSyncWaitMs, true,
        [self, sid, initiallyEnabled, showUiToast, onDone = std::move(onDone)](bool ok, const QString &ntErr) {
            if (!self || self->m_isClosing) return;
            if (!ok) {
                self->rollbackFailedNativeTranslation(sid, ntErr, showUiToast);
                if (onDone) onDone(false);
                return;
            }
            if (!sid.isEmpty()) self->m_nativeTranslationSessionId = sid;
            if (self->m_cheatCenter && self->m_cheatCenter->isUniversalSession()) {
                const bool ready = self->m_nativeTextBridge && self->m_nativeTextBridge->isHooksReady();
                self->m_cheatCenter->setNativeLiveHookKind(ready ? CheatCenterWindow::NativeLiveHookKind::NativeText
                                                                 : CheatCenterWindow::NativeLiveHookKind::None);
                self->m_cheatCenter->setUniversalBridgeConnected(ready);
                self->m_cheatCenter->setUniversalTranslationState(initiallyEnabled, ready);
            }
            if (onDone) onDone(true);
        });
}

void MainWindow::applyResolvedUnrealPid(qint64 resolvedPid, const engine::EngineProfile &profile)
{
    if (resolvedPid <= 0 || resolvedPid == m_activeNonUnityPid) return;
    const qint64 oldPid = m_activeNonUnityPid;
    m_activeNonUnityPid = resolvedPid;
    if (m_launcher) m_launcher->updateNonUnityPid(resolvedPid);
    if (m_agentPage) m_agentPage->controller().setActiveEngineProfile(profile, resolvedPid);
    if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
        m_cheatCenter->updateUniversalPid(resolvedPid);
    }
    LogManager::instance().addLog(t("🎯 已自动锁定 Unreal 真实游戏主进程（pid %1 → %2）",
                                    "🎯 Redirected Unreal root bootstrapper to Shipping process (pid %1 -> %2)")
                                      .arg(oldPid)
                                      .arg(resolvedPid));

    // Migrate already-injected NativeSpeedhack from old bootstrapper PID -> resolved Shipping PID
    if (m_nativeSpeedhack && oldPid > 0 && m_nativeSpeedhack->isInjected(oldPid)) {
        const double prevSpeed = m_nativeSpeedhack->currentSpeed(oldPid);
        m_nativeSpeedhack->detach(oldPid);
        if (!qFuzzyCompare(prevSpeed, 1.0) && !profile.hasAntiCheat) {
            QString shErr;
            if (!m_nativeSpeedhack->setSpeed(resolvedPid, prevSpeed, false, &shErr) && !shErr.isEmpty()) {
                LogManager::instance().addLog(t("⚠ Unreal 主进程调速迁移失败：%1",
                                                "⚠ Unreal Shipping speedhack migration failed: %1")
                                                  .arg(shErr.toHtmlEscaped()));
            }
        }
    }

    // Migrate or attach NativeTextBridge on resolved Shipping PID (when UE4SS is not active)
    if (m_nativeTextBridge && !m_ue4ssSession.has_value()) {
        const bool wasAttachedOld = (oldPid > 0 && m_nativeTextBridge->isAttached(oldPid));
        const bool wasEnabledOld = wasAttachedOld && m_nativeTextBridge->isEnabled();
        if (wasAttachedOld) {
            m_nativeTextBridge->detachAsync(oldPid);
        }
        if (!profile.hasAntiCheat && (wasAttachedOld || m_nativeTranslationDesired)
            && !m_nativeTextBridge->isAttached(resolvedPid)) {
            const QString sid = !m_nativeTranslationSessionId.isEmpty()
                                    ? m_nativeTranslationSessionId
                                    : (m_launcher ? m_launcher->sessionId() : QString());
            const QString translationToken = m_launcher ? m_launcher->translationToken() : QString();
            attachNativeTextAndSyncUi(resolvedPid, sid, translationToken,
                                      wasEnabledOld || m_nativeTranslationDesired,
                                      profile.hasAntiCheat);
        }
    }
}

qint64 MainWindow::resolveEffectiveNativePid()
{
    qint64 pid = m_activeNonUnityPid > 0 ? m_activeNonUnityPid : (m_launcher ? m_launcher->processId() : 0);
    if (pid > 0 && m_activeEngineProfile.kind == engine::EngineKind::Unreal) {
        qint64 resolved = m_memCheat ? m_memCheat->resolveRecommendedRendererPid(pid) : 0;
        if (resolved <= 0 && !m_activeEngineProfile.targetPath.isEmpty()) {
            resolved = MemoryCheatEngine::findLiveUnrealShippingPid(pid, m_activeEngineProfile.targetPath);
        }
        if (resolved > 0 && resolved != pid) {
            applyResolvedUnrealPid(resolved, m_activeEngineProfile);
            pid = resolved;
        }
    }
    return pid;
}

void MainWindow::startUnrealShippingPidPolling(const engine::EngineProfile &profile,
                                               qint64 rootPid,
                                               const QString &sessionId,
                                               const QString &translationToken,
                                               bool attachNativeTextIfNoUe4ss)
{
    if (rootPid <= 0) return;
    const quint64 gen = ++m_unrealPidPollGen;
    auto *timer = new QTimer(this);
    timer->setInterval(250);
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    connect(timer, &QTimer::timeout, this,
            [this, timer, gen, elapsed, profile, rootPid, sessionId, translationToken, attachNativeTextIfNoUe4ss]() {
                if (m_isClosing || gen != m_unrealPidPollGen
                    || m_activeEngineProfile.kind != engine::EngineKind::Unreal) {
                    timer->stop();
                    timer->deleteLater();
                    return;
                }
                qint64 resolved = m_memCheat ? m_memCheat->resolveRecommendedRendererPid(rootPid) : 0;
                if (resolved <= 0 && !profile.targetPath.isEmpty()) {
                    resolved = MemoryCheatEngine::findLiveUnrealShippingPid(rootPid, profile.targetPath);
                }
                if (resolved > 0 && resolved != rootPid) {
                    timer->stop();
                    timer->deleteLater();
                    applyResolvedUnrealPid(resolved, profile);
                    return;
                }
                if (elapsed->elapsed() >= 6000) {
                    timer->stop();
                    timer->deleteLater();
                    // Fallback: if root process itself is the game (no child Shipping exe spawned within 6s), attach to rootPid
                    if (attachNativeTextIfNoUe4ss && m_nativeTranslationDesired && !m_ue4ssSession.has_value()
                        && !profile.hasAntiCheat && m_nativeTextBridge && !m_nativeTextBridge->isAttached(rootPid)) {
                        attachNativeTextAndSyncUi(rootPid, sessionId, translationToken, true, profile.hasAntiCheat);
                    }
                }
            });
    timer->start();
}
