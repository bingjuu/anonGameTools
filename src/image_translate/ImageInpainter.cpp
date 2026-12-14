#include "image_translate/ImageInpainter.h"
#include "detail/ImageInpainterInternal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace imgtr {

using inpainter_detail::Plane3;

namespace {

QByteArray buildExcludedBgMask(const QImage &origArgb32,
                               const QRect &r,
                               const QVector<QRect> &allBlocks,
                               int selfIndex)
{
    const int w = r.width();
    const int h = r.height();
    QByteArray excluded(w * h, 0);

    // Exclude transparent pixels (alpha < 16) so transparent corners (0,0,0,0) never bleed dark halos.
    for (int ly = 0; ly < h; ++ly) {
        const QRgb *origRow = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(r.top() + ly));
        for (int lx = 0; lx < w; ++lx) {
            if (qAlpha(origRow[r.left() + lx]) < 16)
                excluded[ly * w + lx] = 1;
        }
    }

    // Exclude pixels inside any other active block so adjacent glyphs never contaminate background endpoints.
    for (int j = 0; j < allBlocks.size(); ++j) {
        if (j == selfIndex)
            continue;
        const QRect ov = allBlocks.at(j).intersected(r);
        if (!ov.isValid())
            continue;
        for (int y = ov.top(); y <= ov.bottom(); ++y) {
            const int ly = y - r.top();
            for (int x = ov.left(); x <= ov.right(); ++x)
                excluded[ly * w + (x - r.left())] = 1;
        }
    }
    return excluded;
}

// Case B (< 5ms): Directional border-ring interpolation blended with 2D linear plane fit,
// preserving exact original alpha on every pixel.
void inpaintFlatGradientRegion(const QImage &origArgb32,
                               QImage &outArgb32,
                               const QRect &r,
                               const QByteArray &tightMask,
                               const QByteArray &excludedBg,
                               const Plane3 &planeR,
                               const Plane3 &planeG,
                               const Plane3 &planeB)
{
    const int w = r.width();
    const int h = r.height();

    // Precompute horizontal & vertical clean endpoints inside regionRect for each mask pixel.
    std::vector<int> leftClean(static_cast<size_t>(w * h), -1);
    std::vector<int> rightClean(static_cast<size_t>(w * h), -1);
    std::vector<int> topClean(static_cast<size_t>(w * h), -1);
    std::vector<int> bottomClean(static_cast<size_t>(w * h), -1);

    for (int ly = 0; ly < h; ++ly) {
        int last = -1;
        for (int lx = 0; lx < w; ++lx) {
            const int idx = ly * w + lx;
            if (tightMask[idx] == 0 && excludedBg[idx] == 0)
                last = lx;
            else if (tightMask[idx] != 0)
                leftClean[idx] = last;
        }
        last = -1;
        for (int lx = w - 1; lx >= 0; --lx) {
            const int idx = ly * w + lx;
            if (tightMask[idx] == 0 && excludedBg[idx] == 0)
                last = lx;
            else if (tightMask[idx] != 0)
                rightClean[idx] = last;
        }
    }
    for (int lx = 0; lx < w; ++lx) {
        int last = -1;
        for (int ly = 0; ly < h; ++ly) {
            const int idx = ly * w + lx;
            if (tightMask[idx] == 0 && excludedBg[idx] == 0)
                last = ly;
            else if (tightMask[idx] != 0)
                topClean[idx] = last;
        }
        last = -1;
        for (int ly = h - 1; ly >= 0; --ly) {
            const int idx = ly * w + lx;
            if (tightMask[idx] == 0 && excludedBg[idx] == 0)
                last = ly;
            else if (tightMask[idx] != 0)
                bottomClean[idx] = last;
        }
    }

    for (int ly = 0; ly < h; ++ly) {
        const int y = r.top() + ly;
        const QRgb *origRow = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(y));
        QRgb *outRow = reinterpret_cast<QRgb *>(outArgb32.scanLine(y));
        for (int lx = 0; lx < w; ++lx) {
            const int idx = ly * w + lx;
            if (tightMask[idx] == 0)
                continue;

            const int x = r.left() + lx;
            const int origAlpha = qAlpha(origRow[x]);
            if (origAlpha == 0)
                continue;

            const int l = leftClean[idx];
            const int ri = rightClean[idx];
            const int t = topClean[idx];
            const int b = bottomClean[idx];

            double sumW = 0.0;
            double accR = 0.0, accG = 0.0, accB = 0.0;

            if (l >= 0 && ri >= 0 && ri > l) {
                const double span = double(ri - l);
                const double u = double(lx - l) / span;
                const QRgb pL = origRow[r.left() + l];
                const QRgb pR = origRow[r.left() + ri];
                const double weight = 1.0 / std::max(1.0, span);
                accR += weight * (double(qRed(pL)) * (1.0 - u) + double(qRed(pR)) * u);
                accG += weight * (double(qGreen(pL)) * (1.0 - u) + double(qGreen(pR)) * u);
                accB += weight * (double(qBlue(pL)) * (1.0 - u) + double(qBlue(pR)) * u);
                sumW += weight;
            }
            if (t >= 0 && b >= 0 && b > t) {
                const double span = double(b - t);
                const double v = double(ly - t) / span;
                const QRgb pT = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(r.top() + t))[x];
                const QRgb pB = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(r.top() + b))[x];
                const double weight = 1.0 / std::max(1.0, span);
                accR += weight * (double(qRed(pT)) * (1.0 - v) + double(qRed(pB)) * v);
                accG += weight * (double(qGreen(pT)) * (1.0 - v) + double(qGreen(pB)) * v);
                accB += weight * (double(qBlue(pT)) * (1.0 - v) + double(qBlue(pB)) * v);
                sumW += weight;
            }

            // Lightly anchor with global 2D linear plane so isolated edges stay globally consistent
            const double pWeight = (sumW > 0.0) ? (sumW * 0.35) : 1.0;
            accR += pWeight * double(planeR.evalClamped(x, y));
            accG += pWeight * double(planeG.evalClamped(x, y));
            accB += pWeight * double(planeB.evalClamped(x, y));
            sumW += pWeight;

            const int outR = std::clamp(static_cast<int>(std::round(accR / sumW)), 0, 255);
            const int outG = std::clamp(static_cast<int>(std::round(accG / sumW)), 0, 255);
            const int outB = std::clamp(static_cast<int>(std::round(accB / sumW)), 0, 255);
            outRow[x] = qRgba(outR, outG, outB, origAlpha);
        }
    }
}

// Case C2: Pure-C++ localized onion-peel BFS initialization + Gauss-Seidel harmonic diffusion,
// strictly inside regionRect and tightMask (O(regionArea)), preserving exact original alpha.
void inpaintHarmonicDiffusionRegion(const QImage &origArgb32,
                                    QImage &outArgb32,
                                    const QRect &r,
                                    const QByteArray &tightMask,
                                    const QByteArray &excludedBg,
                                    const QColor &fallbackBgColor)
{
    const int w = r.width();
    const int h = r.height();
    const int n = w * h;

    std::vector<float> bufR(static_cast<size_t>(n), 0.0f);
    std::vector<float> bufG(static_cast<size_t>(n), 0.0f);
    std::vector<float> bufB(static_cast<size_t>(n), 0.0f);
    std::vector<uint8_t> known(static_cast<size_t>(n), 0);
    std::vector<int> maskIndices;
    maskIndices.reserve(static_cast<size_t>(n / 2));

    for (int ly = 0; ly < h; ++ly) {
        const QRgb *origRow = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(r.top() + ly));
        for (int lx = 0; lx < w; ++lx) {
            const int idx = ly * w + lx;
            const QRgb px = origRow[r.left() + lx];
            if (tightMask[idx] == 0 && excludedBg[idx] == 0) {
                bufR[idx] = float(qRed(px));
                bufG[idx] = float(qGreen(px));
                bufB[idx] = float(qBlue(px));
                known[idx] = 1;
            } else if (tightMask[idx] != 0) {
                maskIndices.push_back(idx);
            }
        }
    }
    if (maskIndices.empty())
        return;

    // 1. Onion-peel inward BFS propagation from known boundary pixels
    std::vector<uint8_t> queued(static_cast<size_t>(n), 0);
    std::vector<int> queue;
    queue.reserve(maskIndices.size());

    auto hasKnownNeighbor = [&](int lx, int ly) -> bool {
        for (int dy = -1; dy <= 1; ++dy) {
            const int ny = ly + dy;
            if (ny < 0 || ny >= h) continue;
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int nx = lx + dx;
                if (nx < 0 || nx >= w) continue;
                if (known[ny * w + nx])
                    return true;
            }
        }
        return false;
    };

    for (const int idx : maskIndices) {
        const int lx = idx % w;
        const int ly = idx / w;
        if (hasKnownNeighbor(lx, ly)) {
            queued[idx] = 1;
            queue.push_back(idx);
        }
    }

    size_t head = 0;
    while (head < queue.size()) {
        const int idx = queue[head++];
        const int lx = idx % w;
        const int ly = idx / w;

        float wSum = 0.0f, sr = 0.0f, sg = 0.0f, sb = 0.0f;
        for (int dy = -1; dy <= 1; ++dy) {
            const int ny = ly + dy;
            if (ny < 0 || ny >= h) continue;
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int nx = lx + dx;
                if (nx < 0 || nx >= w) continue;
                const int nIdx = ny * w + nx;
                if (known[nIdx]) {
                    const float weight = (dx == 0 || dy == 0) ? 1.0f : 0.7071f;
                    sr += weight * bufR[nIdx];
                    sg += weight * bufG[nIdx];
                    sb += weight * bufB[nIdx];
                    wSum += weight;
                } else if (!queued[nIdx]) {
                    queued[nIdx] = 1;
                    queue.push_back(nIdx);
                }
            }
        }
        if (wSum > 0.0f) {
            bufR[idx] = sr / wSum;
            bufG[idx] = sg / wSum;
            bufB[idx] = sb / wSum;
            known[idx] = 1;
        }
    }

    const float fbR = fallbackBgColor.isValid() ? float(fallbackBgColor.red()) : 32.0f;
    const float fbG = fallbackBgColor.isValid() ? float(fallbackBgColor.green()) : 32.0f;
    const float fbB = fallbackBgColor.isValid() ? float(fallbackBgColor.blue()) : 32.0f;
    for (const int idx : maskIndices) {
        if (!known[idx]) {
            bufR[idx] = fbR;
            bufG[idx] = fbG;
            bufB[idx] = fbB;
            known[idx] = 1;
        }
    }

    // 2. Localized Gauss-Seidel harmonic relaxation strictly on mask pixels
    constexpr int kIterations = 10;
    for (int iter = 0; iter < kIterations; ++iter) {
        for (const int idx : maskIndices) {
            const int lx = idx % w;
            const int ly = idx / w;
            float wSum = 0.0f, sr = 0.0f, sg = 0.0f, sb = 0.0f;
            for (int dy = -1; dy <= 1; ++dy) {
                const int ny = ly + dy;
                if (ny < 0 || ny >= h) continue;
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    const int nx = lx + dx;
                    if (nx < 0 || nx >= w) continue;
                    const int nIdx = ny * w + nx;
                    if (!known[nIdx])
                        continue;
                    const float weight = (dx == 0 || dy == 0) ? 1.0f : 0.7071f;
                    sr += weight * bufR[nIdx];
                    sg += weight * bufG[nIdx];
                    sb += weight * bufB[nIdx];
                    wSum += weight;
                }
            }
            if (wSum > 0.0f) {
                bufR[idx] = sr / wSum;
                bufG[idx] = sg / wSum;
                bufB[idx] = sb / wSum;
            }
        }
    }

    // 3. Write back ONLY tightMask == 1 pixels with exact original alpha
    for (const int idx : maskIndices) {
        const int lx = idx % w;
        const int ly = idx / w;
        const int x = r.left() + lx;
        const int y = r.top() + ly;
        const QRgb origPx = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(y))[x];
        const int origAlpha = qAlpha(origPx);
        if (origAlpha == 0)
            continue;
        QRgb *outRow = reinterpret_cast<QRgb *>(outArgb32.scanLine(y));
        outRow[x] = qRgba(
            std::clamp(static_cast<int>(std::round(bufR[idx])), 0, 255),
            std::clamp(static_cast<int>(std::round(bufG[idx])), 0, 255),
            std::clamp(static_cast<int>(std::round(bufB[idx])), 0, 255),
            origAlpha);
    }
}

} // namespace

bool ImageInpainter::inpaintBlocks(const QImage &origArgb32,
                                   const QVector<OcrTextBlock> &blocks,
                                   QImage &outArgb32,
                                   QVector<InpaintedBlockContext> &outContexts,
                                   const InpaintOptions &opts)
{
    const std::atomic<bool> neverCancel{false};
    return inpaintBlocks(origArgb32, blocks, outArgb32, outContexts, opts, neverCancel);
}

bool ImageInpainter::inpaintBlocks(const QImage &origArgb32,
                                   const QVector<OcrTextBlock> &blocks,
                                   QImage &outArgb32,
                                   QVector<InpaintedBlockContext> &outContexts,
                                   const InpaintOptions &opts,
                                   const std::atomic<bool> &cancelFlag)
{
    outContexts.clear();
    if (cancelFlag.load() || origArgb32.isNull() || origArgb32.width() <= 0 || origArgb32.height() <= 0)
        return false;

    const QImage orig = (origArgb32.format() == QImage::Format_ARGB32)
                            ? origArgb32
                            : origArgb32.convertToFormat(QImage::Format_ARGB32);
    outArgb32 = orig.copy();

    const QRect imgRect = orig.rect();
    QVector<QRect> acceptedBboxes;
    acceptedBboxes.reserve(blocks.size());
    std::vector<int> acceptedIndices(static_cast<size_t>(blocks.size()), -1);
    for (int i = 0; i < blocks.size(); ++i) {
        const OcrTextBlock &b = blocks.at(i);
        if (b.skipped || b.translatedText.trimmed().isEmpty())
            continue;
        const QRect clipped = b.bbox.intersected(imgRect);
        if (clipped.isValid() && clipped.width() > 0 && clipped.height() > 0) {
            acceptedIndices[static_cast<size_t>(i)] = acceptedBboxes.size();
            acceptedBboxes.append(clipped);
        }
    }

    outContexts.resize(blocks.size());

    for (int i = 0; i < blocks.size(); ++i) {
        if (cancelFlag.load())
            return false;

        const OcrTextBlock &b = blocks.at(i);
        if (b.skipped || b.translatedText.trimmed().isEmpty())
            continue;

        const QRect clipped = b.bbox.intersected(imgRect);
        if (!clipped.isValid() || clipped.width() <= 0 || clipped.height() <= 0)
            continue;

        const int pad = std::clamp(
            static_cast<int>(std::round(std::min(clipped.width(), clipped.height()) * 0.08)), 2, 6);
        const QRect regionRect = clipped.adjusted(-pad, -pad, pad, pad).intersected(imgRect);
        if (!regionRect.isValid())
            continue;

        const int selfIndex = acceptedIndices[static_cast<size_t>(i)];

        InpaintedBlockContext &ctx = outContexts[i];
        ctx.regionRect = regionRect;

        Plane3 pr, pg, pb;
        double maxResStd = 0.0;
        ctx.style = inpainter_detail::analyzeRegionInternal(
            orig, regionRect, clipped.adjusted(-1, -1, 1, 1), acceptedBboxes, selfIndex,
            ctx.tightMask, pr, pg, pb, maxResStd);

        const int w = regionRect.width();
        const int h = regionRect.height();

        if (ctx.style.transparentBgSprite) {
            // Case A: Transparent text sprite -> strictly clear old glyph pixels inside tightMask
            ctx.method = InpaintMethod::SpriteClear;
            for (int ly = 0; ly < h; ++ly) {
                QRgb *outRow = reinterpret_cast<QRgb *>(outArgb32.scanLine(regionRect.top() + ly));
                for (int lx = 0; lx < w; ++lx) {
                    if (ctx.tightMask[ly * w + lx] != 0)
                        outRow[regionRect.left() + lx] = qRgba(0, 0, 0, 0);
                }
            }
        } else {
            const QByteArray excludedBg = buildExcludedBgMask(orig, regionRect, acceptedBboxes, selfIndex);
            if (maxResStd < 12.0) {
                // Case B: Flat or linear-gradient UI panel (< 5ms)
                ctx.method = InpaintMethod::FlatGradient;
                inpaintFlatGradientRegion(orig, outArgb32, regionRect, ctx.tightMask, excludedBg, pr, pg, pb);
            } else {
                // Case C: Complex textured CG background (optional dynamic LaMa ONNX, else pure-C++ diffusion)
                bool usedLama = false;
#ifdef Q_OS_WIN
                if (opts.allowOnnxLama) {
                    usedLama = inpainter_detail::tryInpaintLamaPatch(
                        orig, outArgb32, regionRect, ctx.tightMask, ctx.style.ringBgColor,
                        opts.vendorImageTranslateDir);
                }
#else
                Q_UNUSED(opts);
#endif
                if (usedLama) {
                    ctx.method = InpaintMethod::OnnxLama;
                } else {
                    ctx.method = InpaintMethod::HarmonicDiffusion;
                    inpaintHarmonicDiffusionRegion(
                        orig, outArgb32, regionRect, ctx.tightMask, excludedBg, ctx.style.ringBgColor);
                }
            }
        }
    }

    return true;
}

} // namespace imgtr
