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

QString SessionOrchestrator::lazyTranslationBridgeKeyForProfile(const engine::EngineProfile &profile) const
{
    const auto *desc = agt::detect::findEngineDescriptorForProfile(profile);
    if (!desc) return {};
    if (desc->supportsPreLaunchAttach && desc->fallbackTranslationBridgeKey && desc->fallbackTranslationBridgeKey[0] != '\0') {
        return QString::fromUtf8(desc->fallbackTranslationBridgeKey);
    }
    return desc->bridgeKey ? QString::fromUtf8(desc->bridgeKey) : QString();
}

bool SessionOrchestrator::isPreLaunchLiveBridgeMounted() const
{
    return m_activeBridge
        && m_activeBridge->reportsConfigUpdateFailure()
        && m_activeBridge->isAttached();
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
    for (auto it = swept.cbegin(); it != swept.cend(); ++it) {
        if (it.value() <= 0) continue;
        emit logMessage(t("启动恢复：已清理 %1 个遗留的 %2 临时挂载/脚本",
                          "Startup recovery: cleaned %1 leftover %2 temporary mount/script(s)")
                            .arg(it.value())
                            .arg(it.key().toHtmlEscaped()));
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

agt::spi::IGameBridge *SessionOrchestrator::ensureMemoryOopBridge()
{
    if (!m_memoryOopBridge) {
        m_memoryOopBridge = agt::spi::BridgeRegistry::instance().create(QStringLiteral("memory-oop"), this);
    }
    return m_memoryOopBridge.get();
}

agt::spi::IGameBridge *SessionOrchestrator::ensureFallbackSpeedBridge()
{
    if (m_fallbackSpeedBridge) return m_fallbackSpeedBridge.get();
    m_fallbackSpeedBridge = agt::spi::BridgeRegistry::instance().create(QStringLiteral("native-speedhack"), this);
    if (!m_fallbackSpeedBridge) return nullptr;
    connect(m_fallbackSpeedBridge.get(), &agt::spi::IGameBridge::speedChanged, this,
            [this](qint64 pid, double multiplier, bool injected) {
                const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeProfile);
                const bool isFallbackBridge = m_speedFallbackNative;
                const bool isNativeMem = (desc && desc->usesNativeMemoryConsoleMode);
                if ((isNativeMem || isFallbackBridge) && pid == m_activeNonUnityPid) {
                    if (injected) {
                        emit speedModeInfoChanged(
                            QStringLiteral("按需 Speedhack（已激活 · %1×）").arg(multiplier, 0, 'f', 1),
                            QStringLiteral("On-demand Speedhack (active · %1×)").arg(multiplier, 0, 'f', 1),
                            true,
                            QStringLiteral("success"));
                    } else if (isFallbackBridge) {
                        emit speedModeInfoChanged(
                            QStringLiteral("按需 Speedhack（已降级原生调速）"),
                            QStringLiteral("On-demand Speedhack (native fallback)"),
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

agt::spi::IGameBridge *SessionOrchestrator::agentRpcBridge() const
{
    if (m_unityBridge && m_unityBridge->isConnected()
        && engine::hasFacet(m_unityBridge->facets(), engine::BridgeFacet::AgentRpc)) {
        return m_unityBridge.data();
    }
    if (m_activeBridge && m_activeBridge->isConnected()
        && engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::AgentRpc)) {
        return m_activeBridge.get();
    }
    return nullptr;
}

bool SessionOrchestrator::isActiveBridgeLiveForTranslation() const
{
    if (m_activeProfile.hasAntiCheat || !m_activeBridge) {
        return false;
    }
    if (!engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::LiveTranslation)) {
        return false;
    }
    if (engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::AgentRpc)) {
        return m_activeBridge->isConnected();
    }
    if (m_activeBridge->usesPidScopedDetach()) {
        return m_activeNonUnityPid > 0 && m_activeBridge->isAttached(m_activeNonUnityPid);
    }
    return m_activeBridge->isConnected() || m_activeBridge->isAttached(0) || m_activeBridge->isHooksReady();
}

agt::spi::IGameBridge *SessionOrchestrator::translationBridge() const
{
    if (m_unityBridge && m_unityBridge->isConnected()
        && engine::hasFacet(m_unityBridge->facets(), engine::BridgeFacet::LiveTranslation)) {
        return m_unityBridge.data();
    }
    return isActiveBridgeLiveForTranslation() ? m_activeBridge.get() : nullptr;
}

agt::spi::IGameBridge *SessionOrchestrator::speedBridge() const
{
    if (m_activeBridge && m_activeBridge->isConnected()
        && engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::SpeedControl)) {
        return m_activeBridge.get();
    }
    if (m_unityBridge && m_unityBridge->isConnected()
        && engine::hasFacet(m_unityBridge->facets(), engine::BridgeFacet::SpeedControl)) {
        return m_unityBridge.data();
    }
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeProfile);
    if (m_speedFallbackNative || (desc && desc->usesNativeMemoryConsoleMode)) {
        return m_fallbackSpeedBridge.get();
    }
    return nullptr;
}

bool SessionOrchestrator::isBridgeConnected(const QString &bridgeKey) const
{
    if (m_unityBridge && m_unityBridge->bridgeKey() == bridgeKey && m_unityBridge->isConnected()) {
        return true;
    }
    return m_activeBridge && m_activeBridge->bridgeKey() == bridgeKey && m_activeBridge->isConnected();
}

bool SessionOrchestrator::isActiveBridgeReady() const
{
    if (!m_activeBridge) return false;
    if (engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::AgentRpc)) {
        return m_activeBridge->isConnected();
    }
    if (m_activeBridge->reportsConfigUpdateFailure()) {
        return m_activeBridge->isAttached();
    }
    return m_activeBridge->isHooksReady();
}

bool SessionOrchestrator::isActiveBridgeAttaching() const
{
    return m_activeBridge && m_activeBridge->isAttaching();
}

bool SessionOrchestrator::isLiveTranslationAttachedAndEnabled() const
{
    if (!m_activeBridge) return false;
    const qint64 pid = m_activeBridge->usesPidScopedDetach() ? m_activeNonUnityPid : 0;
    return m_activeBridge->isAttached(pid) && m_activeBridge->isTranslationEnabled();
}

QPair<QString, QString> SessionOrchestrator::activeLiveHookBadge() const
{
    if (!m_activeBridge || !isActiveBridgeReady()) return {};
    return m_activeBridge->liveReadyBadge();
}

bool SessionOrchestrator::resolveInitialUniversalTranslationOn(const engine::EngineProfile &profile,
                                                               bool launchTranslation,
                                                               const QString &sessionId)
{
    const auto *desc = agt::detect::findEngineDescriptorForProfile(profile);
    if (!desc || !desc->usesNativeMemoryConsoleMode) {
        return launchTranslation;
    }
    bool translationOn = false;
    if (profile.hasAntiCheat) {
        translationOn = false;
    } else if (isPreLaunchLiveBridgeMounted()) {
        translationOn = m_activeBridge->isTranslationEnabled();
    } else if (desc->supportsShippingPidRedirect && !isUnrealShippingExePath(profile.targetPath) && m_nativeTranslationDesired) {
        translationOn = launchTranslation && m_nativeTranslationDesired;
    } else {
        translationOn = launchTranslation && isActiveBridgeReady();
    }
    if (launchTranslation && !translationOn && m_sessions && !sessionId.isEmpty()) {
        m_sessions->translationPreferenceChanged(false, sessionId);
        m_sessions->translationOffConfirmed(sessionId);
    }
    return translationOn;
}

bool SessionOrchestrator::applySpeed(double multiplier, QString *errorOut, bool showUiToast)
{
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeProfile);
    if (!desc) {
        if (errorOut) *errorOut = QStringLiteral("No active game session for speed control");
        return false;
    }

    if (auto *directSpeed = speedBridge(); directSpeed && directSpeed != m_fallbackSpeedBridge.get()) {
        return directSpeed->setSpeedMultiplier(multiplier, errorOut);
    }

    if (desc->requiresPreLaunchDeploy) {
        if (errorOut) *errorOut = QStringLiteral("Primary bridge is not connected");
        return false;
    }

    const bool useNativeSpeedhack = desc->usesNativeMemoryConsoleMode || m_speedFallbackNative;
    if (!useNativeSpeedhack) {
        const QString msg = t("游戏桥接连接中，请稍候调速", "Game bridge is still connecting; try again in a moment");
        if (errorOut) *errorOut = msg;
        if (showUiToast) emit toastRequested(msg, true);
        return false;
    }

    const qint64 pid = desc->usesNativeMemoryConsoleMode ? resolveEffectiveNativePid() : currentEffectivePid();
    auto *sh = ensureFallbackSpeedBridge();
    if (pid <= 0 || !sh) {
        if (errorOut) *errorOut = QStringLiteral("Game process is not running");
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
        if (m_speedFallbackNative) {
            emit speedModeInfoChanged(
                QStringLiteral("按需 Speedhack（已激活 · %1×）").arg(multiplier, 0, 'f', 1),
                QStringLiteral("On-demand Speedhack (active · %1×)").arg(multiplier, 0, 'f', 1),
                true,
                QStringLiteral("success"));
        } else {
            emit speedModeInfoChanged(
                QStringLiteral("原生 Speedhack（已激活）"),
                QStringLiteral("Native Speedhack (active)"),
                true,
                QStringLiteral("success"));
        }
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
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeProfile);
    QString mode = QStringLiteral("native-speedhack");
    if (m_speedFallbackNative) {
        mode = QStringLiteral("native-speedhack-fallback");
    } else if (auto *directSpeed = speedBridge(); directSpeed && directSpeed != m_fallbackSpeedBridge.get()) {
        mode = (desc && desc->speedStrategyKey && desc->speedStrategyKey[0] != '\0')
            ? QString::fromUtf8(desc->speedStrategyKey)
            : directSpeed->bridgeKey();
    } else if (desc && desc->speedStrategyKey && desc->speedStrategyKey[0] != '\0') {
        mode = QString::fromUtf8(desc->speedStrategyKey);
    }
    const qint64 pid = currentEffectivePid();
    const bool usedNative = m_speedFallbackNative || (desc && desc->usesNativeMemoryConsoleMode);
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
    auto *rpc = agentRpcBridge();
    if (!rpc) {
        emit toastRequested(t("游戏桥接尚未连接", "Game bridge is not connected yet"), true);
        return;
    }
    QPointer<SessionOrchestrator> self(this);
    rpc->invoke(
        QStringLiteral("/cheats/apply"),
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
    auto *rpc = agentRpcBridge();
    if (!rpc) return;
    rpc->invoke(QStringLiteral("/cheats/apply"),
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
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeProfile);
    const bool activeAgentRpc = m_activeBridge && m_activeBridge->isConnected()
        && engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::AgentRpc);

    snap.bridgeConnected = unityConnected || activeAgentRpc;
    if (unityConnected) {
        snap.bridgeKind = m_unityBridge ? m_unityBridge->bridgeKey() : QStringLiteral("unity");
        snap.currentGame = QJsonValue(unityActual.isEmpty() ? QStringLiteral("unknown") : unityActual);
        snap.liveBackend = m_unityBridge ? m_unityBridge->liveBackendTag() : QStringLiteral("unity");
        snap.hasLiveTranslation = true;
        return snap;
    }

    if (activeAgentRpc) {
        snap.bridgeKind = m_activeBridge->bridgeKey();
        if (isActiveBridgeLiveForTranslation()) {
            snap.currentGame = QJsonValue(m_activeBridge->isTranslationEnabled() ? QStringLiteral("on") : QStringLiteral("off"));
            snap.liveBackend = m_activeBridge->liveBackendTag();
            snap.hasLiveTranslation = true;
            snap.usesAgentRpcLiveToggle = true;
        }
        return snap;
    }

    if (m_activeProfile.hasAntiCheat) {
        return snap;
    }

    if (isActiveBridgeLiveForTranslation()) {
        snap.hasLiveTranslation = true;
        snap.liveBackend = m_activeBridge->liveBackendTag();
        snap.currentGame = QJsonValue(m_activeBridge->isTranslationEnabled() ? QStringLiteral("on") : QStringLiteral("off"));
        snap.reportsConfigFailure = m_activeBridge->reportsConfigUpdateFailure();
        snap.usesLazyAttach = m_activeBridge->supportsLazyLiveAttach();
        return snap;
    }

    if (desc && desc->usesNativeMemoryConsoleMode && m_activeNonUnityPid > 0) {
        const QString lazyKey = lazyTranslationBridgeKeyForProfile(m_activeProfile);
        if (!lazyKey.isEmpty()) {
            snap.hasLiveTranslation = true;
            snap.liveBackend = lazyKey;
            snap.currentGame = QJsonValue(QStringLiteral("off"));
            snap.usesLazyAttach = true;
        }
    }
    return snap;
}

void SessionOrchestrator::activateNativeSpeedFallback(qint64 pid, const engine::EngineProfile &profile)
{
    if (pid <= 0) return;
#ifdef Q_OS_WIN
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!hProc) return;
    DWORD exitCode = 0;
    const bool alive = GetExitCodeProcess(hProc, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(hProc);
    if (!alive) return;
#endif
    m_speedFallbackNative = true;
    emit logMessage(t(
        "ℹ 未检测到可用的脚本调试口，已优雅降级为按需原生调速（1× 零注入）",
        "ℹ No script debugging port available; gracefully degraded to on-demand native speedhack (0 injection at 1×)"));
    if (profile.hasAntiCheat) {
        emit speedModeInfoChanged(
            QStringLiteral("反作弊保护：禁用调速"),
            QStringLiteral("Anti-cheat protection: speed disabled"),
            false,
            QStringLiteral("warning"));
    } else {
        emit speedModeInfoChanged(
            QStringLiteral("按需 Speedhack（已降级原生调速）"),
            QStringLiteral("On-demand Speedhack (native fallback)"),
            true,
            QStringLiteral("secondary"));
    }
}

void SessionOrchestrator::cleanupActiveNonUnitySession()
{
    cancelPendingLocalModelEnable();
    ++m_bridgeGen;
    ++m_shippingPidPollGen;
    m_speedFallbackNative = false;
    m_nativeTranslationDesired = false;
    bool notifySessionEnd = false;
    if (m_activeBridge) {
        notifySessionEnd = m_activeBridge->notifiesSessionEndOnCleanup();
        if (m_activeBridge->prefersAsyncDetach()) {
            m_activeBridge->detachAsync(0);
        } else {
            m_activeBridge->detach(0);
        }
        m_activeBridge.reset();
    }
    if (m_memoryOopBridge) {
        m_memoryOopBridge->detach(0);
    }
    if (!m_activeSessionId.isEmpty() && notifySessionEnd && m_sessions) {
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
    if (isActiveNativeSession) {
        ++m_bridgeGen;
    }
    if (m_fallbackSpeedBridge) {
        if (pid > 0) m_fallbackSpeedBridge->detach(pid);
        if (isActiveNativeSession) m_fallbackSpeedBridge->detach(0);
    }
    if (m_memoryOopBridge) {
        if (pid > 0) m_memoryOopBridge->detach(pid);
        if (isActiveNativeSession) m_memoryOopBridge->detach(0);
    }
    if (m_activeBridge) {
        if (m_activeBridge->prefersAsyncDetach()) {
            if (pid > 0) m_activeBridge->detachAsync(pid);
            if (isActiveNativeSession && !m_activeBridge->usesPidScopedDetach()) {
                m_activeBridge->detachAsync(0);
            } else if (isActiveNativeSession && pid <= 0) {
                m_activeBridge->detachAsync(0);
            }
        } else if (m_activeBridge->reportsConfigUpdateFailure() && m_activeBridge->session().sessionId == sessionId) {
            m_activeBridge->detach(0);
            m_activeBridge.reset();
        }
    }
    if (isActiveNativeSession) {
        m_activeNonUnityPid = 0;
        m_nativeTranslationDesired = false;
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
    if (m_memoryOopBridge) {
        m_memoryOopBridge->detach(0);
    }
    ++m_bridgeGen;
    ++m_shippingPidPollGen;
    m_speedFallbackNative = false;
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
