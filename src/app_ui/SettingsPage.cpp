// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "app_ui/SettingsPage.h"

#include "AppVersion.h"
#include "app_ui/ClassicPresetDialog.h"
#include "detail/MainWindowInternal.h"
#include "detail/SettingsSchemaInternal.h"
#include "llm/LlmApi.h"
#include "local_model/LocalModelServer.h"
#include "ui_kit/CardGroup.h"
#include "ui_kit/CollapsibleSection.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/LoadingOverlay.h"
#include "ui_kit/PageScaffold.h"
#include "ui_kit/SwitchCheckBox.h"
#include "ui_kit/Theme.h"
#include "ui_kit/ThemeTokens.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTextEdit>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

using agt::appui::settings_schema::specByKey;
using agt::uikit::I18nManager;
using agt::uikit::LocalModelPanel;
using agt::uikit::LocalModelPanelMode;
using agt::uikit::PathPickerRow;
using agt::uikit::SettingOption;
using agt::uikit::ThemeMetrics;
using agt::uikit::configureNumberField;
using agt::uikit::makePairRow;
using cards::makeRow;

QVBoxLayout *sectionGroupsLayout(CollapsibleSection *section)
{
    section->content()->setProperty("card", false);
    auto *layout = new QVBoxLayout(section->content());
    layout->setContentsMargins(0, ThemeMetrics::kGroupTitleGap, 0, 0);
    layout->setSpacing(ThemeMetrics::kPageMargin);
    return layout;
}

void relabelOptions(QComboBox *combo, const QVector<SettingOption> &opts, int lang)
{
    const int n = qMin(combo->count(), int(opts.size()));
    for (int i = 0; i < n; ++i) {
        combo->setItemText(i, I18nManager::text(lang, opts[i].zh, opts[i].en));
    }
}

} // namespace

SettingsPage::SettingsPage(QWidget *parent)
    : QScrollArea(parent)
{
    setObjectName(QStringLiteral("pageScroll"));
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);

    m_pageContent = new QWidget(this);
    m_pageContent->setObjectName(QStringLiteral("pageContent"));
    agt::uikit::applyStyledBackground(m_pageContent);

    auto *contentLayout = new QVBoxLayout(m_pageContent);
    contentLayout->setContentsMargins(ThemeMetrics::kPageMargin,
                                      ThemeMetrics::kPageMargin,
                                      ThemeMetrics::kScrollRightMargin,
                                      ThemeMetrics::kPageMargin);
    contentLayout->setSpacing(ThemeMetrics::kRowSpacing);

    buildTranslationSection(contentLayout);
    agt::uikit::addSectionDivider(contentLayout, m_pageContent);
    buildAgentSection(contentLayout);
    agt::uikit::addSectionDivider(contentLayout, m_pageContent);
    buildGeneralSection(contentLayout);

    setWidget(m_pageContent);
    viewport()->installEventFilter(this);

    wireLiveChangeSignals();
}

void SettingsPage::buildTranslationSection(QVBoxLayout *contentLayout)
{
    m_translationSettings = new CollapsibleSection(QStringLiteral("translationSettings"), QString(), m_pageContent);
    QVBoxLayout *groups = sectionGroupsLayout(m_translationSettings);
    QWidget *secContent = m_translationSettings->content();
    auto addGroup = [groups, secContent](QLabel *&title, const QList<QWidget *> &rows) {
        cards::addGroup(groups, title, rows, secContent);
    };

    auto makePlainBtn = [this](QPushButton *&btn) {
        btn = new QPushButton(this);
        btn->setProperty("variant", QStringLiteral("plain"));
        return btn;
    };

    // ---- Model Endpoint card ----
    m_translationEnabled = static_cast<QCheckBox *>(m_binder.createFromSpec(specByKey("Settings/translation_enabled"), this));
    connect(m_translationEnabled, &QCheckBox::toggled, this, &SettingsPage::translationEnabledToggled);

    m_srcLangCombo = static_cast<QComboBox *>(m_binder.createFromSpec(specByKey("Hijack/from_lang"), this, &m_lblLang));
    m_dstLangCombo = static_cast<QComboBox *>(m_binder.createFromSpec(specByKey("Hijack/to_lang"), this, &m_lblDstLang));
    auto *langRow = new QWidget(this);
    auto *langLayout = new QHBoxLayout(langRow);
    langLayout->setContentsMargins(0, 0, 0, 0);
    langLayout->setSpacing(8);
    langLayout->addWidget(m_srcLangCombo);
    langLayout->addWidget(m_lblDstLang);
    langLayout->addWidget(m_dstLangCombo);

    m_translationSourceCombo = static_cast<QComboBox *>(
        m_binder.createFromSpec(specByKey("Settings/translation_source"), this, &m_lblTranslationSource));
    connect(m_translationSourceCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        updateTranslationSourceUi();
        emit translationSourceChanged();
    });

    m_apiAddressCombo = static_cast<QComboBox *>(
        m_binder.createFromSpec(specByKey("Settings/api_address"), this, &m_lblApiAddr));
    m_apiAddressCombo->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_apiAddressCombo, &QComboBox::customContextMenuRequested, this, &SettingsPage::addressContextMenuRequested);
    for (const auto &preset : kApiPresets) {
        m_apiAddressCombo->addItem(QString::fromUtf8(preset.url));
    }
    m_apiAddressCombo->addItem(QStringLiteral("+"));

    m_apiFormatCombo = static_cast<QComboBox *>(
        m_binder.createFromSpec(specByKey("Settings/api_format"), this, &m_lblApiFormat));
    auto addressBeforePlus = std::make_shared<QString>();
    connect(m_apiAddressCombo, &QComboBox::currentTextChanged, this, [addressBeforePlus](const QString &text) {
        if (text != QLatin1String("+")) *addressBeforePlus = text;
    });
    connect(m_apiAddressCombo, &QComboBox::activated, this, [this, addressBeforePlus](int index) {
        const QString picked = m_apiAddressCombo->itemText(index);
        for (const auto &preset : kApiPresets) {
            if (picked == QLatin1String(preset.url)) {
                m_apiFormatCombo->setCurrentIndex(m_apiFormatCombo->findData(QLatin1String(preset.format)));
            }
        }
        if (picked != QLatin1String("+")) return;
        const QString before = *addressBeforePlus;
        {
            const QSignalBlocker quiet(m_apiAddressCombo);
            m_apiAddressCombo->setCurrentIndex(0);
        }
        emit presetDialogRequested(before);
    });

    m_apiKeyEdit = static_cast<QLineEdit *>(
        m_binder.createFromSpec(specByKey("Settings/api_key"), this, &m_lblApiKey));
    m_modelCombo = static_cast<QComboBox *>(
        m_binder.createFromSpec(specByKey("Settings/model_name"), this, &m_lblModel));

    auto *modelRow = new QWidget(this);
    modelRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *modelLayout = new QHBoxLayout(modelRow);
    modelLayout->setContentsMargins(QMargins());
    modelLayout->setSpacing(5);
    connect(makePlainBtn(m_fetchModelBtn), &QPushButton::clicked, this, &SettingsPage::fetchTranslationModelsRequested);
    connect(makePlainBtn(m_testBtn), &QPushButton::clicked, this, &SettingsPage::testTranslationRequested);
    m_testBtn->setObjectName(QStringLiteral("testConfig"));
    m_testBtn->setProperty("flushRight", true);
    m_fetchOverlay = new LoadingOverlay(m_fetchModelBtn);
    m_testOverlay = new LoadingOverlay(m_testBtn);
    modelLayout->addWidget(m_modelCombo, 1);
    modelLayout->addWidget(m_fetchModelBtn, 0);
    modelLayout->addWidget(m_testBtn, 0);

    auto *sourcePanel = new QWidget(this);
    auto *sourcePanelLayout = new QVBoxLayout(sourcePanel);
    sourcePanelLayout->setContentsMargins(0, 0, 0, 0);
    sourcePanelLayout->setSpacing(0);

    m_externalApiPane = new QWidget(sourcePanel);
    auto *externalLayout = new QVBoxLayout(m_externalApiPane);
    cards::addRows(externalLayout, {makeRow(m_lblApiAddr, m_apiAddressCombo),
                                    makeRow(m_lblApiFormat, m_apiFormatCombo),
                                    makeRow(m_lblApiKey, m_apiKeyEdit),
                                    makeRow(m_lblModel, modelRow)});
    externalLayout->setContentsMargins(0, 0, 0, 0);

    m_localLlmPanel = new LocalModelPanel(LocalModelPanelMode::Llm, sourcePanel);
    m_localLlmPanel->setVisible(false);
    connect(m_localLlmPanel, &LocalModelPanel::portChanged, this, &SettingsPage::localPortChanged);
    connect(m_localLlmPanel, &LocalModelPanel::configChanged, this, &SettingsPage::settingsChanged);
    m_binder.bindExisting(specByKey("LocalModel/model_path"), m_localLlmPanel->modelTitleLabel(), m_localLlmPanel->modelCombo());
    m_binder.bindExisting(specByKey("LocalModel/port"), m_localLlmPanel->portTitleLabel(), m_localLlmPanel->portSpin());
    m_binder.bindExisting(specByKey("LocalModel/gpu_enabled"), nullptr, m_localLlmPanel->gpuSwitch());
    m_binder.bindExisting(specByKey("LocalModel/auto_start_on_launch"), nullptr, m_localLlmPanel->autoStartSwitch());

    sourcePanelLayout->addWidget(m_externalApiPane);
    sourcePanelLayout->addWidget(m_localLlmPanel);

    addGroup(m_grpApi, {makeRow(nullptr, m_translationEnabled),
                        makeRow(m_lblLang, langRow),
                        makeRow(m_lblTranslationSource, m_translationSourceCombo),
                        sourcePanel});

    // ---- Request Parameters card ----
    QLabel *lblPort = nullptr, *lblTemp = nullptr, *lblCtx = nullptr, *lblRetry = nullptr;
    QLabel *lblConc = nullptr, *lblBatch = nullptr, *lblTimeout = nullptr;
    m_portEdit = static_cast<QSpinBox *>(m_binder.createFromSpec(specByKey("Settings/port"), this, &lblPort));
    m_tempSpin = static_cast<QDoubleSpinBox *>(m_binder.createFromSpec(specByKey("Settings/temperature"), this, &lblTemp));
    m_contextSpin = static_cast<QSpinBox *>(m_binder.createFromSpec(specByKey("Settings/context_num"), this, &lblCtx));
    m_retrySpin = static_cast<QSpinBox *>(m_binder.createFromSpec(specByKey("Settings/max_retries"), this, &lblRetry));
    m_concSpin = static_cast<QSpinBox *>(m_binder.createFromSpec(specByKey("Settings/max_concurrency"), this, &lblConc));
    m_batchSpin = static_cast<QSpinBox *>(m_binder.createFromSpec(specByKey("Settings/max_batch_lines"), this, &lblBatch));
    m_timeoutSpin = static_cast<QSpinBox *>(m_binder.createFromSpec(specByKey("Settings/timeout_ms"), this, &lblTimeout));
    m_streamSwitch = static_cast<SwitchCheckBox *>(m_binder.createFromSpec(specByKey("Settings/stream"), this));
    m_portEdit->setValue(6800);
    m_retrySpin->setValue(3);
    m_timeoutSpin->setValue(30);
    m_contextSpin->setValue(0);
    m_concSpin->setValue(8);
    m_batchSpin->setValue(10);

    addGroup(m_grpParams, {makePairRow(lblPort, m_portEdit, lblTemp, m_tempSpin),
                           makePairRow(lblCtx, m_contextSpin, lblRetry, m_retrySpin),
                           makePairRow(lblConc, m_concSpin, lblBatch, m_batchSpin),
                           makePairRow(lblTimeout, m_timeoutSpin, nullptr, m_streamSwitch)});

    // ---- Prompt card ----
    m_systemPromptEdit = static_cast<QTextEdit *>(
        m_binder.createFromSpec(specByKey("Settings/system_prompt"), this, &m_lblSysPrompt));
    m_systemPromptEdit->setFixedHeight(166);
    m_chkLockSysPrompt = static_cast<QCheckBox *>(
        m_binder.createFromSpec(specByKey("Settings/lock_system_prompt"), this));
    auto *promptRow = new QWidget(this);
    auto *promptLayout = new QVBoxLayout(promptRow);
    promptLayout->setContentsMargins(0, 10, 0, 12);
    promptLayout->setSpacing(8);
    promptLayout->addWidget(m_lblSysPrompt);
    promptLayout->addWidget(m_systemPromptEdit);
    addGroup(m_grpPrompt, {promptRow, makeRow(nullptr, m_chkLockSysPrompt)});

    // ---- Glossary & Dictionary card ----
    m_lblGlossary = new QLabel(this);
    m_chkGlossary = static_cast<QCheckBox *>(m_binder.createFromSpec(specByKey("Settings/enable_glossary"), this));
    m_glossaryPicker = new PathPickerRow(this);
    m_glossaryPicker->combo()->setContextMenuPolicy(Qt::CustomContextMenu);
    m_glossaryPicker->chooseButton()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_glossaryPicker->combo(), &QComboBox::customContextMenuRequested, this, [this](const QPoint &p) {
        emit glossaryContextMenuRequested(p, m_glossaryPicker->combo());
    });
    connect(m_glossaryPicker->chooseButton(), &QPushButton::customContextMenuRequested, this, [this](const QPoint &p) {
        emit glossaryContextMenuRequested(p, m_glossaryPicker->chooseButton());
    });
    connect(m_glossaryPicker->combo(), &QComboBox::activated, this, &SettingsPage::glossaryActivated);
    connect(m_glossaryPicker, &PathPickerRow::chooseClicked, this, &SettingsPage::chooseGlossaryRequested);
    connect(m_glossaryPicker, &PathPickerRow::openClicked, this, &SettingsPage::openTranslationCacheRequested);
    connect(m_glossaryPicker, &PathPickerRow::editClicked, this, &SettingsPage::editGlossaryRequested);
    m_binder.bindExisting(specByKey("Settings/glossary_path"), m_lblGlossary, m_glossaryPicker->combo());

    auto *glossaryRow = new QWidget(this);
    auto *glossaryRowLayout = new QVBoxLayout(glossaryRow);
    glossaryRowLayout->setContentsMargins(0, 8, 0, 8);
    glossaryRowLayout->setSpacing(6);
    auto *glossaryHead = new QHBoxLayout;
    glossaryHead->setSpacing(8);
    glossaryHead->addWidget(m_lblGlossary);
    glossaryHead->addStretch(1);
    glossaryHead->addWidget(m_chkGlossary);
    glossaryRowLayout->addLayout(glossaryHead);
    glossaryRowLayout->addWidget(m_glossaryPicker);

    QLabel *lblGlossaryPrompt = nullptr, *lblGlossarySeed = nullptr;
    m_glossaryPromptCombo = static_cast<QComboBox *>(
        m_binder.createFromSpec(specByKey("Settings/glossary_prompt_seed"), this, &lblGlossaryPrompt));
    m_lblDictionary = new QLabel(this);
    m_chkDictionary = static_cast<QCheckBox *>(m_binder.createFromSpec(specByKey("Settings/enable_dictionary"), this));
    m_dictionaryPicker = new PathPickerRow(this);
    connect(m_dictionaryPicker, &PathPickerRow::chooseClicked, this, [this]() {
        const QString file = QFileDialog::getOpenFileName(
            this,
            I18nManager::text(m_lang, "选择词典", "Choose a dictionary"),
            QString(),
            I18nManager::text(m_lang, "词典 (*.txt);;所有文件 (*)", "Dictionary (*.txt);;All files (*)"));
        if (!file.isEmpty()) m_dictionaryPicker->setPath(file);
    });
    connect(m_dictionaryPicker, &PathPickerRow::openClicked, this, [this]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_dictionaryPicker->path()));
    });
    connect(m_dictionaryPicker, &PathPickerRow::editClicked, this, &SettingsPage::editDictionaryRequested);
    m_binder.bindExisting(specByKey("Settings/dictionary_path"), m_lblDictionary, m_dictionaryPicker->combo());

    m_glossarySeedCombo = static_cast<QComboBox *>(
        m_binder.createFromSpec(specByKey("Settings/glossary_seed"), this, &lblGlossarySeed));

    addGroup(m_grpGlossary, {glossaryRow,
                             makeRow(lblGlossaryPrompt, m_glossaryPromptCombo),
                             makeRow(m_lblDictionary, m_chkDictionary),
                             makeRow(nullptr, m_dictionaryPicker),
                             makeRow(lblGlossarySeed, m_glossarySeedCombo)});

    // ---- Font card ----
    QLabel *lblFontName = nullptr;
    m_fontNameCombo = static_cast<QComboBox *>(m_binder.createFromSpec(specByKey("Settings/font_name"), this, &lblFontName));
    m_fontNameCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_fontNameCombo->setMinimumWidth(100);
    m_fontNameCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_fontInstallBtn = new QPushButton(this);
    connect(m_fontInstallBtn, &QPushButton::clicked, this, &SettingsPage::installFontRequested);
    m_chkAdminFont = new SwitchCheckBox(this);
    m_chkAdminFont->setEnabled(false);
    updateFontAdminState();
    QWidget *fontAdminRow = makeRow(nullptr, m_chkAdminFont);
    auto *fontAdminLayout = static_cast<QHBoxLayout *>(fontAdminRow->layout());
    fontAdminLayout->addWidget(m_fontInstallBtn);
    fontAdminLayout->setStretchFactor(m_chkAdminFont, 1);
    addGroup(m_grpFont, {makeRow(lblFontName, m_fontNameCombo), fontAdminRow});

    // ---- Vision Local Model (VLM) card ----
    m_localVlmPanel = new LocalModelPanel(LocalModelPanelMode::Vlm, secContent);
    m_binder.bindExisting(specByKey("LocalModel/vlm_model_path"), m_localVlmPanel->modelTitleLabel(), m_localVlmPanel->modelCombo());
    addGroup(m_grpVlm, {m_localVlmPanel});

    contentLayout->addWidget(m_translationSettings);
}

void SettingsPage::buildAgentSection(QVBoxLayout *contentLayout)
{
    m_agentSettings = new CollapsibleSection(QStringLiteral("agentSettings"), QString(), m_pageContent);
    QVBoxLayout *groups = sectionGroupsLayout(m_agentSettings);
    QWidget *agentCard = m_agentSettings->content();

    QLabel *lblAddr = nullptr, *lblFmt = nullptr, *lblKey = nullptr, *lblModel = nullptr;
    m_agentAddress = static_cast<QLineEdit *>(m_binder.createFromSpec(specByKey("Agent/api_address"), agentCard, &lblAddr));
    m_agentFormatCombo = static_cast<QComboBox *>(m_binder.createFromSpec(specByKey("Agent/api_format"), agentCard, &lblFmt));
    m_agentKey = static_cast<QLineEdit *>(m_binder.createFromSpec(specByKey("Agent/api_key"), agentCard, &lblKey));
    m_agentModel = static_cast<QComboBox *>(m_binder.createFromSpec(specByKey("Agent/model"), agentCard, &lblModel));

    m_agentFetchBtn = new QPushButton(agentCard);
    m_agentFetchBtn->setObjectName(QStringLiteral("agentFetch"));
    m_agentFetchBtn->setProperty("variant", QStringLiteral("plain"));
    m_agentTestBtn = new QPushButton(agentCard);
    m_agentTestBtn->setObjectName(QStringLiteral("agentTest"));
    m_agentTestBtn->setProperty("variant", QStringLiteral("plain"));
    m_agentTestBtn->setProperty("flushRight", true);
    m_agentFetchOverlay = new LoadingOverlay(m_agentFetchBtn);
    m_agentTestOverlay = new LoadingOverlay(m_agentTestBtn);
    connect(m_agentFetchBtn, &QPushButton::clicked, this, &SettingsPage::fetchAgentModelsRequested);
    connect(m_agentTestBtn, &QPushButton::clicked, this, &SettingsPage::testAgentRequested);

    auto *modelRow = new QWidget(agentCard);
    modelRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *modelLayout = new QHBoxLayout(modelRow);
    modelLayout->setContentsMargins(QMargins());
    modelLayout->setSpacing(5);
    modelLayout->addWidget(m_agentModel, 1);
    modelLayout->addWidget(m_agentFetchBtn);
    modelLayout->addWidget(m_agentTestBtn);

    // Context window preset combo + custom spin
    auto *lblWin = new QLabel(agentCard);
    m_agentWindowCombo = new QComboBox(agentCard);
    m_agentWindowCombo->setObjectName(QStringLiteral("agentContextWindow"));
    for (const auto &[text, tokens] : {std::pair{"128K", 128000}, {"256K", 256000}, {"1M", 1000000}, {"", 0}}) {
        m_agentWindowCombo->addItem(QString::fromLatin1(text), tokens);
    }
    m_agentWindowCombo->setMinimumWidth(96);
    m_agentWindowCustom = new QSpinBox(agentCard);
    m_agentWindowCustom->setObjectName(QStringLiteral("agentContextWindowCustom"));
    configureNumberField(m_agentWindowCustom);
    m_agentWindowCustom->setRange(1, 2000000);
    m_agentWindowCustom->setSuffix(QStringLiteral(" K"));
    m_agentWindowCustom->setValue(128);
    m_agentWindowCustom->setVisible(false);
    connect(m_agentWindowCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        m_agentWindowCustom->setVisible(!m_agentWindowCombo->currentData().toInt());
    });
    m_binder.bindExisting(specByKey("Agent/context_window"), lblWin, m_agentWindowCombo, {m_agentWindowCustom});

    auto *windowRow = new QWidget(agentCard);
    auto *windowLayout = new QHBoxLayout(windowRow);
    windowLayout->setContentsMargins(QMargins());
    windowLayout->setSpacing(8);
    windowLayout->addWidget(m_agentWindowCombo);
    windowLayout->addWidget(m_agentWindowCustom);

    QLabel *lblTemp = nullptr, *lblTimeout = nullptr, *lblReasoning = nullptr;
    m_agentTemperature = static_cast<QDoubleSpinBox *>(
        m_binder.createFromSpec(specByKey("Agent/temperature"), agentCard, &lblTemp));
    m_agentSendTemperature = static_cast<QCheckBox *>(
        m_binder.createFromSpec(specByKey("Agent/send_temperature"), agentCard));
    m_agentTimeout = static_cast<QSpinBox *>(
        m_binder.createFromSpec(specByKey("Agent/timeout_ms"), agentCard, &lblTimeout));
    m_agentVision = static_cast<SwitchCheckBox *>(
        m_binder.createFromSpec(specByKey("Agent/vision"), agentCard));
    m_agentReasoningCombo = static_cast<QComboBox *>(
        m_binder.createFromSpec(specByKey("Agent/reasoning_effort"), agentCard, &lblReasoning));

    cards::addGroup(groups, m_grpAgentApi,
                    {makeRow(lblAddr, m_agentAddress),
                     makeRow(lblFmt, m_agentFormatCombo),
                     makeRow(lblKey, m_agentKey),
                     makeRow(lblModel, modelRow)},
                    agentCard);
    cards::addGroup(groups, m_grpAgentParams,
                    {makeRow(lblWin, windowRow),
                     makePairRow(lblTemp, m_agentTemperature, nullptr, m_agentSendTemperature),
                     makePairRow(lblTimeout, m_agentTimeout, nullptr, m_agentVision),
                     makeRow(lblReasoning, m_agentReasoningCombo)},
                    agentCard);

    contentLayout->addWidget(m_agentSettings);
}

void SettingsPage::buildGeneralSection(QVBoxLayout *contentLayout)
{
    auto createBtn = [this](QPushButton *&btnPtr) {
        btnPtr = new QPushButton(this);
        btnPtr->setCursor(Qt::PointingHandCursor);
        return btnPtr;
    };
    createBtn(m_loadBtn);
    createBtn(m_exportBtn);
    createBtn(m_saveBtn);
    createBtn(m_themeBtn);
    createBtn(m_langBtn);
    m_saveBtn->setObjectName(QStringLiteral("saveSettings"));
    m_saveBtn->setProperty("variant", QStringLiteral("primary"));
    m_loadBtn->setProperty("variant", QStringLiteral("plain"));
    m_exportBtn->setProperty("variant", QStringLiteral("plain"));

    m_generalSettings = new CollapsibleSection(QStringLiteral("generalSettings"), QString(), m_pageContent);
    QVBoxLayout *groups = sectionGroupsLayout(m_generalSettings);
    QWidget *general = m_generalSettings->content();

    m_lblTheme = new QLabel(this);
    m_lblLanguage = new QLabel(this);
    m_binder.bindExisting(specByKey("UI/is_dark"), m_lblTheme, m_themeBtn);
    m_binder.bindExisting(specByKey("Settings/language"), m_lblLanguage, m_langBtn);
    cards::addGroup(groups, m_appearanceTitle,
                    {makeRow(m_lblTheme, m_themeBtn), makeRow(m_lblLanguage, m_langBtn)},
                    general);

    m_proxyMode = static_cast<QComboBox *>(m_binder.createFromSpec(specByKey("Network/proxy_mode"), this, &m_lblProxy));
    m_proxyMode->setCurrentIndex(m_proxyMode->findData(QStringLiteral("system")));
    m_proxyType = static_cast<QComboBox *>(m_binder.createFromSpec(specByKey("Network/proxy_type"), this, &m_lblProxyType));
    m_proxyAddress = static_cast<QLineEdit *>(m_binder.createFromSpec(specByKey("Network/proxy_address"), this, &m_lblProxyAddress));
    m_proxyAddress->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_proxyAddress->setProperty("leading", true);
    cards::addGroup(groups, m_networkTitle,
                    {makeRow(m_lblProxy, m_proxyMode),
                     makeRow(m_lblProxyType, m_proxyType),
                     makeRow(m_lblProxyAddress, m_proxyAddress)},
                    general);
    connect(m_proxyMode, &QComboBox::currentIndexChanged, this, &SettingsPage::proxyChanged);
    connect(m_proxyType, &QComboBox::currentIndexChanged, this, &SettingsPage::proxyChanged);
    connect(m_proxyAddress, &QLineEdit::editingFinished, this, &SettingsPage::proxyChanged);

    m_versionLabel = new QLabel(this);
    m_versionLabel->setObjectName(QStringLiteral("versionLabel"));
    m_githubLink = new QLabel(this);
    m_githubLink->setTextFormat(Qt::RichText);
    m_githubLink->setOpenExternalLinks(true);
    m_githubLink->setText(
        QStringLiteral("<a href=\"https://github.com/bingjuu/anonGameTools\" style=\"color:%1;\">GitHub</a>")
            .arg(QLatin1String(agt::uikit::paletteTokens(m_isDark).link)));
    m_checkUpdateButton = new QPushButton(this);
    m_checkUpdateButton->setObjectName(QStringLiteral("checkUpdatesButton"));
    m_updateStatusLabel = new QLabel(this);
    m_updateStatusLabel->setObjectName(QStringLiteral("updateStatusLabel"));
    m_updateStatusLabel->setWordWrap(true);
    m_updateStatusLabel->hide();

    QWidget *versionRow = makeRow(m_versionLabel, m_checkUpdateButton);
    auto *verLay = static_cast<QHBoxLayout *>(versionRow->layout());
    verLay->setStretch(0, 0);
    verLay->insertWidget(1, m_githubLink, 1);

    m_lblOrphanCache = new QLabel(this);
    m_orphanCacheSummaryLabel = new QLabel(this);
    m_orphanCacheSummaryLabel->setObjectName(QStringLiteral("orphanCacheSummaryLabel"));
    m_orphanCacheSummaryLabel->setWordWrap(true);
    m_orphanCacheSummaryLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_orphanCacheSummaryLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_cleanOrphanCacheBtn = new QPushButton(this);
    m_cleanOrphanCacheBtn->setObjectName(QStringLiteral("cleanOrphanCacheBtn"));
    m_cleanOrphanCacheBtn->setProperty("variant", QStringLiteral("plain"));
    m_cleanOrphanCacheBtn->setProperty("flushRight", true);
    m_cleanOrphanCacheBtn->setCursor(Qt::PointingHandCursor);

    auto *orphanRight = new QWidget(this);
    orphanRight->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *orphanRightLayout = new QHBoxLayout(orphanRight);
    orphanRightLayout->setContentsMargins(QMargins());
    orphanRightLayout->setSpacing(6);
    orphanRightLayout->addWidget(m_orphanCacheSummaryLabel, 1);
    orphanRightLayout->addWidget(m_cleanOrphanCacheBtn, 0);

    m_updateGroup = cards::addGroup(groups, m_aboutTitle,
                                    {versionRow, makeRow(m_lblOrphanCache, orphanRight)},
                                    general);
    m_updateGroup->setObjectName(QStringLiteral("updateGroup"));
    m_generalSettings->toggle()->setChecked(true);
    contentLayout->addWidget(m_generalSettings);
    contentLayout->addWidget(m_updateStatusLabel);

    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(4);
    actionRow->setContentsMargins(8, 0, 0, 0);
    actionRow->addWidget(m_loadBtn);
    actionRow->addWidget(m_exportBtn);
    actionRow->addStretch(1);
    actionRow->addWidget(m_saveBtn);
    contentLayout->addLayout(actionRow);
    contentLayout->addStretch(1);

    connect(m_checkUpdateButton, &QPushButton::clicked, this, &SettingsPage::checkUpdateRequested);
    connect(m_cleanOrphanCacheBtn, &QPushButton::clicked, this, &SettingsPage::cleanOrphanCacheRequested);
    connect(m_loadBtn, &QPushButton::clicked, this, &SettingsPage::importRequested);
    connect(m_exportBtn, &QPushButton::clicked, this, &SettingsPage::exportLogRequested);
    connect(m_saveBtn, &QPushButton::clicked, this, &SettingsPage::saveRequested);
    connect(m_themeBtn, &QPushButton::clicked, this, &SettingsPage::themeSwitchRequested);
    connect(m_langBtn, &QPushButton::clicked, this, &SettingsPage::languageSwitchRequested);
}

void SettingsPage::wireLiveChangeSignals()
{
    auto emitChanged = [this]() { emit settingsChanged(); };
    connect(m_translationSourceCombo, &QComboBox::currentIndexChanged, this, emitChanged);
    connect(m_apiAddressCombo, &QComboBox::currentTextChanged, this, emitChanged);
    connect(m_apiFormatCombo, &QComboBox::currentIndexChanged, this, emitChanged);
    connect(m_apiKeyEdit, &QLineEdit::textChanged, this, emitChanged);
    connect(m_modelCombo, &QComboBox::currentTextChanged, this, emitChanged);
    connect(m_tempSpin, &QDoubleSpinBox::valueChanged, this, emitChanged);
    connect(m_contextSpin, &QSpinBox::valueChanged, this, emitChanged);
    connect(m_systemPromptEdit, &QTextEdit::textChanged, this, emitChanged);
    connect(m_glossaryPromptCombo, &QComboBox::currentIndexChanged, this, emitChanged);
    connect(m_chkGlossary, &QCheckBox::toggled, this, emitChanged);
    connect(m_streamSwitch, &QCheckBox::toggled, this, emitChanged);
    connect(m_agentAddress, &QLineEdit::textChanged, this, emitChanged);
    connect(m_agentKey, &QLineEdit::textChanged, this, emitChanged);
    connect(m_agentModel, &QComboBox::currentTextChanged, this, emitChanged);
    connect(m_agentFormatCombo, &QComboBox::currentIndexChanged, this, emitChanged);
    connect(m_agentWindowCombo, &QComboBox::currentIndexChanged, this, emitChanged);
    connect(m_agentWindowCustom, &QSpinBox::valueChanged, this, emitChanged);
    connect(m_agentTemperature, &QDoubleSpinBox::valueChanged, this, emitChanged);
    connect(m_agentTimeout, &QSpinBox::valueChanged, this, emitChanged);
    connect(m_agentSendTemperature, &QCheckBox::toggled, this, emitChanged);
    connect(m_agentVision, &QCheckBox::toggled, this, emitChanged);
    connect(m_agentReasoningCombo, &QComboBox::currentIndexChanged, this, emitChanged);
}

void SettingsPage::alignRightColumn(int lang)
{
    const auto widest = [](QPushButton *button, std::initializer_list<const char *> texts) {
        const QString shown = button->text();
        int width = 0;
        for (const char *text : texts) {
            button->setText(QString::fromUtf8(text));
            width = qMax(width, button->sizeHint().width());
        }
        button->setText(shown);
        return width;
    };
    int proxyModeW = 0;
    const auto &modes = agt::appui::settings_schema::proxyModeOptions();
    for (int pass : {0, 1}) {
        relabelOptions(m_proxyMode, modes, pass);
        proxyModeW = qMax(proxyModeW, m_proxyMode->sizeHint().width());
    }
    relabelOptions(m_proxyMode, modes, lang);
    const int column = std::max({
        widest(m_themeBtn, {kThemeButton[0][0], kThemeButton[0][1], kThemeButton[1][0], kThemeButton[1][1]}),
        widest(m_langBtn, {kLanguageButton[0][0], kLanguageButton[0][1], kLanguageButton[1][0], kLanguageButton[1][1]}),
        widest(m_checkUpdateButton, {"检测更新", "Check for updates"}),
        widest(m_fontInstallBtn, {"管理员安装", "Install as admin"}),
        proxyModeW,
    });
    for (QPushButton *btn : {m_themeBtn, m_langBtn, m_checkUpdateButton, m_fontInstallBtn}) {
        btn->setFixedWidth(column);
    }
    for (QComboBox *combo : {m_proxyMode, m_proxyType}) {
        combo->setMinimumWidth(column);
    }
    m_proxyAddress->setFixedWidth(column);
}

void SettingsPage::applyThemeVisuals(bool isDarkTheme, int lang)
{
    m_isDark = isDarkTheme;
    alignRightColumn(lang);
    m_themeBtn->setText(I18nManager::text(lang, kThemeButton[isDarkTheme][0], kThemeButton[isDarkTheme][1]));
    if (m_githubLink) {
        m_githubLink->setText(
            QStringLiteral("<a href=\"https://github.com/bingjuu/anonGameTools\" style=\"color:%1;\">GitHub</a>")
                .arg(QLatin1String(agt::uikit::paletteTokens(isDarkTheme).link)));
    }
}

void SettingsPage::applyLanguage(int lang, bool isDarkTheme)
{
    m_lang = (lang == 0) ? 0 : 1;
    m_isDark = isDarkTheme;

    const QSignalBlocker quiet[] = {
        QSignalBlocker(m_apiAddressCombo),
        QSignalBlocker(m_modelCombo),
        QSignalBlocker(m_glossaryPicker->combo()),
        QSignalBlocker(m_dictionaryPicker->combo()),
    };
    const std::pair<QComboBox *, QString> typed[] = {
        {m_apiAddressCombo, m_apiAddressCombo->currentText()},
        {m_modelCombo, m_modelCombo->currentText()},
        {m_glossaryPicker->combo(), m_glossaryPicker->combo()->currentText()},
        {m_dictionaryPicker->combo(), m_dictionaryPicker->combo()->currentText()},
    };
    const auto restoreTyped = qScopeGuard([&typed]() {
        for (const auto &[combo, text] : typed) {
            if (combo->currentText() != text) combo->setEditText(text);
        }
    });

    const auto tr = [this](const char *zh, const char *en) { return I18nManager::text(m_lang, zh, en); };

    // Apply all declarative SettingSpec labels, tooltips, placeholders, specialValueTexts & combo options
    m_binder.applyLanguage(m_lang);

    // Section headers & card titles
    m_translationSettings->setTitle(tr("翻译模型与提示词", "Translation model & prompt"));
    m_agentSettings->setTitle(tr("AnonAgent 设置", "AnonAgent settings"));
    m_generalSettings->setTitle(tr("通用", "General"));
    m_grpApi->setText(tr("模型接口", "Model endpoint"));
    m_grpParams->setText(tr("请求参数", "Request"));
    m_grpPrompt->setText(tr("提示词", "Prompt"));
    m_grpGlossary->setText(tr("术语与词典", "Glossary & dictionary"));
    m_grpFont->setText(tr("字体", "Font"));
    m_grpVlm->setText(tr("图片翻译与视觉模型", "Image translation & vision model"));
    m_grpAgentApi->setText(tr("模型接口", "Model endpoint"));
    m_grpAgentParams->setText(tr("请求参数", "Request"));
    m_appearanceTitle->setText(tr("外观", "Appearance"));
    m_networkTitle->setText(tr("网络", "Network"));
    m_aboutTitle->setText(tr("关于", "About"));

    // Action buttons & tooltips
    m_fetchModelBtn->setText(tr("拉取列表", "List models"));
    m_fetchModelBtn->setToolTip(tr("从当前翻译接口拉取可用模型列表", "Fetch available models from the current translation endpoint"));
    m_testBtn->setText(tr("测试", "Test"));
    m_testBtn->setToolTip(tr("发送一次最小请求验证当前翻译接口与密钥是否连通", "Send a minimal request to test the current translation endpoint and key"));
    m_agentFetchBtn->setText(tr("拉取列表", "List models"));
    m_agentFetchBtn->setToolTip(tr("从当前 AnonAgent 接口拉取可用模型列表", "Fetch available models from the configured AnonAgent endpoint"));
    m_agentTestBtn->setText(tr("测试", "Test"));
    m_agentTestBtn->setToolTip(tr("发送一次最小请求验证 AnonAgent 接口、模型与密钥是否连通", "Send a minimal request to verify the AnonAgent endpoint, model, and API key"));

    if (m_glossaryPicker->language() != m_lang) m_glossaryPicker->applyLanguage(m_lang);
    if (m_dictionaryPicker->language() != m_lang) m_dictionaryPicker->applyLanguage(m_lang);
    m_lblGlossary->setToolTip(m_chkGlossary->toolTip());
    m_glossaryPicker->combo()->setToolTip(m_chkGlossary->toolTip());
    m_lblDictionary->setToolTip(m_chkDictionary->toolTip());
    m_dictionaryPicker->combo()->setToolTip(m_chkDictionary->toolTip());
    m_glossaryPicker->chooseButton()->setToolTip(tr("选择术语表 .txt；右键可移除当前路径或清空历史", "Choose a glossary .txt; right-click to forget the current path or clear the history"));
    m_glossaryPicker->openButton()->setToolTip(tr("打开术语表所在文件夹里的 _AutoGeneratedTranslations.txt（游戏累积的译文缓存）", "Open _AutoGeneratedTranslations.txt next to the glossary (the translations the game has collected)"));
    m_glossaryPicker->editButton()->setToolTip(tr("在对话框里修改当前术语表文件", "Edit the current glossary file in a dialog"));
    m_dictionaryPicker->editButton()->setToolTip(tr("在对话框里修改当前词典文件", "Edit the current dictionary file in a dialog"));

    m_chkAdminFont->setText(tr("管理员权限", "Admin rights"));
    m_chkAdminFont->setToolTip(tr("亮起 = 当前有管理员权限，或内置字体已装进系统（Unity 能找到，游戏使用内置 Maple）。",
                                  "On = running with admin rights, or the built-in font is already installed system-wide (Unity can see it and the game uses Maple)."));
    m_fontInstallBtn->setText(tr("管理员安装", "Install as admin"));
    m_agentWindowCombo->setItemText(m_agentWindowCombo->findData(0), tr("自定义", "Custom"));

    m_themeBtn->setText(tr(kThemeButton[m_isDark][0], kThemeButton[m_isDark][1]));
    m_langBtn->setText(tr(kLanguageButton[m_lang == 1][0], kLanguageButton[m_lang == 1][1]));
    m_versionLabel->setText(tr("版本 %1", "Version %1").arg(QLatin1String(kAppVersion)));
    m_checkUpdateButton->setText(tr("检测更新", "Check for updates"));
    m_lblOrphanCache->setText(tr("残留清理", "Orphan cleanup"));
    m_cleanOrphanCacheBtn->setText(tr("清理残留", "Clean orphans"));
    m_loadBtn->setText(tr("导入配置…", "Import…"));
    m_exportBtn->setText(tr("导出日志", "Export log"));
    m_saveBtn->setText(tr("保存", "Save"));

    // Equal width for right-column dropdowns across both languages
    int comboWidth = m_apiFormatCombo->sizeHint().width();
    const auto &seeds = agt::appui::settings_schema::seedListOptions();
    for (int pass : {0, 1}) {
        relabelOptions(m_glossaryPromptCombo, seeds, pass);
        comboWidth = qMax(comboWidth, m_glossaryPromptCombo->sizeHint().width());
    }
    relabelOptions(m_glossaryPromptCombo, seeds, m_lang);
    for (QComboBox *combo : {m_apiFormatCombo, m_agentFormatCombo, m_glossaryPromptCombo, m_glossarySeedCombo}) {
        combo->setMinimumWidth(comboWidth);
    }

    // Endpoint preset item tooltips
    for (int i = 0; i < m_apiAddressCombo->count(); ++i) {
        const QString url = m_apiAddressCombo->itemText(i);
        QString name = (url == QLatin1String("+")) ? tr("添加自定义接口地址", "Add a custom endpoint") : QString();
        for (const auto &preset : kApiPresets) {
            if (url == QLatin1String(preset.url)) name = QString::fromUtf8(preset.label[m_lang == 1]);
        }
        if (name.isEmpty()) name = ConfigManager::loadPresetNameForBaseUrl(url, QStringLiteral("config.ini"));
        m_apiAddressCombo->setItemData(i, name.isEmpty() ? tr("自定义接口地址", "Custom endpoint") : name, Qt::ToolTipRole);
    }

    if (m_localLlmPanel->language() != m_lang) m_localLlmPanel->setLanguage(m_lang);
    if (m_localVlmPanel->language() != m_lang) m_localVlmPanel->setLanguage(m_lang);
    setOrphanCacheSummary(m_lastOrphanStats, m_lang);
    alignRightColumn(m_lang);
}

void SettingsPage::showConfig(const AppConfig &config)
{
    {
        const QSignalBlocker b1(m_translationEnabled), b2(m_translationSourceCombo);
        const QSignalBlocker b3(m_localLlmPanel->portSpin()), b4(m_localLlmPanel->gpuSwitch()), b5(m_localLlmPanel->autoStartSwitch());
        m_translationEnabled->setChecked(config.translation_enabled);
        const int srcIdx = m_translationSourceCombo->findData(config.translation_source.trimmed().toLower());
        m_translationSourceCombo->setCurrentIndex(srcIdx >= 0 ? srcIdx : m_translationSourceCombo->findData(QStringLiteral("api")));
        m_localLlmPanel->portSpin()->setValue(qBound(m_localLlmPanel->portSpin()->minimum(), config.local_model_port, m_localLlmPanel->portSpin()->maximum()));
        m_localLlmPanel->gpuSwitch()->setChecked(config.local_model_gpu);
        m_localLlmPanel->autoStartSwitch()->setChecked(config.local_model_auto_start);
    }
    updateTranslationSourceUi();

    m_apiAddressCombo->setCurrentText(config.api_address);
    m_apiFormatCombo->setCurrentIndex(int(llm::formatFromKey(config.api_format)));
    m_apiKeyEdit->setText(config.api_key);
    m_modelCombo->setCurrentText(config.model_name);
    m_streamSwitch->setChecked(config.stream_enabled);
    m_portEdit->setValue(config.port);
    m_tempSpin->setValue(config.temperature);
    m_contextSpin->setValue(config.context_num);
    m_concSpin->setValue(config.max_concurrency);
    m_batchSpin->setValue(config.max_batch_lines);
    m_retrySpin->setValue(config.max_retries);
    m_timeoutSpin->setValue(config.timeout_ms / 1000);
    m_chkGlossary->setChecked(config.enable_glossary);
    if (!config.glossary_history.isEmpty()) {
        m_glossaryPicker->combo()->clear();
        m_glossaryPicker->combo()->addItems(config.glossary_history);
    }
    m_chkDictionary->setChecked(config.enable_dictionary);
    m_dictionaryPicker->setPath(config.dictionary_path);
    for (auto [combo, val] : {std::pair{m_glossaryPromptCombo, config.glossary_prompt_seed},
                              std::pair{m_glossarySeedCombo, config.glossary_seed},
                              std::pair{m_fontNameCombo, config.font_name}}) {
        combo->setCurrentIndex(qMax(0, combo->findData(val)));
    }
    m_agentAddress->setText(config.agent_api_address);
    m_agentKey->setText(config.agent_api_key);
    m_agentModel->setCurrentText(config.agent_model);
    m_agentFormatCombo->setCurrentIndex(int(llm::formatFromKey(config.agent_api_format)));
    const int preset = m_agentWindowCombo->findData(config.agent_context_window);
    m_agentWindowCombo->setCurrentIndex(preset >= 0 ? preset : m_agentWindowCombo->findData(0));
    if (preset < 0) m_agentWindowCustom->setValue((config.agent_context_window + 999) / 1000);
    m_agentTemperature->setValue(config.agent_temperature);
    m_agentTimeout->setValue(config.agent_timeout_ms);
    m_agentSendTemperature->setChecked(config.agent_send_temperature);
    m_agentVision->setChecked(config.agent_vision);
    const int reasoningIdx = m_agentReasoningCombo->findData(llm::normalizeReasoningEffort(config.agent_reasoning_effort));
    m_agentReasoningCombo->setCurrentIndex(reasoningIdx >= 0 ? reasoningIdx : 0);
    {
        const QSignalBlocker modeQuiet(m_proxyMode), typeQuiet(m_proxyType);
        const int mode = m_proxyMode->findData(config.proxy_mode);
        m_proxyMode->setCurrentIndex(mode >= 0 ? mode : m_proxyMode->findData(QStringLiteral("system")));
        m_proxyType->setCurrentIndex(qMax(0, m_proxyType->findData(config.proxy_type)));
        m_proxyAddress->setText(config.proxy_address);
    }
}

void SettingsPage::readIntoConfig(AppConfig &config) const
{
    m_binder.writeToConfig(config);
    config.api_address = m_apiAddressCombo->currentText();
    const QString &address = config.api_address;
    if (!address.isEmpty() && address != QLatin1String("+")
        && !mainwindow_detail::isBuiltInAddress(address)
        && !config.custom_api_urls.contains(address)) {
        config.custom_api_urls << address;
    }
    config.local_model_path = LocalModelServer::normalizeModelFileName(m_localLlmPanel->selectedModelFileName());
    config.local_vlm_model_path = LocalModelServer::normalizeVlmModelFileName(m_localVlmPanel->selectedModelFileName());
    config.local_model_port = m_localLlmPanel->portSpin()->value();
    config.local_model_gpu = m_localLlmPanel->gpuSwitch()->isChecked();
    config.local_model_auto_start = m_localLlmPanel->autoStartSwitch()->isChecked();
    config.system_prompt = m_systemPromptEdit->toPlainText();
    config.lock_system_prompt = m_chkLockSysPrompt->isChecked();
    config.glossary_path = m_glossaryPicker->path();
    config.glossary_history.clear();
    for (int row = 0; row < m_glossaryPicker->combo()->count(); ++row) {
        config.glossary_history << m_glossaryPicker->combo()->itemText(row);
    }
    config.dictionary_path = m_dictionaryPicker->path();
    config.agent_context_window = m_agentWindowCombo->currentData().toInt()
                                      ? m_agentWindowCombo->currentData().toInt()
                                      : m_agentWindowCustom->value() * 1000;
    config.proxy_mode = m_proxyMode->currentData().toString();
    config.proxy_type = m_proxyType->currentData().toString();
    config.proxy_address = m_proxyAddress->text();
}

QString SettingsPage::settingLabelForKey(const QString &key, QJsonValue &value, int lang) const
{
    if (key == QLatin1String("Settings/timeout_ms")) value = value.toDouble() / 1000.0;
    if (key == QLatin1String("Settings/language")) {
        value = value.toVariant().toInt() == 1 ? QStringLiteral("中文") : QStringLiteral("English");
    }
    if (key == QLatin1String("UI/is_dark")) {
        value = value.toVariant().toBool() ? I18nManager::text(lang, "深色", "Dark") : I18nManager::text(lang, "浅色", "Light");
    }
    if (value.isString()) {
        if (const QString optText = m_binder.optionTextForKey(key, value.toString(), lang); !optText.isEmpty()) {
            value = optText;
        }
    }
    const QString label = m_binder.labelForKey(key, lang);
    return label.isEmpty() || !key.startsWith(QLatin1String("Agent/"))
               ? label
               : QStringLiteral("AnonAgent · ") + label;
}

void SettingsPage::setPortEditable(bool editable)
{
    if (m_portEdit) m_portEdit->setEnabled(editable);
}

void SettingsPage::setUpdateStatus(const QString &text, const char *tone)
{
    if (!m_updateStatusLabel) return;
    m_updateStatusLabel->setText(text);
    Theme::setTone(m_updateStatusLabel, tone);
    m_updateStatusLabel->setVisible(!text.isEmpty());
}

void SettingsPage::setOrphanCacheSummary(const agt::session::OrphanArtifactStats &stats, int lang)
{
    m_lastOrphanStats = stats;
    if (!m_orphanCacheSummaryLabel) return;
    const int n = stats.totalItems();
    m_orphanCacheSummaryLabel->setText(
        n > 0 ? I18nManager::text(lang, "发现 %1 项（%2）", "%1 item(s) (%2)")
                    .arg(n)
                    .arg(mainwindow_detail::formatByteSize(stats.totalBytes()))
              : I18nManager::text(lang, "无孤儿缓存", "No orphan artifacts"));
}

void SettingsPage::setOrphanCleanEnabled(bool enabled)
{
    if (m_cleanOrphanCacheBtn) m_cleanOrphanCacheBtn->setEnabled(enabled);
}

void SettingsPage::setFontInstallEnabled(bool enabled)
{
    if (m_fontInstallBtn) m_fontInstallBtn->setEnabled(enabled);
}

void SettingsPage::updateFontAdminState()
{
    if (!m_chkAdminFont) return;
    bool elevated = false;
#ifdef Q_OS_WIN
    PSID adminGroup = nullptr;
    SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&ntAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminGroup)) {
        BOOL isMember = FALSE;
        if (CheckTokenMembership(nullptr, adminGroup, &isMember)) {
            elevated = (isMember != FALSE);
        }
        FreeSid(adminGroup);
    }
#endif
    m_chkAdminFont->setChecked(elevated || QFile::exists(QStringLiteral("C:/Windows/Fonts/MapleMono-NF-CN-Regular.ttf")));
}

void SettingsPage::updateTranslationSourceUi()
{
    if (!m_translationSourceCombo || !m_externalApiPane || !m_localLlmPanel) return;
    const bool local = m_translationSourceCombo->currentData().toString().compare(QStringLiteral("local"), Qt::CaseInsensitive) == 0;
    m_externalApiPane->setVisible(!local);
    m_localLlmPanel->setVisible(local);
}

void SettingsPage::applyProxyVisibility()
{
    if (!m_proxyMode || !m_proxyType || !m_proxyAddress) return;
    const bool custom = m_proxyMode->currentData().toString() == QLatin1String("custom");
    for (QWidget *row : {m_proxyType->parentWidget(), m_proxyAddress->parentWidget()}) {
        QLayout *card = row->parentWidget()->layout();
        if (auto *sep = card->itemAt(card->indexOf(row) - 1)->widget()) {
            sep->setVisible(custom);
        }
        row->setVisible(custom);
    }
}

void SettingsPage::captureAnchor()
{
    QWidget *focused = window() ? window()->focusWidget() : focusWidget();
    if (!focused || !isAncestorOf(focused)) focused = m_checkUpdateButton;
    m_anchorWidget = focused;
    m_anchorViewportY = focused ? focused->mapTo(viewport(), QPoint(0, 0)).y() : 0;
    m_anchorUserSerial = m_userScrollSerial;
}

void SettingsPage::restoreAnchor()
{
    const QPointer<QWidget> anchor = m_anchorWidget;
    const int targetY = m_anchorViewportY;
    const quint64 capturedSerial = m_anchorUserSerial;
    QTimer::singleShot(0, this, [this, anchor, targetY, capturedSerial]() {
        if (m_userScrollSerial != capturedSerial || !anchor || !anchor->isVisible()) return;
        const int nowY = anchor->mapTo(viewport(), QPoint(0, 0)).y();
        auto *bar = verticalScrollBar();
        bar->setValue(qBound(0, bar->value() + (nowY - targetY), bar->maximum()));
        if (anchor->focusPolicy() != Qt::NoFocus && anchor->isEnabled()) anchor->setFocus();
    });
    QTimer::singleShot(30, this, [this, anchor, targetY, capturedSerial]() {
        if (m_userScrollSerial != capturedSerial || !anchor || !anchor->isVisible()) return;
        const int nowY = anchor->mapTo(viewport(), QPoint(0, 0)).y();
        auto *bar = verticalScrollBar();
        bar->setValue(qBound(0, bar->value() + (nowY - targetY), bar->maximum()));
    });
}

bool SettingsPage::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == viewport()) {
        const auto type = event->type();
        if (type == QEvent::Wheel || type == QEvent::MouseButtonPress || type == QEvent::KeyPress) {
            ++m_userScrollSerial;
        }
    }
    return QScrollArea::eventFilter(watched, event);
}

void SettingsPage::changeEvent(QEvent *event)
{
    if (event && event->type() == QEvent::LanguageChange) {
        const int target = I18nManager::instance().language();
        if (m_lang != target) {
            applyLanguage(target, m_isDark);
        }
    }
    QScrollArea::changeEvent(event);
}
