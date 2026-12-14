// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "NativeTextGameBridge.h"

#include <QPointer>

namespace agt::bridges::detail {

NativeTextGameBridge::NativeTextGameBridge(QObject *parent)
    : agt::spi::IGameBridge(parent)
    , m_nativeText(this)
{
    m_capabilities.translationLive = true;
    m_capabilities.runtime = QStringLiteral("native-text");

    connect(&m_nativeText, &NativeTextBridge::hooksReadyChanged, this, [this](qint64 pid, bool ready) {
        emit hooksReadyChanged(pid, ready);
    });
    connect(&m_nativeText, &NativeTextBridge::detached, this, [this](qint64 pid) {
        if (pid <= 0 || pid == m_session.pid) {
            m_session = {};
            setState(agt::spi::BridgeState::Disconnected);
            emit sessionChanged();
        }
    });
}

NativeTextGameBridge::~NativeTextGameBridge()
{
    ++m_generation;
    m_nativeText.detach(0);
}

void NativeTextGameBridge::setState(agt::spi::BridgeState next)
{
    if (m_state == next) return;
    const bool wasConnected = isConnected();
    m_state = next;
    emit stateChanged(m_state);
    if (wasConnected != isConnected()) {
        emit connectedChanged(isConnected());
    }
}

bool NativeTextGameBridge::isAttached(qint64 pid) const
{
    return m_nativeText.isAttached(pid);
}

bool NativeTextGameBridge::isAttaching() const
{
    return m_state == agt::spi::BridgeState::Attaching || m_nativeText.isAttaching();
}

bool NativeTextGameBridge::attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut)
{
    if (params.session.pid <= 0) {
        if (errorOut) *errorOut = QStringLiteral("NativeText bridge requires a valid target PID");
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    ++m_generation;
    setState(agt::spi::BridgeState::Attaching);
    QString err;
    const bool ok = m_nativeText.attach(params.session.pid,
                                        params.serverPort,
                                        params.session.sessionId,
                                        params.translationToken,
                                        params.translationEnabled,
                                        params.hasAntiCheat,
                                        NativeTextBridge::kDefaultSyncWaitMs,
                                        true,
                                        &err);
    if (!ok) {
        if (errorOut) *errorOut = err.isEmpty() ? QStringLiteral("NativeText attach failed") : err;
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    m_session = params.session;
    m_session.runtime = QStringLiteral("native-text");
    setState(agt::spi::BridgeState::Connected);
    emit capabilitiesChanged(m_capabilities);
    emit sessionChanged();
    return true;
}

void NativeTextGameBridge::attachExisting(const agt::spi::BridgeAttachParams &params,
                                          std::function<void(bool ok, const QString &error)> onDone)
{
    if (params.session.pid <= 0) {
        setState(agt::spi::BridgeState::Disconnected);
        if (onDone) onDone(false, QStringLiteral("NativeText bridge requires a valid target PID"));
        return;
    }
    const quint64 gen = ++m_generation;
    setState(agt::spi::BridgeState::Attaching);
    QPointer<NativeTextGameBridge> self(this);
    m_nativeText.attachAsync(params.session.pid,
                             params.serverPort,
                             params.session.sessionId,
                             params.translationToken,
                             params.translationEnabled,
                             params.hasAntiCheat,
                             NativeTextBridge::kDefaultSyncWaitMs,
                             true,
                             [self, gen, session = params.session, onDone = std::move(onDone)](bool ok, const QString &err) {
                                 if (!self || gen != self->m_generation) return;
                                 if (!ok) {
                                     self->setState(agt::spi::BridgeState::Disconnected);
                                     if (onDone) onDone(false, err.isEmpty() ? QStringLiteral("NativeText attach failed") : err);
                                     return;
                                 }
                                 self->m_session = session;
                                 self->m_session.runtime = QStringLiteral("native-text");
                                 self->setState(agt::spi::BridgeState::Connected);
                                 emit self->capabilitiesChanged(self->m_capabilities);
                                 emit self->sessionChanged();
                                 if (onDone) onDone(true, {});
                             });
}

void NativeTextGameBridge::detach(qint64 pid)
{
    ++m_generation;
    if (m_state != agt::spi::BridgeState::Disconnected) {
        setState(agt::spi::BridgeState::Detaching);
    }
    m_nativeText.detach(pid);
    if (pid <= 0 || pid == m_session.pid) {
        m_session = {};
        setState(agt::spi::BridgeState::Disconnected);
        emit sessionChanged();
    }
}

void NativeTextGameBridge::detachAsync(qint64 pid)
{
    ++m_generation;
    if (m_state != agt::spi::BridgeState::Disconnected) {
        setState(agt::spi::BridgeState::Detaching);
    }
    m_nativeText.detachAsync(pid);
    if (pid <= 0 || pid == m_session.pid) {
        m_session = {};
        setState(agt::spi::BridgeState::Disconnected);
        emit sessionChanged();
    }
}

bool NativeTextGameBridge::setTranslationEnabled(bool enabled,
                                                 QString *errorOut,
                                                 std::function<void(bool ok, const QString &error)> onDone)
{
    if (!m_nativeText.isAttached()) {
        const QString err = QStringLiteral("NativeText bridge is not attached");
        if (errorOut) *errorOut = err;
        if (onDone) onDone(false, err);
        return false;
    }
    m_nativeText.setEnabled(enabled);
    if (onDone) onDone(true, {});
    return true;
}

QVariantMap NativeTextGameBridge::diagnostics() const
{
    return {
        {QStringLiteral("pid"), m_nativeText.pid()},
        {QStringLiteral("attached"), m_nativeText.isAttached()},
        {QStringLiteral("attaching"), m_nativeText.isAttaching()},
        {QStringLiteral("hooksReady"), m_nativeText.isHooksReady()},
        {QStringLiteral("enabled"), m_nativeText.isEnabled()},
        {QStringLiteral("errorCode"), m_nativeText.errorCode()},
        {QStringLiteral("cacheHits"), m_nativeText.cacheHits()},
        {QStringLiteral("translatedCount"), m_nativeText.translatedCount()}
    };
}

} // namespace agt::bridges::detail
