#pragma once
#include <QComboBox>
#include <QDialog>
#include <QEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>
#include <functional>
#include "llm/LlmApi.h"
#include "ui_kit/DialogKit.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/LoadingOverlay.h"
#include "ui_kit/Theme.h"

// 内置地址预设（地址栏下拉项）：地址不带版本段，按接口格式自动补 /v1（Gemini 为 /v1beta）；
// format 为 llm::formatKey，选中预设时接口格式随之切换；label 是下拉项悬停提示 [英文, 中文]
struct ApiPreset { const char *url = nullptr; const char *format = nullptr; const char *label[2] = {nullptr, nullptr}; };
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
// 支持运行中 QEvent::LanguageChange 实时重译，不丢失用户输入或拉取状态。
class ClassicPresetDialog final : public QDialog
{
public:
    using ModelFetcher = std::function<void(llm::ApiFormat,
                                            const QString &,
                                            const QString &,
                                            std::function<void(QStringList, QString)>)>;

    ClassicPresetDialog(QWidget *parent, int lang, const QString &formatKey, ModelFetcher fetcher)
        : QDialog(parent), m_fetcher(std::move(fetcher)), m_formatKey(formatKey), m_lang(lang == 0 ? 0 : 1)
    {
        agt::uikit::configureDialog(this, QStringLiteral("classicPresetDialog"), QSize(), 440);
        m_title = agt::uikit::createDialogTitle(QString(), this);

        m_url = new QLineEdit(this);
        m_url->setObjectName(QStringLiteral("presetUrl"));
        m_url->setPlaceholderText(QStringLiteral("https://api.example.com"));
        m_key = new QLineEdit(this);
        m_key->setObjectName(QStringLiteral("presetKey"));
        m_model = new QComboBox(this);
        m_model->setObjectName(QStringLiteral("presetModel"));
        m_model->setEditable(true);
        m_model->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_fetch = new QPushButton(this);
        m_fetch->setObjectName(QStringLiteral("presetFetch"));
        m_fetch->setProperty("variant", QStringLiteral("plain"));
        m_spinner = new LoadingOverlay(m_fetch);
        m_status = new QLabel(this);
        m_status->setObjectName(QStringLiteral("presetStatus"));
        m_status->setWordWrap(true);
        Theme::setTone(m_status, "secondary");
        m_name = new QLineEdit(this);
        m_cancelBtn = new QPushButton(this);
        m_saveBtn = new QPushButton(this);
        m_saveBtn->setObjectName(QStringLiteral("presetSave"));
        m_saveBtn->setProperty("variant", QStringLiteral("primary"));
        m_saveBtn->setDefault(true);

        m_lblUrl = new QLabel(this);
        m_lblKey = new QLabel(this);
        m_lblModel = new QLabel(this);
        m_lblName = new QLabel(this);

        auto *modelRow = new QHBoxLayout;
        modelRow->setSpacing(8);
        modelRow->addWidget(m_model, 1);
        modelRow->addWidget(m_fetch);
        auto *form = new QFormLayout;
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setHorizontalSpacing(16);
        form->setVerticalSpacing(8);
        form->addRow(m_lblUrl, m_url);
        form->addRow(m_lblKey, m_key);
        form->addRow(m_lblModel, modelRow);
        form->addRow(QString(), m_status);
        form->addRow(m_lblName, m_name);
        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(8);
        buttons->addStretch(1);
        buttons->addWidget(m_cancelBtn);
        buttons->addWidget(m_saveBtn);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(24, 20, 24, 20);
        layout->setSpacing(16);
        layout->addWidget(m_title);
        layout->addLayout(form);
        layout->addStretch(1);
        layout->addLayout(buttons);

        const auto refresh = [this] {
            const bool hasUrl = !url().isEmpty();
            m_fetch->setEnabled(hasUrl);
            m_saveBtn->setEnabled(hasUrl);
        };
        connect(m_url, &QLineEdit::textChanged, this, refresh);
        refresh();
        connect(m_cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
        connect(m_saveBtn, &QPushButton::clicked, this, &QDialog::accept);
        connect(m_fetch, &QPushButton::clicked, this, &ClassicPresetDialog::fetchModels);

        applyLanguage(m_lang);
    }

    void applyLanguage(int lang)
    {
        m_lang = (lang == 0) ? 0 : 1;
        const auto tr = [this](const char *zh, const char *en) {
            return agt::uikit::I18nManager::text(m_lang, zh, en);
        };
        const QString titleText = tr("添加自定义预设", "Add custom preset");
        setWindowTitle(titleText);
        if (m_title) m_title->setText(titleText);
        if (m_lblUrl) m_lblUrl->setText(tr("API 地址", "API address"));
        if (m_lblKey) m_lblKey->setText(tr("API 密钥", "API key"));
        if (m_lblModel) m_lblModel->setText(tr("模型", "Model"));
        if (m_lblName) m_lblName->setText(tr("名称", "Name"));
        if (m_fetch) m_fetch->setText(tr("获取模型", "Fetch models"));
        if (m_name) m_name->setPlaceholderText(tr("可选，显示为地址的悬停提示", "Optional, shown as the address tooltip"));
        if (m_cancelBtn) m_cancelBtn->setText(tr("取消", "Cancel"));
        if (m_saveBtn) m_saveBtn->setText(tr("保存预设", "Save preset"));
        refreshStatusText();
    }

    QString url() const { return m_url->text().trimmed(); }
    QString key() const { return m_key->text().trimmed(); }
    QString model() const { return m_model->currentText().trimmed(); }
    QString name() const { return m_name->text().trimmed(); }

protected:
    void changeEvent(QEvent *event) override
    {
        if (event && event->type() == QEvent::LanguageChange) {
            const int target = agt::uikit::I18nManager::instance().language();
            if (m_lang != target) {
                applyLanguage(target);
            }
        }
        QDialog::changeEvent(event);
    }

private:
    enum class StatusKind { Hint, FetchedCount, NoModels, CustomError };

    void refreshStatusText()
    {
        if (!m_status) return;
        const auto tr = [this](const char *zh, const char *en) {
            return agt::uikit::I18nManager::text(m_lang, zh, en);
        };
        switch (m_statusKind) {
        case StatusKind::Hint:
            Theme::setTone(m_status, "secondary");
            m_status->setText(tr("填好地址后可获取模型列表", "Enter the address to fetch the model list"));
            break;
        case StatusKind::FetchedCount:
            Theme::setTone(m_status, "secondary");
            m_status->setText(tr("已获取 %1 个模型", "Fetched %1 models").arg(m_fetchedCount));
            break;
        case StatusKind::NoModels:
            Theme::setTone(m_status, "danger");
            m_status->setText(tr("回复里没有解析到模型", "No models found in the reply"));
            break;
        case StatusKind::CustomError:
            Theme::setTone(m_status, "danger");
            m_status->setText(m_customError);
            break;
        }
    }

    void fetchModels()
    {
        if (m_spinner->isBusy()) return;
        QString base = url();
        if (base.endsWith('/')) base.chop(1);
        QString format = m_formatKey;
        for (const ApiPreset &preset : kApiPresets) {
            if (base == preset.url) format = preset.format;
        }
        if (!m_fetcher) return;
        m_spinner->start();
        m_fetcher(llm::formatFromKey(format), base, key(), [self = QPointer<ClassicPresetDialog>(this)](QStringList ids, QString error) {
            if (!self) return;
            self->m_spinner->stop();
            if (!error.isEmpty()) {
                self->m_statusKind = StatusKind::CustomError;
                self->m_customError = error;
                self->refreshStatusText();
                return;
            }
            if (ids.isEmpty()) {
                self->m_statusKind = StatusKind::NoModels;
                self->refreshStatusText();
                return;
            }
            self->m_model->clear();
            self->m_model->addItems(ids);
            self->m_fetchedCount = ids.size();
            self->m_statusKind = StatusKind::FetchedCount;
            self->refreshStatusText();
            self->m_model->setFocus();
        });
    }

    ModelFetcher m_fetcher;
    QString m_formatKey;
    int m_lang = 1;
    StatusKind m_statusKind = StatusKind::Hint;
    qsizetype m_fetchedCount = 0;
    QString m_customError;
    QLabel *m_title = nullptr;
    QLabel *m_lblUrl = nullptr;
    QLabel *m_lblKey = nullptr;
    QLabel *m_lblModel = nullptr;
    QLabel *m_lblName = nullptr;
    QLineEdit *m_url = nullptr;
    QLineEdit *m_key = nullptr;
    QLineEdit *m_name = nullptr;
    QComboBox *m_model = nullptr;
    QPushButton *m_fetch = nullptr;
    QPushButton *m_cancelBtn = nullptr;
    QPushButton *m_saveBtn = nullptr;
    LoadingOverlay *m_spinner = nullptr;
    QLabel *m_status = nullptr;
};
