// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "llm/LlmApi.h"
#include "llm/ModelCapabilityTable.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <memory>
#include <optional>

namespace llm {

// Per-request SSE streaming state machine owned by SseAccumulator.
class ILlmStreamSession {
public:
    virtual ~ILlmStreamSession() = default;
    // Processes one parsed JSON SSE event payload; returns newly arrived display text.
    virtual QString processEvent(const QJsonObject &root) = 0;
    // Finalizes the stream (consuming any trailing buffered bytes) into a non-streaming response body.
    virtual QByteArray finish(const QByteArray &rawBuffer = {}) = 0;
};

// Stateless protocol strategy for one LLM wire format (Chat, Responses, Anthropic, Gemini).
class ILlmProtocolAdapter {
public:
    virtual ~ILlmProtocolAdapter() = default;
    virtual ApiFormat format() const = 0;
    virtual QString key() const = 0;
    virtual QString defaultVersion() const = 0;
    virtual QUrl endpointUrl(const QString &base, const QString &model, bool stream) const = 0;
    virtual QUrl listUrl(const QString &base) const = 0;
    virtual void applyAuth(QNetworkRequest &request, const QString &key) const = 0;
    virtual QJsonObject buildBody(const QString &model, const QString &system, const QJsonArray &messages,
                                  const QJsonArray &tools, std::optional<double> temperature, bool stream,
                                  const QString &normalizedEffort, const ModelCapabilities &caps) const = 0;
    virtual Result parseResponse(const QByteArray &body) const = 0;
    virtual QStringList parseModelIds(const QByteArray &body) const = 0;
    virtual std::unique_ptr<ILlmStreamSession> createStreamSession() const = 0;
};

} // namespace llm
