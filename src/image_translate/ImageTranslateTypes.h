#pragma once

#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>
#include <cstdint>
#include "foundation/ConfigManager.h"

namespace imgtr {

enum class OcrBackendKind : uint8_t {
    Auto = 0,
    WinRtOcr,
    OnnxPpOcr,
    LocalVlm,
    CloudVlm
};

struct OcrTextBlock {
    QRect bbox;
    QString text;
    double confidence = 0.0;
    bool vertical = false;
    QString translatedText;
    bool skipped = false;
};

struct LogoFilterDecision {
    bool isSkipped = false;
    QString reasonCode;
    QString reasonDetail;
};

struct ImageOcrResult {
    bool ok = false;
    OcrBackendKind usedBackend = OcrBackendKind::WinRtOcr;
    QVector<OcrTextBlock> blocks;
    LogoFilterDecision filterDecision;
    QString warning;
    QString error;
    qint64 elapsedMs = 0;
};

struct ImageOcrOptions {
    OcrBackendKind preferredBackend = OcrBackendKind::Auto;
    QString winRtLangTag;
    AppConfig llmConfig;
    QString localVlmBaseUrl;
    QString localVlmModelAlias;
    QString localVlmApiKey;
    QString vendorImageTranslateDir;
    bool applyLogoFilter = true;
    QString relPathHint;
};

} // namespace imgtr
