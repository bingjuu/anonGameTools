// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/BridgeRpcEnvelope.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>

namespace agt::bridges::detail {

struct RenPyTranslatedRequest {
    bool isCanonical = false;
    bool valid = true;
    QByteArray wireMethod;
    QString wirePath;
    QJsonObject wireBody;
    QString validationError;
    QJsonObject validationExtra;
};

RenPyTranslatedRequest translateRenPyRequest(const QString &route,
                                             const QByteArray &method,
                                             const QJsonObject &args);

void translateRenPyResponse(const QString &route,
                            const QJsonObject &originalArgs,
                            agt::spi::BridgeRpcEnvelope &env);

} // namespace agt::bridges::detail
