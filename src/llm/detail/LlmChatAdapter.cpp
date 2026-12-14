// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "LlmChatAdapter.h"
#include "LlmAdapterCommon.h"
#include "llm/ApiUrl.h"

#include <QHash>
#include <QJsonDocument>

namespace llm::detail {
namespace {

QJsonObject openAiImageUrlPart(const ImageAttachment &att)
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("image_url")},
        {QStringLiteral("image_url"), QJsonObject{
            {QStringLiteral("url"), QStringLiteral("data:%1;base64,%2").arg(att.mime, att.base64)},
            {QStringLiteral("detail"), QStringLiteral("high")}
        }}
    };
}

class ChatStreamSession final : public ILlmStreamSession {
public:
    QString processEvent(const QJsonObject &root) override
    {
        const QString type = root.value(QStringLiteral("type")).toString();
        if (root.value(QStringLiteral("usage")).isObject()) {
            m_usage = root.value(QStringLiteral("usage")).toObject();
        }
        if (isStreamErrorEvent(root, type)) {
            m_error = root;
        }
        const QJsonObject delta = root.value(QStringLiteral("choices")).toArray()
                                      .at(0).toObject()
                                      .value(QStringLiteral("delta")).toObject();
        m_reasoning += delta.value(delta.contains(QStringLiteral("reasoning_content"))
                                       ? QStringLiteral("reasoning_content")
                                       : QStringLiteral("reasoning")).toString();
        for (const QJsonValue &value : delta.value(QStringLiteral("tool_calls")).toArray()) {
            const QJsonObject call = value.toObject();
            const QJsonObject function = call.value(QStringLiteral("function")).toObject();
            const int index = call.contains(QStringLiteral("index"))
                                  ? call.value(QStringLiteral("index")).toInt(-1)
                                  : int(m_items.size());
            if (index < 0 || index > 256) continue;
            while (m_items.size() <= index) {
                m_items.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("function")}});
            }
            QJsonObject item = m_items.at(index).toObject();
            if (!call.value(QStringLiteral("id")).toString().isEmpty()) {
                item[QStringLiteral("id")] = call.value(QStringLiteral("id"));
            }
            if (!function.value(QStringLiteral("name")).toString().isEmpty()) {
                item[QStringLiteral("name")] = function.value(QStringLiteral("name"));
            }
            m_items[index] = item;
            m_parts[index] += function.value(QStringLiteral("arguments")).toString();
        }
        const QString text = delta.value(QStringLiteral("content")).toString();
        m_text += text;
        return text;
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
            item[QStringLiteral("function")] = QJsonObject{
                {QStringLiteral("name"), item.take(QStringLiteral("name"))},
                {QStringLiteral("arguments"), it.value()}
            };
            m_items[it.key()] = item;
        }
        QJsonObject message{{QStringLiteral("role"), QStringLiteral("assistant")},
                            {QStringLiteral("content"), m_text}};
        if (!m_reasoning.isEmpty()) message[QStringLiteral("reasoning_content")] = m_reasoning;
        if (!m_items.isEmpty()) message[QStringLiteral("tool_calls")] = m_items;
        QJsonObject body{{QStringLiteral("choices"), QJsonArray{QJsonObject{{QStringLiteral("message"), message}}}}};
        if (!m_usage.isEmpty()) body[QStringLiteral("usage")] = m_usage;
        return QJsonDocument(body).toJson(QJsonDocument::Compact);
    }

private:
    QString m_text;
    QString m_reasoning;
    QJsonArray m_items;
    QHash<int, QString> m_parts;
    QJsonObject m_usage;
    QJsonObject m_error;
};

} // namespace

ApiFormat LlmChatAdapter::format() const { return ApiFormat::Chat; }
QString LlmChatAdapter::key() const { return QStringLiteral("chat"); }
QString LlmChatAdapter::defaultVersion() const { return QStringLiteral("/v1"); }

QUrl LlmChatAdapter::endpointUrl(const QString &base, const QString &model, bool stream) const
{
    Q_UNUSED(model);
    Q_UNUSED(stream);
    return QUrl(chatCompletionsUrl(base));
}

QUrl LlmChatAdapter::listUrl(const QString &base) const
{
    const QString url = modelsUrl(base, defaultVersion());
    return url.isEmpty() ? QUrl() : QUrl(url);
}

void LlmChatAdapter::applyAuth(QNetworkRequest &request, const QString &key) const
{
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!key.isEmpty()) {
        request.setRawHeader("Authorization", ("Bearer " + key).toUtf8());
    }
}

QJsonObject LlmChatAdapter::buildBody(const QString &model, const QString &system, const QJsonArray &messages,
                                      const QJsonArray &tools, std::optional<double> temperature, bool stream,
                                      const QString &normalizedEffort, const ModelCapabilities &caps) const
{
    Q_UNUSED(caps);
    QJsonArray all;
    if (!system.isEmpty()) {
        all.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                               {QStringLiteral("content"), system}});
    }
    QList<ImageAttachment> pendingImages;
    const auto flushImages = [&all, &pendingImages]() {
        if (pendingImages.isEmpty()) return;
        QJsonArray parts{QJsonObject{
            {QStringLiteral("type"), QStringLiteral("text")},
            {QStringLiteral("text"), QStringLiteral("[Game screenshot attached from capture_game_screenshot]")}
        }};
        for (const ImageAttachment &att : pendingImages) {
            if (!att.base64.isEmpty()) parts.append(openAiImageUrlPart(att));
        }
        if (parts.size() > 1) {
            all.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                   {QStringLiteral("content"), parts}});
        }
        pendingImages.clear();
    };

    for (const QJsonValue &value : messages) {
        QJsonObject message = value.toObject();
        const QString role = message.value(QStringLiteral("role")).toString();
        const bool isTool = (role == QLatin1String("tool"));
        if (!isTool) flushImages();
        const QList<ImageAttachment> imgs = extractImages(message);
        if (isTool) {
            for (const ImageAttachment &att : imgs) pendingImages.append(att);
        } else if (role == QLatin1String("user") && !imgs.isEmpty()) {
            QJsonArray parts;
            if (message.value(QStringLiteral("content")).isArray()) {
                parts = message.value(QStringLiteral("content")).toArray();
            } else {
                const QString text = message.value(QStringLiteral("content")).toString();
                if (!text.isEmpty()) {
                    parts.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                             {QStringLiteral("text"), text}});
                }
            }
            for (const ImageAttachment &att : imgs) parts.append(openAiImageUrlPart(att));
            message[QStringLiteral("content")] = parts;
        }
        message.remove(QStringLiteral("_native"));
        message.remove(QStringLiteral("is_error"));
        all.append(message);
    }
    flushImages();

    QJsonObject body{{QStringLiteral("model"), model}, {QStringLiteral("messages"), all}};
    if (!tools.isEmpty()) body[QStringLiteral("tools")] = tools;
    if (temperature) body[QStringLiteral("temperature")] = *temperature;
    if (stream) body[QStringLiteral("stream")] = true;
    if (normalizedEffort != QLatin1String("default")) body[QStringLiteral("reasoning_effort")] = normalizedEffort;
    return body;
}

Result LlmChatAdapter::parseResponse(const QByteArray &body) const
{
    Result result;
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty()) return result;
    result.message = choices.first().toObject().value(QStringLiteral("message")).toObject();
    result.text = result.message.value(QStringLiteral("content")).toString();
    result.reasoning = result.message.value(QStringLiteral("reasoning_content")).toString();
    if (result.reasoning.isEmpty()) {
        result.reasoning = result.message.value(QStringLiteral("reasoning")).toString();
    }
    for (const QJsonValue &value : result.message.value(QStringLiteral("tool_calls")).toArray()) {
        const QJsonObject call = value.toObject();
        const QJsonObject function = call.value(QStringLiteral("function")).toObject();
        result.toolCalls.append({
            call.value(QStringLiteral("id")).toString(),
            function.value(QStringLiteral("name")).toString(),
            function.value(QStringLiteral("arguments")).toString()
        });
    }
    result.usageTokens = sumUsageTokens(root, "usage", {"prompt_tokens", "completion_tokens"});
    result.ok = true;
    applyInlineThinkSplit(result);
    return result;
}

QStringList LlmChatAdapter::parseModelIds(const QByteArray &body) const
{
    return parseStandardModelIds(body);
}

std::unique_ptr<ILlmStreamSession> LlmChatAdapter::createStreamSession() const
{
    return std::make_unique<ChatStreamSession>();
}

} // namespace llm::detail
