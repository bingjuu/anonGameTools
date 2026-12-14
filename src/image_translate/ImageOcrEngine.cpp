#include "image_translate/ImageOcrEngine.h"
#include "detail/ImageOcrEngineInternal.h"

#include "image_translate/ImageLogoFilter.h"

#include <QElapsedTimer>
#include <algorithm>
#include <cmath>
#include <vector>

namespace imgtr {

QStringList ImageOcrEngine::availableWinRtLanguageTags()
{
    return ocr_detail::queryWinRtLanguageTags();
}

bool ImageOcrEngine::isOnnxPpOcrAvailable(const QString &vendorImageTranslateDir)
{
    return ocr_detail::isOnnxPpOcrAvailableImpl(vendorImageTranslateDir);
}

OcrBackendKind ImageOcrEngine::resolveBackend(const ImageOcrOptions &opts, bool localVlmRunning)
{
    if (opts.preferredBackend != OcrBackendKind::Auto)
        return opts.preferredBackend;
    if (localVlmRunning)
        return OcrBackendKind::LocalVlm;
    if (isOnnxPpOcrAvailable(opts.vendorImageTranslateDir))
        return OcrBackendKind::OnnxPpOcr;
    return OcrBackendKind::WinRtOcr;
}

ImageOcrResult ImageOcrEngine::recognize(const QImage &image,
                                         const ImageOcrOptions &opts,
                                         const std::atomic<bool> &cancelFlag)
{
    QElapsedTimer timer;
    timer.start();

    ImageOcrResult out;
    if (cancelFlag.load()) {
        out.error = QStringLiteral("Cancelled");
        out.elapsedMs = timer.elapsed();
        return out;
    }

    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        out.error = QStringLiteral("Invalid or empty image");
        out.elapsedMs = timer.elapsed();
        return out;
    }

    if (opts.applyLogoFilter && !opts.relPathHint.isEmpty()) {
        const LogoFilterDecision pathDecision = ImageLogoFilter::checkPathHint(opts.relPathHint);
        if (pathDecision.isSkipped) {
            out.ok = true;
            out.filterDecision = pathDecision;
            out.elapsedMs = timer.elapsed();
            return out;
        }
    }

    const bool localVlmRunning = !opts.localVlmBaseUrl.trimmed().isEmpty();
    const OcrBackendKind backend = resolveBackend(opts, localVlmRunning);

    switch (backend) {
    case OcrBackendKind::LocalVlm:
    case OcrBackendKind::CloudVlm:
        ocr_detail::recognizeVlm(image, backend, opts, cancelFlag, out);
        break;
    case OcrBackendKind::OnnxPpOcr:
        ocr_detail::recognizeOnnxPpOcr(image, opts.vendorImageTranslateDir, cancelFlag, out);
        break;
    case OcrBackendKind::WinRtOcr:
    case OcrBackendKind::Auto:
        ocr_detail::recognizeWinRt(image, opts.winRtLangTag, cancelFlag, out);
        break;
    }

    if (out.ok && opts.applyLogoFilter) {
        out.filterDecision = ImageLogoFilter::evaluateLayout(image.size(), out.blocks, opts.relPathHint);
    }

    out.elapsedMs = timer.elapsed();
    return out;
}

QVector<QRect> ImageOcrEngine::decodeDbNetProbMap(const float *probMap,
                                                  int mapW,
                                                  int mapH,
                                                  const QSize &origSize,
                                                  float threshold,
                                                  float unclipRatio)
{
    QVector<QRect> result;
    if (!probMap || mapW <= 0 || mapH <= 0 || !origSize.isValid() || origSize.width() <= 0 || origSize.height() <= 0)
        return result;

    const int total = mapW * mapH;
    std::vector<uint8_t> visited(static_cast<size_t>(total), 0);
    std::vector<int> stack;
    stack.reserve(256);

    const double sx = double(origSize.width()) / double(mapW);
    const double sy = double(origSize.height()) / double(mapH);
    const QRect imgRect(0, 0, origSize.width(), origSize.height());

    for (int y = 0; y < mapH; ++y) {
        for (int x = 0; x < mapW; ++x) {
            const int startIdx = y * mapW + x;
            if (visited[static_cast<size_t>(startIdx)] || probMap[startIdx] < threshold)
                continue;

            visited[static_cast<size_t>(startIdx)] = 1;
            stack.clear();
            stack.push_back(startIdx);

            int minX = x, maxX = x, minY = y, maxY = y;
            int area = 0;

            while (!stack.empty()) {
                const int cur = stack.back();
                stack.pop_back();
                const int cy = cur / mapW;
                const int cx = cur % mapW;
                ++area;
                minX = std::min(minX, cx);
                maxX = std::max(maxX, cx);
                minY = std::min(minY, cy);
                maxY = std::max(maxY, cy);

                for (int dy = -1; dy <= 1; ++dy) {
                    const int ny = cy + dy;
                    if (ny < 0 || ny >= mapH)
                        continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0)
                            continue;
                        const int nx = cx + dx;
                        if (nx < 0 || nx >= mapW)
                            continue;
                        const int nIdx = ny * mapW + nx;
                        if (!visited[static_cast<size_t>(nIdx)] && probMap[nIdx] >= threshold) {
                            visited[static_cast<size_t>(nIdx)] = 1;
                            stack.push_back(nIdx);
                        }
                    }
                }
            }

            const int bw = maxX - minX + 1;
            const int bh = maxY - minY + 1;
            if (bw < 3 || bh < 3 || area < 9)
                continue;

            const double perim = 2.0 * (bw + bh);
            const double expand = std::clamp((double(area) * double(unclipRatio)) / std::max(1.0, perim), 1.0, 12.0);

            const int ox1 = static_cast<int>(std::floor((minX - expand) * sx));
            const int oy1 = static_cast<int>(std::floor((minY - expand) * sy));
            const int ox2 = static_cast<int>(std::ceil((maxX + 1 + expand) * sx));
            const int oy2 = static_cast<int>(std::ceil((maxY + 1 + expand) * sy));
            const QRect box = QRect(ox1, oy1, std::max(1, ox2 - ox1), std::max(1, oy2 - oy1)).intersected(imgRect);
            if (box.isValid())
                result.append(box);
        }
    }

    std::sort(result.begin(), result.end(), [](const QRect &a, const QRect &b) {
        if (std::abs(a.top() - b.top()) > std::min(a.height(), b.height()) / 2)
            return a.top() < b.top();
        return a.left() < b.left();
    });
    return result;
}

QString ImageOcrEngine::decodeCtcGreedy(const float *logits,
                                        int timeSteps,
                                        int numClasses,
                                        const QStringList &dict,
                                        double *avgConfidenceOut)
{
    if (avgConfidenceOut)
        *avgConfidenceOut = 0.0;
    if (!logits || timeSteps <= 0 || numClasses <= 1)
        return {};

    QString out;
    int prevIdx = -1;
    double probSum = 0.0;
    int probCount = 0;

    for (int t = 0; t < timeSteps; ++t) {
        const float *row = logits + static_cast<size_t>(t) * numClasses;
        int bestIdx = 0;
        float maxVal = row[0];
        for (int c = 1; c < numClasses; ++c) {
            if (row[c] > maxVal) {
                maxVal = row[c];
                bestIdx = c;
            }
        }

        if (bestIdx != 0 && bestIdx != prevIdx) {
            // Compute softmax probability for the chosen class
            double expSum = 0.0;
            for (int c = 0; c < numClasses; ++c)
                expSum += std::exp(double(row[c] - maxVal));
            const double p = expSum > 0.0 ? (1.0 / expSum) : 0.0;

            const int dictIdx = bestIdx - 1;
            if (dictIdx >= 0 && dictIdx < dict.size()) {
                out.append(dict.at(dictIdx));
                probSum += p;
                ++probCount;
            } else if (dictIdx == dict.size()) {
                out.append(QLatin1Char(' '));
                probSum += p;
                ++probCount;
            }
        }
        prevIdx = bestIdx;
    }

    if (avgConfidenceOut && probCount > 0)
        *avgConfidenceOut = probSum / double(probCount);
    return out;
}

} // namespace imgtr
