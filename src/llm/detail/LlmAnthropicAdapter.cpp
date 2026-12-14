// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "LlmAnthropicAdapter.h"
#include "LlmAdapterCommon.h"
#include "llm/ApiUrl.h"

#include <QHash>
#include <QJsonDocument>

namespace llm::detail {
namespace {

QJsonObject anthropicImagePart(const ImageAttachment &att)
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("image")},
        {QStringLiteral("source"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("base64")},
            {QStringLiteral("media_type"), att.mime},
            {QStringLiteral("data"), att.base64}
        }}
    };
}

class AnthropicStreamSession final : public ILlmStreamSession {
public:
    QString processEvent(const QJsonObject &root) override
    {
        const QString type = root.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("message_start") || type == QLatin1String("message_delta")) {
            const QJsonObject usage = (type == QLatin1String("message_start"))
                                          ? root.value(QStringLiteral("message")).toObject().value(QStringLiteral("usage")).toObject()
                                          : root.value(QStringLiteral("usage")).toObject();
            for (auto it = usage.begin(); it != usage.end(); ++it) {
                m_usage[it.key()] = it.value();
            }
        }
        if (isStreamErrorEvent(root, type)) {
            m_error = root;
        }
        const bool hasIndex = root.contains(QStringLiteral("index"));
        const int index = hasIndex ? root.value(QStringLiteral("index")).toInt(-1) : -1;
        if (hasIndex) {
            if (index < 0 || index > 256) return {};
            while (m_items.size() <= index) m_items.append(QJsonObject());
        }
        const QJsonObject delta = root.value(QStringLiteral("delta")).toObject();
        const QString deltaType = delta.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("content_block_start")) {
            if (index < 0 || index >= m_items.size()) return {};
            m_items[index] = root.value(QStringLiteral("content_block"));
        } else if (deltaType == QLatin1String("signature_delta")) {
            if (index < 0 || index >= m_items.size()) return {};
            QJsonObject block = m_items.at(index).toObject();
            block[QStringLiteral("signature")] = block.value(QStringLiteral("signature")).toString()
                                                 + delta.value(QStringLiteral("signature")).toString();
            m_items[index] = block;
        } else if (type == QLatin1String("content_block_delta")) {
            if (index < 0 || index >= m_items.size()) return {};
            const QLatin1String key(deltaType == QLatin1String("text_delta")
                                        ? "text"
                                        : deltaType == QLatin1String("thinking_delta") ? "thinking" : "partial_json");
            const QString text = delta.value(key).toString();
            m_parts[index] += text;
            return deltaType == QLatin1String("text_delta") ? text : QString();
        }
        return {};
    }

    QByteArray finish(const QByteArray &rawBuffer) override
    {
        consumeTrailingSseLine(*this, rawBuffer);
        if (!m_error.isEmpty()) {
            return QJsonDocument(m_error).toJson(QJsonDocument::Compact);
        }
        for (auto it = m_parts.cbegin(); it != m_parts.cend(); ++it) {
            if (it.key() < 0 || it.key() >= m_items.size()) continue;
            QJsonObject item = m_items.at(it.key()).toObject();
            if (item.contains(QStringLiteral("input"))) {
                item[QStringLiteral("input")] = QJsonDocument::fromJson(it.value().toUtf8()).object();
            } else if (item.contains(QStringLiteral("thinking"))) {
                item[QStringLiteral("thinking")] = item.value(QStringLiteral("thinking")).toString() + it.value();
            } else {
                item[QStringLiteral("text")] = item.value(QStringLiteral("text")).toString() + it.value();
            }
            m_items[it.key()] = item;
        }
        QJsonObject body{{QStringLiteral("content"), m_items}};
        if (!m_usage.isEmpty()) body[QStringLiteral("usage")] = m_usage;
        return QJsonDocument(body).toJson(QJsonDocument::Compact);
    }

private:
    QJsonArray m_items;
    QHash<int, QString> m_parts;
    QJsonObject m_usage;
    QJsonObject m_error;
};

} // namespace

ApiFormat LlmAnthropicAdapter::format() const { return ApiFormat::Anthropic; }
QString LlmAnthropicAdapter::key() const { return QStringLiteral("anthropic"); }
QString LlmAnthropicAdapter::defaultVersion() const { return QStringLiteral("/v1"); }

QUrl LlmAnthropicAdapter::endpointUrl(const QString &base, const QString &model, bool stream) const
{
    Q_UNUSED(model);
    Q_UNUSED(stream);
    const QString url = apiUrlEnsureVersion(base, defaultVersion());
    if (url.toLower().endsWith(QLatin1String("/messages"))) return QUrl(url);
    return QUrl(url + QStringLiteral("/messages"));
}

QUrl LlmAnthropicAdapter::listUrl(const QString &base) const
{
    const QString url = modelsUrl(base, defaultVersion());
    return url.isEmpty() ? QUrl() : QUrl(url + QStringLiteral("?limit=1000"));
}

void LlmAnthropicAdapter::applyAuth(QNetworkRequest &request, const QString &key) const
{
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setRawHeader("anthropic-version", "2023-06-01");
    if (!key.isEmpty()) {
        request.setRawHeader("x-api-key", key.toUtf8());
    }
}

QJsonObject LlmAnthropicAdapter::buildBody(const QString &model, const QString &system, const QJsonArray &messages,
                                           const QJsonArray &tools, std::optional<double> temperature, bool stream,
                                           const QString &normalizedEffort, const ModelCapabilities &caps) const
{
    QJsonArray declarations;
    for (const QJsonValue &tool : tools) {
        const QJsonObject function = tool.toObject().value(QStringLiteral("function")).toObject();
        declarations.append(QJsonObject{
            {QStringLiteral("name"), function.value(QStringLiteral("name"))},
            {QStringLiteral("description"), function.value(QStringLiteral("description"))},
            {QStringLiteral("input_schema"), function.value(QStringLiteral("parameters")).toObject()}
        });
    }

    QJsonArray turns;
    for (const QJsonValue &value : messages) {
        QJsonObject message = value.toObject();
        const QString role = message.value(QStringLiteral("role")).toString();
        const QString content = message.value(QStringLiteral("content")).toString();
        const QJsonArray calls = message.value(QStringLiteral("tool_calls")).toArray();
        const QList<ImageAttachment> imgs = extractImages(message);
        const bool native = (role == QLatin1String("assistant") && message.contains(QStringLiteral("_native")));

        QJsonArray items;
        if (native) {
            items = message.value(QStringLiteral("_native")).toArray();
        } else {
            for (const QJsonValue &callValue : calls) {
                const QJsonObject call = callValue.toObject();
                const QJsonObject function = call.value(QStringLiteral("function")).toObject();
                items.append(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("tool_use")},
                    {QStringLiteral("id"), call.value(QStringLiteral("id"))},
                    {QStringLiteral("name"), function.value(QStringLiteral("name"))},
                    {QStringLiteral("input"), jsonValue(function.value(QStringLiteral("arguments")).toString()).toObject()}
                });
            }
        }

        if (role == QLatin1String("tool")) {
            QJsonValue resultContent = content;
            if (!imgs.isEmpty()) {
                QJsonArray outParts{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                {QStringLiteral("text"), content}}};
                for (const ImageAttachment &att : imgs) outParts.append(anthropicImagePart(att));
                resultContent = outParts;
            }
            QJsonObject result{
                {QStringLiteral("type"), QStringLiteral("tool_result")},
                {QStringLiteral("tool_use_id"), message.value(QStringLiteral("tool_call_id"))},
                {QStringLiteral("content"), resultContent}
            };
            if (message.value(QStringLiteral("is_error")).toBool()) result[QStringLiteral("is_error")] = true;
            items.append(result);
        } else if (!native) {
            if (!content.isEmpty()) {
                items.prepend(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                          {QStringLiteral("text"), content}});
            }
            for (const ImageAttachment &att : imgs) items.append(anthropicImagePart(att));
        }

        const QString turnRole = (role != QLatin1String("assistant"))
                                     ? QStringLiteral("user")
                                     : QStringLiteral("assistant");
        mergeAdjacentTurn(turns, turnRole, "content", items);
    }

    int maxTokens = 8192;
    bool omitTemperature = false;
    QJsonObject thinking;
    std::optional<QString> outputEffort;

    if (normalizedEffort == QLatin1String("none")) {
        thinking = QJsonObject{{QStringLiteral("type"), QStringLiteral("disabled")}};
    } else if (normalizedEffort != QLatin1String("default")) {
        omitTemperature = caps.omitTemperatureWhenThinking;
        const QString mappedEffort = (normalizedEffort == QLatin1String("minimal"))
                                         ? QStringLiteral("low")
                                         : normalizedEffort;
        if (normalizedEffort == QLatin1String("xhigh") || normalizedEffort == QLatin1String("max")) maxTokens = 49152;
        else if (normalizedEffort == QLatin1String("high")) maxTokens = 32768;
        else maxTokens = 16384;

        if (caps.anthropicThinkingMode == AnthropicThinkingMode::Adaptive) {
            thinking = QJsonObject{{QStringLiteral("type"), QStringLiteral("adaptive")},
                                   {QStringLiteral("display"), QStringLiteral("summarized")}};
            if ((caps.anthropicCapXHighToHigh && mappedEffort == QLatin1String("xhigh"))
                || (caps.anthropicCapMaxToHigh && mappedEffort == QLatin1String("max"))) {
                outputEffort = QStringLiteral("high");
            } else {
                outputEffort = mappedEffort;
            }
        } else {
            int budget = 1024;
            if (normalizedEffort == QLatin1String("low")) budget = 2048;
            else if (normalizedEffort == QLatin1String("medium")) budget = 8192;
            else if (normalizedEffort == QLatin1String("high")) budget = 24576;
            else if (normalizedEffort == QLatin1String("xhigh") || normalizedEffort == QLatin1String("max")) budget = 32768;
            thinking = QJsonObject{{QStringLiteral("type"), QStringLiteral("enabled")},
                                   {QStringLiteral("budget_tokens"), budget}};
            if (caps.anthropicThinkingMode == AnthropicThinkingMode::LegacyBudgetEffort) {
                if ((caps.anthropicCapXHighToHigh && mappedEffort == QLatin1String("xhigh"))
                    || (caps.anthropicCapMaxToHigh && mappedEffort == QLatin1String("max"))) {
                    outputEffort = QStringLiteral("high");
                } else {
                    outputEffort = mappedEffort;
                }
            }
        }
    }

    QJsonObject body{{QStringLiteral("model"), model},
                     {QStringLiteral("max_tokens"), maxTokens},
                     {QStringLiteral("messages"), turns}};
    if (!system.isEmpty()) body[QStringLiteral("system")] = system;
    if (!declarations.isEmpty()) body[QStringLiteral("tools")] = declarations;
    if (!thinking.isEmpty()) body[QStringLiteral("thinking")] = thinking;
    if (outputEffort) body[QStringLiteral("output_config")] = QJsonObject{{QStringLiteral("effort"), *outputEffort}};
    if (temperature && !omitTemperature) body[QStringLiteral("temperature")] = *temperature;
    if (stream) body[QStringLiteral("stream")] = true;
    return body;
}

Result LlmAnthropicAdapter::parseResponse(const QByteArray &body) const
{
    Result result;
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    const QJsonValue native = root.value(QStringLiteral("content"));
    if (!native.isArray()) return result;

    QStringList texts;
    QStringList thoughts;
    for (const QJsonValue &value : native.toArray()) {
        const QJsonObject item = value.toObject();
        const QString type = item.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("text")) {
            texts << item.value(QStringLiteral("text")).toString();
        } else if (type == QLatin1String("thinking")) {
            thoughts << item.value(QStringLiteral("thinking")).toString();
        } else if (type == QLatin1String("tool_use")) {
            result.toolCalls.append({
                item.value(QStringLiteral("id")).toString(),
                item.value(QStringLiteral("name")).toString(),
                QString::fromUtf8(QJsonDocument(item.value(QStringLiteral("input")).toObject()).toJson(QJsonDocument::Compact))
            });
        }
    }

    result.text = texts.join(QString());
    result.reasoning = thoughts.join(QStringLiteral("\n\n"));
    result.message = {
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), result.text},
        {QStringLiteral("_native"), native}
    };
    const QJsonArray calls = buildCanonicalToolCalls(result.toolCalls);
    if (!calls.isEmpty()) result.message[QStringLiteral("tool_calls")] = calls;
    result.usageTokens = sumUsageTokens(
        root, "usage", {"input_tokens", "cache_read_input_tokens", "cache_creation_input_tokens", "output_tokens"});
    result.ok = true;
    applyInlineThinkSplit(result);
    return result;
}

QStringList LlmAnthropicAdapter::parseModelIds(const QByteArray &body) const
{
    return parseStandardModelIds(body);
}

std::unique_ptr<ILlmStreamSession> LlmAnthropicAdapter::createStreamSession() const
{
    return std::make_unique<AnthropicStreamSession>();
}

} // namespace llm::detail
