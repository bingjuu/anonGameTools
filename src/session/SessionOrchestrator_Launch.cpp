// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "session/SessionOrchestrator.h"

#include "bridge_spi/BridgeRegistry.h"
#include "detect/EngineDescriptor.h"
#include "foundation/ProcessSupervisor.h"
#include "local_model/LocalModelServer.h"
#include "session/GameSessionCoordinator.h"

#include <QElapsedTimer>
#include <QProcessEnvironment>
#include <QTimer>
#include <QUuid>

namespace agt::session {

void SessionOrchestrator::wireActiveBridgeSignals(agt::spi::IGameBridge *bridge)
{
    if (!bridge) return;
    const quint64 gen = m_bridgeGen;
    m_activeBridgeWiredGen = gen;
    const engine::BridgeFacets bridgeFacets = bridge->facets();

    connect(bridge, &agt::spi::IGameBridge::bridgeLog, this, [this, gen](const QString &msg) {
        if (m_isClosing || gen != m_bridgeGen) return;
        emit logMessage(msg.toHtmlEscaped());
    });

    if (engine::hasFacet(bridgeFacets, engine::BridgeFacet::AgentRpc)) {
        connect(bridge, &agt::spi::IGameBridge::connectedChanged, this, [this, gen, bridge](bool connected) {
            if (m_isClosing || gen != m_bridgeGen || !connected) return;
            m_speedFallbackNative = false;
            const QJsonObject raw = bridge->capabilities().raw;
            emit logMessage(t("游戏桥接已连接（%1 · 传输: %2）", "Game bridge connected (%1 · transport: %2)")
                                .arg(bridge->bridgeKey(), bridge->transportTag()));
            emit bridgeBoundForAgent(bridge, raw);
            emit universalBridgeConnectedChanged(true);
            if (engine::hasFacet(bridge->facets(), engine::BridgeFacet::LiveTranslation)) {
                emit universalTranslationStateChanged(bridge->isTranslationEnabled(), true);
            }
        });
        connect(bridge, &agt::spi::IGameBridge::pidRedirected, this, [this, gen](qint64 oldPid, qint64 newPid) {
            if (m_isClosing || gen != m_bridgeGen || newPid <= 0) return;
            m_activeNonUnityPid = newPid;
            emit nonUnityPidChanged(oldPid, newPid, true);
        });
        if (bridge->allowSpeedFallbackOnAttachFailure()) {
            connect(bridge, &agt::spi::IGameBridge::degraded, this, [this, gen](qint64 pid, const QString &reason) {
                if (m_isClosing || gen != m_bridgeGen) return;
                if (!reason.isEmpty()) {
                    emit logMessage(t("⚠ 游戏桥接连接失败：%1", "⚠ Game bridge attach failed: %1").arg(reason.toHtmlEscaped()));
                }
                activateNativeSpeedFallback(pid, m_activeProfile);
            });
        }
        return;
    }

    if (engine::hasFacet(bridgeFacets, engine::BridgeFacet::LiveTranslation)) {
        connect(bridge, &agt::spi::IGameBridge::hooksReadyChanged, this, [this, gen, bridge](qint64 pid, bool ready) {
            if (m_isClosing || gen != m_bridgeGen) return;
            if (pid > 0 && m_activeNonUnityPid > 0 && pid != m_activeNonUnityPid) return;
            const auto badge = ready ? bridge->liveReadyBadge() : QPair<QString, QString>{};
            if (ready && !badge.first.isEmpty()) {
                emit logMessage(QStringLiteral("✅ ") + (m_lang == 1 ? badge.first : badge.second));
            }
            emit liveHookBadgeChanged(badge.first, badge.second);
            emit universalBridgeConnectedChanged(ready);
        });
    }
}

bool SessionOrchestrator::attachExistingBridgeForSession(const QString &bridgeKey,
                                                         const agt::spi::BridgeAttachParams &params,
                                                         QString *errorOut)
{
    cleanupActiveNonUnitySession();
    ensureMemoryOopBridge();
    auto bridge = agt::spi::BridgeRegistry::instance().create(bridgeKey, this);
    if (!bridge) {
        if (errorOut) *errorOut = QStringLiteral("Unknown bridge key: %1").arg(bridgeKey);
        return false;
    }
    wireActiveBridgeSignals(bridge.get());
    QString err;
    if (!bridge->attachSync(params, &err)) {
        if (errorOut) *errorOut = err;
        return false;
    }
    if (params.profile.isValid()) {
        m_activeProfile = params.profile;
    }
    if (params.session.pid > 0) {
        m_activeNonUnityPid = params.session.pid;
    }
    if (!params.session.sessionId.isEmpty()) {
        m_activeSessionId = params.session.sessionId;
    }
    if (!params.translationToken.isEmpty()) {
        m_activeTranslationToken = params.translationToken;
    }
    if (bridge->reportsConfigUpdateFailure()) {
        m_nativeTranslationDesired = params.translationEnabled;
    }
    m_activeBridge = std::move(bridge);
    if (engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::AgentRpc)) {
        emit bridgeBoundForAgent(m_activeBridge.get(), m_activeBridge->capabilities().raw);
    }
    return true;
}

bool SessionOrchestrator::launchNonUnity(const engine::EngineProfile &profile,
                                         bool translationEnabled,
                                         bool demosaicEnabled,
                                         qint64 *pidOut,
                                         QString *errZh,
                                         QString *errEn)
{
    if (pidOut) *pidOut = 0;
    cleanupActiveNonUnitySession();
    ensureMemoryOopBridge();

    const AppConfig uiCfg = currentConfig();
    const bool muteAudio = (qEnvironmentVariable("ANONGAMETOOLS_MUTE_AUDIO") == QLatin1String("1"));
    const QString sessionId = !currentSessionId().isEmpty()
                                  ? currentSessionId()
                                  : QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString sessionToken = !currentSessionToken().isEmpty()
                                     ? currentSessionToken()
                                     : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                        + QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QString translationToken = !currentTranslationToken().isEmpty()
                                         ? currentTranslationToken()
                                         : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                            + QUuid::createUuid().toString(QUuid::WithoutBraces));
    const auto *desc = agt::detect::findEngineDescriptorForProfile(profile);
    const QString bridgeKey = (desc && desc->bridgeKey) ? QString::fromUtf8(desc->bridgeKey) : QString();

    if (desc && desc->launchMode == agt::detect::EngineLaunchMode::BridgeManaged) {
        auto bridge = agt::spi::BridgeRegistry::instance().create(bridgeKey, this);
        if (!bridge) {
            if (errZh) *errZh = QStringLiteral("未注册桥接工厂：%1").arg(bridgeKey);
            if (errEn) *errEn = QStringLiteral("Bridge factory not registered: %1").arg(bridgeKey);
            return false;
        }
        m_activeProfile = profile;
        m_activeSessionId = sessionId;
        m_activeTranslationToken = translationToken;
        wireActiveBridgeSignals(bridge.get());

        agt::spi::BridgeLaunchParams lp;
        lp.profile = profile;
        lp.config = uiCfg;
        lp.sessionId = sessionId;
        lp.sessionToken = sessionToken;
        lp.translationToken = translationToken;
        lp.serverPort = static_cast<quint16>(uiCfg.port);
        lp.translationEnabled = translationEnabled;
        lp.demosaicEnabled = demosaicEnabled;
        lp.muteAudio = muteAudio;

        const auto customLaunch = agt::spi::BridgeRegistry::instance().launchHook(bridgeKey);
        const agt::spi::BridgeLaunchResult res = customLaunch ? customLaunch(*bridge, lp) : bridge->launchAndAttach(lp);
        if (!res.ok) {
            if (errZh) *errZh = res.errorZh;
            if (errEn) *errEn = res.errorEn;
            cleanupActiveNonUnitySession();
            return false;
        }
        m_activeNonUnityPid = res.pid;
        m_activeBridge = std::move(bridge);
        if (pidOut) *pidOut = res.pid;
        return true;
    }

    const bool effectiveTranslation = translationEnabled && uiCfg.translation_enabled;

    // Optional pre-launch cooperative bridge mount (e.g. UE4SS Lua mod)
    if (desc && desc->supportsPreLaunchAttach && !bridgeKey.isEmpty() && !profile.hasAntiCheat) {
        auto preBridge = agt::spi::BridgeRegistry::instance().create(bridgeKey, this);
        if (preBridge) {
            agt::spi::BridgeAttachParams ap;
            ap.profile = profile;
            ap.config = uiCfg;
            ap.session.sessionId = sessionId;
            ap.translationToken = translationToken;
            ap.serverPort = static_cast<quint16>(uiCfg.port);
            ap.translationEnabled = effectiveTranslation;
            ap.hasAntiCheat = profile.hasAntiCheat;
            QString preErr;
            if (preBridge->attachSync(ap, &preErr)) {
                m_activeBridge = std::move(preBridge);
                m_activeSessionId = sessionId;
                m_activeTranslationToken = translationToken;
                emit logMessage(t("✅ 已非侵入挂载协作翻译桥接（%1）",
                                  "✅ Cooperatively mounted translation bridge (%1)").arg(bridgeKey));
            } else if (!preErr.isEmpty() && !preBridge->lastAttachSkippedOptional()) {
                emit logMessage(t("⚠ 协作翻译桥接挂载失败（将回退默认钩子）：%1",
                                  "⚠ Cooperative bridge mount failed (falling back to default hook): %1")
                                    .arg(preErr.toHtmlEscaped()));
            }
        }
    }

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    agt::proc::applyProxyEnvironment(env, uiCfg);
    agt::proc::LaunchSpec spec;
    spec.program = profile.targetPath;
    spec.workingDir = profile.gameDir;
    spec.env = env;
    spec.hiddenWindow = false;
    spec.nullStdIo = true;
    qint64 pid = 0;
    if (!agt::proc::ManagedProcess::startDetached(spec, &pid)) {
        cleanupActiveNonUnitySession();
        if (errZh) *errZh = QStringLiteral("游戏启动失败（无法执行 %1）").arg(profile.targetPath);
        if (errEn) *errEn = QStringLiteral("The game did not start (could not run %1)").arg(profile.targetPath);
        return false;
    }
    if (pidOut) *pidOut = pid;
    if (pid > 0 && desc && desc->usesNativeMemoryConsoleMode) {
        m_activeProfile = profile;
        m_activeNonUnityPid = pid;
        m_activeSessionId = sessionId;
        m_activeTranslationToken = translationToken;
        if (isPreLaunchLiveBridgeMounted()) {
            m_activeBridge->redirectPid(pid);
        }
    }

    if (desc && desc->usesNativeMemoryConsoleMode && pid > 0) {
        m_nativeTranslationDesired = !profile.hasAntiCheat && effectiveTranslation;
        const QString postBridgeKey = lazyTranslationBridgeKeyForProfile(profile);
        if (desc->supportsShippingPidRedirect) {
            const bool isShippingExe = isUnrealShippingExePath(profile.targetPath);
            if (!isShippingExe) {
                startShippingPidPolling(profile, pid, sessionId, translationToken,
                                        !isPreLaunchLiveBridgeMounted() && m_nativeTranslationDesired);
            } else if (!isPreLaunchLiveBridgeMounted() && m_nativeTranslationDesired && !postBridgeKey.isEmpty()) {
                attachLazyTranslationBridge(postBridgeKey, pid, sessionId, translationToken, true, profile.hasAntiCheat);
            }
        } else if (m_nativeTranslationDesired && !postBridgeKey.isEmpty()) {
            attachLazyTranslationBridge(postBridgeKey, pid, sessionId, translationToken, true, profile.hasAntiCheat);
        }
    }
    return true;
}

void SessionOrchestrator::cancelPendingLocalModelEnable()
{
    ++m_pendingLocalModelEnableGen;
    if (m_pendingLocalModelConn) {
        QObject::disconnect(m_pendingLocalModelConn);
        m_pendingLocalModelConn = {};
    }
    if (m_pendingLocalModelTimeoutConn) {
        QObject::disconnect(m_pendingLocalModelTimeoutConn);
        m_pendingLocalModelTimeoutConn = {};
    }
    if (m_pendingLocalModelTimer) {
        m_pendingLocalModelTimer->stop();
    }
}

void SessionOrchestrator::ensureLocalModelReadyForTranslation(std::function<void()> onReady,
                                                              std::function<void(const QString &)> onFailed)
{
    cancelPendingLocalModelEnable();

    const AppConfig cfg = currentConfig();
    if (cfg.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) != 0
        || !m_localModel
        || m_localModel->isRunning()) {
        if (onReady) onReady();
        return;
    }

    const LocalModelServer::State state = m_localModel->state();
    if (state == LocalModelServer::State::Downloading) {
        const QString reason = t("本地模型正在下载中，请等待完成后再开启翻译",
                                 "Local model is currently downloading; wait for it to finish before enabling translation.");
        emit logMessage(QStringLiteral("⚠ ") + reason.toHtmlEscaped());
        if (onFailed) onFailed(reason);
        return;
    }
    if (state == LocalModelServer::State::Stopping) {
        const QString reason = t("本地模型正在停止中，请稍候再开启翻译",
                                 "Local model is currently stopping; please try again in a moment.");
        emit logMessage(QStringLiteral("⚠ ") + reason.toHtmlEscaped());
        if (onFailed) onFailed(reason);
        return;
    }

    if (state != LocalModelServer::State::Starting) {
        if (!cfg.local_model_auto_start) {
            const QString reason = t("本地模型尚未启动且未开启「自动启动」，请先到「设置 → 翻译」启动模型或开启自动启动",
                                     "Local model is not running and auto-start is disabled; start it in Settings -> Translation or enable auto-start first.");
            emit logMessage(QStringLiteral("⚠ ") + reason.toHtmlEscaped());
            if (onFailed) onFailed(reason);
            return;
        }
        if (!m_localModel->isReadyToStart(cfg)) {
            const QString reason = t("本地模型尚未下载或未就绪，请先到「设置 → 翻译」下载模型或将 .gguf 放入 models 目录",
                                     "Local model is not downloaded or ready yet; download a preset in Settings -> Translation or place a .gguf into models/ first.");
            emit logMessage(QStringLiteral("⚠ ") + reason.toHtmlEscaped());
            if (onFailed) onFailed(reason);
            return;
        }
    }

    const quint64 gen = m_pendingLocalModelEnableGen;
    emit logMessage(t("🔄 局内开启翻译：正在启动本地模型并等待就绪…",
                      "🔄 Mid-session translation enable: starting local model and waiting for readiness…"));

    if (!m_pendingLocalModelTimer) {
        m_pendingLocalModelTimer = new QTimer(this);
        m_pendingLocalModelTimer->setSingleShot(true);
    }

    auto onReadyShared = std::make_shared<std::function<void()>>(std::move(onReady));
    auto onFailedShared = std::make_shared<std::function<void(const QString &)>>(std::move(onFailed));

    m_pendingLocalModelConn = connect(
        m_localModel, &LocalModelServer::stateChanged, this,
        [this, gen, onReadyShared, onFailedShared](LocalModelServer::State nextState, const QString &detailZh, const QString &detailEn) {
            if (m_isClosing || gen != m_pendingLocalModelEnableGen) return;
            if (nextState == LocalModelServer::State::Running) {
                auto cb = *onReadyShared;
                cancelPendingLocalModelEnable();
                emit logMessage(t("✅ 本地模型已就绪，正在开启翻译…", "✅ Local model is ready; enabling translation…"));
                if (cb) cb();
                return;
            }
            if (nextState == LocalModelServer::State::Error || nextState == LocalModelServer::State::Stopped) {
                const QString err = (m_lang == 1)
                                        ? (!detailZh.isEmpty() ? detailZh : (m_localModel ? m_localModel->lastErrorZh() : QString()))
                                        : (!detailEn.isEmpty() ? detailEn : (m_localModel ? m_localModel->lastErrorEn() : QString()));
                const QString reason = err.isEmpty() ? t("本地模型启动失败", "Local model failed to start.") : err;
                auto cb = *onFailedShared;
                cancelPendingLocalModelEnable();
                emit logMessage(QStringLiteral("⚠ ") + reason.toHtmlEscaped());
                if (cb) cb(reason);
            }
        });

    m_pendingLocalModelTimeoutConn = connect(
        m_pendingLocalModelTimer, &QTimer::timeout, this,
        [this, gen, onFailedShared]() {
            if (m_isClosing || gen != m_pendingLocalModelEnableGen) return;
            auto cb = *onFailedShared;
            cancelPendingLocalModelEnable();
            const QString reason = t("等待本地模型启动超时，已取消开启翻译",
                                     "Timed out waiting for local model to start; cancelled enabling translation.");
            emit logMessage(QStringLiteral("⚠ ") + reason.toHtmlEscaped());
            if (cb) cb(reason);
        });

    if (state != LocalModelServer::State::Starting) {
        m_localModel->startOnly(cfg);
    }
    if (!m_isClosing && gen == m_pendingLocalModelEnableGen && m_localModel) {
        if (m_localModel->isRunning()) {
            auto cb = *onReadyShared;
            cancelPendingLocalModelEnable();
            emit logMessage(t("✅ 本地模型已就绪，正在开启翻译…", "✅ Local model is ready; enabling translation…"));
            if (cb) cb();
        } else if (m_localModel->state() == LocalModelServer::State::Starting) {
            m_pendingLocalModelTimer->start(60000);
        }
    }
}

void SessionOrchestrator::applyUniversalTranslation(bool enabled)
{
    if (!enabled) {
        cancelPendingLocalModelEnable();
        applyUniversalTranslationImpl(false);
        return;
    }
    if (m_activeProfile.hasAntiCheat) {
        cancelPendingLocalModelEnable();
        applyUniversalTranslationImpl(true);
        return;
    }

    const AppConfig cfg = currentConfig();
    const bool needsLocalWait =
        cfg.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) == 0
        && m_localModel && !m_localModel->isRunning();
    if (needsLocalWait) {
        emit universalTranslationStateChanged(true, false);
    }

    const QString expectedKindId = m_activeProfile.kindId;
    const QString expectedGameDir = m_activeProfile.gameDir;
    const QString expectedSid = currentSessionId();
    ensureLocalModelReadyForTranslation(
        [self = QPointer<SessionOrchestrator>(this), expectedKindId, expectedGameDir, expectedSid]() {
            if (!self || self->m_isClosing) return;
            if (self->m_activeProfile.kindId != expectedKindId
                || self->m_activeProfile.gameDir != expectedGameDir
                || (!expectedSid.isEmpty() && self->currentSessionId() != expectedSid)) {
                return;
            }
            self->applyUniversalTranslationImpl(true);
        },
        [self = QPointer<SessionOrchestrator>(this), expectedKindId, expectedGameDir, expectedSid](const QString &reason) {
            if (!self || self->m_isClosing) return;
            if (self->m_activeProfile.kindId != expectedKindId
                || self->m_activeProfile.gameDir != expectedGameDir
                || (!expectedSid.isEmpty() && self->currentSessionId() != expectedSid)) {
                return;
            }
            self->m_nativeTranslationDesired = false;
            emit self->universalTranslationStateChanged(false, false);
            if (!reason.isEmpty()) {
                emit self->toastRequested(reason, true);
            }
        });
}

void SessionOrchestrator::applyUniversalTranslationImpl(bool enabled)
{
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeProfile);
    const QString sid = currentSessionId();
    if (enabled && m_activeProfile.hasAntiCheat) {
        m_nativeTranslationDesired = false;
        emit universalTranslationStateChanged(false, false);
        return;
    }

    // 1. Bridge-managed live translation (AgentRpc + LiveTranslation, e.g. WebCdp, RenPy, or live external AgentRpc+LiveTranslation)
    const bool hasAgentRpcLiveTx = m_activeBridge
        && engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::AgentRpc)
        && engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::LiveTranslation);
    const bool isAgentRpcLiveTx = enabled
        ? (isActiveBridgeLiveForTranslation() && engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::AgentRpc))
        : hasAgentRpcLiveTx;
    if ((desc && desc->launchMode == agt::detect::EngineLaunchMode::BridgeManaged) || isAgentRpcLiveTx) {
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (enabled && !m_sessions->hasEnabledOwner()) return;
        }
        const bool conn = m_activeBridge && m_activeBridge->isConnected()
            && engine::hasFacet(m_activeBridge->facets(), engine::BridgeFacet::LiveTranslation);
        if (conn) {
            QPointer<SessionOrchestrator> self(this);
            m_activeBridge->setTranslationEnabled(enabled, nullptr, [self, enabled, sid](bool, const QString &) {
                if (!self || enabled || !self->m_sessions || sid.isEmpty()) return;
                self->m_sessions->translationOffConfirmed(sid);
            });
        } else if (!enabled && m_sessions && !sid.isEmpty()) {
            m_sessions->translationOffConfirmed(sid);
        }
        emit universalTranslationStateChanged(enabled, enabled && conn);
        return;
    }

    if (!desc || !desc->usesNativeMemoryConsoleMode) return;

    // 2. Cooperative pre-launched config-file live bridge (e.g. UE4SS)
    if (isPreLaunchLiveBridgeMounted()) {
        const bool prevEnabled = m_activeBridge->isTranslationEnabled();
        const auto badge = m_activeBridge->liveReadyBadge();
        QString err;
        if (!m_activeBridge->setTranslationEnabled(enabled, &err)) {
            emit logMessage(t("⚠ 实时翻译开关切换失败：%1", "⚠ Live translation toggle failed: %1").arg(err.toHtmlEscaped()));
            emit toastRequested(err, true);
            m_nativeTranslationDesired = prevEnabled;
            emit liveHookBadgeChanged(badge.first, badge.second);
            emit universalBridgeConnectedChanged(true);
            emit universalTranslationStateChanged(prevEnabled, prevEnabled);
            return;
        }
        m_nativeTranslationDesired = enabled;
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (!enabled) {
                m_sessions->translationOffConfirmed(sid);
            } else if (!m_activeBridge->isTranslationEnabled()) {
                return;
            }
        }
        emit liveHookBadgeChanged(badge.first, badge.second);
        emit universalBridgeConnectedChanged(true);
        emit universalTranslationStateChanged(enabled, true);
        return;
    }

    // 3. Lazy-attach native hook live translation (e.g. RGSS, NativeText)
    m_nativeTranslationDesired = enabled;
    if (m_sessions && !sid.isEmpty()) {
        m_sessions->translationPreferenceChanged(enabled, sid);
        if (enabled && !m_sessions->hasEnabledOwner()) return;
    }
    const QString lazyKey = lazyTranslationBridgeKeyForProfile(m_activeProfile);
    if (enabled) {
        const qint64 pid = desc->supportsShippingPidRedirect ? resolveEffectiveNativePid() : currentEffectivePid();
        const bool alreadyAttached = m_activeBridge && m_activeBridge->bridgeKey() == lazyKey
            && pid > 0 && m_activeBridge->isAttached(pid);
        if (alreadyAttached) {
            if (m_activeBridgeWiredGen != m_bridgeGen) {
                disconnect(m_activeBridge.get(), nullptr, this, nullptr);
                wireActiveBridgeSignals(m_activeBridge.get());
            }
            m_activeBridge->setTranslationEnabled(true);
            const bool ready = m_activeBridge->isHooksReady();
            const auto badge = ready ? m_activeBridge->liveReadyBadge() : QPair<QString, QString>{};
            emit liveHookBadgeChanged(badge.first, badge.second);
            emit universalBridgeConnectedChanged(ready);
            emit universalTranslationStateChanged(true, ready);
        } else {
            attachLazyTranslationBridge(lazyKey, pid, sid, currentTranslationToken(), true, m_activeProfile.hasAntiCheat, true);
        }
    } else {
        if (m_activeBridge && m_activeBridge->bridgeKey() == lazyKey) {
            m_activeBridge->setTranslationEnabled(false);
        }
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationOffConfirmed(sid);
        }
        emit universalTranslationStateChanged(false, false);
    }
}

bool SessionOrchestrator::handleTranslationStartFailed(const QString &sessionId)
{
    if (sessionId.isEmpty()) return false;
    const QString activeSid = currentSessionId();
    const bool matches = (activeSid == sessionId)
        || (m_activeBridge && m_activeBridge->session().sessionId == sessionId);
    if (!matches) return false;

    m_nativeTranslationDesired = false;
    if (m_activeBridge && (m_activeBridge->isConnected() || m_activeBridge->isAttached())) {
        m_activeBridge->setTranslationEnabled(false);
    }
    emit universalTranslationStateChanged(false, false);
    emit toastRequested(t("翻译服务启动失败，请检查端口", "The translation service didn't start; check the port"), true);
    return true;
}

void SessionOrchestrator::rollbackFailedLazyTranslation(const QString &sid,
                                                        const QString &reason,
                                                        bool showUiToast)
{
    m_nativeTranslationDesired = false;
    if (!reason.isEmpty()) {
        emit logMessage(t("⚠ 实时翻译钩子挂载失败：%1", "⚠ Live translation hook attach failed: %1").arg(reason.toHtmlEscaped()));
        if (showUiToast) emit toastRequested(reason, true);
    }
    emit liveHookBadgeChanged(QString(), QString());
    emit universalBridgeConnectedChanged(false);
    emit universalTranslationStateChanged(false, false);
    if (m_sessions && !sid.isEmpty()) {
        m_sessions->translationPreferenceChanged(false, sid);
        m_sessions->translationOffConfirmed(sid);
    }
}

void SessionOrchestrator::attachLazyTranslationBridge(const QString &bridgeKey,
                                                      qint64 pid,
                                                      const QString &sid,
                                                      const QString &translationToken,
                                                      bool initiallyEnabled,
                                                      bool hasAntiCheat,
                                                      bool showUiToast,
                                                      std::function<void(bool ok)> onDone)
{
    if (pid <= 0 || bridgeKey.isEmpty()) {
        rollbackFailedLazyTranslation(
            sid,
            t("原生游戏进程未就绪，无法挂载实时翻译钩子", "Native game process is not running; cannot attach live translation hook"),
            showUiToast);
        if (onDone) onDone(false);
        return;
    }
    if (!m_activeBridge || m_activeBridge->bridgeKey() != bridgeKey) {
        auto next = agt::spi::BridgeRegistry::instance().create(bridgeKey, this);
        if (!next) {
            rollbackFailedLazyTranslation(sid, QStringLiteral("%1 bridge unavailable").arg(bridgeKey), showUiToast);
            if (onDone) onDone(false);
            return;
        }
        ++m_bridgeGen;
        if (m_activeBridge) {
            if (m_activeBridge->prefersAsyncDetach()) m_activeBridge->detachAsync(0);
            else m_activeBridge->detach(0);
        }
        wireActiveBridgeSignals(next.get());
        m_activeBridge = std::move(next);
    } else if (m_activeBridgeWiredGen != m_bridgeGen) {
        disconnect(m_activeBridge.get(), nullptr, this, nullptr);
        wireActiveBridgeSignals(m_activeBridge.get());
    }
    const quint64 gen = m_bridgeGen;
    const AppConfig uiCfg = currentConfig();
    agt::spi::BridgeAttachParams ap;
    ap.session.pid = pid;
    ap.session.sessionId = sid;
    ap.profile = m_activeProfile;
    ap.config = uiCfg;
    ap.serverPort = static_cast<quint16>(uiCfg.port);
    ap.translationToken = translationToken;
    ap.translationEnabled = initiallyEnabled;
    ap.hasAntiCheat = hasAntiCheat;

    QPointer<SessionOrchestrator> self(this);
    auto attachCb = [self, gen, sid, initiallyEnabled, showUiToast, onDone = std::move(onDone)](bool ok, const QString &err) {
        if (!self || self->m_isClosing || gen != self->m_bridgeGen) return;
        if (!ok) {
            self->rollbackFailedLazyTranslation(sid, err, showUiToast);
            if (onDone) onDone(false);
            emit self->activeBridgeAttachFinished();
            return;
        }
        if (!sid.isEmpty()) self->m_activeSessionId = sid;
        const bool ready = self->m_activeBridge && self->m_activeBridge->isHooksReady();
        const auto badge = (ready && self->m_activeBridge) ? self->m_activeBridge->liveReadyBadge() : QPair<QString, QString>{};
        emit self->liveHookBadgeChanged(badge.first, badge.second);
        emit self->universalBridgeConnectedChanged(ready);
        emit self->universalTranslationStateChanged(initiallyEnabled, ready);
        if (onDone) onDone(true);
        emit self->activeBridgeAttachFinished();
    };
    const auto customAttach = agt::spi::BridgeRegistry::instance().attachHook(bridgeKey);
    if (customAttach) customAttach(*m_activeBridge, ap, std::move(attachCb));
    else m_activeBridge->attachExisting(ap, std::move(attachCb));
}

qint64 SessionOrchestrator::resolveEffectiveNativePid()
{
    qint64 pid = currentEffectivePid();
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeProfile);
    if (pid > 0 && desc && desc->supportsShippingPidRedirect && m_pidResolver) {
        const qint64 resolved = m_pidResolver(pid, m_activeProfile.targetPath);
        if (resolved > 0 && resolved != pid) {
            applyResolvedUnrealPid(resolved, m_activeProfile);
            pid = resolved;
        }
    }
    return pid;
}

void SessionOrchestrator::applyResolvedUnrealPid(qint64 resolvedPid, const engine::EngineProfile &profile)
{
    if (resolvedPid <= 0 || resolvedPid == m_activeNonUnityPid) return;
    const qint64 oldPid = m_activeNonUnityPid;
    m_activeNonUnityPid = resolvedPid;
    emit nonUnityPidChanged(oldPid, resolvedPid, false);
    emit logMessage(t("🎯 已自动锁定真实游戏主进程（pid %1 → %2）",
                      "🎯 Redirected bootstrapper to target game process (pid %1 -> %2)")
                        .arg(oldPid)
                        .arg(resolvedPid));

    if (m_fallbackSpeedBridge && oldPid > 0 && m_fallbackSpeedBridge->isSpeedInjected(oldPid)) {
        m_fallbackSpeedBridge->redirectPid(resolvedPid);
    }

    if (isPreLaunchLiveBridgeMounted()) {
        m_activeBridge->redirectPid(resolvedPid);
        return;
    }

    const QString fallbackKey = lazyTranslationBridgeKeyForProfile(profile);
    const bool hasLazy = m_activeBridge && m_activeBridge->bridgeKey() == fallbackKey;
    const bool wasAttachedOld = hasLazy && oldPid > 0 && m_activeBridge->isAttached(oldPid);
    const bool wasEnabledOld = wasAttachedOld && m_activeBridge->isTranslationEnabled();
    if (wasAttachedOld) {
        m_activeBridge->detachAsync(oldPid);
    }
    if (!profile.hasAntiCheat && !fallbackKey.isEmpty() && (wasAttachedOld || m_nativeTranslationDesired)
        && !(hasLazy && m_activeBridge->isAttached(resolvedPid))) {
        attachLazyTranslationBridge(fallbackKey,
                                    resolvedPid,
                                    currentSessionId(),
                                    currentTranslationToken(),
                                    wasEnabledOld || m_nativeTranslationDesired,
                                    profile.hasAntiCheat);
    }
}

void SessionOrchestrator::startShippingPidPolling(const engine::EngineProfile &profile,
                                                  qint64 rootPid,
                                                  const QString &sessionId,
                                                  const QString &translationToken,
                                                  bool attachFallbackIfNotPreMounted)
{
    if (rootPid <= 0) return;
    const quint64 gen = ++m_shippingPidPollGen;
    auto *timer = new QTimer(this);
    timer->setInterval(250);
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    connect(timer, &QTimer::timeout, this,
            [this, timer, gen, elapsed, profile, rootPid, sessionId, translationToken, attachFallbackIfNotPreMounted]() {
                const auto *desc = agt::detect::findEngineDescriptorForProfile(m_activeProfile);
                if (m_isClosing || gen != m_shippingPidPollGen || !desc || !desc->supportsShippingPidRedirect) {
                    timer->stop();
                    timer->deleteLater();
                    return;
                }
                const qint64 resolved = m_pidResolver ? m_pidResolver(rootPid, profile.targetPath) : 0;
                if (resolved > 0 && resolved != rootPid) {
                    timer->stop();
                    timer->deleteLater();
                    applyResolvedUnrealPid(resolved, profile);
                    return;
                }
                if (elapsed->elapsed() >= 6000) {
                    timer->stop();
                    timer->deleteLater();
                    const QString fallbackKey = lazyTranslationBridgeKeyForProfile(profile);
                    const bool attachedRoot = m_activeBridge && m_activeBridge->bridgeKey() == fallbackKey
                        && m_activeBridge->isAttached(rootPid);
                    if (attachFallbackIfNotPreMounted && m_nativeTranslationDesired && !isPreLaunchLiveBridgeMounted()
                        && !profile.hasAntiCheat && !attachedRoot && !fallbackKey.isEmpty()) {
                        attachLazyTranslationBridge(fallbackKey, rootPid, sessionId, translationToken, true, profile.hasAntiCheat);
                    }
                }
            });
    timer->start();
}

} // namespace agt::session
