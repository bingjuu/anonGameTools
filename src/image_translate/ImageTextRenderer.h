#pragma once

#include <QImage>
#include <QString>
#include <QVector>
#include <atomic>
#include "image_translate/ImageInpainter.h"
#include "image_translate/ImageTranslateTypes.h"

namespace imgtr {

struct ImageRenderResult {
    QImage image;
    int renderedBlocks = 0;
    int usedLamaBlocks = 0;
    int usedFlatBlocks = 0;
    int usedDiffusionBlocks = 0;
    QString error;
};

// 局部自适应 CJK 排版渲染器：
//   - 优先加载内置 Maple Mono NF CN，缺失时回退 Microsoft YaHei UI / Microsoft YaHei / SimHei
//   - 在原文本框内自动换行与二分查找最大可读字号（支持横排与竖排）
//   - 仅在各文本 regionRect 内合成，保证掩膜外 0 像素漂移；Case 1 面板逐像素回写原始 Alpha
class ImageTextRenderer
{
public:
    // Pre-register bundled font & cache family list on GUI thread before worker threads run.
    static void warmupFonts();

    static QString resolveFontFamily(const QString &preferredFontFamily = QStringLiteral("Maple Mono NF CN"));

    static QImage renderTranslatedBlocks(const QImage &origArgb32,
                                         const QImage &inpaintedArgb32,
                                         const QVector<OcrTextBlock> &blocks,
                                         const QVector<InpaintedBlockContext> &contexts,
                                         const QString &preferredFontFamily = QStringLiteral("Maple Mono NF CN"));

    static ImageRenderResult renderTranslatedImage(const QImage &srcImage,
                                                   const QVector<OcrTextBlock> &blocks,
                                                   const InpaintOptions &inpaintOpts = {},
                                                   const QString &preferredFontFamily = QStringLiteral("Maple Mono NF CN"));

    static ImageRenderResult renderTranslatedImage(const QImage &srcImage,
                                                   const QVector<OcrTextBlock> &blocks,
                                                   const InpaintOptions &inpaintOpts,
                                                   const QString &preferredFontFamily,
                                                   const std::atomic<bool> &cancelFlag);
};

} // namespace imgtr
