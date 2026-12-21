// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "MemoryOopGameBridge.h"

#include <QJsonArray>
#include <cstring>

namespace agt::bridges::detail {

namespace {

bool isDetachedPrimitiveType(MemoryCheatEngine::ValueType type)
{
    switch (type) {
    case MemoryCheatEngine::ValueType::I8:
    case MemoryCheatEngine::ValueType::I16:
    case MemoryCheatEngine::ValueType::I32:
    case MemoryCheatEngine::ValueType::I64:
    case MemoryCheatEngine::ValueType::U8:
    case MemoryCheatEngine::ValueType::U16:
    case MemoryCheatEngine::ValueType::U32:
    case MemoryCheatEngine::ValueType::U64:
    case MemoryCheatEngine::ValueType::F32:
    case MemoryCheatEngine::ValueType::F64:
        return true;
    default:
        return false;
    }
}

bool readPrimitiveDetached(const MemoryCheatEngine &engine,
                           quint64 address,
                           MemoryCheatEngine::ValueType type,
                           QJsonObject *out)
{
    if (!out) return false;
    const int size = MemoryCheatEngine::valueTypeByteSize(type);
    if (size <= 0 || size > 8) return false;
    quint8 buf[8] = {};
    size_t got = 0;
    if (!engine.readProcessBytesDetached(address, buf, size_t(size), &got) || got != size_t(size)) {
        return false;
    }
    QJsonValue val;
    switch (type) {
    case MemoryCheatEngine::ValueType::I8: {
        qint8 v = 0; std::memcpy(&v, buf, sizeof(v)); val = int(v); break;
    }
    case MemoryCheatEngine::ValueType::I16: {
        qint16 v = 0; std::memcpy(&v, buf, sizeof(v)); val = int(v); break;
    }
    case MemoryCheatEngine::ValueType::I32: {
        qint32 v = 0; std::memcpy(&v, buf, sizeof(v)); val = v; break;
    }
    case MemoryCheatEngine::ValueType::I64: {
        qint64 v = 0; std::memcpy(&v, buf, sizeof(v)); val = v; break;
    }
    case MemoryCheatEngine::ValueType::U8: {
        quint8 v = 0; std::memcpy(&v, buf, sizeof(v)); val = int(v); break;
    }
    case MemoryCheatEngine::ValueType::U16: {
        quint16 v = 0; std::memcpy(&v, buf, sizeof(v)); val = int(v); break;
    }
    case MemoryCheatEngine::ValueType::U32: {
        quint32 v = 0; std::memcpy(&v, buf, sizeof(v)); val = qint64(v); break;
    }
    case MemoryCheatEngine::ValueType::U64: {
        quint64 v = 0; std::memcpy(&v, buf, sizeof(v)); val = QString::number(v); break;
    }
    case MemoryCheatEngine::ValueType::F32: {
        float v = 0.0f; std::memcpy(&v, buf, sizeof(v)); val = double(v); break;
    }
    case MemoryCheatEngine::ValueType::F64: {
        double v = 0.0; std::memcpy(&v, buf, sizeof(v)); val = v; break;
    }
    default:
        return false;
    }
    *out = QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("address"), MemoryCheatEngine::formatAddress(address)},
        {QStringLiteral("type"), MemoryCheatEngine::valueTypeName(type)},
        {QStringLiteral("value"), val},
        {QStringLiteral("detached"), true}
    };
    return true;
}

} // namespace

MemoryOopGameBridge::MemoryOopGameBridge(QObject *parent)
    : IGameBridge(parent)
{
    refreshCapabilities();
}

MemoryOopGameBridge::~MemoryOopGameBridge()
{
    detach(0);
}

void MemoryOopGameBridge::setState(agt::spi::BridgeState next)
{
    if (m_state == next) return;
    const bool wasConnected = (m_state == agt::spi::BridgeState::Connected);
    m_state = next;
    emit stateChanged(m_state);
    const bool nowConnected = (m_state == agt::spi::BridgeState::Connected);
    if (wasConnected != nowConnected) {
        emit connectedChanged(nowConnected);
    }
}

void MemoryOopGameBridge::refreshCapabilities()
{
    agt::spi::EngineCapabilities caps;
    caps.runtime = QStringLiteral("memory-oop");
    caps.memoryInspect = true;
    caps.raw = QJsonObject{
        {QStringLiteral("runtime"), QStringLiteral("memory-oop")},
        {QStringLiteral("tier"), QStringLiteral("T0")},
        {QStringLiteral("capabilities"), QJsonArray{
            QStringLiteral("memory.scan"),
            QStringLiteral("memory.read"),
            QStringLiteral("memory.freeze"),
            QStringLiteral("memory.patch")
        }}
    };
    m_capabilities = caps;
}

bool MemoryOopGameBridge::isAttached(qint64 pid) const
{
    if (!m_engine.isAttached()) return false;
    return pid <= 0 || m_session.pid == pid;
}

void MemoryOopGameBridge::attachExisting(const agt::spi::BridgeAttachParams &params,
                                         std::function<void(bool ok, const QString &error)> onDone)
{
    QString err;
    const bool ok = attachSync(params, &err);
    if (onDone) onDone(ok, err);
}

bool MemoryOopGameBridge::attachSync(const agt::spi::BridgeAttachParams &params, QString *errorOut)
{
    if (params.session.pid <= 0) {
        if (errorOut) *errorOut = QStringLiteral("memory-oop-missing-pid");
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    setState(agt::spi::BridgeState::Attaching);
    const QString hintOverride = !params.profile.kindId.isEmpty()
        ? params.profile.kindId
        : engine::kindToHintString(params.profile.kind);
    QString err;
    if (!m_engine.attach(params.session.pid, &err, hintOverride)) {
        if (errorOut) *errorOut = err;
        m_session = {};
        setState(agt::spi::BridgeState::Disconnected);
        return false;
    }
    m_session = params.session;
    m_session.runtime = QStringLiteral("memory-oop");
    if (m_session.sessionId.isEmpty()) {
        m_session.sessionId = QStringLiteral("mem-oop-%1").arg(m_session.pid);
    }
    refreshCapabilities();
    setState(agt::spi::BridgeState::Connected);
    emit sessionChanged();
    emit capabilitiesChanged(m_capabilities);
    return true;
}

void MemoryOopGameBridge::detach(qint64 pid)
{
    if (pid > 0 && m_session.pid > 0 && pid != m_session.pid) return;
    if (m_state == agt::spi::BridgeState::Disconnected && !m_engine.isAttached()) return;
    setState(agt::spi::BridgeState::Detaching);
    m_engine.detach();
    m_session = {};
    setState(agt::spi::BridgeState::Disconnected);
    emit sessionChanged();
}

QString MemoryOopGameBridge::invoke(const QString &route,
                                    const QByteArray &method,
                                    const QJsonObject &args,
                                    std::function<void(const agt::spi::BridgeRpcEnvelope &)> onDone,
                                    int timeoutMs)
{
    Q_UNUSED(method);
    Q_UNUSED(timeoutMs);
    const QString reqId = QStringLiteral("mem-oop-%1").arg(++m_reqSeq);

    agt::spi::BridgeRpcEnvelope env;
    env.protocolVersion = QStringLiteral("2");
    env.requestId = reqId;
    env.sessionId = m_session.sessionId;
    env.pid = m_session.pid;
    env.runtime = QStringLiteral("memory-oop");

    if (route == QLatin1String("/capabilities")) {
        env.ok = true;
        env.state = QStringLiteral("completed");
        env.result = m_capabilities.raw;
    } else if (route == QLatin1String("/memory/read")) {
        // Handle fixed-width primitive reads via DuplicateHandle WITHOUT acquiring m_engineMutex
        // so concurrent reads never contend with active locateValue() scans.
        quint64 addr = 0;
        const QString typeStr = args.value(QStringLiteral("type")).toString(QStringLiteral("i32"));
        MemoryCheatEngine::ValueType vt = MemoryCheatEngine::ValueType::I32;
        if (!MemoryCheatEngine::parseAddress(args.value(QStringLiteral("address")), &addr)) {
            env.ok = false;
            env.state = QStringLiteral("not-executed");
            env.error = QStringLiteral("invalid-address");
        } else if (MemoryCheatEngine::parseValueType(typeStr, &vt) && isDetachedPrimitiveType(vt)) {
            if (!m_engine.hasDetachedReadHandle()) {
                env.ok = false;
                env.state = QStringLiteral("not-executed");
                env.error = QStringLiteral("memory-oop-not-attached");
            } else if (readPrimitiveDetached(m_engine, addr, vt, &env.result)) {
                env.ok = true;
                env.state = QStringLiteral("completed");
            } else {
                env.ok = false;
                env.state = QStringLiteral("not-executed");
                env.error = QStringLiteral("memory-read-failed");
            }
        } else if (!m_engine.isAttached()) {
            env.ok = false;
            env.state = QStringLiteral("not-executed");
            env.error = QStringLiteral("memory-oop-not-attached");
        } else {
            const QJsonObject r = m_engine.readValue(addr, typeStr, args.value(QStringLiteral("maxStringBytes")).toInt(128));
            env.ok = r.value(QStringLiteral("ok")).toBool(!r.contains(QStringLiteral("error")));
            env.state = env.ok ? QStringLiteral("completed") : QStringLiteral("not-executed");
            env.error = r.value(QStringLiteral("error")).toString();
            env.result = r;
        }
    } else if (!m_engine.isAttached()) {
        env.ok = false;
        env.state = QStringLiteral("not-executed");
        env.error = QStringLiteral("memory-oop-not-attached");
    } else if (route == QLatin1String("/memory/scan")) {
        const QJsonObject r = m_engine.locateValue(args);
        env.ok = !r.contains(QStringLiteral("error"));
        env.state = env.ok ? QStringLiteral("completed") : QStringLiteral("not-executed");
        env.error = r.value(QStringLiteral("error")).toString();
        env.result = r;
    } else if (route == QLatin1String("/memory/write")) {
        quint64 addr = 0;
        if (!MemoryCheatEngine::parseAddress(args.value(QStringLiteral("address")), &addr)) {
            env.ok = false;
            env.state = QStringLiteral("not-executed");
            env.error = QStringLiteral("invalid-address");
        } else {
            const QJsonObject r = m_engine.writeValue(
                addr,
                args.value(QStringLiteral("type")).toString(QStringLiteral("i32")),
                args.value(QStringLiteral("value")));
            env.ok = r.value(QStringLiteral("ok")).toBool(!r.contains(QStringLiteral("error")));
            env.state = env.ok ? QStringLiteral("verified") : QStringLiteral("not-executed");
            env.error = r.value(QStringLiteral("error")).toString();
            env.result = r;
        }
    } else if (route == QLatin1String("/memory/freeze")) {
        quint64 addr = 0;
        if (!MemoryCheatEngine::parseAddress(args.value(QStringLiteral("address")), &addr)) {
            env.ok = false;
            env.state = QStringLiteral("not-executed");
            env.error = QStringLiteral("invalid-address");
        } else {
            const QJsonObject r = args.value(QStringLiteral("enabled")).toBool(true)
                ? m_engine.setFreeze(addr, args.value(QStringLiteral("type")).toString(QStringLiteral("i32")),
                                     args.value(QStringLiteral("value")), args.value(QStringLiteral("intervalMs")).toInt(50))
                : m_engine.unfreeze(addr);
            env.ok = r.value(QStringLiteral("ok")).toBool(!r.contains(QStringLiteral("error")));
            env.state = env.ok ? QStringLiteral("verified") : QStringLiteral("not-executed");
            env.error = r.value(QStringLiteral("error")).toString();
            env.result = r;
        }
    } else if (route == QLatin1String("/memory/patch")) {
        const QJsonObject r = args.contains(QStringLiteral("patchId"))
            ? m_engine.revertCodePatch(args.value(QStringLiteral("patchId")).toString())
            : m_engine.applyCodePatch(args);
        env.ok = r.value(QStringLiteral("ok")).toBool(!r.contains(QStringLiteral("error")));
        env.state = env.ok ? QStringLiteral("verified") : QStringLiteral("not-executed");
        env.error = r.value(QStringLiteral("error")).toString();
        env.result = r;
    } else {
        env.ok = false;
        env.state = QStringLiteral("not-executed");
        env.error = QStringLiteral("unsupported-memory-oop-route");
    }

    if (onDone) onDone(env);
    if (env.ok) emit rpcCompleted(reqId, route, env);
    else emit rpcFailed(reqId, route, env.error);
    return reqId;
}

QVariantMap MemoryOopGameBridge::diagnostics() const
{
    QVariantMap out;
    out.insert(QStringLiteral("attached"), m_engine.isAttached());
    out.insert(QStringLiteral("pid"), m_session.pid);
    if (m_engine.isAttached()) {
        out.insert(QStringLiteral("engineHint"), m_engine.attachedProcess().engineHint);
        out.insert(QStringLiteral("arch"), m_engine.attachedProcess().arch);
    }
    return out;
}

} // namespace agt::bridges::detail
