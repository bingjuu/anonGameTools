// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "bridge_spi/BridgeRpcEnvelope.h"

namespace agt::spi {

BridgeRpcEnvelope BridgeRpcEnvelope::fromJson(const QJsonObject &obj,
                                              const QString &fallbackSessionId)
{
    BridgeRpcEnvelope env;
    const QString ver = obj.value(QStringLiteral("protocolVersion")).toString().trimmed();
    env.isLegacyV1 = (ver != QLatin1String("2"));
    env.protocolVersion = QStringLiteral("2");

    env.state = obj.value(QStringLiteral("state")).toString();
    env.sessionId = obj.value(QStringLiteral("sessionId")).toString();
    if (env.sessionId.isEmpty()) {
        env.sessionId = fallbackSessionId;
    }
    env.pid = obj.value(QStringLiteral("pid")).toInteger();
    env.runtime = obj.value(QStringLiteral("runtime")).toString();
    env.requestId = obj.value(QStringLiteral("requestId")).toString();
    env.result = obj.value(QStringLiteral("result")).toObject();
    env.error = obj.value(QStringLiteral("error")).toString();
    if (env.error.isEmpty()) {
        env.error = env.result.value(QStringLiteral("error")).toString();
    }

    const bool badState = (env.state == QLatin1String("not-executed")
                           || env.state == QLatin1String("faulted")
                           || env.state == QLatin1String("error")
                           || env.state == QLatin1String("failed")
                           || env.state == QLatin1String("cancelled")
                           || env.state == QLatin1String("unknown")
                           || env.state == QLatin1String("executed-unverified"));
    const bool wireOk = (obj.contains(QStringLiteral("ok")) && obj.value(QStringLiteral("ok")).isBool())
                            ? obj.value(QStringLiteral("ok")).toBool()
                            : (!env.state.isEmpty() || obj.contains(QStringLiteral("result")));
    env.ok = wireOk && env.error.isEmpty() && !badState;

    if (env.state.isEmpty()) {
        env.state = env.ok ? QStringLiteral("completed") : QStringLiteral("error");
    }
    if (!env.ok && env.error.isEmpty()) {
        env.error = env.state.isEmpty() ? QStringLiteral("bridge-fault") : env.state;
    }
    return env;
}

QJsonObject BridgeRpcEnvelope::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("protocolVersion"),
               protocolVersion.isEmpty() ? QStringLiteral("2") : protocolVersion);
    obj.insert(QStringLiteral("ok"), ok);
    obj.insert(QStringLiteral("state"), state.isEmpty() ? (ok ? QStringLiteral("completed") : QStringLiteral("error")) : state);
    if (!sessionId.isEmpty()) {
        obj.insert(QStringLiteral("sessionId"), sessionId);
    }
    if (pid > 0) {
        obj.insert(QStringLiteral("pid"), pid);
    }
    if (!runtime.isEmpty()) {
        obj.insert(QStringLiteral("runtime"), runtime);
    }
    if (!requestId.isEmpty()) {
        obj.insert(QStringLiteral("requestId"), requestId);
    }
    if (!error.isEmpty()) {
        obj.insert(QStringLiteral("error"), error);
    }
    if (!result.isEmpty() || ok) {
        obj.insert(QStringLiteral("result"), result);
    }
    return obj;
}

} // namespace agt::spi
