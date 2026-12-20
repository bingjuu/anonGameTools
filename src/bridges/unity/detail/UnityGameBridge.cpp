// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "UnityGameBridge.h"

#include <QEventLoop>
#include <QPointer>
#include <QScopeGuard>
#include <QSet>
#include <QTimer>

#include <cmath>

namespace agt::bridges::detail {

UnityGameBridge::UnityGameBridge(QObject *parent)
    : IGameBridge(parent)
    , m_client(this)
{
    m_capabilities.runtime = QStringLiteral("unity");

    connect(&m_client, &CheatBridgeClient::sessionChanged, this, [this]() {
        const bool conn = m_client.isConnected();
        if (!conn) {
            m_callbacks.clear();
            m_currentSpeed = 1.0;
            if (!m_suppressSessionDisconnect) {
                setState(agt::spi::BridgeState::Disconnected);
            }
        } else {
            setState(agt::spi::BridgeState::Connected);
        }
        emit sessionChanged();
    });

    connect(&m_client, &CheatBridgeClient::completed, this,
            [this](const QString &requestId, const QString &path, const QJsonObject &rawEnv) {
                const auto env = agt::spi::BridgeRpcEnvelope::fromJson(rawEnv, m_client.session().sessionId);
                if (path == QLatin1String("/capabilities") && env.ok) {
                    updateCapabilitiesFromRaw(env.result);
                } else if (path == QLatin1String("/time/scale") && env.ok && env.result.contains(QStringLiteral("multiplier"))) {
                    m_currentSpeed = env.result.value(QStringLiteral("multiplier")).toDouble(1.0);
                    emit speedChanged(m_client.session().pid, m_currentSpeed, false);
                } else if ((path == QLatin1String("/translation/state") || path == QLatin1String("/translation/set")) && env.ok) {
                    const QString actual = env.result.value(QStringLiteral("actual")).toString();
                    if (actual == QLatin1String("on")) m_translationEnabled = true;
                    else if (actual == QLatin1String("off")) m_translationEnabled = false;
                }
                if (auto cb = m_callbacks.take(requestId)) {
                    cb(env);
                }
                emit rpcCompleted(requestId, path, env);
            });

    connect(&m_client, &CheatBridgeClient::failed, this,
            [this](const QString &requestId, const QString &path, const QString &error) {
                if (auto cb = m_callbacks.take(requestId)) {
                    agt::spi::BridgeRpcEnvelope env;
                    env.ok = false;
                    env.state = QStringLiteral("error");
                    env.sessionId = m_client.session().sessionId;
                    env.pid = m_client.session().pid;
                    env.runtime = m_client.session().runtime;
                    env.requestId = requestId;
                    env.error = error;
                    cb(env);
                }
                emit rpcFailed(requestId, path, error);
            });
}

UnityGameBridge::~UnityGameBridge()
{
    ++m_generation;
    m_callbacks.clear();
    m_client.cancelSession();
}

void UnityGameBridge::setState(agt::spi::BridgeState next)
{
    if (m_state == next) return;
    const bool wasConnected = (m_state == agt::spi::BridgeState::Connected);
    m_state = next;
    emit stateChanged(next);
    const bool nowConnected = (m_state == agt::spi::BridgeState::Connected);
    if (wasConnected != nowConnected) {
        emit connectedChanged(nowConnected);
    }
}

void UnityGameBridge::updateCapabilitiesFromRaw(const QJsonObject &raw)
{
    auto isAvail = [&raw](const char *key) {
        return raw.value(QLatin1String(key)).toObject().value(QStringLiteral("status")).toString()
               == QLatin1String("available");
    };
    m_capabilities.raw = raw;
    m_capabilities.runtime = raw.value(QStringLiteral("runtime")).toString(m_client.session().runtime);
    m_capabilities.translationLive = isAvail("translation.control");
    m_capabilities.speedhack = isAvail("timeScale");
    m_capabilities.demosaic = isAvail("mosaic.basic") || isAvail("demosaic.actions");
    m_capabilities.scriptObjects = isAvail("objects");
    m_capabilities.playData = isAvail("playData");
    m_capabilities.methodHooks = isAvail("methods.hook");
    m_capabilities.memoryInspect = isAvail("values.search");
    emit capabilitiesChanged(m_capabilities);
}

bool UnityGameBridge::attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut)
{
    ++m_generation;
    setState(agt::spi::BridgeState::Attaching);
    m_suppressSessionDisconnect = true;
    const auto restoreGuard = qScopeGuard([this]() { m_suppressSessionDisconnect = false; });
    if (!params.handshakePath.isEmpty()) {
        const bool ok = m_client.openHandshake(params.handshakePath, params.session.pid,
                                               params.session.runtime, params.session.token);
        if (!ok) {
            setState(agt::spi::BridgeState::Disconnected);
            if (errorOut) *errorOut = QStringLiteral("Invalid or unreadable Unity bridge handshake");
            return false;
        }
        setState(agt::spi::BridgeState::Connected);
        return true;
    }

    m_client.openSession(params.session);
    if (!m_client.isConnected()) {
        setState(agt::spi::BridgeState::Disconnected);
        if (errorOut) *errorOut = QStringLiteral("Invalid Unity bridge session parameters");
        return false;
    }
    setState(agt::spi::BridgeState::Connected);
    return true;
}

void UnityGameBridge::attachExisting(const agt::spi::BridgeAttachParams &params,
                                     std::function<void(bool ok, const QString &error)> onDone)
{
    QString err;
    const bool ok = attachSync(params, &err);
    if (onDone) onDone(ok, err);
}

void UnityGameBridge::detach(qint64)
{
    if (m_state == agt::spi::BridgeState::Disconnected) return;
    const quint64 gen = ++m_generation;
    const bool wasConnected = m_client.isConnected();
    setState(agt::spi::BridgeState::Detaching);
    QPointer<UnityGameBridge> self(this);
    if (wasConnected) {
        restoreSpeedSync(1500);
        if (!self || gen != self->m_generation) return;
    }
    cancelSession();
}

void UnityGameBridge::cancelSession()
{
    ++m_generation;
    m_callbacks.clear();
    m_client.cancelSession();
    setState(agt::spi::BridgeState::Disconnected);
}

bool UnityGameBridge::setTranslationEnabled(bool enabled,
                                            QString *errorOut,
                                            std::function<void(bool ok, const QString &error)> onDone)
{
    if (!m_client.isConnected()) {
        const QString err = QStringLiteral("Unity bridge is not connected");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    invoke(QStringLiteral("/translation/set"), QByteArrayLiteral("POST"),
           QJsonObject{{QStringLiteral("enabled"), enabled}},
           [cb = std::move(onDone)](const agt::spi::BridgeRpcEnvelope &env) {
               if (cb) cb(env.ok, env.error);
           });
    return true;
}

bool UnityGameBridge::setSpeedMultiplier(double multiplier,
                                         QString *errorOut,
                                         std::function<void(bool ok, const QString &error)> onDone)
{
    if (!m_client.isConnected()) {
        const QString err = QStringLiteral("Unity bridge is not connected");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    const double clamped = (std::isfinite(multiplier) && multiplier > 0.0) ? qBound(0.1, multiplier, 10.0) : 1.0;
    invoke(QStringLiteral("/time/scale"), QByteArrayLiteral("POST"),
           QJsonObject{{QStringLiteral("multiplier"), clamped}},
           [cb = std::move(onDone)](const agt::spi::BridgeRpcEnvelope &env) {
               if (cb) cb(env.ok, env.error);
           });
    return true;
}

bool UnityGameBridge::restoreSpeedSync(int timeoutMs)
{
    if (!m_client.isConnected()) return true;
    QPointer<UnityGameBridge> self(this);
    QEventLoop wait;
    QSet<QString> ids;
    const QString speedId = m_client.request(QStringLiteral("/time/scale"), QByteArrayLiteral("POST"),
                                             QJsonObject{{QStringLiteral("multiplier"), 1.0}});
    const QString hooksId = m_client.request(QStringLiteral("/hooks/clear"), QByteArrayLiteral("POST"));
    if (!speedId.isEmpty()) ids.insert(speedId);
    if (!hooksId.isEmpty()) ids.insert(hooksId);
    if (ids.isEmpty()) return true;

    const auto done = [&wait, &ids](const QString &replyId) {
        if (ids.remove(replyId) && ids.isEmpty()) wait.quit();
    };
    connect(&m_client, &CheatBridgeClient::completed, &wait, done);
    connect(&m_client, &CheatBridgeClient::failed, &wait, done);
    connect(this, &QObject::destroyed, &wait, &QEventLoop::quit);
    QTimer::singleShot(qMax(100, timeoutMs), &wait, &QEventLoop::quit);
    wait.exec(QEventLoop::ExcludeUserInputEvents);
    return self && ids.isEmpty();
}

QString UnityGameBridge::invoke(const QString &route,
                                const QByteArray &method,
                                const QJsonObject &args,
                                std::function<void(const agt::spi::BridgeRpcEnvelope &)> onDone,
                                int timeoutMs)
{
    const QString id = m_client.request(route, method, args, timeoutMs);
    if (id.isEmpty()) {
        if (onDone) {
            agt::spi::BridgeRpcEnvelope env;
            env.ok = false;
            env.state = QStringLiteral("not-executed");
            env.error = QStringLiteral("not-connected");
            onDone(env);
        }
        return {};
    }
    if (onDone) {
        m_callbacks.insert(id, std::move(onDone));
    }
    return id;
}

void UnityGameBridge::cancelRequest(const QString &requestId)
{
    m_callbacks.remove(requestId);
    m_client.cancelRequest(requestId);
}

void UnityGameBridge::releaseResources(const QStringList &objects, const QStringList &snapshots)
{
    m_client.releaseResources(objects, snapshots);
}

void UnityGameBridge::acknowledge(const QString &requestId)
{
    m_client.acknowledge(requestId);
}

bool UnityGameBridge::acceptResponse(const CheatResponse &response) const
{
    return m_client.acceptResponse(response);
}

} // namespace agt::bridges::detail
