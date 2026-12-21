// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "WebCdpGameBridge.h"
#include "WebCdpRpcAdapter.h"

#include "detect/EngineDescriptor.h"
#include "foundation/AppPaths.h"
#include "foundation/ProcessSupervisor.h"

#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QMetaObject>
#include <QPointer>
#include <QProcessEnvironment>
#include <QUrl>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>

#include <cmath>
#include <memory>
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace agt::bridges::detail {

WebCdpGameBridge::WebCdpGameBridge(QObject *parent)
    : IGameBridge(parent)
    , m_web(this)
{
    m_capabilities.runtime = QStringLiteral("web-cdp");

    connect(&m_web, &WebCdpBridge::logMessage, this, &IGameBridge::bridgeLog);
    connect(&m_web, &WebCdpBridge::connected, this, [this](const QJsonObject &rawCaps) {
        m_session.port = m_web.activePort();
        if (m_web.pid() > 0) m_session.pid = m_web.pid();
        m_session.runtime = QStringLiteral("web-cdp");
        if (m_session.sessionId.isEmpty()) {
            m_session.sessionId = QStringLiteral("webcdp:%1:%2").arg(m_session.port).arg(m_session.pid);
        }
        updateCapabilitiesFromRaw(rawCaps);
        setState(agt::spi::BridgeState::Connected);
        emit sessionChanged();
    });
    connect(&m_web, &WebCdpBridge::disconnected, this, [this]() {
        m_cancelledRequests.clear();
        if (m_state != agt::spi::BridgeState::Detaching) {
            setState(agt::spi::BridgeState::Disconnected);
        }
        emit sessionChanged();
    });
}

WebCdpGameBridge::~WebCdpGameBridge()
{
    ++m_generation;
    m_cancelledRequests.clear();
    m_web.detach();
    cleanupMountArtifacts();
}

void WebCdpGameBridge::setState(agt::spi::BridgeState next)
{
    if (m_state == next) return;
    const bool wasConn = (m_state == agt::spi::BridgeState::Connected);
    m_state = next;
    emit stateChanged(next);
    const bool nowConn = (m_state == agt::spi::BridgeState::Connected);
    if (wasConn != nowConn) {
        emit connectedChanged(nowConn);
    }
}

void WebCdpGameBridge::updateCapabilitiesFromRaw(const QJsonObject &raw)
{
    m_capabilities.raw = raw;
    m_capabilities.runtime = QStringLiteral("web-cdp");
    m_capabilities.translationLive = true;
    m_capabilities.speedhack = true;
    m_capabilities.demosaic = true;
    m_capabilities.scriptObjects = true;
    m_capabilities.memoryInspect = true;
    m_translationEnabled = raw.value(QStringLiteral("translationEnabled")).toBool(m_translationEnabled);
    emit capabilitiesChanged(m_capabilities);
}

void WebCdpGameBridge::cleanupMountArtifacts()
{
    if (m_nwjsMount.isMounted()) {
        NwjsMountSession session = std::move(m_nwjsMount);
        m_nwjsMount = NwjsMountSession{};
        QString err;
        if (!NwjsPluginBridge::unmountSession(session, &err) && !err.isEmpty()) {
            emit bridgeLog(QStringLiteral("⚠ ") + err);
        }
    }
    if (!m_patchedGameDir.isEmpty() && !m_patchedBackup.isEmpty()) {
        QString err;
        if (!WebCdpBridge::restorePackageJson(m_patchedGameDir, m_patchedBackup, &err) && !err.isEmpty()) {
            emit bridgeLog(QStringLiteral("⚠ ") + err);
        }
        m_patchedGameDir.clear();
        m_patchedBackup.clear();
    }
}

QString WebCdpGameBridge::transportTag() const
{
    return m_web.transportMode() == WebCdpBridge::TransportMode::NwjsPluginHttp
        ? QString::fromLatin1(agt::spi::kTransportNwjsPlugin)
        : QString::fromLatin1(agt::spi::kTransportWebCdp);
}

agt::spi::BridgeLaunchResult WebCdpGameBridge::launchAndAttach(const agt::spi::BridgeLaunchParams &params)
{
    detach(0);
    const quint64 gen = ++m_generation;
    const engine::EngineProfile &profile = params.profile;
    const AppConfig &uiCfg = params.config;
    const bool effectiveTranslation = params.translationEnabled && uiCfg.translation_enabled;
    m_translationEnabled = effectiveTranslation;
    const NwjsFlavor nwFlavor = NwjsPluginBridge::detectFlavor(profile);

    const QString sessionId = !params.sessionId.isEmpty()
                                  ? params.sessionId
                                  : QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString token = !params.sessionToken.isEmpty()
                              ? params.sessionToken
                              : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                 + QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QString translationToken = !params.translationToken.isEmpty()
                                         ? params.translationToken
                                         : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                            + QUuid::createUuid().toString(QUuid::WithoutBraces));
    const quint16 serverPort = params.serverPort > 0 ? params.serverPort : uiCfg.port;

    // NW.js Normal: zero-CDP plugin loopback HTTP bridge
    if (nwFlavor == NwjsFlavor::Normal) {
        const QString runtimeDir = agt::paths::runtimeDir();
        QDir().mkpath(runtimeDir);
        const QString handshakePath = runtimeDir + QStringLiteral("/nwjs_%1.json").arg(sessionId);
        QFile::remove(handshakePath);

        NwjsMountSession mountSession;
        mountSession.handshakePath = handshakePath;
        mountSession.sessionId = sessionId;
        mountSession.token = token;
        QString mountErr;
        if (!NwjsPluginBridge::mountSession(profile, mountSession, &mountErr)) {
            return {false, 0,
                    QStringLiteral("挂载 NW.js 免 CDP 插件桥接失败：%1").arg(mountErr),
                    QStringLiteral("Failed to mount NW.js zero-CDP plugin bridge: %1").arg(mountErr)};
        }
        m_nwjsMount = mountSession;

        m_web.setRuntimeConfig(effectiveTranslation, params.demosaicEnabled, uiCfg.hijack_to_lang);
        m_web.setTranslationEndpoint(QStringLiteral("http://127.0.0.1:%1").arg(serverPort),
                                     sessionId, translationToken);

        QStringList args;
        if (params.muteAudio) args << QStringLiteral("--mute-audio");
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        agt::proc::applyProxyEnvironment(env, uiCfg);
        env.insert(QStringLiteral("ANONGAMETOOLS_SESSION_ID"), sessionId);
        env.insert(QStringLiteral("ANONGAMETOOLS_TOKEN"), token);
        env.insert(QStringLiteral("ANONGAMETOOLS_HANDSHAKE"), QDir::toNativeSeparators(handshakePath));
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_URL"),
                   QStringLiteral("http://127.0.0.1:%1/batch").arg(serverPort));
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_SESSION"), sessionId);
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_TOKEN"), translationToken);
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_ENABLED"), effectiveTranslation ? QStringLiteral("1") : QStringLiteral("0"));
        env.insert(QStringLiteral("ANONGAMETOOLS_TARGET_LANG"), uiCfg.hijack_to_lang);
        env.insert(QStringLiteral("ANONGAMETOOLS_DEMOSAIC_ENABLED"), params.demosaicEnabled ? QStringLiteral("1") : QStringLiteral("0"));
        env.insert(QStringLiteral("ANONGAMETOOLS_ENGINE_HINT"), profile.kindId);
        if (params.muteAudio) env.insert(QStringLiteral("ANONGAMETOOLS_MUTE_AUDIO"), QStringLiteral("1"));

        agt::proc::LaunchSpec spec;
        spec.program = profile.targetPath;
        spec.args = args;
        spec.workingDir = profile.gameDir;
        spec.env = env;
        spec.hiddenWindow = false;
        spec.nullStdIo = true;

        qint64 pid = 0;
        if (!agt::proc::ManagedProcess::startDetached(spec, &pid)) {
            detach(0);
            return {false, 0,
                    QStringLiteral("NW.js 游戏启动失败（无法执行 %1）").arg(profile.targetPath),
                    QStringLiteral("NW.js game failed to start (could not run %1)").arg(profile.targetPath)};
        }

        m_session = {sessionId, pid, QStringLiteral("web-cdp"), 0, token};
        setState(agt::spi::BridgeState::Attaching);
        QPointer<WebCdpGameBridge> self(this);
        m_web.attachNwjsPluginAsync(
            handshakePath, sessionId, token, pid, profile.kindId, 15000,
            [self, gen, pid](bool ok, const QString &err) {
                if (!self || gen != self->m_generation || ok) return;
                self->setState(agt::spi::BridgeState::Degraded);
                emit self->bridgeLog(QStringLiteral("⚠ NW.js plugin bridge attach failed: %1").arg(err));
                emit self->degraded(pid, err);
            });
        return {true, pid, {}, {}};
    }

    if (nwFlavor == NwjsFlavor::SdkCandidate) {
        NwjsPluginBridge::probeBinaryAsync(profile);
    }

    const quint16 cdpPort = WebCdpBridge::allocateFreeLoopbackPort();
    if (cdpPort == 0) {
        return {false, 0,
                QStringLiteral("无法分配本地调试端口用于 Web CDP 桥接"),
                QStringLiteral("Could not allocate a free loopback port for Web CDP bridge")};
    }

    m_web.setRuntimeConfig(effectiveTranslation, params.demosaicEnabled, uiCfg.hijack_to_lang);
    m_web.setTranslationEndpoint(QStringLiteral("http://127.0.0.1:%1").arg(serverPort),
                                 sessionId, translationToken);

    QString program;
    QStringList args;
    const auto *desc = agt::detect::findEngineDescriptor(profile.kind);
    if (desc && desc->usesExternalBrowser) {
        program = WebCdpBridge::findInstalledBrowser();
        if (program.isEmpty()) {
            return {false, 0,
                    QStringLiteral("未找到已安装的 Edge 或 Chrome 浏览器，无法以 CDP 模式启动 HTML 游戏"),
                    QStringLiteral("Could not find installed Edge or Chrome browser to launch HTML game with CDP")};
        }
        const QString profileDir = WebCdpBridge::browserProfileDirForGame(profile.targetPath);
        QDir().mkpath(profileDir);
        args << QStringLiteral("--app=%1").arg(QUrl::fromLocalFile(profile.targetPath).toString())
             << QStringLiteral("--remote-debugging-port=%1").arg(cdpPort)
             << QStringLiteral("--user-data-dir=%1").arg(profileDir)
             << QStringLiteral("--disk-cache-size=134217728")
             << QStringLiteral("--no-first-run")
             << QStringLiteral("--no-default-browser-check");
        if (params.muteAudio) args << QStringLiteral("--mute-audio");
    } else {
        program = profile.targetPath;
        args << QStringLiteral("--remote-debugging-port=%1").arg(cdpPort);
        if (params.muteAudio) args << QStringLiteral("--mute-audio");
    }

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    agt::proc::applyProxyEnvironment(env, uiCfg);
    agt::proc::LaunchSpec spec;
    spec.program = program;
    spec.args = args;
    spec.workingDir = profile.gameDir;
    spec.env = env;
    spec.hiddenWindow = false;
    spec.nullStdIo = true;

    qint64 pid = 0;
    if (!agt::proc::ManagedProcess::startDetached(spec, &pid)) {
        return {false, 0,
                QStringLiteral("Web 游戏启动失败（无法执行 %1）").arg(program),
                QStringLiteral("Web game failed to start (could not run %1)").arg(program)};
    }

    m_session = {sessionId, pid, QStringLiteral("web-cdp"), cdpPort, token};
    setState(agt::spi::BridgeState::Attaching);

    const bool isNwjsCandidate = (nwFlavor == NwjsFlavor::SdkCandidate || nwFlavor == NwjsFlavor::SdkConfirmed)
                                 && QFile::exists(QDir(profile.gameDir).filePath(QStringLiteral("package.json")));
    const int initialTimeoutMs = (nwFlavor == NwjsFlavor::SdkCandidate) ? 4000 : (isNwjsCandidate ? 3000 : 15000);
    const bool muteAudio = params.muteAudio;

    QPointer<WebCdpGameBridge> self(this);
    m_web.attachAsync(
        cdpPort, pid, profile.kindId, initialTimeoutMs,
        [self, gen, nwFlavor, isNwjsCandidate, profile, cdpPort, pid, muteAudio, uiCfg](bool ok, const QString &err) {
            if (!self || gen != self->m_generation) return;
            if (ok) {
                if (nwFlavor == NwjsFlavor::SdkCandidate) {
                    NwjsPluginBridge::recordProbeResult(profile, NwjsFlavor::SdkConfirmed);
                }
                return;
            }
            if (!isNwjsCandidate) {
                self->setState(agt::spi::BridgeState::Degraded);
                emit self->bridgeLog(QStringLiteral("⚠ Web CDP bridge attach failed: %1").arg(err));
                emit self->degraded(pid, err);
                return;
            }
            if (nwFlavor == NwjsFlavor::SdkCandidate && NwjsPluginBridge::detectFlavor(profile) == NwjsFlavor::Normal) {
                self->setState(agt::spi::BridgeState::Degraded);
                emit self->bridgeLog(QStringLiteral("ℹ Background probe confirmed NW.js Normal build; cached for zero-CDP plugin bridge on next launch"));
                emit self->degraded(pid, err);
                return;
            }

            QString backupPath;
            QString patchErr;
            if (!WebCdpBridge::patchPackageJsonChromiumArgs(profile.gameDir, cdpPort, &backupPath, &patchErr, muteAudio)) {
                self->setState(agt::spi::BridgeState::Degraded);
                emit self->bridgeLog(QStringLiteral("⚠ Legacy NW.js package.json fallback failed: %1").arg(patchErr));
                emit self->degraded(pid, patchErr);
                return;
            }
            self->m_patchedGameDir = profile.gameDir;
            self->m_patchedBackup = backupPath;

            auto spawnFallbackAndAttach = [self, gen, nwFlavor, profile, uiCfg, cdpPort, muteAudio, pid]() {
                if (!self || gen != self->m_generation) return;
                QStringList relaunchArgs;
                if (muteAudio) relaunchArgs << QStringLiteral("--mute-audio");
                QProcessEnvironment env2 = QProcessEnvironment::systemEnvironment();
                agt::proc::applyProxyEnvironment(env2, uiCfg);
                agt::proc::LaunchSpec relaunchSpec;
                relaunchSpec.program = profile.targetPath;
                relaunchSpec.args = relaunchArgs;
                relaunchSpec.workingDir = profile.gameDir;
                relaunchSpec.env = env2;
                relaunchSpec.hiddenWindow = false;
                relaunchSpec.nullStdIo = true;

                qint64 newPid = 0;
                if (!agt::proc::ManagedProcess::startDetached(relaunchSpec, &newPid)) {
                    self->detach(0);
                    return;
                }
                self->m_session.pid = newPid;
                emit self->pidRedirected(pid, newPid);
                self->m_web.attachAsync(
                    cdpPort, newPid, profile.kindId, (nwFlavor == NwjsFlavor::SdkCandidate) ? 4000 : 15000,
                    [self, gen, nwFlavor, profile, newPid](bool ok2, const QString &err2) {
                        if (!self || gen != self->m_generation) return;
                        if (ok2) {
                            if (nwFlavor == NwjsFlavor::SdkCandidate) {
                                NwjsPluginBridge::recordProbeResult(profile, NwjsFlavor::SdkConfirmed);
                            }
                            return;
                        }
                        if (nwFlavor == NwjsFlavor::SdkCandidate
                            && NwjsPluginBridge::detectFlavor(profile) != NwjsFlavor::SdkConfirmed) {
                            NwjsPluginBridge::recordProbeResult(profile, NwjsFlavor::Normal);
                        }
                        self->setState(agt::spi::BridgeState::Degraded);
                        emit self->bridgeLog(QStringLiteral("⚠ NW.js fallback Web CDP attach failed: %1").arg(err2));
                        emit self->degraded(newPid, err2);
                    });
            };

#ifdef Q_OS_WIN
            if (pid > 0) {
                HANDLE oldProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
                if (oldProc) {
                    TerminateProcess(oldProc, 0);
                    auto *waitWatcher = new QFutureWatcher<void>();
                    connect(waitWatcher, &QFutureWatcher<void>::finished, waitWatcher,
                            [waitWatcher, spawnFallbackAndAttach]() {
                                waitWatcher->deleteLater();
                                spawnFallbackAndAttach();
                            });
                    waitWatcher->setFuture(QtConcurrent::run([oldProc]() {
                        WaitForSingleObject(oldProc, 2000);
                        CloseHandle(oldProc);
                    }));
                    return;
                }
            }
#endif
            spawnFallbackAndAttach();
        });

    return {true, pid, {}, {}};
}

void WebCdpGameBridge::attachExisting(const agt::spi::BridgeAttachParams &params,
                                      std::function<void(bool ok, const QString &error)> onDone)
{
    detach(0);
    const quint64 gen = ++m_generation;
    m_translationEnabled = params.translationEnabled;
    m_web.setRuntimeConfig(params.translationEnabled, params.demosaicEnabled, params.targetLang);
    if (params.serverPort > 0) {
        m_web.setTranslationEndpoint(QStringLiteral("http://127.0.0.1:%1").arg(params.serverPort),
                                     params.session.sessionId, params.translationToken);
    }
    const QString hint = !params.profile.kindId.isEmpty() ? params.profile.kindId : params.session.runtime;
    m_session = params.session;
    m_session.runtime = QStringLiteral("web-cdp");

    QPointer<WebCdpGameBridge> self(this);
    if (!params.handshakePath.isEmpty()) {
        setState(agt::spi::BridgeState::Attaching);
        m_web.attachNwjsPluginAsync(
            params.handshakePath, params.session.sessionId, params.session.token,
            params.session.pid, hint, params.timeoutMs,
            [self, gen, cb = std::move(onDone)](bool ok, const QString &err) {
                if (!self || gen != self->m_generation) return;
                if (!ok) self->setState(agt::spi::BridgeState::Disconnected);
                if (cb) cb(ok, err);
            });
        return;
    }

    if (params.session.port == 0) {
        setState(agt::spi::BridgeState::Disconnected);
        if (onDone) onDone(false, QStringLiteral("Invalid Web CDP port (0)"));
        return;
    }

    setState(agt::spi::BridgeState::Attaching);
    m_web.attachAsync(
        params.session.port, params.session.pid, hint, params.timeoutMs,
        [self, gen, cb = std::move(onDone)](bool ok, const QString &err) {
            if (!self || gen != self->m_generation) return;
            if (!ok) self->setState(agt::spi::BridgeState::Disconnected);
            if (cb) cb(ok, err);
        });
}

bool WebCdpGameBridge::attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut)
{
    detach(0);
    const quint64 gen = ++m_generation;
    m_translationEnabled = params.translationEnabled;
    m_web.setRuntimeConfig(params.translationEnabled, params.demosaicEnabled, params.targetLang);
    if (params.serverPort > 0) {
        m_web.setTranslationEndpoint(QStringLiteral("http://127.0.0.1:%1").arg(params.serverPort),
                                     params.session.sessionId, params.translationToken);
    }
    if (params.session.port == 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid Web CDP port (0)");
        return false;
    }
    const QString hint = !params.profile.kindId.isEmpty() ? params.profile.kindId : params.session.runtime;
    m_session = params.session;
    m_session.runtime = QStringLiteral("web-cdp");
    setState(agt::spi::BridgeState::Attaching);
    QPointer<WebCdpGameBridge> self(this);
    const bool ok = m_web.attach(params.session.port, params.session.pid, hint, params.timeoutMs);
    if (!self || gen != self->m_generation) {
        if (errorOut) *errorOut = QStringLiteral("Web CDP attach superseded or destroyed");
        return false;
    }
    if (!ok) {
        m_session = {};
        setState(agt::spi::BridgeState::Disconnected);
        emit sessionChanged();
        if (errorOut) *errorOut = QStringLiteral("Web CDP attach failed");
        return false;
    }
    return true;
}

void WebCdpGameBridge::detach(qint64)
{
    const bool hadWork = (m_state != agt::spi::BridgeState::Disconnected)
                         || m_web.isConnected() || m_nwjsMount.isMounted() || !m_patchedGameDir.isEmpty();
    if (!hadWork) return;
    const quint64 gen = ++m_generation;
    m_cancelledRequests.clear();
    setState(agt::spi::BridgeState::Detaching);
    QPointer<WebCdpGameBridge> self(this);
    if (m_web.isConnected()) {
        restoreSpeedSync(1500);
        if (!self || gen != self->m_generation) return;
    }
    m_web.detach();
    cleanupMountArtifacts();
    m_session = {};
    m_currentSpeed = 1.0;
    setState(agt::spi::BridgeState::Disconnected);
}

void WebCdpGameBridge::cancelSession()
{
    detach(0);
}

bool WebCdpGameBridge::setTranslationEnabled(bool enabled,
                                             QString *errorOut,
                                             std::function<void(bool ok, const QString &error)> onDone)
{
    m_translationEnabled = enabled;
    if (!m_web.isConnected()) {
        const QString err = QStringLiteral("Web CDP bridge is not connected");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    m_web.setTranslationEnabled(enabled);
    m_capabilities.raw.insert(QStringLiteral("translationEnabled"), enabled);
    emit capabilitiesChanged(m_capabilities);
    if (onDone) onDone(true, {});
    return true;
}

void WebCdpGameBridge::updateTranslationEndpoint(const QString &baseUrl,
                                                 const QString &sessionId,
                                                 const QString &token,
                                                 const QString &targetLang)
{
    if (!baseUrl.isEmpty()) {
        m_web.setTranslationEndpoint(baseUrl, sessionId, token);
    }
    if (!targetLang.isEmpty()) {
        m_web.setTargetLang(targetLang);
    }
}

bool WebCdpGameBridge::setDemosaicEnabled(bool enabled, QString *)
{
    m_web.setDemosaicEnabled(enabled);
    m_capabilities.raw.insert(QStringLiteral("demosaicEnabled"), enabled);
    emit capabilitiesChanged(m_capabilities);
    return true;
}

bool WebCdpGameBridge::setSpeedMultiplier(double multiplier,
                                          QString *errorOut,
                                          std::function<void(bool ok, const QString &error)> onDone)
{
    if (!m_web.isConnected()) {
        const QString err = QStringLiteral("Web CDP bridge is not connected");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    const double clamped = (std::isfinite(multiplier) && multiplier > 0.0) ? qBound(0.1, multiplier, 10.0) : 1.0;
    m_currentSpeed = clamped;
    invoke(QStringLiteral("speed.set"), QByteArrayLiteral("POST"),
           QJsonObject{{QStringLiteral("multiplier"), clamped}},
           [cb = std::move(onDone)](const agt::spi::BridgeRpcEnvelope &env) {
               if (cb) cb(env.ok, env.error);
           });
    return true;
}

bool WebCdpGameBridge::restoreSpeedSync(int timeoutMs)
{
    if (!m_web.isConnected()) return true;
    QPointer<WebCdpGameBridge> self(this);
    const QString sid = m_session.sessionId;
    const QJsonObject resp = m_web.requestSync(QStringLiteral("speed.set"),
                                               QJsonObject{{QStringLiteral("multiplier"), 1.0}},
                                               timeoutMs);
    if (self) {
        self->m_currentSpeed = 1.0;
    }
    return agt::spi::BridgeRpcEnvelope::fromJson(resp, sid).ok;
}

QString WebCdpGameBridge::invoke(const QString &route,
                                 const QByteArray &,
                                 const QJsonObject &args,
                                 std::function<void(const agt::spi::BridgeRpcEnvelope &)> onDone,
                                 int timeoutMs)
{
    const QString reqId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!m_web.isConnected()) {
        agt::spi::BridgeRpcEnvelope env;
        env.ok = false;
        env.state = QStringLiteral("not-executed");
        env.error = QStringLiteral("not-connected");
        env.requestId = reqId;
        if (onDone) onDone(env);
        return {};
    }

    const WebCdpTranslatedRequest translated = translateWebCdpRequest(route, args, m_capabilities.raw);
    if (!translated.valid) {
        agt::spi::BridgeRpcEnvelope env;
        env.ok = false;
        env.state = QStringLiteral("not-executed");
        env.error = translated.validationError;
        env.requestId = reqId;
        env.runtime = QStringLiteral("web-cdp");
        env.pid = m_session.pid;
        env.result = translated.validationExtra;
        env.result.insert(QStringLiteral("_toolError"), true);
        if (onDone) onDone(env);
        return reqId;
    }

    const quint64 gen = m_generation;
    QPointer<WebCdpGameBridge> self(this);
    auto returned = std::make_shared<bool>(false);
    const QJsonObject capturedArgs = args;
    auto deliver = std::make_shared<std::function<void(const QJsonObject &)>>(
        [self, gen, reqId, route, isCanonical = translated.isCanonical, capturedArgs,
         computedTarget = translated.computedWriteTarget, cb = std::move(onDone)](const QJsonObject &resp) {
            if (!self || gen != self->m_generation || self->m_cancelledRequests.remove(reqId)) return;
            auto env = agt::spi::BridgeRpcEnvelope::fromJson(resp, self->m_session.sessionId);
            env.requestId = reqId;
            if (env.runtime.isEmpty()) env.runtime = QStringLiteral("web-cdp");
            if (env.pid == 0) env.pid = self->m_session.pid;
            if (isCanonical) {
                translateWebCdpResponse(route, capturedArgs, computedTarget, env);
            }
            if (cb) cb(env);
            if (env.ok) emit self->rpcCompleted(reqId, route, env);
            else emit self->rpcFailed(reqId, route, env.error);
        });
    m_web.request(translated.wireAction, translated.wireArgs, [self, returned, deliver](const QJsonObject &resp) {
        if (*returned) {
            (*deliver)(resp);
        } else if (self) {
            QMetaObject::invokeMethod(self.data(), [deliver, resp]() { (*deliver)(resp); }, Qt::QueuedConnection);
        }
    }, timeoutMs);
    *returned = true;
    return reqId;
}

void WebCdpGameBridge::cancelRequest(const QString &requestId)
{
    if (!requestId.isEmpty()) {
        m_cancelledRequests.insert(requestId);
    }
}

} // namespace agt::bridges::detail
