// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "bridge_spi/BridgeRpcEnvelope.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

namespace agt::bridges::detail {

struct WebCdpTranslatedRequest {
    bool isCanonical = false;
    bool valid = true;
    QString wireAction;
    QJsonObject wireArgs;
    QJsonValue computedWriteTarget;
    QString validationError;
    QJsonObject validationExtra;
};

WebCdpTranslatedRequest translateWebCdpRequest(const QString &route,
                                               const QJsonObject &args,
                                               const QJsonObject &capsRaw);

void translateWebCdpResponse(const QString &route,
                             const QJsonObject &originalArgs,
                             const QJsonValue &computedWriteTarget,
                             agt::spi::BridgeRpcEnvelope &env);

} // namespace agt::bridges::detail
