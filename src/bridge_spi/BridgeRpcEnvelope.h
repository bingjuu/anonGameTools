// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QJsonObject>
#include <QMetaType>
#include <QString>
#include <QtGlobal>

namespace agt::spi {

struct BridgeRpcEnvelope {
    QString protocolVersion = QStringLiteral("2");
    bool ok = false;
    QString state;
    QString sessionId;
    qint64 pid = 0;
    QString runtime;
    QString requestId;
    QJsonObject result;
    QString error;
    bool isLegacyV1 = false;

    static BridgeRpcEnvelope fromJson(const QJsonObject &obj,
                                      const QString &fallbackSessionId = {});
    QJsonObject toJson() const;
};

} // namespace agt::spi

Q_DECLARE_METATYPE(agt::spi::BridgeRpcEnvelope)
