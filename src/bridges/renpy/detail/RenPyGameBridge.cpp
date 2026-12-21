// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "RenPyGameBridge.h"
#include "RenPyRpcAdapter.h"

#include "foundation/AppPaths.h"
#include "foundation/BackupStore.h"
#include "foundation/ProcessSupervisor.h"

#include <QDir>
#include <QFile>
#include <QMetaObject>
#include <QPointer>
#include <QProcessEnvironment>
#include <QUuid>

#include <cmath>
#include <memory>

namespace agt::bridges::detail {

RenPyGameBridge::RenPyGameBridge(QObject *parent)
    : IGameBridge(parent)
    , m_renpy(this)
{
    m_capabilities.runtime = QStringLiteral("renpy");

    connect(&m_renpy, &RenPyBridge::logMessage, this, &IGameBridge::bridgeLog);
    connect(&m_renpy, &RenPyBridge::connected, this, [this](const QJsonObject &rawCaps) {
        m_session.port = m_renpy.port();
        if (m_renpy.pid() > 0) m_session.pid = m_renpy.pid();
        if (!m_renpy.sessionId().isEmpty()) m_session.sessionId = m_renpy.sessionId();
        m_session.runtime = QStringLiteral("renpy");
        updateCapabilitiesFromRaw(rawCaps);
        setState(agt::spi::BridgeState::Connected);
        emit sessionChanged();
        if (auto cb = std::exchange(m_pendingAttachDone, {})) {
            cb(true, {});
        }
    });
    connect(&m_renpy, &RenPyBridge::disconnected, this, [this]() {
        m_cancelledRequests.clear();
        if (auto cb = std::exchange(m_pendingAttachDone, {})) {
            cb(false, QStringLiteral("Ren'Py bridge disconnected before connecting"));
        }
        if (m_state != agt::spi::BridgeState::Detaching) {
            setState(agt::spi::BridgeState::Disconnected);
        }
        emit sessionChanged();
    });
}

RenPyGameBridge::~RenPyGameBridge()
{
    ++m_generation;
    m_pendingAttachDone = {};
    m_cancelledRequests.clear();
    m_renpy.disconnectBridge();
    cleanupDeployedArtifacts();
}

void RenPyGameBridge::setState(agt::spi::BridgeState next)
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

void RenPyGameBridge::updateCapabilitiesFromRaw(const QJsonObject &raw)
{
    m_capabilities.raw = raw;
    m_capabilities.runtime = QStringLiteral("renpy");
    m_capabilities.translationLive = true;
    m_capabilities.speedhack = true;
    m_capabilities.demosaic = true;
    m_capabilities.scriptObjects = true;
    m_capabilities.memoryInspect = true;
    m_translationEnabled = raw.value(QStringLiteral("translationEnabled")).toBool(m_translationEnabled);
    emit capabilitiesChanged(m_capabilities);
}

void RenPyGameBridge::cleanupDeployedArtifacts()
{
    if (!m_gameDir.isEmpty()) {
        const QString gd = m_gameDir;
        m_gameDir.clear();
        if (RenPyBridge::cleanupBridgeScript(gd)) {
            RenPyBridge::clearPendingCleanup(gd);
        }
        agt::backup::finishRestorePoint(gd, QStringLiteral("Ren'Py 桥接"), QStringLiteral("Ren'Py bridge"));
    }
    if (!m_handshakePath.isEmpty()) {
        QFile::remove(m_handshakePath);
        m_handshakePath.clear();
    }
}

agt::spi::BridgeLaunchResult RenPyGameBridge::launchAndAttach(const agt::spi::BridgeLaunchParams &params)
{
    detach(0);
    ++m_generation;

    const engine::EngineProfile &profile = params.profile;
    const AppConfig &uiCfg = params.config;
    const quint16 serverPort = params.serverPort > 0 ? params.serverPort : uiCfg.port;

    RenPyBridge::cleanupBridgeScript(profile.gameDir);
    const QString rpyPath = RenPyBridge::bridgeScriptPath(profile.gameDir);
    const QString rpycPath = RenPyBridge::compiledScriptPath(profile.gameDir);
    QString backupErr;
    if (!agt::backup::backupPaths(profile.gameDir, {rpyPath, rpycPath}, &backupErr)) {
        return {false, 0,
                QStringLiteral("登记 Ren'Py 桥接还原点失败：%1").arg(backupErr),
                QStringLiteral("Failed to register Ren'Py bridge restore point: %1").arg(backupErr)};
    }
    RenPyBridge::recordPendingCleanup(profile.gameDir);
    QString deployErr;
    if (!m_renpy.deployBridgeScript(profile.gameDir, &deployErr)) {
        RenPyBridge::cleanupBridgeScript(profile.gameDir);
        RenPyBridge::clearPendingCleanup(profile.gameDir);
        agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("Ren'Py 桥接"), QStringLiteral("Ren'Py bridge"));
        return {false, 0,
                QStringLiteral("部署 Ren'Py 桥接脚本失败：%1").arg(deployErr),
                QStringLiteral("Failed to deploy Ren'Py bridge script: %1").arg(deployErr)};
    }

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
    const QString runtimeDir = agt::paths::runtimeDir();
    QDir().mkpath(runtimeDir);
    const QString handshakePath = runtimeDir + QStringLiteral("/renpy_%1.json").arg(sessionId);
    QFile::remove(handshakePath);

    m_gameDir = profile.gameDir;
    m_handshakePath = handshakePath;
    const bool effectiveTranslation = params.translationEnabled && uiCfg.translation_enabled;
    m_translationEnabled = effectiveTranslation;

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
    env.insert(QStringLiteral("ANONGAMETOOLS_DEMOSAIC_ENABLED"), params.demosaicEnabled ? QStringLiteral("1") : QStringLiteral("0"));
    if (params.muteAudio) {
        env.insert(QStringLiteral("SDL_AUDIODRIVER"), QStringLiteral("dummy"));
    }

    agt::proc::LaunchSpec spec;
    spec.program = profile.targetPath;
    spec.workingDir = profile.gameDir;
    spec.env = env;
    spec.hiddenWindow = false;
    spec.nullStdIo = true;

    qint64 pid = 0;
    if (!agt::proc::ManagedProcess::startDetached(spec, &pid)) {
        detach(0);
        return {false, 0,
                QStringLiteral("Ren'Py 游戏启动失败（无法执行 %1）").arg(profile.targetPath),
                QStringLiteral("Ren'Py game failed to start (could not run %1)").arg(profile.targetPath)};
    }

    m_session = {sessionId, pid, QStringLiteral("renpy"), 0, token};
    setState(agt::spi::BridgeState::Attaching);
    m_renpy.startHandshakePolling(handshakePath, sessionId, token, 20000);
    return {true, pid, {}, {}};
}

void RenPyGameBridge::attachExisting(const agt::spi::BridgeAttachParams &params,
                                     std::function<void(bool ok, const QString &error)> onDone)
{
    detach(0);
    ++m_generation;
    if (params.handshakePath.isEmpty()) {
        if (onDone) onDone(false, QStringLiteral("Missing Ren'Py handshake path"));
        return;
    }
    m_session = params.session;
    m_session.runtime = QStringLiteral("renpy");
    m_pendingAttachDone = std::move(onDone);
    setState(agt::spi::BridgeState::Attaching);
    m_renpy.startHandshakePolling(params.handshakePath, params.session.sessionId,
                                  params.session.token, params.timeoutMs);
}

bool RenPyGameBridge::attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut)
{
    detach(0);
    const quint64 gen = ++m_generation;
    if (params.handshakePath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Missing Ren'Py handshake path");
        return false;
    }
    m_session = params.session;
    m_session.runtime = QStringLiteral("renpy");
    setState(agt::spi::BridgeState::Attaching);
    if (!m_renpy.connectFromHandshake(params.handshakePath, params.session.sessionId, params.session.token)) {
        m_session = {};
        setState(agt::spi::BridgeState::Disconnected);
        emit sessionChanged();
        if (errorOut) *errorOut = QStringLiteral("Failed to connect Ren'Py bridge from handshake");
        return false;
    }
    m_session.port = m_renpy.port();
    if (m_renpy.pid() > 0) m_session.pid = m_renpy.pid();
    if (!m_renpy.sessionId().isEmpty()) m_session.sessionId = m_renpy.sessionId();
    QPointer<RenPyGameBridge> self(this);
    const QJsonObject capsResp = m_renpy.requestSync(QStringLiteral("GET"), QStringLiteral("/capabilities"),
                                                     QJsonObject{}, params.timeoutMs);
    if (!self || gen != self->m_generation) {
        if (errorOut) *errorOut = QStringLiteral("Ren'Py bridge attach superseded or destroyed");
        return false;
    }
    if (!capsResp.value(QStringLiteral("ok")).toBool()) {
        const QString err = capsResp.value(QStringLiteral("error")).toString();
        m_renpy.disconnectBridge();
        m_session = {};
        setState(agt::spi::BridgeState::Disconnected);
        emit sessionChanged();
        if (errorOut) *errorOut = err.isEmpty() ? QStringLiteral("Ren'Py capabilities probe failed") : err;
        return false;
    }
    updateCapabilitiesFromRaw(capsResp.value(QStringLiteral("result")).toObject());
    setState(agt::spi::BridgeState::Connected);
    emit sessionChanged();
    return true;
}

void RenPyGameBridge::detach(qint64)
{
    const bool hadWork = (m_state != agt::spi::BridgeState::Disconnected)
                         || m_renpy.isConnected() || !m_gameDir.isEmpty() || !m_handshakePath.isEmpty();
    if (!hadWork) return;
    const quint64 gen = ++m_generation;
    m_pendingAttachDone = {};
    m_cancelledRequests.clear();
    setState(agt::spi::BridgeState::Detaching);
    QPointer<RenPyGameBridge> self(this);
    if (m_renpy.isConnected()) {
        restoreSpeedSync(1500);
        if (!self || gen != self->m_generation) return;
    }
    m_renpy.disconnectBridge();
    cleanupDeployedArtifacts();
    m_session = {};
    m_currentSpeed = 1.0;
    setState(agt::spi::BridgeState::Disconnected);
}

void RenPyGameBridge::cancelSession()
{
    detach(0);
}

bool RenPyGameBridge::setTranslationEnabled(bool enabled,
                                            QString *errorOut,
                                            std::function<void(bool ok, const QString &error)> onDone)
{
    if (!m_renpy.isConnected()) {
        const QString err = QStringLiteral("Ren'Py bridge is not connected");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    const bool prevEnabled = m_translationEnabled;
    m_translationEnabled = enabled;
    m_capabilities.raw.insert(QStringLiteral("translationEnabled"), enabled);
    emit capabilitiesChanged(m_capabilities);
    const quint64 gen = m_generation;
    QPointer<RenPyGameBridge> self(this);
    invoke(QStringLiteral("/config/update"), QByteArrayLiteral("POST"),
           QJsonObject{{QStringLiteral("translationEnabled"), enabled}},
           [self, gen, enabled, prevEnabled, cb = std::move(onDone)](const agt::spi::BridgeRpcEnvelope &env) {
               if (self && gen == self->m_generation) {
                   if (env.ok) {
                       const bool actual = env.result.contains(QStringLiteral("translationEnabled"))
                           ? env.result.value(QStringLiteral("translationEnabled")).toBool(enabled)
                           : enabled;
                       self->m_translationEnabled = actual;
                       self->m_capabilities.raw.insert(QStringLiteral("translationEnabled"), actual);
                       if (env.result.contains(QStringLiteral("demosaicEnabled"))) {
                           self->m_capabilities.raw.insert(QStringLiteral("demosaicEnabled"),
                                                           env.result.value(QStringLiteral("demosaicEnabled")).toBool());
                       }
                       emit self->capabilitiesChanged(self->m_capabilities);
                   } else {
                       self->m_translationEnabled = prevEnabled;
                       self->m_capabilities.raw.insert(QStringLiteral("translationEnabled"), prevEnabled);
                       emit self->capabilitiesChanged(self->m_capabilities);
                   }
               }
               if (cb) cb(env.ok, env.error);
           });
    return true;
}

bool RenPyGameBridge::setSpeedMultiplier(double multiplier,
                                         QString *errorOut,
                                         std::function<void(bool ok, const QString &error)> onDone)
{
    if (!m_renpy.isConnected()) {
        const QString err = QStringLiteral("Ren'Py bridge is not connected");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    const double clamped = (std::isfinite(multiplier) && multiplier > 0.0) ? qBound(0.1, multiplier, 10.0) : 1.0;
    m_currentSpeed = clamped;
    invoke(QStringLiteral("/speed/set"), QByteArrayLiteral("POST"),
           QJsonObject{{QStringLiteral("multiplier"), clamped}},
           [cb = std::move(onDone)](const agt::spi::BridgeRpcEnvelope &env) {
               if (cb) cb(env.ok, env.error);
           },
           5000);
    return true;
}

bool RenPyGameBridge::restoreSpeedSync(int timeoutMs)
{
    if (!m_renpy.isConnected()) return true;
    QPointer<RenPyGameBridge> self(this);
    const QString sid = m_session.sessionId;
    const QJsonObject resp = m_renpy.setSpeedSync(1.0, timeoutMs);
    if (self) {
        self->m_currentSpeed = 1.0;
    }
    return agt::spi::BridgeRpcEnvelope::fromJson(resp, sid).ok;
}

QString RenPyGameBridge::invoke(const QString &route,
                                const QByteArray &method,
                                const QJsonObject &args,
                                std::function<void(const agt::spi::BridgeRpcEnvelope &)> onDone,
                                int timeoutMs)
{
    const QString reqId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!m_renpy.isConnected()) {
        agt::spi::BridgeRpcEnvelope env;
        env.ok = false;
        env.state = QStringLiteral("not-executed");
        env.error = QStringLiteral("not-connected");
        env.requestId = reqId;
        if (onDone) onDone(env);
        return {};
    }

    const RenPyTranslatedRequest translated = translateRenPyRequest(route, method, args);
    if (!translated.valid) {
        agt::spi::BridgeRpcEnvelope env;
        env.ok = false;
        env.state = QStringLiteral("not-executed");
        env.error = translated.validationError;
        env.requestId = reqId;
        env.runtime = QStringLiteral("renpy");
        env.pid = m_session.pid;
        env.result = translated.validationExtra;
        env.result.insert(QStringLiteral("_toolError"), true);
        if (onDone) onDone(env);
        return reqId;
    }

    const quint64 gen = m_generation;
    QPointer<RenPyGameBridge> self(this);
    auto returned = std::make_shared<bool>(false);
    const QJsonObject capturedArgs = args;
    auto deliver = std::make_shared<std::function<void(const QJsonObject &)>>(
        [self, gen, reqId, route, isCanonical = translated.isCanonical, capturedArgs, cb = std::move(onDone)](const QJsonObject &resp) {
            if (!self || gen != self->m_generation || self->m_cancelledRequests.remove(reqId)) return;
            auto env = agt::spi::BridgeRpcEnvelope::fromJson(resp, self->m_session.sessionId);
            env.requestId = reqId;
            if (env.runtime.isEmpty()) env.runtime = QStringLiteral("renpy");
            if (env.pid == 0) env.pid = self->m_session.pid;
            if (isCanonical) {
                translateRenPyResponse(route, capturedArgs, env);
            }
            if (cb) cb(env);
            if (env.ok) emit self->rpcCompleted(reqId, route, env);
            else emit self->rpcFailed(reqId, route, env.error);
        });
    m_renpy.request(QString::fromLatin1(translated.wireMethod),
                    translated.wirePath, translated.wireBody,
                    [self, returned, deliver](const QJsonObject &resp) {
                        if (*returned) {
                            (*deliver)(resp);
                        } else if (self) {
                            QMetaObject::invokeMethod(self.data(), [deliver, resp]() { (*deliver)(resp); }, Qt::QueuedConnection);
                        }
                    },
                    timeoutMs);
    *returned = true;
    return reqId;
}

void RenPyGameBridge::cancelRequest(const QString &requestId)
{
    if (!requestId.isEmpty()) {
        m_cancelledRequests.insert(requestId);
    }
}

} // namespace agt::bridges::detail
