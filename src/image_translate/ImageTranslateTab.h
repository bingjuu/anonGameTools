#pragma once

#include "ConfigManager.h"
#include "EngineDetector.h"
#include "LocalModelServer.h"
#include "MToolTranslationStore.h"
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
class QTableWidget;

namespace imgtr {

class ImageTranslateTab : public QWidget
{
    Q_OBJECT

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
    void updateActionStates();
    void refreshBackendStatus();
    void startBackendProbe();
    void loadXuatState();
    void rebuildFileTable();
    void updateTableRow(const QString &relPath);
    void updatePreviewPixmaps();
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
    bool m_singleBusy = false;
    bool m_batchFinishNotified = false;
    QString m_selectedRelPath;
    QString m_selectedVlmFileName;
    BackendProbeInfo m_probeInfo;
    bool m_probeDone = false;

    QHash<QString, int> m_rowByRelPath;
    QHash<QString, ScannedImageItem> m_itemByRelPath;

    QImage m_lastBeforeImage;
    QImage m_lastAfterImage;

    std::atomic<bool> m_destroying{false};
    std::atomic<bool> m_singleCancel{false};

    ImageBatchTranslator *m_translator = nullptr;
    LocalModelServer *m_vlmServer = nullptr;
    bool m_ownsVlmServer = true;
    QFutureWatcher<BackendProbeInfo> *m_probeWatcher = nullptr;
    QFutureWatcher<ImageSingleResult> *m_singleWatcher = nullptr;
    QFutureWatcher<QPair<QImage, QImage>> *m_previewLoadWatcher = nullptr;
    QFutureWatcher<bool> *m_applyWatcher = nullptr;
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
    QTableWidget *m_fileTable = nullptr;
    QLabel *m_beforeTitle = nullptr;
    QLabel *m_afterTitle = nullptr;
    QLabel *m_previewBefore = nullptr;
    QLabel *m_previewAfter = nullptr;
};

} // namespace imgtr
