// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/IGameBridge.h"
#include "detect/EngineDescriptor.h"
#include "detect/EngineDetector.h"
#include "foundation/ConfigManager.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QMetaObject>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QString>

#include <functional>
#include <memory>

class GameSessionCoordinator;
class LocalModelServer;
class QTimer;

namespace agt::session {

struct TranslationStateSnapshot {
    bool bridgeConnected = false;
    QString bridgeKind = QStringLiteral("none");
    QJsonValue currentGame;
    QString liveBackend = QStringLiteral("none");
    bool hasLiveTranslation = false;
    bool usesLazyAttach = false;
    bool reportsConfigFailure = false;
    bool usesAgentRpcLiveToggle = false;
};

// Headless Layer 3 owner for multi-engine orthogonal facet binding (AgentRpc, LiveTranslation,
// SpeedControl, MemoryOop), PID redirection, native speedhack fallback, universal speed &
// translation routing, and mid-session local model readiness gating. ZERO Qt6::Widgets dependency.
class SessionOrchestrator : public QObject
{
    Q_OBJECT
public:
    using PidResolver = std::function<qint64(qint64 rootPid, const QString &targetPath)>;
    using ConfigProvider = std::function<AppConfig()>;
    using StringProvider = std::function<QString()>;
    using PidProvider = std::function<qint64()>;

    explicit SessionOrchestrator(GameSessionCoordinator *sessions,
                                 LocalModelServer *localModel,
                                 QObject *parent = nullptr);
    ~SessionOrchestrator() override;

    void setLanguage(int lang) { m_lang = lang; }
    void setClosing(bool closing) { m_isClosing = closing; }
    void setPidResolver(PidResolver resolver) { m_pidResolver = std::move(resolver); }
    void setConfigProvider(ConfigProvider provider) { m_configProvider = std::move(provider); }
    void setSessionProviders(StringProvider sessionId,
                             StringProvider sessionToken,
                             StringProvider translationToken,
                             PidProvider launcherPid);
    void setUnityBridge(agt::spi::IGameBridge *unityBridge) { m_unityBridge = unityBridge; }

    void runStartupSweepers();
    void probeDetectedProfile(const engine::EngineProfile &profile);
    void setActiveProfile(const engine::EngineProfile &profile, qint64 pid = 0);
    void setActiveSessionIdentity(const QString &sessionId, const QString &translationToken = {});

    bool launchNonUnity(const engine::EngineProfile &profile,
                        bool translationEnabled,
                        bool demosaicEnabled,
                        qint64 *pidOut,
                        QString *errZh,
                        QString *errEn);

    bool attachExistingBridgeForSession(const QString &bridgeKey,
                                        const agt::spi::BridgeAttachParams &params,
                                        QString *errorOut = nullptr);

    bool applySpeed(double multiplier, QString *errorOut = nullptr, bool showUiToast = true);
    QJsonObject applyAgentSpeedTool(double rawMultiplier);
    void restoreSpeedSync(int timeoutMs = 1500);

    void applyUniversalTranslation(bool enabled);
    void ensureLocalModelReadyForTranslation(std::function<void()> onReady,
                                             std::function<void(const QString &)> onFailed);
    void cancelPendingLocalModelEnable();
    bool handleTranslationStartFailed(const QString &sessionId);

    void applyRpgGold(qint64 gold);
    void applyRpgNoclip(bool enabled);
    void updateTargetLang(const QString &targetLang);

    qint64 resolveEffectiveNativePid();
    void applyResolvedUnrealPid(qint64 resolvedPid, const engine::EngineProfile &profile);

    void onGameSessionEnded(const QString &sessionId, qint64 pid);
    void onControlSessionDetached();
    void onGameFinished();
    void shutdownSync();

    // Orthogonal bridge facet accessors
    agt::spi::IGameBridge *agentRpcBridge() const;
    agt::spi::IGameBridge *translationBridge() const;
    agt::spi::IGameBridge *speedBridge() const;
    agt::spi::IGameBridge *memoryOopBridge() const { return m_memoryOopBridge.get(); }
    agt::spi::IGameBridge *ensureMemoryOopBridge();

    // Compatibility / direct lifecycle accessors
    agt::spi::IGameBridge *activeBridge() const { return m_activeBridge.get(); }
    agt::spi::IGameBridge *activeSpeedBridge() const { return speedBridge(); }
    agt::spi::IGameBridge *fallbackSpeedBridge() const { return m_fallbackSpeedBridge.get(); }
    agt::spi::IGameBridge *unityBridge() const { return m_unityBridge.data(); }

    const engine::EngineProfile &activeProfile() const { return m_activeProfile; }
    qint64 activeNonUnityPid() const { return m_activeNonUnityPid; }
    QString activeSessionId() const { return currentSessionId(); }
    bool isWebCdpSpeedFallbackNative() const { return m_speedFallbackNative; }
    bool isNativeTranslationDesired() const { return m_nativeTranslationDesired; }
    void setNativeTranslationDesired(bool desired) { m_nativeTranslationDesired = desired; }

    bool isBridgeConnected(const QString &bridgeKey) const;
    bool isActiveBridgeReady() const;
    bool isActiveBridgeAttaching() const;
    bool isLiveTranslationAttachedAndEnabled() const;
    QPair<QString, QString> activeLiveHookBadge() const;
    bool resolveInitialUniversalTranslationOn(const engine::EngineProfile &profile,
                                              bool launchTranslation,
                                              const QString &sessionId);

    TranslationStateSnapshot translationSnapshot(bool unityConnected, const QString &unityActual) const;

    static bool isUnrealShippingExePath(const QString &exePath);

signals:
    void logMessage(const QString &html);
    void toastRequested(const QString &message, bool isError);
    void bridgeBoundForAgent(agt::spi::IGameBridge *bridge, const QJsonObject &capabilities);
    void universalBridgeConnectedChanged(bool connected);
    void universalTranslationStateChanged(bool enabled, bool active);
    void liveHookBadgeChanged(const QString &zhBadge, const QString &enBadge);
    void speedModeInfoChanged(const QString &zhBadge,
                              const QString &enBadge,
                              bool speedEnabled,
                              const QString &tone);
    void speedDisplaySyncRequested(double multiplier);
    void nonUnityPidChanged(qint64 oldPid, qint64 newPid, bool reopenUniversal);
    void activeBridgeAttachFinished();

private:
    QString t(const char *zh, const char *en) const;
    AppConfig currentConfig() const;
    QString currentSessionId() const;
    QString currentSessionToken() const;
    QString currentTranslationToken() const;
    qint64 currentEffectivePid() const;
    QString lazyTranslationBridgeKeyForProfile(const engine::EngineProfile &profile) const;
    bool isPreLaunchLiveBridgeMounted() const;
    bool isActiveBridgeLiveForTranslation() const;

    agt::spi::IGameBridge *ensureFallbackSpeedBridge();
    void wireActiveBridgeSignals(agt::spi::IGameBridge *bridge);
    void cleanupActiveNonUnitySession();
    void applyUniversalTranslationImpl(bool enabled);
    void activateNativeSpeedFallback(qint64 pid, const engine::EngineProfile &profile);
    void rollbackFailedLazyTranslation(const QString &sid, const QString &reason, bool showUiToast = false);
    void attachLazyTranslationBridge(const QString &bridgeKey,
                                     qint64 pid,
                                     const QString &sid,
                                     const QString &translationToken,
                                     bool initiallyEnabled,
                                     bool hasAntiCheat,
                                     bool showUiToast = false,
                                     std::function<void(bool ok)> onDone = {});
    void startShippingPidPolling(const engine::EngineProfile &profile,
                                 qint64 rootPid,
                                 const QString &sessionId,
                                 const QString &translationToken,
                                 bool attachFallbackIfNotPreMounted);

    QPointer<GameSessionCoordinator> m_sessions;
    QPointer<LocalModelServer> m_localModel;
    QPointer<agt::spi::IGameBridge> m_unityBridge;
    std::unique_ptr<agt::spi::IGameBridge> m_activeBridge;
    std::unique_ptr<agt::spi::IGameBridge> m_fallbackSpeedBridge;
    std::unique_ptr<agt::spi::IGameBridge> m_memoryOopBridge;

    PidResolver m_pidResolver;
    ConfigProvider m_configProvider;
    StringProvider m_sessionIdProvider;
    StringProvider m_sessionTokenProvider;
    StringProvider m_translationTokenProvider;
    PidProvider m_launcherPidProvider;

    engine::EngineProfile m_activeProfile;
    qint64 m_activeNonUnityPid = 0;
    QString m_activeSessionId;
    QString m_activeTranslationToken;
    bool m_speedFallbackNative = false;
    bool m_nativeTranslationDesired = false;
    bool m_isClosing = false;
    int m_lang = 1;
    quint64 m_bridgeGen = 0;
    quint64 m_activeBridgeWiredGen = 0;
    quint64 m_shippingPidPollGen = 0;
    quint64 m_pendingLocalModelEnableGen = 0;
    QMetaObject::Connection m_pendingLocalModelConn;
    QMetaObject::Connection m_pendingLocalModelTimeoutConn;
    QTimer *m_pendingLocalModelTimer = nullptr;
};

} // namespace agt::session
