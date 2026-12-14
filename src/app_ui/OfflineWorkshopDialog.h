#pragma once

#include "foundation/ConfigManager.h"
#include "detect/EngineDetector.h"
#include "offline_workshop/IOfflineTextCodec.h"
#include "mtool/MToolTranslationStore.h"
#include "offline_workshop/OfflineBatchTranslator.h"

#include <QDialog>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <atomic>
#include <functional>
#include <memory>

class LocalModelServer;
class QEvent;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTableView;
class SegmentedTabWidget;

namespace imgtr {
class ImageTranslateTab;
}

namespace workshop {

class WorkshopSampleTableModel;

class OfflineWorkshopDialog : public QDialog {
    Q_OBJECT

public:
    explicit OfflineWorkshopDialog(const engine::EngineProfile &profile,
                                   const AppConfig &cfg,
                                   std::shared_ptr<const MToolDictionary> preDict,
                                   bool gameRunning,
                                   int language = 1,
                                   QWidget *parent = nullptr,
                                   LocalModelServer *externalVlmServer = nullptr);
    ~OfflineWorkshopDialog() override;

    void setGameRunning(bool running);
    void setImportToLiveCallback(std::function<bool(const QString &jsonPath, QString *errOut)> cb);
    void setLocalModelApiKeyProvider(std::function<QString()> provider);
    void setProgressDirOverride(const QString &dir);

    // Programmatic triggers & accessors (also used by UI tests)
    void triggerExtract();
    const ExtractionResult &extractionResult() const { return m_extraction; }
    imgtr::ImageTranslateTab *imageTranslateTab() const { return m_imageTab; }

signals:
    void liveDictionaryImported(const QString &gameDir, const QString &jsonPath);
    void gameFilesModified(const QString &gameDir);

protected:
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    QString t(const char *zh, const char *en) const;
    void buildUi(LocalModelServer *externalVlmServer);
    void applyLanguageText();
    void refreshExtractStatsText();
    void refreshProgressStatsText();
    void updateActionStates();
    void refreshSampleTable();
    void onExtractClicked();
    void onStartPauseClicked();
    void onRetryFailedClicked();
    void onExportJsonClicked();
    void onLoadToLiveClicked();
    void onApplyToGameClicked();
    void onRestoreBackupClicked();
    void cancelAndWaitTasks();

    engine::EngineProfile m_profile;
    AppConfig m_cfg;
    std::shared_ptr<const MToolDictionary> m_preDict;
    const IOfflineTextCodec *m_codec = nullptr;
    bool m_gameRunning = false;
    int m_lang = 1;
    QString m_progressDirOverride;
    std::function<bool(const QString &, QString *)> m_importToLiveCb;

    ExtractionResult m_extraction;
    bool m_extracted = false;
    bool m_extractBusy = false;
    bool m_applyBusy = false;
    bool m_restoreBusy = false;
    bool m_exportBusy = false;
    int m_preMatchedPreview = 0;
    bool m_hasBatchProgress = false;
    int m_lastDone = 0;
    int m_lastTotal = 0;
    int m_lastPreMatched = 0;
    int m_lastFailed = 0;
    double m_lastItemsPerSec = 0.0;
    QElapsedTimer m_lastSampleRefresh;

    struct ExportTaskResult {
        bool ok = false;
        bool loadToLive = false;
        int count = 0;
        QString destPath;
        QString error;
    };

    std::atomic<bool> m_taskCancel{false};
    QFutureWatcher<bool> *m_extractWatcher = nullptr;
    QFutureWatcher<bool> *m_applyWatcher = nullptr;
    QFutureWatcher<QPair<bool, QString>> *m_restoreWatcher = nullptr;
    QFutureWatcher<ExportTaskResult> *m_exportWatcher = nullptr;
    ExtractionResult m_pendingExtraction;
    QString m_pendingExtractError;
    ApplyReport m_pendingApplyReport;
    QString m_pendingApplyError;

    OfflineBatchTranslator *m_translator = nullptr;
    SegmentedTabWidget *m_tabs = nullptr;
    imgtr::ImageTranslateTab *m_imageTab = nullptr;

    // Zone 1: Source & Extract
    QLabel *m_zone1Title = nullptr;
    QLabel *m_codecBadge = nullptr;
    QPushButton *m_extractBtn = nullptr;
    QLabel *m_extractStats = nullptr;
    QLabel *m_extractWarnings = nullptr;

    // Zone 2: Batch Translation
    QLabel *m_zone2Title = nullptr;
    QLabel *m_endpointLabel = nullptr;
    QPushButton *m_startPauseBtn = nullptr;
    QPushButton *m_retryFailedBtn = nullptr;
    QProgressBar *m_progressBar = nullptr;
    QLabel *m_progressStats = nullptr;
    QLabel *m_translateWarnings = nullptr;

    // Zone 3: Export & Apply
    QLabel *m_zone3Title = nullptr;
    QPushButton *m_exportJsonBtn = nullptr;
    QPushButton *m_loadToLiveBtn = nullptr;
    QPushButton *m_applyToGameBtn = nullptr;
    QPushButton *m_restoreBackupBtn = nullptr;
    QLabel *m_applyHint = nullptr;

    // Zone 4: Sample Preview (capped at 200 rows)
    QLabel *m_zone4Title = nullptr;
    QLineEdit *m_filterEdit = nullptr;
    QTableView *m_sampleTable = nullptr;
    WorkshopSampleTableModel *m_sampleModel = nullptr;
};

} // namespace workshop
