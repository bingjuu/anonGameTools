#include "image_translate/ImageInpainter.h"
#include "detail/ImageInpainterInternal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace imgtr {

using inpainter_detail::Plane3;

namespace {

struct RingPixel {
    int x = 0;
    int y = 0;
    int r = 0;
    int g = 0;
    int b = 0;
    int a = 0;
};

double srgbChannelToLinear(int c)
{
    const double v = double(c) / 255.0;
    return (v <= 0.03928) ? (v / 12.92) : std::pow((v + 0.055) / 1.055, 2.4);
}

double relativeLuminance(const QColor &c)
{
    return 0.2126 * srgbChannelToLinear(c.red())
           + 0.7152 * srgbChannelToLinear(c.green())
           + 0.0722 * srgbChannelToLinear(c.blue());
}

double perceptualLuminance255(int r, int g, int b)
{
    return 0.2126 * double(r) + 0.7152 * double(g) + 0.0722 * double(b);
}

double wcagContrast(const QColor &a, const QColor &b)
{
    const double l1 = relativeLuminance(a);
    const double l2 = relativeLuminance(b);
    return (std::max(l1, l2) + 0.05) / (std::min(l1, l2) + 0.05);
}

int medianOfIntVector(std::vector<int> &vals)
{
    if (vals.empty())
        return 0;
    const size_t mid = vals.size() / 2;
    std::nth_element(vals.begin(), vals.begin() + static_cast<ptrdiff_t>(mid), vals.end());
    return vals[mid];
}

QColor medianColorOfPixels(const std::vector<QRgb> &pixels)
{
    if (pixels.empty())
        return Qt::white;
    std::vector<int> rs, gs, bs;
    rs.reserve(pixels.size());
    gs.reserve(pixels.size());
    bs.reserve(pixels.size());
    for (const QRgb px : pixels) {
        rs.push_back(qRed(px));
        gs.push_back(qGreen(px));
        bs.push_back(qBlue(px));
    }
    return QColor(medianOfIntVector(rs), medianOfIntVector(gs), medianOfIntVector(bs), 255);
}

bool solveLinear3x3(double A[3][3], double b[3], double xOut[3])
{
    for (int i = 0; i < 3; ++i)
        A[i][i] += 1e-6;

    for (int col = 0; col < 3; ++col) {
        int pivot = col;
        double best = std::abs(A[col][col]);
        for (int row = col + 1; row < 3; ++row) {
            if (std::abs(A[row][col]) > best) {
                best = std::abs(A[row][col]);
                pivot = row;
            }
        }
        if (best < 1e-12)
            return false;
        if (pivot != col) {
            for (int j = col; j < 3; ++j)
                std::swap(A[col][j], A[pivot][j]);
            std::swap(b[col], b[pivot]);
        }
        const double inv = 1.0 / A[col][col];
        for (int row = col + 1; row < 3; ++row) {
            const double factor = A[row][col] * inv;
            for (int j = col; j < 3; ++j)
                A[row][j] -= factor * A[col][j];
            b[row] -= factor * b[col];
        }
    }

    for (int row = 2; row >= 0; --row) {
        double sum = b[row];
        for (int j = row + 1; j < 3; ++j)
            sum -= A[row][j] * xOut[j];
        xOut[row] = sum / A[row][row];
    }
    return true;
}

void fitRgbPlanes(const std::vector<RingPixel> &ring,
                  const QRect &regionRect,
                  const QColor &fallbackRgb,
                  Plane3 &outR,
                  Plane3 &outG,
                  Plane3 &outB,
                  double &outMaxResidualStd)
{
    const double cx = double(regionRect.left() + regionRect.right()) * 0.5;
    const double cy = double(regionRect.top() + regionRect.bottom()) * 0.5;
    outR = {cx, cy, double(fallbackRgb.red()), 0.0, 0.0};
    outG = {cx, cy, double(fallbackRgb.green()), 0.0, 0.0};
    outB = {cx, cy, double(fallbackRgb.blue()), 0.0, 0.0};
    outMaxResidualStd = 0.0;
    if (ring.size() < 6)
        return;

    auto fitSingle = [&](auto getter, Plane3 &plane) {
        double M[3][3]{};
        double rhs[3]{};
        for (const RingPixel &p : ring) {
            const double dx = double(p.x) - cx;
            const double dy = double(p.y) - cy;
            const double v = double(getter(p));
            const double row[3] = {1.0, dx, dy};
            for (int i = 0; i < 3; ++i) {
                rhs[i] += row[i] * v;
                for (int j = 0; j < 3; ++j)
                    M[i][j] += row[i] * row[j];
            }
        }
        double sol[3]{};
        if (solveLinear3x3(M, rhs, sol)) {
            plane.a0 = sol[0];
            plane.ax = sol[1];
            plane.ay = sol[2];
        }
    };

    fitSingle([](const RingPixel &p) { return p.r; }, outR);
    fitSingle([](const RingPixel &p) { return p.g; }, outG);
    fitSingle([](const RingPixel &p) { return p.b; }, outB);

    double sumSqR = 0.0, sumSqG = 0.0, sumSqB = 0.0;
    for (const RingPixel &p : ring) {
        const double dx = double(p.x) - cx;
        const double dy = double(p.y) - cy;
        const double er = double(p.r) - (outR.a0 + outR.ax * dx + outR.ay * dy);
        const double eg = double(p.g) - (outG.a0 + outG.ax * dx + outG.ay * dy);
        const double eb = double(p.b) - (outB.a0 + outB.ax * dx + outB.ay * dy);
        sumSqR += er * er;
        sumSqG += eg * eg;
        sumSqB += eb * eb;
    }
    const double n = double(ring.size());
    outMaxResidualStd = std::sqrt(std::max({sumSqR / n, sumSqG / n, sumSqB / n}));
}

bool isInsideOtherBlock(int x, int y, int selfIndex, const QRect &selfInner, const QVector<QRect> &allBlocks)
{
    if (selfIndex < 0 && selfInner.contains(x, y))
        return false;
    for (int j = 0; j < allBlocks.size(); ++j) {
        if (j == selfIndex)
            continue;
        const QRect &b = allBlocks.at(j);
        if (b.isValid() && b.contains(x, y))
            return true;
    }
    return false;
}

std::vector<RingPixel> collectBorderRing(const QImage &origArgb32,
                                         const QRect &regionRect,
                                         const QVector<QRect> &allBlocks,
                                         int selfIndex = -1)
{
    std::vector<RingPixel> ring;
    const QRect imgRect = origArgb32.rect();
    const QRect r = regionRect.intersected(imgRect);
    if (!r.isValid())
        return ring;

    const QRect outer = r.adjusted(-3, -3, 3, 3).intersected(imgRect);
    const QRect selfInner = r.adjusted(2, 2, -2, -2);
    ring.reserve(static_cast<size_t>((outer.width() + outer.height()) * 8));

    auto pushPixel = [&](int x, int y) {
        const QRgb px = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(y))[x];
        ring.push_back({x, y, qRed(px), qGreen(px), qBlue(px), qAlpha(px)});
    };

    // Pass 1: 3px exterior border outside regionRect (excluding any text bbox).
    for (int y = outer.top(); y <= outer.bottom(); ++y) {
        for (int x = outer.left(); x <= outer.right(); ++x) {
            if (r.contains(x, y))
                continue;
            bool inBlock = false;
            for (const QRect &b : allBlocks) {
                if (b.isValid() && b.contains(x, y)) {
                    inBlock = true;
                    break;
                }
            }
            if (!inBlock)
                pushPixel(x, y);
        }
    }

    // Pass 2: if image edge clipped exterior samples, add outer 2px rim inside regionRect.
    if (ring.size() < 16) {
        for (int y = r.top(); y <= r.bottom(); ++y) {
            for (int x = r.left(); x <= r.right(); ++x) {
                const bool onRim = (x < r.left() + 2 || x > r.right() - 2
                                    || y < r.top() + 2 || y > r.bottom() - 2);
                if (!onRim)
                    continue;
                if (!isInsideOtherBlock(x, y, selfIndex, selfInner, allBlocks))
                    pushPixel(x, y);
            }
        }
    }

    return ring;
}

void dilateMaskInPlace(QByteArray &mask, int w, int h, int radiusPx)
{
    if (w <= 0 || h <= 0 || radiusPx <= 0)
        return;
    QByteArray tmp(w * h, 0);
    for (int pass = 0; pass < radiusPx; ++pass) {
        std::fill(tmp.begin(), tmp.end(), char(0));
        const char *src = mask.constData();
        char *dst = tmp.data();
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (src[y * w + x] == 0)
                    continue;
                const int y0 = std::max(0, y - 1);
                const int y1 = std::min(h - 1, y + 1);
                const int x0 = std::max(0, x - 1);
                const int x1 = std::min(w - 1, x + 1);
                for (int ny = y0; ny <= y1; ++ny) {
                    for (int nx = x0; nx <= x1; ++nx)
                        dst[ny * w + nx] = 1;
                }
            }
        }
        mask.swap(tmp);
    }
}

} // namespace

TextStyleSample inpainter_detail::analyzeRegionInternal(const QImage &origArgb32,
                                                        const QRect &regionRect,
                                                        const QRect &coreSeedRect,
                                                        const QVector<QRect> &allBlocks,
                                                        int selfIndex,
                                                        QByteArray &outTightMask,
                                                        Plane3 &outPlaneR,
                                                        Plane3 &outPlaneG,
                                                        Plane3 &outPlaneB,
                                                        double &outMaxResidualStd)
{
    TextStyleSample style;
    const QRect r = regionRect.intersected(origArgb32.rect());
    if (!r.isValid()) {
        outTightMask.clear();
        outMaxResidualStd = 0.0;
        return style;
    }

    const int w = r.width();
    const int h = r.height();
    outTightMask.fill(0, w * h);

    const std::vector<RingPixel> rawRing = collectBorderRing(origArgb32, r, allBlocks, selfIndex);
    std::vector<int> alphas;
    alphas.reserve(rawRing.size());
    for (const RingPixel &p : rawRing)
        alphas.push_back(p.a);
    const int medianRingAlpha = alphas.empty() ? 0 : medianOfIntVector(alphas);

    // Case A: Transparent-background text sprite (medianRingAlpha < 16)
    if (medianRingAlpha < 16) {
        style.transparentBgSprite = true;
        style.ringBgColor = QColor(0, 0, 0, 0);
        outMaxResidualStd = 0.0;

        std::vector<QRgb> interiorOpaque;
        std::vector<QRgb> boundaryOpaque;
        std::vector<QRgb> allOpaque;

        for (int ly = 0; ly < h; ++ly) {
            const QRgb *row = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(r.top() + ly));
            for (int lx = 0; lx < w; ++lx) {
                const QRgb px = row[r.left() + lx];
                const int a = qAlpha(px);
                if (a >= 8)
                    outTightMask[ly * w + lx] = 1;
                if (a >= 128) {
                    allOpaque.push_back(px);
                    bool touchesTransparent = false;
                    for (int dy = -1; dy <= 1 && !touchesTransparent; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            if (dx == 0 && dy == 0)
                                continue;
                            const int nx = r.left() + lx + dx;
                            const int ny = r.top() + ly + dy;
                            if (!origArgb32.rect().contains(nx, ny)) {
                                touchesTransparent = true;
                                break;
                            }
                            const QRgb np = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(ny))[nx];
                            if (qAlpha(np) < 64) {
                                touchesTransparent = true;
                                break;
                            }
                        }
                    }
                    if (touchesTransparent)
                        boundaryOpaque.push_back(px);
                    else
                        interiorOpaque.push_back(px);
                }
            }
        }
        dilateMaskInPlace(outTightMask, w, h, 1);

        style.needsOutline = true;
        if (interiorOpaque.size() >= 10 && boundaryOpaque.size() >= 10) {
            const QColor intColor = medianColorOfPixels(interiorOpaque);
            const QColor bndColor = medianColorOfPixels(boundaryOpaque);
            const double lInt = perceptualLuminance255(intColor.red(), intColor.green(), intColor.blue());
            const double lBnd = perceptualLuminance255(bndColor.red(), bndColor.green(), bndColor.blue());
            if (std::abs(lInt - lBnd) > 36.0) {
                style.textColor = intColor;
                style.outlineColor = bndColor;
            } else {
                style.textColor = intColor;
                style.outlineColor = (lInt > 128.0) ? QColor(18, 16, 24, 235) : QColor(246, 246, 250, 235);
            }
        } else if (!allOpaque.empty()) {
            style.textColor = medianColorOfPixels(allOpaque);
            const double lFg = perceptualLuminance255(
                style.textColor.red(), style.textColor.green(), style.textColor.blue());
            style.outlineColor = (lFg > 128.0) ? QColor(18, 16, 24, 235) : QColor(246, 246, 250, 235);
        } else {
            style.textColor = Qt::white;
            style.outlineColor = QColor(18, 16, 24, 235);
        }
        return style;
    }

    // Mode A (Case B / Case C): Opaque or semi-transparent panel / CG background
    style.transparentBgSprite = false;

    std::vector<RingPixel> ring;
    ring.reserve(rawRing.size());
    std::vector<int> rr, rg, rb;
    for (const RingPixel &p : rawRing) {
        if (p.a >= 16 && std::abs(p.a - medianRingAlpha) <= 24) {
            ring.push_back(p);
            rr.push_back(p.r);
            rg.push_back(p.g);
            rb.push_back(p.b);
        }
    }
    if (ring.empty()) {
        for (const RingPixel &p : rawRing) {
            if (p.a >= 16) {
                ring.push_back(p);
                rr.push_back(p.r);
                rg.push_back(p.g);
                rb.push_back(p.b);
            }
        }
    }
    if (ring.empty()) {
        ring = rawRing;
        for (const RingPixel &p : ring) {
            rr.push_back(p.r);
            rg.push_back(p.g);
            rb.push_back(p.b);
        }
    }

    const QColor medRgb = ring.empty()
                              ? QColor(32, 32, 32, medianRingAlpha)
                              : QColor(medianOfIntVector(rr), medianOfIntVector(rg), medianOfIntVector(rb), medianRingAlpha);
    style.ringBgColor = medRgb;

    fitRgbPlanes(ring, r, medRgb, outPlaneR, outPlaneG, outPlaneB, outMaxResidualStd);
    const bool isFlatOrGradient = (outMaxResidualStd < 12.0);
    const double bgThresh = isFlatOrGradient
                                ? std::clamp(2.8 * outMaxResidualStd + 14.0, 16.0, 44.0)
                                : std::clamp(2.0 * outMaxResidualStd, 26.0, 62.0);

    const QRect seedBox = (coreSeedRect.isValid() ? coreSeedRect : r).intersected(r);
    const QRect selfBox = (selfIndex >= 0 && selfIndex < allBlocks.size())
                              ? allBlocks.at(selfIndex)
                              : seedBox;

    // Mark pixels inside other active blocks (outside selfBox) so adjacent glyphs don't pollute fg sampling
    QByteArray otherFringe(w * h, 0);
    for (int j = 0; j < allBlocks.size(); ++j) {
        if (j == selfIndex)
            continue;
        const QRect ov = allBlocks.at(j).intersected(seedBox);
        if (!ov.isValid())
            continue;
        for (int y = ov.top(); y <= ov.bottom(); ++y) {
            const int ly = y - r.top();
            for (int x = ov.left(); x <= ov.right(); ++x) {
                if (!selfBox.contains(x, y))
                    otherFringe[ly * w + (x - r.left())] = 1;
            }
        }
    }

    struct FgCandidate {
        int lx = 0;
        int ly = 0;
        QRgb px = 0;
        double dist = 0.0;
    };
    std::vector<double> distGrid(static_cast<size_t>(w * h), 0.0);
    std::vector<FgCandidate> fgPixels;
    fgPixels.reserve(static_cast<size_t>(seedBox.width() * seedBox.height() / 3));

    for (int ly = 0; ly < h; ++ly) {
        const int y = r.top() + ly;
        const QRgb *row = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(y));
        for (int lx = 0; lx < w; ++lx) {
            const int x = r.left() + lx;
            const QRgb px = row[x];
            if (qAlpha(px) < 16 || otherFringe[ly * w + lx] != 0)
                continue;
            const int bgR = isFlatOrGradient ? outPlaneR.evalClamped(x, y) : medRgb.red();
            const int bgG = isFlatOrGradient ? outPlaneG.evalClamped(x, y) : medRgb.green();
            const int bgB = isFlatOrGradient ? outPlaneB.evalClamped(x, y) : medRgb.blue();
            const double dr = double(qRed(px) - bgR);
            const double dg = double(qGreen(px) - bgG);
            const double db = double(qBlue(px) - bgB);
            const double d = std::sqrt(dr * dr + dg * dg + db * db);
            distGrid[static_cast<size_t>(ly * w + lx)] = d;

            if (seedBox.contains(x, y) && d > bgThresh) {
                outTightMask[ly * w + lx] = 1;
                fgPixels.push_back({lx, ly, px, d});
            }
        }
    }

    // Fallback if faint text barely exceeded adaptive threshold
    if (fgPixels.size() < 8 && seedBox.isValid()) {
        std::vector<double> seedDists;
        seedDists.reserve(static_cast<size_t>(seedBox.width() * seedBox.height()));
        for (int y = seedBox.top(); y <= seedBox.bottom(); ++y) {
            const QRgb *row = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(y));
            const int ly = y - r.top();
            for (int x = seedBox.left(); x <= seedBox.right(); ++x) {
                const int lx = x - r.left();
                if (qAlpha(row[x]) < 16 || otherFringe[ly * w + lx] != 0)
                    continue;
                seedDists.push_back(distGrid[static_cast<size_t>(ly * w + lx)]);
            }
        }
        if (!seedDists.empty()) {
            const size_t q75 = (seedDists.size() * 3) / 4;
            std::nth_element(seedDists.begin(), seedDists.begin() + static_cast<ptrdiff_t>(q75), seedDists.end());
            const double fallbackThresh = std::max(14.0, seedDists[q75]);
            for (int y = seedBox.top(); y <= seedBox.bottom(); ++y) {
                const QRgb *row = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(y));
                for (int x = seedBox.left(); x <= seedBox.right(); ++x) {
                    const int lx = x - r.left();
                    const int ly = y - r.top();
                    if (qAlpha(row[x]) < 16 || otherFringe[ly * w + lx] != 0)
                        continue;
                    const double d = distGrid[static_cast<size_t>(ly * w + lx)];
                    if (d >= fallbackThresh) {
                        outTightMask[ly * w + lx] = 1;
                        fgPixels.push_back({lx, ly, row[x], d});
                    }
                }
            }
        }
    }

    // Separate glyph core vs outline before dilating tightMask
    std::vector<QRgb> interiorFg;
    std::vector<QRgb> boundaryFg;
    for (const FgCandidate &c : fgPixels) {
        const int lx = c.lx;
        const int ly = c.ly;
        const bool all4 = (lx > 0 && outTightMask[ly * w + (lx - 1)] != 0)
                          && (lx + 1 < w && outTightMask[ly * w + (lx + 1)] != 0)
                          && (ly > 0 && outTightMask[(ly - 1) * w + lx] != 0)
                          && (ly + 1 < h && outTightMask[(ly + 1) * w + lx] != 0);
        if (all4)
            interiorFg.push_back(c.px);
        else
            boundaryFg.push_back(c.px);
    }

    bool detectedOutline = false;
    if (interiorFg.size() >= 8 && boundaryFg.size() >= 8) {
        const QColor intColor = medianColorOfPixels(interiorFg);
        const QColor bndColor = medianColorOfPixels(boundaryFg);
        const double lInt = perceptualLuminance255(intColor.red(), intColor.green(), intColor.blue());
        const double lBnd = perceptualLuminance255(bndColor.red(), bndColor.green(), bndColor.blue());
        const double lBg = perceptualLuminance255(medRgb.red(), medRgb.green(), medRgb.blue());
        // Distinguish real contrasting outline from simple anti-aliased edge blending:
        // Anti-aliased edges sit strictly between L_int and L_bg; a real outline lies on the
        // opposite side of L_bg from L_int (or creates a strong high-contrast rim on busy CGs).
        const bool oppositeSideOfBg = ((lInt - lBg) * (lBnd - lBg) < 0.0) && (std::abs(lBnd - lBg) > 15.0);
        const bool darkerOrBrighterRim =
            (std::abs(lBnd - lBg) > std::abs(lInt - lBg) + 12.0) && (std::abs(lInt - lBnd) > 45.0);
        if ((oppositeSideOfBg && std::abs(lInt - lBnd) > 50.0) || darkerOrBrighterRim) {
            detectedOutline = true;
            style.needsOutline = true;
            style.textColor = intColor;
            style.outlineColor = bndColor;
        }
    }

    if (!detectedOutline) {
        if (!fgPixels.empty()) {
            // Take top 40% strongest foreground pixels by color distance to avoid anti-aliased blending bias.
            std::sort(fgPixels.begin(), fgPixels.end(), [](const FgCandidate &a, const FgCandidate &b) {
                return a.dist > b.dist;
            });
            const size_t keepCount = std::max<size_t>(1, (fgPixels.size() * 2) / 5);
            std::vector<QRgb> strongPixels;
            strongPixels.reserve(keepCount);
            for (size_t i = 0; i < keepCount; ++i)
                strongPixels.push_back(fgPixels[i].px);
            style.textColor = medianColorOfPixels(strongPixels);
        } else {
            const double bgL = perceptualLuminance255(medRgb.red(), medRgb.green(), medRgb.blue());
            style.textColor = (bgL < 128.0) ? Qt::white : QColor(24, 24, 32);
        }

        const double contrast = wcagContrast(style.textColor, medRgb);
        if (contrast < 3.0 || outMaxResidualStd >= 16.0) {
            style.needsOutline = true;
            const double fgL = perceptualLuminance255(
                style.textColor.red(), style.textColor.green(), style.textColor.blue());
            style.outlineColor = (fgL > 120.0) ? QColor(14, 14, 20, 225) : QColor(248, 248, 252, 225);
        }
    }

    // Dilate tightMask by 2px inside regionRect so anti-aliased glyph halos & outlines are cleanly erased.
    dilateMaskInPlace(outTightMask, w, h, 2);
    return style;
}

TextStyleSample ImageInpainter::analyzeRegionStyle(const QImage &origArgb32,
                                                   const QRect &regionRect,
                                                   const QVector<QRect> &allBlocks,
                                                   QByteArray &outTightMask)
{
    const QImage orig = (origArgb32.format() == QImage::Format_ARGB32)
                            ? origArgb32
                            : origArgb32.convertToFormat(QImage::Format_ARGB32);
    Plane3 pr, pg, pb;
    double resStd = 0.0;
    return inpainter_detail::analyzeRegionInternal(orig, regionRect, regionRect, allBlocks, -1, outTightMask, pr, pg, pb, resStd);
}

} // namespace imgtr
