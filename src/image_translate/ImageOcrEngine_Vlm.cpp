#include "ImageOcrEngineInternal.h"

#include "LlmApi.h"
#include "LocalModelServer.h"
#include "TranslationServer.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>

namespace imgtr {

namespace {

QString vlmOcrSystemPrompt()
{
    return QStringLiteral(
        "You are a precise game UI/image OCR engine. "
        "Detect every readable text block in the image and return ONLY a compact JSON array with no markdown or commentary. "
        "Each element must be {\"bbox\":[ymin,xmin,ymax,xmax],\"text\":\"...\",\"vertical\":false} "
        "where coordinates are integers in [0,1000] normalized to the image height and width "
        "(0=top/left, 1000=bottom/right). Merge wrapped lines belonging to the same paragraph or UI label. "
        "Set \"vertical\":true only for vertically oriented Japanese/Chinese columns. "
        "If no readable text exists, return [].");
}

QString extractJsonArraySlice(const QString &raw)
{
    QString trimmed = raw.trimmed();
    // Strip ```json ... ``` or ``` ... ``` fences if present
    static const QRegularExpression fenceRe(
        QStringLiteral("```(?:json)?\\s*([\\s\\S]*?)```"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = fenceRe.match(trimmed);
    if (m.hasMatch())
        trimmed = m.captured(1).trimmed();

    QJsonParseError directErr{};
    const QJsonDocument directDoc = QJsonDocument::fromJson(trimmed.toUtf8(), &directErr);
    if (directErr.error == QJsonParseError::NoError && (directDoc.isArray() || directDoc.isObject()))
        return trimmed;

    // String-aware balanced [...] scan so trailing commentary containing [...] cannot break parsing.
    int searchFrom = 0;
    while (searchFrom < trimmed.size()) {
        const int start = trimmed.indexOf(QLatin1Char('['), searchFrom);
        if (start < 0)
            break;

        int depth = 0;
        bool inString = false;
        bool escaped = false;
        int matchEnd = -1;
        for (int i = start; i < trimmed.size(); ++i) {
            const QChar ch = trimmed.at(i);
            if (inString) {
                if (escaped) {
                    escaped = false;
                } else if (ch == QLatin1Char('\\')) {
                    escaped = true;
                } else if (ch == QLatin1Char('"')) {
                    inString = false;
                }
            } else {
                if (ch == QLatin1Char('"')) {
                    inString = true;
                } else if (ch == QLatin1Char('[')) {
                    ++depth;
                } else if (ch == QLatin1Char(']')) {
                    --depth;
                    if (depth == 0) {
                        matchEnd = i;
                        break;
                    }
                }
            }
        }

        if (matchEnd > start) {
            const QString cand = trimmed.mid(start, matchEnd - start + 1);
            QJsonParseError candErr{};
            const QJsonDocument candDoc = QJsonDocument::fromJson(cand.toUtf8(), &candErr);
            if (candErr.error == QJsonParseError::NoError && candDoc.isArray())
                return cand;
        }
        searchFrom = start + 1;
    }

    return trimmed;
}

} // namespace

bool ocr_detail::recognizeVlm(const QImage &srcImage,
                              OcrBackendKind backend,
                              const ImageOcrOptions &opts,
                              const std::atomic<bool> &cancelFlag,
                              ImageOcrResult &out)
{
    out.usedBackend = backend;
    if (cancelFlag.load()) {
        out.error = QStringLiteral("Cancelled");
        return false;
    }

    // Scale a temporary inference copy to <= 1600px longest side; original srcImage is never modified.
    QImage inferImg = srcImage;
    if (inferImg.width() > 1600 || inferImg.height() > 1600) {
        inferImg = inferImg.scaled(1600, 1600, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QByteArray pngBytes;
    {
        QBuffer buf(&pngBytes);
        buf.open(QIODevice::WriteOnly);
        if (!inferImg.save(&buf, "PNG")) {
            out.error = QStringLiteral("Failed to encode image as PNG for VLM OCR");
            return false;
        }
    }
    const QString b64 = QString::fromLatin1(pngBytes.toBase64());

    llm::ApiFormat format = llm::ApiFormat::Chat;
    QString baseUrl;
    QString modelName;
    QString apiKey;

    if (backend == OcrBackendKind::LocalVlm) {
        format = llm::ApiFormat::Chat;
        baseUrl = opts.localVlmBaseUrl.trimmed();
        if (baseUrl.isEmpty())
            baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(LocalModelServer::defaultVlmPort(opts.llmConfig));
        modelName = opts.localVlmModelAlias.trimmed();
        if (modelName.isEmpty())
            modelName = QStringLiteral("paddleocr-vl-1.5");
        apiKey = opts.localVlmApiKey.trimmed();
    } else {
        format = llm::formatFromKey(opts.llmConfig.api_format);
        baseUrl = opts.llmConfig.api_address.trimmed();
        modelName = opts.llmConfig.model_name.trimmed();
        const QStringList keys = opts.llmConfig.api_key.split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (!keys.isEmpty())
            apiKey = keys.first().trimmed();
        if (baseUrl.isEmpty()) {
            out.error = QStringLiteral("Cloud VLM API address is empty");
            return false;
        }
        if (apiKey.isEmpty() && !TranslationServer::isLoopbackUrl(baseUrl)) {
            out.error = QStringLiteral("Cloud VLM API key is empty");
            return false;
        }
    }

    const QJsonArray messages{
        QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), QStringLiteral("Extract all readable text blocks and bounding boxes as JSON.")},
            {QStringLiteral("_image"), QJsonObject{
                {QStringLiteral("mime"), QStringLiteral("image/png")},
                {QStringLiteral("base64"), b64}
            }}
        }
    };
    const QJsonObject body = llm::buildBody(
        format, modelName, vlmOcrSystemPrompt(), messages, {}, 0.1, false);
    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);

    // Request-scoped QNetworkAccessManager on the worker thread (AGENTS.md Rule 6: reply destroyed before manager).
    QNetworkAccessManager http;
    QNetworkRequest req(llm::endpointUrl(format, baseUrl, modelName, false));
    llm::applyAuth(format, req, apiKey);
    const int timeoutMs = opts.llmConfig.timeout_ms > 0 ? opts.llmConfig.timeout_ms : 60000;
    req.setTransferTimeout(std::chrono::milliseconds(timeoutMs));

    const std::unique_ptr<QNetworkReply> reply(http.post(req, payload));
    QEventLoop loop;
    QTimer cancelWatch;
    cancelWatch.setInterval(25);
    bool cancelled = false;
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&cancelWatch, &QTimer::timeout, &loop, [&]() {
        if (cancelFlag.load()) {
            cancelled = true;
            reply->abort();
        }
    });
    cancelWatch.start();
    if (!reply->isFinished()) {
        const auto *app = QCoreApplication::instance();
        const bool onGuiThread = app && (QThread::currentThread() == app->thread());
        loop.exec(onGuiThread ? QEventLoop::ExcludeUserInputEvents : QEventLoop::AllEvents);
    }
    cancelWatch.stop();

    if (cancelled || cancelFlag.load()) {
        out.error = QStringLiteral("Cancelled");
        return false;
    }

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray respBytes = reply->readAll();
    if (reply->error() != QNetworkReply::NoError || (status != 0 && (status < 200 || status >= 300))) {
        if (llm::isVisionUnsupported(status, respBytes)) {
            out.error = QStringLiteral("Selected model rejected image input (HTTP %1: vision unsupported).").arg(status);
        } else {
            out.error = QStringLiteral("VLM OCR HTTP %1: %2")
                            .arg(status)
                            .arg(reply->errorString());
        }
        return false;
    }

    const llm::Result parsed = llm::parse(format, respBytes);
    if (!parsed.ok) {
        out.error = QStringLiteral("VLM OCR returned unrecognized response envelope");
        return false;
    }

    if (!ImageOcrEngine::parseVlmOcrJson(parsed.text, srcImage.size(), out.blocks)) {
        out.error = QStringLiteral("Malformed VLM OCR JSON output");
        return false;
    }

    out.ok = true;
    return true;
}

bool ImageOcrEngine::parseVlmOcrJson(const QString &rawText,
                                     const QSize &imageSize,
                                     QVector<OcrTextBlock> &outBlocks)
{
    outBlocks.clear();
    if (!imageSize.isValid() || imageSize.width() <= 0 || imageSize.height() <= 0)
        return false;

    const QString slice = extractJsonArraySlice(rawText);
    if (slice.isEmpty())
        return false;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(slice.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError)
        return false;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject() && doc.object().value(QStringLiteral("blocks")).isArray()) {
        arr = doc.object().value(QStringLiteral("blocks")).toArray();
    } else {
        return false;
    }

    const int W = imageSize.width();
    const int H = imageSize.height();
    const QRect imgRect(0, 0, W, H);

    for (const QJsonValue &v : arr) {
        if (!v.isObject())
            continue;
        const QJsonObject obj = v.toObject();
        const QString text = obj.value(QStringLiteral("text")).toString().trimmed();
        const QJsonArray bb = obj.value(QStringLiteral("bbox")).toArray();
        if (text.isEmpty() || bb.size() != 4)
            continue;

        if (!bb[0].isDouble() || !bb[1].isDouble() || !bb[2].isDouble() || !bb[3].isDouble())
            continue;

        const double raw0 = bb[0].toDouble();
        const double raw1 = bb[1].toDouble();
        const double raw2 = bb[2].toDouble();
        const double raw3 = bb[3].toDouble();
        if (!std::isfinite(raw0) || !std::isfinite(raw1) || !std::isfinite(raw2) || !std::isfinite(raw3))
            continue;

        // Standard contract from vlmOcrSystemPrompt(): [ymin, xmin, ymax, xmax] normalized in [0..1000].
        const double c0 = std::clamp(raw0, 0.0, 1000.0);
        const double c1 = std::clamp(raw1, 0.0, 1000.0);
        const double c2 = std::clamp(raw2, 0.0, 1000.0);
        const double c3 = std::clamp(raw3, 0.0, 1000.0);

        int y1 = static_cast<int>(std::round(c0 * H / 1000.0));
        int x1 = static_cast<int>(std::round(c1 * W / 1000.0));
        int y2 = static_cast<int>(std::round(c2 * H / 1000.0));
        int x2 = static_cast<int>(std::round(c3 * W / 1000.0));

        if (x2 < x1) std::swap(x1, x2);
        if (y2 < y1) std::swap(y1, y2);

        x1 = std::clamp(x1, 0, W - 1);
        y1 = std::clamp(y1, 0, H - 1);
        x2 = std::clamp(x2, x1 + 1, W);
        y2 = std::clamp(y2, y1 + 1, H);

        const QRect rect = QRect(x1, y1, x2 - x1, y2 - y1).intersected(imgRect);
        if (!rect.isValid())
            continue;

        OcrTextBlock block;
        block.bbox = rect;
        block.text = text;
        block.confidence = obj.value(QStringLiteral("confidence")).toDouble(0.9);
        block.vertical = obj.value(QStringLiteral("vertical")).toBool(false);
        outBlocks.append(block);
    }

    return true;
}

} // namespace imgtr
