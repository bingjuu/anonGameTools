#pragma once

#include <QImage>
#include <QStringList>
#include <atomic>
#include "image_translate/ImageTranslateTypes.h"

namespace imgtr {

// 3 级可插拔 OCR 引擎：
//   1. WinRtOcrBackend：Windows 10/11 原生 Windows.Media.Ocr（免下载）
//   2. OnnxPpOcrBackend：运行时动态 LoadLibraryW("onnxruntime.dll") + PP-OCRv5（可选）
//   3. LocalVlm / CloudVlm：经 LlmApi + LocalModelServer --mmproj 进行结构化坐标识别
class ImageOcrEngine
{
public:
    static QStringList availableWinRtLanguageTags();
    static bool isOnnxPpOcrAvailable(const QString &vendorImageTranslateDir = {});
    static OcrBackendKind resolveBackend(const ImageOcrOptions &opts, bool localVlmRunning);

    static ImageOcrResult recognize(const QImage &image,
                                    const ImageOcrOptions &opts,
                                    const std::atomic<bool> &cancelFlag);

    // 公开给单测与内部后处理的纯函数：
    static bool parseVlmOcrJson(const QString &rawText,
                                const QSize &imageSize,
                                QVector<OcrTextBlock> &outBlocks);

    static QVector<QRect> decodeDbNetProbMap(const float *probMap,
                                             int mapW,
                                             int mapH,
                                             const QSize &origSize,
                                             float threshold = 0.3f,
                                             float unclipRatio = 1.5f);

    static QString decodeCtcGreedy(const float *logits,
                                   int timeSteps,
                                   int numClasses,
                                   const QStringList &dict,
                                   double *avgConfidenceOut = nullptr);
};

} // namespace imgtr
