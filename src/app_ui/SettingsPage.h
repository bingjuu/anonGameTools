// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "foundation/ConfigManager.h"
#include "session/StartupSweeper.h"
#include "ui_kit/LocalModelPanel.h"
#include "ui_kit/PathPickerRow.h"
#include "ui_kit/SettingSpec.h"

#include <QJsonValue>
#include <QPointer>
#include <QScrollArea>
#include <QString>

class CollapsibleSection;
class LoadingOverlay;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QEvent;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTextEdit;
class QVBoxLayout;
class SwitchCheckBox;

// Extracted declarative Settings page built from PageScaffold + SettingSpec + LocalModelPanel + PathPickerRow.
// Preserves every legacy objectName and exposes clean accessors for MainWindow & TestUiStartup.
class SettingsPage final : public QScrollArea
{
    Q_OBJECT

public:
    explicit SettingsPage(QWidget *parent = nullptr);

    void applyLanguage(int lang, bool isDarkTheme);
    void applyThemeVisuals(bool isDarkTheme, int lang);
    void alignRightColumn(int lang);

    // Syncs AppConfig <-> UI widgets (calling code manages address memory & server updates).
    void showConfig(const AppConfig &config);
    void readIntoConfig(AppConfig &config) const;

    // Resolves Agent set_settings confirmation card labels & formatted values directly from SettingSpec.
    QString settingLabelForKey(const QString &key, QJsonValue &value, int lang) const;

    void setPortEditable(bool editable);
    void setUpdateStatus(const QString &text, const char *tone = "secondary");
    void setOrphanCacheSummary(const agt::session::OrphanArtifactStats &stats, int lang);
    void setOrphanCleanEnabled(bool enabled);
    void setFontInstallEnabled(bool enabled);
    void updateFontAdminState();
    void updateTranslationSourceUi();
    void applyProxyVisibility();
    void captureAnchor();
    void restoreAnchor();

    [[nodiscard]] const agt::uikit::SettingFormBinder &binder() const { return m_binder; }
    [[nodiscard]] agt::uikit::LocalModelPanel *localLlmPanel() const { return m_localLlmPanel; }
    [[nodiscard]] agt::uikit::LocalModelPanel *localVlmPanel() const { return m_localVlmPanel; }
    [[nodiscard]] agt::uikit::PathPickerRow *glossaryPicker() const { return m_glossaryPicker; }
    [[nodiscard]] agt::uikit::PathPickerRow *dictionaryPicker() const { return m_dictionaryPicker; }

    // Widget accessors for MainWindow & tests
    [[nodiscard]] QCheckBox *translationEnabledSwitch() const { return m_translationEnabled; }
    [[nodiscard]] QComboBox *srcLangCombo() const { return m_srcLangCombo; }
    [[nodiscard]] QComboBox *dstLangCombo() const { return m_dstLangCombo; }
    [[nodiscard]] QLabel *lblTranslationSource() const { return m_lblTranslationSource; }
    [[nodiscard]] QComboBox *translationSourceCombo() const { return m_translationSourceCombo; }
    [[nodiscard]] QWidget *externalApiPane() const { return m_externalApiPane; }
    [[nodiscard]] QWidget *localModelPane() const { return m_localLlmPanel; }
    [[nodiscard]] QLabel *lblApiAddr() const { return m_lblApiAddr; }
    [[nodiscard]] QComboBox *apiAddressCombo() const { return m_apiAddressCombo; }
    [[nodiscard]] QComboBox *apiFormatCombo() const { return m_apiFormatCombo; }
    [[nodiscard]] QLineEdit *apiKeyEdit() const { return m_apiKeyEdit; }
    [[nodiscard]] QComboBox *modelCombo() const { return m_modelCombo; }
    [[nodiscard]] QPushButton *fetchModelBtn() const { return m_fetchModelBtn; }
    [[nodiscard]] QPushButton *testBtn() const { return m_testBtn; }
    [[nodiscard]] LoadingOverlay *fetchLoadingOverlay() const { return m_fetchOverlay; }
    [[nodiscard]] LoadingOverlay *testLoadingOverlay() const { return m_testOverlay; }
    [[nodiscard]] LoadingOverlay *agentFetchOverlay() const { return m_agentFetchOverlay; }
    [[nodiscard]] LoadingOverlay *agentTestOverlay() const { return m_agentTestOverlay; }

    [[nodiscard]] QSpinBox *portEdit() const { return m_portEdit; }
    [[nodiscard]] QDoubleSpinBox *tempSpin() const { return m_tempSpin; }
    [[nodiscard]] QSpinBox *contextSpin() const { return m_contextSpin; }
    [[nodiscard]] QSpinBox *retrySpin() const { return m_retrySpin; }
    [[nodiscard]] QSpinBox *timeoutSpin() const { return m_timeoutSpin; }
    [[nodiscard]] QSpinBox *concSpin() const { return m_concSpin; }
    [[nodiscard]] QSpinBox *batchSpin() const { return m_batchSpin; }
    [[nodiscard]] SwitchCheckBox *streamSwitch() const { return m_streamSwitch; }

    [[nodiscard]] QTextEdit *systemPromptEdit() const { return m_systemPromptEdit; }
    [[nodiscard]] QCheckBox *lockSystemPromptSwitch() const { return m_chkLockSysPrompt; }

    [[nodiscard]] QLabel *lblGlossary() const { return m_lblGlossary; }
    [[nodiscard]] QCheckBox *enableGlossarySwitch() const { return m_chkGlossary; }
    [[nodiscard]] QComboBox *glossaryCombo() const { return m_glossaryPicker ? m_glossaryPicker->combo() : nullptr; }
    [[nodiscard]] QPushButton *selectGlossaryBtn() const { return m_glossaryPicker ? m_glossaryPicker->chooseButton() : nullptr; }
    [[nodiscard]] QPushButton *openAutoBtn() const { return m_glossaryPicker ? m_glossaryPicker->openButton() : nullptr; }
    [[nodiscard]] QPushButton *editGlossaryBtn() const { return m_glossaryPicker ? m_glossaryPicker->editButton() : nullptr; }
    [[nodiscard]] QComboBox *glossaryPromptCombo() const { return m_glossaryPromptCombo; }
    [[nodiscard]] QCheckBox *enableDictionarySwitch() const { return m_chkDictionary; }
    [[nodiscard]] QComboBox *dictionaryCombo() const { return m_dictionaryPicker ? m_dictionaryPicker->combo() : nullptr; }
    [[nodiscard]] QPushButton *selectDictionaryBtn() const { return m_dictionaryPicker ? m_dictionaryPicker->chooseButton() : nullptr; }
    [[nodiscard]] QPushButton *openDictionaryBtn() const { return m_dictionaryPicker ? m_dictionaryPicker->openButton() : nullptr; }
    [[nodiscard]] QPushButton *editDictionaryBtn() const { return m_dictionaryPicker ? m_dictionaryPicker->editButton() : nullptr; }
    [[nodiscard]] QComboBox *glossarySeedCombo() const { return m_glossarySeedCombo; }

    [[nodiscard]] QComboBox *fontNameCombo() const { return m_fontNameCombo; }
    [[nodiscard]] QPushButton *fontInstallBtn() const { return m_fontInstallBtn; }

    [[nodiscard]] QLineEdit *agentAddressEdit() const { return m_agentAddress; }
    [[nodiscard]] QLineEdit *agentKeyEdit() const { return m_agentKey; }
    [[nodiscard]] QComboBox *agentModelCombo() const { return m_agentModel; }
    [[nodiscard]] QComboBox *agentFormatCombo() const { return m_agentFormatCombo; }
    [[nodiscard]] QComboBox *agentWindowCombo() const { return m_agentWindowCombo; }
    [[nodiscard]] QSpinBox *agentWindowCustomSpin() const { return m_agentWindowCustom; }
    [[nodiscard]] QDoubleSpinBox *agentTemperatureSpin() const { return m_agentTemperature; }
    [[nodiscard]] QSpinBox *agentTimeoutSpin() const { return m_agentTimeout; }
    [[nodiscard]] QCheckBox *agentSendTemperatureSwitch() const { return m_agentSendTemperature; }
    [[nodiscard]] SwitchCheckBox *agentVisionSwitch() const { return m_agentVision; }
    [[nodiscard]] QComboBox *agentReasoningCombo() const { return m_agentReasoningCombo; }

    [[nodiscard]] QPushButton *themeBtn() const { return m_themeBtn; }
    [[nodiscard]] QPushButton *langBtn() const { return m_langBtn; }
    [[nodiscard]] QLabel *lblProxy() const { return m_lblProxy; }
    [[nodiscard]] QLabel *lblProxyType() const { return m_lblProxyType; }
    [[nodiscard]] QLabel *lblProxyAddress() const { return m_lblProxyAddress; }
    [[nodiscard]] QComboBox *proxyModeCombo() const { return m_proxyMode; }
    [[nodiscard]] QComboBox *proxyTypeCombo() const { return m_proxyType; }
    [[nodiscard]] QLineEdit *proxyAddressEdit() const { return m_proxyAddress; }
    [[nodiscard]] QLabel *githubLink() const { return m_githubLink; }
    [[nodiscard]] QPushButton *checkUpdateButton() const { return m_checkUpdateButton; }
    [[nodiscard]] QLabel *updateStatusLabel() const { return m_updateStatusLabel; }
    [[nodiscard]] QLabel *orphanCacheSummaryLabel() const { return m_orphanCacheSummaryLabel; }
    [[nodiscard]] QPushButton *cleanOrphanCacheBtn() const { return m_cleanOrphanCacheBtn; }
    [[nodiscard]] QPushButton *loadBtn() const { return m_loadBtn; }
    [[nodiscard]] QPushButton *exportBtn() const { return m_exportBtn; }
    [[nodiscard]] QPushButton *saveBtn() const { return m_saveBtn; }

signals:
    void settingsChanged();
    void translationEnabledToggled();
    void translationSourceChanged();
    void localPortChanged(int port);
    void fetchTranslationModelsRequested();
    void testTranslationRequested();
    void fetchAgentModelsRequested();
    void testAgentRequested();
    void presetDialogRequested(const QString &addressBeforePlus);
    void addressContextMenuRequested(const QPoint &pos);
    void glossaryContextMenuRequested(const QPoint &pos, QWidget *source);
    void glossaryActivated(int index);
    void chooseGlossaryRequested();
    void openTranslationCacheRequested();
    void editGlossaryRequested();
    void editDictionaryRequested();
    void installFontRequested();
    void checkUpdateRequested();
    void cleanOrphanCacheRequested();
    void proxyChanged();
    void themeSwitchRequested();
    void languageSwitchRequested();
    void importRequested();
    void exportLogRequested();
    void saveRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void buildTranslationSection(QVBoxLayout *contentLayout);
    void buildAgentSection(QVBoxLayout *contentLayout);
    void buildGeneralSection(QVBoxLayout *contentLayout);
    void wireLiveChangeSignals();

    static constexpr const char *kThemeButton[2][2] = {{"换成深色", "Use dark"}, {"换成浅色", "Use light"}};
    static constexpr const char *kLanguageButton[2][2] = {{"使用中文", "Use Chinese"}, {"使用英文", "Use English"}};

    agt::uikit::SettingFormBinder m_binder;
    int m_lang = -1;
    bool m_isDark = true;
    agt::session::OrphanArtifactStats m_lastOrphanStats;

    QWidget *m_pageContent = nullptr;
    QPointer<QWidget> m_anchorWidget;
    int m_anchorViewportY = 0;
    quint64 m_anchorUserSerial = 0;
    quint64 m_userScrollSerial = 0;

    // Translation section
    CollapsibleSection *m_translationSettings = nullptr;
    QLabel *m_grpApi = nullptr;
    QLabel *m_grpParams = nullptr;
    QLabel *m_grpPrompt = nullptr;
    QLabel *m_grpGlossary = nullptr;
    QLabel *m_grpFont = nullptr;
    QLabel *m_grpVlm = nullptr;
    QCheckBox *m_translationEnabled = nullptr;
    QLabel *m_lblLang = nullptr;
    QLabel *m_lblDstLang = nullptr;
    QComboBox *m_srcLangCombo = nullptr;
    QComboBox *m_dstLangCombo = nullptr;
    QLabel *m_lblTranslationSource = nullptr;
    QComboBox *m_translationSourceCombo = nullptr;
    QWidget *m_externalApiPane = nullptr;
    agt::uikit::LocalModelPanel *m_localLlmPanel = nullptr;
    agt::uikit::LocalModelPanel *m_localVlmPanel = nullptr;
    QLabel *m_lblApiAddr = nullptr;
    QComboBox *m_apiAddressCombo = nullptr;
    QLabel *m_lblApiFormat = nullptr;
    QComboBox *m_apiFormatCombo = nullptr;
    QLabel *m_lblApiKey = nullptr;
    QLineEdit *m_apiKeyEdit = nullptr;
    QLabel *m_lblModel = nullptr;
    QComboBox *m_modelCombo = nullptr;
    QPushButton *m_fetchModelBtn = nullptr;
    QPushButton *m_testBtn = nullptr;
    LoadingOverlay *m_fetchOverlay = nullptr;
    LoadingOverlay *m_testOverlay = nullptr;

    QSpinBox *m_portEdit = nullptr;
    QDoubleSpinBox *m_tempSpin = nullptr;
    QSpinBox *m_contextSpin = nullptr;
    QSpinBox *m_retrySpin = nullptr;
    QSpinBox *m_timeoutSpin = nullptr;
    QSpinBox *m_concSpin = nullptr;
    QSpinBox *m_batchSpin = nullptr;
    SwitchCheckBox *m_streamSwitch = nullptr;

    QLabel *m_lblSysPrompt = nullptr;
    QTextEdit *m_systemPromptEdit = nullptr;
    QCheckBox *m_chkLockSysPrompt = nullptr;

    QLabel *m_lblGlossary = nullptr;
    QCheckBox *m_chkGlossary = nullptr;
    agt::uikit::PathPickerRow *m_glossaryPicker = nullptr;
    QComboBox *m_glossaryPromptCombo = nullptr;
    QLabel *m_lblDictionary = nullptr;
    QCheckBox *m_chkDictionary = nullptr;
    agt::uikit::PathPickerRow *m_dictionaryPicker = nullptr;
    QComboBox *m_glossarySeedCombo = nullptr;

    QComboBox *m_fontNameCombo = nullptr;
    QPushButton *m_fontInstallBtn = nullptr;
    QCheckBox *m_chkAdminFont = nullptr;

    // Agent section
    CollapsibleSection *m_agentSettings = nullptr;
    QLabel *m_grpAgentApi = nullptr;
    QLabel *m_grpAgentParams = nullptr;
    QLineEdit *m_agentAddress = nullptr;
    QLineEdit *m_agentKey = nullptr;
    QComboBox *m_agentModel = nullptr;
    QComboBox *m_agentFormatCombo = nullptr;
    QComboBox *m_agentWindowCombo = nullptr;
    QSpinBox *m_agentWindowCustom = nullptr;
    QDoubleSpinBox *m_agentTemperature = nullptr;
    QSpinBox *m_agentTimeout = nullptr;
    QCheckBox *m_agentSendTemperature = nullptr;
    SwitchCheckBox *m_agentVision = nullptr;
    QComboBox *m_agentReasoningCombo = nullptr;
    QPushButton *m_agentFetchBtn = nullptr;
    QPushButton *m_agentTestBtn = nullptr;
    LoadingOverlay *m_agentFetchOverlay = nullptr;
    LoadingOverlay *m_agentTestOverlay = nullptr;

    // General section
    CollapsibleSection *m_generalSettings = nullptr;
    QLabel *m_appearanceTitle = nullptr;
    QLabel *m_lblTheme = nullptr;
    QPushButton *m_themeBtn = nullptr;
    QLabel *m_lblLanguage = nullptr;
    QPushButton *m_langBtn = nullptr;
    QLabel *m_networkTitle = nullptr;
    QLabel *m_lblProxy = nullptr;
    QLabel *m_lblProxyType = nullptr;
    QLabel *m_lblProxyAddress = nullptr;
    QComboBox *m_proxyMode = nullptr;
    QComboBox *m_proxyType = nullptr;
    QLineEdit *m_proxyAddress = nullptr;
    QWidget *m_updateGroup = nullptr;
    QLabel *m_aboutTitle = nullptr;
    QLabel *m_versionLabel = nullptr;
    QLabel *m_githubLink = nullptr;
    QPushButton *m_checkUpdateButton = nullptr;
    QLabel *m_updateStatusLabel = nullptr;
    QLabel *m_lblOrphanCache = nullptr;
    QLabel *m_orphanCacheSummaryLabel = nullptr;
    QPushButton *m_cleanOrphanCacheBtn = nullptr;
    QPushButton *m_loadBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QPushButton *m_saveBtn = nullptr;
};
