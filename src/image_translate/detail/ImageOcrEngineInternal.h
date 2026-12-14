#pragma once

#include "image_translate/ImageOcrEngine.h"

#include <QImage>
#include <QString>
#include <QStringList>
#include <atomic>

namespace imgtr::ocr_detail {

QStringList queryWinRtLanguageTags();

bool recognizeWinRt(const QImage &srcImage,
                    const QString &requestedLangTag,
                    const std::atomic<bool> &cancelFlag,
                    ImageOcrResult &out);

bool isOnnxPpOcrAvailableImpl(const QString &vendorImageTranslateDir);

bool recognizeOnnxPpOcr(const QImage &srcImage,
                        const QString &vendorDir,
                        const std::atomic<bool> &cancelFlag,
                        ImageOcrResult &out);

bool recognizeVlm(const QImage &srcImage,
                  OcrBackendKind backend,
                  const ImageOcrOptions &opts,
                  const std::atomic<bool> &cancelFlag,
                  ImageOcrResult &out);

} // namespace imgtr::ocr_detail
