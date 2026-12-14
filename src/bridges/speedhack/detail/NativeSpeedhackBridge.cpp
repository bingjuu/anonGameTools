// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "NativeSpeedhackBridge.h"

#include <cmath>

namespace agt::bridges::detail {

NativeSpeedhackBridge::NativeSpeedhackBridge(QObject *parent)
    : agt::spi::IGameBridge(parent)
    , m_speedhack(this)
{
    m_capabilities.speedhack = true;
    m_capabilities.runtime = QStringLiteral("native-speedhack");

    connect(&m_speedhack, &NativeSpeedhack::speedChanged, this,
            [this](qint64 pid, double multiplier, bool injected) {
                emit speedChanged(pid, multiplier, injected);
            });
}

NativeSpeedhackBridge::~NativeSpeedhackBridge()
{
    m_speedhack.detach(0);
}

void NativeSpeedhackBridge::setState(agt::spi::BridgeState next)
{
    if (m_state == next) return;
    const bool wasConnected = isConnected();
    m_state = next;
    emit stateChanged(m_state);
    if (wasConnected != isConnected()) {
        emit connectedChanged(isConnected());
    }
}

bool NativeSpeedhackBridge::attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut)
{
    if (params.session.pid <= 0) {
        if (errorOut) *errorOut = QStringLiteral("Native speedhack bridge requires a valid target PID");
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    m_pid = params.session.pid;
    m_hasAntiCheat = params.hasAntiCheat;
    m_session = params.session;
    m_session.runtime = QStringLiteral("native-speedhack");
    setState(agt::spi::BridgeState::Connected);
    emit capabilitiesChanged(m_capabilities);
    emit sessionChanged();
    return true;
}

void NativeSpeedhackBridge::attachExisting(const agt::spi::BridgeAttachParams &params,
                                           std::function<void(bool ok, const QString &error)> onDone)
{
    QString err;
    const bool ok = attachSync(params, &err);
    if (onDone) onDone(ok, err);
}

void NativeSpeedhackBridge::detach(qint64 pid)
{
    if (m_state != agt::spi::BridgeState::Disconnected && (pid <= 0 || pid == m_pid)) {
        setState(agt::spi::BridgeState::Detaching);
    }
    m_speedhack.detach(pid);
    if (pid <= 0 || pid == m_pid) {
        m_pid = 0;
        m_hasAntiCheat = false;
        m_session = {};
        setState(agt::spi::BridgeState::Disconnected);
        emit sessionChanged();
    }
}

void NativeSpeedhackBridge::redirectPid(qint64 newPid)
{
    if (newPid <= 0 || newPid == m_pid) return;
    const qint64 oldPid = m_pid;
    const bool wasInjected = (oldPid > 0) && m_speedhack.isInjected(oldPid);
    const double prevSpeed = wasInjected ? m_speedhack.currentSpeed(oldPid) : 1.0;
    if (wasInjected) {
        m_speedhack.detach(oldPid);
    }
    m_pid = newPid;
    m_session.pid = newPid;
    if (wasInjected && std::abs(prevSpeed - 1.0) > 1e-4 && !m_hasAntiCheat) {
        QString err;
        if (!m_speedhack.setSpeed(newPid, prevSpeed, false, &err) && !err.isEmpty()) {
            emit bridgeLog(QStringLiteral("⚠ Native speedhack PID redirect failed: ") + err);
        }
    }
    emit pidRedirected(oldPid, newPid);
}

bool NativeSpeedhackBridge::setSpeedMultiplier(double multiplier,
                                               QString *errorOut,
                                               std::function<void(bool ok, const QString &error)> onDone)
{
    if (m_pid <= 0) {
        const QString err = QStringLiteral("Native game process is not running");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    QString err;
    const bool ok = m_speedhack.setSpeed(m_pid, multiplier, m_hasAntiCheat, &err);
    if (!ok) {
        const QString msg = err.isEmpty() ? QStringLiteral("Native Speedhack failed") : err;
        if (errorOut) *errorOut = msg;
        if (onDone) onDone(false, msg);
        return false;
    }
    if (onDone) onDone(true, {});
    return true;
}

bool NativeSpeedhackBridge::restoreSpeedSync(int)
{
    m_speedhack.detach(0);
    return true;
}

double NativeSpeedhackBridge::currentSpeed(qint64 pid) const
{
    const qint64 effective = pid > 0 ? pid : m_pid;
    return effective > 0 ? m_speedhack.currentSpeed(effective) : 1.0;
}

bool NativeSpeedhackBridge::isSpeedInjected(qint64 pid) const
{
    const qint64 effective = pid > 0 ? pid : m_pid;
    return effective > 0 && m_speedhack.isInjected(effective);
}

QVariantMap NativeSpeedhackBridge::diagnostics() const
{
    return {
        {QStringLiteral("pid"), m_pid},
        {QStringLiteral("hasAntiCheat"), m_hasAntiCheat},
        {QStringLiteral("injected"), isSpeedInjected(m_pid)},
        {QStringLiteral("speed"), currentSpeed(m_pid)}
    };
}

} // namespace agt::bridges::detail
