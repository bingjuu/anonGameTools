#pragma once

#include "foundation/ConfigManager.h"
#include "detect/EngineDetector.h"
#include "local_model/LocalModelServer.h"
#include "mtool/MToolTranslationStore.h"
#include "image_translate/GameImageScanner.h"
#include "image_translate/ImageBatchTranslator.h"
#include "image_translate/ImageTranslateTypes.h"

#include <QFutureWatcher>
#include <QHash>
#include <QImage>
#include <QPair>
#include <QWidget>
#include <atomic>
#include <functional>
#include <memory>

class QCheckBox;
class QComboBox;
class QEvent;
class QLabel;
class QMenu;
class QProgressBar;
class QPushButton;
class QResizeEvent;
class QTableView;
class TestComplexityScalingWave5;

namespace imgtr {

class ImageFilesTableModel;

class ImageTranslateTab : public QWidget
{
    Q_OBJECT
    friend class ::TestComplexityScalingWave5;

public:
    struct BackendProbeInfo {
        QStringList winRtLanguages;
        bool onnxAvailable = false;
        QList<LocalModelServer::ModelEntry> vlmModels;
    };

    explicit ImageTranslateTab(const engine::EngineProfile &profile,
                               const AppConfig &cfg,
                               std::shared_ptr<const MToolDictionary> preDict,
                               bool gameRunning,
                               int language = 1,
                               QWidget *parent = nullptr,
                               LocalModelServer *externalVlmServer = nullptr);
    ~ImageTranslateTab() override;

    void setGameRunning(bool running);
    void setProgressDirOverride(const QString &dir);
    void setCustomDirOverride(const QString &dir);
    void setConfig(const AppConfig &cfg);
    void setLanguage(int language);
    void setLocalModelApiKeyProvider(std::function<QString()> provider);
    void refreshExternalState();
    void triggerScan();
    void stopAndWait();

    const ImageScanResult &scanResult() const { return m_scanResult; }
    ImageBatchTranslator *translator() const { return m_translator; }

signals:
    void gameFilesModified(const QString &gameDir);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    QString t(const char *zh, const char *en) const;
    bool isUnityEngine() const;
    QString effectiveRootDir() const;
    QString statusTextFor(ImageJobStatus status, bool likelyLogo) const;
    ImageOcrOptions buildOcrOptions(bool forceIgnoreLogo) const;

    void buildUi();
    void applyLanguageText();
    void refreshScanSummaryText();
    void refreshProgressStatsText();
    void updateActionStates();
    void refreshBackendStatus();
    void startBackendProbe();
    void loadXuatState();
    void rebuildFileTable();
    void syncTableFromTranslator();
    void updateTableRow(const QString &relPath);
    enum class AfterPreviewKind : uint8_t {
        Placeholder = 0,
        Untranslated,
        Running,
        Skipped,
        PreviewFailed,
        Failed,
    };

    void updatePreviewPixmaps();
    void refreshEmptyPreviewTexts();
    void clearPreview(const QString &afterMessage = {});
    void startSingleTranslation(bool forceIgnoreLogo);
    void startAsyncLoadPreviewForRow(const QString &relPath);
    void startLocalVlmPreset(const QString &fileName);

    void onScanClicked();
    void onBrowseCustomDirClicked();
    void onVlmActionClicked();
    void onXuatSwitchToggled();
    void onStartPauseClicked();
    void onCancelBatchClicked();
    void onRetryFailedClicked();
    void onApplyToGameClicked();
    void onRestoreBackupClicked();
    void onTableSelectionChanged();

    engine::EngineProfile m_profile;
    AppConfig m_cfg;
    std::shared_ptr<const MToolDictionary> m_preDict;
    bool m_gameRunning = false;
    int m_lang = 1;
    QString m_progressDirOverride;
    QString m_customDirOverride;

    ImageScanResult m_scanResult;
    bool m_scanned = false;
    bool m_applyBusy = false;
    bool m_restoreBusy = false;
    bool m_singleBusy = false;
    bool m_batchFinishNotified = false;
    QString m_selectedRelPath;
    QString m_selectedVlmFileName;
    BackendProbeInfo m_probeInfo;
    bool m_probeDone = false;
    bool m_hasBatchProgress = false;
    int m_lastDone = 0;
    int m_lastTotal = 0;
    int m_lastSkippedLogo = 0;
    int m_lastFailed = 0;
    int m_encryptedCount = 0;
    int m_logoHintCount = 0;
    std::atomic<int> m_translatedCount{0};

    QHash<QString, ScannedImageItem> m_itemByRelPath;

    QImage m_lastBeforeImage;
    QImage m_lastAfterImage;
    AfterPreviewKind m_afterPreviewKind = AfterPreviewKind::Placeholder;
    QString m_afterPreviewDetail;

    std::atomic<bool> m_destroying{false};
    std::atomic<bool> m_singleCancel{false};

    ImageBatchTranslator *m_translator = nullptr;
    LocalModelServer *m_vlmServer = nullptr;
    bool m_ownsVlmServer = true;
    QFutureWatcher<BackendProbeInfo> *m_probeWatcher = nullptr;
    QFutureWatcher<ImageSingleResult> *m_singleWatcher = nullptr;
    QFutureWatcher<QPair<QImage, QImage>> *m_previewLoadWatcher = nullptr;
    QFutureWatcher<bool> *m_applyWatcher = nullptr;
    QFutureWatcher<QPair<bool, QString>> *m_restoreWatcher = nullptr;
    QString m_pendingRestoreRoot;
    QString m_pendingApplyError;
    int m_pendingAppliedCount = 0;

    // Zone 1: Asset scan & OCR settings
    QLabel *m_zone1Title = nullptr;
    QLabel *m_assetSummary = nullptr;
    QPushButton *m_browseDirBtn = nullptr;
    QPushButton *m_scanBtn = nullptr;
    QLabel *m_backendLabel = nullptr;
    QComboBox *m_ocrBackendCombo = nullptr;
    QPushButton *m_vlmActionBtn = nullptr;
    QMenu *m_vlmMenu = nullptr;
    QLabel *m_backendStatus = nullptr;
    QCheckBox *m_logoFilterSwitch = nullptr;
    QWidget *m_unityWrap = nullptr;
    QCheckBox *m_xuatEnableSwitch = nullptr;
    QCheckBox *m_xuatDumpSwitch = nullptr;
    QLabel *m_xuatHint = nullptr;

    // Zone 2: Batch translate, apply & restore
    QLabel *m_zone2Title = nullptr;
    QPushButton *m_startPauseBtn = nullptr;
    QPushButton *m_cancelBtn = nullptr;
    QPushButton *m_retryBtn = nullptr;
    QProgressBar *m_progressBar = nullptr;
    QLabel *m_progressStats = nullptr;
    QLabel *m_batchWarnings = nullptr;
    QPushButton *m_applyBtn = nullptr;
    QPushButton *m_restoreBtn = nullptr;
    QLabel *m_applyHint = nullptr;

    // Zone 3: File list & before/after preview
    QLabel *m_zone3Title = nullptr;
    QLabel *m_selectedFileLabel = nullptr;
    QPushButton *m_previewBtn = nullptr;
    QPushButton *m_forceTranslateBtn = nullptr;
    QTableView *m_fileTable = nullptr;
    ImageFilesTableModel *m_fileModel = nullptr;
    QLabel *m_beforeTitle = nullptr;
    QLabel *m_afterTitle = nullptr;
    QLabel *m_previewBefore = nullptr;
    QLabel *m_previewAfter = nullptr;
};

} // namespace imgtr
