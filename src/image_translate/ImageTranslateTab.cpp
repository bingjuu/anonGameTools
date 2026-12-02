#include "ImageTranslateTab.h"

#include "CardGroup.h"
#include "SwitchCheckBox.h"
#include "Theme.h"
#include "ThemeOverlays.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QTableWidget>
#include <QVBoxLayout>

namespace imgtr {

ImageTranslateTab::ImageTranslateTab(const engine::EngineProfile &profile,
                                     const AppConfig &cfg,
                                     std::shared_ptr<const MToolDictionary> preDict,
                                     bool gameRunning,
                                     int language,
                                     QWidget *parent,
                                     LocalModelServer *externalVlmServer)
    : QWidget(parent)
    , m_profile(profile)
    , m_cfg(cfg)
    , m_preDict(std::move(preDict))
    , m_gameRunning(gameRunning)
    , m_lang(language)
{
    setObjectName(QStringLiteral("imageTranslateTab"));

    m_translator = new ImageBatchTranslator(this);
    m_translator->setPreDictionary(m_preDict);

    if (externalVlmServer) {
        m_vlmServer = externalVlmServer;
        m_ownsVlmServer = false;
    } else {
        m_vlmServer = new LocalModelServer(this);
        m_ownsVlmServer = true;
        m_vlmServer->setPortOverride(LocalModelServer::defaultVlmPort(m_cfg));
    }

    m_probeWatcher = new QFutureWatcher<BackendProbeInfo>(this);
    m_singleWatcher = new QFutureWatcher<ImageSingleResult>(this);
    m_previewLoadWatcher = new QFutureWatcher<QPair<QImage, QImage>>(this);
    m_applyWatcher = new QFutureWatcher<bool>(this);

    buildUi();
    applyLanguageText();
    loadXuatState();
    updateActionStates();
    startBackendProbe();

    connect(m_translator, &ImageBatchTranslator::scanFinished, this, [this](bool ok, const QString &err) {
        if (m_destroying.load()) return;
        if (ok) {
            m_scanResult = m_translator->lastScanResult();
            m_scanned = true;
            m_translator->loadCheckpointOnly(m_scanResult.rootDir, m_progressDirOverride);
            rebuildFileTable();

            int encCount = 0;
            int logoHints = 0;
            for (const ScannedImageItem &it : m_scanResult.items) {
                if (it.isEncryptedRpgMaker) ++encCount;
                if (it.likelyLogo) ++logoHints;
            }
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

            if (!m_scanResult.warnings.isEmpty()) {
                m_batchWarnings->setText(m_scanResult.warnings.mid(0, 3).join(QStringLiteral("\n")));
                m_batchWarnings->setVisible(true);
            } else {
                m_batchWarnings->clear();
                m_batchWarnings->setVisible(false);
            }
            m_progressBar->setRange(0, std::max(1, int(m_scanResult.items.size())));
            m_progressBar->setValue(0);
            m_progressStats->setText(
                t("已扫 %1 张 · 就绪（默认跳过艺术字 / LOGO）",
                  "%1 scanned · Ready (LOGO filter active)")
                    .arg(m_scanResult.items.size()));
            Theme::setTone(m_progressStats, "secondary");
        } else {
            m_assetSummary->setText(t("扫描未完成：%1", "Scan incomplete: %1").arg(err));
            Theme::setTone(m_assetSummary, "warning");
        }
        updateActionStates();
    });

    connect(m_translator, &ImageBatchTranslator::imageUpdated, this, [this](const QString &relPath, ImageJobStatus) {
        if (m_destroying.load()) return;
        updateTableRow(relPath);
        updateActionStates();
    });

    connect(m_translator, &ImageBatchTranslator::progressChanged, this,
            [this](int done, int total, int skippedLogo, int failed) {
                if (m_destroying.load()) return;
                m_progressBar->setRange(0, std::max(1, total));
                m_progressBar->setValue(done);
                m_progressStats->setText(
                    t("已完成 %1 / 总计 %2 · 跳过 LOGO %3 · 失败 %4",
                      "Done %1 / Total %2 · Skipped LOGO %3 · Failed %4")
                        .arg(done)
                        .arg(total)
                        .arg(skippedLogo)
                        .arg(failed));
                Theme::setTone(m_progressStats, failed > 0 ? "warning" : "secondary");
                updateActionStates();
            });

    connect(m_translator, &ImageBatchTranslator::warningAdded, this, [this](const QString &w) {
        if (m_destroying.load()) return;
        m_batchWarnings->setText(w);
        m_batchWarnings->setVisible(true);
    });

    connect(m_translator, &ImageBatchTranslator::batchFinished, this, [this](bool ok, const QString &err) {
        if (m_destroying.load()) return;
        if (ok) {
            if (!m_batchFinishNotified) {
                m_batchFinishNotified = true;
                showToast(this, t("图片批量翻译已完成", "Image batch translation finished"), false);
            }
        } else if (!err.isEmpty() && err != QLatin1String("Paused") && err != QLatin1String("Cancelled")) {
            showToast(this, t("批量处理结束：%1", "Batch finished: %1").arg(err), true);
        }
        updateActionStates();
    });

    connect(m_probeWatcher, &QFutureWatcher<BackendProbeInfo>::finished, this, [this]() {
        if (m_destroying.load()) return;
        m_probeInfo = m_probeWatcher->result();
        m_probeDone = true;
        refreshBackendStatus();
    });

    connect(m_singleWatcher, &QFutureWatcher<ImageSingleResult>::finished, this, [this]() {
        m_singleBusy = false;
        if (m_destroying.load() || m_singleCancel.load()) {
            updateActionStates();
            return;
        }
        const ImageSingleResult res = m_singleWatcher->result();
        if (!res.beforeImage.isNull()) {
            m_lastBeforeImage = res.beforeImage;
        }
        if (res.status == ImageJobStatus::Translated && !res.afterImage.isNull()) {
            m_lastAfterImage = res.afterImage;
            updatePreviewPixmaps();
            showToast(this, t("单图预览渲染完成（%1 块）", "Preview rendered (%1 block(s))").arg(res.blocks.size()), false);
        } else if (res.status == ImageJobStatus::SkippedLogo || res.status == ImageJobStatus::SkippedNoText) {
            m_lastAfterImage = QImage();
            updatePreviewPixmaps();
            m_previewAfter->setText(res.detail.isEmpty()
                ? t("已跳过此图（可点击「强制翻译此图」）", "Skipped (use 'Force Translate' to override)")
                : res.detail);
        } else if (!res.ok) {
            m_lastAfterImage = QImage();
            updatePreviewPixmaps();
            const QString msg = res.error.isEmpty() ? t("预览失败", "Preview failed") : res.error;
            m_previewAfter->setText(msg);
            showToast(this, msg, true);
        }
        if (!res.warning.isEmpty()) {
            m_batchWarnings->setText(res.warning);
            m_batchWarnings->setVisible(true);
        }
        updateActionStates();
    });

    connect(m_previewLoadWatcher, &QFutureWatcher<QPair<QImage, QImage>>::finished, this, [this]() {
        if (m_destroying.load()) return;
        const QString wantRel = m_previewLoadWatcher->property("relPath").toString();
        if (wantRel != m_selectedRelPath) return;
        const QPair<QImage, QImage> imgs = m_previewLoadWatcher->result();
        if (!imgs.first.isNull()) {
            m_lastBeforeImage = imgs.first;
            m_lastAfterImage = imgs.second;
            updatePreviewPixmaps();
            if (imgs.second.isNull()) {
                m_previewAfter->setText(t("尚未翻译，点击「预览当前图」生成译后预览",
                                          "Not translated yet; click 'Preview Selected'"));
            }
        }
    });

    connect(m_applyWatcher, &QFutureWatcher<bool>::finished, this, [this]() {
        m_applyBusy = false;
        if (m_destroying.load()) {
            updateActionStates();
            return;
        }
        const bool ok = m_applyWatcher->result();
        if (ok) {
            showToast(this,
                      t("已写回 %1 张图片至游戏目录（已自动备份）",
                        "Applied %1 image(s) to game folder (backed up)")
                          .arg(m_pendingAppliedCount),
                      false);
            emit gameFilesModified(effectiveRootDir());
        } else {
            showToast(this, t("写回失败：%1", "Apply failed: %1").arg(m_pendingApplyError), true);
        }
        updateActionStates();
    });

    connect(m_vlmServer, &LocalModelServer::stateChanged, this,
            [this](LocalModelServer::State, const QString &, const QString &) {
                if (m_destroying.load()) return;
                refreshBackendStatus();
                updateActionStates();
            });
    connect(m_vlmServer, &LocalModelServer::downloadProgress, this,
            [this](const QString &stage, qint64 received, qint64 total) {
                if (m_destroying.load()) return;
                const QString pct = total > 0
                    ? QStringLiteral("%1%").arg(qRound(100.0 * double(received) / double(total)))
                    : QStringLiteral("%1 MB").arg(double(received) / (1024.0 * 1024.0), 0, 'f', 1);
                m_backendStatus->setText(
                    t("正在下载本地 VLM (%1)：%2", "Downloading Local VLM (%1): %2").arg(stage, pct));
                Theme::setTone(m_backendStatus, "secondary");
            });
}

ImageTranslateTab::~ImageTranslateTab()
{
    stopAndWait();
}

void ImageTranslateTab::stopAndWait()
{
    m_destroying.store(true);
    m_singleCancel.store(true);
    if (m_vlmMenu) m_vlmMenu->close();
    if (m_translator) m_translator->requestCancelAndWake();
    if (m_probeWatcher && m_probeWatcher->isRunning()) m_probeWatcher->waitForFinished();
    if (m_singleWatcher && m_singleWatcher->isRunning()) m_singleWatcher->waitForFinished();
    if (m_previewLoadWatcher && m_previewLoadWatcher->isRunning()) m_previewLoadWatcher->waitForFinished();
    if (m_applyWatcher && m_applyWatcher->isRunning()) m_applyWatcher->waitForFinished();
    if (m_translator) m_translator->cancel();
    if (m_vlmServer && m_ownsVlmServer) {
        m_vlmServer->cancelDownload();
        m_vlmServer->stopSync(2000);
    }
}

QString ImageTranslateTab::t(const char *zh, const char *en) const
{
    return m_lang == 1 ? QString::fromUtf8(zh) : QString::fromUtf8(en);
}

bool ImageTranslateTab::isUnityEngine() const
{
    return m_profile.kind == engine::EngineKind::UnityMono
           || m_profile.kind == engine::EngineKind::UnityIl2Cpp;
}

QString ImageTranslateTab::effectiveRootDir() const
{
    if (!m_customDirOverride.trimmed().isEmpty())
        return QDir::cleanPath(m_customDirOverride.trimmed());
    if (!m_scanResult.rootDir.isEmpty())
        return m_scanResult.rootDir;
    return m_profile.gameDir;
}

void ImageTranslateTab::setGameRunning(bool running)
{
    m_gameRunning = running;
    updateActionStates();
}

void ImageTranslateTab::setProgressDirOverride(const QString &dir)
{
    m_progressDirOverride = dir;
}

void ImageTranslateTab::setCustomDirOverride(const QString &dir)
{
    m_customDirOverride = dir.trimmed();
    applyLanguageText();
    updateActionStates();
}

void ImageTranslateTab::setConfig(const AppConfig &cfg)
{
    m_cfg = cfg;
    if (m_vlmServer && m_ownsVlmServer) {
        m_vlmServer->setPortOverride(LocalModelServer::defaultVlmPort(m_cfg));
    }
}

void ImageTranslateTab::setLanguage(int language)
{
    m_lang = language;
    applyLanguageText();
    rebuildFileTable();
    refreshBackendStatus();
    loadXuatState();
    updateActionStates();
}

void ImageTranslateTab::setLocalModelApiKeyProvider(std::function<QString()> provider)
{
    if (m_translator)
        m_translator->setLocalModelApiKeyProvider(std::move(provider));
}

void ImageTranslateTab::refreshExternalState()
{
    loadXuatState();
    updateActionStates();
}

void ImageTranslateTab::triggerScan()
{
    onScanClicked();
}

void ImageTranslateTab::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updatePreviewPixmaps();
}

void ImageTranslateTab::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        updatePreviewPixmaps();
    }
}

void ImageTranslateTab::buildUi()
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("workshopImageScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);

    auto *content = new QWidget(scroll);
    auto *page = new QVBoxLayout(content);
    page->setContentsMargins(20, 10, 20, 12);
    page->setSpacing(10);

    // ---- Zone 1: Asset Scan & Settings ----
    auto *z1Top = new QWidget(content);
    auto *z1TopLay = new QHBoxLayout(z1Top);
    z1TopLay->setContentsMargins(0, 0, 0, 0);
    z1TopLay->setSpacing(10);
    m_assetSummary = new QLabel(z1Top);
    m_assetSummary->setObjectName(QStringLiteral("imgAssetSummary"));
    m_assetSummary->setWordWrap(true);
    m_browseDirBtn = new QPushButton(z1Top);
    m_browseDirBtn->setObjectName(QStringLiteral("imgBrowseDirBtn"));
    m_browseDirBtn->setProperty("variant", "plain");
    m_browseDirBtn->setAutoDefault(false);
    m_scanBtn = new QPushButton(z1Top);
    m_scanBtn->setObjectName(QStringLiteral("imgScanBtn"));
    m_scanBtn->setProperty("variant", "primary");
    m_scanBtn->setAutoDefault(false);
    z1TopLay->addWidget(m_assetSummary, 1);
    z1TopLay->addWidget(m_browseDirBtn);
    z1TopLay->addWidget(m_scanBtn);

    auto *z1BackendCtrl = new QWidget(content);
    auto *z1BackendLay = new QHBoxLayout(z1BackendCtrl);
    z1BackendLay->setContentsMargins(0, 0, 0, 0);
    z1BackendLay->setSpacing(10);
    m_ocrBackendCombo = new QComboBox(z1BackendCtrl);
    m_ocrBackendCombo->setObjectName(QStringLiteral("imgOcrBackendCombo"));
    m_ocrBackendCombo->setMinimumWidth(240);
    m_ocrBackendCombo->addItem(QString(), static_cast<int>(OcrBackendKind::Auto));
    m_ocrBackendCombo->addItem(QString(), static_cast<int>(OcrBackendKind::LocalVlm));
    m_ocrBackendCombo->addItem(QString(), static_cast<int>(OcrBackendKind::OnnxPpOcr));
    m_ocrBackendCombo->addItem(QString(), static_cast<int>(OcrBackendKind::WinRtOcr));
    m_ocrBackendCombo->addItem(QString(), static_cast<int>(OcrBackendKind::CloudVlm));

    m_vlmActionBtn = new QPushButton(z1BackendCtrl);
    m_vlmActionBtn->setObjectName(QStringLiteral("imgVlmActionBtn"));
    m_vlmActionBtn->setAutoDefault(false);
    m_vlmMenu = new QMenu(this);
    const auto &vlmPresets = LocalModelServer::builtInVlmModels();
    for (int i = 0; i < vlmPresets.size(); ++i) {
        const auto &preset = vlmPresets[i];
        const QString fn = QString::fromLatin1(preset.fileName);
        QAction *act = m_vlmMenu->addAction(QString::fromUtf8(preset.displayName));
        act->setObjectName(i == 0 ? QStringLiteral("imgVlmPresetPaddle") : QStringLiteral("imgVlmPresetQwen"));
        act->setData(fn);
        connect(act, &QAction::triggered, this, [this, fn]() {
            startLocalVlmPreset(fn);
        });
    }
    m_vlmActionBtn->setMenu(m_vlmMenu);

    z1BackendLay->addWidget(m_ocrBackendCombo, 1);
    z1BackendLay->addWidget(m_vlmActionBtn);

    m_backendLabel = new QLabel(content);
    auto *z1BackendRow = cards::makeRow(m_backendLabel, z1BackendCtrl);

    auto *z1StatusWrap = new QWidget(content);
    auto *z1StatusLay = new QVBoxLayout(z1StatusWrap);
    z1StatusLay->setContentsMargins(0, 2, 0, 2);
    z1StatusLay->setSpacing(2);
    m_backendStatus = new QLabel(z1StatusWrap);
    m_backendStatus->setObjectName(QStringLiteral("imgBackendStatus"));
    m_backendStatus->setWordWrap(true);
    Theme::setTone(m_backendStatus, "secondary");
    z1StatusLay->addWidget(m_backendStatus);

    m_logoFilterSwitch = new SwitchCheckBox(content);
    m_logoFilterSwitch->setObjectName(QStringLiteral("imgLogoFilterSwitch"));
    m_logoFilterSwitch->setChecked(true);
    auto *z1LogoRow = cards::makeRow(nullptr, m_logoFilterSwitch);

    m_unityWrap = new QWidget(content);
    auto *unityLay = new QVBoxLayout(m_unityWrap);
    unityLay->setContentsMargins(0, 0, 0, 0);
    unityLay->setSpacing(0);
    auto *unitySep = new QFrame(m_unityWrap);
    unitySep->setObjectName(QStringLiteral("rowSeparator"));
    unitySep->setFixedHeight(1);
    unityLay->addWidget(unitySep);

    m_xuatEnableSwitch = new SwitchCheckBox(m_unityWrap);
    m_xuatEnableSwitch->setObjectName(QStringLiteral("imgXuatEnableSwitch"));
    unityLay->addWidget(cards::makeRow(nullptr, m_xuatEnableSwitch));

    auto *unitySep2 = new QFrame(m_unityWrap);
    unitySep2->setObjectName(QStringLiteral("rowSeparator"));
    unitySep2->setFixedHeight(1);
    unityLay->addWidget(unitySep2);

    m_xuatDumpSwitch = new SwitchCheckBox(m_unityWrap);
    m_xuatDumpSwitch->setObjectName(QStringLiteral("imgXuatDumpSwitch"));
    unityLay->addWidget(cards::makeRow(nullptr, m_xuatDumpSwitch));

    m_xuatHint = new QLabel(m_unityWrap);
    m_xuatHint->setObjectName(QStringLiteral("imgXuatHint"));
    m_xuatHint->setWordWrap(true);
    m_xuatHint->setContentsMargins(0, 4, 0, 8);
    Theme::setTone(m_xuatHint, "secondary");
    unityLay->addWidget(m_xuatHint);
    m_unityWrap->setVisible(isUnityEngine());

    QWidget *z1Card = cards::addGroup(page, m_zone1Title,
                                      {cards::makeRow(nullptr, z1Top), z1BackendRow, z1StatusWrap, z1LogoRow},
                                      content);
    static_cast<QVBoxLayout *>(z1Card->layout())->addWidget(m_unityWrap);

    // ---- Zone 2: Batch Translation, Apply & Restore ----
    auto *z2BatchBtns = new QWidget(content);
    auto *z2BatchLay = new QHBoxLayout(z2BatchBtns);
    z2BatchLay->setContentsMargins(0, 0, 0, 0);
    z2BatchLay->setSpacing(8);
    m_startPauseBtn = new QPushButton(z2BatchBtns);
    m_startPauseBtn->setObjectName(QStringLiteral("imgStartPauseBtn"));
    m_startPauseBtn->setProperty("variant", "primary");
    m_startPauseBtn->setAutoDefault(false);
    m_cancelBtn = new QPushButton(z2BatchBtns);
    m_cancelBtn->setObjectName(QStringLiteral("imgCancelBtn"));
    m_cancelBtn->setAutoDefault(false);
    m_retryBtn = new QPushButton(z2BatchBtns);
    m_retryBtn->setObjectName(QStringLiteral("imgRetryBtn"));
    m_retryBtn->setProperty("variant", "plain");
    m_retryBtn->setAutoDefault(false);
    m_applyBtn = new QPushButton(z2BatchBtns);
    m_applyBtn->setObjectName(QStringLiteral("imgApplyBtn"));
    m_applyBtn->setProperty("variant", "primary");
    m_applyBtn->setAutoDefault(false);
    m_restoreBtn = new QPushButton(z2BatchBtns);
    m_restoreBtn->setObjectName(QStringLiteral("imgRestoreBtn"));
    m_restoreBtn->setProperty("variant", "plain");
    m_restoreBtn->setAutoDefault(false);
    z2BatchLay->addWidget(m_startPauseBtn);
    z2BatchLay->addWidget(m_cancelBtn);
    z2BatchLay->addWidget(m_retryBtn);
    z2BatchLay->addStretch(1);
    z2BatchLay->addWidget(m_applyBtn);
    z2BatchLay->addWidget(m_restoreBtn);

    auto *z2ProgWrap = new QWidget(content);
    auto *z2ProgLay = new QVBoxLayout(z2ProgWrap);
    z2ProgLay->setContentsMargins(0, 4, 0, 4);
    z2ProgLay->setSpacing(4);
    m_progressBar = new QProgressBar(z2ProgWrap);
    m_progressBar->setObjectName(QStringLiteral("imgProgressBar"));
    m_progressBar->setTextVisible(false);
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressStats = new QLabel(z2ProgWrap);
    m_progressStats->setObjectName(QStringLiteral("imgProgressStats"));
    m_progressStats->setWordWrap(true);
    Theme::setTone(m_progressStats, "secondary");
    m_batchWarnings = new QLabel(z2ProgWrap);
    m_batchWarnings->setObjectName(QStringLiteral("imgBatchWarnings"));
    m_batchWarnings->setWordWrap(true);
    Theme::setTone(m_batchWarnings, "warning");
    m_batchWarnings->hide();
    m_applyHint = new QLabel(z2ProgWrap);
    m_applyHint->setObjectName(QStringLiteral("imgApplyHint"));
    m_applyHint->setWordWrap(true);
    Theme::setTone(m_applyHint, "warning");
    m_applyHint->hide();
    z2ProgLay->addWidget(m_progressBar);
    z2ProgLay->addWidget(m_progressStats);
    z2ProgLay->addWidget(m_batchWarnings);
    z2ProgLay->addWidget(m_applyHint);

    cards::addGroup(page, m_zone2Title,
                    {cards::makeRow(nullptr, z2BatchBtns), z2ProgWrap},
                    content);

    // ---- Zone 3: File List & Side-by-Side Preview ----
    auto *z3Bar = new QWidget(content);
    auto *z3BarLay = new QHBoxLayout(z3Bar);
    z3BarLay->setContentsMargins(0, 0, 0, 0);
    z3BarLay->setSpacing(10);
    m_selectedFileLabel = new QLabel(z3Bar);
    m_selectedFileLabel->setObjectName(QStringLiteral("imgSelectedFileLabel"));
    Theme::setTone(m_selectedFileLabel, "secondary");
    m_previewBtn = new QPushButton(z3Bar);
    m_previewBtn->setObjectName(QStringLiteral("imgPreviewBtn"));
    m_previewBtn->setAutoDefault(false);
    m_forceTranslateBtn = new QPushButton(z3Bar);
    m_forceTranslateBtn->setObjectName(QStringLiteral("imgForceTranslateBtn"));
    m_forceTranslateBtn->setProperty("variant", "plain");
    m_forceTranslateBtn->setAutoDefault(false);
    z3BarLay->addWidget(m_selectedFileLabel, 1);
    z3BarLay->addWidget(m_previewBtn);
    z3BarLay->addWidget(m_forceTranslateBtn);

    m_fileTable = new QTableWidget(content);
    m_fileTable->setObjectName(QStringLiteral("imgFileTable"));
    m_fileTable->setColumnCount(4);
    m_fileTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_fileTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_fileTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Fixed);
    m_fileTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_fileTable->setColumnWidth(1, 136);
    m_fileTable->setColumnWidth(2, 76);
    m_fileTable->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_fileTable->verticalHeader()->hide();
    m_fileTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_fileTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_fileTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_fileTable->setShowGrid(false);
    m_fileTable->setMinimumHeight(92);
    m_fileTable->setMaximumHeight(112);

    auto *z3PreviewWrap = new QWidget(content);
    auto *z3PrevLay = new QHBoxLayout(z3PreviewWrap);
    z3PrevLay->setContentsMargins(0, 4, 0, 6);
    z3PrevLay->setSpacing(12);

    auto makePreviewCol = [&](QLabel *&titleOut, QLabel *&imgOut, const QString &objName) {
        auto *col = new QWidget(z3PreviewWrap);
        auto *colLay = new QVBoxLayout(col);
        colLay->setContentsMargins(0, 0, 0, 0);
        colLay->setSpacing(4);
        titleOut = new QLabel(col);
        Theme::setTone(titleOut, "secondary");
        imgOut = new QLabel(col);
        imgOut->setObjectName(objName);
        imgOut->setAlignment(Qt::AlignCenter);
        imgOut->setWordWrap(true);
        imgOut->setMinimumSize(200, 132);
        imgOut->setMaximumHeight(144);
        imgOut->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        colLay->addWidget(titleOut);
        colLay->addWidget(imgOut);
        return col;
    };
    z3PrevLay->addWidget(makePreviewCol(m_beforeTitle, m_previewBefore, QStringLiteral("imgPreviewBefore")), 1);
    z3PrevLay->addWidget(makePreviewCol(m_afterTitle, m_previewAfter, QStringLiteral("imgPreviewAfter")), 1);

    cards::addGroup(page, m_zone3Title,
                    {cards::makeRow(nullptr, z3Bar), m_fileTable, z3PreviewWrap},
                    content);

    page->addStretch(1);
    scroll->setWidget(content);

    connect(m_scanBtn, &QPushButton::clicked, this, &ImageTranslateTab::onScanClicked);
    connect(m_browseDirBtn, &QPushButton::clicked, this, &ImageTranslateTab::onBrowseCustomDirClicked);
    connect(m_vlmActionBtn, &QPushButton::clicked, this, &ImageTranslateTab::onVlmActionClicked);
    connect(m_ocrBackendCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        refreshBackendStatus();
        updateActionStates();
    });
    connect(m_xuatEnableSwitch, &QCheckBox::toggled, this, &ImageTranslateTab::onXuatSwitchToggled);
    connect(m_xuatDumpSwitch, &QCheckBox::toggled, this, &ImageTranslateTab::onXuatSwitchToggled);

    connect(m_startPauseBtn, &QPushButton::clicked, this, &ImageTranslateTab::onStartPauseClicked);
    connect(m_cancelBtn, &QPushButton::clicked, this, &ImageTranslateTab::onCancelBatchClicked);
    connect(m_retryBtn, &QPushButton::clicked, this, &ImageTranslateTab::onRetryFailedClicked);
    connect(m_applyBtn, &QPushButton::clicked, this, &ImageTranslateTab::onApplyToGameClicked);
    connect(m_restoreBtn, &QPushButton::clicked, this, &ImageTranslateTab::onRestoreBackupClicked);

    connect(m_fileTable, &QTableWidget::itemSelectionChanged, this, &ImageTranslateTab::onTableSelectionChanged);
    connect(m_previewBtn, &QPushButton::clicked, this, [this]() { startSingleTranslation(false); });
    connect(m_forceTranslateBtn, &QPushButton::clicked, this, [this]() { startSingleTranslation(true); });
}

} // namespace imgtr
