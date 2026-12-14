// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "session/SessionOrchestrator.h"

#include "bridge_spi/BridgeRegistry.h"
#include "detect/EngineDescriptor.h"
#include "local_model/LocalModelServer.h"
#include "session/GameSessionCoordinator.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QTimer>

#include <cmath>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace agt::session {

SessionOrchestrator::SessionOrchestrator(GameSessionCoordinator *sessions,
                                         LocalModelServer *localModel,
                                         QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
    , m_localModel(localModel)
{
}

SessionOrchestrator::~SessionOrchestrator()
{
    shutdownSync();
}

QString SessionOrchestrator::t(const char *zh, const char *en) const
{
    return m_lang == 1 ? QString::fromUtf8(zh) : QString::fromUtf8(en);
}

void SessionOrchestrator::setSessionProviders(StringProvider sessionId,
                                              StringProvider sessionToken,
                                              StringProvider translationToken,
                                              PidProvider launcherPid)
{
    m_sessionIdProvider = std::move(sessionId);
    m_sessionTokenProvider = std::move(sessionToken);
    m_translationTokenProvider = std::move(translationToken);
    m_launcherPidProvider = std::move(launcherPid);
}

AppConfig SessionOrchestrator::currentConfig() const
{
    return m_configProvider ? m_configProvider() : ConfigManager::loadConfig();
}

QString SessionOrchestrator::currentSessionId() const
{
    if (!m_activeSessionId.isEmpty()) return m_activeSessionId;
    return m_sessionIdProvider ? m_sessionIdProvider() : QString();
}

QString SessionOrchestrator::currentSessionToken() const
{
    return m_sessionTokenProvider ? m_sessionTokenProvider() : QString();
}

QString SessionOrchestrator::currentTranslationToken() const
{
    if (!m_activeTranslationToken.isEmpty()) return m_activeTranslationToken;
    return m_translationTokenProvider ? m_translationTokenProvider() : QString();
}

qint64 SessionOrchestrator::currentEffectivePid() const
{
    if (m_activeNonUnityPid > 0) return m_activeNonUnityPid;
    return m_launcherPidProvider ? m_launcherPidProvider() : 0;
}

bool SessionOrchestrator::isUnrealShippingExePath(const QString &exePath)
{
    const QString lower = QFileInfo(exePath).fileName().toLower();
    return lower.endsWith(QLatin1String("-win64-shipping.exe"))
        || lower.endsWith(QLatin1String("-win32-shipping.exe"));
}

void SessionOrchestrator::runStartupSweepers()
{
    const QHash<QString, int> swept = agt::spi::BridgeRegistry::instance().runStartupSweepers();
    if (const int n = swept.value(QStringLiteral("renpy")); n > 0) {
        emit logMessage(t("启动恢复：已清理 %1 个遗留的 Ren'Py 临时桥接脚本",
                          "Startup recovery: cleaned %1 leftover Ren'Py temporary bridge script(s)").arg(n));
    }
    if (const int n = swept.value(QStringLiteral("nwjs")); n > 0) {
        emit logMessage(t("启动恢复：已清理并还原 %1 个遗留的 NW.js 临时桥接挂载",
                          "Startup recovery: cleaned and restored %1 leftover NW.js temporary bridge mount(s)").arg(n));
    }
    if (const int n = swept.value(QStringLiteral("ue4ss")); n > 0) {
        emit logMessage(t("启动恢复：已清理并还原 %1 个遗留的 UE4SS 临时翻译挂载",
                          "Startup recovery: cleaned and restored %1 leftover UE4SS temporary translation mount(s)").arg(n));
    }
}

void SessionOrchestrator::probeDetectedProfile(const engine::EngineProfile &profile)
{
    m_activeProfile = profile;
    if (profile.isValid() && !profile.gameDir.isEmpty()) {
        agt::spi::BridgeRegistry::instance().probeDetectedProfile(profile);
    }
}

void SessionOrchestrator::setActiveProfile(const engine::EngineProfile &profile, qint64 pid)
{
    m_activeProfile = profile;
    if (pid > 0) {
        m_activeNonUnityPid = pid;
    }
}

void SessionOrchestrator::setActiveSessionIdentity(const QString &sessionId, const QString &translationToken)
{
    if (!sessionId.isEmpty()) {
        m_activeSessionId = sessionId;
    }
    if (!translationToken.isEmpty()) {
        m_activeTranslationToken = translationToken;
    }
}

agt::spi::IGameBridge *SessionOrchestrator::ensureFallbackSpeedBridge()
{
    if (m_fallbackSpeedBridge) return m_fallbackSpeedBridge.get();
    m_fallbackSpeedBridge = agt::spi::BridgeRegistry::instance().create(QStringLiteral("native-speedhack"), this);
    if (!m_fallbackSpeedBridge) return nullptr;
    connect(m_fallbackSpeedBridge.get(), &agt::spi::IGameBridge::speedChanged, this,
            [this](qint64 pid, double multiplier, bool injected) {
                const bool isFallbackWeb = (m_activeProfile.family == engine::RuntimeFamily::WebCdp && m_webCdpSpeedFallbackNative);
                const bool isNativeMem = (m_activeProfile.family == engine::RuntimeFamily::NativeMemory);
                if ((isNativeMem || isFallbackWeb) && pid == m_activeNonUnityPid) {
                    if (injected) {
                        emit speedModeInfoChanged(
                            QStringLiteral("按需 Speedhack（已激活 · %1×）").arg(multiplier, 0, 'f', 1),
                            QStringLiteral("On-demand Speedhack (active · %1×)").arg(multiplier, 0, 'f', 1),
                            true,
                            QStringLiteral("success"));
                    } else if (isFallbackWeb) {
                        emit speedModeInfoChanged(
                            QStringLiteral("按需 Speedhack（NW.js 无调试口，已降级原生调速）"),
                            QStringLiteral("On-demand Speedhack (NW.js no CDP port, native fallback)"),
                            true,
                            QStringLiteral("secondary"));
                    } else {
                        emit speedModeInfoChanged(
                            QStringLiteral("按需 Speedhack（1× 零注入）"),
                            QStringLiteral("On-demand Speedhack (0 injection at 1×)"),
                            true,
                            QStringLiteral("secondary"));
                    }
                }
            });
    connect(m_fallbackSpeedBridge.get(), &agt::spi::IGameBridge::bridgeLog, this,
            [this](const QString &msg) { emit logMessage(msg.toHtmlEscaped()); });
    return m_fallbackSpeedBridge.get();
}

agt::spi::IGameBridge *SessionOrchestrator::activeSpeedBridge() const
{
    if (m_activeProfile.family == engine::RuntimeFamily::Unity) {
        return m_unityBridge.data();
    }
    if (m_activeProfile.family == engine::RuntimeFamily::WebCdp) {
        if (m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("web-cdp") && m_activeBridge->isConnected()) {
            return m_activeBridge.get();
        }
        if (m_webCdpSpeedFallbackNative) return m_fallbackSpeedBridge.get();
        return nullptr;
    }
    if (m_activeProfile.family == engine::RuntimeFamily::RenPy) {
        return (m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("renpy") && m_activeBridge->isConnected())
                   ? m_activeBridge.get()
                   : nullptr;
    }
    if (m_activeProfile.family == engine::RuntimeFamily::NativeMemory) {
        return m_fallbackSpeedBridge.get();
    }
    return nullptr;
}

bool SessionOrchestrator::isBridgeConnected(const QString &bridgeKey) const
{
    if (bridgeKey == QLatin1String("unity")) {
        return m_unityBridge && m_unityBridge->isConnected();
    }
    return m_activeBridge && m_activeBridge->bridgeKey() == bridgeKey && m_activeBridge->isConnected();
}

bool SessionOrchestrator::isUe4ssMounted() const
{
    return m_activeBridge
        && m_activeBridge->bridgeKey() == QLatin1String("ue4ss")
        && m_activeBridge->isAttached();
}

bool SessionOrchestrator::isRgssHooksReady() const
{
    return m_activeBridge
        && m_activeBridge->bridgeKey() == QLatin1String("rgss")
        && m_activeBridge->isHooksReady();
}

bool SessionOrchestrator::isNativeTextHooksReady() const
{
    return m_activeBridge
        && m_activeBridge->bridgeKey() == QLatin1String("native-text")
        && m_activeBridge->isHooksReady();
}

bool SessionOrchestrator::isActiveBridgeAttaching() const
{
    return m_activeBridge && m_activeBridge->isAttaching();
}

bool SessionOrchestrator::applySpeed(double multiplier, QString *errorOut, bool showUiToast)
{
    const auto family = m_activeProfile.family;
    if (family == engine::RuntimeFamily::Unity) {
        if (m_unityBridge && m_unityBridge->isConnected()) {
            return m_unityBridge->setSpeedMultiplier(multiplier, errorOut);
        }
        if (errorOut) *errorOut = QStringLiteral("Unity bridge is not connected");
        return false; // Unity always uses native Time.timeScale; never inject Speedhack DLL
    }
    if (family == engine::RuntimeFamily::WebCdp) {
        if (m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("web-cdp") && m_activeBridge->isConnected()) {
            return m_activeBridge->setSpeedMultiplier(multiplier, errorOut);
        }
        if (m_webCdpSpeedFallbackNative) {
            const qint64 pid = currentEffectivePid();
            auto *sh = ensureFallbackSpeedBridge();
            if (pid > 0 && sh) {
                if (sh->session().pid != pid) {
                    agt::spi::BridgeAttachParams p;
                    p.session.pid = pid;
                    p.hasAntiCheat = m_activeProfile.hasAntiCheat;
                    sh->attachSync(p);
                }
                QString err;
                if (!sh->setSpeedMultiplier(multiplier, &err)) {
                    const QString reason = err.isEmpty() ? QStringLiteral("Native Speedhack fallback failed") : err;
                    if (errorOut) *errorOut = reason;
                    emit logMessage(t("⚠ 调速失败：%1", "⚠ Speed change failed: %1").arg(reason.toHtmlEscaped()));
                    if (showUiToast) emit toastRequested(reason, true);
                    return false;
                }
                if (sh->isSpeedInjected(pid)) {
                    emit speedModeInfoChanged(
                        QStringLiteral("按需 Speedhack（已激活 · %1×）").arg(multiplier, 0, 'f', 1),
                        QStringLiteral("On-demand Speedhack (active · %1×)").arg(multiplier, 0, 'f', 1),
                        true,
                        QStringLiteral("success"));
                }
                return true;
            }
        }
        const QString msg = t("Web CDP 桥接连接中，请稍候调速", "Web CDP bridge is still connecting; try again in a moment");
        if (errorOut) *errorOut = msg;
        if (showUiToast) emit toastRequested(msg, true);
        return false;
    }
    if (family == engine::RuntimeFamily::RenPy) {
        if (m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("renpy") && m_activeBridge->isConnected()) {
            return m_activeBridge->setSpeedMultiplier(multiplier, errorOut);
        }
        const QString msg = t("Ren'Py 桥接连接中，请稍候调速", "Ren'Py bridge is still connecting; try again in a moment");
        if (errorOut) *errorOut = msg;
        if (showUiToast) emit toastRequested(msg, true);
        return false; // Ren'Py never falls back to native DLL injection
    }
    if (family != engine::RuntimeFamily::NativeMemory) {
        if (errorOut) *errorOut = QStringLiteral("No active game session for speed control");
        return false;
    }
    const qint64 pid = resolveEffectiveNativePid();
    auto *sh = ensureFallbackSpeedBridge();
    if (pid <= 0 || !sh) {
        if (errorOut) *errorOut = QStringLiteral("Native game process is not running");
        return false;
    }
    if (sh->session().pid != pid) {
        agt::spi::BridgeAttachParams p;
        p.session.pid = pid;
        p.hasAntiCheat = m_activeProfile.hasAntiCheat;
        sh->attachSync(p);
    }
    QString err;
    if (!sh->setSpeedMultiplier(multiplier, &err)) {
        const QString reason = err.isEmpty() ? QStringLiteral("Native Speedhack failed") : err;
        if (errorOut) *errorOut = reason;
        emit logMessage(t("⚠ 调速失败：%1", "⚠ Speed change failed: %1").arg(reason.toHtmlEscaped()));
        if (showUiToast) emit toastRequested(reason, true);
        return false;
    }
    if (sh->isSpeedInjected(pid)) {
        emit speedModeInfoChanged(
            QStringLiteral("原生 Speedhack（已激活）"),
            QStringLiteral("Native Speedhack (active)"),
            true,
            QStringLiteral("success"));
    }
    return true;
}

QJsonObject SessionOrchestrator::applyAgentSpeedTool(double rawMultiplier)
{
    if (!std::isfinite(rawMultiplier) || rawMultiplier <= 0.0) {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("invalid-multiplier")}};
    }
    const double scale = qBound(0.1, rawMultiplier, 10.0);
    QString err;
    if (!applySpeed(scale, &err, false)) {
        return {{QStringLiteral("ok"), false},
                {QStringLiteral("error"), err.isEmpty() ? QStringLiteral("speed-change-failed") : err}};
    }
    emit speedDisplaySyncRequested(scale);
    QString mode = QStringLiteral("native-speedhack");
    if (m_activeProfile.family == engine::RuntimeFamily::Unity) {
        mode = QStringLiteral("unity-timescale");
    } else if (m_activeProfile.family == engine::RuntimeFamily::WebCdp) {
        mode = m_webCdpSpeedFallbackNative ? QStringLiteral("native-speedhack-fallback") : QStringLiteral("web-cdp");
    } else if (m_activeProfile.family == engine::RuntimeFamily::RenPy) {
        mode = QStringLiteral("renpy");
    }
    const qint64 pid = currentEffectivePid();
    const bool usedNative = (m_activeProfile.family == engine::RuntimeFamily::NativeMemory)
        || (m_activeProfile.family == engine::RuntimeFamily::WebCdp && m_webCdpSpeedFallbackNative);
    return {
        {QStringLiteral("ok"), true},
        {QStringLiteral("multiplier"), scale},
        {QStringLiteral("timeScale"), scale},
        {QStringLiteral("mode"), mode},
        {QStringLiteral("injected"), usedNative && m_fallbackSpeedBridge && m_fallbackSpeedBridge->isSpeedInjected(pid)},
        {QStringLiteral("state"), QStringLiteral("verified")}
    };
}

void SessionOrchestrator::restoreSpeedSync(int timeoutMs)
{
    if (m_activeBridge && m_activeBridge->isConnected()) {
        m_activeBridge->restoreSpeedSync(timeoutMs);
    }
    if (m_fallbackSpeedBridge) {
        m_fallbackSpeedBridge->restoreSpeedSync(timeoutMs);
    }
}

void SessionOrchestrator::applyRpgGold(qint64 gold)
{
    if (!m_activeBridge || m_activeBridge->bridgeKey() != QLatin1String("web-cdp") || !m_activeBridge->isConnected()) {
        emit toastRequested(t("Web CDP 桥接尚未连接", "Web CDP bridge is not connected yet"), true);
        return;
    }
    QPointer<SessionOrchestrator> self(this);
    m_activeBridge->invoke(
        QStringLiteral("cheats.apply"),
        QByteArrayLiteral("POST"),
        QJsonObject{{QStringLiteral("gold"), gold}},
        [self, gold](const agt::spi::BridgeRpcEnvelope &env) {
            if (!self || self->m_isClosing) return;
            if (env.ok) {
                emit self->toastRequested(self->t("已设置金币为 %1", "Gold set to %1").arg(gold), false);
            } else {
                emit self->toastRequested(self->t("设置金币失败", "Failed to set gold"), true);
            }
        });
}

void SessionOrchestrator::applyRpgNoclip(bool enabled)
{
    if (!m_activeBridge || m_activeBridge->bridgeKey() != QLatin1String("web-cdp") || !m_activeBridge->isConnected()) {
        return;
    }
    m_activeBridge->invoke(QStringLiteral("cheats.apply"),
                           QByteArrayLiteral("POST"),
                           QJsonObject{{QStringLiteral("noclip"), enabled}});
}

void SessionOrchestrator::updateTargetLang(const QString &targetLang)
{
    if (m_activeBridge) {
        m_activeBridge->updateTranslationEndpoint({}, {}, {}, targetLang);
    }
}

TranslationStateSnapshot SessionOrchestrator::translationSnapshot(bool unityConnected,
                                                                  const QString &unityActual) const
{
    TranslationStateSnapshot snap;
    const bool webConnected = isBridgeConnected(QStringLiteral("web-cdp"));
    const bool renPyConnected = isBridgeConnected(QStringLiteral("renpy"));
    snap.bridgeConnected = unityConnected || webConnected || renPyConnected;
    snap.bridgeKind = unityConnected ? QStringLiteral("unity")
        : webConnected ? QStringLiteral("web-cdp")
        : renPyConnected ? QStringLiteral("renpy")
        : QStringLiteral("none");

    const bool ue4ssLive = !snap.bridgeConnected
        && m_activeProfile.kind == engine::EngineKind::Unreal
        && isUe4ssMounted()
        && !m_activeProfile.hasAntiCheat;
    const bool rgssLive = !snap.bridgeConnected && !ue4ssLive
        && m_activeProfile.kind == engine::EngineKind::RpgMakerRuby
        && m_activeNonUnityPid > 0
        && !m_activeProfile.hasAntiCheat;
    const bool nativeTextLive = !snap.bridgeConnected && !ue4ssLive && !rgssLive
        && m_activeProfile.family == engine::RuntimeFamily::NativeMemory
        && m_activeNonUnityPid > 0
        && !m_activeProfile.hasAntiCheat;

    if (unityConnected) {
        snap.currentGame = QJsonValue(unityActual.isEmpty() ? QStringLiteral("unknown") : unityActual);
        snap.liveBackend = QStringLiteral("unity");
    } else if (webConnected) {
        snap.currentGame = QJsonValue(m_activeBridge->isTranslationEnabled() ? QStringLiteral("on") : QStringLiteral("off"));
        snap.liveBackend = QStringLiteral("web");
    } else if (renPyConnected) {
        snap.currentGame = QJsonValue(m_activeBridge->isTranslationEnabled() ? QStringLiteral("on") : QStringLiteral("off"));
        snap.liveBackend = QStringLiteral("renpy");
    } else if (ue4ssLive) {
        snap.currentGame = QJsonValue(m_activeBridge->isTranslationEnabled() ? QStringLiteral("on") : QStringLiteral("off"));
        snap.liveBackend = QStringLiteral("ue4ss");
    } else if (rgssLive) {
        const bool on = m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("rgss")
            && m_activeBridge->isAttached(m_activeNonUnityPid)
            && m_activeBridge->isTranslationEnabled();
        snap.currentGame = QJsonValue(on ? QStringLiteral("on") : QStringLiteral("off"));
        snap.liveBackend = QStringLiteral("rgss");
    } else if (nativeTextLive) {
        const bool on = m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("native-text")
            && m_activeBridge->isAttached(m_activeNonUnityPid)
            && m_activeBridge->isTranslationEnabled();
        snap.currentGame = QJsonValue(on ? QStringLiteral("on") : QStringLiteral("off"));
        snap.liveBackend = QStringLiteral("native-text");
    }
    return snap;
}

void SessionOrchestrator::activateWebCdpNativeSpeedFallback(qint64 pid, const engine::EngineProfile &profile)
{
    if (pid <= 0 || m_activeProfile.family != engine::RuntimeFamily::WebCdp) return;
#ifdef Q_OS_WIN
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!hProc) return;
    DWORD exitCode = 0;
    const bool alive = GetExitCodeProcess(hProc, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(hProc);
    if (!alive) return;
#endif
    m_webCdpSpeedFallbackNative = true;
    emit logMessage(t(
        "ℹ 未检测到可用的 Web CDP 调试口（如 NW.js Normal 构建），已优雅降级为按需原生调速（1× 零注入）",
        "ℹ No Web CDP debugging port available (e.g. NW.js normal build); gracefully degraded to on-demand native speedhack (0 injection at 1×)"));
    if (profile.hasAntiCheat) {
        emit speedModeInfoChanged(
            QStringLiteral("反作弊保护：禁用调速"),
            QStringLiteral("Anti-cheat protection: speed disabled"),
            false,
            QStringLiteral("warning"));
    } else {
        emit speedModeInfoChanged(
            QStringLiteral("按需 Speedhack（NW.js 无调试口，已降级原生调速）"),
            QStringLiteral("On-demand Speedhack (NW.js no CDP port, native fallback)"),
            true,
            QStringLiteral("secondary"));
    }
}

void SessionOrchestrator::cleanupActiveNonUnitySession()
{
    cancelPendingLocalModelEnable();
    ++m_bridgeGen;
    ++m_unrealPidPollGen;
    m_webCdpSpeedFallbackNative = false;
    m_nativeTranslationDesired = false;
    if (m_activeBridge) {
        const QString key = m_activeBridge->bridgeKey();
        if (key == QLatin1String("rgss") || key == QLatin1String("native-text")) {
            m_activeBridge->detachAsync(0);
        } else {
            m_activeBridge->detach(0);
        }
        m_activeBridge.reset();
    }
    if (!m_activeSessionId.isEmpty() && m_activeProfile.family == engine::RuntimeFamily::RenPy && m_sessions) {
        m_sessions->gameSessionEnded(m_activeSessionId);
    }
    m_activeSessionId.clear();
    m_activeTranslationToken.clear();
    emit activeBridgeAttachFinished();
}

void SessionOrchestrator::onGameSessionEnded(const QString &sessionId, qint64 pid)
{
    cancelPendingLocalModelEnable();
    const bool isActiveNativeSession =
        (pid > 0 && pid == m_activeNonUnityPid)
        || (!m_activeSessionId.isEmpty() && m_activeSessionId == sessionId);
    if (m_fallbackSpeedBridge) {
        if (pid > 0) m_fallbackSpeedBridge->detach(pid);
        if (isActiveNativeSession) m_fallbackSpeedBridge->detach(0);
    }
    if (m_activeBridge) {
        const QString key = m_activeBridge->bridgeKey();
        if (key == QLatin1String("rgss") && pid > 0) {
            m_activeBridge->detachAsync(pid);
        } else if (key == QLatin1String("native-text")) {
            if (pid > 0) m_activeBridge->detachAsync(pid);
            if (isActiveNativeSession) m_activeBridge->detachAsync(0);
        } else if (key == QLatin1String("ue4ss") && m_activeBridge->session().sessionId == sessionId) {
            m_activeBridge->detach(0);
            m_activeBridge.reset();
        }
    }
    if (!m_activeSessionId.isEmpty() && m_activeSessionId == sessionId) {
        m_activeSessionId.clear();
        m_nativeTranslationDesired = false;
    }
}

void SessionOrchestrator::onControlSessionDetached()
{
    restoreSpeedSync(1500);
    if (m_fallbackSpeedBridge) m_fallbackSpeedBridge->detach(0);
    m_activeNonUnityPid = 0;
    cleanupActiveNonUnitySession();
}

void SessionOrchestrator::onGameFinished()
{
    if (m_fallbackSpeedBridge) m_fallbackSpeedBridge->detach(0);
    m_activeNonUnityPid = 0;
    cleanupActiveNonUnitySession();
}

void SessionOrchestrator::shutdownSync()
{
    m_isClosing = true;
    cancelPendingLocalModelEnable();
    if (m_fallbackSpeedBridge) {
        m_fallbackSpeedBridge->detach(0);
    }
    ++m_bridgeGen;
    ++m_unrealPidPollGen;
    m_webCdpSpeedFallbackNative = false;
    m_nativeTranslationDesired = false;
    if (m_activeBridge) {
        m_activeBridge->detach(0);
        m_activeBridge.reset();
    }
    m_activeSessionId.clear();
    m_activeTranslationToken.clear();
    emit activeBridgeAttachFinished();
}

} // namespace agt::session
