// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "RgssGameBridge.h"

#include <QPointer>

namespace agt::bridges::detail {

RgssGameBridge::RgssGameBridge(QObject *parent)
    : agt::spi::IGameBridge(parent)
    , m_rgss(this)
{
    m_capabilities.translationLive = true;
    m_capabilities.runtime = QStringLiteral("rgss");

    connect(&m_rgss, &RgssLiveBridge::hooksReadyChanged, this, [this](qint64 pid, bool ready) {
        emit hooksReadyChanged(pid, ready);
    });
    connect(&m_rgss, &RgssLiveBridge::detached, this, [this](qint64 pid) {
        if (pid <= 0 || pid == m_session.pid) {
            m_session = {};
            setState(agt::spi::BridgeState::Disconnected);
            emit sessionChanged();
        }
    });
}

RgssGameBridge::~RgssGameBridge()
{
    ++m_generation;
    m_rgss.detach(0);
}

void RgssGameBridge::setState(agt::spi::BridgeState next)
{
    if (m_state == next) return;
    const bool wasConnected = isConnected();
    m_state = next;
    emit stateChanged(m_state);
    if (wasConnected != isConnected()) {
        emit connectedChanged(isConnected());
    }
}

bool RgssGameBridge::isAttached(qint64 pid) const
{
    return m_rgss.isAttached(pid);
}

bool RgssGameBridge::isAttaching() const
{
    return m_state == agt::spi::BridgeState::Attaching || m_rgss.isAttaching();
}

bool RgssGameBridge::attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut)
{
    if (params.session.pid <= 0) {
        if (errorOut) *errorOut = QStringLiteral("RGSS bridge requires a valid target PID");
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    ++m_generation;
    setState(agt::spi::BridgeState::Attaching);
    QString err;
    const bool ok = m_rgss.attach(params.session.pid,
                                  params.profile.gameDir,
                                  params.serverPort,
                                  params.session.sessionId,
                                  params.translationToken,
                                  params.translationEnabled,
                                  params.hasAntiCheat,
                                  &err);
    if (!ok) {
        if (errorOut) *errorOut = err.isEmpty() ? QStringLiteral("RGSS attach failed") : err;
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    m_session = params.session;
    m_session.runtime = QStringLiteral("rgss");
    setState(agt::spi::BridgeState::Connected);
    emit capabilitiesChanged(m_capabilities);
    emit sessionChanged();
    return true;
}

void RgssGameBridge::attachExisting(const agt::spi::BridgeAttachParams &params,
                                    std::function<void(bool ok, const QString &error)> onDone)
{
    if (params.session.pid <= 0) {
        setState(agt::spi::BridgeState::Disconnected);
        if (onDone) onDone(false, QStringLiteral("RGSS bridge requires a valid target PID"));
        return;
    }
    const quint64 gen = ++m_generation;
    setState(agt::spi::BridgeState::Attaching);
    QPointer<RgssGameBridge> self(this);
    m_rgss.attachAsync(params.session.pid,
                       params.profile.gameDir,
                       params.serverPort,
                       params.session.sessionId,
                       params.translationToken,
                       params.translationEnabled,
                       params.hasAntiCheat,
                       [self, gen, session = params.session, onDone = std::move(onDone)](bool ok, const QString &err) {
                           if (!self || gen != self->m_generation) return;
                           if (!ok) {
                               self->setState(agt::spi::BridgeState::Disconnected);
                               if (onDone) onDone(false, err.isEmpty() ? QStringLiteral("RGSS attach failed") : err);
                               return;
                           }
                           self->m_session = session;
                           self->m_session.runtime = QStringLiteral("rgss");
                           self->setState(agt::spi::BridgeState::Connected);
                           emit self->capabilitiesChanged(self->m_capabilities);
                           emit self->sessionChanged();
                           if (onDone) onDone(true, {});
                       });
}

void RgssGameBridge::detach(qint64 pid)
{
    ++m_generation;
    if (m_state != agt::spi::BridgeState::Disconnected) {
        setState(agt::spi::BridgeState::Detaching);
    }
    m_rgss.detach(pid);
    if (pid <= 0 || pid == m_session.pid) {
        m_session = {};
        setState(agt::spi::BridgeState::Disconnected);
        emit sessionChanged();
    }
}

void RgssGameBridge::detachAsync(qint64 pid)
{
    ++m_generation;
    if (m_state != agt::spi::BridgeState::Disconnected) {
        setState(agt::spi::BridgeState::Detaching);
    }
    m_rgss.detachAsync(pid);
    if (pid <= 0 || pid == m_session.pid) {
        m_session = {};
        setState(agt::spi::BridgeState::Disconnected);
        emit sessionChanged();
    }
}

bool RgssGameBridge::setTranslationEnabled(bool enabled,
                                           QString *errorOut,
                                           std::function<void(bool ok, const QString &error)> onDone)
{
    if (!m_rgss.isAttached()) {
        const QString err = QStringLiteral("RGSS bridge is not attached");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    m_rgss.setEnabled(enabled);
    if (onDone) onDone(true, {});
    return true;
}

QVariantMap RgssGameBridge::diagnostics() const
{
    return {
        {QStringLiteral("pid"), m_rgss.pid()},
        {QStringLiteral("attached"), m_rgss.isAttached()},
        {QStringLiteral("attaching"), m_rgss.isAttaching()},
        {QStringLiteral("hooksReady"), m_rgss.isHooksReady()},
        {QStringLiteral("enabled"), m_rgss.isEnabled()},
        {QStringLiteral("errorCode"), m_rgss.errorCode()},
        {QStringLiteral("cacheHits"), m_rgss.cacheHits()},
        {QStringLiteral("translatedCount"), m_rgss.translatedCount()}
    };
}

} // namespace agt::bridges::detail
