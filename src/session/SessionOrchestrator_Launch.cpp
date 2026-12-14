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
    const QString key = bridge->bridgeKey();

    connect(bridge, &agt::spi::IGameBridge::bridgeLog, this, [this, gen](const QString &msg) {
        if (m_isClosing || gen != m_bridgeGen) return;
        emit logMessage(msg.toHtmlEscaped());
    });

    if (key == QLatin1String("web-cdp")) {
        connect(bridge, &agt::spi::IGameBridge::connectedChanged, this, [this, gen, bridge](bool connected) {
            if (m_isClosing || gen != m_bridgeGen || !connected) return;
            m_webCdpSpeedFallbackNative = false;
            const QJsonObject raw = bridge->capabilities().raw;
            const QString adapter = raw.value(QStringLiteral("adapter")).toString(QStringLiteral("generic-web"));
            const QString hint = raw.value(QStringLiteral("engineHint")).toString();
            const bool isNwjsPlugin = (bridge->transportTag() == QLatin1String(agt::spi::kTransportNwjsPlugin));
            emit logMessage(
                isNwjsPlugin
                    ? t("NW.js 插件桥接已连接（免 CDP · 适配器: %1 · 引擎: %2）",
                        "NW.js plugin bridge connected (zero-CDP · adapter: %1 · engine: %2)")
                          .arg(adapter, hint.isEmpty() ? adapter : hint)
                    : t("Web CDP 桥接已连接（适配器: %1 · 引擎: %2）",
                        "Web CDP bridge connected (adapter: %1 · engine: %2)")
                          .arg(adapter, hint.isEmpty() ? adapter : hint));
            emit bridgeBoundForAgent(bridge, raw);
            if (m_activeProfile.family == engine::RuntimeFamily::WebCdp) {
                emit universalBridgeConnectedChanged(true);
                emit universalTranslationStateChanged(bridge->isTranslationEnabled(), true);
            }
        });
        connect(bridge, &agt::spi::IGameBridge::pidRedirected, this, [this, gen](qint64 oldPid, qint64 newPid) {
            if (m_isClosing || gen != m_bridgeGen || newPid <= 0) return;
            m_activeNonUnityPid = newPid;
            emit nonUnityPidChanged(oldPid, newPid, true);
        });
        connect(bridge, &agt::spi::IGameBridge::degraded, this, [this, gen](qint64 pid, const QString &reason) {
            if (m_isClosing || gen != m_bridgeGen) return;
            if (!reason.isEmpty()) {
                emit logMessage(t("⚠ Web CDP 桥接连接失败：%1", "⚠ Web CDP bridge attach failed: %1").arg(reason.toHtmlEscaped()));
            }
            activateWebCdpNativeSpeedFallback(pid, m_activeProfile);
        });
    } else if (key == QLatin1String("renpy")) {
        connect(bridge, &agt::spi::IGameBridge::connectedChanged, this, [this, gen, bridge](bool connected) {
            if (m_isClosing || gen != m_bridgeGen || !connected) return;
            const QJsonObject raw = bridge->capabilities().raw;
            const QString pyVer = raw.value(QStringLiteral("pythonVersion")).toString(QStringLiteral("?"));
            emit logMessage(t("Ren'Py 桥接已连接（Python %1）", "Ren'Py bridge connected (Python %1)").arg(pyVer));
            emit bridgeBoundForAgent(bridge, raw);
            if (m_activeProfile.family == engine::RuntimeFamily::RenPy) {
                emit universalBridgeConnectedChanged(true);
                emit universalTranslationStateChanged(bridge->isTranslationEnabled(), true);
            }
        });
    } else if (key == QLatin1String("rgss")) {
        connect(bridge, &agt::spi::IGameBridge::hooksReadyChanged, this, [this, gen](qint64 pid, bool ready) {
            if (m_isClosing || gen != m_bridgeGen) return;
            if (pid != m_activeNonUnityPid || m_activeProfile.kind != engine::EngineKind::RpgMakerRuby) return;
            if (ready) {
                emit logMessage(t("✅ RGSS 实时翻译钩子已就绪（主线程安全点挂载完成，稳态 0ns 额外开销）",
                                  "✅ RGSS live translation hook ready (main-thread one-shot bootstrap complete, 0ns steady-state overhead)"));
            }
            emit nativeLiveHookKindChanged(ready ? QStringLiteral("rgss") : QString());
            emit universalBridgeConnectedChanged(ready);
        });
    } else if (key == QLatin1String("native-text")) {
        connect(bridge, &agt::spi::IGameBridge::hooksReadyChanged, this, [this, gen](qint64 pid, bool ready) {
            if (m_isClosing || gen != m_bridgeGen) return;
            if (pid != m_activeNonUnityPid
                || m_activeProfile.family != engine::RuntimeFamily::NativeMemory
                || m_activeProfile.kind == engine::EngineKind::RpgMakerRuby) {
                return;
            }
            if (ready) {
                emit logMessage(t("✅ 原位文本翻译钩子已就绪（GDI / DirectWrite 原位替换，零外挂浮窗）",
                                  "✅ In-place text translation hook ready (GDI / DirectWrite in-place substitution, zero floating window)"));
            }
            emit nativeLiveHookKindChanged(ready ? QStringLiteral("native-text") : QString());
            emit universalBridgeConnectedChanged(ready);
        });
    }
}

bool SessionOrchestrator::attachExistingBridgeForSession(const QString &bridgeKey,
                                                         const agt::spi::BridgeAttachParams &params,
                                                         QString *errorOut)
{
    cleanupActiveNonUnitySession();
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
    if (bridgeKey == QLatin1String("ue4ss")) {
        m_nativeTranslationDesired = params.translationEnabled;
    }
    m_activeBridge = std::move(bridge);
    if (bridgeKey == QLatin1String("web-cdp") || bridgeKey == QLatin1String("renpy")) {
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
    const auto *desc = agt::detect::findEngineDescriptor(profile.kind);
    const QString bridgeKey = (desc && desc->bridgeKey) ? QString::fromLatin1(desc->bridgeKey) : QString();

    if (profile.family == engine::RuntimeFamily::WebCdp || profile.family == engine::RuntimeFamily::RenPy) {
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

        const agt::spi::BridgeLaunchResult res = bridge->launchAndAttach(lp);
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

    // Unreal pre-launch cooperative UE4SS Lua mounting (strictly non-destructive)
    if (profile.kind == engine::EngineKind::Unreal && !profile.hasAntiCheat) {
        auto ueBridge = agt::spi::BridgeRegistry::instance().create(QStringLiteral("ue4ss"), this);
        if (ueBridge) {
            agt::spi::BridgeAttachParams ap;
            ap.profile = profile;
            ap.config = uiCfg;
            ap.session.sessionId = sessionId;
            ap.translationToken = translationToken;
            ap.serverPort = static_cast<quint16>(uiCfg.port);
            ap.translationEnabled = effectiveTranslation;
            ap.hasAntiCheat = profile.hasAntiCheat;
            QString ueErr;
            if (ueBridge->attachSync(ap, &ueErr)) {
                m_activeBridge = std::move(ueBridge);
                m_activeSessionId = sessionId;
                m_activeTranslationToken = translationToken;
                emit logMessage(t("✅ 已非侵入挂载 UE4SS 协作翻译 Mod（保留原有 UE4SS 与去码 Mod）",
                                  "✅ Cooperatively mounted UE4SS translation mod (existing UE4SS & user mods preserved)"));
            } else if (!ueErr.isEmpty() && !ueErr.contains(QLatin1String("No existing UE4SS installation"), Qt::CaseInsensitive)) {
                emit logMessage(t("⚠ UE4SS 协作翻译挂载失败（将回退原位文本钩子）：%1",
                                  "⚠ UE4SS cooperative mount failed (falling back to in-place text hook): %1")
                                    .arg(ueErr.toHtmlEscaped()));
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
    if (pid > 0 && profile.family == engine::RuntimeFamily::NativeMemory) {
        m_activeProfile = profile;
        m_activeNonUnityPid = pid;
        m_activeSessionId = sessionId;
        m_activeTranslationToken = translationToken;
        if (m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("ue4ss")) {
            m_activeBridge->redirectPid(pid);
        }
    }

    if (profile.kind == engine::EngineKind::RpgMakerRuby && pid > 0) {
        if (!profile.hasAntiCheat && effectiveTranslation) {
            auto rgss = agt::spi::BridgeRegistry::instance().create(QStringLiteral("rgss"), this);
            if (rgss) {
                wireActiveBridgeSignals(rgss.get());
                agt::spi::BridgeAttachParams ap;
                ap.session.pid = pid;
                ap.session.sessionId = sessionId;
                ap.profile = profile;
                ap.config = uiCfg;
                ap.serverPort = static_cast<quint16>(uiCfg.port);
                ap.translationToken = translationToken;
                ap.translationEnabled = true;
                ap.hasAntiCheat = profile.hasAntiCheat;
                m_activeBridge = std::move(rgss);
                QPointer<SessionOrchestrator> self(this);
                m_activeBridge->attachExisting(ap, [self](bool ok, const QString &rgssErr) {
                    if (!self || self->m_isClosing) return;
                    if (!ok) {
                        emit self->logMessage(self->t("⚠ RGSS 实时翻译钩子挂载失败：%1",
                                                      "⚠ RGSS live translation hook attach failed: %1")
                                                  .arg(rgssErr.toHtmlEscaped()));
                    }
                    emit self->activeBridgeAttachFinished();
                });
            }
        }
    } else if (profile.family == engine::RuntimeFamily::NativeMemory && pid > 0) {
        m_nativeTranslationDesired = !profile.hasAntiCheat && effectiveTranslation;
        if (profile.kind == engine::EngineKind::Unreal) {
            const bool isShippingExe = isUnrealShippingExePath(profile.targetPath);
            if (!isShippingExe) {
                startUnrealShippingPidPolling(profile, pid, sessionId, translationToken,
                                              !isUe4ssMounted() && m_nativeTranslationDesired);
            } else if (!isUe4ssMounted() && m_nativeTranslationDesired) {
                attachNativeTextAndSync(pid, sessionId, translationToken, true, profile.hasAntiCheat);
            }
        } else if (m_nativeTranslationDesired) {
            attachNativeTextAndSync(pid, sessionId, translationToken, true, profile.hasAntiCheat);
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

    const AppConfig cfg = currentConfig();
    const bool needsLocalWait =
        cfg.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) == 0
        && m_localModel && !m_localModel->isRunning();
    if (needsLocalWait) {
        emit universalTranslationStateChanged(true, false);
    }

    const auto expectedFamily = m_activeProfile.family;
    const QString expectedGameDir = m_activeProfile.gameDir;
    const QString expectedSid = currentSessionId();
    ensureLocalModelReadyForTranslation(
        [self = QPointer<SessionOrchestrator>(this), expectedFamily, expectedGameDir, expectedSid]() {
            if (!self || self->m_isClosing) return;
            if (self->m_activeProfile.family != expectedFamily
                || self->m_activeProfile.gameDir != expectedGameDir
                || (!expectedSid.isEmpty() && self->currentSessionId() != expectedSid)) {
                return;
            }
            self->applyUniversalTranslationImpl(true);
        },
        [self = QPointer<SessionOrchestrator>(this), expectedFamily, expectedGameDir, expectedSid](const QString &reason) {
            if (!self || self->m_isClosing) return;
            if (self->m_activeProfile.family != expectedFamily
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
    const auto family = m_activeProfile.family;
    const QString sid = currentSessionId();

    if (family == engine::RuntimeFamily::WebCdp) {
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (enabled && !m_sessions->hasEnabledOwner()) return;
        }
        const bool conn = isBridgeConnected(QStringLiteral("web-cdp"));
        if (conn) {
            m_activeBridge->setTranslationEnabled(enabled);
        }
        emit universalTranslationStateChanged(enabled, enabled && conn);
        if (!enabled && m_sessions && !sid.isEmpty()) {
            m_sessions->translationOffConfirmed(sid);
        }
        return;
    }

    if (family == engine::RuntimeFamily::RenPy) {
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (enabled && !m_sessions->hasEnabledOwner()) return;
        }
        const bool conn = isBridgeConnected(QStringLiteral("renpy"));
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

    if (m_activeProfile.kind == engine::EngineKind::RpgMakerRuby) {
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (enabled && !m_sessions->hasEnabledOwner()) return;
        }
        if (enabled) {
            const qint64 pid = currentEffectivePid();
            const bool alreadyAttached = m_activeBridge
                && m_activeBridge->bridgeKey() == QLatin1String("rgss")
                && m_activeBridge->isAttached(pid);
            if (pid > 0 && !alreadyAttached) {
                auto rgss = agt::spi::BridgeRegistry::instance().create(QStringLiteral("rgss"), this);
                if (rgss) {
                    ++m_bridgeGen;
                    wireActiveBridgeSignals(rgss.get());
                    m_activeBridge = std::move(rgss);
                    const AppConfig uiCfg = currentConfig();
                    agt::spi::BridgeAttachParams ap;
                    ap.session.pid = pid;
                    ap.session.sessionId = sid;
                    ap.profile = m_activeProfile;
                    ap.config = uiCfg;
                    ap.serverPort = static_cast<quint16>(uiCfg.port);
                    ap.translationToken = currentTranslationToken();
                    ap.translationEnabled = true;
                    ap.hasAntiCheat = m_activeProfile.hasAntiCheat;
                    QPointer<SessionOrchestrator> self(this);
                    m_activeBridge->attachExisting(ap, [self, sid](bool ok, const QString &err) {
                        if (!self || self->m_isClosing) return;
                        if (!ok) {
                            emit self->logMessage(self->t("⚠ RGSS 实时翻译钩子挂载失败：%1",
                                                          "⚠ RGSS live translation hook attach failed: %1")
                                                      .arg(err.toHtmlEscaped()));
                            emit self->toastRequested(err, true);
                            emit self->universalTranslationStateChanged(false, false);
                            if (self->m_sessions && !sid.isEmpty()) {
                                self->m_sessions->translationPreferenceChanged(false, sid);
                                self->m_sessions->translationOffConfirmed(sid);
                            }
                            emit self->activeBridgeAttachFinished();
                            return;
                        }
                        emit self->universalTranslationStateChanged(true, self->isRgssHooksReady());
                        emit self->activeBridgeAttachFinished();
                    });
                }
            } else if (m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("rgss")) {
                m_activeBridge->setTranslationEnabled(true);
                emit universalTranslationStateChanged(true, m_activeBridge->isHooksReady());
            }
        } else {
            if (m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("rgss")) {
                m_activeBridge->setTranslationEnabled(false);
            }
            if (m_sessions && !sid.isEmpty()) {
                m_sessions->translationOffConfirmed(sid);
            }
        }
        return;
    }

    if (family == engine::RuntimeFamily::NativeMemory) {
        if (m_activeProfile.kind == engine::EngineKind::Unreal && isUe4ssMounted()) {
            const bool prevEnabled = m_activeBridge->isTranslationEnabled();
            QString err;
            if (!m_activeBridge->setTranslationEnabled(enabled, &err)) {
                emit logMessage(t("⚠ UE4SS 实时翻译开关切换失败：%1",
                                  "⚠ UE4SS live translation toggle failed: %1")
                                    .arg(err.toHtmlEscaped()));
                emit toastRequested(err, true);
                m_nativeTranslationDesired = prevEnabled;
                emit nativeLiveHookKindChanged(QStringLiteral("ue4ss"));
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
                    return; // translationStartFailed fired synchronously and reverted UE4SS
                }
            }
            emit nativeLiveHookKindChanged(QStringLiteral("ue4ss"));
            emit universalBridgeConnectedChanged(true);
            emit universalTranslationStateChanged(enabled, true);
            return;
        }

        m_nativeTranslationDesired = enabled;
        if (m_sessions && !sid.isEmpty()) {
            m_sessions->translationPreferenceChanged(enabled, sid);
            if (enabled && !m_sessions->hasEnabledOwner()) return;
        }
        if (enabled) {
            const qint64 pid = resolveEffectiveNativePid();
            const bool alreadyAttached = m_activeBridge
                && m_activeBridge->bridgeKey() == QLatin1String("native-text")
                && pid > 0
                && m_activeBridge->isAttached(pid);
            if (alreadyAttached) {
                m_activeBridge->setTranslationEnabled(true);
                const bool ready = m_activeBridge->isHooksReady();
                emit nativeLiveHookKindChanged(ready ? QStringLiteral("native-text") : QString());
                emit universalBridgeConnectedChanged(ready);
                emit universalTranslationStateChanged(true, ready);
            } else {
                attachNativeTextAndSync(pid, sid, currentTranslationToken(), true, m_activeProfile.hasAntiCheat, true);
            }
        } else {
            if (m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("native-text")) {
                m_activeBridge->setTranslationEnabled(false);
            }
            if (m_sessions && !sid.isEmpty()) {
                m_sessions->translationOffConfirmed(sid);
            }
            emit universalTranslationStateChanged(false, false);
        }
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

void SessionOrchestrator::rollbackFailedNativeTranslation(const QString &sid,
                                                          const QString &reason,
                                                          bool showUiToast)
{
    m_nativeTranslationDesired = false;
    if (!reason.isEmpty()) {
        emit logMessage(t("⚠ 原位文本钩子挂载失败：%1",
                          "⚠ In-place text hook attach failed: %1").arg(reason.toHtmlEscaped()));
        if (showUiToast) emit toastRequested(reason, true);
    }
    emit nativeLiveHookKindChanged(QString());
    emit universalBridgeConnectedChanged(false);
    emit universalTranslationStateChanged(false, false);
    if (m_sessions && !sid.isEmpty()) {
        m_sessions->translationPreferenceChanged(false, sid);
        m_sessions->translationOffConfirmed(sid);
    }
}

void SessionOrchestrator::attachNativeTextAndSync(qint64 pid,
                                                  const QString &sid,
                                                  const QString &translationToken,
                                                  bool initiallyEnabled,
                                                  bool hasAntiCheat,
                                                  bool showUiToast,
                                                  std::function<void(bool ok)> onDone)
{
    if (pid <= 0) {
        rollbackFailedNativeTranslation(
            sid,
            t("原生游戏进程未就绪，无法挂载原位文本钩子",
              "Native game process is not running; cannot attach in-place text hook"),
            showUiToast);
        if (onDone) onDone(false);
        return;
    }
    if (!m_activeBridge || m_activeBridge->bridgeKey() != QLatin1String("native-text")) {
        auto nt = agt::spi::BridgeRegistry::instance().create(QStringLiteral("native-text"), this);
        if (!nt) {
            rollbackFailedNativeTranslation(sid, QStringLiteral("native-text bridge unavailable"), showUiToast);
            if (onDone) onDone(false);
            return;
        }
        ++m_bridgeGen;
        wireActiveBridgeSignals(nt.get());
        m_activeBridge = std::move(nt);
    }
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
    m_activeBridge->attachExisting(
        ap,
        [self, sid, initiallyEnabled, showUiToast, onDone = std::move(onDone)](bool ok, const QString &ntErr) {
            if (!self || self->m_isClosing) return;
            if (!ok) {
                self->rollbackFailedNativeTranslation(sid, ntErr, showUiToast);
                if (onDone) onDone(false);
                emit self->activeBridgeAttachFinished();
                return;
            }
            if (!sid.isEmpty()) self->m_activeSessionId = sid;
            const bool ready = self->isNativeTextHooksReady();
            emit self->nativeLiveHookKindChanged(ready ? QStringLiteral("native-text") : QString());
            emit self->universalBridgeConnectedChanged(ready);
            emit self->universalTranslationStateChanged(initiallyEnabled, ready);
            if (onDone) onDone(true);
            emit self->activeBridgeAttachFinished();
        });
}

qint64 SessionOrchestrator::resolveEffectiveNativePid()
{
    qint64 pid = currentEffectivePid();
    if (pid > 0 && m_activeProfile.kind == engine::EngineKind::Unreal && m_pidResolver) {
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
    emit logMessage(t("🎯 已自动锁定 Unreal 真实游戏主进程（pid %1 → %2）",
                      "🎯 Redirected Unreal root bootstrapper to Shipping process (pid %1 -> %2)")
                        .arg(oldPid)
                        .arg(resolvedPid));

    if (m_fallbackSpeedBridge && oldPid > 0 && m_fallbackSpeedBridge->isSpeedInjected(oldPid)) {
        m_fallbackSpeedBridge->redirectPid(resolvedPid);
    }

    if (isUe4ssMounted()) {
        m_activeBridge->redirectPid(resolvedPid);
        return;
    }

    const bool hasNt = m_activeBridge && m_activeBridge->bridgeKey() == QLatin1String("native-text");
    const bool wasAttachedOld = hasNt && oldPid > 0 && m_activeBridge->isAttached(oldPid);
    const bool wasEnabledOld = wasAttachedOld && m_activeBridge->isTranslationEnabled();
    if (wasAttachedOld) {
        m_activeBridge->detachAsync(oldPid);
    }
    if (!profile.hasAntiCheat && (wasAttachedOld || m_nativeTranslationDesired)
        && !(hasNt && m_activeBridge->isAttached(resolvedPid))) {
        attachNativeTextAndSync(resolvedPid,
                                currentSessionId(),
                                currentTranslationToken(),
                                wasEnabledOld || m_nativeTranslationDesired,
                                profile.hasAntiCheat);
    }
}

void SessionOrchestrator::startUnrealShippingPidPolling(const engine::EngineProfile &profile,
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
                if (m_isClosing || gen != m_unrealPidPollGen || m_activeProfile.kind != engine::EngineKind::Unreal) {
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
                    const bool attachedRoot = m_activeBridge
                        && m_activeBridge->bridgeKey() == QLatin1String("native-text")
                        && m_activeBridge->isAttached(rootPid);
                    if (attachNativeTextIfNoUe4ss && m_nativeTranslationDesired && !isUe4ssMounted()
                        && !profile.hasAntiCheat && !attachedRoot) {
                        attachNativeTextAndSync(rootPid, sessionId, translationToken, true, profile.hasAntiCheat);
                    }
                }
            });
    timer->start();
}

} // namespace agt::session
