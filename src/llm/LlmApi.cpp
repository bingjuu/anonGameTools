#include "llm/LlmApi.h"
#include "llm/ILlmProtocolAdapter.h"
#include "llm/LlmAdapterRegistry.h"
#include "llm/ModelCapabilityTable.h"
#include "detail/LlmAdapterCommon.h"

#include <QJsonDocument>

namespace llm {

ApiFormat formatFromKey(const QString &key)
{
    const ILlmProtocolAdapter *found = LlmAdapterRegistry::byKey(key);
    return found ? found->format() : ApiFormat::Chat;
}

QString formatKey(ApiFormat f)
{
    return LlmAdapterRegistry::adapter(f).key();
}

QString normalizeReasoningEffort(const QString &raw)
{
    const QString norm = raw.trimmed().toLower();
    if (norm == QLatin1String("off")) return QStringLiteral("none");
    static const char *const kCanonical[] = {"none", "minimal", "low", "medium", "high", "xhigh", "max"};
    for (const char *key : kCanonical) {
        if (norm == QLatin1String(key)) return norm;
    }
    return QStringLiteral("default");
}

QString defaultVersion(ApiFormat f)
{
    return LlmAdapterRegistry::adapter(f).defaultVersion();
}

QUrl endpointUrl(ApiFormat f, const QString &base, const QString &model, bool stream)
{
    return LlmAdapterRegistry::adapter(f).endpointUrl(base, model, stream);
}

QUrl listUrl(ApiFormat f, const QString &base)
{
    return LlmAdapterRegistry::adapter(f).listUrl(base);
}

void applyAuth(ApiFormat f, QNetworkRequest &request, const QString &key)
{
    LlmAdapterRegistry::adapter(f).applyAuth(request, key);
}

QJsonObject buildBody(ApiFormat f, const QString &model, const QString &system, const QJsonArray &messages,
                      const QJsonArray &tools, std::optional<double> temperature, bool stream,
                      const QString &reasoningEffort)
{
    return LlmAdapterRegistry::adapter(f).buildBody(
        model, system, messages, tools, temperature, stream,
        normalizeReasoningEffort(reasoningEffort),
        ModelCapabilityTable::resolve(model));
}

Result parse(ApiFormat f, const QByteArray &body)
{
    return LlmAdapterRegistry::adapter(f).parseResponse(body);
}

bool isContextOverflow(int status, const QByteArray &body)
{
    if (status != 400 && status != 413) return false;
    static const char *const needles[] = {
        "context_length_exceeded", "maximum context length", "context length", "context window",
        "prompt is too long", "exceed context limit", "input token count", "tokens exceed",
        "too many tokens", "token limit"
    };
    const QByteArray lower = body.toLower();
    for (const char *needle : needles) {
        if (lower.contains(needle)) return true;
    }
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
    for (const char *topic : topics) {
        if (lower.contains(topic)) { hasTopic = true; break; }
    }
    if (!hasTopic) return false;
    for (const char *reason : reasons) {
        if (lower.contains(reason)) return true;
    }
    return false;
}

QString visibleText(const QString &content)
{
    return detail::stripVisibleThink(content);
}

QStringList parseModelIds(ApiFormat f, const QByteArray &body)
{
    return LlmAdapterRegistry::adapter(f).parseModelIds(body);
}

SseAccumulator::SseAccumulator(ApiFormat f)
    : m_session(LlmAdapterRegistry::adapter(f).createStreamSession())
{}

SseAccumulator::~SseAccumulator() = default;
SseAccumulator::SseAccumulator(SseAccumulator &&other) noexcept = default;
SseAccumulator &SseAccumulator::operator=(SseAccumulator &&other) noexcept = default;

QString SseAccumulator::feed(const QByteArray &bytes)
{
    m_buffer += bytes;
    if (!m_eventStream) return {};
    QString text;
    qsizetype start = 0;
    for (qsizetype end; (end = m_buffer.indexOf('\n', start)) >= 0; start = end + 1) {
        text += line(m_buffer.mid(start, end - start));
    }
    m_buffer.remove(0, start);
    return text;
}

QString SseAccumulator::line(const QByteArray &raw)
{
    if (!m_session) return {};
    const QByteArray trimmed = raw.trimmed();
    if (!trimmed.startsWith("data:")) return {};
    const QJsonObject root = QJsonDocument::fromJson(trimmed.mid(5)).object();
    if (root.isEmpty()) return {};
    return m_session->processEvent(root);
}

QByteArray SseAccumulator::finish()
{
    if (!m_eventStream) return m_buffer;
    const QByteArray tail = std::move(m_buffer);
    m_buffer.clear();
    if (!m_session) return {};
    return m_session->finish(tail);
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
    for (const Explanation &row : table) {
        if (row.status == status) { text = QString::fromUtf8(lang == 1 ? row.chinese : row.english); break; }
    }
    if (text.isEmpty()) {
        text = lang == 1 ? QString::fromUtf8("HTTP %1 —— 请求失败，请确认接口地址可用。").arg(status)
                         : QString("HTTP %1 — request failed; confirm the endpoint is reachable.").arg(status);
    }
    return text;
}

} // namespace llm
