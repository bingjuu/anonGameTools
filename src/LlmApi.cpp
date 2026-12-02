#include "LlmApi.h"
#include "ApiUrl.h"
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>

namespace {
// 内联 <think>：parse 与流式 visibleText 共用
const QRegularExpression thinkEnd(R"(</think(?:ing)?>)", QRegularExpression::CaseInsensitiveOption);
const QRegularExpression thinkStart(R"(^\s*<think(?:ing)?>)", QRegularExpression::CaseInsensitiveOption);
// 任意 JSON 文本（含标量）→ 值；不是 JSON 时原样作字符串
QJsonValue jsonValue(const QString &text)
{
    QJsonParseError error;
    const QJsonArray wrapped = QJsonDocument::fromJson("[" + text.toUtf8() + "]", &error).array();
    return error.error == QJsonParseError::NoError && wrapped.size() == 1 ? wrapped.first() : QJsonValue(text);
}

struct ImageAttachment {
    QString mime;
    QString base64;
};

QList<ImageAttachment> extractImages(QJsonObject &message)
{
    QList<ImageAttachment> out;
    const QJsonObject single = message.take(QStringLiteral("_image")).toObject();
    const QString b64 = single.value(QStringLiteral("base64")).toString();
    if (!b64.isEmpty())
        out.append({single.value(QStringLiteral("mime")).toString(QStringLiteral("image/jpeg")), b64});
    const QJsonArray many = message.take(QStringLiteral("_images")).toArray();
    for (const QJsonValue &v : many) {
        const QJsonObject obj = v.toObject();
        const QString itemB64 = obj.value(QStringLiteral("base64")).toString();
        if (!itemB64.isEmpty())
            out.append({obj.value(QStringLiteral("mime")).toString(QStringLiteral("image/jpeg")), itemB64});
    }
    return out;
}

QJsonObject openAiImageUrlPart(const ImageAttachment &att)
{
    return QJsonObject{
        {"type", "image_url"},
        {"image_url", QJsonObject{{"url", QStringLiteral("data:%1;base64,%2").arg(att.mime, att.base64)}, {"detail", QStringLiteral("high")}}}
    };
}

bool isLegacyAnthropicThinkingModel(const QString &model)
{
    static const char *const kLegacyTokens[] = {
        "claude-3", "sonnet-4-0", "opus-4-0", "sonnet-4.0", "opus-4.0",
        "sonnet-4-20", "opus-4-20", "sonnet-4@", "opus-4@", "opus-4-1",
        "sonnet-4-5", "haiku-4-5", "opus-4-5",
        "sonnet-4.5", "haiku-4.5", "opus-4.5"
    };
    for (const char *token : kLegacyTokens)
        if (model.contains(QLatin1String(token), Qt::CaseInsensitive)) return true;
    return false;
}
}

namespace llm {
static const char *const FORMAT_KEYS[] = {"chat", "responses", "anthropic", "gemini"};   // 与 ApiFormat 顺序一致

ApiFormat formatFromKey(const QString &key)
{
    for (int i = 1; i < 4; ++i)
        if (key == QLatin1String(FORMAT_KEYS[i])) return ApiFormat(i);
    return ApiFormat::Chat;
}

QString formatKey(ApiFormat f) { return FORMAT_KEYS[int(f)]; }

QString normalizeReasoningEffort(const QString &raw)
{
    const QString norm = raw.trimmed().toLower();
    if (norm == QLatin1String("off")) return QStringLiteral("none");
    static const char *const kCanonical[] = {"none", "minimal", "low", "medium", "high", "xhigh", "max"};
    for (const char *key : kCanonical)
        if (norm == QLatin1String(key)) return norm;
    return QStringLiteral("default");
}

QString defaultVersion(ApiFormat f) { return f == ApiFormat::Gemini ? "/v1beta" : "/v1"; }

QUrl endpointUrl(ApiFormat f, const QString &base, const QString &model, bool stream)
{
    if (f == ApiFormat::Chat) return QUrl(chatCompletionsUrl(base));
    const QString url = apiUrlEnsureVersion(base, defaultVersion(f));
    const QString lower = url.toLower();   // 用户已填该格式的完整端点：原样使用
    if (f == ApiFormat::Responses ? lower.endsWith("/responses") : f == ApiFormat::Anthropic ? lower.endsWith("/messages")
        : lower.contains(":generatecontent") || lower.contains(":streamgeneratecontent"))
        return QUrl(url);
    if (f == ApiFormat::Responses) return QUrl(url + "/responses");
    if (f == ApiFormat::Anthropic) return QUrl(url + "/messages");
    const QString id = model.startsWith("models/") ? model.mid(7) : model;   // 模型列表返回的是 models/xxx
    return QUrl(url + "/models/" + id + (stream ? ":streamGenerateContent?alt=sse" : ":generateContent"));
}

QUrl listUrl(ApiFormat f, const QString &base)
{
    QString url = modelsUrl(base, defaultVersion(f));
    if (url.isEmpty()) return QUrl();
    if (f == ApiFormat::Anthropic) url += "?limit=1000";        // 默认每页 20，上限 1000
    else if (f == ApiFormat::Gemini) url += "?pageSize=1000";   // 默认每页 50，上限 1000
    return QUrl(url);
}

void applyAuth(ApiFormat f, QNetworkRequest &request, const QString &key)
{
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    if (f == ApiFormat::Anthropic) request.setRawHeader("anthropic-version", "2023-06-01");
    if (key.isEmpty()) return;
    if (f == ApiFormat::Anthropic) request.setRawHeader("x-api-key", key.toUtf8());
    else if (f == ApiFormat::Gemini) request.setRawHeader("x-goog-api-key", key.toUtf8());
    else request.setRawHeader("Authorization", ("Bearer " + key).toUtf8());
}

QJsonObject buildBody(ApiFormat f, const QString &model, const QString &system, const QJsonArray &messages,
                      const QJsonArray &tools, std::optional<double> temperature, bool stream,
                      const QString &reasoningEffort)
{
    const QString effort = normalizeReasoningEffort(reasoningEffort);
    if (f == ApiFormat::Chat) {
        QJsonArray all;
        if (!system.isEmpty()) all.append(QJsonObject{{"role", "system"}, {"content", system}});
        QJsonArray pendingImages;
        const auto flushImages = [&all, &pendingImages] {
            if (pendingImages.isEmpty()) return;
            QJsonArray parts{QJsonObject{{"type", "text"}, {"text", QStringLiteral("[Game screenshot attached from capture_game_screenshot]")}}};
            for (const auto &imgVal : pendingImages) {
                const QJsonObject img = imgVal.toObject();
                const QString b64 = img.value("base64").toString();
                if (b64.isEmpty()) continue;
                parts.append(openAiImageUrlPart({img.value("mime").toString(QStringLiteral("image/jpeg")), b64}));
            }
            if (parts.size() > 1) all.append(QJsonObject{{"role", "user"}, {"content", parts}});
            pendingImages = {};
        };
        for (const auto &value : messages) {
            QJsonObject message = value.toObject();
            const QString role = message.value("role").toString();
            const bool isTool = role == "tool";
            if (!isTool) flushImages();
            const QList<ImageAttachment> imgs = extractImages(message);
            if (isTool) {
                for (const ImageAttachment &att : imgs)
                    pendingImages.append(QJsonObject{{"mime", att.mime}, {"base64", att.base64}});
            } else if (role == "user" && !imgs.isEmpty()) {
                QJsonArray parts;
                if (message.value("content").isArray()) {
                    parts = message.value("content").toArray();
                } else {
                    const QString text = message.value("content").toString();
                    if (!text.isEmpty())
                        parts.append(QJsonObject{{"type", "text"}, {"text", text}});
                }
                for (const ImageAttachment &att : imgs)
                    parts.append(openAiImageUrlPart(att));
                message["content"] = parts;
            }
            message.remove("_native"); message.remove("is_error");
            all.append(message);
        }
        flushImages();
        QJsonObject body{{"model", model}, {"messages", all}};
        if (!tools.isEmpty()) body["tools"] = tools;
        if (temperature) body["temperature"] = *temperature;
        if (stream) body["stream"] = true;
        if (effort != QLatin1String("default")) body["reasoning_effort"] = effort;
        return body;
    }
    // 工具：Chat 形状 {type,function:{name,description,parameters}} → 各格式声明
    QJsonArray declarations;
    for (const auto &tool : tools) {
        const QJsonObject function = tool.toObject().value("function").toObject();
        const QJsonObject parameters = function.value("parameters").toObject();
        QJsonObject declaration{{"name", function.value("name")}, {"description", function.value("description")}};
        if (f == ApiFormat::Responses) { declaration["type"] = "function"; declaration["parameters"] = parameters; }
        else if (f == ApiFormat::Anthropic) declaration["input_schema"] = parameters;
        // Gemini：工具参数本就是 JSON Schema，走 parametersJsonSchema（与 parameters 互斥）；OpenAPI 子集的 parameters
        // 对 properties 为空的 OBJECT（如 set_settings.changes 自由键值）会 400。无参数工具不发参数字段
        else if (!parameters.value("properties").toObject().isEmpty()) declaration["parametersJsonSchema"] = parameters;
        declarations.append(declaration);
    }
    // 消息：Responses input 条目 / Anthropic messages / Gemini contents；同格式的 _native 原样回放
    QJsonArray turns;
    QHash<QString, QString> callNames;   // Gemini functionResponse 需要对应调用的函数名
    for (const auto &value : messages) {
        QJsonObject message = value.toObject();
        const QString role = message.value("role").toString();
        const QString content = message.value("content").toString();
        const QJsonArray calls = message.value("tool_calls").toArray();
        const QList<ImageAttachment> imgs = extractImages(message);
        const bool hasImage = !imgs.isEmpty();
        const bool native = role == "assistant" && message.contains("_native");
        QJsonArray items;
        if (native) items = message.value("_native").toArray();
        for (const auto &callValue : calls) {
            const QJsonObject call = callValue.toObject();
            const QJsonObject function = call.value("function").toObject();
            callNames.insert(call.value("id").toString(), function.value("name").toString());
            if (native) continue;
            const QJsonValue id = call.value("id"), name = function.value("name"), arguments = function.value("arguments");
            if (f == ApiFormat::Responses) items.append(QJsonObject{{"type", "function_call"}, {"call_id", id}, {"name", name}, {"arguments", arguments}});
            else if (f == ApiFormat::Anthropic) items.append(QJsonObject{{"type", "tool_use"}, {"id", id}, {"name", name}, {"input", jsonValue(arguments.toString()).toObject()}});
            else items.append(QJsonObject{{"functionCall", QJsonObject{{"name", name}, {"args", jsonValue(arguments.toString()).toObject()}}}});
        }
        if (f == ApiFormat::Responses) {
            if (role == "tool") {
                QJsonValue output = content;
                if (hasImage) {
                    QJsonArray outParts{QJsonObject{{"type", "input_text"}, {"text", content}}};
                    for (const ImageAttachment &att : imgs) {
                        outParts.append(QJsonObject{{"type", "input_image"},
                                                    {"image_url", QStringLiteral("data:%1;base64,%2").arg(att.mime, att.base64)},
                                                    {"detail", QStringLiteral("auto")}});
                    }
                    output = outParts;
                }
                turns.append(QJsonObject{{"type", "function_call_output"}, {"call_id", message.value("tool_call_id")}, {"output", output}});
            } else if (!native && hasImage) {
                QJsonArray outParts;
                if (!content.isEmpty())
                    outParts.append(QJsonObject{{"type", "input_text"}, {"text", content}});
                for (const ImageAttachment &att : imgs) {
                    outParts.append(QJsonObject{{"type", "input_image"},
                                                {"image_url", QStringLiteral("data:%1;base64,%2").arg(att.mime, att.base64)},
                                                {"detail", QStringLiteral("high")}});
                }
                turns.append(QJsonObject{{"role", role}, {"content", outParts}});
            } else if (!native && (!content.isEmpty() || calls.isEmpty()))
                turns.append(QJsonObject{{"role", role}, {"content", content}});
            for (const auto &item : items) turns.append(item);
            continue;
        }
        const bool error = message.value("is_error").toBool();
        if (role == "tool" && f == ApiFormat::Anthropic) {
            QJsonValue resultContent = content;
            if (hasImage) {
                QJsonArray outParts{QJsonObject{{"type", "text"}, {"text", content}}};
                for (const ImageAttachment &att : imgs) {
                    outParts.append(QJsonObject{{"type", "image"},
                                                {"source", QJsonObject{{"type", "base64"}, {"media_type", att.mime}, {"data", att.base64}}}});
                }
                resultContent = outParts;
            }
            QJsonObject result{{"type", "tool_result"}, {"tool_use_id", message.value("tool_call_id")}, {"content", resultContent}};
            if (error) result["is_error"] = true;
            items.append(result);
        } else if (role == "tool") {
            const QString id = message.value("tool_call_id").toString();
            QJsonObject functionResponse{{"name", callNames.value(id)}, {"response", QJsonObject{{error ? "error" : "result", jsonValue(content)}}}};
            if (!id.startsWith("gemini-")) functionResponse["id"] = id;   // 原调用带真实 id 时回带；合成 id 不发
            items.append(QJsonObject{{"functionResponse", functionResponse}});
            for (const ImageAttachment &att : imgs)
                items.append(QJsonObject{{"inlineData", QJsonObject{{"mimeType", att.mime}, {"data", att.base64}}}});
        } else if (!native) {
            if (!content.isEmpty())
                items.prepend(f == ApiFormat::Anthropic ? QJsonObject{{"type", "text"}, {"text", content}} : QJsonObject{{"text", content}});
            for (const ImageAttachment &att : imgs) {
                items.append(f == ApiFormat::Anthropic
                                 ? QJsonObject{{"type", "image"}, {"source", QJsonObject{{"type", "base64"}, {"media_type", att.mime}, {"data", att.base64}}}}
                                 : QJsonObject{{"inlineData", QJsonObject{{"mimeType", att.mime}, {"data", att.base64}}}});
            }
        }
        // 同角色相邻消息合并（含连续工具结果合并为一条 user）
        const QString turnRole = role != "assistant" ? "user" : f == ApiFormat::Anthropic ? "assistant" : "model";
        const char *field = f == ApiFormat::Anthropic ? "content" : "parts";
        if (items.isEmpty()) continue;
        if (!turns.isEmpty() && turns.last().toObject().value("role").toString() == turnRole) {
            QJsonObject last = turns.last().toObject();
            QJsonArray merged = last.value(field).toArray();
            for (const auto &item : items) merged.append(item);
            last[field] = merged;
            turns[turns.size() - 1] = last;
        } else {
            turns.append(QJsonObject{{"role", turnRole}, {field, items}});
        }
    }
    QJsonObject body;
    bool omitTemperature = false;
    if (f == ApiFormat::Responses) {
        body = {{"model", model}, {"input", turns}};
        if (!system.isEmpty()) body["instructions"] = system;
        if (!declarations.isEmpty()) body["tools"] = declarations;
        if (effort != QLatin1String("default")) body["reasoning"] = QJsonObject{{"effort", effort}};
    } else if (f == ApiFormat::Anthropic) {
        int maxTokens = 8192;
        QJsonObject thinking;
        std::optional<QString> outputEffort;
        if (effort == QLatin1String("none")) {
            thinking = QJsonObject{{"type", "disabled"}};
        } else if (effort != QLatin1String("default")) {
            omitTemperature = true;
            const QString mappedEffort = effort == QLatin1String("minimal") ? QStringLiteral("low") : effort;
            if (effort == QLatin1String("xhigh") || effort == QLatin1String("max")) maxTokens = 49152;
            else if (effort == QLatin1String("high")) maxTokens = 32768;
            else maxTokens = 16384;
            if (isLegacyAnthropicThinkingModel(model)) {
                int budget = 1024;
                if (effort == QLatin1String("low")) budget = 2048;
                else if (effort == QLatin1String("medium")) budget = 8192;
                else if (effort == QLatin1String("high")) budget = 24576;
                else if (effort == QLatin1String("xhigh") || effort == QLatin1String("max")) budget = 32768;
                thinking = QJsonObject{{"type", "enabled"}, {"budget_tokens", budget}};
                if (model.contains(QLatin1String("opus-4-5"), Qt::CaseInsensitive)
                    || model.contains(QLatin1String("opus-4.5"), Qt::CaseInsensitive)) {
                    outputEffort = (mappedEffort == QLatin1String("xhigh") || mappedEffort == QLatin1String("max"))
                                       ? QStringLiteral("high")
                                       : mappedEffort;
                }
            } else {
                thinking = QJsonObject{{"type", "adaptive"}, {"display", "summarized"}};
                const bool isClaude46 = model.contains(QLatin1String("-4-6"), Qt::CaseInsensitive)
                                        || model.contains(QLatin1String("-4.6"), Qt::CaseInsensitive);
                outputEffort = (isClaude46 && mappedEffort == QLatin1String("xhigh"))
                                   ? QStringLiteral("high")
                                   : mappedEffort;
            }
        }
        body = {{"model", model}, {"max_tokens", maxTokens}, {"messages", turns}};   // max_tokens 必填（Ruling 14）
        if (!system.isEmpty()) body["system"] = system;
        if (!declarations.isEmpty()) body["tools"] = declarations;
        if (!thinking.isEmpty()) body["thinking"] = thinking;
        if (outputEffort) body["output_config"] = QJsonObject{{"effort", *outputEffort}};
    } else {
        body = {{"contents", turns}};   // 模型在 URL 里
        if (!system.isEmpty()) body["systemInstruction"] = QJsonObject{{"parts", QJsonArray{QJsonObject{{"text", system}}}}};
        if (!declarations.isEmpty()) body["tools"] = QJsonArray{QJsonObject{{"functionDeclarations", declarations}}};
        QJsonObject genConfig;
        if (temperature) genConfig["temperature"] = *temperature;
        if (effort != QLatin1String("default")) {
            QJsonObject thinking;
            if (model.contains(QLatin1String("gemini-2.5"), Qt::CaseInsensitive)) {
                int budget = model.contains(QLatin1String("pro"), Qt::CaseInsensitive) ? 128 : 0;
                if (effort == QLatin1String("minimal")) budget = 1024;
                else if (effort == QLatin1String("low")) budget = 2048;
                else if (effort == QLatin1String("medium")) budget = 8192;
                else if (effort != QLatin1String("none")) budget = 24576;
                thinking["thinkingBudget"] = budget;
            } else {
                const bool isGemini3Flash = model.contains(QLatin1String("gemini-3-flash"), Qt::CaseInsensitive)
                                            || model.contains(QLatin1String("gemini-3.0-flash"), Qt::CaseInsensitive)
                                            || model.contains(QLatin1String("gemini-3.1-flash"), Qt::CaseInsensitive);
                const bool isGemini3ProOnly = (model.contains(QLatin1String("gemini-3-pro"), Qt::CaseInsensitive)
                                               || model.contains(QLatin1String("gemini-3.0-pro"), Qt::CaseInsensitive))
                                              && !model.contains(QLatin1String("3.1-pro"), Qt::CaseInsensitive);
                QString level = QStringLiteral("HIGH");
                if (effort == QLatin1String("none") || effort == QLatin1String("minimal")) {
                    level = isGemini3Flash ? QStringLiteral("MINIMAL") : QStringLiteral("LOW");
                } else if (effort == QLatin1String("low")) {
                    level = QStringLiteral("LOW");
                } else if (effort == QLatin1String("medium")) {
                    level = isGemini3ProOnly ? QStringLiteral("HIGH") : QStringLiteral("MEDIUM");
                } else if ((effort == QLatin1String("xhigh") || effort == QLatin1String("max"))
                           && (model.contains(QLatin1String("neon"), Qt::CaseInsensitive)
                               || model.contains(QLatin1String("hydrogen"), Qt::CaseInsensitive))) {
                    level = QStringLiteral("XHIGH");
                }
                thinking["thinkingLevel"] = level;
            }
            if (effort != QLatin1String("none")) thinking["includeThoughts"] = true;
            genConfig["thinkingConfig"] = thinking;
        }
        if (!genConfig.isEmpty()) body["generationConfig"] = genConfig;
        return body;   // 流式由 URL 决定（streamGenerateContent?alt=sse）
    }
    if (temperature && !omitTemperature) body["temperature"] = *temperature;
    if (stream) body["stream"] = true;
    return body;
}

Result parse(ApiFormat f, const QByteArray &body)
{
    Result result;
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    if (f == ApiFormat::Chat) {
        const QJsonArray choices = root.value("choices").toArray();
        if (choices.isEmpty()) return result;
        result.message = choices.first().toObject().value("message").toObject();
        result.text = result.message.value("content").toString();
        result.reasoning = result.message.value("reasoning_content").toString();
        if (result.reasoning.isEmpty()) result.reasoning = result.message.value("reasoning").toString();
        for (const auto &value : result.message.value("tool_calls").toArray()) {
            const QJsonObject call = value.toObject();
            const QJsonObject function = call.value("function").toObject();
            result.toolCalls.append({call.value("id").toString(), function.value("name").toString(), function.value("arguments").toString()});
        }
    } else {
        // 原生输出：Responses output 条目 / Anthropic content 块 / Gemini 首个候选的 parts，整体存入 _native 供原样回放
        const QJsonArray candidates = root.value("candidates").toArray();
        const QJsonValue native = f == ApiFormat::Responses ? root.value("output") : f == ApiFormat::Anthropic ? root.value("content")
                                : candidates.at(0).toObject().value("content").toObject().value("parts");
        if (f == ApiFormat::Gemini ? candidates.isEmpty() : !native.isArray()) return result;
        QStringList texts, thoughts;
        for (const auto &value : native.toArray()) {
            const QJsonObject item = value.toObject();
            const QString type = item.value("type").toString();
            if (f == ApiFormat::Responses) {
                if (type == "message") {
                    for (const auto &part : item.value("content").toArray()) {
                        const QString partType = part.toObject().value("type").toString();   // 拒答（refusal 部件）也作正文显示
                        if (partType == "output_text") texts << part.toObject().value("text").toString();
                        else if (partType == "refusal") texts << part.toObject().value("refusal").toString();
                    }
                } else if (type == "reasoning") {
                    for (const auto &part : item.value("summary").toArray()) thoughts << part.toObject().value("text").toString();
                } else if (type == "function_call") {
                    result.toolCalls.append({item.value("call_id").toString(), item.value("name").toString(), item.value("arguments").toString()});
                }
            } else if (f == ApiFormat::Anthropic) {
                if (type == "text") texts << item.value("text").toString();
                else if (type == "thinking") thoughts << item.value("thinking").toString();
                else if (type == "tool_use")
                    result.toolCalls.append({item.value("id").toString(), item.value("name").toString(),
                                             QJsonDocument(item.value("input").toObject()).toJson(QJsonDocument::Compact)});
            } else if (item.value("functionCall").isObject()) {
                const QJsonObject call = item.value("functionCall").toObject();
                const QString id = call.value("id").toString();   // 可选；缺省时合成，供 functionResponse 找回函数名
                result.toolCalls.append({id.isEmpty() ? QString("gemini-%1").arg(result.toolCalls.size()) : id, call.value("name").toString(),
                                         QJsonDocument(call.value("args").toObject()).toJson(QJsonDocument::Compact)});
            } else if (item.contains("text")) {
                (item.value("thought").toBool() ? thoughts : texts) << item.value("text").toString();
            }
        }
        result.text = texts.join(QString());
        result.reasoning = thoughts.join("\n\n");
        result.message = {{"role", "assistant"}, {"content", result.text}, {"_native", native}};
        QJsonArray calls;
        for (const ToolCall &call : result.toolCalls)
            calls.append(QJsonObject{{"id", call.id}, {"type", "function"}, {"function", QJsonObject{{"name", call.name}, {"arguments", call.arguments}}}});
        if (!calls.isEmpty()) result.message["tool_calls"] = calls;
    }
    // 用量仅供上下文压缩预算：各格式的 提示+输出 之和；没有 usage 对象 = -1
    static const QStringList usageKeys[] = {   // 与 ApiFormat 顺序一致
        {"prompt_tokens", "completion_tokens"},
        {"input_tokens", "output_tokens"},
        {"input_tokens", "cache_read_input_tokens", "cache_creation_input_tokens", "output_tokens"},
        {"promptTokenCount", "candidatesTokenCount", "thoughtsTokenCount"}};
    const QJsonValue usage = root.value(f == ApiFormat::Gemini ? "usageMetadata" : "usage");
    if (usage.isObject()) {
        result.usageTokens = 0;
        for (const QString &key : usageKeys[int(f)]) result.usageTokens += usage.toObject().value(key).toInt();
    }
    result.ok = true;
    // 内联 <think>：在最后一个 </think>/</thinking> 处切开；历史消息保留原始 content
    QRegularExpressionMatch match;
    if (result.text.lastIndexOf(thinkEnd, -1, &match) >= 0) {
        if (result.reasoning.isEmpty()) result.reasoning = result.text.left(match.capturedStart()).remove(thinkStart).trimmed();
        result.text = result.text.mid(match.capturedEnd());
    }
    return result;
}

bool isContextOverflow(int status, const QByteArray &body)
{
    if (status != 400 && status != 413) return false;
    static const char *const needles[] = {"context_length_exceeded", "maximum context length", "context length", "context window",
                                          "prompt is too long", "exceed context limit", "input token count", "tokens exceed",
                                          "too many tokens", "token limit"};
    const QByteArray lower = body.toLower();
    for (const char *needle : needles)
        if (lower.contains(needle)) return true;
    return false;
}

bool isVisionUnsupported(int status, const QByteArray &body)
{
    if (status != 400 && status != 422) return false;
    if (isContextOverflow(status, body)) return false;
    const QByteArray lower = body.toLower();
    if (lower.contains("expected a string") || lower.contains("must be a string")) return true;
    static const char *const topics[] = {
        "image_url", "input_image", "inlinedata", "inline_data",
        "image", "vision", "multimodal", "modality"
    };
    static const char *const reasons[] = {
        "not support", "unsupported", "doesn't support", "does not support",
        "invalid", "cannot", "can't", "unknown variant", "unknown type",
        "not allowed", "only supported", "not a multimodal", "not multimodal",
        "no vision", "rejected", "unable to",
        "no endpoints", "not enabled", "only accepts text"
    };
    bool hasTopic = false;
    for (const char *topic : topics)
        if (lower.contains(topic)) { hasTopic = true; break; }
    if (!hasTopic) return false;
    for (const char *reason : reasons)
        if (lower.contains(reason)) return true;
    return false;
}

QString visibleText(const QString &content)
{
    QRegularExpressionMatch match;
    if (content.lastIndexOf(thinkEnd, -1, &match) >= 0) return content.mid(match.capturedEnd());
    return content.contains(thinkStart) ? QString() : content;   // 思考未闭合：暂无可见正文
}

QStringList parseModelIds(ApiFormat f, const QByteArray &body)
{
    const bool gemini = f == ApiFormat::Gemini;   // Gemini：models[].name = "models/xxx"；其余 data[].id
    QStringList ids;
    for (const auto &value : QJsonDocument::fromJson(body).object().value(gemini ? "models" : "data").toArray()) {
        const QJsonValue id = value.toObject().value(gemini ? "name" : "id");
        if (id.isString()) ids << (gemini && id.toString().startsWith("models/") ? id.toString().mid(7) : id.toString());
    }
    return ids;
}

QString SseAccumulator::feed(const QByteArray &bytes)
{
    m_buffer += bytes;
    if (!m_eventStream) return {};
    QString text;
    qsizetype start = 0;
    for (qsizetype end; (end = m_buffer.indexOf('\n', start)) >= 0; start = end + 1) text += line(m_buffer.mid(start, end - start));
    m_buffer.remove(0, start);
    return text;
}

// 只处理 data: 行（event: 行忽略，事件类型取 JSON 的 type）；[DONE] 不是 JSON，解析为空对象自然无操作
QString SseAccumulator::line(const QByteArray &raw)
{
    const QByteArray trimmed = raw.trimmed();
    if (!trimmed.startsWith("data:")) return {};
    const QJsonObject root = QJsonDocument::fromJson(trimmed.mid(5)).object();
    const QString type = root.value("type").toString();
    if (root.value("usage").isObject() && m_format == ApiFormat::Chat) m_usage = root.value("usage").toObject();
    else if (m_format == ApiFormat::Gemini && root.value("usageMetadata").isObject()) m_usage = root.value("usageMetadata").toObject();
    else if (m_format == ApiFormat::Anthropic && (type == "message_start" || type == "message_delta")) {   // start 带 input/cache，delta 带最终 output
        const QJsonObject usage = type == "message_start" ? root.value("message").toObject().value("usage").toObject() : root.value("usage").toObject();
        for (auto it = usage.begin(); it != usage.end(); ++it) m_usage[it.key()] = it.value();
    }
    if (type == "error" || type == "response.failed" || root.value("error").isObject()) m_error = root;   // 流中错误等同错误回复
    if (m_format == ApiFormat::Chat) {
        const QJsonObject delta = root.value("choices").toArray().at(0).toObject().value("delta").toObject();
        m_reasoning += delta.value(delta.contains("reasoning_content") ? "reasoning_content" : "reasoning").toString();
        for (const auto &value : delta.value("tool_calls").toArray()) {   // 按 index 首次出现时建调用，之后只拼 arguments
            const QJsonObject call = value.toObject(), function = call.value("function").toObject();
            const int index = call.value("index").toInt(int(m_items.size()));
            while (m_items.size() <= index) m_items.append(QJsonObject{{"type", "function"}});
            QJsonObject item = m_items.at(index).toObject();
            if (!call.value("id").toString().isEmpty()) item["id"] = call.value("id");
            if (!function.value("name").toString().isEmpty()) item["name"] = function.value("name");
            m_items[index] = item;
            m_parts[index] += function.value("arguments").toString();
        }
        const QString text = delta.value("content").toString();
        m_text += text;
        return text;
    }
    if (m_format == ApiFormat::Responses) {
        if (type == "response.output_item.done") m_items.append(root.value("item"));
        else if (type == "response.completed" || type == "response.incomplete") m_response = root.value("response").toObject();
        return type == "response.output_text.delta" ? root.value("delta").toString() : QString();
    }
    if (m_format == ApiFormat::Anthropic) {
        const int index = root.value("index").toInt();
        if (root.contains("index")) while (m_items.size() <= index) m_items.append(QJsonObject());
        const QJsonObject delta = root.value("delta").toObject();
        const QString deltaType = delta.value("type").toString();
        if (type == "content_block_start") {
            m_items[index] = root.value("content_block");
        } else if (deltaType == "signature_delta") {
            QJsonObject block = m_items.at(index).toObject();
            block["signature"] = delta.value("signature");
            m_items[index] = block;
        } else if (type == "content_block_delta") {
            const QString text = delta.value(deltaType == "text_delta" ? "text" : deltaType == "thinking_delta" ? "thinking" : "partial_json").toString();
            m_parts[index] += text;
            return deltaType == "text_delta" ? text : QString();
        }
        return {};
    }
    // Gemini：每个事件是完整的 GenerateContentResponse；相邻纯文本 part 合并，带签名/思考的 part 独立保留
    const auto plain = [](const QJsonObject &part) { return part.contains("text") && !part.contains("thought") && !part.contains("thoughtSignature"); };
    QString text;
    for (const auto &value : root.value("candidates").toArray().at(0).toObject().value("content").toObject().value("parts").toArray()) {
        const QJsonObject part = value.toObject();
        if (!plain(part) || m_items.isEmpty() || !plain(m_items.last().toObject())) m_items.append(part);
        if (plain(part)) m_parts[int(m_items.size()) - 1] += part.value("text").toString();
        if (!part.value("thought").toBool()) text += part.value("text").toString();
    }
    return text;
}

QByteArray SseAccumulator::finish()
{
    if (!m_eventStream) return m_buffer;
    line(m_buffer);   // 末尾可能没有换行
    m_buffer.clear();
    if (!m_error.isEmpty()) return QJsonDocument(m_error).toJson(QJsonDocument::Compact);   // parse() → ok=false
    for (auto it = m_parts.cbegin(); it != m_parts.cend(); ++it) {   // 增量写回：Chat 参数 / Anthropic 文本·思考·工具输入 / Gemini 合并文本
        QJsonObject item = m_items.at(it.key()).toObject();
        if (m_format == ApiFormat::Chat) item["function"] = QJsonObject{{"name", item.take("name")}, {"arguments", it.value()}};
        else if (m_format == ApiFormat::Gemini) item["text"] = it.value();
        else if (item.contains("input")) item["input"] = QJsonDocument::fromJson(it.value().toUtf8()).object();   // 空串 → {}
        else if (item.contains("thinking")) item["thinking"] = item.value("thinking").toString() + it.value();
        else item["text"] = item.value("text").toString() + it.value();
        m_items[it.key()] = item;
    }
    QJsonObject body;
    if (m_format == ApiFormat::Chat) {
        QJsonObject message{{"role", "assistant"}, {"content", m_text}};
        if (!m_reasoning.isEmpty()) message["reasoning_content"] = m_reasoning;
        if (!m_items.isEmpty()) message["tool_calls"] = m_items;
        body = {{"choices", QJsonArray{QJsonObject{{"message", message}}}}};
        if (!m_usage.isEmpty()) body["usage"] = m_usage;
    } else if (m_format == ApiFormat::Responses) {
        body = m_response;
        if (body.value("output").toArray().isEmpty()) body["output"] = m_items;
    } else if (m_format == ApiFormat::Anthropic) {
        body = {{"content", m_items}};
        if (!m_usage.isEmpty()) body["usage"] = m_usage;
    } else {
        body = {{"candidates", QJsonArray{QJsonObject{{"content", QJsonObject{{"role", "model"}, {"parts", m_items}}}}}}};
        if (!m_usage.isEmpty()) body["usageMetadata"] = m_usage;
    }
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

// 测试/取模型列表失败时给用户看的说明：status 为 HTTP 状态码，0 = 未建立连接，999 = 本地判定超时
QString httpErrorText(int status, int lang)
{
    struct Explanation { int status; const char *english; const char *chinese; };
    static const Explanation table[] = {
        {0, "No connection: the server never answered. Verify the endpoint address, network and proxy.",
            "连不上服务器：对方没有任何应答，请核对接口地址、网络与代理设置。"},
        {400, "HTTP 400 — the provider rejected the request; this model may not accept the current parameters.",
              "HTTP 400 —— 服务商拒收了请求，当前参数可能不被该模型接受。"},
        {401, "HTTP 401 — the key was refused: wrong, expired, revoked, or issued for a different endpoint.",
              "HTTP 401 —— 密钥被拒：填错、过期、已吊销，或不属于这个接口地址。"},
        {402, "HTTP 402 — the account has no balance left; recharge it with the provider.",
              "HTTP 402 —— 账户余额为零，请到服务商处充值。"},
        {403, "HTTP 403 — this key is not permitted to use the selected model.",
              "HTTP 403 —— 该密钥无权调用所选模型。"},
        {404, "HTTP 404 — nothing at that path. Check the endpoint address (without a version segment, /v1 is appended per format; /v1beta for Gemini).",
              "HTTP 404 —— 该路径不存在，请检查接口地址（未写版本段时按接口格式自动补 /v1，Gemini 补 /v1beta）。"},
        {429, "HTTP 429 — throttled: requests are arriving too fast or the quota is spent.",
              "HTTP 429 —— 被限流：请求过快或配额已用完。"},
        {500, "HTTP 500 — the provider hit an internal failure; retry later.",
              "HTTP 500 —— 服务商内部故障，请稍后再试。"},
        {503, "HTTP 503 — the provider is temporarily offline or overloaded.",
              "HTTP 503 —— 服务商暂时下线或过载。"},
        {999, "Timed out: no reply arrived within the allowed time; the link may be unstable.",
              "等待超时：限定时间内没有收到回复，网络可能不稳定。"},
    };
    QString text;
    for (const Explanation &row : table)
        if (row.status == status) { text = QString::fromUtf8(lang == 1 ? row.chinese : row.english); break; }
    if (text.isEmpty())
        text = lang == 1 ? QString::fromUtf8("HTTP %1 —— 请求失败，请确认接口地址可用。").arg(status)
                         : QString("HTTP %1 — request failed; confirm the endpoint is reachable.").arg(status);
    return "<font color=red>" + text + "</font>";
}
}
