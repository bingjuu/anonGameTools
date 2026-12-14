// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "bridge_spi/IGameBridge.h"

namespace agt::spi {

IGameBridge::IGameBridge(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<agt::spi::EngineCapabilities>();
    qRegisterMetaType<agt::spi::BridgeState>();
    qRegisterMetaType<agt::spi::BridgeRpcEnvelope>();
}

bool IGameBridge::isAttached(qint64 pid) const
{
    if (!isConnected()) return false;
    return pid <= 0 || session().pid == pid;
}

BridgeLaunchResult IGameBridge::launchAndAttach(const BridgeLaunchParams &)
{
    return {false, 0,
            QStringLiteral("当前桥接不支持直接启动并挂载"),
            QStringLiteral("This bridge does not support direct launchAndAttach")};
}

void IGameBridge::attachExisting(const BridgeAttachParams &,
                                 std::function<void(bool ok, const QString &error)> onDone)
{
    if (onDone) {
        onDone(false, QStringLiteral("attach-not-supported"));
    }
}

bool IGameBridge::attachSync(const BridgeAttachParams &, QString *errorOut)
{
    if (errorOut) *errorOut = QStringLiteral("attach-sync-not-supported");
    return false;
}

void IGameBridge::detachAsync(qint64 pid)
{
    detach(pid);
}

void IGameBridge::redirectPid(qint64)
{
}

bool IGameBridge::setTranslationEnabled(bool,
                                        QString *errorOut,
                                        std::function<void(bool ok, const QString &error)> onDone)
{
    const QString err = QStringLiteral("translation-toggle-not-supported");
    if (errorOut) *errorOut = err;
    if (onDone) onDone(false, err);
    return false;
}

void IGameBridge::updateTranslationEndpoint(const QString &, const QString &, const QString &, const QString &)
{
}

bool IGameBridge::setDemosaicEnabled(bool, QString *errorOut)
{
    if (errorOut) *errorOut = QStringLiteral("demosaic-toggle-not-supported");
    return false;
}

bool IGameBridge::setSpeedMultiplier(double,
                                     QString *errorOut,
                                     std::function<void(bool ok, const QString &error)> onDone)
{
    const QString err = QStringLiteral("speed-control-not-supported");
    if (errorOut) *errorOut = err;
    if (onDone) onDone(false, err);
    return false;
}

bool IGameBridge::restoreSpeedSync(int)
{
    return true;
}

double IGameBridge::currentSpeed(qint64) const
{
    return 1.0;
}

bool IGameBridge::isSpeedInjected(qint64) const
{
    return false;
}

QString IGameBridge::invoke(const QString &route,
                            const QByteArray &method,
                            const QJsonObject &args,
                            int timeoutMs)
{
    return invoke(route, method, args, {}, timeoutMs);
}

QString IGameBridge::invoke(const QString &,
                            const QByteArray &,
                            const QJsonObject &,
                            std::function<void(const BridgeRpcEnvelope &)> onDone,
                            int)
{
    if (onDone) {
        BridgeRpcEnvelope env;
        env.ok = false;
        env.state = QStringLiteral("not-executed");
        env.error = QStringLiteral("rpc-not-supported");
        onDone(env);
    }
    return {};
}

void IGameBridge::cancelRequest(const QString &)
{
}

void IGameBridge::cancelSession()
{
    detach(0);
}

void IGameBridge::releaseResources(const QStringList &, const QStringList &)
{
}

void IGameBridge::acknowledge(const QString &)
{
}

bool IGameBridge::acceptResponse(const CheatResponse &response) const
{
    const GameSession s = session();
    return isConnected() && !s.sessionId.isEmpty()
        && response.sessionId == s.sessionId
        && response.pid == s.pid
        && response.runtime == s.runtime;
}

} // namespace agt::spi
