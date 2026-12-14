#pragma once

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QRect>
#include <QString>
#include <QVector>
#include <atomic>
#include <cstdint>
#include "image_translate/ImageTranslateTypes.h"

namespace imgtr {

enum class InpaintMethod : uint8_t {
    None = 0,
    SpriteClear,
    FlatGradient,
    HarmonicDiffusion,
    OnnxLama
};

struct TextStyleSample {
    QColor textColor;
    QColor ringBgColor;
    QColor outlineColor;
    bool needsOutline = false;
    bool transparentBgSprite = false;
};

struct InpaintOptions {
    QString vendorImageTranslateDir;
    bool allowOnnxLama = true;
};

struct InpaintedBlockContext {
    QRect regionRect;
    TextStyleSample style;
    QByteArray tightMask; // 1 byte per pixel in regionRect (row-major, 0 = background, 1 = text mask)
    InpaintMethod method = InpaintMethod::None;
};

// 局部无痕文本擦除器（严格限定在每个文本块的紧凑 ROI 内，掩膜外逐字节零漂移，保留原始 Alpha 通道）：
//   Case A (medianRingAlpha < 16): 透明底精灵文字，仅清零旧字迹掩膜像素
//   Case B (低残差方差平面/渐变): < 5ms 边界环双向/平面线性插值
//   Case C (高方差复杂纹理 CG): 优先可选动态 LaMa ONNX (512x512 局部块)，无模型时回退纯 C++ 剥洋葱调和扩散
class ImageInpainter
{
public:
    static bool isOnnxLamaAvailable(const QString &vendorImageTranslateDir = {});

    static TextStyleSample analyzeRegionStyle(const QImage &origArgb32,
                                                const QRect &regionRect,
                                                const QVector<QRect> &allBlocks,
                                                QByteArray &outTightMask);

    static bool inpaintBlocks(const QImage &origArgb32,
                              const QVector<OcrTextBlock> &blocks,
                              QImage &outArgb32,
                              QVector<InpaintedBlockContext> &outContexts,
                              const InpaintOptions &opts = {});

    static bool inpaintBlocks(const QImage &origArgb32,
                              const QVector<OcrTextBlock> &blocks,
                              QImage &outArgb32,
                              QVector<InpaintedBlockContext> &outContexts,
                              const InpaintOptions &opts,
                              const std::atomic<bool> &cancelFlag);
};

} // namespace imgtr
