#pragma once
#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QNetworkRequest>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <optional>

// 模型接口适配层：只负责拼请求与解析回复，不持有 QNetworkAccessManager（调用方各自持有）。
// 内部消息统一为 Chat 形状 {role, content, tool_calls?, tool_call_id?, reasoning_content?, is_error?, _native?}。
namespace llm {
enum class ApiFormat { Chat, Responses, Anthropic, Gemini };
struct ToolCall { QString id, name, arguments; };            // arguments = JSON text ("" allowed)
struct Result {
    bool ok = false;               // body parsed into the expected shape
    QString text, reasoning;       // display text / reasoning text
    QList<ToolCall> toolCalls;
    QJsonObject message;           // canonical assistant message to append to history
    int usageTokens = -1;          // provider-reported prompt+output tokens (compaction budget only); -1 = absent
};
ApiFormat formatFromKey(const QString &key);   // chat/responses/anthropic/gemini；其他或空 = Chat
QString formatKey(ApiFormat f);
QString normalizeReasoningEffort(const QString &raw); // default/none/minimal/low/medium/high/xhigh/max; "off" -> "none", unknown/empty -> "default"
QString defaultVersion(ApiFormat f);           // Gemini 为 /v1beta，其余 /v1
QUrl endpointUrl(ApiFormat f, const QString &base, const QString &model, bool stream);
QUrl listUrl(ApiFormat f, const QString &base);
void applyAuth(ApiFormat f, QNetworkRequest &request, const QString &key);  // also sets Content-Type JSON
QJsonObject buildBody(ApiFormat f, const QString &model, const QString &system, const QJsonArray &messages,
                      const QJsonArray &tools, std::optional<double> temperature, bool stream,
                      const QString &reasoningEffort = {});
Result parse(ApiFormat f, const QByteArray &body);
bool isContextOverflow(int status, const QByteArray &body);   // HTTP 400/413 whose body says the prompt exceeds the context window
bool isVisionUnsupported(int status, const QByteArray &body); // HTTP 400/422 whose body says image/vision input is unsupported
QString visibleText(const QString &content);   // 去掉内联 <think>…</think>（与 parse 同规则）；思考未闭合返回空
QStringList parseModelIds(ApiFormat f, const QByteArray &body);
QString httpErrorText(int status, int lang);

// 流式回复累加器：逐行处理 SSE data:，finish() 重建为该格式的非流式回复体（Ruling 12），交给 parse()
class SseAccumulator {
public:
    explicit SseAccumulator(ApiFormat f) : m_format(f) {}
    QString feed(const QByteArray &bytes);   // returns newly arrived display text (may be empty); buffers partial lines
    QByteArray finish();                     // non-streaming-shaped body (Ruling 12); non-SSE input returned unchanged
    void setEventStream(bool isEventStream) { m_eventStream = isEventStream; }   // false → feed only buffers, finish returns raw (Ruling 11)
private:
    QString line(const QByteArray &raw);     // one SSE line → newly arrived display text
    ApiFormat m_format;
    bool m_eventStream = true;
    QByteArray m_buffer;                     // SSE：未完整的行；非 SSE：整个回复体
    QString m_text, m_reasoning;             // Chat 正文/推理
    QJsonArray m_items;                      // Chat tool_calls / Responses output_item.done / Anthropic 块 / Gemini parts
    QHash<int, QString> m_parts;             // 按 m_items 下标累加的增量（参数/文本/思考），finish 时写回
    QJsonObject m_response;                  // Responses response.completed|incomplete
    QJsonObject m_usage;                     // Chat usage / Anthropic message_start+message_delta usage / Gemini 最后一个 usageMetadata
    QJsonObject m_error;                    // 流中 error / response.failed / {"error":{...}} 事件
};
}
