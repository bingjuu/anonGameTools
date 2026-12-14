// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "ui_kit/LocalModelPanel.h"

#include "ui_kit/CardGroup.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/LoadingOverlay.h"
#include "ui_kit/SettingSpec.h"
#include "ui_kit/SwitchCheckBox.h"
#include "ui_kit/Theme.h"

#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace agt::uikit {

LocalModelPanel::LocalModelPanel(LocalModelPanelMode mode, QWidget *parent)
    : QWidget(parent)
    , m_mode(mode)
    , m_lang(I18nManager::instance().language())
{
    const bool isVlm = (m_mode == LocalModelPanelMode::Vlm);
    auto makePlain = [this](QPushButton *&btn, const char *objName) {
        btn = new QPushButton(this);
        btn->setObjectName(QString::fromLatin1(objName));
        btn->setProperty("variant", QStringLiteral("plain"));
        return btn;
    };

    m_lblStatus = new QLabel(this);
    m_lblModelFile = new QLabel(this);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setObjectName(isVlm ? QStringLiteral("localVlmStatusLabel") : QStringLiteral("localModelStatusLabel"));
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    makePlain(m_actionBtn, isVlm ? "localVlmActionBtn" : "localModelActionBtn");
    connect(m_actionBtn, &QPushButton::clicked, this, &LocalModelPanel::actionClicked);

    auto *statusRow = new QWidget(this);
    statusRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *statusLayout = new QHBoxLayout(statusRow);
    statusLayout->setContentsMargins(QMargins());
    statusLayout->setSpacing(5);
    statusLayout->addWidget(m_statusLabel, 1);
    statusLayout->addWidget(m_actionBtn, 0);

    if (!isVlm) {
        makePlain(m_testBtn, "localModelTestBtn");
        m_testBtn->setProperty("flushRight", true);
        m_testBtn->setEnabled(false);
        m_testOverlay = new LoadingOverlay(m_testBtn);
        connect(m_testBtn, &QPushButton::clicked, this, &LocalModelPanel::testClicked);
        statusLayout->addWidget(m_testBtn, 0);
    } else {
        m_actionBtn->setProperty("flushRight", true);
    }

    m_modelCombo = new QComboBox(this);
    m_modelCombo->setObjectName(isVlm ? QStringLiteral("localVlmModelCombo") : QStringLiteral("localModelCombo"));
    m_modelCombo->setEditable(false);
    m_modelCombo->setMinimumHeight(28);
    m_modelCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_modelCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_modelCombo->setMinimumWidth(100);
    connect(m_modelCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        m_modelCombo->setToolTip(m_modelCombo->currentData(Qt::ToolTipRole).toString());
        emit modelSelected(m_modelCombo->currentData().toString());
    });

    makePlain(m_refreshBtn, isVlm ? "localVlmRefreshBtn" : "localModelRefreshBtn");
    connect(m_refreshBtn, &QPushButton::clicked, this, &LocalModelPanel::refreshClicked);
    makePlain(m_openDirBtn, isVlm ? "localVlmOpenDirBtn" : "localModelOpenDirBtn");
    m_openDirBtn->setProperty("flushRight", true);
    connect(m_openDirBtn, &QPushButton::clicked, this, &LocalModelPanel::openDirClicked);

    auto *fileRow = new QWidget(this);
    fileRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *fileLayout = new QHBoxLayout(fileRow);
    fileLayout->setContentsMargins(QMargins());
    fileLayout->setSpacing(5);
    fileLayout->addWidget(m_modelCombo, 1);
    fileLayout->addWidget(m_refreshBtn, 0);
    fileLayout->addWidget(m_openDirBtn, 0);

    m_rows.append(cards::makeRow(m_lblStatus, statusRow));
    m_rows.append(cards::makeRow(m_lblModelFile, fileRow));

    if (!isVlm) {
        m_lblPort = new QLabel(this);
        m_portSpin = new QSpinBox(this);
        m_portSpin->setObjectName(QStringLiteral("localModelPortSpin"));
        m_portSpin->setRange(1, 65535);
        m_portSpin->setValue(8080);
        configureNumberField(m_portSpin);
        connect(m_portSpin, &QSpinBox::valueChanged, this, &LocalModelPanel::portChanged);
        connect(m_portSpin, &QSpinBox::valueChanged, this, [this](int) { emit configChanged(); });

        m_gpuSwitch = new SwitchCheckBox(this);
        m_gpuSwitch->setObjectName(QStringLiteral("localModelGpuSwitch"));
        m_gpuSwitch->setChecked(true);
        connect(m_gpuSwitch, &SwitchCheckBox::toggled, this, [this](bool) { emit configChanged(); });

        m_autoStartSwitch = new SwitchCheckBox(this);
        m_autoStartSwitch->setObjectName(QStringLiteral("localModelAutoStartSwitch"));
        m_autoStartSwitch->setChecked(true);
        connect(m_autoStartSwitch, &SwitchCheckBox::toggled, this, [this](bool) { emit configChanged(); });

        m_rows.append(cards::makeRow(m_lblPort, m_portSpin));
        m_rows.append(cards::makeRow(nullptr, m_gpuSwitch));
        m_rows.append(cards::makeRow(nullptr, m_autoStartSwitch));

        auto *layout = new QVBoxLayout(this);
        cards::addRows(layout, m_rows);
        layout->setContentsMargins(0, 0, 0, 0);
    } else {
        m_lblWorkshop = new QLabel(this);
        m_lblWorkshop->setWordWrap(true);
        makePlain(m_workshopBtn, "settingsOpenWorkshopBtn");
        m_workshopBtn->setProperty("flushRight", true);
        connect(m_workshopBtn, &QPushButton::clicked, this, &LocalModelPanel::workshopClicked);
        m_rows.append(cards::makeRow(m_lblWorkshop, m_workshopBtn));

        auto *layout = new QVBoxLayout(this);
        cards::addRows(layout, m_rows);
        layout->setContentsMargins(0, 0, 0, 0);
    }

    refreshLanguageTexts();
    refreshStateUi();
}

QString LocalModelPanel::selectedModelFileName() const
{
    return m_modelCombo ? m_modelCombo->currentData().toString() : QString();
}

void LocalModelPanel::setModels(const QList<LocalModelEntryView> &entries, const QString &preferredFileName)
{
    m_entries = entries;
    rebuildComboItems(preferredFileName);
}

void LocalModelPanel::setState(const LocalModelPanelState &state)
{
    m_state = state;
    refreshStateUi();
}

void LocalModelPanel::setLanguage(int lang)
{
    m_lang = (lang == 0) ? 0 : 1;
    refreshLanguageTexts();
    rebuildComboItems(selectedModelFileName());
    refreshStateUi();
}

void LocalModelPanel::changeEvent(QEvent *event)
{
    if (event && event->type() == QEvent::LanguageChange) {
        const int target = I18nManager::instance().language();
        if (m_lang != target) {
            setLanguage(target);
        }
    }
    QWidget::changeEvent(event);
}

void LocalModelPanel::rebuildComboItems(const QString &preferredFileName)
{
    if (!m_modelCombo) return;
    const QString wanted = !preferredFileName.isEmpty()
                               ? preferredFileName
                               : m_modelCombo->currentData().toString();
    {
        const QSignalBlocker quiet(m_modelCombo);
        m_modelCombo->clear();
        int targetIndex = 0;
        for (int i = 0; i < m_entries.size(); ++i) {
            const auto &e = m_entries[i];
            const QString label = (e.isBuiltIn && !e.installed)
                                      ? e.displayName + I18nManager::text(m_lang, "（未下载）", " (not downloaded)")
                                      : e.displayName;
            m_modelCombo->addItem(label, e.fileName);
            m_modelCombo->setItemData(i, m_lang == 1 ? e.descZh : e.descEn, Qt::ToolTipRole);
            if (!wanted.isEmpty() && e.fileName.compare(wanted, Qt::CaseInsensitive) == 0) {
                targetIndex = i;
            }
        }
        if (m_modelCombo->count() > 0) {
            m_modelCombo->setCurrentIndex(targetIndex);
        }
    }
    m_modelCombo->setToolTip(m_modelCombo->currentData(Qt::ToolTipRole).toString());
}

void LocalModelPanel::refreshLanguageTexts()
{
    const auto tr = [this](const char *zh, const char *en) { return I18nManager::text(m_lang, zh, en); };
    const bool isVlm = (m_mode == LocalModelPanelMode::Vlm);

    if (m_lblStatus) {
        m_lblStatus->setText(isVlm ? tr("视觉模型状态", "Vision model status") : tr("模型状态", "Model status"));
    }
    if (m_lblModelFile) {
        m_lblModelFile->setText(isVlm ? tr("视觉小模型", "Vision model") : tr("模型", "Model"));
        m_lblModelFile->setToolTip(isVlm
            ? tr("选择内置视觉小模型，或将配对的视觉 .gguf 与 mmproj .gguf 放入 models 目录后点「刷新」。",
                 "Pick a built-in VLM preset or place paired vision + mmproj .gguf files into models/ and click Refresh.")
            : tr("选择内置预设模型，或将其他 .gguf 放入程序目录下的 models 文件夹后点「刷新」。",
                 "Pick a built-in preset or drop another .gguf file into the models folder next to the app and click Refresh."));
    }
    if (m_refreshBtn) {
        m_refreshBtn->setText(tr("刷新", "Refresh"));
        m_refreshBtn->setToolTip(isVlm
            ? tr("重新扫描 models 目录中的视觉模型文件", "Rescan the models folder for vision model files")
            : tr("重新扫描 models 目录中的本地 .gguf 模型文件", "Rescan the models folder for local .gguf model files"));
    }
    if (m_openDirBtn) {
        m_openDirBtn->setText(tr("打开目录", "Open folder"));
        m_openDirBtn->setToolTip(isVlm
            ? tr("打开程序目录下的 models 文件夹（可放入自定义视觉模型与 mmproj）",
                 "Open the models folder next to the app (place custom VLM + mmproj models here)")
            : tr("打开程序目录下的 models 文件夹（可直接放入自定义 .gguf 模型）",
                 "Open the models folder next to the app (drop custom .gguf models here)"));
    }
    if (m_testBtn) {
        m_testBtn->setText(tr("测试", "Test"));
    }
    if (m_lblPort && m_portSpin) {
        m_lblPort->setText(tr("本地端口", "Local port"));
        const QString tip = tr("本地模型（llama-server）在本机监听的端口。模型运行中不可修改。",
                               "Local port that llama-server listens on. Disabled while the model is running.");
        m_lblPort->setToolTip(tip);
        m_portSpin->setToolTip(tip);
    }
    if (m_gpuSwitch) {
        m_gpuSwitch->setText(tr("GPU 加速", "GPU acceleration"));
        m_gpuSwitch->setToolTip(tr("使用 Vulkan 通用显卡加速（兼容 NVIDIA / AMD / Intel 显卡）；若显卡不可用或显存不足，将自动回退到 CPU 运行。",
                                   "Accelerate inference with Vulkan GPU support (NVIDIA / AMD / Intel); automatically falls back to CPU if unavailable or out of VRAM."));
    }
    if (m_autoStartSwitch) {
        m_autoStartSwitch->setText(tr("启动游戏时自动启动", "Auto-start on game launch"));
        m_autoStartSwitch->setToolTip(tr("仅在本次启动勾选 XUAT、开启翻译且接口来源为本地模型时生效；模型已就绪但尚未运行时将在启动游戏前自动拉起。",
                                         "Only applies when XUAT and translation are enabled and Local model is selected; automatically starts the ready model before launching the game."));
    }
    if (m_lblWorkshop && m_workshopBtn) {
        m_lblWorkshop->setText(tr("离线与图片翻译工坊", "Offline & image workshop"));
        const QString tip = tr("打开离线文本提取与图片翻译工坊；未加载游戏时可直接选择自定义图片目录。",
                               "Open the offline text & image translation workshop; pick any folder directly when no game is loaded.");
        m_lblWorkshop->setToolTip(tip);
        m_workshopBtn->setText(tr("打开离线 / 图片翻译工坊…", "Open Offline & Image Workshop..."));
        m_workshopBtn->setToolTip(tip);
    }
}

void LocalModelPanel::refreshStateUi()
{
    if (!m_statusLabel || !m_actionBtn) return;

    const auto tr = [this](const char *zh, const char *en) { return I18nManager::text(m_lang, zh, en); };
    const bool isVlm = (m_mode == LocalModelPanelMode::Vlm);
    const bool readyToStart = m_state.runtimeReady && m_state.modelReady;

    if (m_portSpin) {
        const bool busyProcess = m_state.state == LocalModelRuntimeState::Starting
                                 || m_state.state == LocalModelRuntimeState::Running
                                 || m_state.state == LocalModelRuntimeState::Stopping;
        m_portSpin->setEnabled(!busyProcess);
    }
    if (m_testBtn) {
        m_testBtn->setEnabled(m_state.state == LocalModelRuntimeState::Running);
    }

    QString statusText;
    const char *tone = "secondary";
    QString btnText;
    bool btnEnabled = true;

    switch (m_state.state) {
    case LocalModelRuntimeState::Downloading: {
        QString stageText;
        if (m_state.downloadStage == QLatin1String("runtime")) {
            stageText = tr("下载推理引擎中", "Downloading runtime");
        } else if (isVlm && m_state.downloadStage == QLatin1String("mmproj")) {
            stageText = tr("下载视觉投影器中", "Downloading vision projector");
        } else {
            stageText = isVlm ? tr("下载视觉模型中", "Downloading vision model")
                              : tr("下载模型中", "Downloading model");
        }
        if (m_state.downloadTotal > 0) {
            const int pct = qBound(0, int((m_state.downloadReceived * 100) / m_state.downloadTotal), 100);
            statusText = QStringLiteral("%1 %2% (%3 / %4)")
                             .arg(stageText)
                             .arg(pct)
                             .arg(formatByteSize(m_state.downloadReceived), formatByteSize(m_state.downloadTotal));
        } else if (m_state.downloadReceived > 0) {
            statusText = QStringLiteral("%1 (%2)").arg(stageText, formatByteSize(m_state.downloadReceived));
        } else {
            const QString &detail = (m_lang == 1) ? m_state.statusDetailZh : m_state.statusDetailEn;
            statusText = detail.isEmpty() ? stageText + QStringLiteral("…") : detail;
        }
        tone = "secondary";
        btnText = tr("取消下载", "Cancel download");
        break;
    }
    case LocalModelRuntimeState::Starting: {
        const QString &detail = (m_lang == 1) ? m_state.statusDetailZh : m_state.statusDetailEn;
        statusText = detail.isEmpty()
                         ? (isVlm ? tr("正在加载视觉模型…", "Loading vision model…")
                                  : tr("正在加载模型…", "Loading model…"))
                         : detail;
        tone = "secondary";
        btnText = tr("取消", "Cancel");
        break;
    }
    case LocalModelRuntimeState::Running: {
        QString backendTag = QStringLiteral("CPU");
        if (m_state.backend == LocalModelBackendKind::Gpu) {
            backendTag = QStringLiteral("GPU");
        } else if (m_state.backend == LocalModelBackendKind::CpuFallback) {
            backendTag = tr("CPU 回退", "CPU fallback");
        }
        statusText = tr("运行中 · 127.0.0.1:%1 (%2)", "Running · 127.0.0.1:%1 (%2)")
                         .arg(m_state.activePort)
                         .arg(backendTag);
        tone = "success";
        btnText = isVlm ? tr("停止", "Stop") : tr("停止模型", "Stop model");
        break;
    }
    case LocalModelRuntimeState::Stopping:
        statusText = isVlm ? tr("正在停止视觉模型…", "Stopping vision model…")
                           : tr("正在停止模型…", "Stopping model…");
        tone = "secondary";
        btnText = tr("停止中…", "Stopping…");
        btnEnabled = false;
        break;
    case LocalModelRuntimeState::Error: {
        const QString &detail = (m_lang == 1) ? m_state.lastErrorZh : m_state.lastErrorEn;
        statusText = detail.isEmpty()
                         ? (isVlm ? tr("本地视觉模型出错", "Local vision model error")
                                  : tr("本地模型出错", "Local model error"))
                         : detail;
        tone = "danger";
        btnText = (readyToStart || (!m_state.isBuiltInSelected && !m_state.modelReady))
                      ? (isVlm ? tr("启动", "Start") : tr("启动模型", "Start model"))
                      : tr("下载并启动", "Download & start");
        break;
    }
    case LocalModelRuntimeState::Stopped:
        if (!m_state.isBuiltInSelected && !m_state.modelReady) {
            statusText = isVlm ? tr("未在 models 目录找到配对视觉模型", "Paired vision model not found in models/")
                               : tr("未在 models 目录找到模型文件", "Model file not found in models/");
            tone = "danger";
            btnText = isVlm ? tr("启动", "Start") : tr("启动模型", "Start model");
        } else if (readyToStart) {
            statusText = tr("已就绪（未启动）", "Ready (stopped)");
            tone = "secondary";
            btnText = isVlm ? tr("启动", "Start") : tr("启动模型", "Start model");
        } else {
            statusText = tr("未下载（首次启动将自动下载）", "Not downloaded (will download on first start)");
            tone = "secondary";
            btnText = tr("下载并启动", "Download & start");
        }
        break;
    }

    m_statusLabel->setText(statusText);
    if (m_statusLabel->property("tone").toString() != QLatin1String(tone)) {
        Theme::setTone(m_statusLabel, tone);
    }
    m_actionBtn->setText(btnText);
    m_actionBtn->setEnabled(btnEnabled);
}

QString LocalModelPanel::formatByteSize(qint64 bytes)
{
    if (bytes < 0) return QStringLiteral("?");
    const double gb = double(bytes) / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 1.0) return QStringLiteral("%1 GB").arg(gb, 0, 'f', 1);
    const double mb = double(bytes) / (1024.0 * 1024.0);
    if (mb >= 1.0) return QStringLiteral("%1 MB").arg(mb, 0, 'f', 1);
    const double kb = double(bytes) / 1024.0;
    if (kb >= 1.0) return QStringLiteral("%1 KB").arg(kb, 0, 'f', 0);
    return QStringLiteral("%1 B").arg(bytes);
}

} // namespace agt::uikit
