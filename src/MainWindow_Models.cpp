#include "MainWindow.h"
#include "MainWindowInternal.h"
#include "CardGroup.h"
#include "CollapsibleSection.h"
#include "GameLauncherWidget.h"
#include "SwitchCheckBox.h"
#include "Theme.h"
#include "ThemeOverlays.h"
#include <memory>
#include <optional>
#include <QDesktopServices>
#include <QDir>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSignalBlocker>
#include <QUrl>
#include <QVBoxLayout>

using namespace mainwindow_detail;

QJsonObject MainWindow::localModelStateJson(const AppConfig &config) const
{
    QString stateKey = QStringLiteral("stopped");
    QString backendKey = QStringLiteral("none");
    int activePort = 0;
    bool ready = false;
    bool running = false;
    QString modelPath;
    if (m_localModel) {
        switch (m_localModel->state()) {
        case LocalModelServer::State::Stopped: stateKey = QStringLiteral("stopped"); break;
        case LocalModelServer::State::Downloading: stateKey = QStringLiteral("downloading"); break;
        case LocalModelServer::State::Starting: stateKey = QStringLiteral("starting"); break;
        case LocalModelServer::State::Running: stateKey = QStringLiteral("running"); break;
        case LocalModelServer::State::Stopping: stateKey = QStringLiteral("stopping"); break;
        case LocalModelServer::State::Error: stateKey = QStringLiteral("error"); break;
        }
        switch (m_localModel->activeBackend()) {
        case LocalModelServer::Backend::None: backendKey = QStringLiteral("none"); break;
        case LocalModelServer::Backend::Gpu: backendKey = QStringLiteral("gpu"); break;
        case LocalModelServer::Backend::Cpu: backendKey = QStringLiteral("cpu"); break;
        case LocalModelServer::Backend::CpuFallback: backendKey = QStringLiteral("cpu-fallback"); break;
        }
        activePort = m_localModel->activePort();
        ready = m_localModel->isReadyToStart(config);
        running = m_localModel->isRunning();
        modelPath = m_localModel->effectiveModelPath(config);
    }
    return {{"state", stateKey}, {"port", activePort}, {"backend", backendKey},
            {"ready", ready}, {"running", running}, {"modelPath", modelPath}};
}

void MainWindow::updateTranslationSourceUi()
{
    if (!m_translationSourceCombo || !m_externalApiPane || !m_localModelPane) return;
    const bool local = m_translationSourceCombo->currentData().toString().compare(QStringLiteral("local"), Qt::CaseInsensitive) == 0;
    m_externalApiPane->setVisible(!local);
    m_localModelPane->setVisible(local);
    refreshLocalModelUi();
}

void MainWindow::refreshLocalModelList(const QString &preferredFileName)
{
    if (!m_localModel || !m_localModelCombo) return;

    const QString wantedRaw = !preferredFileName.isEmpty()
                                  ? preferredFileName
                                  : m_localModelCombo->currentData().toString();
    const QString wanted = LocalModelServer::normalizeModelFileName(wantedRaw);
    const QList<LocalModelServer::ModelEntry> entries = m_localModel->listModels();

    {
        const QSignalBlocker quiet(m_localModelCombo);
        m_localModelCombo->clear();
        int targetIndex = 0;
        for (int i = 0; i < entries.size(); ++i) {
            const auto &entry = entries[i];
            const QString label = (entry.isBuiltIn && !entry.installed)
                                      ? entry.displayName + t("（未下载）", " (not downloaded)")
                                      : entry.displayName;
            m_localModelCombo->addItem(label, entry.fileName);
            m_localModelCombo->setItemData(i, m_currentLang == 1 ? entry.descZh : entry.descEn, Qt::ToolTipRole);
            if (entry.fileName.compare(wanted, Qt::CaseInsensitive) == 0)
                targetIndex = i;
        }
        if (m_localModelCombo->count() > 0)
            m_localModelCombo->setCurrentIndex(targetIndex);
    }
    m_localModelCombo->setToolTip(m_localModelCombo->currentData(Qt::ToolTipRole).toString());
}

void MainWindow::refreshLocalModelUi()
{
    if (!m_localModel || !m_localStatusLabel || !m_localActionBtn || !m_localTestBtn
        || !m_localModelCombo || !m_localPortSpin)
        return;

    AppConfig cfg;
    cfg.local_model_path = LocalModelServer::normalizeModelFileName(m_localModelCombo->currentData().toString());
    cfg.local_model_port = m_localPortSpin->value();
    cfg.local_model_gpu = m_localGpuSwitch ? m_localGpuSwitch->isChecked() : true;
    cfg.local_model_auto_start = m_localAutoStartSwitch ? m_localAutoStartSwitch->isChecked() : true;

    const bool isBuiltIn = LocalModelServer::findBuiltInModel(cfg.local_model_path) != nullptr;
    const bool runtimeReady = m_localModel->isRuntimeReady();
    const bool modelReady = m_localModel->isModelReady(cfg);
    const bool readyToStart = runtimeReady && modelReady;

    const LocalModelServer::State state = m_localModel->state();
    const bool busyProcess = state == LocalModelServer::State::Starting
                             || state == LocalModelServer::State::Running
                             || state == LocalModelServer::State::Stopping;
    m_localPortSpin->setEnabled(!busyProcess);
    m_localTestBtn->setEnabled(state == LocalModelServer::State::Running);

    QString statusText;
    const char *tone = "secondary";
    QString btnText;
    bool btnEnabled = true;

    switch (state) {
    case LocalModelServer::State::Downloading: {
        const bool isRuntime = m_localDownloadStage == QStringLiteral("runtime");
        const QString stageText = isRuntime ? t("下载推理引擎中", "Downloading runtime")
                                            : t("下载模型中", "Downloading model");
        if (m_localDownloadTotal > 0) {
            const int pct = qBound(0, int((m_localDownloadReceived * 100) / m_localDownloadTotal), 100);
            statusText = QStringLiteral("%1 %2% (%3 / %4)")
                             .arg(stageText)
                             .arg(pct)
                             .arg(formatByteSize(m_localDownloadReceived), formatByteSize(m_localDownloadTotal));
        } else if (m_localDownloadReceived > 0) {
            statusText = QStringLiteral("%1 (%2)").arg(stageText, formatByteSize(m_localDownloadReceived));
        } else {
            statusText = m_currentLang == 1
                             ? (m_localStatusDetailZh.isEmpty() ? stageText + QStringLiteral("…") : m_localStatusDetailZh)
                             : (m_localStatusDetailEn.isEmpty() ? stageText + QStringLiteral("…") : m_localStatusDetailEn);
        }
        tone = "secondary";
        btnText = t("取消下载", "Cancel download");
        break;
    }
    case LocalModelServer::State::Starting:
        statusText = m_currentLang == 1
                         ? (m_localStatusDetailZh.isEmpty() ? QStringLiteral("正在加载模型…") : m_localStatusDetailZh)
                         : (m_localStatusDetailEn.isEmpty() ? QStringLiteral("Loading model…") : m_localStatusDetailEn);
        tone = "secondary";
        btnText = t("取消", "Cancel");
        break;
    case LocalModelServer::State::Running: {
        QString backendTag;
        switch (m_localModel->activeBackend()) {
        case LocalModelServer::Backend::Gpu:
            backendTag = QStringLiteral("GPU");
            break;
        case LocalModelServer::Backend::CpuFallback:
            backendTag = t("CPU 回退", "CPU fallback");
            break;
        case LocalModelServer::Backend::Cpu:
        case LocalModelServer::Backend::None:
            backendTag = QStringLiteral("CPU");
            break;
        }
        statusText = t("运行中 · 127.0.0.1:%1 (%2)", "Running · 127.0.0.1:%1 (%2)")
                         .arg(m_localModel->activePort())
                         .arg(backendTag);
        tone = "success";
        btnText = t("停止模型", "Stop model");
        break;
    }
    case LocalModelServer::State::Stopping:
        statusText = t("正在停止模型…", "Stopping model…");
        tone = "secondary";
        btnText = t("停止中…", "Stopping…");
        btnEnabled = false;
        break;
    case LocalModelServer::State::Error: {
        const QString detail = m_currentLang == 1 ? m_localModel->lastErrorZh() : m_localModel->lastErrorEn();
        statusText = detail.isEmpty() ? t("本地模型出错", "Local model error") : detail;
        tone = "danger";
        btnText = (readyToStart || (!isBuiltIn && !modelReady)) ? t("启动模型", "Start model")
                                                                : t("下载并启动", "Download & start");
        break;
    }
    case LocalModelServer::State::Stopped:
        if (!isBuiltIn && !modelReady) {
            statusText = t("未在 models 目录找到模型文件", "Model file not found in models/");
            tone = "danger";
            btnText = t("启动模型", "Start model");
        } else if (readyToStart) {
            statusText = t("已就绪（未启动）", "Ready (stopped)");
            tone = "secondary";
            btnText = t("启动模型", "Start model");
        } else {
            statusText = t("未下载（首次启动将自动下载）", "Not downloaded (will download on first start)");
            tone = "secondary";
            btnText = t("下载并启动", "Download & start");
        }
        break;
    }

    m_localStatusLabel->setText(statusText);
    if (m_localStatusLabel->property("tone").toString() != QLatin1String(tone))
        Theme::setTone(m_localStatusLabel, tone);
    m_localActionBtn->setText(btnText);
    m_localActionBtn->setEnabled(btnEnabled);
}

void MainWindow::onLocalModelActionClicked()
{
    if (!m_localModel) return;
    switch (m_localModel->state()) {
    case LocalModelServer::State::Downloading:
        m_localModel->cancelDownload();
        return;
    case LocalModelServer::State::Starting:
    case LocalModelServer::State::Running:
        m_localModel->stop();
        return;
    case LocalModelServer::State::Stopping:
        return;
    case LocalModelServer::State::Stopped:
    case LocalModelServer::State::Error: {
        const AppConfig cfg = getUiConfig();
        ConfigManager::saveConfig(cfg);
        m_localModel->startOrDownload(cfg);
        return;
    }
    }
}

void MainWindow::onLocalModelSelected(int /*index*/)
{
    if (!m_localModelCombo) return;
    m_localModelCombo->setToolTip(m_localModelCombo->currentData(Qt::ToolTipRole).toString());
    if (m_localModel) m_localModel->clearErrorIfStopped();
    const AppConfig cfg = getUiConfig();
    ConfigManager::saveConfig(cfg);
    if (m_isServerRunning && server) server->updateConfig(cfg);
    refreshLocalModelUi();
    if (m_localModel && m_localModel->isRunning()) {
        const QString selected = LocalModelServer::normalizeModelFileName(m_localModelCombo->currentData().toString());
        const QString active = m_localModel->activeModelFileName();
        if (!active.isEmpty() && selected.compare(active, Qt::CaseInsensitive) != 0) {
            showToast(this, t("已切换模型，重启模型后生效", "Model changed; restart the model to apply"));
        }
    }
}

void MainWindow::onLocalModelRefreshClicked()
{
    refreshLocalModelList();
    if (m_localModel) m_localModel->clearErrorIfStopped();
    refreshLocalModelUi();
}

void MainWindow::onLocalModelOpenDirClicked()
{
    if (!m_localModel) return;
    const QString dir = m_localModel->modelsDir();
    QDir().mkpath(dir);
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

void MainWindow::buildVlmSettingsCard(QVBoxLayout *groups)
{
    if (!groups || !m_translationSettings) return;
    QWidget *parentWidget = m_translationSettings->content();

    auto makePlainBtn = [this](QPushButton *&btn, const char *objName) {
        btn = new QPushButton(this);
        btn->setObjectName(QString::fromLatin1(objName));
        btn->setProperty("variant", "plain");
        return btn;
    };

    m_lblVlmStatus = new QLabel(this);
    m_lblVlmModelFile = new QLabel(this);
    m_lblVlmWorkshop = new QLabel(this);
    m_lblVlmWorkshop->setWordWrap(true);

    m_vlmStatusLabel = new QLabel(this);
    m_vlmStatusLabel->setObjectName(QStringLiteral("localVlmStatusLabel"));
    m_vlmStatusLabel->setWordWrap(true);
    m_vlmStatusLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_vlmStatusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    makePlainBtn(m_vlmActionBtn, "localVlmActionBtn");
    m_vlmActionBtn->setProperty("flushRight", true);
    connect(m_vlmActionBtn, &QPushButton::clicked, this, &MainWindow::onVlmModelActionClicked);
    auto *vlmStatusRow = new QWidget(this);
    vlmStatusRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *vlmStatusLayout = new QHBoxLayout(vlmStatusRow);
    vlmStatusLayout->setContentsMargins(QMargins());
    vlmStatusLayout->setSpacing(5);
    vlmStatusLayout->addWidget(m_vlmStatusLabel, 1);
    vlmStatusLayout->addWidget(m_vlmActionBtn, 0);

    m_vlmModelCombo = new QComboBox(this);
    m_vlmModelCombo->setObjectName(QStringLiteral("localVlmModelCombo"));
    m_vlmModelCombo->setEditable(false);
    m_vlmModelCombo->setMinimumHeight(28);
    m_vlmModelCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_vlmModelCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_vlmModelCombo->setMinimumWidth(100);
    connect(m_vlmModelCombo, &QComboBox::currentIndexChanged, this, &MainWindow::onVlmModelSelected);
    makePlainBtn(m_vlmRefreshBtn, "localVlmRefreshBtn");
    connect(m_vlmRefreshBtn, &QPushButton::clicked, this, &MainWindow::onVlmModelRefreshClicked);
    makePlainBtn(m_vlmOpenDirBtn, "localVlmOpenDirBtn");
    m_vlmOpenDirBtn->setProperty("flushRight", true);
    connect(m_vlmOpenDirBtn, &QPushButton::clicked, this, &MainWindow::onVlmModelOpenDirClicked);
    auto *vlmFileRow = new QWidget(this);
    vlmFileRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *vlmFileLayout = new QHBoxLayout(vlmFileRow);
    vlmFileLayout->setContentsMargins(QMargins());
    vlmFileLayout->setSpacing(5);
    vlmFileLayout->addWidget(m_vlmModelCombo, 1);
    vlmFileLayout->addWidget(m_vlmRefreshBtn, 0);
    vlmFileLayout->addWidget(m_vlmOpenDirBtn, 0);

    makePlainBtn(m_openWorkshopFromSettingsBtn, "settingsOpenWorkshopBtn");
    m_openWorkshopFromSettingsBtn->setProperty("flushRight", true);
    connect(m_openWorkshopFromSettingsBtn, &QPushButton::clicked, this, [this] {
        const engine::EngineProfile prof =
            (m_launcher && m_launcher->engineProfile().isValid() && !m_launcher->engineProfile().gameDir.isEmpty())
                ? m_launcher->engineProfile()
                : engine::EngineProfile{};
        handleOpenOfflineWorkshop(prof);
    });

    cards::addGroup(groups, m_grpVlm,
                    {cards::makeRow(m_lblVlmStatus, vlmStatusRow),
                     cards::makeRow(m_lblVlmModelFile, vlmFileRow),
                     cards::makeRow(m_lblVlmWorkshop, m_openWorkshopFromSettingsBtn)},
                    parentWidget);
}

void MainWindow::applyVlmLanguage()
{
    if (!m_grpVlm) return;
    m_grpVlm->setText(t("图片翻译与视觉模型", "Image translation & vision model"));
    if (m_lblVlmStatus) m_lblVlmStatus->setText(t("视觉模型状态", "Vision model status"));
    if (m_lblVlmModelFile) {
        m_lblVlmModelFile->setText(t("视觉小模型", "Vision model"));
        m_lblVlmModelFile->setToolTip(t("选择内置视觉小模型，或将配对的视觉 .gguf 与 mmproj .gguf 放入 models 目录后点「刷新」。",
                                        "Pick a built-in VLM preset or place paired vision + mmproj .gguf files into models/ and click Refresh."));
    }
    if (m_vlmRefreshBtn) {
        m_vlmRefreshBtn->setText(t("刷新", "Refresh"));
        m_vlmRefreshBtn->setToolTip(t("重新扫描 models 目录中的视觉模型文件", "Rescan the models folder for vision model files"));
    }
    if (m_vlmOpenDirBtn) {
        m_vlmOpenDirBtn->setText(t("打开目录", "Open folder"));
        m_vlmOpenDirBtn->setToolTip(t("打开程序目录下的 models 文件夹（可放入自定义视觉模型与 mmproj）",
                                      "Open the models folder next to the app (place custom VLM + mmproj models here)"));
    }
    if (m_lblVlmWorkshop) {
        m_lblVlmWorkshop->setText(t("离线与图片翻译工坊", "Offline & image workshop"));
        m_lblVlmWorkshop->setToolTip(t("打开离线文本提取与图片翻译工坊；未加载游戏时可直接选择自定义图片目录。",
                                       "Open the offline text & image translation workshop; pick any folder directly when no game is loaded."));
    }
    if (m_openWorkshopFromSettingsBtn) {
        m_openWorkshopFromSettingsBtn->setText(t("打开离线 / 图片翻译工坊…", "Open Offline & Image Workshop..."));
        if (m_lblVlmWorkshop) m_openWorkshopFromSettingsBtn->setToolTip(m_lblVlmWorkshop->toolTip());
    }
    refreshVlmModelList();
    refreshVlmModelUi();
}

void MainWindow::refreshVlmModelList(const QString &preferredFileName)
{
    if (!m_localVlmModel || !m_vlmModelCombo) return;

    const QString wantedRaw = !preferredFileName.isEmpty()
                                  ? preferredFileName
                                  : m_vlmModelCombo->currentData().toString();
    const QString wanted = LocalModelServer::normalizeVlmModelFileName(wantedRaw);
    const QList<LocalModelServer::ModelEntry> entries = m_localVlmModel->listVlmModels();

    {
        const QSignalBlocker quiet(m_vlmModelCombo);
        m_vlmModelCombo->clear();
        int targetIndex = 0;
        for (int i = 0; i < entries.size(); ++i) {
            const auto &entry = entries[i];
            const QString label = (entry.isBuiltIn && !entry.installed)
                                      ? entry.displayName + t("（未下载）", " (not downloaded)")
                                      : entry.displayName;
            m_vlmModelCombo->addItem(label, entry.fileName);
            m_vlmModelCombo->setItemData(i, m_currentLang == 1 ? entry.descZh : entry.descEn, Qt::ToolTipRole);
            if (entry.fileName.compare(wanted, Qt::CaseInsensitive) == 0)
                targetIndex = i;
        }
        if (m_vlmModelCombo->count() > 0)
            m_vlmModelCombo->setCurrentIndex(targetIndex);
    }
    m_vlmModelCombo->setToolTip(m_vlmModelCombo->currentData(Qt::ToolTipRole).toString());
}

void MainWindow::refreshVlmModelUi()
{
    if (!m_localVlmModel || !m_vlmStatusLabel || !m_vlmActionBtn || !m_vlmModelCombo)
        return;

    AppConfig vlmCfg;
    vlmCfg.local_model_path = LocalModelServer::normalizeVlmModelFileName(m_vlmModelCombo->currentData().toString());
    vlmCfg.local_model_port = m_localPortSpin ? m_localPortSpin->value() : 8080;
    vlmCfg.local_model_gpu = m_localGpuSwitch ? m_localGpuSwitch->isChecked() : true;

    const bool isBuiltIn = LocalModelServer::findBuiltInVlmModel(vlmCfg.local_model_path) != nullptr;
    const bool runtimeReady = m_localVlmModel->isRuntimeReady();
    const bool modelReady = m_localVlmModel->isModelReady(vlmCfg);
    const bool readyToStart = runtimeReady && modelReady;

    const LocalModelServer::State state = m_localVlmModel->state();
    QString statusText;
    const char *tone = "secondary";
    QString btnText;
    bool btnEnabled = true;

    switch (state) {
    case LocalModelServer::State::Downloading: {
        const QString stageText = (m_vlmDownloadStage == QStringLiteral("runtime"))
                                      ? t("下载推理引擎中", "Downloading runtime")
                                      : (m_vlmDownloadStage == QStringLiteral("mmproj")
                                             ? t("下载视觉投影器中", "Downloading vision projector")
                                             : t("下载视觉模型中", "Downloading vision model"));
        if (m_vlmDownloadTotal > 0) {
            const int pct = qBound(0, int((m_vlmDownloadReceived * 100) / m_vlmDownloadTotal), 100);
            statusText = QStringLiteral("%1 %2% (%3 / %4)")
                             .arg(stageText)
                             .arg(pct)
                             .arg(formatByteSize(m_vlmDownloadReceived), formatByteSize(m_vlmDownloadTotal));
        } else if (m_vlmDownloadReceived > 0) {
            statusText = QStringLiteral("%1 (%2)").arg(stageText, formatByteSize(m_vlmDownloadReceived));
        } else {
            statusText = m_currentLang == 1
                             ? (m_vlmStatusDetailZh.isEmpty() ? stageText + QStringLiteral("…") : m_vlmStatusDetailZh)
                             : (m_vlmStatusDetailEn.isEmpty() ? stageText + QStringLiteral("…") : m_vlmStatusDetailEn);
        }
        tone = "secondary";
        btnText = t("取消下载", "Cancel download");
        break;
    }
    case LocalModelServer::State::Starting:
        statusText = m_currentLang == 1
                         ? (m_vlmStatusDetailZh.isEmpty() ? QStringLiteral("正在加载视觉模型…") : m_vlmStatusDetailZh)
                         : (m_vlmStatusDetailEn.isEmpty() ? QStringLiteral("Loading vision model…") : m_vlmStatusDetailEn);
        tone = "secondary";
        btnText = t("取消", "Cancel");
        break;
    case LocalModelServer::State::Running: {
        QString backendTag = QStringLiteral("CPU");
        if (m_localVlmModel->activeBackend() == LocalModelServer::Backend::Gpu) {
            backendTag = QStringLiteral("GPU");
        } else if (m_localVlmModel->activeBackend() == LocalModelServer::Backend::CpuFallback) {
            backendTag = t("CPU 回退", "CPU fallback");
        }
        statusText = t("运行中 · 127.0.0.1:%1 (%2)", "Running · 127.0.0.1:%1 (%2)")
                         .arg(m_localVlmModel->activePort())
                         .arg(backendTag);
        tone = "success";
        btnText = t("停止", "Stop");
        break;
    }
    case LocalModelServer::State::Stopping:
        statusText = t("正在停止视觉模型…", "Stopping vision model…");
        tone = "secondary";
        btnText = t("停止中…", "Stopping…");
        btnEnabled = false;
        break;
    case LocalModelServer::State::Error: {
        const QString detail = m_currentLang == 1 ? m_localVlmModel->lastErrorZh() : m_localVlmModel->lastErrorEn();
        statusText = detail.isEmpty() ? t("本地视觉模型出错", "Local vision model error") : detail;
        tone = "danger";
        btnText = (readyToStart || (!isBuiltIn && !modelReady)) ? t("启动", "Start")
                                                                : t("下载并启动", "Download & start");
        break;
    }
    case LocalModelServer::State::Stopped:
        if (!isBuiltIn && !modelReady) {
            statusText = t("未在 models 目录找到配对视觉模型", "Paired vision model not found in models/");
            tone = "danger";
            btnText = t("启动", "Start");
        } else if (readyToStart) {
            statusText = t("已就绪（未启动）", "Ready (stopped)");
            tone = "secondary";
            btnText = t("启动", "Start");
        } else {
            statusText = t("未下载（首次启动将自动下载）", "Not downloaded (will download on first start)");
            tone = "secondary";
            btnText = t("下载并启动", "Download & start");
        }
        break;
    }

    m_vlmStatusLabel->setText(statusText);
    if (m_vlmStatusLabel->property("tone").toString() != QLatin1String(tone))
        Theme::setTone(m_vlmStatusLabel, tone);
    m_vlmActionBtn->setText(btnText);
    m_vlmActionBtn->setEnabled(btnEnabled);
}

void MainWindow::onVlmModelActionClicked()
{
    if (!m_localVlmModel) return;
    switch (m_localVlmModel->state()) {
    case LocalModelServer::State::Downloading:
        m_localVlmModel->cancelDownload();
        return;
    case LocalModelServer::State::Starting:
    case LocalModelServer::State::Running:
        m_localVlmModel->stop();
        return;
    case LocalModelServer::State::Stopping:
        return;
    case LocalModelServer::State::Stopped:
    case LocalModelServer::State::Error: {
        AppConfig cfg = getUiConfig();
        ConfigManager::saveConfig(cfg);
        cfg.local_model_path = LocalModelServer::normalizeVlmModelFileName(cfg.local_vlm_model_path);
        m_localVlmModel->startOrDownload(cfg);
        return;
    }
    }
}

void MainWindow::onVlmModelSelected(int /*index*/)
{
    if (!m_vlmModelCombo) return;
    m_vlmModelCombo->setToolTip(m_vlmModelCombo->currentData(Qt::ToolTipRole).toString());
    if (m_localVlmModel) m_localVlmModel->clearErrorIfStopped();
    const AppConfig cfg = getUiConfig();
    ConfigManager::saveConfig(cfg);
    refreshVlmModelUi();
    if (m_localVlmModel && m_localVlmModel->isRunning()) {
        const QString selected = LocalModelServer::normalizeVlmModelFileName(m_vlmModelCombo->currentData().toString());
        const QString active = m_localVlmModel->activeModelFileName();
        if (!active.isEmpty() && selected.compare(active, Qt::CaseInsensitive) != 0) {
            showToast(this, t("已切换视觉模型，重启视觉模型后生效", "Vision model changed; restart the vision model to apply"));
        }
    }
}

void MainWindow::onVlmModelRefreshClicked()
{
    refreshVlmModelList();
    if (m_localVlmModel) m_localVlmModel->clearErrorIfStopped();
    refreshVlmModelUi();
}

void MainWindow::onVlmModelOpenDirClicked()
{
    if (!m_localVlmModel) return;
    const QString dir = m_localVlmModel->modelsDir();
    QDir().mkpath(dir);
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

// 「拉取列表」：按接口格式拉模型列表填进模型下拉；转圈期间再点（含键盘连按，不经过覆盖层）不重发
void MainWindow::fetchModelList(llm::ApiFormat format, const QString &address, const QString &keysCsv, QComboBox *target, LoadingOverlay *overlay)
{
    const QString base = addressKey(address);
    if (overlay->isBusy()) return;
    if (base.isEmpty()) { // 没有地址发不出请求：给出提示
        showToast(this, t("请先填写接口地址", "Enter the endpoint address first"), true);
        return;
    }
    overlay->start();
    server->injectLog(t("🔍 正在获取模型列表…", "🔍 Fetching the model list…"));
    const QString firstKey = keysCsv.section(',', 0, 0).trimmed(); // 多把密钥时用第一把
    requestModelIds(format, base, firstKey, [this, target, overlay](QStringList ids, QString error) {
        overlay->stop();
        if (error.isEmpty() && ids.isEmpty()) error = t("回复里没有可用的模型列表", "The reply has no usable model list");
        if (!error.isEmpty()) {
            server->injectLog("❌ " + error);
            showToast(this, t("拉取列表失败：%1", "Couldn't list models: %1").arg(error), true);
            return;
        }
        { // 只换条目，不改用户当前的模型：在列表里就选中它，不在就原样留作手填文字（换条目期间静默，不触发推送 / 按地址记忆）
            const QSignalBlocker quiet(target);
            const QString current = target->currentText();
            target->clear(); target->addItems(ids);
            if (const int row = target->findText(current); row >= 0) target->setCurrentIndex(row);
            else target->setEditText(current);
        }
        target->setFocus();
        server->injectLog(t("✅ 拿到 %1 个模型", "✅ Got %1 models").arg(ids.size()));
        showToast(this, t("已拉取 %1 个模型", "Got %1 models").arg(ids.size()));
    });
}

void MainWindow::requestModelIds(llm::ApiFormat format, const QString &base, const QString &key, std::function<void(QStringList, QString error)> done)
{
    QNetworkRequest request(llm::listUrl(format, base)); // 无版本段按接口格式自动补版本
    request.setTransferTimeout(10'000);
    llm::applyAuth(format, request, key);
    QNetworkReply *reply = m_network.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, format, done = std::move(done)] {
        reply->deleteLater();
        if (reply->error() == QNetworkReply::NoError) done(llm::parseModelIds(format, reply->readAll()), QString());
        else done({}, llm::httpErrorText(replyStatus(reply), m_currentLang));
    });
}

// 翻译模型行的「测试」：用翻译分组当前的接口设置
void MainWindow::testCurrentEndpoint()
{
    const AppConfig config = getUiConfig();
    const auto ep = TranslationServer::effectiveEndpoint(config);
    if (ep.isBuiltInLocal) {
        if (!m_localModel || !m_localModel->isRunning()) {
            showToast(this, t("本地模型尚未启动，请先点击「启动模型」",
                              "Local model is not running; click Start model first"), true);
            return;
        }
        testModelEndpoint(ep.format, ep.apiAddress, m_localModel ? m_localModel->runtimeApiKey() : QString(),
                          ep.modelName, m_localTestOverlay, true);
        return;
    }
    testModelEndpoint(ep.format, ep.apiAddress, apiKeyEdit->text(), ep.modelName, testLoadingOverlay, true);
}

void MainWindow::testModelEndpoint(llm::ApiFormat format, const QString &address, const QString &keysCsv, const QString &model, LoadingOverlay *overlay, bool toast)
{
    if (overlay && overlay->isBusy()) return; // 上一轮测试还没结束
    if (addressKey(address).isEmpty()) { // 没有地址发不出请求：用户点的测试给出提示
        if (toast) showToast(this, t("请先填写接口地址", "Enter the endpoint address first"), true);
        return;
    }
    server->injectLog(t("🔌 测试连接：%1", "🔌 Testing connection: %1").arg((address + " · " + model).toHtmlEscaped()));
    QStringList keys = keysCsv.split(',', Qt::SkipEmptyParts);
    if (keys.isEmpty()) keys << QString(); // 没填密钥：按免鉴权端点测一次
    // 按钮不禁用（禁用会让覆盖层跟着变灰）；测试期间的点击由覆盖层拦下
    if (overlay) overlay->start();

    // 一条极短的「Hi」：各格式用自己的输出上限字段（Responses 下限 16）；无版本段按接口格式自动补版本
    const bool stream = m_streamSwitch->isChecked();
    const QUrl url = llm::endpointUrl(format, address, model, stream);
    QJsonObject body = llm::buildBody(format, model, QString(), QJsonArray{QJsonObject{{"role", "user"}, {"content", "Hi"}}}, {}, std::nullopt, stream);
    switch (format) {
    case llm::ApiFormat::Responses: body["max_output_tokens"] = 16; break;
    case llm::ApiFormat::Gemini: body["generationConfig"] = QJsonObject{{"maxOutputTokens", 16}}; break;
    case llm::ApiFormat::Chat: body["max_tokens"] = 5; break;
    default: body["max_tokens"] = 16; break;
    }
    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);

    // 每把密钥一条请求；全部回来后记一行汇总并停转圈
    struct Tally { qsizetype total, waiting, passed; QString reason; }; // reason = 最近一把失败的原因（纯文字，给提示用）
    const auto tally = std::make_shared<Tally>(Tally{keys.size(), keys.size(), 0, QString()});
    for (qsizetype index = 0; index < keys.size(); ++index) {
        const QString key = keys[index].trimmed();
        QNetworkRequest request(url);
        request.setTransferTimeout(10'000);
        llm::applyAuth(format, request, key);
        QNetworkReply *reply = m_network.post(request, payload);
        connect(reply, &QNetworkReply::finished, this, [this, reply, format, tally, overlay, index, toast] {
            reply->deleteLater();
            // 流式回复（text/event-stream）经累加器重建为非流式回复体；非 SSE 原样解析（Ruling 11）
            llm::SseAccumulator accumulator(format);
            accumulator.setEventStream(reply->header(QNetworkRequest::ContentTypeHeader).toString().contains("text/event-stream", Qt::CaseInsensitive));
            accumulator.feed(reply->readAll());
            const QByteArray answer = accumulator.finish();
            const llm::Result parsed = llm::parse(format, answer);
            const bool passed = reply->error() == QNetworkReply::NoError && parsed.ok; // HTTP 200 后流中报错（或回复体不成形）不算通过
            QString verdict;
            if (passed) {
                ++tally->passed;
                verdict = t("测试通过", "PASS") + (parsed.text.isEmpty() ? QString() : " · " + parsed.text.toHtmlEscaped());
            } else if (reply->error() != QNetworkReply::NoError) {
                verdict = tally->reason = llm::httpErrorText(replyStatus(reply), m_currentLang);
            } else { // 服务端错误信息：error.message / Responses 的 response.error.message / 顶层 message
                const QJsonObject root = QJsonDocument::fromJson(answer).object();
                QString reason;
                for (const QJsonObject &holder : {root.value("error").toObject(), root.value("response").toObject().value("error").toObject(), root})
                    if (reason.isEmpty()) reason = holder.value("message").toString();
                tally->reason = reason.isEmpty() ? t("回复无法解析", "Unreadable reply") : reason;
                verdict = "<font color=red>" + tally->reason.toHtmlEscaped() + "</font>";
            }
            // 每把密钥一行：「✅ Key-1 → 结果」；只给序号，密钥任何部分都不进日志（Agent 能读运行日志）
            server->injectLog(QString("%1 Key-%2 → %3").arg(passed ? "✅" : "❌").arg(index + 1).arg(verdict));
            if (--tally->waiting > 0) return;
            if (overlay) overlay->stop();
            server->injectLog(QString(24, QChar(0x2500))); // 一条细分隔线（─）隔开汇总
            const QString good = Theme::tone(Theme::Tone::Success).name(), bad = Theme::tone(Theme::Tone::Danger).name();
            server->injectLog(t("<b><font color='%1'>📊 测试结束！</font> <b>成功: %3</b>, <font color='%2'>失败: %4</font></b>",
                                "<b><font color='%1'>📊 Finished!</font> <b>Success: %3</b>, <font color='%2'>Failed: %4</font></b>")
                                  .arg(good, bad).arg(tally->passed).arg(tally->total - tally->passed));
            // 提示：全部通过 / 只有一把密钥时给失败原因 / 多把时给失败几把
            const qsizetype failed = tally->total - tally->passed;
            if (!toast) return;
            if (!failed) showToast(this, t("测试通过", "Test passed"));
            else showToast(this, t("测试未通过：%1", "Test failed: %1").arg(tally->total == 1 ? tally->reason
                                                                                       : t("%1/%2 把密钥失败", "%1 of %2 keys failed").arg(failed).arg(tally->total)), true);
        });
    }
}
