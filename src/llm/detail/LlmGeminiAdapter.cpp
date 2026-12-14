// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "LlmGeminiAdapter.h"
#include "LlmAdapterCommon.h"
#include "llm/ApiUrl.h"

#include <QHash>
#include <QJsonDocument>

namespace llm::detail {
namespace {

QJsonObject geminiInlineDataPart(const ImageAttachment &att)
{
    return QJsonObject{
        {QStringLiteral("inlineData"), QJsonObject{
            {QStringLiteral("mimeType"), att.mime},
            {QStringLiteral("data"), att.base64}
        }}
    };
}

bool isPlainGeminiTextPart(const QJsonObject &part)
{
    return part.contains(QStringLiteral("text"))
        && !part.contains(QStringLiteral("thought"))
        && !part.contains(QStringLiteral("thoughtSignature"));
}

class GeminiStreamSession final : public ILlmStreamSession {
public:
    QString processEvent(const QJsonObject &root) override
    {
        const QString type = root.value(QStringLiteral("type")).toString();
        if (root.value(QStringLiteral("usageMetadata")).isObject()) {
            m_usage = root.value(QStringLiteral("usageMetadata")).toObject();
        }
        if (isStreamErrorEvent(root, type)) {
            m_error = root;
        }
        QString text;
        const QJsonArray parts = root.value(QStringLiteral("candidates")).toArray()
                                     .at(0).toObject()
                                     .value(QStringLiteral("content")).toObject()
                                     .value(QStringLiteral("parts")).toArray();
        for (const QJsonValue &value : parts) {
            const QJsonObject part = value.toObject();
            if (!isPlainGeminiTextPart(part) || m_items.isEmpty() || !isPlainGeminiTextPart(m_items.last().toObject())) {
                m_items.append(part);
            }
            if (isPlainGeminiTextPart(part)) {
                m_parts[int(m_items.size()) - 1] += part.value(QStringLiteral("text")).toString();
            }
            if (!part.value(QStringLiteral("thought")).toBool()) {
                text += part.value(QStringLiteral("text")).toString();
            }
        }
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
            item[QStringLiteral("text")] = it.value();
            m_items[it.key()] = item;
        }
        QJsonObject body{
            {QStringLiteral("candidates"), QJsonArray{QJsonObject{
                {QStringLiteral("content"), QJsonObject{
                    {QStringLiteral("role"), QStringLiteral("model")},
                    {QStringLiteral("parts"), m_items}
                }}
            }}}
        };
        if (!m_usage.isEmpty()) body[QStringLiteral("usageMetadata")] = m_usage;
        return QJsonDocument(body).toJson(QJsonDocument::Compact);
    }

private:
    QJsonArray m_items;
    QHash<int, QString> m_parts;
    QJsonObject m_usage;
    QJsonObject m_error;
};

} // namespace

ApiFormat LlmGeminiAdapter::format() const { return ApiFormat::Gemini; }
QString LlmGeminiAdapter::key() const { return QStringLiteral("gemini"); }
QString LlmGeminiAdapter::defaultVersion() const { return QStringLiteral("/v1beta"); }

QUrl LlmGeminiAdapter::endpointUrl(const QString &base, const QString &model, bool stream) const
{
    const QString url = apiUrlEnsureVersion(base, defaultVersion());
    const QString lower = url.toLower();
    if (lower.contains(QLatin1String(":generatecontent")) || lower.contains(QLatin1String(":streamgeneratecontent"))) {
        return QUrl(url);
    }
    const QString id = model.startsWith(QLatin1String("models/")) ? model.mid(7) : model;
    return QUrl(url + QStringLiteral("/models/") + id
                + (stream ? QStringLiteral(":streamGenerateContent?alt=sse") : QStringLiteral(":generateContent")));
}

QUrl LlmGeminiAdapter::listUrl(const QString &base) const
{
    const QString url = modelsUrl(base, defaultVersion());
    return url.isEmpty() ? QUrl() : QUrl(url + QStringLiteral("?pageSize=1000"));
}

void LlmGeminiAdapter::applyAuth(QNetworkRequest &request, const QString &key) const
{
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!key.isEmpty()) {
        request.setRawHeader("x-goog-api-key", key.toUtf8());
    }
}

QJsonObject LlmGeminiAdapter::buildBody(const QString &model, const QString &system, const QJsonArray &messages,
                                        const QJsonArray &tools, std::optional<double> temperature, bool stream,
                                        const QString &normalizedEffort, const ModelCapabilities &caps) const
{
    Q_UNUSED(model);
    Q_UNUSED(stream);
    QJsonArray declarations;
    for (const QJsonValue &tool : tools) {
        const QJsonObject function = tool.toObject().value(QStringLiteral("function")).toObject();
        const QJsonObject parameters = function.value(QStringLiteral("parameters")).toObject();
        QJsonObject declaration{
            {QStringLiteral("name"), function.value(QStringLiteral("name"))},
            {QStringLiteral("description"), function.value(QStringLiteral("description"))}
        };
        // Empty-properties tools omit parameter schema; non-empty schemas use parametersJsonSchema to allow free-form objects.
        if (!parameters.value(QStringLiteral("properties")).toObject().isEmpty()) {
            declaration[caps.geminiUseJsonSchema ? QStringLiteral("parametersJsonSchema") : QStringLiteral("parameters")] = parameters;
        }
        declarations.append(declaration);
    }

    QJsonArray turns;
    QHash<QString, QString> callNames;
    for (const QJsonValue &value : messages) {
        QJsonObject message = value.toObject();
        const QString role = message.value(QStringLiteral("role")).toString();
        const QString content = message.value(QStringLiteral("content")).toString();
        const QJsonArray calls = message.value(QStringLiteral("tool_calls")).toArray();
        const QList<ImageAttachment> imgs = extractImages(message);
        const bool native = (role == QLatin1String("assistant") && message.contains(QStringLiteral("_native")));

        QJsonArray items;
        if (native) items = message.value(QStringLiteral("_native")).toArray();
        for (const QJsonValue &callValue : calls) {
            const QJsonObject call = callValue.toObject();
            const QJsonObject function = call.value(QStringLiteral("function")).toObject();
            callNames.insert(call.value(QStringLiteral("id")).toString(),
                             function.value(QStringLiteral("name")).toString());
            if (native) continue;
            items.append(QJsonObject{
                {QStringLiteral("functionCall"), QJsonObject{
                    {QStringLiteral("name"), function.value(QStringLiteral("name"))},
                    {QStringLiteral("args"), jsonValue(function.value(QStringLiteral("arguments")).toString()).toObject()}
                }}
            });
        }

        if (role == QLatin1String("tool")) {
            const QString id = message.value(QStringLiteral("tool_call_id")).toString();
            const bool error = message.value(QStringLiteral("is_error")).toBool();
            QJsonObject functionResponse{
                {QStringLiteral("name"), callNames.value(id)},
                {QStringLiteral("response"), QJsonObject{{error ? QStringLiteral("error") : QStringLiteral("result"), jsonValue(content)}}}
            };
            if (!id.startsWith(QLatin1String("gemini-"))) functionResponse[QStringLiteral("id")] = id;
            items.append(QJsonObject{{QStringLiteral("functionResponse"), functionResponse}});
            for (const ImageAttachment &att : imgs) items.append(geminiInlineDataPart(att));
        } else if (!native) {
            if (!content.isEmpty()) {
                items.prepend(QJsonObject{{QStringLiteral("text"), content}});
            }
            for (const ImageAttachment &att : imgs) items.append(geminiInlineDataPart(att));
        }

        const QString turnRole = (role != QLatin1String("assistant"))
                                     ? QStringLiteral("user")
                                     : QStringLiteral("model");
        mergeAdjacentTurn(turns, turnRole, "parts", items);
    }

    QJsonObject body{{QStringLiteral("contents"), turns}};
    if (!system.isEmpty()) {
        body[QStringLiteral("systemInstruction")] = QJsonObject{
            {QStringLiteral("parts"), QJsonArray{QJsonObject{{QStringLiteral("text"), system}}}}
        };
    }
    if (!declarations.isEmpty()) {
        body[QStringLiteral("tools")] = QJsonArray{QJsonObject{{QStringLiteral("functionDeclarations"), declarations}}};
    }

    QJsonObject genConfig;
    if (temperature) genConfig[QStringLiteral("temperature")] = *temperature;
    if (normalizedEffort != QLatin1String("default")) {
        QJsonObject thinking;
        if (caps.geminiThinkingMode == GeminiThinkingMode::Budget) {
            int budget = caps.geminiBudgetFloor;
            if (normalizedEffort == QLatin1String("minimal")) budget = 1024;
            else if (normalizedEffort == QLatin1String("low")) budget = 2048;
            else if (normalizedEffort == QLatin1String("medium")) budget = 8192;
            else if (normalizedEffort != QLatin1String("none")) budget = 24576;
            thinking[QStringLiteral("thinkingBudget")] = budget;
        } else {
            QString level = QStringLiteral("HIGH");
            if (normalizedEffort == QLatin1String("none") || normalizedEffort == QLatin1String("minimal")) {
                level = caps.geminiSupportsMinimalLevel ? QStringLiteral("MINIMAL") : QStringLiteral("LOW");
            } else if (normalizedEffort == QLatin1String("low")) {
                level = QStringLiteral("LOW");
            } else if (normalizedEffort == QLatin1String("medium")) {
                level = caps.geminiMediumMapsToHigh ? QStringLiteral("HIGH") : QStringLiteral("MEDIUM");
            } else if ((normalizedEffort == QLatin1String("xhigh") || normalizedEffort == QLatin1String("max"))
                       && caps.supportsXHighLevel) {
                level = QStringLiteral("XHIGH");
            }
            thinking[QStringLiteral("thinkingLevel")] = level;
        }
        if (normalizedEffort != QLatin1String("none")) thinking[QStringLiteral("includeThoughts")] = true;
        genConfig[QStringLiteral("thinkingConfig")] = thinking;
    }
    if (!genConfig.isEmpty()) body[QStringLiteral("generationConfig")] = genConfig;
    return body;
}

Result LlmGeminiAdapter::parseResponse(const QByteArray &body) const
{
    Result result;
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    const QJsonArray candidates = root.value(QStringLiteral("candidates")).toArray();
    if (candidates.isEmpty()) return result;
    const QJsonValue native = candidates.at(0).toObject()
                                  .value(QStringLiteral("content")).toObject()
                                  .value(QStringLiteral("parts"));

    QStringList texts;
    QStringList thoughts;
    for (const QJsonValue &value : native.toArray()) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("functionCall")).isObject()) {
            const QJsonObject call = item.value(QStringLiteral("functionCall")).toObject();
            const QString id = call.value(QStringLiteral("id")).toString();
            result.toolCalls.append({
                id.isEmpty() ? QStringLiteral("gemini-%1").arg(result.toolCalls.size()) : id,
                call.value(QStringLiteral("name")).toString(),
                QString::fromUtf8(QJsonDocument(call.value(QStringLiteral("args")).toObject()).toJson(QJsonDocument::Compact))
            });
        } else if (item.contains(QStringLiteral("text"))) {
            (item.value(QStringLiteral("thought")).toBool() ? thoughts : texts) << item.value(QStringLiteral("text")).toString();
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
        root, "usageMetadata", {"promptTokenCount", "candidatesTokenCount", "thoughtsTokenCount"});
    result.ok = true;
    applyInlineThinkSplit(result);
    return result;
}

QStringList LlmGeminiAdapter::parseModelIds(const QByteArray &body) const
{
    QStringList ids;
    for (const QJsonValue &value : QJsonDocument::fromJson(body).object().value(QStringLiteral("models")).toArray()) {
        const QJsonValue id = value.toObject().value(QStringLiteral("name"));
        if (id.isString()) {
            const QString name = id.toString();
            ids << (name.startsWith(QLatin1String("models/")) ? name.mid(7) : name);
        }
    }
    return ids;
}

std::unique_ptr<ILlmStreamSession> LlmGeminiAdapter::createStreamSession() const
{
    return std::make_unique<GeminiStreamSession>();
}

} // namespace llm::detail
