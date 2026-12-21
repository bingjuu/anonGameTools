// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "Ue4ssGameBridge.h"

namespace agt::bridges::detail {

Ue4ssGameBridge::Ue4ssGameBridge(QObject *parent)
    : agt::spi::IGameBridge(parent)
{
    m_capabilities.translationLive = true;
    m_capabilities.runtime = QStringLiteral("ue4ss");
}

Ue4ssGameBridge::~Ue4ssGameBridge()
{
    detach(0);
}

void Ue4ssGameBridge::setState(agt::spi::BridgeState next)
{
    if (m_state == next) return;
    const bool wasConnected = isConnected();
    m_state = next;
    emit stateChanged(m_state);
    if (wasConnected != isConnected()) {
        emit connectedChanged(isConnected());
    }
}

bool Ue4ssGameBridge::isAttached(qint64 pid) const
{
    if (!m_mount.has_value() || !m_mount->isMounted()) return false;
    return pid <= 0 || m_session.pid <= 0 || m_session.pid == pid;
}

bool Ue4ssGameBridge::attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut)
{
    m_lastAttachSkippedOptional = false;
    if (m_mount.has_value()) {
        detach(0);
    }
    if (params.profile.gameDir.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("UE4SS bridge requires a valid game directory");
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    if (!params.hasAntiCheat && !Ue4ssLiveBridge::hasExistingUe4ss(params.profile.gameDir)) {
        m_lastAttachSkippedOptional = true;
        if (errorOut) *errorOut = QStringLiteral("No existing UE4SS installation found in %1").arg(params.profile.gameDir);
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    setState(agt::spi::BridgeState::Attaching);
    Ue4ssMountSession mount;
    QString err;
    const bool ok = Ue4ssLiveBridge::mountSession(params.profile.gameDir,
                                                  params.serverPort,
                                                  params.session.sessionId,
                                                  params.translationToken,
                                                  params.translationEnabled,
                                                  params.hasAntiCheat,
                                                  mount,
                                                  &err);
    if (!ok) {
        if (errorOut) *errorOut = err.isEmpty() ? QStringLiteral("UE4SS mount failed") : err;
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    m_mount = std::move(mount);
    m_enabled = params.translationEnabled;
    m_session = params.session;
    m_session.sessionId = m_mount->sessionId;
    m_session.runtime = QStringLiteral("ue4ss");
    setState(agt::spi::BridgeState::Connected);
    emit capabilitiesChanged(m_capabilities);
    emit sessionChanged();
    return true;
}

void Ue4ssGameBridge::attachExisting(const agt::spi::BridgeAttachParams &params,
                                     std::function<void(bool ok, const QString &error)> onDone)
{
    QString err;
    const bool ok = attachSync(params, &err);
    if (onDone) onDone(ok, err);
}

void Ue4ssGameBridge::detach(qint64 pid)
{
    if (pid > 0 && m_session.pid > 0 && pid != m_session.pid) {
        return;
    }
    if (m_mount.has_value()) {
        setState(agt::spi::BridgeState::Detaching);
        Ue4ssMountSession session = std::move(*m_mount);
        m_mount.reset();
        QString err;
        if (session.isMounted() && !Ue4ssLiveBridge::unmountSession(session, &err) && !err.isEmpty()) {
            emit bridgeLog(QStringLiteral("⚠ ") + err);
        }
    }
    m_enabled = false;
    m_session = {};
    setState(agt::spi::BridgeState::Disconnected);
    emit sessionChanged();
}

void Ue4ssGameBridge::redirectPid(qint64 newPid)
{
    if (newPid <= 0 || newPid == m_session.pid) return;
    const qint64 oldPid = m_session.pid;
    m_session.pid = newPid;
    emit pidRedirected(oldPid, newPid);
}

bool Ue4ssGameBridge::setTranslationEnabled(bool enabled,
                                            QString *errorOut,
                                            std::function<void(bool ok, const QString &error)> onDone)
{
    if (!m_mount.has_value() || !m_mount->isMounted()) {
        const QString err = QStringLiteral("UE4SS bridge is not mounted");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    QString err;
    const bool ok = Ue4ssLiveBridge::updateRuntimeEnabled(*m_mount, enabled, &err);
    if (!ok) {
        const QString msg = err.isEmpty() ? QStringLiteral("UE4SS runtime config update failed") : err;
        if (errorOut) *errorOut = msg;
        if (onDone) onDone(false, msg);
        return false;
    }
    m_enabled = enabled;
    if (onDone) onDone(true, {});
    return true;
}

QVariantMap Ue4ssGameBridge::diagnostics() const
{
    if (!m_mount.has_value()) {
        return {{QStringLiteral("mounted"), false}, {QStringLiteral("enabled"), false}};
    }
    return {
        {QStringLiteral("mounted"), m_mount->isMounted()},
        {QStringLiteral("enabled"), m_enabled},
        {QStringLiteral("gameDir"), m_mount->gameDir},
        {QStringLiteral("modsDir"), m_mount->modsDir},
        {QStringLiteral("modDir"), m_mount->modDir},
        {QStringLiteral("configPath"), m_mount->configPath},
        {QStringLiteral("ipcDir"), m_mount->ipcDir},
        {QStringLiteral("modsTxtPath"), m_mount->modsTxtPath},
        {QStringLiteral("modsTxtBackupPath"), m_mount->modsTxtBackupPath},
        {QStringLiteral("modsTxtExisted"), m_mount->modsTxtExisted},
        {QStringLiteral("sessionId"), m_mount->sessionId},
        {QStringLiteral("serverPort"), static_cast<int>(m_mount->serverPort)}
    };
}

} // namespace agt::bridges::detail
