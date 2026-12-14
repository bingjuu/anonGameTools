#include "app_ui/MainWindow.h"
#include "app_ui/ClassicPresetDialog.h"
#include "app_ui/GameLauncherWidget.h"
#include "app_ui/SettingsPage.h"
#include "detail/MainWindowInternal.h"
#include "foundation/AppPaths.h"
#include "foundation/LogManager.h"
#include "foundation/ProcessSupervisor.h"
#include "foundation/SafeFs.h"
#include "foundation/ShutdownDiagnostics.h"
#include "session/UpdateChecker.h"
#include "session/SessionOrchestrator.h"
#include "ui_kit/DialogKit.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/LocalModelPanel.h"
#include "ui_kit/ThemeOverlays.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTextEdit>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>
#include <algorithm>
#include <memory>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

using namespace mainwindow_detail;

void MainWindow::wireSettingsPageSignals()
{
    if (!m_settingsPage) return;
    connect(m_settingsPage, &SettingsPage::translationEnabledToggled, this, [this] {
        ConfigManager::saveConfig(getUiConfig());
    });
    connect(m_settingsPage, &SettingsPage::translationSourceChanged, this, &MainWindow::updateTranslationSourceUi);
    connect(m_settingsPage, &SettingsPage::localPortChanged, this, [this](int) {
        if (m_localVlmModel && !m_localVlmModel->isRunning()) {
            m_localVlmModel->setPortOverride(LocalModelServer::defaultVlmPort(getUiConfig()));
        }
    });
    connect(m_settingsPage, &SettingsPage::fetchTranslationModelsRequested, this, [this] {
        fetchModelList(llm::formatFromKey(m_settingsPage->apiFormatCombo()->currentData().toString()),
                       m_settingsPage->apiAddressCombo()->currentText(),
                       m_settingsPage->apiKeyEdit()->text(),
                       m_settingsPage->modelCombo(),
                       m_settingsPage->fetchLoadingOverlay());
    });
    connect(m_settingsPage, &SettingsPage::testTranslationRequested, this, &MainWindow::testCurrentEndpoint);
    connect(m_settingsPage, &SettingsPage::fetchAgentModelsRequested, this, [this] {
        fetchModelList(llm::formatFromKey(m_settingsPage->agentFormatCombo()->currentData().toString()),
                       m_settingsPage->agentAddressEdit()->text().trimmed(),
                       m_settingsPage->agentKeyEdit()->text(),
                       m_settingsPage->agentModelCombo(),
                       m_settingsPage->agentFetchOverlay());
    });
    connect(m_settingsPage, &SettingsPage::testAgentRequested, this, [this] {
        testModelEndpoint(llm::formatFromKey(m_settingsPage->agentFormatCombo()->currentData().toString()),
                          m_settingsPage->agentAddressEdit()->text().trimmed(),
                          m_settingsPage->agentKeyEdit()->text(),
                          m_settingsPage->agentModelCombo()->currentText().trimmed(),
                          m_settingsPage->agentTestOverlay());
    });
    connect(m_settingsPage, &SettingsPage::presetDialogRequested, this, &MainWindow::openPresetDialog);
    connect(m_settingsPage, &SettingsPage::addressContextMenuRequested, this, &MainWindow::showAddressMenu);
    connect(m_settingsPage, &SettingsPage::glossaryContextMenuRequested, this, &MainWindow::showGlossaryMenu);
    connect(m_settingsPage, &SettingsPage::glossaryActivated, this, &MainWindow::useChosenGlossary);
    connect(m_settingsPage, &SettingsPage::chooseGlossaryRequested, this, &MainWindow::chooseGlossary);
    connect(m_settingsPage, &SettingsPage::openTranslationCacheRequested, this, &MainWindow::openTranslationCache);
    connect(m_settingsPage, &SettingsPage::editGlossaryRequested, this, [this] {
        openFileEditor(m_settingsPage->glossaryCombo(), "术语表", "glossary");
    });
    connect(m_settingsPage, &SettingsPage::editDictionaryRequested, this, [this] {
        openFileEditor(m_settingsPage->dictionaryCombo(), "词典", "dictionary");
    });
    connect(m_settingsPage, &SettingsPage::installFontRequested, this, &MainWindow::onInstallFontClicked);
    connect(m_settingsPage, &SettingsPage::cleanOrphanCacheRequested, this, &MainWindow::onCleanOrphanCacheClicked);
    connect(m_settingsPage, &SettingsPage::proxyChanged, this, &MainWindow::applyProxy);
    connect(m_settingsPage, &SettingsPage::themeSwitchRequested, this, &MainWindow::switchTheme);
    connect(m_settingsPage, &SettingsPage::languageSwitchRequested, this, &MainWindow::switchLanguage);
    connect(m_settingsPage, &SettingsPage::importRequested, this, &MainWindow::importSettings);
    connect(m_settingsPage, &SettingsPage::exportLogRequested, this, &MainWindow::exportLog);
    connect(m_settingsPage, &SettingsPage::saveRequested, this, &MainWindow::saveSettings);

    auto *llmPanel = m_settingsPage->localLlmPanel();
    connect(llmPanel, &agt::uikit::LocalModelPanel::actionClicked, this, &MainWindow::onLocalModelActionClicked);
    connect(llmPanel, &agt::uikit::LocalModelPanel::testClicked, this, &MainWindow::testCurrentEndpoint);
    connect(llmPanel, &agt::uikit::LocalModelPanel::modelSelected, this, &MainWindow::onLocalModelSelected);
    connect(llmPanel, &agt::uikit::LocalModelPanel::refreshClicked, this, &MainWindow::onLocalModelRefreshClicked);
    connect(llmPanel, &agt::uikit::LocalModelPanel::openDirClicked, this, &MainWindow::onLocalModelOpenDirClicked);

    auto *vlmPanel = m_settingsPage->localVlmPanel();
    connect(vlmPanel, &agt::uikit::LocalModelPanel::actionClicked, this, &MainWindow::onVlmModelActionClicked);
    connect(vlmPanel, &agt::uikit::LocalModelPanel::modelSelected, this, &MainWindow::onVlmModelSelected);
    connect(vlmPanel, &agt::uikit::LocalModelPanel::refreshClicked, this, &MainWindow::onVlmModelRefreshClicked);
    connect(vlmPanel, &agt::uikit::LocalModelPanel::openDirClicked, this, &MainWindow::onVlmModelOpenDirClicked);
    connect(vlmPanel, &agt::uikit::LocalModelPanel::workshopClicked, this, [this] {
        const engine::EngineProfile prof =
            (m_launcher && m_launcher->engineProfile().isValid() && !m_launcher->engineProfile().gameDir.isEmpty())
                ? m_launcher->engineProfile()
                : engine::EngineProfile{};
        handleOpenOfflineWorkshop(prof);
    });
}

void MainWindow::wireUpdateChecker()
{
    if (!m_settingsPage) return;
    auto setUpdateStatus = [this](const QString &text, const char *tone = "secondary") {
        if (m_settingsPage) m_settingsPage->setUpdateStatus(text, tone);
        if (qstrcmp(tone, "danger") == 0) LogManager::instance().addLog(text.toHtmlEscaped());
    };

    m_updater = new UpdateChecker(this);
    connect(m_updater, &UpdateChecker::updateAvailable, this, [this, setUpdateStatus](const QJsonObject &meta) {
        QDialog dialog(this);
        agt::uikit::configureDialog(&dialog, QStringLiteral("updateAvailableDialog"));
        dialog.setWindowTitle(t("发现新版本", "Update available"));
        auto *layout = new QVBoxLayout(&dialog);
        auto *headline = new QLabel(
            t("新版本 v%1 可用：", "New version v%1:").arg(meta.value(QStringLiteral("version")).toString()), &dialog);
        headline->setTextFormat(Qt::RichText);
        auto *notes = new QPlainTextEdit(meta.value(QStringLiteral("notes")).toString(), &dialog);
        notes->setReadOnly(true);
        notes->setFixedHeight(160);
        auto *buttons = agt::uikit::createButtonBox(
            &dialog, QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
            QDialogButtonBox::Ok, m_currentLang, QStringLiteral("立即更新"), QStringLiteral("Update now"));
        layout->addWidget(headline);
        layout->addWidget(notes);
        layout->addWidget(buttons);
        if (dialog.exec() != QDialog::Accepted) {
            setUpdateStatus(QString());
            m_settingsPage->checkUpdateButton()->setEnabled(true);
            m_settingsPage->restoreAnchor();
            return;
        }
        auto *progress = new QProgressDialog(t("正在下载更新…", "Downloading update…"), t("取消", "Cancel"), 0, 100, this);
        progress->setWindowTitle(t("软件更新", "Software update"));
        progress->setWindowModality(Qt::WindowModal);
        progress->setMinimumDuration(0);
        progress->setMinimumWidth(360);
        progress->setAutoClose(false);
        progress->setAutoReset(false);
        progress->setAttribute(Qt::WA_DeleteOnClose, true);
        auto *bar = new QProgressBar(progress);
        bar->setTextVisible(false);
        progress->setBar(bar);
        progress->setRange(0, 100);
        setUpdateStatus(t("正在下载更新…", "Downloading update…"), "secondary");
        auto closeProgress = [progress] {
            const QSignalBlocker quiet(progress);
            progress->close();
        };
        auto progressConn = std::make_shared<QMetaObject::Connection>();
        *progressConn = connect(m_updater, &UpdateChecker::downloadProgress, progress,
                                [this, progress, bar](qint64 received, qint64 total) {
                                    if (progress->wasCanceled() || !progress->isVisible()) return;
                                    if (total > 0) {
                                        const int percent = int(std::clamp<qint64>(received * 100 / total, 0, 100));
                                        progress->setLabelText(QStringLiteral("%1 %2%").arg(t("正在下载更新…", "Downloading update…")).arg(percent));
                                        if (bar->minimum() != 0 || bar->maximum() != 100) bar->setRange(0, 100);
                                        bar->setValue(percent);
                                    } else {
                                        progress->setLabelText(t("正在下载更新…", "Downloading update…"));
                                        if (bar->minimum() != 0 || bar->maximum() != 0) bar->setRange(0, 0);
                                    }
                                });
        connect(m_updater, &UpdateChecker::preparing, progress, [this, progress, bar, progressConn, setUpdateStatus] {
            QObject::disconnect(*progressConn);
            if (progress->wasCanceled() || !progress->isVisible()) return;
            progress->setLabelText(t("正在校验并准备更新…", "Verifying and preparing update…"));
            bar->setRange(0, 0);
            setUpdateStatus(t("正在校验并准备更新…", "Verifying and preparing update…"), "secondary");
        });
        connect(progress, &QProgressDialog::canceled, m_updater, &UpdateChecker::cancel);
        connect(m_updater, &UpdateChecker::readyToApply, progress, [this, closeProgress, setUpdateStatus](const QString &) {
            QString error;
            const bool started = m_updater->apply(&error);
            closeProgress();
            if (started) {
                LogManager::instance().addLog(t("更新完成，正在重启…", "Update finished, restarting…"));
                QCoreApplication::exit();
            } else {
                setUpdateStatus(t("更新失败：", "Update failed: ") + error, "danger");
                m_settingsPage->checkUpdateButton()->setEnabled(true);
                m_settingsPage->restoreAnchor();
            }
        });
        connect(m_updater, &UpdateChecker::failed, progress, [closeProgress](const QString &) { closeProgress(); });
        connect(m_updater, &UpdateChecker::cancelled, progress, [closeProgress] { closeProgress(); });
        bar->setValue(0);
        progress->show();
        m_updater->downloadAndPrepare(meta);
    });
    connect(m_updater, &UpdateChecker::upToDate, this, [this, setUpdateStatus] {
        setUpdateStatus(t("当前已是最新版本", "You are up to date"), "secondary");
        m_settingsPage->checkUpdateButton()->setEnabled(true);
        m_settingsPage->restoreAnchor();
    });
    connect(m_updater, &UpdateChecker::failed, this, [this, setUpdateStatus](const QString &reason) {
        setUpdateStatus(t("更新失败：", "Update failed: ") + reason, "danger");
        m_settingsPage->checkUpdateButton()->setEnabled(true);
        m_settingsPage->restoreAnchor();
    });
    connect(m_updater, &UpdateChecker::cancelled, this, [this, setUpdateStatus] {
        setUpdateStatus(QString());
        m_settingsPage->checkUpdateButton()->setEnabled(true);
        m_settingsPage->restoreAnchor();
    });
    connect(m_updater, &UpdateChecker::checkFailed, this, [this, setUpdateStatus](const QString &reason) {
        setUpdateStatus(t("检查失败：无法连接 GitHub；可配置代理后重试，或到 Release 页手动下载。（%1）",
                          "Check failed: cannot reach GitHub; configure a proxy or download from the Releases page. (%1)")
                            .arg(reason),
                        "danger");
        m_settingsPage->checkUpdateButton()->setEnabled(true);
        m_settingsPage->restoreAnchor();
    });
    connect(m_settingsPage, &SettingsPage::checkUpdateRequested, this, [this, setUpdateStatus] {
        m_settingsPage->captureAnchor();
        m_settingsPage->checkUpdateButton()->setEnabled(false);
        setUpdateStatus(t("正在检查更新…", "Checking for updates…"), "secondary");
        m_updater->checkForUpdates();
    });
}

void MainWindow::openPresetDialog(const QString &addressBeforePlus)
{
    auto *addrCombo = m_settingsPage->apiAddressCombo();
    ClassicPresetDialog dialog(
        this,
        m_currentLang,
        m_settingsPage->apiFormatCombo()->currentData().toString(),
        [this](llm::ApiFormat fmt, const QString &base, const QString &apiKey, std::function<void(QStringList, QString)> done) {
            requestModelIds(fmt, base, apiKey, std::move(done));
        });
    if (dialog.exec() != QDialog::Accepted) {
        addrCombo->setEditText(addressBeforePlus);
        return;
    }
    const QString url = dialog.url();
    AppConfig saved = ConfigManager::loadConfig();
    if (!saved.custom_api_urls.contains(url)) saved.custom_api_urls << url;
    ConfigManager::saveConfig(saved);
    ConfigManager::saveApiKeyForBaseUrl(url, dialog.key(), QStringLiteral("config.ini"));
    ConfigManager::saveModelForBaseUrl(url, dialog.model(), QStringLiteral("config.ini"));
    if (dialog.name().isEmpty()) ConfigManager::removePresetNameForBaseUrl(url, QStringLiteral("config.ini"));
    else ConfigManager::savePresetNameForBaseUrl(url, dialog.name(), QStringLiteral("config.ini"));
    int row = addrCombo->findText(url);
    if (row < 0) addrCombo->insertItem(row = addrCombo->count() - 1, url);
    addrCombo->setItemData(row, dialog.name().isEmpty() ? t("自定义接口地址", "Custom endpoint") : dialog.name(), Qt::ToolTipRole);
    addrCombo->setCurrentIndex(row);
    m_settingsPage->apiKeyEdit()->setText(dialog.key());
    m_settingsPage->modelCombo()->setCurrentText(dialog.model());
}

void MainWindow::wireAddressMemory()
{
    auto *addr = m_settingsPage->apiAddressCombo();
    auto *key = m_settingsPage->apiKeyEdit();
    auto *model = m_settingsPage->modelCombo();
    connect(addr, &QComboBox::currentIndexChanged, this, &MainWindow::switchAddressMemory);
    connect(addr->lineEdit(), &QLineEdit::editingFinished, this, &MainWindow::switchAddressMemory);
    connect(key, &QLineEdit::editingFinished, this, &MainWindow::rememberAddressCredentials);
    connect(model, &QComboBox::currentIndexChanged, this, &MainWindow::rememberAddressCredentials);
    connect(model->lineEdit(), &QLineEdit::editingFinished, this, &MainWindow::rememberAddressCredentials);
}

void MainWindow::rememberAddressCredentials()
{
    const QString address = addressKey(m_settingsPage->apiAddressCombo()->currentText());
    if (!m_addressMemoryOn || address.isEmpty()) return;
    ConfigManager::saveApiKeyForBaseUrl(address, m_settingsPage->apiKeyEdit()->text());
    ConfigManager::saveModelForBaseUrl(address, m_settingsPage->modelCombo()->currentText());
    m_memoryAddress = address;
}

void MainWindow::switchAddressMemory()
{
    auto *addr = m_settingsPage->apiAddressCombo();
    auto *key = m_settingsPage->apiKeyEdit();
    auto *model = m_settingsPage->modelCombo();
    const QString address = addressKey(addr->currentText());
    if (!m_addressMemoryOn || address == QLatin1String("+") || address == m_memoryAddress) return;
    if (!m_memoryAddress.isEmpty()) {
        ConfigManager::saveApiKeyForBaseUrl(m_memoryAddress, key->text());
        ConfigManager::saveModelForBaseUrl(m_memoryAddress, model->currentText());
    }
    if (!address.isEmpty()) {
        const QSignalBlocker keyQuiet(key), modelQuiet(model);
        key->setText(ConfigManager::loadApiKeyForBaseUrl(address));
        model->setCurrentText(ConfigManager::loadModelForBaseUrl(address));
    }
    m_memoryAddress = address;
}

void MainWindow::rememberGlossaryPath(const QString &path)
{
    if (m_settingsPage && m_settingsPage->glossaryPicker()) {
        m_settingsPage->glossaryPicker()->rememberPath(path, 10);
    }
}

void MainWindow::chooseGlossary()
{
    const QString file = QFileDialog::getOpenFileName(this, t("选择术语表", "Choose a glossary"), QString(),
                                                      t("术语表 (*.txt);;所有文件 (*)", "Glossary (*.txt);;All files (*)"));
    if (file.isEmpty()) return;
    rememberGlossaryPath(file);
    if (!m_isServerRunning) return;
    server->updateConfig(getUiConfig());
    LogManager::instance().addLog(t("✅ 已改用新术语表", "✅ Now using the new glossary"));
}

void MainWindow::openTranslationCache()
{
    const QString glossary = m_settingsPage->glossaryCombo()->currentText();
    const QString cache = QFileInfo(glossary).absolutePath() + QStringLiteral("/_AutoGeneratedTranslations.txt");
    if (!glossary.isEmpty() && QFileInfo::exists(cache)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(cache));
        return;
    }
    QMessageBox::information(this, t("找不到翻译缓存", "Translation cache not found"),
                             t("术语表所在文件夹里还没有 _AutoGeneratedTranslations.txt。\n先选好术语表，再让游戏运行一会儿生成译文。",
                               "There is no _AutoGeneratedTranslations.txt next to the glossary yet.\nChoose the glossary first, then let the game run for a while."));
}

AppConfig MainWindow::getUiConfig() const
{
    AppConfig config = ConfigManager::loadConfig();
    if (m_settingsPage) m_settingsPage->readIntoConfig(config);
    config.language = m_currentLang;
    config.is_dark = m_isDarkTheme;
    return config;
}

void MainWindow::applyProxy()
{
    m_settingsPage->applyProxyVisibility();
    const QString mode = m_settingsPage->proxyModeCombo()->currentData().toString();
    const bool custom = (mode == QLatin1String("custom"));
    if (mode == QLatin1String("system")) {
        QNetworkProxyFactory::setUseSystemConfiguration(true);
        TranslationServer::notifyProxyChanged();
        return;
    }
    QNetworkProxyFactory::setUseSystemConfiguration(false);
    const QString address = m_settingsPage->proxyAddressEdit()->text().trimmed();
    const QUrl url(address.contains(QStringLiteral("://")) ? address : QStringLiteral("http://") + address);
    const bool valid = custom && !url.host().isEmpty() && url.port() > 0;
    QNetworkProxy::setApplicationProxy(
        valid ? QNetworkProxy(m_settingsPage->proxyTypeCombo()->currentData() == QLatin1String("socks5")
                                  ? QNetworkProxy::Socks5Proxy
                                  : QNetworkProxy::HttpProxy,
                              url.host(), quint16(url.port()))
              : QNetworkProxy(QNetworkProxy::NoProxy));
    TranslationServer::notifyProxyChanged();
    if (custom && !valid && !address.isEmpty()) {
        showToast(this, t("代理地址无效，应为 主机:端口（如 127.0.0.1:7890）；暂不使用代理",
                          "Invalid proxy address; use host:port (e.g. 127.0.0.1:7890). No proxy for now"),
                  true);
    }
}

void MainWindow::showConfig(const AppConfig &config)
{
    m_settingsPage->showConfig(config);
    refreshLocalModelList(LocalModelServer::normalizeModelFileName(config.local_model_path));
    updateTranslationSourceUi();
    refreshVlmModelList(LocalModelServer::normalizeVlmModelFileName(config.local_vlm_model_path));
    if (m_localVlmModel && !m_localVlmModel->isRunning()) {
        m_localVlmModel->setPortOverride(LocalModelServer::defaultVlmPort(config));
    }
    refreshVlmModelUi();
    applyProxy();
    syncLogRedactionSecrets();
    if (!m_isClosing && m_isServerRunning && server) server->updateConfig(getUiConfig());
}

void MainWindow::restoreSettings()
{
    const AppConfig config = ConfigManager::loadConfig();
    m_addressMemoryOn = false;
    m_currentLang = config.language;
    agt::uikit::I18nManager::instance().syncLanguageQuiet(m_currentLang);
    if (m_orchestrator) m_orchestrator->setLanguage(m_currentLang);
    if (config.is_dark != m_isDarkTheme) applyTheme(config.is_dark);

    m_pendingLogHtml.clear();
    if (m_logFlushTimer) m_logFlushTimer->stop();
    logArea->clear();
    QStringList hist = LogManager::instance().getHistory();
    if (hist.size() > 2000) hist = hist.mid(hist.size() - 2000);
    if (!hist.isEmpty()) {
        m_pendingLogHtml = std::move(hist);
        flushPendingLogs();
    }

    auto *addrCombo = m_settingsPage->apiAddressCombo();
    for (int row = addrCombo->count() - 1; row >= 0; --row) {
        const QString item = addrCombo->itemText(row);
        if (item != QLatin1String("+") && !isBuiltInAddress(item) && !config.custom_api_urls.contains(item)) {
            addrCombo->removeItem(row);
        }
    }
    for (const QString &url : config.custom_api_urls) {
        if (!url.isEmpty() && addrCombo->findText(url) < 0) addrCombo->insertItem(addrCombo->count() - 1, url);
    }

    m_settingsPage->lockSystemPromptSwitch()->setChecked(config.lock_system_prompt);
    for (auto [combo, value] : {std::pair{m_settingsPage->srcLangCombo(), config.hijack_from_lang},
                                std::pair{m_settingsPage->dstLangCombo(), config.hijack_to_lang}}) {
        if (const int row = combo->findData(value); row >= 0) combo->setCurrentIndex(row);
    }
    showConfig(config);
    applyAgentConfig(config);

    auto *sysEdit = m_settingsPage->systemPromptEdit();
    if (!config.lock_system_prompt || sysEdit->toPlainText().isEmpty()) sysEdit->setText(config.system_prompt);
    auto *glossCombo = m_settingsPage->glossaryCombo();
    if (!config.glossary_path.isEmpty()) {
        const int row = glossCombo->findText(config.glossary_path);
        if (row < 0) rememberGlossaryPath(config.glossary_path);
        else glossCombo->setCurrentIndex(row);
    }
    m_settingsPage->glossaryPicker()->resetCursorToStart();

    applyLanguage();
    toggleControls(server->isRunning());
    server->updateConfig(config);
    m_memoryAddress = addressKey(addrCombo->currentText());
    m_addressMemoryOn = true;
}

void MainWindow::saveSettings()
{
    rememberAddressCredentials();
    const AppConfig config = getUiConfig();
    syncLogRedactionSecrets();
    ConfigManager::saveConfig(config);
    if (m_isServerRunning) server->updateConfig(config);
    if (m_orchestrator) m_orchestrator->updateTargetLang(config.hijack_to_lang);
    server->injectLog(t("💾 设置已写入 config.ini", "💾 Settings written to config.ini"));
    applyAgentConfig(config);
    showToast(this, t("设置已保存", "Settings saved"));
}

void MainWindow::importSettings()
{
    const QString file = QFileDialog::getOpenFileName(this, t("导入配置", "Import a config"), QString(),
                                                      t("配置文件 (*.ini)", "Config files (*.ini)"));
    if (file.isEmpty()) return;
    const AppConfig config = ConfigManager::loadConfig(file);
    m_addressMemoryOn = false;
    showConfig(config);
    if (!m_settingsPage->lockSystemPromptSwitch()->isChecked()) {
        m_settingsPage->systemPromptEdit()->setText(config.system_prompt);
    }
    if (!config.glossary_path.isEmpty()) m_settingsPage->glossaryPicker()->setPath(config.glossary_path);
    m_settingsPage->glossaryPicker()->resetCursorToStart();
    m_memoryAddress = addressKey(m_settingsPage->apiAddressCombo()->currentText());
    m_addressMemoryOn = true;
    server->injectLog(t("📂 已导入配置：%1", "📂 Imported config: %1").arg(file));
    showToast(this, t("已导入配置", "Config imported"));
}

void MainWindow::onInstallFontClicked()
{
    if (m_fontInstallBusy) return;
    const QString selfExe = QCoreApplication::applicationFilePath();
    SHELLEXECUTEINFOW sei = {sizeof(sei)};
    sei.lpVerb = L"runas";
    sei.lpFile = reinterpret_cast<const wchar_t *>(selfExe.utf16());
    sei.lpParameters = L"--install-font";
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        LogManager::instance().addLog(t("❌ 未取得管理员权限，内置字体未安装（部署时将使用系统自带中文字体）",
                                        "❌ Admin rights not granted; built-in font not installed (system CJK font will be used)"));
        showToast(this, t("未取得管理员权限，内置字体未安装", "Admin rights not granted; built-in font not installed"), true);
        updateFontAdminState();
        return;
    }

    auto finishInstall = [self = QPointer<MainWindow>(this)](bool ok) {
        if (!self || self->m_isClosing) return;
        self->m_fontInstallBusy = false;
        if (self->m_settingsPage) self->m_settingsPage->setFontInstallEnabled(true);
        LogManager::instance().addLog(ok ? self->t("✅ 内置字体 Maple Mono NF CN 已装入系统，下次部署的游戏将使用它",
                                                   "✅ Built-in font installed machine-wide; next deployments will use it")
                                         : self->t("❌ 安装未完成（需要管理员权限），继续使用系统自带中文字体",
                                                   "❌ Install incomplete (admin required); system CJK font stays"));
        self->updateFontAdminState();
    };

    if (!sei.hProcess) {
        finishInstall(QFile::exists(QStringLiteral("C:/Windows/Fonts/MapleMono-NF-CN-Regular.ttf")));
        return;
    }

    m_fontInstallBusy = true;
    if (m_settingsPage) m_settingsPage->setFontInstallEnabled(false);
    HANDLE hProc = sei.hProcess;
    auto *watcher = new QFutureWatcher<bool>();
    connect(watcher, &QFutureWatcher<bool>::finished, watcher, [watcher, finishInstall]() {
        const bool ok = watcher->result();
        watcher->deleteLater();
        finishInstall(ok);
    });
    watcher->setFuture(QtConcurrent::run([hProc]() -> bool {
        agt::proc::waitHandle(hProc, 30000);
        CloseHandle(hProc);
        return QFile::exists(QStringLiteral("C:/Windows/Fonts/MapleMono-NF-CN-Regular.ttf"));
    }));
}

void MainWindow::updateFontAdminState()
{
    if (m_settingsPage) m_settingsPage->updateFontAdminState();
}

void MainWindow::showAddressMenu(const QPoint &pos)
{
    auto *addrCombo = m_settingsPage->apiAddressCombo();
    QMenu menu(this);
    QAction *remove = menu.addAction(t("🗑️ 删除这个地址", "🗑️ Remove this address"));
    if (menu.exec(addrCombo->mapToGlobal(pos)) != remove) return;
    const QString url = addrCombo->currentText();
    if (url == QLatin1String("+") || isBuiltInAddress(url)) {
        QMessageBox::warning(this, t("不能删除", "Cannot remove"),
                             t("内置预设和「+」不能删除。", "Built-in presets and \"+\" cannot be removed."));
        return;
    }
    QMessageBox box(QMessageBox::Question, t("删除地址", "Remove address"),
                    t("删除这个自定义地址？\n", "Remove this custom address?\n") + url,
                    QMessageBox::Yes | QMessageBox::No, this);
    box.button(QMessageBox::Yes)->setText(t("确定", "OK"));
    box.button(QMessageBox::No)->setText(t("取消", "Cancel"));
    if (box.exec() != QMessageBox::Yes) return;

    AppConfig config = ConfigManager::loadConfig();
    config.custom_api_urls.removeAll(url);
    if (addressKey(config.api_address) == addressKey(url)) {
        config.api_address = QString::fromUtf8(kApiPresets[0].url);
        config.api_key = ConfigManager::loadApiKeyForBaseUrl(config.api_address);
        config.model_name = ConfigManager::loadModelForBaseUrl(config.api_address);
    }
    ConfigManager::saveConfig(config);
    ConfigManager::removeApiKeyForBaseUrl(url);
    ConfigManager::removeModelForBaseUrl(url);
    ConfigManager::removePresetNameForBaseUrl(url);

    m_memoryAddress.clear();
    const int row = addrCombo->findText(url);
    const bool selected = row >= 0 && row == addrCombo->currentIndex();
    if (row >= 0) addrCombo->removeItem(row);
    if (selected) addrCombo->setCurrentIndex(0);
    addrCombo->setEditText(addrCombo->itemText(addrCombo->currentIndex()));
    switchAddressMemory();
}

void MainWindow::refreshOrphanCacheSummaryAsync()
{
    if (m_isClosing || !m_settingsPage) return;
    const QString modelsDir = m_localModel ? m_localModel->modelsDir() : agt::paths::modelsDir();
    const QString backupsRoot = agt::paths::backupsRoot();
    agt::session::OrphanScanOptions scanOpts;
    scanOpts.skipPartialFiles =
        (m_localModel && m_localModel->state() == LocalModelServer::State::Downloading)
        || (m_localVlmModel && m_localVlmModel->state() == LocalModelServer::State::Downloading);
    auto *watcher = new QFutureWatcher<agt::session::OrphanArtifactStats>(this);
    m_bgWatchers.append(watcher);
    QPointer<MainWindow> self(this);
    connect(watcher, &QFutureWatcher<agt::session::OrphanArtifactStats>::finished, this, [self, watcher]() {
        if (self) self->m_bgWatchers.removeAll(watcher);
        const agt::session::OrphanArtifactStats stats = watcher->result();
        watcher->deleteLater();
        if (!self || self->m_isClosing || !self->m_settingsPage) return;
        self->m_lastOrphanStats = stats;
        self->m_settingsPage->setOrphanCacheSummary(stats, self->m_currentLang);
    });
    watcher->setFuture(QtConcurrent::run([modelsDir, backupsRoot, scanOpts]() {
        return agt::session::StartupSweeper::scanOrphanArtifacts(modelsDir, backupsRoot, scanOpts);
    }));
}

void MainWindow::onCleanOrphanCacheClicked()
{
    if (m_isClosing || m_orphanCleanBusy) return;
    m_orphanCleanBusy = true;
    if (m_settingsPage) m_settingsPage->setOrphanCleanEnabled(false);

    const QString modelsDir = m_localModel ? m_localModel->modelsDir() : agt::paths::modelsDir();
    const QString backupsRoot = agt::paths::backupsRoot();
    agt::session::OrphanScanOptions scanOpts;
    scanOpts.skipPartialFiles =
        (m_localModel && m_localModel->state() == LocalModelServer::State::Downloading)
        || (m_localVlmModel && m_localVlmModel->state() == LocalModelServer::State::Downloading);
    struct CleanResult {
        int removed = 0;
        qint64 freed = 0;
        agt::session::OrphanArtifactStats remaining;
    };
    auto *watcher = new QFutureWatcher<CleanResult>(this);
    m_bgWatchers.append(watcher);
    QPointer<MainWindow> self(this);
    connect(watcher, &QFutureWatcher<CleanResult>::finished, this, [self, watcher]() {
        if (self) self->m_bgWatchers.removeAll(watcher);
        const CleanResult res = watcher->result();
        watcher->deleteLater();
        if (!self) return;
        self->m_orphanCleanBusy = false;
        if (self->m_settingsPage) self->m_settingsPage->setOrphanCleanEnabled(true);
        if (self->m_isClosing) return;
        self->m_lastOrphanStats = res.remaining;
        if (self->m_settingsPage) self->m_settingsPage->setOrphanCacheSummary(res.remaining, self->m_currentLang);
        if (res.removed > 0) {
            const QString msg = self->t("已清理 %1 项孤儿残留，释放 %2",
                                        "Cleaned %1 orphan artifact(s), freed %2")
                                    .arg(res.removed)
                                    .arg(formatByteSize(res.freed));
            LogManager::instance().addLog(QStringLiteral("🧹 ") + msg);
            showToast(self, msg);
        } else {
            showToast(self, self->t("没有需要清理的孤儿残留", "No orphan artifacts to clean"));
        }
    });
    watcher->setFuture(QtConcurrent::run([modelsDir, backupsRoot, scanOpts]() {
        CleanResult out;
        const agt::session::OrphanArtifactStats stats =
            agt::session::StartupSweeper::scanOrphanArtifacts(modelsDir, backupsRoot, scanOpts);
        out.freed = agt::session::StartupSweeper::cleanOrphanArtifacts(stats, &out.removed);
        out.remaining = agt::session::StartupSweeper::scanOrphanArtifacts(modelsDir, backupsRoot, scanOpts);
        return out;
    }));
}

void MainWindow::toggleControls(bool serviceRunning)
{
    m_isServerRunning = serviceRunning;
    if (m_settingsPage) m_settingsPage->setPortEditable(!serviceRunning);
}

void MainWindow::startService()
{
    const AppConfig config = getUiConfig();
    if (!m_isServerRunning) {
        server->updateConfig(config);
        server->startServer();
        return;
    }
    const auto prevEp = TranslationServer::effectiveEndpoint(server->getConfig());
    const auto ep = TranslationServer::effectiveEndpoint(config);
    LogManager::instance().addLog(prevEp.modelName == ep.modelName
                                      ? t("模型保持 %1", "Model unchanged: %1").arg(ep.modelName)
                                      : t("🔄 模型 %1 → %2", "🔄 Model %1 → %2").arg(prevEp.modelName, ep.modelName));
    server->updateConfig(config);
    LogManager::instance().addLog(t("♻️ 服务已换用新设置", "♻️ The service now uses the new settings"));
    if (ep.isBuiltInLocal && (!m_localModel || !m_localModel->isRunning())) return;
    LogManager::instance().addLog(t("顺带测试一次连接…", "Running a quick connection test…"));
    testModelEndpoint(ep.format, ep.apiAddress,
                      ep.isBuiltInLocal ? (m_localModel ? m_localModel->runtimeApiKey() : QString()) : m_settingsPage->apiKeyEdit()->text(),
                      ep.modelName,
                      ep.isBuiltInLocal ? m_settingsPage->localLlmPanel()->testOverlay() : m_settingsPage->testLoadingOverlay(),
                      false);
}

void MainWindow::stopService()
{
    if (!server || (!m_isServerRunning && !server->isRunning() && !server->isStarting() && !server->isStopping())) return;
    shutdownDiagnostic("onStopClicked enter");
    server->stopServer();
    shutdownDiagnostic("onStopClicked exit");
}

void MainWindow::appendLogLine(const QString &html)
{
    m_pendingLogHtml.append(html);
    if (m_pendingLogHtml.size() > 2000) m_pendingLogHtml = m_pendingLogHtml.mid(m_pendingLogHtml.size() - 2000);
    if (m_logFlushTimer && !m_logFlushTimer->isActive()) m_logFlushTimer->start();
}

void MainWindow::syncLogRedactionSecrets(const QString &extraSecret) const
{
    QStringList secrets;
    if (m_settingsPage) {
        if (m_settingsPage->apiKeyEdit()) secrets << m_settingsPage->apiKeyEdit()->text();
        if (m_settingsPage->agentKeyEdit()) secrets << m_settingsPage->agentKeyEdit()->text();
    }
    if (!extraSecret.isEmpty()) secrets << extraSecret;
    if (m_localModel) secrets << m_localModel->runtimeApiKey();
    if (m_localVlmModel) secrets << m_localVlmModel->runtimeApiKey();
    LogManager::instance().setRedactionSecrets(secrets);
}

void MainWindow::flushPendingLogs()
{
    if (!logArea || m_pendingLogHtml.isEmpty()) return;
    if (m_logFlushTimer) m_logFlushTimer->stop();
    QStringList batch;
    batch.swap(m_pendingLogHtml);
    if (batch.size() == 1) logArea->appendHtml(batch.first());
    else logArea->appendHtml(QStringLiteral("<div>") + batch.join(QStringLiteral("</div><div>")) + QStringLiteral("</div>"));
}

void MainWindow::showLogMenu(const QPoint &pos)
{
    flushPendingLogs();
    const std::unique_ptr<QMenu> menu(logArea->createStandardContextMenu());
    menu->addSeparator();
    connect(menu->addAction(t("清空运行日志", "Clear the log")), &QAction::triggered, &LogManager::instance(), &LogManager::clear);
    menu->exec(logArea->mapToGlobal(pos));
}

void MainWindow::exportLog()
{
    flushPendingLogs();
    QString err;
    if (agt::fs::writeAtomic(QStringLiteral("run_log.txt"), logArea->toPlainText().toUtf8(), &err)) {
        server->injectLog(t("📄 运行日志已写到 run_log.txt", "📄 Log written to run_log.txt"));
        showToast(this, t("运行日志已导出到 run_log.txt", "Log exported to run_log.txt"));
        return;
    }
    server->injectLog(QStringLiteral("❌ ") + t("导出日志失败：%1", "Couldn't export the log: %1").arg(err.toHtmlEscaped()));
    showToast(this, t("导出日志失败", "Couldn't export the log"), true);
}
