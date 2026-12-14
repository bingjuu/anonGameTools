#pragma once

#include "image_translate/ImageInpainter.h"

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QRect>
#include <QString>
#include <QVector>
#include <algorithm>
#include <cmath>

namespace imgtr::inpainter_detail {

struct Plane3 {
    double cx = 0.0;
    double cy = 0.0;
    double a0 = 0.0;
    double ax = 0.0;
    double ay = 0.0;

    int evalClamped(int x, int y) const
    {
        const double v = a0 + ax * (double(x) - cx) + ay * (double(y) - cy);
        return std::clamp(static_cast<int>(std::round(v)), 0, 255);
    }
};

TextStyleSample analyzeRegionInternal(const QImage &origArgb32,
                                      const QRect &regionRect,
                                      const QRect &coreSeedRect,
                                      const QVector<QRect> &allBlocks,
                                      int selfIndex,
                                      QByteArray &outTightMask,
                                      Plane3 &outPlaneR,
                                      Plane3 &outPlaneG,
                                      Plane3 &outPlaneB,
                                      double &outMaxResidualStd);

#ifdef Q_OS_WIN
bool tryInpaintLamaPatch(const QImage &origArgb32,
                         QImage &outArgb32,
                         const QRect &r,
                         const QByteArray &tightMask,
                         const QColor &fallbackBgColor,
                         const QString &vendorDir);
#endif

} // namespace imgtr::inpainter_detail
