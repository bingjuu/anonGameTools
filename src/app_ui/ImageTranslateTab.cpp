#include "app_ui/ImageTranslateTab.h"

#include "detect/EngineDescriptor.h"
#include "ui_kit/CardGroup.h"
#include "ui_kit/EmbeddedTableModel.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/PageScaffold.h"
#include "ui_kit/SwitchCheckBox.h"
#include "ui_kit/Theme.h"
#include "ui_kit/ThemeOverlays.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QTableView>
#include <QVBoxLayout>

namespace imgtr {

class ImageFilesTableModel final : public agt::uikit::EmbeddedTableModelBase
{
public:
    struct Row {
        QString relPath;
        bool likelyLogo = false;
        bool isEncryptedRpgMaker = false;
        ImageJobStatus status = ImageJobStatus::Pending;
        int blockCount = 0;
        QString customDetail;
    };

    explicit ImageFilesTableModel(int language = 1, QObject *parent = nullptr)
        : EmbeddedTableModelBase(
              {{"文件路径", "File Path", Qt::AlignLeft | Qt::AlignVCenter},
               {"状态", "Status", Qt::AlignLeft | Qt::AlignVCenter},
               {"识别块数", "Blocks", Qt::AlignLeft | Qt::AlignVCenter},
               {"操作 / 详情", "Details", Qt::AlignLeft | Qt::AlignVCenter}},
              language,
              parent)
    {
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : int(m_rows.size());
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override
    {
        if (role != Qt::DisplayRole || !index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) {
            return {};
        }
        const auto &r = m_rows[index.row()];
        const auto tr = [this](const char *zh, const char *en) {
            return agt::uikit::I18nManager::text(language(), zh, en);
        };
        switch (index.column()) {
        case 0:
            return r.relPath;
        case 1:
            switch (r.status) {
            case ImageJobStatus::Pending:
                return r.likelyLogo ? tr("待处理 (疑似LOGO)", "Pending (Logo?)") : tr("待处理", "Pending");
            case ImageJobStatus::Translated:
                return tr("已翻译", "Translated");
            case ImageJobStatus::SkippedLogo:
                return tr("跳过 LOGO", "Skipped LOGO");
            case ImageJobStatus::SkippedNoText:
                return tr("无文字跳过", "No Text");
            case ImageJobStatus::Failed:
                return tr("失败", "Failed");
            }
            return {};
        case 2:
            return r.status == ImageJobStatus::Pending ? QStringLiteral("-") : QString::number(r.blockCount);
        case 3:
            if (!r.customDetail.isEmpty()) return r.customDetail;
            if (r.isEncryptedRpgMaker && r.likelyLogo) return tr("加密图 · 建议跳过 LOGO", "Encrypted · Likely LOGO");
            if (r.isEncryptedRpgMaker) return tr("加密图 (.rpgmvp/.png_)", "Encrypted (.rpgmvp/.png_)");
            if (r.likelyLogo) return tr("疑似标题/LOGO（默认跳过）", "Likely title/LOGO (skipped by default)");
            return tr("点击预览或批量处理", "Ready for preview/batch");
        default:
            return {};
        }
    }

    void setRows(QVector<Row> rows)
    {
        beginResetModel();
        m_rows = std::move(rows);
        m_rowByRelPath.clear();
        m_rowByRelPath.reserve(m_rows.size());
        for (int i = 0; i < m_rows.size(); ++i) {
            m_rowByRelPath.insert(m_rows[i].relPath, i);
        }
        endResetModel();
    }

    void clear()
    {
        if (m_rows.isEmpty()) return;
        beginResetModel();
        m_rows.clear();
        m_rowByRelPath.clear();
        endResetModel();
    }

    bool updateRow(const QString &relPath,
                   ImageJobStatus status,
                   int blockCount,
                   const QString &detail,
                   ImageJobStatus *prevStatusOut = nullptr)
    {
        const auto it = m_rowByRelPath.constFind(relPath);
        if (it == m_rowByRelPath.constEnd()) return false;
        const int row = it.value();
        if (row < 0 || row >= m_rows.size()) return false;
        if (prevStatusOut) *prevStatusOut = m_rows[row].status;
        m_rows[row].status = status;
        m_rows[row].blockCount = blockCount;
        m_rows[row].customDetail = detail;
        emit dataChanged(index(row, 1), index(row, 3), {Qt::DisplayRole});
        return true;
    }

    int syncAllFromTranslator(const ImageBatchTranslator *translator)
    {
        if (m_rows.isEmpty()) return 0;
        int translated = 0;
        bool anyChanged = false;
        for (Row &r : m_rows) {
            const ImageJobRecord rec = translator ? translator->recordFor(r.relPath) : ImageJobRecord{};
            if (rec.status == ImageJobStatus::Translated) ++translated;
            if (r.status != rec.status || r.blockCount != rec.blockCount || r.customDetail != rec.detail) {
                r.status = rec.status;
                r.blockCount = rec.blockCount;
                r.customDetail = rec.detail;
                anyChanged = true;
            }
        }
        if (anyChanged) {
            emit dataChanged(index(0, 1), index(int(m_rows.size()) - 1, 3), {Qt::DisplayRole});
        }
        return translated;
    }

    [[nodiscard]] QString relPathAt(int row) const
    {
        return (row >= 0 && row < m_rows.size()) ? m_rows[row].relPath : QString();
    }

private:
    QVector<Row> m_rows;
    QHash<QString, int> m_rowByRelPath;
};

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
    agt::uikit::applyStyledBackground(this);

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
    m_restoreWatcher = new QFutureWatcher<QPair<bool, QString>>(this);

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
            m_hasBatchProgress = false;
            m_translator->loadCheckpointOnly(m_scanResult.rootDir, m_progressDirOverride);
            rebuildFileTable();
            refreshScanSummaryText();

            if (!m_scanResult.warnings.isEmpty()) {
                m_batchWarnings->setText(m_scanResult.warnings.mid(0, 3).join(QStringLiteral("\n")));
                m_batchWarnings->setVisible(true);
            } else {
                m_batchWarnings->clear();
                m_batchWarnings->setVisible(false);
            }
            m_progressBar->setRange(0, std::max(1, int(m_scanResult.items.size())));
            m_progressBar->setValue(0);
            refreshProgressStatsText();
        } else {
            m_assetSummary->setText(t("扫描未完成：%1", "Scan incomplete: %1").arg(err));
            Theme::setTone(m_assetSummary, "warning");
        }
        updateActionStates();
    });

    connect(m_translator, &ImageBatchTranslator::checkpointSynced, this, [this]() {
        if (m_destroying.load()) return;
        syncTableFromTranslator();
    });

    connect(m_translator, &ImageBatchTranslator::imageUpdated, this, [this](const QString &relPath, ImageJobStatus) {
        if (m_destroying.load()) return;
        updateTableRow(relPath);
        updateActionStates();
    });

    connect(m_translator, &ImageBatchTranslator::progressChanged, this,
            [this](int done, int total, int skippedLogo, int failed) {
                if (m_destroying.load()) return;
                m_hasBatchProgress = true;
                m_lastDone = done;
                m_lastTotal = total;
                m_lastSkippedLogo = skippedLogo;
                m_lastFailed = failed;
                m_progressBar->setRange(0, std::max(1, total));
                m_progressBar->setValue(done);
                refreshProgressStatsText();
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
            m_afterPreviewKind = AfterPreviewKind::Placeholder;
            m_afterPreviewDetail.clear();
            updatePreviewPixmaps();
            showToast(this, t("单图预览渲染完成（%1 块）", "Preview rendered (%1 block(s))").arg(res.blocks.size()), false);
        } else if (res.status == ImageJobStatus::SkippedLogo || res.status == ImageJobStatus::SkippedNoText) {
            m_lastAfterImage = QImage();
            m_afterPreviewKind = AfterPreviewKind::Skipped;
            m_afterPreviewDetail = res.detail;
            updatePreviewPixmaps();
        } else if (!res.ok) {
            m_lastAfterImage = QImage();
            m_afterPreviewKind = AfterPreviewKind::PreviewFailed;
            m_afterPreviewDetail = res.error;
            updatePreviewPixmaps();
            const QString msg = m_previewAfter ? m_previewAfter->text()
                                               : (res.error.isEmpty() ? t("预览失败", "Preview failed") : res.error);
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
            m_afterPreviewKind = imgs.second.isNull() ? AfterPreviewKind::Untranslated : AfterPreviewKind::Placeholder;
            m_afterPreviewDetail.clear();
            updatePreviewPixmaps();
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

    connect(m_restoreWatcher, &QFutureWatcher<QPair<bool, QString>>::finished, this, [this]() {
        m_restoreBusy = false;
        if (m_destroying.load()) {
            updateActionStates();
            return;
        }
        const QPair<bool, QString> res = m_restoreWatcher->result();
        if (res.first) {
            showToast(this, t("已还原游戏图片与配置至修改前状态", "Restored images and config to original state"), false);
            loadXuatState();
            emit gameFilesModified(m_pendingRestoreRoot);
        } else {
            showToast(this, t("还原失败：%1", "Restore failed: %1").arg(res.second), true);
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
    if (m_restoreWatcher && m_restoreWatcher->isRunning()) m_restoreWatcher->waitForFinished();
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
    const auto *desc = agt::detect::findEngineDescriptor(m_profile.kind);
    return desc && QLatin1String(desc->imageScannerKey) == QLatin1String("unity");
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
    m_lang = (language == 0) ? 0 : 1;
    applyLanguageText();
    if (m_fileModel) m_fileModel->setLanguage(m_lang);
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
    if (!event) return;
    if (event->type() == QEvent::LanguageChange) {
        const int target = agt::uikit::I18nManager::instance().language();
        if (m_lang != target) {
            setLanguage(target);
        }
    } else if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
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
    m_xuatDumpSwitch = new SwitchCheckBox(m_unityWrap);
    m_xuatDumpSwitch->setObjectName(QStringLiteral("imgXuatDumpSwitch"));
    auto *unityRowsWrap = new QWidget(m_unityWrap);
    auto *unityRowsLay = new QVBoxLayout(unityRowsWrap);
    cards::addRows(unityRowsLay, {cards::makeRow(nullptr, m_xuatEnableSwitch), cards::makeRow(nullptr, m_xuatDumpSwitch)});
    unityRowsLay->setContentsMargins(0, 0, 0, 0);
    unityLay->addWidget(unityRowsWrap);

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

    m_fileModel = new ImageFilesTableModel(m_lang, content);
    m_fileTable = new QTableView(content);
    agt::uikit::configureEmbeddedTableView(m_fileTable, m_fileModel, QStringLiteral("imgFileTable"), -1, 92);
    m_fileTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_fileTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_fileTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Fixed);
    m_fileTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_fileTable->setColumnWidth(1, 136);
    m_fileTable->setColumnWidth(2, 76);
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

    connect(m_fileTable->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this](const QItemSelection &, const QItemSelection &) {
        onTableSelectionChanged();
    });
    connect(m_previewBtn, &QPushButton::clicked, this, [this]() { startSingleTranslation(false); });
    connect(m_forceTranslateBtn, &QPushButton::clicked, this, [this]() { startSingleTranslation(true); });
}

void ImageTranslateTab::rebuildFileTable()
{
    m_itemByRelPath.clear();
    m_translatedCount.store(0, std::memory_order_relaxed);
    m_encryptedCount = 0;
    m_logoHintCount = 0;
    if (!m_fileModel) return;
    if (!m_scanned) {
        m_fileModel->clear();
        return;
    }
    QVector<ImageFilesTableModel::Row> rows;
    rows.reserve(m_scanResult.items.size());
    int translated = 0;
    for (const ScannedImageItem &item : m_scanResult.items) {
        m_itemByRelPath.insert(item.relPath, item);
        if (item.isEncryptedRpgMaker) ++m_encryptedCount;
        if (item.likelyLogo) ++m_logoHintCount;
        const ImageJobRecord rec = m_translator ? m_translator->recordFor(item.relPath) : ImageJobRecord{};
        if (rec.status == ImageJobStatus::Translated) ++translated;
        rows.push_back({item.relPath, item.likelyLogo, item.isEncryptedRpgMaker, rec.status, rec.blockCount, rec.detail});
    }
    m_translatedCount.store(translated, std::memory_order_relaxed);
    m_fileModel->setRows(std::move(rows));
}

void ImageTranslateTab::syncTableFromTranslator()
{
    if (!m_fileModel) return;
    const int translated = m_fileModel->syncAllFromTranslator(m_translator);
    m_translatedCount.store(translated, std::memory_order_relaxed);
    updateActionStates();
}

void ImageTranslateTab::updateTableRow(const QString &relPath)
{
    if (!m_fileModel || !m_translator) return;
    const ImageJobRecord rec = m_translator->recordFor(relPath);
    ImageJobStatus prevStatus = ImageJobStatus::Pending;
    if (m_fileModel->updateRow(relPath, rec.status, rec.blockCount, rec.detail, &prevStatus)) {
        if (prevStatus != rec.status) {
            if (prevStatus == ImageJobStatus::Translated) {
                m_translatedCount.fetch_sub(1, std::memory_order_relaxed);
            }
            if (rec.status == ImageJobStatus::Translated) {
                m_translatedCount.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
}

void ImageTranslateTab::onTableSelectionChanged()
{
    if (!m_fileTable || !m_fileTable->selectionModel() || !m_fileModel) return;
    const QModelIndexList rows = m_fileTable->selectionModel()->selectedRows();
    if (rows.isEmpty()) {
        m_selectedRelPath.clear();
        m_selectedFileLabel->setText(t("未选择图片", "No image selected"));
        updateActionStates();
        return;
    }
    const QString relPath = m_fileModel->relPathAt(rows.first().row());
    if (relPath.isEmpty()) return;
    m_selectedRelPath = relPath;
    m_selectedFileLabel->setText(m_selectedRelPath);
    updateActionStates();
    startAsyncLoadPreviewForRow(m_selectedRelPath);
}

} // namespace imgtr
