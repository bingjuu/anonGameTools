#include "detail/ImageOcrEngineInternal.h"

#include "image_translate/OrtDynamicLoader.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace imgtr::ocr_detail {

using ort_loader::MinimalOrtApi;
using ort_loader::OrtMemoryInfo;
using ort_loader::OrtSession;
using ort_loader::OrtStatus;
using ort_loader::OrtValue;

namespace {

struct OnnxPpOcrAssets {
    QString dllPath;
    QString detModelPath;
    QString recModelPath;
    QString dictPath;

    bool valid() const
    {
        auto okFile = [](const QString &p) {
            const QFileInfo fi(p);
            return !p.isEmpty() && fi.exists() && fi.isFile() && fi.size() > 0;
        };
        return okFile(dllPath) && okFile(detModelPath) && okFile(recModelPath) && okFile(dictPath);
    }
};

OnnxPpOcrAssets locateOnnxPpOcrAssets(const QString &vendorImageTranslateDir)
{
    const QStringList baseDirs = ort_loader::candidateVendorSubdirs(vendorImageTranslateDir);

    OnnxPpOcrAssets assets;
    for (const QString &dir : baseDirs) {
        if (assets.dllPath.isEmpty()) {
            const QString cand = dir + QStringLiteral("/onnxruntime.dll");
            if (QFileInfo::exists(cand) && QFileInfo(cand).isFile())
                assets.dllPath = cand;
        }
        for (const QString &sub : {dir + QStringLiteral("/ppocr_v5"), dir}) {
            if (assets.detModelPath.isEmpty()) {
                for (const char *name : {"ch_PP-OCRv5_mobile_det.onnx", "det.onnx"}) {
                    const QString p = sub + QLatin1Char('/') + QLatin1String(name);
                    if (QFileInfo::exists(p) && QFileInfo(p).size() > 0) {
                        assets.detModelPath = p;
                        break;
                    }
                }
            }
            if (assets.recModelPath.isEmpty()) {
                for (const char *name : {"ch_PP-OCRv5_rec_mobile_infer.onnx", "rec.onnx"}) {
                    const QString p = sub + QLatin1Char('/') + QLatin1String(name);
                    if (QFileInfo::exists(p) && QFileInfo(p).size() > 0) {
                        assets.recModelPath = p;
                        break;
                    }
                }
            }
            if (assets.dictPath.isEmpty()) {
                for (const char *name : {"ppocrv5_dict.txt", "ppocr_keys_v1.txt"}) {
                    const QString p = sub + QLatin1Char('/') + QLatin1String(name);
                    if (QFileInfo::exists(p) && QFileInfo(p).size() > 0) {
                        assets.dictPath = p;
                        break;
                    }
                }
            }
        }
    }
    return assets;
}

#ifdef Q_OS_WIN
struct CachedPpOcrContext {
    const MinimalOrtApi *ort = nullptr;
    OrtSession *detSession = nullptr;
    OrtSession *recSession = nullptr;
    OrtMemoryInfo *memInfo = nullptr;
    std::string detInName;
    std::string detOutName;
    std::string recInName;
    std::string recOutName;
    QStringList dict;
};

QHash<QString, std::shared_ptr<const CachedPpOcrContext>> &ppOcrSessionCache()
{
    static auto *s_sessions = new QHash<QString, std::shared_ptr<const CachedPpOcrContext>>();
    return *s_sessions;
}

bool getOrCreatePpOcrContext(const OnnxPpOcrAssets &assets,
                             std::shared_ptr<const CachedPpOcrContext> &outCtx,
                             QString &errOut)
{
    const QString dllKey = ort_loader::normalizeCachePath(assets.dllPath);
    const QString ctxKey = dllKey
                           + QChar(u'\0') + ort_loader::normalizeCachePath(assets.detModelPath)
                           + QChar(u'\0') + ort_loader::normalizeCachePath(assets.recModelPath)
                           + QChar(u'\0') + ort_loader::normalizeCachePath(assets.dictPath);

    std::lock_guard<std::mutex> lock(ort_loader::cacheMutex());
    auto &sessions = ppOcrSessionCache();
    if (const auto it = sessions.constFind(ctxKey); it != sessions.constEnd()) {
        outCtx = it.value();
        return true;
    }

    ort_loader::PinnedOrtRuntime rt;
    if (!ort_loader::ensurePinnedOrtRuntimeLocked(assets.dllPath, rt, &errOut))
        return false;

    QStringList dict;
    {
        QFile df(assets.dictPath);
        if (!df.open(QIODevice::ReadOnly | QIODevice::Text)) {
            errOut = QStringLiteral("Cannot open PP-OCRv5 dictionary: %1").arg(assets.dictPath);
            return false;
        }
        while (!df.atEnd()) {
            QString line = QString::fromUtf8(df.readLine());
            while (line.endsWith(QLatin1Char('\n')) || line.endsWith(QLatin1Char('\r')))
                line.chop(1);
            dict.append(line);
        }
    }

    OrtSession *detSession = nullptr;
    OrtSession *recSession = nullptr;
    std::vector<std::string> detInNames, detOutNames, recInNames, recOutNames;
    if (!ort_loader::createOrtSessionWithIoNames(
            rt, assets.detModelPath, 1, 1, detSession, detInNames, detOutNames, errOut)) {
        return false;
    }
    if (!ort_loader::createOrtSessionWithIoNames(
            rt, assets.recModelPath, 1, 1, recSession, recInNames, recOutNames, errOut)) {
        rt.ort->ReleaseSession(detSession);
        return false;
    }

    auto ctx = std::make_shared<CachedPpOcrContext>();
    ctx->ort = rt.ort;
    ctx->detSession = detSession;
    ctx->recSession = recSession;
    ctx->memInfo = rt.memInfo;
    ctx->detInName = detInNames[0];
    ctx->detOutName = detOutNames[0];
    ctx->recInName = recInNames[0];
    ctx->recOutName = recOutNames[0];
    ctx->dict = std::move(dict);
    sessions.insert(ctxKey, ctx);
    outCtx = std::move(ctx);
    return true;
}
#endif

} // namespace

bool isOnnxPpOcrAvailableImpl(const QString &vendorImageTranslateDir)
{
#ifdef Q_OS_WIN
    const OnnxPpOcrAssets assets = locateOnnxPpOcrAssets(vendorImageTranslateDir);
    if (!assets.valid())
        return false;
    const MinimalOrtApi *ort = nullptr;
    return ort_loader::ensurePinnedOrtDll(assets.dllPath, ort, nullptr);
#else
    Q_UNUSED(vendorImageTranslateDir);
    return false;
#endif
}

bool recognizeOnnxPpOcr(const QImage &srcImage,
                        const QString &vendorDir,
                        const std::atomic<bool> &cancelFlag,
                        ImageOcrResult &out)
{
    out.usedBackend = OcrBackendKind::OnnxPpOcr;
#ifndef Q_OS_WIN
    Q_UNUSED(srcImage);
    Q_UNUSED(vendorDir);
    Q_UNUSED(cancelFlag);
    out.error = QStringLiteral("Dynamic ONNX Runtime OCR is only supported on Windows.");
    return false;
#else
    const OnnxPpOcrAssets assets = locateOnnxPpOcrAssets(vendorDir);
    if (!assets.valid()) {
        out.error = QStringLiteral(
            "ONNX PP-OCRv5 assets not installed (expected onnxruntime.dll + ppocr_v5 models under vendor/image-translate/).");
        return false;
    }

    std::shared_ptr<const CachedPpOcrContext> ctx;
    if (!getOrCreatePpOcrContext(assets, ctx, out.error) || !ctx)
        return false;

    const MinimalOrtApi *ort = ctx->ort;
    OrtSession *detSession = ctx->detSession;
    OrtSession *recSession = ctx->recSession;
    OrtMemoryInfo *memInfo = ctx->memInfo;
    const char *detInName = ctx->detInName.c_str();
    const char *detOutName = ctx->detOutName.c_str();
    const char *recInName = ctx->recInName.c_str();
    const char *recOutName = ctx->recOutName.c_str();
    const QStringList &dict = ctx->dict;

    auto checkStatus = [&](OrtStatus *st, const char *step) -> bool {
        return ort_loader::checkOrtStatus(ort, st, step, out.error);
    };

    // 1. Prepare detection input (multiple of 32, max side <= 960)
    const QImage rgbSrc = srcImage.convertToFormat(QImage::Format_RGB888);
    const int origW = rgbSrc.width();
    const int origH = rgbSrc.height();
    const double ratio = std::min(1.0, 960.0 / double(std::max(origW, origH)));
    const int detWpx = std::max(32, ((static_cast<int>(std::round(origW * ratio)) + 31) / 32) * 32);
    const int detHpx = std::max(32, ((static_cast<int>(std::round(origH * ratio)) + 31) / 32) * 32);
    const QImage detImg = rgbSrc.scaled(detWpx, detHpx, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    std::vector<float> detInput(static_cast<size_t>(3) * detHpx * detWpx);
    constexpr float kMean[3] = {0.485f, 0.456f, 0.406f};
    constexpr float kStd[3] = {0.229f, 0.224f, 0.225f};
    const size_t detPlane = static_cast<size_t>(detHpx) * detWpx;
    for (int y = 0; y < detHpx; ++y) {
        const uchar *row = detImg.constScanLine(y);
        for (int x = 0; x < detWpx; ++x) {
            const size_t idx = static_cast<size_t>(y) * detWpx + x;
            detInput[0 * detPlane + idx] = (row[x * 3 + 0] / 255.0f - kMean[0]) / kStd[0];
            detInput[1 * detPlane + idx] = (row[x * 3 + 1] / 255.0f - kMean[1]) / kStd[1];
            detInput[2 * detPlane + idx] = (row[x * 3 + 2] / 255.0f - kMean[2]) / kStd[2];
        }
    }

    const int64_t detShape[4] = {1, 3, detHpx, detWpx};
    OrtValue *detInTensor = nullptr;
    OrtValue *detOutTensor = nullptr;
    if (!checkStatus(ort->CreateTensorWithDataAsOrtValue(
            memInfo, detInput.data(), detInput.size() * sizeof(float), detShape, 4, 1 /*FLOAT*/, &detInTensor),
            "CreateDetTensor")) {
        return false;
    }
    const OrtStatus *detRunSt = ort->Run(detSession, nullptr, &detInName, &detInTensor, 1, &detOutName, 1, &detOutTensor);
    ort->ReleaseValue(detInTensor);
    if (!checkStatus(const_cast<OrtStatus *>(detRunSt), "RunDet")) {
        if (detOutTensor) ort->ReleaseValue(detOutTensor);
        return false;
    }

    QVector<int64_t> detOutDims;
    float *detProb = nullptr;
    if (!ort_loader::extractTensorFloatDataAndShape(ort, detOutTensor, "DetOutput", detOutDims, detProb, out.error)) {
        if (detOutTensor) ort->ReleaseValue(detOutTensor);
        return false;
    }

    if (detOutDims.size() > 4
        || (detOutDims.size() >= 3 && detOutDims[0] != 1)
        || (detOutDims.size() == 4 && detOutDims[1] != 1)) {
        out.error = QStringLiteral("Unexpected DBNet output tensor shape");
        ort->ReleaseValue(detOutTensor);
        return false;
    }
    const int64_t mapH64 = detOutDims[detOutDims.size() - 2];
    const int64_t mapW64 = detOutDims[detOutDims.size() - 1];
    if (mapH64 <= 0 || mapW64 <= 0 || mapH64 > 32768 || mapW64 > 32768) {
        out.error = QStringLiteral("Invalid DBNet output probability map dimensions: %1x%2")
                        .arg(mapW64).arg(mapH64);
        ort->ReleaseValue(detOutTensor);
        return false;
    }

    const QVector<QRect> boxes = ImageOcrEngine::decodeDbNetProbMap(
        detProb, static_cast<int>(mapW64), static_cast<int>(mapH64), srcImage.size());
    ort->ReleaseValue(detOutTensor);

    // 2. Run CRNN recognition for each detected box (height 48)
    for (const QRect &box : boxes) {
        if (cancelFlag.load()) {
            out.error = QStringLiteral("Cancelled");
            return false;
        }
        const QImage crop = rgbSrc.copy(box);
        if (crop.isNull())
            continue;
        constexpr int kRecH = 48;
        const double aspect = double(crop.width()) / double(std::max(1, crop.height()));
        const int recWpx = std::clamp(((static_cast<int>(std::round(kRecH * aspect)) + 3) / 4) * 4, 16, 640);
        const QImage recImg = crop.scaled(recWpx, kRecH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

        std::vector<float> recInput(static_cast<size_t>(3) * kRecH * recWpx);
        const size_t recPlane = static_cast<size_t>(kRecH) * recWpx;
        for (int y = 0; y < kRecH; ++y) {
            const uchar *row = recImg.constScanLine(y);
            for (int x = 0; x < recWpx; ++x) {
                const size_t idx = static_cast<size_t>(y) * recWpx + x;
                recInput[0 * recPlane + idx] = (row[x * 3 + 0] / 255.0f - 0.5f) / 0.5f;
                recInput[1 * recPlane + idx] = (row[x * 3 + 1] / 255.0f - 0.5f) / 0.5f;
                recInput[2 * recPlane + idx] = (row[x * 3 + 2] / 255.0f - 0.5f) / 0.5f;
            }
        }

        const int64_t recShape[4] = {1, 3, kRecH, recWpx};
        OrtValue *recInTensor = nullptr;
        OrtValue *recOutTensor = nullptr;
        if (!checkStatus(ort->CreateTensorWithDataAsOrtValue(
                memInfo, recInput.data(), recInput.size() * sizeof(float), recShape, 4, 1 /*FLOAT*/, &recInTensor),
                "CreateRecTensor")) {
            return false;
        }
        const OrtStatus *recRunSt = ort->Run(recSession, nullptr, &recInName, &recInTensor, 1, &recOutName, 1, &recOutTensor);
        ort->ReleaseValue(recInTensor);
        if (!checkStatus(const_cast<OrtStatus *>(recRunSt), "RunRec")) {
            if (recOutTensor) ort->ReleaseValue(recOutTensor);
            return false;
        }

        QVector<int64_t> recOutDims;
        float *logits = nullptr;
        if (!ort_loader::extractTensorFloatDataAndShape(ort, recOutTensor, "RecOutput", recOutDims, logits, out.error)) {
            if (recOutTensor) ort->ReleaseValue(recOutTensor);
            return false;
        }

        if (recOutDims.size() >= 3 && recOutDims.size() <= 4 && recOutDims[0] == 1) {
            const int64_t timeSteps64 = recOutDims[recOutDims.size() - 2];
            const int64_t numClasses64 = recOutDims[recOutDims.size() - 1];
            if (timeSteps64 > 0 && numClasses64 > 0
                && timeSteps64 <= (std::numeric_limits<int>::max)()
                && numClasses64 <= (std::numeric_limits<int>::max)()) {
                double conf = 0.0;
                const QString text = ImageOcrEngine::decodeCtcGreedy(
                    logits, static_cast<int>(timeSteps64), static_cast<int>(numClasses64), dict, &conf).trimmed();
                if (!text.isEmpty()) {
                    OcrTextBlock block;
                    block.bbox = box;
                    block.text = text;
                    block.confidence = conf;
                    block.vertical = (box.height() > box.width() * 1.6) && (text.size() >= 2);
                    out.blocks.append(block);
                }
            }
        }
        ort->ReleaseValue(recOutTensor);
    }

    out.ok = true;
    return true;
#endif
}

} // namespace imgtr::ocr_detail
