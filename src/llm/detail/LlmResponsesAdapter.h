// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "llm/ILlmProtocolAdapter.h"

namespace llm::detail {

class LlmResponsesAdapter final : public ILlmProtocolAdapter {
public:
    ApiFormat format() const override;
    QString key() const override;
    QString defaultVersion() const override;
    QUrl endpointUrl(const QString &base, const QString &model, bool stream) const override;
    QUrl listUrl(const QString &base) const override;
    void applyAuth(QNetworkRequest &request, const QString &key) const override;
    QJsonObject buildBody(const QString &model, const QString &system, const QJsonArray &messages,
                          const QJsonArray &tools, std::optional<double> temperature, bool stream,
                          const QString &normalizedEffort, const ModelCapabilities &caps) const override;
    Result parseResponse(const QByteArray &body) const override;
    QStringList parseModelIds(const QByteArray &body) const override;
    std::unique_ptr<ILlmStreamSession> createStreamSession() const override;
};

} // namespace llm::detail
