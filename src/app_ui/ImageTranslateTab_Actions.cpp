#include "app_ui/ImageTranslateTab.h"

#include "deployment/Deployment.h"
#include "ui_kit/Theme.h"
#include "ui_kit/ThemeOverlays.h"
#include "image_translate/ImageOcrEngine.h"
#include "image_translate/RpgMakerCrypto.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QMenu>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableView>
#include <QtConcurrent/QtConcurrentRun>

namespace imgtr {

void ImageTranslateTab::applyLanguageText()
{
    m_zone1Title->setText(t("1. 资产扫描与识别设置", "1. Asset Scan & OCR Settings"));
    m_zone2Title->setText(t("2. 批量翻译、写入与还原", "2. Batch Translation, Apply & Restore"));
    m_zone3Title->setText(t("3. 图片列表与前后对比预览", "3. Image List & Before/After Preview"));

    if (!m_scanned) {
        if (!m_customDirOverride.trimmed().isEmpty()) {
            m_assetSummary->setText(
                t("自定义目录：%1（点击「扫描图片」开始扫描）",
                  "Custom folder: %1 (click 'Scan Images')")
                    .arg(QDir::toNativeSeparators(m_customDirOverride)));
        } else if (m_profile.gameDir.isEmpty()) {
            m_assetSummary->setText(
                t("未选择游戏（可点击「自定义目录…」选择任意图片文件夹）",
                  "No game selected (click 'Custom Folder…' to pick any image folder)"));
        } else {
            m_assetSummary->setText(
                t("引擎：%1 · %2（只读扫描，不修改原图）",
                  "Engine: %1 · %2 (read-only scan)")
                    .arg(m_profile.displayName, QFileInfo(m_profile.gameDir).fileName()));
        }
        Theme::setTone(m_assetSummary, "secondary");
    } else {
        refreshScanSummaryText();
    }

    m_browseDirBtn->setText(m_customDirOverride.trimmed().isEmpty()
        ? t("自定义目录…", "Custom Folder…")
        : (m_profile.gameDir.isEmpty() ? t("更换目录…", "Change Folder…") : t("恢复游戏目录", "Reset to Game Dir")));
    m_scanBtn->setText(t("扫描图片", "Scan Images"));

    m_backendLabel->setText(t("OCR 识别后端", "OCR Backend"));
    const int savedBackend = m_ocrBackendCombo->currentData().toInt();
    {
        QSignalBlocker blocker(m_ocrBackendCombo);
        m_ocrBackendCombo->setItemText(0, t("Auto (推荐)", "Auto (Recommended)"));
        m_ocrBackendCombo->setItemText(1, t("本地 VLM (PaddleOCR-VL / Qwen3-VL)", "Local VLM (PaddleOCR-VL / Qwen3-VL)"));
        m_ocrBackendCombo->setItemText(2, t("ONNX PP-OCRv5", "ONNX PP-OCRv5"));
        m_ocrBackendCombo->setItemText(3, t("Windows 内置 OCR", "Windows Built-in OCR"));
        m_ocrBackendCombo->setItemText(4, t("云端视觉模型 (API)", "Cloud VLM (API)"));
        const int idx = m_ocrBackendCombo->findData(savedBackend);
        if (idx >= 0) m_ocrBackendCombo->setCurrentIndex(idx);
    }

    m_logoFilterSwitch->setText(
        t("跳过艺术字 / LOGO（专注介绍、世界观与说明面板）",
          "Skip stylized art / LOGO (focus on info & UI panels)"));
    m_xuatEnableSwitch->setText(
        t("启用 XUAT 贴图翻译 ([Texture] EnableTextureTranslation)",
          "Enable XUAT Texture Translation ([Texture] EnableTextureTranslation)"));
    m_xuatDumpSwitch->setText(
        t("启用 XUAT 贴图导出 (EnableTextureDumping)",
          "Enable XUAT Texture Dumping (EnableTextureDumping)"));

    m_cancelBtn->setText(t("取消", "Cancel"));
    m_retryBtn->setText(t("重试失败项", "Retry Failed"));
    m_applyBtn->setText(t("写入游戏目录 (自动备份)", "Apply to Game (Auto-Backup)"));
    m_restoreBtn->setText(t("还原原图备份", "Restore Backup"));

    if (!m_scanned) {
        m_progressStats->setText(t("先扫描游戏图片资源，即可单图预览或批量翻译。",
                                   "Scan images first to preview or run batch translation."));
    } else {
        refreshProgressStatsText();
    }

    m_previewBtn->setText(t("预览当前图", "Preview Selected"));
    m_forceTranslateBtn->setText(t("强制翻译此图 (忽略 LOGO 过滤)", "Force Translate (Ignore LOGO)"));

    m_beforeTitle->setText(t("原图", "Original"));
    m_afterTitle->setText(t("译后预览", "Translated Preview"));
    refreshEmptyPreviewTexts();
    if (m_selectedRelPath.isEmpty()) {
        m_selectedFileLabel->setText(t("未选择图片", "No image selected"));
    }
}

void ImageTranslateTab::refreshScanSummaryText()
{
    if (!m_scanned || !m_assetSummary) return;
    const int encCount = m_encryptedCount;
    const int logoHints = m_logoHintCount;
    QString summary = t("已扫描 %1 张图片", "Scanned %1 image(s)").arg(m_scanResult.items.size());
    if (encCount > 0) {
        summary += t(" · 含加密图 %1 张 (.rpgmvp/.png_)", " · %1 encrypted (.rpgmvp/.png_)").arg(encCount);
    }
    if (logoHints > 0) {
        summary += t(" · 疑似标题/LOGO %1 张", " · %1 likely title/LOGO").arg(logoHints);
    }
    if (m_scanResult.skippedUnsupportedFormatCount > 0) {
        summary += t(" · 跳过不支持格式(.webp) %1 张", " · %1 unsupported (.webp) skipped")
                       .arg(m_scanResult.skippedUnsupportedFormatCount);
    }
    summary += t(" · 耗时 %1 ms", " · %1 ms").arg(m_scanResult.elapsedMs);
    m_assetSummary->setText(summary);
    Theme::setTone(m_assetSummary, m_scanResult.items.isEmpty() ? "warning" : "success");
}

void ImageTranslateTab::refreshProgressStatsText()
{
    if (!m_scanned || !m_progressStats) return;
    if (m_hasBatchProgress) {
        m_progressStats->setText(
            t("已完成 %1 / 总计 %2 · 跳过 LOGO %3 · 失败 %4",
              "Done %1 / Total %2 · Skipped LOGO %3 · Failed %4")
                .arg(m_lastDone)
                .arg(m_lastTotal)
                .arg(m_lastSkippedLogo)
                .arg(m_lastFailed));
        Theme::setTone(m_progressStats, m_lastFailed > 0 ? "warning" : "secondary");
    } else {
        m_progressStats->setText(
            t("已扫 %1 张 · 就绪（默认跳过艺术字 / LOGO）",
              "%1 scanned · Ready (LOGO filter active)")
                .arg(m_scanResult.items.size()));
        Theme::setTone(m_progressStats, "secondary");
    }
}

void ImageTranslateTab::startBackendProbe()
{
    const QString vendorImgDir = deployment::vendorDir().absoluteFilePath(QStringLiteral("image-translate"));
    const QString baseDir = m_vlmServer ? m_vlmServer->baseDir() : QString();
    m_probeWatcher->setFuture(QtConcurrent::run([vendorImgDir, baseDir]() -> BackendProbeInfo {
        BackendProbeInfo info;
        info.winRtLanguages = ImageOcrEngine::availableWinRtLanguageTags();
        info.onnxAvailable = ImageOcrEngine::isOnnxPpOcrAvailable(vendorImgDir);
        LocalModelServer probeSrv;
        if (!baseDir.isEmpty()) probeSrv.setBaseDir(baseDir);
        info.vlmModels = probeSrv.listVlmModels();
        return info;
    }));
}

void ImageTranslateTab::refreshBackendStatus()
{
    if (!m_probeDone) {
        m_backendStatus->setText(t("正在检测本地 OCR / VLM 运行环境…", "Probing local OCR / VLM capabilities…"));
        Theme::setTone(m_backendStatus, "secondary");
        return;
    }

    QStringList readyVlm;
    for (const auto &m : m_probeInfo.vlmModels) {
        if (m.installed) readyVlm.append(m.displayName);
    }
    if (m_vlmMenu) {
        for (QAction *act : m_vlmMenu->actions()) {
            const QString fn = act->data().toString();
            for (const auto &m : m_probeInfo.vlmModels) {
                if (m.fileName.compare(fn, Qt::CaseInsensitive) == 0) {
                    act->setText(m.installed
                        ? t("%1 [已就绪]", "%1 [Ready]").arg(m.displayName)
                        : t("%1 [下载并启动]", "%1 [Download & Start]").arg(m.displayName));
                    break;
                }
            }
        }
    }

    const QString winRtText = m_probeInfo.winRtLanguages.isEmpty()
        ? t("WinRT OCR: 未检测到系统语言包", "WinRT OCR: no language packs")
        : t("WinRT OCR: %1", "WinRT OCR: %1").arg(m_probeInfo.winRtLanguages.join(QStringLiteral(", ")));

    QString vlmText;
    if (m_vlmServer && m_vlmServer->isRunning()) {
        vlmText = t("本地 VLM: 运行中 (:%1)", "Local VLM: running (:%1)").arg(m_vlmServer->activePort());
    } else if (m_vlmServer && m_vlmServer->state() == LocalModelServer::State::Starting) {
        vlmText = t("本地 VLM: 启动中…", "Local VLM: starting…");
    } else if (!readyVlm.isEmpty()) {
        vlmText = t("本地 VLM: 已下载 (%1)", "Local VLM: ready (%1)").arg(readyVlm.join(QStringLiteral(", ")));
    } else {
        vlmText = t("本地 VLM: 未下载", "Local VLM: not downloaded");
    }

    const QString onnxText = m_probeInfo.onnxAvailable
        ? t("ONNX PP-OCRv5: 已就绪", "ONNX PP-OCRv5: ready")
        : t("ONNX PP-OCRv5: 未安装", "ONNX PP-OCRv5: optional (not installed)");

    QString full = QStringLiteral("%1 · %2 · %3").arg(winRtText, vlmText, onnxText);
    if (m_vlmServer && m_vlmServer->state() == LocalModelServer::State::Error && !m_vlmServer->lastErrorZh().isEmpty()) {
        full += QStringLiteral(" · ") + (m_lang == 1 ? m_vlmServer->lastErrorZh() : m_vlmServer->lastErrorEn());
        Theme::setTone(m_backendStatus, "danger");
    } else {
        Theme::setTone(m_backendStatus, "secondary");
    }
    m_backendStatus->setText(full);
}

void ImageTranslateTab::loadXuatState()
{
    if (!isUnityEngine()) {
        m_unityWrap->setVisible(false);
        return;
    }
    m_unityWrap->setVisible(true);

    deployment::XuatTextureSettings settings;
    const bool ok = deployment::readXuatTextureSettings(m_profile.gameDir, settings);
    {
        QSignalBlocker b1(m_xuatEnableSwitch);
        QSignalBlocker b2(m_xuatDumpSwitch);
        m_xuatEnableSwitch->setChecked(ok && settings.enableTranslation);
        m_xuatDumpSwitch->setChecked(ok && settings.enableDumping);
    }
    if (ok) {
        m_xuatHint->setText(
            t("配置文件：AutoTranslatorConfig.ini · 目录：%1 · 哈希策略：%2",
              "Config: AutoTranslatorConfig.ini · Dir: %1 · Hash: %2")
                .arg(settings.textureDirectory, settings.hashStrategy));
        Theme::setTone(m_xuatHint, "secondary");
    } else {
        m_xuatHint->setText(
            t("未检测到 BepInEx/config/AutoTranslatorConfig.ini；部署并启动一次游戏后即可切换 [Texture] 开关。",
              "AutoTranslatorConfig.ini not found under BepInEx/config/; deploy and launch once first."));
        Theme::setTone(m_xuatHint, "secondary");
    }
}

void ImageTranslateTab::onXuatSwitchToggled()
{
    if (!isUnityEngine()) return;
    if (m_gameRunning) {
        loadXuatState();
        return;
    }

    deployment::XuatTextureSettings s;
    deployment::readXuatTextureSettings(m_profile.gameDir, s);
    s.enableTranslation = m_xuatEnableSwitch->isChecked();
    s.enableDumping = m_xuatDumpSwitch->isChecked();
    if (s.enableTranslation) {
        s.enableSpriteHooking = true;
    }

    QString err;
    if (!deployment::configureXuatTextureTranslation(m_profile.gameDir, s, &err, true)) {
        loadXuatState();
        m_xuatHint->setText(err);
        Theme::setTone(m_xuatHint, "danger");
        showToast(this, err, true);
        updateActionStates();
        return;
    }

    loadXuatState();
    showToast(this,
              t("已更新 XUAT [Texture] 配置（已自动备份）",
                "Updated XUAT [Texture] config (backed up)"),
              false);
    emit gameFilesModified(m_profile.gameDir);
    updateActionStates();
}

void ImageTranslateTab::startLocalVlmPreset(const QString &fileName)
{
    if (!m_vlmServer) return;
    m_selectedVlmFileName = fileName;
    AppConfig vlmCfg = m_cfg;
    vlmCfg.local_model_path = fileName;
    if (m_ownsVlmServer) {
        m_vlmServer->setPortOverride(LocalModelServer::defaultVlmPort(m_cfg));
    }
    m_vlmServer->startOrDownload(vlmCfg);
    updateActionStates();
}

void ImageTranslateTab::onVlmActionClicked()
{
    if (!m_vlmServer) return;
    const auto st = m_vlmServer->state();
    if (st == LocalModelServer::State::Downloading) {
        m_vlmServer->cancelDownload();
    } else if (st == LocalModelServer::State::Starting || st == LocalModelServer::State::Running) {
        m_vlmServer->stop();
    }
    updateActionStates();
}

ImageOcrOptions ImageTranslateTab::buildOcrOptions(bool forceIgnoreLogo) const
{
    ImageOcrOptions opts;
    opts.preferredBackend = static_cast<OcrBackendKind>(m_ocrBackendCombo->currentData().toInt());
    opts.applyLogoFilter = forceIgnoreLogo ? false : m_logoFilterSwitch->isChecked();
    opts.llmConfig = m_cfg;
    opts.vendorImageTranslateDir = deployment::vendorDir().absoluteFilePath(QStringLiteral("image-translate"));
    if (m_vlmServer && m_vlmServer->isRunning()) {
        opts.localVlmBaseUrl = QStringLiteral("http://127.0.0.1:%1").arg(m_vlmServer->activePort());
        opts.localVlmApiKey = m_vlmServer->runtimeApiKey();
        if (const auto *m = LocalModelServer::findAnyBuiltInModel(m_vlmServer->activeModelFileName())) {
            opts.localVlmModelAlias = QString::fromLatin1(m->alias);
        } else {
            opts.localVlmModelAlias = m_vlmServer->activeModelFileName();
        }
    }
    return opts;
}

QString ImageTranslateTab::statusTextFor(ImageJobStatus status, bool likelyLogo) const
{
    switch (status) {
    case ImageJobStatus::Pending:
        return likelyLogo ? t("待处理 (疑似LOGO)", "Pending (Logo?)") : t("待处理", "Pending");
    case ImageJobStatus::Translated:
        return t("已翻译", "Translated");
    case ImageJobStatus::SkippedLogo:
        return t("跳过 LOGO", "Skipped LOGO");
    case ImageJobStatus::SkippedNoText:
        return t("无文字跳过", "No Text");
    case ImageJobStatus::Failed:
        return t("失败", "Failed");
    }
    return {};
}

void ImageTranslateTab::refreshEmptyPreviewTexts()
{
    if (m_lastBeforeImage.isNull() && m_previewBefore) {
        m_previewBefore->setText(t("选择列表中图片并点击「预览当前图」", "Select an image and click 'Preview Selected'"));
    }
    if (m_lastAfterImage.isNull() && m_previewAfter) {
        QString text;
        switch (m_afterPreviewKind) {
        case AfterPreviewKind::Placeholder:
            text = t("译后对比将在此显示（掩膜外 0 像素漂移）", "Translated preview appears here (0 non-text drift)");
            break;
        case AfterPreviewKind::Untranslated:
            text = t("尚未翻译，点击「预览当前图」生成译后预览", "Not translated yet; click 'Preview Selected'");
            break;
        case AfterPreviewKind::Running:
            text = t("正在后台识别与渲染…", "Running OCR & rendering in background…");
            break;
        case AfterPreviewKind::Skipped:
            text = m_afterPreviewDetail.isEmpty()
                       ? t("已跳过此图（可点击「强制翻译此图」）", "Skipped (use 'Force Translate' to override)")
                       : m_afterPreviewDetail;
            break;
        case AfterPreviewKind::PreviewFailed:
            text = m_afterPreviewDetail.isEmpty() ? t("预览失败", "Preview failed") : m_afterPreviewDetail;
            break;
        case AfterPreviewKind::Failed:
            text = m_afterPreviewDetail.isEmpty() ? t("翻译失败", "Translation failed") : m_afterPreviewDetail;
            break;
        }
        m_previewAfter->setText(text);
    }
}

void ImageTranslateTab::updatePreviewPixmaps()
{
    auto applyImg = [](QLabel *lbl, const QImage &img) {
        if (!lbl) return;
        if (img.isNull()) {
            if (!lbl->pixmap(Qt::ReturnByValue).isNull()) {
                lbl->setPixmap(QPixmap());
            }
            return;
        }
        QSize target = lbl->contentsRect().size();
        if (target.width() < 40 || target.height() < 40)
            target = QSize(320, 200);
        const QPixmap px = QPixmap::fromImage(img).scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        lbl->setText(QString());
        lbl->setPixmap(px);
    };

    applyImg(m_previewBefore, m_lastBeforeImage);
    applyImg(m_previewAfter, m_lastAfterImage);
    if (m_lastBeforeImage.isNull() || m_lastAfterImage.isNull()) {
        refreshEmptyPreviewTexts();
    }
}

void ImageTranslateTab::clearPreview(const QString &afterMessage)
{
    m_lastBeforeImage = QImage();
    m_lastAfterImage = QImage();
    m_afterPreviewKind = afterMessage.isEmpty() ? AfterPreviewKind::Placeholder : AfterPreviewKind::Failed;
    m_afterPreviewDetail = afterMessage;
    updatePreviewPixmaps();
}

void ImageTranslateTab::onScanClicked()
{
    if (!m_translator || m_translator->isScanning() || m_translator->isRunning() || m_applyBusy
        || effectiveRootDir().isEmpty()) return;
    m_assetSummary->setText(t("正在后台只读扫描图片资源…", "Scanning image assets in background…"));
    Theme::setTone(m_assetSummary, "secondary");
    m_selectedRelPath.clear();
    clearPreview();
    m_translator->startScan(m_profile, m_customDirOverride);
    updateActionStates();
}

void ImageTranslateTab::onBrowseCustomDirClicked()
{
    if (!m_customDirOverride.trimmed().isEmpty() && !m_profile.gameDir.isEmpty()) {
        m_customDirOverride.clear();
        m_scanned = false;
        m_scanResult = ImageScanResult{};
        rebuildFileTable();
        clearPreview();
        applyLanguageText();
        updateActionStates();
        return;
    }
    const QString picked = QFileDialog::getExistingDirectory(
        this,
        t("选择自定义图片目录", "Choose Custom Image Folder"),
        effectiveRootDir());
    if (picked.isEmpty()) return;
    setCustomDirOverride(picked);
    onScanClicked();
}

void ImageTranslateTab::onStartPauseClicked()
{
    if (!m_translator || !m_scanned || m_scanResult.items.isEmpty()) return;
    if (m_translator->isRunning()) {
        m_translator->pause();
        updateActionStates();
        return;
    }
    m_batchFinishNotified = false;
    m_batchWarnings->clear();
    m_batchWarnings->hide();
    m_translator->startBatch(m_scanResult, buildOcrOptions(false), m_cfg, m_preDict, m_progressDirOverride);
    updateActionStates();
}

void ImageTranslateTab::onCancelBatchClicked()
{
    if (!m_translator) return;
    m_translator->cancel();
    updateActionStates();
}

void ImageTranslateTab::onRetryFailedClicked()
{
    if (!m_translator) return;
    m_batchFinishNotified = false;
    m_translator->retryFailed();
    updateActionStates();
}

void ImageTranslateTab::onApplyToGameClicked()
{
    if (!m_translator || !m_scanned || m_gameRunning || m_applyBusy || m_translator->isRunning()) return;
    m_applyBusy = true;
    m_pendingApplyError.clear();
    m_pendingAppliedCount = 0;
    updateActionStates();

    const QString targetRoot = effectiveRootDir();
    const ImageScanResult scanCopy = m_scanResult;
    ImageBatchTranslator *tr = m_translator;
    m_applyWatcher->setFuture(QtConcurrent::run([this, tr, targetRoot, scanCopy]() -> bool {
        return tr->applyStagedToGame(targetRoot, scanCopy, &m_pendingApplyError, &m_pendingAppliedCount);
    }));
}

void ImageTranslateTab::onRestoreBackupClicked()
{
    if (m_gameRunning || m_applyBusy || m_restoreBusy || !m_translator || m_translator->isRunning() || m_translator->isScanning()) return;
    const QString targetRoot = effectiveRootDir();
    m_restoreBusy = true;
    m_pendingRestoreRoot = targetRoot;
    updateActionStates();
    m_restoreWatcher->setFuture(QtConcurrent::run([targetRoot]() -> QPair<bool, QString> {
        QString err;
        const bool ok = deployment::restoreBackup(targetRoot, &err);
        return qMakePair(ok, err);
    }));
}

void ImageTranslateTab::startAsyncLoadPreviewForRow(const QString &relPath)
{
    if (!m_itemByRelPath.contains(relPath)) return;
    const ScannedImageItem item = m_itemByRelPath.value(relPath);
    const ImageJobRecord rec = m_translator->recordFor(relPath);
    const QByteArray key16 = m_scanResult.rpgMakerKey16;
    const QString stagedPng = (rec.status == ImageJobStatus::Translated) ? rec.stagedPngPath : QString();

    m_previewLoadWatcher->setProperty("relPath", relPath);
    m_previewLoadWatcher->setFuture(QtConcurrent::run([item, key16, stagedPng]() -> QPair<QImage, QImage> {
        QImage beforeImg;
        RpgMakerCrypto::decodeGameImage(item.absPath, item.isEncryptedRpgMaker, key16, beforeImg, nullptr, nullptr);
        QImage afterImg;
        if (!stagedPng.isEmpty()) {
            afterImg.load(stagedPng, "PNG");
        }
        return qMakePair(beforeImg, afterImg);
    }));
}

void ImageTranslateTab::startSingleTranslation(bool forceIgnoreLogo)
{
    if (m_singleBusy || !m_scanned || !m_translator || m_translator->isRunning()) return;
    if (m_selectedRelPath.isEmpty() || !m_itemByRelPath.contains(m_selectedRelPath)) return;

    m_singleBusy = true;
    m_singleCancel.store(false);
    m_lastAfterImage = QImage();
    m_afterPreviewKind = AfterPreviewKind::Running;
    m_afterPreviewDetail.clear();
    updatePreviewPixmaps();
    updateActionStates();

    const ImageScanResult scanCopy = m_scanResult;
    const ScannedImageItem item = m_itemByRelPath.value(m_selectedRelPath);
    const ImageOcrOptions ocrOpts = buildOcrOptions(forceIgnoreLogo);
    const AppConfig cfg = m_cfg;
    const std::shared_ptr<const MToolDictionary> preDict = m_preDict;
    const QString progDir = m_progressDirOverride;
    InpaintOptions inpaintOpts;
    inpaintOpts.vendorImageTranslateDir = ocrOpts.vendorImageTranslateDir;

    ImageBatchTranslator *tr = m_translator;
    m_singleWatcher->setFuture(QtConcurrent::run(
        [this, tr, scanCopy, item, ocrOpts, cfg, preDict, progDir, inpaintOpts]() -> ImageSingleResult {
            return tr->translateSingleNow(
                scanCopy, item, ocrOpts, cfg, preDict, progDir, inpaintOpts, &m_singleCancel);
        }));
}

void ImageTranslateTab::updateActionStates()
{
    const bool scanning = m_translator && m_translator->isScanning();
    const bool running = m_translator && m_translator->isRunning();
    const bool paused = m_translator && m_translator->isPaused();
    const bool busy = scanning || running || m_applyBusy || m_restoreBusy || m_singleBusy;

    m_scanBtn->setEnabled(!busy && !effectiveRootDir().isEmpty());
    m_browseDirBtn->setEnabled(!busy);

    if (m_vlmServer) {
        const auto st = m_vlmServer->state();
        const bool vlmActive = (st == LocalModelServer::State::Downloading
                                || st == LocalModelServer::State::Starting
                                || st == LocalModelServer::State::Running);
        if (vlmActive) {
            m_vlmActionBtn->setMenu(nullptr);
            m_vlmActionBtn->setText(st == LocalModelServer::State::Downloading
                ? t("取消 VLM 下载", "Cancel VLM Download")
                : t("停止本地 VLM", "Stop Local VLM"));
        } else {
            m_vlmActionBtn->setMenu(m_vlmMenu);
            m_vlmActionBtn->setText(t("下载 / 启动本地 VLM", "Local VLM"));
        }
        m_vlmActionBtn->setEnabled(!m_destroying.load());
    }

    if (running) {
        m_startPauseBtn->setText(t("暂停", "Pause"));
        m_startPauseBtn->setEnabled(true);
    } else if (paused) {
        m_startPauseBtn->setText(t("继续翻译", "Resume"));
        m_startPauseBtn->setEnabled(m_scanned && !m_scanResult.items.isEmpty() && !busy);
    } else {
        m_startPauseBtn->setText(t("开始批量翻译", "Start Batch"));
        m_startPauseBtn->setEnabled(m_scanned && !m_scanResult.items.isEmpty() && !busy);
    }

    m_cancelBtn->setEnabled((running || paused) && !m_singleBusy && !m_applyBusy && !scanning);
    m_retryBtn->setEnabled(!busy && m_translator && m_translator->failedCount() > 0);

    const bool hasSelection = !m_selectedRelPath.isEmpty() && m_itemByRelPath.contains(m_selectedRelPath);
    m_previewBtn->setEnabled(m_scanned && hasSelection && !busy);
    m_forceTranslateBtn->setEnabled(m_scanned && hasSelection && !busy);

    const bool hasTranslated = m_scanned && (m_translatedCount.load(std::memory_order_relaxed) > 0);

    const QString rootDir = effectiveRootDir();
    const bool hasBackup = !rootDir.isEmpty()
                           && QFileInfo::exists(deployment::backupDir(rootDir) + QStringLiteral("/manifest.json"));

    QString applyTooltip;
    bool canApply = m_scanned && hasTranslated && !busy;
    if (m_gameRunning) {
        canApply = false;
        applyTooltip = t("游戏正在运行中，请先关闭游戏再写入图片或还原备份。",
                         "Game is running; close the game before applying or restoring images.");
    }

    m_applyBtn->setEnabled(canApply);
    m_applyBtn->setToolTip(applyTooltip);

    const bool canRestore = hasBackup && !m_gameRunning && !busy;
    m_restoreBtn->setEnabled(canRestore);
    m_restoreBtn->setToolTip(m_gameRunning
        ? t("游戏正在运行中，请先关闭游戏再还原备份。", "Close the game before restoring backup.")
        : QString());

    if (isUnityEngine()) {
        m_xuatEnableSwitch->setEnabled(!m_gameRunning && !busy);
        m_xuatDumpSwitch->setEnabled(!m_gameRunning && !busy);
    }

    if (!applyTooltip.isEmpty()) {
        m_applyHint->setText(applyTooltip);
        m_applyHint->setVisible(true);
    } else {
        m_applyHint->clear();
        m_applyHint->setVisible(false);
    }
}

} // namespace imgtr
