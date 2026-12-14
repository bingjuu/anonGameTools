#include "app_ui/OfflineWorkshopDialog.h"

#include "ui_kit/CardGroup.h"
#include "ui_kit/EmbeddedTableModel.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/PageScaffold.h"
#include "foundation/BackupStore.h"
#include "offline_workshop/OfflineCodecs.h"
#include "ui_kit/SegmentedTabBar.h"
#include "ui_kit/Theme.h"
#include "ui_kit/ThemeOverlays.h"
#include "llm/EndpointPolicy.h"
#include "app_ui/ImageTranslateTab.h"

#include <QCloseEvent>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QStandardPaths>
#include <QTableView>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace workshop {
namespace {
constexpr int kSamplePreviewCap = 200;
}

class WorkshopSampleTableModel final : public agt::uikit::EmbeddedTableModelBase
{
public:
    struct Row {
        QString source;
        QString translation;
    };

    explicit WorkshopSampleTableModel(int language = 1, QObject *parent = nullptr)
        : EmbeddedTableModelBase(
              {{"原文", "Source", Qt::AlignLeft | Qt::AlignVCenter},
               {"译文", "Translation", Qt::AlignLeft | Qt::AlignVCenter}},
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
        switch (index.column()) {
        case 0: return r.source;
        case 1: return r.translation;
        default: return {};
        }
    }

    void setRows(QVector<Row> rows)
    {
        beginResetModel();
        m_rows = std::move(rows);
        endResetModel();
    }

    void clear()
    {
        if (m_rows.isEmpty()) return;
        beginResetModel();
        m_rows.clear();
        endResetModel();
    }

private:
    QVector<Row> m_rows;
};

OfflineWorkshopDialog::OfflineWorkshopDialog(const engine::EngineProfile &profile,
                                             const AppConfig &cfg,
                                             std::shared_ptr<const MToolDictionary> preDict,
                                             bool gameRunning,
                                             int language,
                                             QWidget *parent,
                                             LocalModelServer *externalVlmServer)
    : QDialog(parent)
    , m_profile(profile)
    , m_cfg(cfg)
    , m_preDict(std::move(preDict))
    , m_codec(OfflineCodecRegistry::findCodec(profile))
    , m_gameRunning(gameRunning)
    , m_lang(language)
{
    setObjectName(QStringLiteral("offlineWorkshopDialog"));
    agt::uikit::applyStyledBackground(this);
    resize(820, 680);

    m_translator = new OfflineBatchTranslator(this);
    m_translator->setPreDictionary(m_preDict);
    m_extractWatcher = new QFutureWatcher<bool>(this);
    m_applyWatcher = new QFutureWatcher<bool>(this);
    m_restoreWatcher = new QFutureWatcher<QPair<bool, QString>>(this);
    m_exportWatcher = new QFutureWatcher<ExportTaskResult>(this);

    buildUi(externalVlmServer);
    applyLanguageText();
    updateActionStates();
    if (!m_codec && m_tabs && m_tabs->count() > 1) {
        m_tabs->setCurrentIndex(1);
    }

    connect(m_extractWatcher, &QFutureWatcher<bool>::finished, this, [this]() {
        m_extractBusy = false;
        if (m_taskCancel.load()) {
            updateActionStates();
            return;
        }
        const bool ok = m_extractWatcher->result();
        if (ok) {
            m_extraction = std::move(m_pendingExtraction);
            m_extracted = true;
            m_hasBatchProgress = false;
            m_preMatchedPreview = 0;
            if (m_preDict) {
                QString dummy;
                for (const QString &u : m_extraction.uniqueTexts) {
                    if (m_preDict->lookup(u, dummy)) ++m_preMatchedPreview;
                }
            }
            const int uniqueCount = int(m_extraction.uniqueTexts.size());
            refreshExtractStatsText();
            if (!m_extraction.warnings.isEmpty()) {
                m_extractWarnings->setText(m_extraction.warnings.mid(0, 3).join(QStringLiteral("\n")));
                m_extractWarnings->setVisible(true);
            } else {
                m_extractWarnings->clear();
                m_extractWarnings->setVisible(false);
            }
            m_progressBar->setRange(0, std::max(1, uniqueCount));
            m_progressBar->setValue(m_preMatchedPreview);
            refreshProgressStatsText();
            refreshSampleTable();
        } else {
            m_extractStats->setText(t("提取失败：%1", "Extraction failed: %1").arg(m_pendingExtractError));
            Theme::setTone(m_extractStats, "danger");
        }
        updateActionStates();
    });

    connect(m_applyWatcher, &QFutureWatcher<bool>::finished, this, [this]() {
        m_applyBusy = false;
        if (m_taskCancel.load()) {
            updateActionStates();
            return;
        }
        const bool ok = m_applyWatcher->result();
        if (ok) {
            showToast(this,
                      t("写回完成：修改 %1 个文件，替换 %2 条（已自动备份）",
                        "Applied: %1 file(s) modified, %2 entries replaced (backed up)")
                          .arg(m_pendingApplyReport.filesModified)
                          .arg(m_pendingApplyReport.entriesReplaced),
                      false);
            if (m_imageTab) m_imageTab->refreshExternalState();
            emit gameFilesModified(m_profile.gameDir);
        } else {
            showToast(this, t("写回失败：%1", "Apply failed: %1").arg(m_pendingApplyError), true);
        }
        updateActionStates();
    });

    connect(m_restoreWatcher, &QFutureWatcher<QPair<bool, QString>>::finished, this, [this]() {
        m_restoreBusy = false;
        if (m_taskCancel.load()) {
            updateActionStates();
            return;
        }
        const QPair<bool, QString> res = m_restoreWatcher->result();
        if (res.first) {
            showToast(this, t("已还原游戏至修改前状态", "Game files restored to original state"), false);
            if (m_imageTab) m_imageTab->refreshExternalState();
            emit gameFilesModified(m_profile.gameDir);
        } else {
            showToast(this, t("还原失败：%1", "Restore failed: %1").arg(res.second), true);
        }
        updateActionStates();
    });

    connect(m_exportWatcher, &QFutureWatcher<ExportTaskResult>::finished, this, [this]() {
        m_exportBusy = false;
        if (m_taskCancel.load()) {
            updateActionStates();
            return;
        }
        const ExportTaskResult res = m_exportWatcher->result();
        if (res.loadToLive) {
            if (!res.ok) {
                showToast(this, t("生成实时词典失败：%1", "Failed to build live dictionary: %1").arg(res.error), true);
                updateActionStates();
                return;
            }
            if (m_importToLiveCb) {
                QString err;
                if (!m_importToLiveCb(res.destPath, &err)) {
                    showToast(this, t("加载到实时词典失败：%1", "Failed to load live dictionary: %1").arg(err), true);
                    updateActionStates();
                    return;
                }
            }
            emit liveDictionaryImported(m_profile.gameDir, res.destPath);
            showToast(this, t("已导入 %1 条译文至实时翻译词典", "Loaded %1 entries into live translation dictionary").arg(res.count), false);
        } else {
            if (res.ok) {
                showToast(this, t("已导出 %1 条译文", "Exported %1 entries").arg(res.count), false);
            } else {
                showToast(this, t("导出失败：%1", "Export failed: %1").arg(res.error), true);
            }
        }
        updateActionStates();
    });

    connect(m_translator, &OfflineBatchTranslator::progressChanged, this,
            [this](int done, int total, int preMatched, int failed, double itemsPerSec) {
                m_hasBatchProgress = true;
                m_lastDone = done;
                m_lastTotal = total;
                m_lastPreMatched = preMatched;
                m_lastFailed = failed;
                m_lastItemsPerSec = itemsPerSec;
                m_progressBar->setRange(0, std::max(1, total));
                m_progressBar->setValue(done);
                refreshProgressStatsText();
                if (!m_lastSampleRefresh.isValid() || m_lastSampleRefresh.elapsed() >= 180) {
                    refreshSampleTable();
                    m_lastSampleRefresh.restart();
                }
                updateActionStates();
            });

    connect(m_translator, &OfflineBatchTranslator::warningAdded, this, [this](const QString &w) {
        m_translateWarnings->setText(w);
        m_translateWarnings->setVisible(true);
    });

    connect(m_translator, &OfflineBatchTranslator::finished, this, [this](bool ok, const QString &err) {
        if (ok) {
            showToast(this, t("离线批量翻译已完成", "Offline batch translation finished"), false);
        } else if (!err.isEmpty() && err != QStringLiteral("Paused") && err != QStringLiteral("Cancelled")) {
            showToast(this, t("批量翻译结束：%1", "Batch translation finished: %1").arg(err), true);
        }
        refreshSampleTable();
        updateActionStates();
    });
}

OfflineWorkshopDialog::~OfflineWorkshopDialog()
{
    cancelAndWaitTasks();
}

void OfflineWorkshopDialog::cancelAndWaitTasks()
{
    m_taskCancel.store(true);
    if (m_translator) m_translator->cancel();
    if (m_imageTab) m_imageTab->stopAndWait();
    if (m_extractWatcher && m_extractWatcher->isRunning()) {
        m_extractWatcher->waitForFinished();
    }
    if (m_applyWatcher && m_applyWatcher->isRunning()) {
        m_applyWatcher->waitForFinished();
    }
    if (m_restoreWatcher && m_restoreWatcher->isRunning()) {
        m_restoreWatcher->waitForFinished();
    }
    if (m_exportWatcher && m_exportWatcher->isRunning()) {
        m_exportWatcher->waitForFinished();
    }
}

void OfflineWorkshopDialog::closeEvent(QCloseEvent *event)
{
    cancelAndWaitTasks();
    QDialog::closeEvent(event);
}

void OfflineWorkshopDialog::changeEvent(QEvent *event)
{
    if (event && event->type() == QEvent::LanguageChange) {
        const int target = agt::uikit::I18nManager::instance().language();
        if (m_lang != target) {
            m_lang = target;
            applyLanguageText();
            updateActionStates();
        }
    }
    QDialog::changeEvent(event);
}

QString OfflineWorkshopDialog::t(const char *zh, const char *en) const
{
    return m_lang == 1 ? QString::fromUtf8(zh) : QString::fromUtf8(en);
}

void OfflineWorkshopDialog::setGameRunning(bool running)
{
    m_gameRunning = running;
    updateActionStates();
    if (m_imageTab) m_imageTab->setGameRunning(running);
}

void OfflineWorkshopDialog::setProgressDirOverride(const QString &dir)
{
    m_progressDirOverride = dir;
    if (m_imageTab) m_imageTab->setProgressDirOverride(dir);
}

void OfflineWorkshopDialog::setImportToLiveCallback(std::function<bool(const QString &, QString *)> cb)
{
    m_importToLiveCb = std::move(cb);
}

void OfflineWorkshopDialog::setLocalModelApiKeyProvider(std::function<QString()> provider)
{
    if (m_translator)
        m_translator->setLocalModelApiKeyProvider(provider);
    if (m_imageTab)
        m_imageTab->setLocalModelApiKeyProvider(std::move(provider));
}

void OfflineWorkshopDialog::triggerExtract()
{
    onExtractClicked();
}

void OfflineWorkshopDialog::buildUi(LocalModelServer *externalVlmServer)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 12, 0, 0);
    outer->setSpacing(0);

    m_tabs = new SegmentedTabWidget(this);
    m_tabs->setObjectName(QStringLiteral("workshopMainTabs"));
    m_tabs->setDocumentMode(true);
    m_tabs->tabBar()->setDrawBase(false);
    m_tabs->tabBar()->setExpanding(false);
    outer->addWidget(m_tabs, 1);

    auto *scroll = new QScrollArea(m_tabs);
    scroll->setObjectName(QStringLiteral("workshopTextScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto *content = new QWidget(scroll);
    auto *page = new QVBoxLayout(content);
    page->setContentsMargins(20, 16, 20, 20);
    page->setSpacing(16);

    // ---- Zone 1: Source & Extract ----
    auto *z1Top = new QWidget(content);
    auto *z1TopLay = new QHBoxLayout(z1Top);
    z1TopLay->setContentsMargins(0, 0, 0, 0);
    z1TopLay->setSpacing(12);
    m_codecBadge = new QLabel(z1Top);
    m_codecBadge->setObjectName(QStringLiteral("workshopCodecBadge"));
    m_codecBadge->setWordWrap(true);
    m_extractBtn = new QPushButton(z1Top);
    m_extractBtn->setObjectName(QStringLiteral("workshopExtractBtn"));
    m_extractBtn->setProperty("variant", "primary");
    m_extractBtn->setAutoDefault(false);
    z1TopLay->addWidget(m_codecBadge, 1);
    z1TopLay->addWidget(m_extractBtn);

    auto *z1StatsWrap = new QWidget(content);
    auto *z1StatsLay = new QVBoxLayout(z1StatsWrap);
    z1StatsLay->setContentsMargins(0, 6, 0, 6);
    z1StatsLay->setSpacing(4);
    m_extractStats = new QLabel(z1StatsWrap);
    m_extractStats->setObjectName(QStringLiteral("workshopExtractStats"));
    m_extractStats->setWordWrap(true);
    Theme::setTone(m_extractStats, "secondary");
    m_extractWarnings = new QLabel(z1StatsWrap);
    m_extractWarnings->setObjectName(QStringLiteral("workshopExtractWarnings"));
    m_extractWarnings->setWordWrap(true);
    Theme::setTone(m_extractWarnings, "warning");
    m_extractWarnings->hide();
    z1StatsLay->addWidget(m_extractStats);
    z1StatsLay->addWidget(m_extractWarnings);

    cards::addGroup(page, m_zone1Title, {cards::makeRow(nullptr, z1Top), z1StatsWrap}, content);

    // ---- Zone 2: Batch Translation ----
    auto *z2Actions = new QWidget(content);
    auto *z2ActLay = new QHBoxLayout(z2Actions);
    z2ActLay->setContentsMargins(0, 0, 0, 0);
    z2ActLay->setSpacing(12);
    m_endpointLabel = new QLabel(z2Actions);
    m_endpointLabel->setObjectName(QStringLiteral("workshopEndpointLabel"));
    m_endpointLabel->setWordWrap(true);
    Theme::setTone(m_endpointLabel, "secondary");
    m_startPauseBtn = new QPushButton(z2Actions);
    m_startPauseBtn->setObjectName(QStringLiteral("workshopStartPauseBtn"));
    m_startPauseBtn->setProperty("variant", "primary");
    m_startPauseBtn->setAutoDefault(false);
    m_retryFailedBtn = new QPushButton(z2Actions);
    m_retryFailedBtn->setObjectName(QStringLiteral("workshopRetryBtn"));
    m_retryFailedBtn->setProperty("variant", "plain");
    m_retryFailedBtn->setAutoDefault(false);
    z2ActLay->addWidget(m_endpointLabel, 1);
    z2ActLay->addWidget(m_retryFailedBtn);
    z2ActLay->addWidget(m_startPauseBtn);

    auto *z2ProgWrap = new QWidget(content);
    auto *z2ProgLay = new QVBoxLayout(z2ProgWrap);
    z2ProgLay->setContentsMargins(0, 8, 0, 8);
    z2ProgLay->setSpacing(6);
    m_progressBar = new QProgressBar(z2ProgWrap);
    m_progressBar->setObjectName(QStringLiteral("workshopProgressBar"));
    m_progressBar->setTextVisible(false);
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressStats = new QLabel(z2ProgWrap);
    m_progressStats->setObjectName(QStringLiteral("workshopProgressStats"));
    m_progressStats->setWordWrap(true);
    Theme::setTone(m_progressStats, "secondary");
    m_translateWarnings = new QLabel(z2ProgWrap);
    m_translateWarnings->setObjectName(QStringLiteral("workshopTranslateWarnings"));
    m_translateWarnings->setWordWrap(true);
    Theme::setTone(m_translateWarnings, "warning");
    m_translateWarnings->hide();
    z2ProgLay->addWidget(m_progressBar);
    z2ProgLay->addWidget(m_progressStats);
    z2ProgLay->addWidget(m_translateWarnings);

    cards::addGroup(page, m_zone2Title, {cards::makeRow(nullptr, z2Actions), z2ProgWrap}, content);

    // ---- Zone 3: Export & Apply ----
    auto *z3Btns = new QWidget(content);
    auto *z3Lay = new QHBoxLayout(z3Btns);
    z3Lay->setContentsMargins(0, 0, 0, 0);
    z3Lay->setSpacing(10);
    m_exportJsonBtn = new QPushButton(z3Btns);
    m_exportJsonBtn->setObjectName(QStringLiteral("workshopExportBtn"));
    m_exportJsonBtn->setAutoDefault(false);
    m_loadToLiveBtn = new QPushButton(z3Btns);
    m_loadToLiveBtn->setObjectName(QStringLiteral("workshopLoadLiveBtn"));
    m_loadToLiveBtn->setAutoDefault(false);
    m_applyToGameBtn = new QPushButton(z3Btns);
    m_applyToGameBtn->setObjectName(QStringLiteral("workshopApplyBtn"));
    m_applyToGameBtn->setProperty("variant", "primary");
    m_applyToGameBtn->setAutoDefault(false);
    m_restoreBackupBtn = new QPushButton(z3Btns);
    m_restoreBackupBtn->setObjectName(QStringLiteral("workshopRestoreBtn"));
    m_restoreBackupBtn->setProperty("variant", "plain");
    m_restoreBackupBtn->setAutoDefault(false);
    z3Lay->addWidget(m_exportJsonBtn);
    z3Lay->addWidget(m_loadToLiveBtn);
    z3Lay->addStretch(1);
    z3Lay->addWidget(m_applyToGameBtn);
    z3Lay->addWidget(m_restoreBackupBtn);

    auto *z3HintWrap = new QWidget(content);
    auto *z3HintLay = new QVBoxLayout(z3HintWrap);
    z3HintLay->setContentsMargins(0, 4, 0, 8);
    m_applyHint = new QLabel(z3HintWrap);
    m_applyHint->setObjectName(QStringLiteral("workshopApplyHint"));
    m_applyHint->setWordWrap(true);
    Theme::setTone(m_applyHint, "warning");
    m_applyHint->hide();
    z3HintLay->addWidget(m_applyHint);

    cards::addGroup(page, m_zone3Title, {cards::makeRow(nullptr, z3Btns), z3HintWrap}, content);

    // ---- Zone 4: Sample Preview (capped at 200 rows) ----
    m_filterEdit = new QLineEdit(content);
    m_filterEdit->setObjectName(QStringLiteral("workshopFilterEdit"));
    m_sampleModel = new WorkshopSampleTableModel(m_lang, content);
    m_sampleTable = new QTableView(content);
    agt::uikit::configureEmbeddedTableView(m_sampleTable, m_sampleModel, QStringLiteral("workshopSampleTable"), -1, 220);
    m_sampleTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_sampleTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);

    cards::addGroup(page, m_zone4Title, {cards::makeRow(nullptr, m_filterEdit), m_sampleTable}, content);

    page->addStretch(1);
    scroll->setWidget(content);

    m_tabs->addTab(scroll, QString());

    m_imageTab = new imgtr::ImageTranslateTab(m_profile, m_cfg, m_preDict, m_gameRunning, m_lang, m_tabs, externalVlmServer);
    m_tabs->addTab(m_imageTab, QString());

    connect(m_imageTab, &imgtr::ImageTranslateTab::gameFilesModified, this, [this](const QString &gameDir) {
        updateActionStates();
        emit gameFilesModified(gameDir);
    });
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int) {
        updateActionStates();
        if (m_imageTab) m_imageTab->refreshExternalState();
    });

    connect(m_extractBtn, &QPushButton::clicked, this, &OfflineWorkshopDialog::onExtractClicked);
    connect(m_startPauseBtn, &QPushButton::clicked, this, &OfflineWorkshopDialog::onStartPauseClicked);
    connect(m_retryFailedBtn, &QPushButton::clicked, this, &OfflineWorkshopDialog::onRetryFailedClicked);
    connect(m_exportJsonBtn, &QPushButton::clicked, this, &OfflineWorkshopDialog::onExportJsonClicked);
    connect(m_loadToLiveBtn, &QPushButton::clicked, this, &OfflineWorkshopDialog::onLoadToLiveClicked);
    connect(m_applyToGameBtn, &QPushButton::clicked, this, &OfflineWorkshopDialog::onApplyToGameClicked);
    connect(m_restoreBackupBtn, &QPushButton::clicked, this, &OfflineWorkshopDialog::onRestoreBackupClicked);
    connect(m_filterEdit, &QLineEdit::textChanged, this, &OfflineWorkshopDialog::refreshSampleTable);
}

void OfflineWorkshopDialog::applyLanguageText()
{
    setWindowTitle(t("离线翻译工坊", "Offline Translation Workshop"));
    if (m_tabs && m_tabs->count() >= 2) {
        m_tabs->setTabText(0, t("文本翻译", "Text Translation"));
        m_tabs->setTabText(1, t("图片翻译", "Image Translation"));
    }
    m_zone1Title->setText(t("1. 源数据与提取", "1. Source & Extraction"));
    m_zone2Title->setText(t("2. 批量翻译", "2. Batch Translation"));
    m_zone3Title->setText(t("3. 导出与应用", "3. Export & Apply"));
    m_zone4Title->setText(t("4. 抽样预览（最多展示 200 条）", "4. Sample Preview (capped at 200 rows)"));

    if (m_codec) {
        m_codecBadge->setText(t("引擎适配器：%1 · %2", "Codec: %1 · %2")
                                  .arg(m_codec->displayName(m_lang), QFileInfo(m_profile.gameDir).fileName()));
        Theme::setTone(m_codecBadge, nullptr);
    } else if (m_profile.gameDir.isEmpty()) {
        m_codecBadge->setText(t("未加载游戏；请在「图片翻译」页签点击「自定义目录…」选择任意图片文件夹",
                                "No game loaded; use the 'Image Translation' tab and click 'Custom Folder…' to pick any image folder"));
        Theme::setTone(m_codecBadge, "secondary");
    } else {
        m_codecBadge->setText(t("当前引擎无静态文本工坊，请使用「图片翻译」页签或实时翻译",
                                "No static text codec for this engine; use the 'Image Translation' tab or live translation"));
        Theme::setTone(m_codecBadge, "secondary");
    }

    m_extractBtn->setText(t("扫描提取", "Scan & Extract"));
    if (!m_extracted) {
        m_extractStats->setText(m_codec
            ? t("点击「扫描提取」只读扫描游戏文本，不改动游戏目录。",
                "Click 'Scan & Extract' to read game texts without modifying any game files.")
            : (m_profile.gameDir.isEmpty()
                ? t("在启动页选择游戏后可使用静态文本提取；现在可直接在「图片翻译」页签处理任意文件夹中的图片。",
                    "Pick a game on the Launch tab for static text extraction, or translate images from any folder in 'Image Translation'.")
                : t("当前游戏不支持静态文本提取；可切换到「图片翻译」页签处理游戏图片与贴图。",
                    "Static text extraction is unavailable for this engine; switch to 'Image Translation' for images/textures.")));
    } else {
        refreshExtractStatsText();
        refreshProgressStatsText();
    }

    const auto ep = agt::llm_policy::effectiveEndpoint(m_cfg);
    m_endpointLabel->setText(
        ep.isBuiltInLocal
            ? t("当前模型：内置本地模型 (%1)", "Endpoint: Built-in local (%1)").arg(ep.modelName)
            : t("当前模型：%1 (%2)", "Endpoint: %1 (%2)").arg(ep.modelName, ep.apiAddress));

    m_retryFailedBtn->setText(t("重试失败项", "Retry failed"));
    m_exportJsonBtn->setText(t("导出 ManualTransFile.json", "Export ManualTransFile.json"));
    m_loadToLiveBtn->setText(t("导入到实时词典", "Load to live dict"));
    m_applyToGameBtn->setText(t("写回游戏（自动备份）", "Apply to game (auto-backup)"));
    m_restoreBackupBtn->setText(t("一键还原备份", "Restore backup"));

    m_filterEdit->setPlaceholderText(t("输入关键词过滤抽样预览…", "Filter preview rows by keyword…"));
    if (m_sampleModel) m_sampleModel->setLanguage(m_lang);
}

void OfflineWorkshopDialog::refreshExtractStatsText()
{
    if (!m_extracted || !m_extractStats) return;
    const int totalEntries = int(m_extraction.entries.size());
    const int uniqueCount = int(m_extraction.uniqueTexts.size());
    const int toTranslate = std::max(0, uniqueCount - m_preMatchedPreview);
    m_extractStats->setText(
        t("总条数 %1 · 去重 %2 · 词典已命中 %3 · 待翻译 %4 · 耗时 %5 ms",
          "Total %1 · Unique %2 · Dict matched %3 · Pending %4 · %5 ms")
            .arg(totalEntries).arg(uniqueCount).arg(m_preMatchedPreview).arg(toTranslate).arg(m_extraction.elapsedMs));
    Theme::setTone(m_extractStats, "success");
}

void OfflineWorkshopDialog::refreshProgressStatsText()
{
    if (!m_extracted || !m_progressStats) return;
    if (m_hasBatchProgress) {
        m_progressStats->setText(
            t("%1 / %2 · 预命中 %3 · 失败 %4 · %5 条/秒",
              "%1 / %2 · Pre-matched %3 · Failed %4 · %5 items/s")
                .arg(m_lastDone).arg(m_lastTotal).arg(m_lastPreMatched).arg(m_lastFailed).arg(m_lastItemsPerSec, 0, 'f', 1));
        Theme::setTone(m_progressStats, m_lastFailed > 0 ? "warning" : "secondary");
    } else {
        const int uniqueCount = int(m_extraction.uniqueTexts.size());
        const int toTranslate = std::max(0, uniqueCount - m_preMatchedPreview);
        const int pct = uniqueCount > 0 ? int((qint64(m_preMatchedPreview) * 100) / uniqueCount) : 0;
        m_progressStats->setText(
            t("进度 %1 / %2 (%3%) · 词典预命中 %4 · 待翻译 %5",
              "Progress %1 / %2 (%3%) · Pre-matched %4 · Pending %5")
                .arg(m_preMatchedPreview).arg(uniqueCount).arg(pct).arg(m_preMatchedPreview).arg(toTranslate));
        Theme::setTone(m_progressStats, "secondary");
    }
}

void OfflineWorkshopDialog::updateActionStates()
{
    const bool trRunning = m_translator && m_translator->isRunning();
    const bool trPaused = m_translator && m_translator->isPaused();
    const bool hasCodec = (m_codec != nullptr);

    const bool ioBusy = m_applyBusy || m_restoreBusy || m_exportBusy;

    m_extractBtn->setEnabled(hasCodec && !m_extractBusy && !trRunning && !ioBusy);

    if (trRunning) {
        m_startPauseBtn->setText(t("暂停", "Pause"));
        m_startPauseBtn->setEnabled(true);
    } else if (trPaused) {
        m_startPauseBtn->setText(t("继续翻译", "Resume"));
        m_startPauseBtn->setEnabled(m_extracted && !m_extraction.uniqueTexts.isEmpty() && !ioBusy);
    } else {
        m_startPauseBtn->setText(t("开始翻译", "Start translation"));
        m_startPauseBtn->setEnabled(m_extracted && !m_extraction.uniqueTexts.isEmpty() && !ioBusy);
    }

    m_retryFailedBtn->setEnabled(!trRunning && m_translator && m_translator->failedCount() > 0 && !ioBusy);

    const bool hasAnyDict = (m_preDict && m_preDict->size() > 0)
                            || (m_translator && m_translator->doneCount() > 0);
    m_exportJsonBtn->setEnabled(hasAnyDict && !trRunning && !m_exportBusy);
    m_loadToLiveBtn->setEnabled(hasAnyDict && !trRunning && !m_exportBusy);

    const bool hasBackup = !m_profile.gameDir.isEmpty()
                           && QFileInfo::exists(agt::backup::backupDir(m_profile.gameDir) + QStringLiteral("/manifest.json"));

    QString applyDisableTooltip;
    bool canApply = hasCodec && m_extracted && hasAnyDict && !trRunning && !ioBusy && !m_extractBusy;
    if (m_gameRunning) {
        canApply = false;
        applyDisableTooltip = t("游戏正在运行中，请先关闭游戏再执行静态写回或还原。",
                                "Game is currently running; close the game before applying or restoring files.");
    } else if (m_extracted && !m_extraction.supportsDirectApply) {
        canApply = false;
        applyDisableTooltip = m_extraction.applyDisabledReason.isEmpty()
            ? t("当前游戏打包格式不支持直接写回，请导出词典配合实时翻译使用。",
                "Direct apply is not supported for this archive format; export JSON for live translation.")
            : m_extraction.applyDisabledReason;
    }

    m_applyToGameBtn->setEnabled(canApply);
    m_applyToGameBtn->setToolTip(applyDisableTooltip);

    const bool canRestore = hasBackup && !m_gameRunning && !ioBusy && !m_extractBusy && !trRunning;
    m_restoreBackupBtn->setEnabled(canRestore);
    m_restoreBackupBtn->setToolTip(m_gameRunning
        ? t("游戏正在运行中，请先关闭游戏再还原备份。", "Close the game before restoring backup.")
        : QString());

    if (!applyDisableTooltip.isEmpty()) {
        m_applyHint->setText(applyDisableTooltip);
        m_applyHint->setVisible(true);
    } else {
        m_applyHint->clear();
        m_applyHint->setVisible(false);
    }
}

void OfflineWorkshopDialog::refreshSampleTable()
{
    if (!m_sampleModel) return;
    const QString filter = m_filterEdit ? m_filterEdit->text().trimmed() : QString();
    if (!m_extracted) {
        m_sampleModel->clear();
        return;
    }

    QVector<WorkshopSampleTableModel::Row> rows;
    rows.reserve(qMin(int(m_extraction.uniqueTexts.size()), kSamplePreviewCap));
    for (const QString &src : m_extraction.uniqueTexts) {
        if (rows.size() >= kSamplePreviewCap) break;
        QString tr = m_translator ? m_translator->lookupTranslation(src) : QString();
        if (tr.isEmpty() && m_preDict) {
            m_preDict->lookup(src, tr);
        }
        if (!filter.isEmpty()
            && !src.contains(filter, Qt::CaseInsensitive)
            && !tr.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        rows.push_back({src, tr});
    }
    m_sampleModel->setRows(std::move(rows));
}

void OfflineWorkshopDialog::onExtractClicked()
{
    if (!m_codec || m_extractBusy) return;
    m_extractBusy = true;
    m_taskCancel.store(false);
    m_extractStats->setText(t("正在后台只读扫描提取文本…", "Scanning & extracting texts in background…"));
    Theme::setTone(m_extractStats, "secondary");
    updateActionStates();

    const IOfflineTextCodec *codec = m_codec;
    const engine::EngineProfile prof = m_profile;
    m_extractWatcher->setFuture(QtConcurrent::run([this, codec, prof]() -> bool {
        m_pendingExtraction = ExtractionResult{};
        m_pendingExtractError.clear();
        return codec->extract(prof, m_pendingExtraction, m_taskCancel, &m_pendingExtractError);
    }));
}

void OfflineWorkshopDialog::onStartPauseClicked()
{
    if (!m_translator || !m_extracted) return;
    if (m_translator->isRunning()) {
        m_translator->pause();
        updateActionStates();
        return;
    }
    m_translateWarnings->clear();
    m_translateWarnings->hide();
    m_translator->start(m_profile.gameDir, m_extraction.uniqueTexts, m_cfg, m_preDict, m_progressDirOverride);
    updateActionStates();
}

void OfflineWorkshopDialog::onRetryFailedClicked()
{
    if (!m_translator) return;
    m_translator->retryFailed();
    updateActionStates();
}

void OfflineWorkshopDialog::onExportJsonClicked()
{
    if (!m_translator || m_exportBusy || m_translator->isRunning()) return;
    const QString defaultPath = QDir(m_profile.gameDir).filePath(QStringLiteral("ManualTransFile.json"));
    const QString dest = QFileDialog::getSaveFileName(
        this,
        t("导出 ManualTransFile.json", "Export ManualTransFile.json"),
        defaultPath,
        t("MTool JSON (*.json);;所有文件 (*)", "MTool JSON (*.json);;All files (*)"));
    if (dest.isEmpty()) return;

    m_exportBusy = true;
    m_taskCancel.store(false);
    updateActionStates();
    OfflineBatchTranslator *tr = m_translator;
    m_exportWatcher->setFuture(QtConcurrent::run([tr, dest]() -> ExportTaskResult {
        ExportTaskResult res;
        res.loadToLive = false;
        res.destPath = dest;
        res.ok = tr->exportManualTransJson(dest, &res.error, &res.count);
        return res;
    }));
}

void OfflineWorkshopDialog::onLoadToLiveClicked()
{
    if (!m_translator || m_exportBusy || m_translator->isRunning()) return;
    const QString dir = m_progressDirOverride.isEmpty()
        ? (QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/offline_workshop"))
        : m_progressDirOverride;
    const QString dest = QDir(dir).filePath(
        MToolTranslationStore::gameDirHash(m_profile.gameDir) + QStringLiteral("_ManualTransFile.json"));

    m_exportBusy = true;
    m_taskCancel.store(false);
    updateActionStates();
    OfflineBatchTranslator *tr = m_translator;
    m_exportWatcher->setFuture(QtConcurrent::run([tr, dest]() -> ExportTaskResult {
        ExportTaskResult res;
        res.loadToLive = true;
        res.destPath = dest;
        res.ok = tr->exportManualTransJson(dest, &res.error, &res.count);
        return res;
    }));
}

void OfflineWorkshopDialog::onApplyToGameClicked()
{
    if (!m_codec || !m_extracted || m_gameRunning || m_applyBusy || !m_extraction.supportsDirectApply) return;

    auto merged = m_translator ? m_translator->buildMergedDictionary() : nullptr;
    if (!merged && m_preDict) {
        merged = std::make_shared<MToolDictionary>();
        m_preDict->forEachEntry([&](const std::string &k, const std::string &v) {
            merged->insertOrUpdate(k, v);
        });
    }
    if (!merged || merged->size() == 0) {
        showToast(this, t("尚无可用译文可写回", "No translated entries available to apply"), true);
        return;
    }

    m_applyBusy = true;
    m_taskCancel.store(false);
    updateActionStates();

    const IOfflineTextCodec *codec = m_codec;
    const engine::EngineProfile prof = m_profile;
    m_applyWatcher->setFuture(QtConcurrent::run([this, codec, prof, merged]() -> bool {
        m_pendingApplyReport = ApplyReport{};
        m_pendingApplyError.clear();
        return codec->apply(prof, *merged, m_pendingApplyReport, m_taskCancel, &m_pendingApplyError);
    }));
}

void OfflineWorkshopDialog::onRestoreBackupClicked()
{
    const bool trRunning = m_translator && m_translator->isRunning();
    if (m_gameRunning || m_applyBusy || m_restoreBusy || m_exportBusy || m_extractBusy || trRunning) return;
    m_restoreBusy = true;
    m_taskCancel.store(false);
    updateActionStates();
    const QString gameDir = m_profile.gameDir;
    m_restoreWatcher->setFuture(QtConcurrent::run([gameDir]() -> QPair<bool, QString> {
        QString err;
        const bool ok = agt::backup::restoreBackup(gameDir, &err);
        return qMakePair(ok, err);
    }));
}

} // namespace workshop
