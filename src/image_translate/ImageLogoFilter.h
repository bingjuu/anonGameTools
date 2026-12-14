#pragma once

#include "image_translate/ImageTranslateTypes.h"

namespace imgtr {

// 启发式 Logo / 超大艺术字过滤器（默认启用，可由开关关闭或单图强制试译）。
class ImageLogoFilter
{
public:
    static LogoFilterDecision checkPathHint(const QString &relPath);
    static LogoFilterDecision evaluateLayout(const QSize &imageSize,
                                             const QVector<OcrTextBlock> &blocks,
                                             const QString &relPath = {});
    static bool hasTranslatableText(const QString &text);
};

} // namespace imgtr
