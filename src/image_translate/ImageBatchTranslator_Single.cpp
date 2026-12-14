#include "image_translate/ImageBatchTranslator.h"
#include "detail/ImageBatchTranslatorInternal.h"

#include "image_translate/ImageLogoFilter.h"
#include "image_translate/ImageOcrEngine.h"
#include "image_translate/ImageTextRenderer.h"
#include "image_translate/RpgMakerCrypto.h"

#include <QSet>

namespace imgtr {

using namespace batch_detail;

ImageSingleResult ImageBatchTranslator::translateSingleImage(const ScannedImageItem &item,
                                                             const QByteArray &rpgMakerKey16,
                                                             const ImageOcrOptions &ocrOpts,
                                                             const AppConfig &cfg,
                                                             const std::shared_ptr<const MToolDictionary> &preDict,
                                                             const std::atomic<bool> &cancelFlag,
                                                             const InpaintOptions &inpaintOpts)
{
    ImageBatchTranslator helper;
    return helper.processItemInternal(item, rpgMakerKey16, ocrOpts, cfg, preDict, cancelFlag, inpaintOpts);
}

ImageSingleResult ImageBatchTranslator::processItemInternal(const ScannedImageItem &item,
                                                            const QByteArray &rpgMakerKey16,
                                                            const ImageOcrOptions &ocrOpts,
                                                            const AppConfig &cfg,
                                                            const std::shared_ptr<const MToolDictionary> &preDict,
                                                            const std::atomic<bool> &cancelFlag,
                                                            const InpaintOptions &inpaintOpts,
                                                            agt::net::WorkerHttpSlot *sharedSlot)
{
    ImageSingleResult res;

    if (ocrOpts.applyLogoFilter) {
        const LogoFilterDecision pathCheck = ImageLogoFilter::checkPathHint(item.relPath);
        if (pathCheck.isSkipped) {
            res.ok = true;
            res.status = ImageJobStatus::SkippedLogo;
            res.detail = pathCheck.reasonDetail;
            return res;
        }
    }

    QImage origImg;
    QString err;
    if (!RpgMakerCrypto::decodeGameImage(item.absPath, item.isEncryptedRpgMaker, rpgMakerKey16, origImg, nullptr, &err)) {
        res.status = ImageJobStatus::Failed;
        res.error = err;
        res.detail = err;
        return res;
    }

    QImage origArgb32 = (origImg.format() == QImage::Format_ARGB32)
        ? origImg
        : origImg.convertToFormat(QImage::Format_ARGB32);
    res.beforeImage = origArgb32;

    ImageOcrOptions itemOpts = ocrOpts;
    itemOpts.relPathHint = item.relPath;
    const ImageOcrResult ocrRes = ImageOcrEngine::recognize(origArgb32, itemOpts, cancelFlag);
    res.usedBackend = ocrRes.usedBackend;
    res.warning = ocrRes.warning;

    if (!ocrRes.ok) {
        res.status = ImageJobStatus::Failed;
        res.error = ocrRes.error.isEmpty() ? QStringLiteral("OCR failed") : ocrRes.error;
        res.detail = res.error;
        return res;
    }

    if (ocrRes.filterDecision.isSkipped) {
        res.ok = true;
        if (ocrRes.filterDecision.reasonCode == QLatin1String("NoTranslatableText")) {
            res.status = ImageJobStatus::SkippedNoText;
        } else {
            res.status = ImageJobStatus::SkippedLogo;
        }
        res.detail = ocrRes.filterDecision.reasonDetail;
        return res;
    }

    QVector<OcrTextBlock> blocks = ocrRes.blocks;
    QStringList toTranslate;
    QSet<QString> seenTexts;
    for (OcrTextBlock &b : blocks) {
        if (!ImageLogoFilter::hasTranslatableText(b.text)) {
            b.skipped = true;
            continue;
        }
        if (b.translatedText.trimmed().isEmpty() && !seenTexts.contains(b.text)) {
            seenTexts.insert(b.text);
            toTranslate.append(b.text);
        }
    }

    bool anyTranslatable = false;
    for (const OcrTextBlock &b : blocks) {
        if (!b.skipped && ImageLogoFilter::hasTranslatableText(b.text)) {
            anyTranslatable = true;
            break;
        }
    }
    if (!anyTranslatable) {
        res.ok = true;
        res.status = ImageJobStatus::SkippedNoText;
        res.detail = QStringLiteral("No translatable text blocks");
        return res;
    }

    if (!toTranslate.isEmpty()) {
        std::unordered_map<std::string, std::string> trMap;
        if (!translateTextsBatch(toTranslate, cfg, preDict, trMap, cancelFlag, &err, sharedSlot)) {
            res.status = ImageJobStatus::Failed;
            res.error = err;
            res.detail = err;
            return res;
        }
        for (OcrTextBlock &b : blocks) {
            if (b.skipped || !b.translatedText.trimmed().isEmpty())
                continue;
            const auto it = trMap.find(toUtf8Std(b.text));
            if (it != trMap.end()) {
                b.translatedText = fromUtf8Std(it->second);
            }
        }
    }

    InpaintOptions effectiveInpaint = inpaintOpts;
    if (effectiveInpaint.vendorImageTranslateDir.isEmpty())
        effectiveInpaint.vendorImageTranslateDir = ocrOpts.vendorImageTranslateDir;
    const QString preferredFont = cfg.font_name.trimmed().isEmpty()
        ? QStringLiteral("Maple Mono NF CN")
        : cfg.font_name.trimmed();

    const ImageRenderResult rendered = ImageTextRenderer::renderTranslatedImage(
        origArgb32, blocks, effectiveInpaint, preferredFont, cancelFlag);
    if (!rendered.error.isEmpty() || rendered.image.isNull()) {
        res.status = ImageJobStatus::Failed;
        res.error = rendered.error.isEmpty() ? QStringLiteral("Image render failed") : rendered.error;
        res.detail = res.error;
        return res;
    }

    res.ok = true;
    res.status = ImageJobStatus::Translated;
    res.blocks = std::move(blocks);
    res.afterImage = rendered.image;
    res.detail = QStringLiteral("Translated %1 block(s)").arg(rendered.renderedBlocks);
    return res;
}

ImageSingleResult ImageBatchTranslator::translateSingleNow(const ImageScanResult &scan,
                                                             const ScannedImageItem &item,
                                                             const ImageOcrOptions &ocrOpts,
                                                             const AppConfig &cfg,
                                                             std::shared_ptr<const MToolDictionary> preDict,
                                                             const QString &progressDirOverride,
                                                             const InpaintOptions &inpaintOpts,
                                                             const std::atomic<bool> *externalCancelFlag)
{
    ImageSingleResult res;
    if (m_running.load()) {
        res.status = ImageJobStatus::Failed;
        res.error = QStringLiteral("Batch translation is running; pause or cancel before single-image translation");
        res.detail = res.error;
        return res;
    }
    if (!isSafeRelativeToGame(scan.rootDir, item.absPath, item.relPath)) {
        res.status = ImageJobStatus::Failed;
        res.error = QStringLiteral("Unsafe or missing image path: %1").arg(item.relPath);
        res.detail = res.error;
        return res;
    }

    ImageTextRenderer::warmupFonts();
    refreshTranslationCacheIfConfigChanged(cfg);

    const QString nextNdjson = ndjsonPath(scan.rootDir, progressDirOverride);
    const QString nextStaged = stagedDirPath(scan.rootDir, progressDirOverride);
    bool needReloadCheckpoint = false;
    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        if (m_gameDir.isEmpty()
            || normalizeDirKey(m_gameDir) != normalizeDirKey(scan.rootDir)
            || m_ndjsonPath != nextNdjson) {
            m_records.clear();
            needReloadCheckpoint = true;
        }
        m_gameDir = scan.rootDir;
        m_progressDirOverride = progressDirOverride;
        m_ndjsonPath = nextNdjson;
        m_stagedDir = nextStaged;
        m_preDict = preDict;
    }
    if (needReloadCheckpoint) {
        loadCheckpointNdjson(nextNdjson);
    }

    std::atomic<bool> localCancel{false};
    const std::atomic<bool> &cancelRef = externalCancelFlag ? *externalCancelFlag : localCancel;
    res = processItemInternal(item, scan.rpgMakerKey16, ocrOpts, cfg, preDict, cancelRef, inpaintOpts);
    if (cancelRef.load()) {
        res.ok = false;
        res.status = ImageJobStatus::Failed;
        if (res.error.isEmpty())
            res.error = QStringLiteral("Cancelled");
        res.detail = res.error;
        return res;
    }

    ImageJobRecord rec;
    rec.relPath = item.relPath;
    rec.sourceSha256 = fileSha256Hex(item.absPath);
    rec.fileSize = item.fileSize;
    rec.mtimeMs = item.mtimeMs;
    rec.backend = static_cast<int>(ocrOpts.preferredBackend);
    rec.skipLogos = ocrOpts.applyLogoFilter;
    rec.status = res.status;
    rec.blockCount = int(res.blocks.size());
    rec.detail = res.detail;

    if (res.status == ImageJobStatus::Translated && !res.afterImage.isNull()) {
        QString saveErr;
        if (!saveStagedPng(nextStaged, item, res.afterImage, rec.stagedPngPath, &saveErr)) {
            res.ok = false;
            res.status = ImageJobStatus::Failed;
            res.error = saveErr;
            rec.status = ImageJobStatus::Failed;
            rec.detail = saveErr;
        } else {
            res.stagedPngPath = rec.stagedPngPath;
        }
    }

    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        m_records[toUtf8Std(item.relPath)] = rec;
    }
    {
        std::lock_guard<std::mutex> lk(m_ndjsonMutex);
        appendRecordToNdjsonLocked(rec);
    }

    emit imageUpdated(item.relPath, rec.status);
    return res;
}

} // namespace imgtr
