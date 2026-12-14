#include "image_translate/ImageInpainter.h"
#include "detail/ImageInpainterInternal.h"

#include "image_translate/OrtDynamicLoader.h"

#include <QFileInfo>
#include <QHash>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace imgtr {

namespace {

struct OnnxLamaAssets {
    QString dllPath;
    QString modelPath;

    bool valid() const
    {
        auto okFile = [](const QString &p) {
            const QFileInfo fi(p);
            return !p.isEmpty() && fi.exists() && fi.isFile() && fi.size() > 0;
        };
        return okFile(dllPath) && okFile(modelPath);
    }
};

OnnxLamaAssets locateOnnxLamaAssets(const QString &vendorImageTranslateDir)
{
    const QStringList baseDirs = ort_loader::candidateVendorSubdirs(vendorImageTranslateDir);
    OnnxLamaAssets assets;
    for (const QString &dir : baseDirs) {
        if (assets.dllPath.isEmpty()) {
            const QString cand = dir + QStringLiteral("/onnxruntime.dll");
            if (QFileInfo::exists(cand) && QFileInfo(cand).isFile())
                assets.dllPath = cand;
        }
        if (assets.modelPath.isEmpty()) {
            for (const QString &sub : {dir, dir + QStringLiteral("/lama")}) {
                for (const char *name : {"inpainting_lama_2025jan.onnx", "lama.onnx", "lama_fp32.onnx"}) {
                    const QString cand = sub + QLatin1Char('/') + QLatin1String(name);
                    if (QFileInfo::exists(cand) && QFileInfo(cand).size() > 0) {
                        assets.modelPath = cand;
                        break;
                    }
                }
                if (!assets.modelPath.isEmpty())
                    break;
            }
        }
    }
    return assets;
}

#ifdef Q_OS_WIN
struct CachedLamaContext {
    const ort_loader::MinimalOrtApi *ort = nullptr;
    ort_loader::OrtSession *session = nullptr;
    ort_loader::OrtMemoryInfo *memInfo = nullptr;
    std::string imageInName;
    std::string maskInName;
    std::string outName;
};

QHash<QString, std::shared_ptr<const CachedLamaContext>> &lamaSessionCache()
{
    static auto *s_sessions = new QHash<QString, std::shared_ptr<const CachedLamaContext>>();
    return *s_sessions;
}

bool getOrCreateLamaContext(const OnnxLamaAssets &assets,
                            std::shared_ptr<const CachedLamaContext> &outCtx,
                            QString &errOut)
{
    const QString ctxKey = ort_loader::normalizeCachePath(assets.dllPath)
                           + QChar(u'\0') + ort_loader::normalizeCachePath(assets.modelPath);

    std::lock_guard<std::mutex> lock(ort_loader::cacheMutex());
    auto &sessions = lamaSessionCache();
    if (const auto it = sessions.constFind(ctxKey); it != sessions.constEnd()) {
        outCtx = it.value();
        return true;
    }

    ort_loader::PinnedOrtRuntime rt;
    if (!ort_loader::ensurePinnedOrtRuntimeLocked(assets.dllPath, rt, &errOut))
        return false;

    ort_loader::OrtSession *session = nullptr;
    std::vector<std::string> inNames, outNames;
    if (!ort_loader::createOrtSessionWithIoNames(
            rt, assets.modelPath, 2, 1, session, inNames, outNames, errOut)) {
        return false;
    }

    auto ctx = std::make_shared<CachedLamaContext>();
    ctx->ort = rt.ort;
    ctx->session = session;
    ctx->memInfo = rt.memInfo;
    // Standard LaMa input names are ("image", "mask"), fallback to positional order if renamed.
    if (inNames[0] == "mask" && inNames[1] == "image") {
        ctx->imageInName = inNames[1];
        ctx->maskInName = inNames[0];
    } else {
        ctx->imageInName = inNames[0];
        ctx->maskInName = inNames[1];
    }
    ctx->outName = outNames[0];
    sessions.insert(ctxKey, ctx);
    outCtx = std::move(ctx);
    return true;
}
#endif

} // namespace

#ifdef Q_OS_WIN
bool inpainter_detail::tryInpaintLamaPatch(const QImage &origArgb32,
                                           QImage &outArgb32,
                                           const QRect &r,
                                           const QByteArray &tightMask,
                                           const QColor &fallbackBgColor,
                                           const QString &vendorDir)
{
    // Extract a local square context patch (up to 1024x1024 around regionRect)
    const int side = std::clamp(std::max(512, std::max(r.width() + 64, r.height() + 64)), 64, 1024);
    int px = r.center().x() - side / 2;
    int py = r.center().y() - side / 2;
    px = std::clamp(px, 0, std::max(0, origArgb32.width() - side));
    py = std::clamp(py, 0, std::max(0, origArgb32.height() - side));
    const QRect patchRect = QRect(px, py, side, side).intersected(origArgb32.rect());
    if (!patchRect.isValid() || !patchRect.contains(r))
        return false;

    const OnnxLamaAssets assets = locateOnnxLamaAssets(vendorDir);
    if (!assets.valid())
        return false;

    std::shared_ptr<const CachedLamaContext> ctx;
    QString err;
    if (!getOrCreateLamaContext(assets, ctx, err) || !ctx)
        return false;

    const QImage patchRgb = origArgb32.copy(patchRect).convertToFormat(QImage::Format_RGB888);
    QImage maskGray(patchRect.size(), QImage::Format_Grayscale8);
    maskGray.fill(0);
    for (int ly = 0; ly < r.height(); ++ly) {
        const int my = (r.top() + ly) - patchRect.top();
        if (my < 0 || my >= maskGray.height()) continue;
        uchar *dst = maskGray.scanLine(my);
        for (int lx = 0; lx < r.width(); ++lx) {
            if (tightMask[ly * r.width() + lx] == 0) continue;
            const int mx = (r.left() + lx) - patchRect.left();
            if (mx >= 0 && mx < maskGray.width())
                dst[mx] = 255;
        }
    }

    constexpr int kLamaSize = 512;
    const QImage patch512 = patchRgb.scaled(kLamaSize, kLamaSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const QImage mask512 = maskGray.scaled(kLamaSize, kLamaSize, Qt::IgnoreAspectRatio, Qt::FastTransformation);

    constexpr size_t kPlane = static_cast<size_t>(kLamaSize) * kLamaSize;
    std::vector<float> imgTensorData(3 * kPlane);
    std::vector<float> maskTensorData(kPlane);
    for (int y = 0; y < kLamaSize; ++y) {
        const uchar *rgbRow = patch512.constScanLine(y);
        const uchar *mRow = mask512.constScanLine(y);
        for (int x = 0; x < kLamaSize; ++x) {
            const size_t idx = static_cast<size_t>(y) * kLamaSize + x;
            imgTensorData[0 * kPlane + idx] = float(rgbRow[x * 3 + 0]) / 255.0f;
            imgTensorData[1 * kPlane + idx] = float(rgbRow[x * 3 + 1]) / 255.0f;
            imgTensorData[2 * kPlane + idx] = float(rgbRow[x * 3 + 2]) / 255.0f;
            maskTensorData[idx] = (mRow[x] > 127) ? 1.0f : 0.0f;
        }
    }

    const ort_loader::MinimalOrtApi *ort = ctx->ort;
    const int64_t imgShape[4] = {1, 3, kLamaSize, kLamaSize};
    const int64_t maskShape[4] = {1, 1, kLamaSize, kLamaSize};
    ort_loader::OrtValue *imgVal = nullptr;
    ort_loader::OrtValue *maskVal = nullptr;
    ort_loader::OrtValue *outVal = nullptr;

    if (!ort_loader::checkOrtStatus(ort, ort->CreateTensorWithDataAsOrtValue(
            ctx->memInfo, imgTensorData.data(), imgTensorData.size() * sizeof(float), imgShape, 4, 1, &imgVal),
            "CreateLamaImage", err)) {
        return false;
    }
    if (!ort_loader::checkOrtStatus(ort, ort->CreateTensorWithDataAsOrtValue(
            ctx->memInfo, maskTensorData.data(), maskTensorData.size() * sizeof(float), maskShape, 4, 1, &maskVal),
            "CreateLamaMask", err)) {
        ort->ReleaseValue(imgVal);
        return false;
    }

    const char *inNames[2] = {ctx->imageInName.c_str(), ctx->maskInName.c_str()};
    const ort_loader::OrtValue *inVals[2] = {imgVal, maskVal};
    const char *outNames[1] = {ctx->outName.c_str()};
    const ort_loader::OrtStatus *runSt = ort->Run(ctx->session, nullptr, inNames, inVals, 2, outNames, 1, &outVal);
    ort->ReleaseValue(imgVal);
    ort->ReleaseValue(maskVal);
    if (!ort_loader::checkOrtStatus(ort, const_cast<ort_loader::OrtStatus *>(runSt), "RunLama", err)) {
        if (outVal) ort->ReleaseValue(outVal);
        return false;
    }

    QVector<int64_t> outDims;
    float *outData = nullptr;
    if (!ort_loader::extractTensorFloatDataAndShape(ort, outVal, "LamaOutput", outDims, outData, err)
        || outDims.size() != 4 || outDims[0] != 1 || outDims[1] != 3
        || outDims[2] != kLamaSize || outDims[3] != kLamaSize) {
        ort->ReleaseValue(outVal);
        return false;
    }

    // Reliably detect [0..1] vs [0..255] output scale by comparing unmasked known pixels against input RGB.
    float maxSample = 0.0f;
    int inputMax = 0;
    double ratioSum = 0.0;
    size_t ratioCount = 0;
    for (int y = 0; y < kLamaSize; ++y) {
        const uchar *rgbRow = patch512.constScanLine(y);
        for (int x = 0; x < kLamaSize; ++x) {
            const size_t idx = static_cast<size_t>(y) * kLamaSize + x;
            const bool isKnown = (maskTensorData[idx] < 0.5f);
            for (int c = 0; c < 3; ++c) {
                const int inVal = int(rgbRow[x * 3 + c]);
                inputMax = std::max(inputMax, inVal);
                const float outV = outData[static_cast<size_t>(c) * kPlane + idx];
                if (!std::isfinite(outV))
                    continue;
                maxSample = std::max(maxSample, outV);
                if (isKnown && inVal >= 16) {
                    ratioSum += double(outV) / double(inVal);
                    ++ratioCount;
                }
            }
        }
    }

    float scale = 1.0f;
    if (maxSample > 2.0f) {
        scale = 1.0f;
    } else if (ratioCount > 0) {
        const double meanRatio = ratioSum / double(ratioCount);
        scale = (meanRatio > 0.1) ? 1.0f : 255.0f;
    } else {
        scale = (maxSample <= 1.05f && inputMax > 20) ? 255.0f : 1.0f;
    }

    const uchar borderRgb[3] = {
        static_cast<uchar>(fallbackBgColor.isValid() ? fallbackBgColor.red() : 32),
        static_cast<uchar>(fallbackBgColor.isValid() ? fallbackBgColor.green() : 32),
        static_cast<uchar>(fallbackBgColor.isValid() ? fallbackBgColor.blue() : 32)
    };

    QImage out512(kLamaSize, kLamaSize, QImage::Format_RGB888);
    for (int y = 0; y < kLamaSize; ++y) {
        const uchar *origRow512 = patch512.constScanLine(y);
        uchar *dst = out512.scanLine(y);
        for (int x = 0; x < kLamaSize; ++x) {
            const size_t idx = static_cast<size_t>(y) * kLamaSize + x;
            const bool isKnown = (maskTensorData[idx] < 0.5f);
            for (int c = 0; c < 3; ++c) {
                const float v = outData[static_cast<size_t>(c) * kPlane + idx];
                if (std::isfinite(v)) {
                    dst[x * 3 + c] = static_cast<uchar>(std::clamp(std::round(v * scale), 0.0f, 255.0f));
                } else {
                    dst[x * 3 + c] = isKnown ? origRow512[x * 3 + c]
                                             : (fallbackBgColor.isValid() ? borderRgb[c] : origRow512[x * 3 + c]);
                }
            }
        }
    }
    ort->ReleaseValue(outVal);

    const QImage restoredPatch = (patchRect.size() == QSize(kLamaSize, kLamaSize))
                                     ? out512
                                     : out512.scaled(patchRect.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    // Paste back ONLY pixels inside regionRect where tightMask == 1, preserving exact original alpha
    for (int ly = 0; ly < r.height(); ++ly) {
        const int y = r.top() + ly;
        const int pyLocal = y - patchRect.top();
        if (pyLocal < 0 || pyLocal >= restoredPatch.height())
            continue;
        const uchar *patchRow = restoredPatch.constScanLine(pyLocal);
        const QRgb *origRow = reinterpret_cast<const QRgb *>(origArgb32.constScanLine(y));
        QRgb *outRow = reinterpret_cast<QRgb *>(outArgb32.scanLine(y));
        for (int lx = 0; lx < r.width(); ++lx) {
            if (tightMask[ly * r.width() + lx] == 0)
                continue;
            const int x = r.left() + lx;
            const int pxLocal = x - patchRect.left();
            if (pxLocal < 0 || pxLocal >= restoredPatch.width())
                continue;
            const int origAlpha = qAlpha(origRow[x]);
            if (origAlpha == 0)
                continue;
            outRow[x] = qRgba(
                patchRow[pxLocal * 3 + 0],
                patchRow[pxLocal * 3 + 1],
                patchRow[pxLocal * 3 + 2],
                origAlpha);
        }
    }
    return true;
}
#endif

bool ImageInpainter::isOnnxLamaAvailable(const QString &vendorImageTranslateDir)
{
#ifdef Q_OS_WIN
    const OnnxLamaAssets assets = locateOnnxLamaAssets(vendorImageTranslateDir);
    if (!assets.valid())
        return false;
    const ort_loader::MinimalOrtApi *ort = nullptr;
    return ort_loader::ensurePinnedOrtDll(assets.dllPath, ort, nullptr);
#else
    Q_UNUSED(vendorImageTranslateDir);
    return false;
#endif
}

} // namespace imgtr
