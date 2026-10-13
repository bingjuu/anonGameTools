#pragma once
#include <QDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QComboBox>
#include <QPushButton>
#include <QPointer>
#include "LoadingOverlay.h"
#include "MainWindow.h"
#include "Theme.h"

// 内置地址预设（地址栏下拉项）：地址不带版本段，按接口格式自动补 /v1（Gemini 为 /v1beta）；
// format 为 llm::formatKey，选中预设时接口格式随之切换；label 是下拉项悬停提示 [英文, 中文]
struct ApiPreset { const char *url; const char *format; const char *label[2]; };
inline constexpr ApiPreset kApiPresets[] = {
    {"https://api.openai.com", "chat", {"OpenAI", "OpenAI 官方"}},
    {"https://api.deepseek.com", "chat", {"DeepSeek", "DeepSeek 官方"}},
    {"https://api.x.ai", "chat", {"xAI Grok", "xAI Grok 官方"}},
    {"https://api.siliconflow.cn", "chat", {"SiliconFlow", "硅基流动"}},
    {"https://openrouter.ai/api", "chat", {"OpenRouter (aggregator)", "OpenRouter 聚合"}},
    {"https://api.anthropic.com", "anthropic", {"Anthropic Claude · Messages", "Anthropic Claude · Messages"}},
    {"https://generativelanguage.googleapis.com", "gemini", {"Google Gemini · native", "Google Gemini · 原生"}},
    {"http://localhost:11434", "chat", {"Ollama on this PC", "本机 Ollama"}},
    {"http://localhost:1234", "chat", {"LM Studio on this PC", "本机 LM Studio"}},
};

// 地址栏「+」打开：填地址、密钥、模型（可在线拉取列表）与可选名称。
// 只有地址必填（免密钥端点不发鉴权头），填好前「获取模型」「保存」不可点；写入配置与按地址记忆密钥 / 模型由调用方完成。
class ClassicPresetDialog final : public QDialog
{
public:
    // formatKey：主窗口当前接口格式，地址不是内置预设时拉取模型按它请求
    ClassicPresetDialog(MainWindow *window, int lang, const QString &formatKey)
        : QDialog(window), m_window(window), m_formatKey(formatKey), m_zh(lang == 1)
    {
        setWindowTitle(m_zh ? "添加自定义预设" : "Add custom preset");
        setMinimumWidth(440);
        auto *title = new QLabel(windowTitle(), this);
        title->setObjectName("dialogTitle");

        m_url = new QLineEdit(this);
        m_url->setObjectName("presetUrl");
        m_url->setPlaceholderText("https://api.example.com");
        m_key = new QLineEdit(this);
        m_key->setObjectName("presetKey");
        m_model = new QComboBox(this);
        m_model->setObjectName("presetModel");
        m_model->setEditable(true);
        m_model->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_fetch = new QPushButton(m_zh ? "获取模型" : "Fetch models", this);
        m_fetch->setObjectName("presetFetch");
        m_fetch->setProperty("variant", "plain");
        m_spinner = new LoadingOverlay(m_fetch);
        m_status = new QLabel(m_zh ? "填好地址后可获取模型列表" : "Enter the address to fetch the model list", this);
        m_status->setObjectName("presetStatus");
        m_status->setWordWrap(true);
        Theme::setTone(m_status, "secondary");
        m_name = new QLineEdit(this);
        m_name->setPlaceholderText(m_zh ? "可选，显示为地址的悬停提示" : "Optional, shown as the address tooltip");
        auto *cancel = new QPushButton(m_zh ? "取消" : "Cancel", this);
        auto *save = new QPushButton(m_zh ? "保存预设" : "Save preset", this);
        save->setObjectName("presetSave");
        save->setProperty("variant", "primary");
        save->setDefault(true);

        auto *modelRow = new QHBoxLayout;
        modelRow->setSpacing(8);
        modelRow->addWidget(m_model, 1);
        modelRow->addWidget(m_fetch);
        auto *form = new QFormLayout;
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setHorizontalSpacing(16);
        form->setVerticalSpacing(8);
        form->addRow(m_zh ? "API 地址" : "API address", m_url);
        form->addRow(m_zh ? "API 密钥" : "API key", m_key);
        form->addRow(m_zh ? "模型" : "Model", modelRow);
        form->addRow(QString(), m_status);
        form->addRow(m_zh ? "名称" : "Name", m_name);
        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(8);
        buttons->addStretch(1);
        buttons->addWidget(cancel);
        buttons->addWidget(save);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(24, 20, 24, 20);
        layout->setSpacing(16);
        layout->addWidget(title);
        layout->addLayout(form);
        layout->addStretch(1);
        layout->addLayout(buttons);

        const auto refresh = [this, save] { m_fetch->setEnabled(!url().isEmpty()); save->setEnabled(!url().isEmpty()); };
        connect(m_url, &QLineEdit::textChanged, this, refresh);
        refresh();
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(save, &QPushButton::clicked, this, &QDialog::accept);
        connect(m_fetch, &QPushButton::clicked, this, &ClassicPresetDialog::fetchModels);
    }

    QString url() const { return m_url->text().trimmed(); }
    QString key() const { return m_key->text().trimmed(); }
    QString model() const { return m_model->currentText().trimmed(); }
    QString name() const { return m_name->text().trimmed(); }

private:
    void fetchModels()
    {
        if (m_spinner->isBusy()) return; // 上一次拉取还没回来
        QString base = url();
        if (base.endsWith('/')) base.chop(1);
        QString format = m_formatKey;
        for (const ApiPreset &preset : kApiPresets)
            if (base == preset.url) format = preset.format;
        m_spinner->start();
        m_window->requestModelIds(llm::formatFromKey(format), base, key(), [self = QPointer<ClassicPresetDialog>(this)](QStringList ids, QString error) {
            if (!self) return; // 回复到达前对话框已关闭
            self->m_spinner->stop();
            if (error.isEmpty() && ids.isEmpty()) error = self->m_zh ? "回复里没有解析到模型" : "No models found in the reply";
            Theme::setTone(self->m_status, error.isEmpty() ? "secondary" : "danger");
            if (!error.isEmpty()) { self->m_status->setText(error); return; }
            self->m_model->clear();
            self->m_model->addItems(ids);
            self->m_status->setText(QString(self->m_zh ? "已获取 %1 个模型" : "Fetched %1 models").arg(ids.size()));
            self->m_model->setFocus();
        });
    }

    MainWindow *m_window = nullptr;
    QString m_formatKey;
    bool m_zh;
    QLineEdit *m_url = nullptr, *m_key = nullptr, *m_name = nullptr;
    QComboBox *m_model = nullptr;
    QPushButton *m_fetch = nullptr;
    LoadingOverlay *m_spinner = nullptr;
    QLabel *m_status = nullptr;
};
