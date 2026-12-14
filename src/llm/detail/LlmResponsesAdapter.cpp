// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "LlmResponsesAdapter.h"
#include "LlmAdapterCommon.h"
#include "llm/ApiUrl.h"

#include <QHash>
#include <QJsonDocument>
#include <QMap>

namespace llm::detail {
namespace {

QJsonObject responsesInputImagePart(const ImageAttachment &att, const QString &detail)
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("input_image")},
        {QStringLiteral("image_url"), QStringLiteral("data:%1;base64,%2").arg(att.mime, att.base64)},
        {QStringLiteral("detail"), detail}
    };
}

class ResponsesStreamSession final : public ILlmStreamSession {
public:
    QString processEvent(const QJsonObject &root) override
    {
        const QString type = root.value(QStringLiteral("type")).toString();
        if (isStreamErrorEvent(root, type)) {
            m_error = root;
        }
        if (type == QLatin1String("response.output_text.delta")) {
            const QString delta = root.value(QStringLiteral("delta")).toString();
            m_text += delta;
            return delta;
        }
        if (type == QLatin1String("response.output_item.added")) {
            const int idx = root.contains(QStringLiteral("output_index"))
                                ? root.value(QStringLiteral("output_index")).toInt(-1)
                                : -1;
            const QJsonObject item = root.value(QStringLiteral("item")).toObject();
            if (idx >= 0 && idx <= 256 && item.value(QStringLiteral("type")).toString() == QLatin1String("function_call")) {
                m_partialOutputItems.insert(idx, item);
            }
        } else if (type == QLatin1String("response.function_call_arguments.delta")) {
            const int idx = root.contains(QStringLiteral("output_index"))
                                ? root.value(QStringLiteral("output_index")).toInt(-1)
                                : -1;
            if (idx >= 0 && idx <= 256) {
                m_parts[idx] += root.value(QStringLiteral("delta")).toString();
            }
        } else if (type == QLatin1String("response.function_call_arguments.done")) {
            const int idx = root.contains(QStringLiteral("output_index"))
                                ? root.value(QStringLiteral("output_index")).toInt(-1)
                                : -1;
            if (idx >= 0 && idx <= 256) {
                m_parts[idx] = root.value(QStringLiteral("arguments")).toString();
            }
        } else if (type == QLatin1String("response.output_item.done")) {
            m_items.append(root.value(QStringLiteral("item")));
            if (root.contains(QStringLiteral("output_index"))) {
                const int idx = root.value(QStringLiteral("output_index")).toInt(-1);
                m_partialOutputItems.remove(idx);
                m_parts.remove(idx);
            }
        } else if (type == QLatin1String("response.completed") || type == QLatin1String("response.incomplete")) {
            m_response = root.value(QStringLiteral("response")).toObject();
        }
        return {};
    }

    QByteArray finish(const QByteArray &rawBuffer) override
    {
        consumeTrailingSseLine(*this, rawBuffer);
        if (!m_error.isEmpty()) {
            return QJsonDocument(m_error).toJson(QJsonDocument::Compact);
        }
        QJsonObject body = m_response;
        if (body.value(QStringLiteral("output")).toArray().isEmpty()) {
            QJsonArray output = m_items;
            bool hasDoneMessage = false;
            for (const QJsonValue &v : output) {
                if (v.toObject().value(QStringLiteral("type")).toString() == QLatin1String("message")) {
                    hasDoneMessage = true;
                    break;
                }
            }
            if (!hasDoneMessage && !m_text.isEmpty()) {
                output.prepend(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("message")},
                    {QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QJsonArray{QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("output_text")},
                        {QStringLiteral("text"), m_text}
                    }}}
                });
            }
            for (auto it = m_partialOutputItems.cbegin(); it != m_partialOutputItems.cend(); ++it) {
                QJsonObject item = it.value();
                if (m_parts.contains(it.key())) item[QStringLiteral("arguments")] = m_parts.value(it.key());
                output.append(item);
            }
            body[QStringLiteral("output")] = output;
        }
        return QJsonDocument(body).toJson(QJsonDocument::Compact);
    }

private:
    QString m_text;
    QJsonArray m_items;
    QHash<int, QString> m_parts;
    QMap<int, QJsonObject> m_partialOutputItems;
    QJsonObject m_response;
    QJsonObject m_error;
};

} // namespace

ApiFormat LlmResponsesAdapter::format() const { return ApiFormat::Responses; }
QString LlmResponsesAdapter::key() const { return QStringLiteral("responses"); }
QString LlmResponsesAdapter::defaultVersion() const { return QStringLiteral("/v1"); }

QUrl LlmResponsesAdapter::endpointUrl(const QString &base, const QString &model, bool stream) const
{
    Q_UNUSED(model);
    Q_UNUSED(stream);
    const QString url = apiUrlEnsureVersion(base, defaultVersion());
    if (url.toLower().endsWith(QLatin1String("/responses"))) return QUrl(url);
    return QUrl(url + QStringLiteral("/responses"));
}

QUrl LlmResponsesAdapter::listUrl(const QString &base) const
{
    const QString url = modelsUrl(base, defaultVersion());
    return url.isEmpty() ? QUrl() : QUrl(url);
}

void LlmResponsesAdapter::applyAuth(QNetworkRequest &request, const QString &key) const
{
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!key.isEmpty()) {
        request.setRawHeader("Authorization", ("Bearer " + key).toUtf8());
    }
}

QJsonObject LlmResponsesAdapter::buildBody(const QString &model, const QString &system, const QJsonArray &messages,
                                           const QJsonArray &tools, std::optional<double> temperature, bool stream,
                                           const QString &normalizedEffort, const ModelCapabilities &caps) const
{
    Q_UNUSED(caps);
    QJsonArray declarations;
    for (const QJsonValue &tool : tools) {
        const QJsonObject function = tool.toObject().value(QStringLiteral("function")).toObject();
        declarations.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("name"), function.value(QStringLiteral("name"))},
            {QStringLiteral("description"), function.value(QStringLiteral("description"))},
            {QStringLiteral("parameters"), function.value(QStringLiteral("parameters")).toObject()}
        });
    }

    QJsonArray turns;
    for (const QJsonValue &value : messages) {
        QJsonObject message = value.toObject();
        const QString role = message.value(QStringLiteral("role")).toString();
        const QString content = message.value(QStringLiteral("content")).toString();
        const QJsonArray calls = message.value(QStringLiteral("tool_calls")).toArray();
        const QList<ImageAttachment> imgs = extractImages(message);
        const bool hasImage = !imgs.isEmpty();
        const bool native = (role == QLatin1String("assistant") && message.contains(QStringLiteral("_native")));

        QJsonArray items;
        if (native) {
            items = message.value(QStringLiteral("_native")).toArray();
        } else {
            for (const QJsonValue &callValue : calls) {
                const QJsonObject call = callValue.toObject();
                const QJsonObject function = call.value(QStringLiteral("function")).toObject();
                items.append(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("function_call")},
                    {QStringLiteral("call_id"), call.value(QStringLiteral("id"))},
                    {QStringLiteral("name"), function.value(QStringLiteral("name"))},
                    {QStringLiteral("arguments"), function.value(QStringLiteral("arguments"))}
                });
            }
        }

        if (role == QLatin1String("tool")) {
            QJsonValue output = content;
            if (hasImage) {
                QJsonArray outParts{QJsonObject{{QStringLiteral("type"), QStringLiteral("input_text")},
                                                {QStringLiteral("text"), content}}};
                for (const ImageAttachment &att : imgs) {
                    outParts.append(responsesInputImagePart(att, QStringLiteral("auto")));
                }
                output = outParts;
            }
            turns.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("function_call_output")},
                {QStringLiteral("call_id"), message.value(QStringLiteral("tool_call_id"))},
                {QStringLiteral("output"), output}
            });
        } else if (!native && hasImage) {
            QJsonArray outParts;
            if (!content.isEmpty()) {
                outParts.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("input_text")},
                                            {QStringLiteral("text"), content}});
            }
            for (const ImageAttachment &att : imgs) {
                outParts.append(responsesInputImagePart(att, QStringLiteral("high")));
            }
            turns.append(QJsonObject{{QStringLiteral("role"), role}, {QStringLiteral("content"), outParts}});
        } else if (!native && (!content.isEmpty() || calls.isEmpty())) {
            turns.append(QJsonObject{{QStringLiteral("role"), role}, {QStringLiteral("content"), content}});
        }
        for (const QJsonValue &item : items) turns.append(item);
    }

    QJsonObject body{{QStringLiteral("model"), model}, {QStringLiteral("input"), turns}};
    if (!system.isEmpty()) body[QStringLiteral("instructions")] = system;
    if (!declarations.isEmpty()) body[QStringLiteral("tools")] = declarations;
    if (normalizedEffort != QLatin1String("default")) {
        body[QStringLiteral("reasoning")] = QJsonObject{{QStringLiteral("effort"), normalizedEffort}};
    }
    if (temperature) body[QStringLiteral("temperature")] = *temperature;
    if (stream) body[QStringLiteral("stream")] = true;
    return body;
}

Result LlmResponsesAdapter::parseResponse(const QByteArray &body) const
{
    Result result;
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    const QJsonValue native = root.value(QStringLiteral("output"));
    if (!native.isArray()) return result;

    QStringList texts;
    QStringList thoughts;
    for (const QJsonValue &value : native.toArray()) {
        const QJsonObject item = value.toObject();
        const QString type = item.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("message")) {
            for (const QJsonValue &part : item.value(QStringLiteral("content")).toArray()) {
                const QJsonObject pObj = part.toObject();
                const QString partType = pObj.value(QStringLiteral("type")).toString();
                if (partType == QLatin1String("output_text")) texts << pObj.value(QStringLiteral("text")).toString();
                else if (partType == QLatin1String("refusal")) texts << pObj.value(QStringLiteral("refusal")).toString();
            }
        } else if (type == QLatin1String("reasoning")) {
            for (const QJsonValue &part : item.value(QStringLiteral("summary")).toArray()) {
                thoughts << part.toObject().value(QStringLiteral("text")).toString();
            }
        } else if (type == QLatin1String("function_call")) {
            result.toolCalls.append({
                item.value(QStringLiteral("call_id")).toString(),
                item.value(QStringLiteral("name")).toString(),
                item.value(QStringLiteral("arguments")).toString()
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
    result.usageTokens = sumUsageTokens(root, "usage", {"input_tokens", "output_tokens"});
    result.ok = true;
    applyInlineThinkSplit(result);
    return result;
}

QStringList LlmResponsesAdapter::parseModelIds(const QByteArray &body) const
{
    return parseStandardModelIds(body);
}

std::unique_ptr<ILlmStreamSession> LlmResponsesAdapter::createStreamSession() const
{
    return std::make_unique<ResponsesStreamSession>();
}

} // namespace llm::detail
