#include "app_ui/MainWindow.h"
#include "app_ui/SettingsPage.h"
#include "detail/MainWindowInternal.h"
#include "foundation/LogManager.h"
#include "ui_kit/LocalModelPanel.h"
#include "ui_kit/SwitchCheckBox.h"
#include "ui_kit/Theme.h"
#include "ui_kit/ThemeOverlays.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QUrl>
#include <memory>
#include <optional>

using namespace mainwindow_detail;

namespace {

agt::uikit::LocalModelRuntimeState mapState(LocalModelServer::State s)
{
    using S = LocalModelServer::State;
    using V = agt::uikit::LocalModelRuntimeState;
    switch (s) {
    case S::Stopped: return V::Stopped;
    case S::Downloading: return V::Downloading;
    case S::Starting: return V::Starting;
    case S::Running: return V::Running;
    case S::Stopping: return V::Stopping;
    case S::Error: return V::Error;
    }
    return V::Stopped;
}

agt::uikit::LocalModelBackendKind mapBackend(LocalModelServer::Backend b)
{
    using B = LocalModelServer::Backend;
    using V = agt::uikit::LocalModelBackendKind;
    switch (b) {
    case B::None: return V::None;
    case B::Gpu: return V::Gpu;
    case B::Cpu: return V::Cpu;
    case B::CpuFallback: return V::CpuFallback;
    }
    return V::None;
}

QList<agt::uikit::LocalModelEntryView> mapEntries(const QList<LocalModelServer::ModelEntry> &entries)
{
    QList<agt::uikit::LocalModelEntryView> out;
    out.reserve(entries.size());
    for (const auto &e : entries) {
        out.push_back({e.fileName, e.displayName, e.descZh, e.descEn, e.isBuiltIn, e.installed});
    }
    return out;
}

} // namespace

void MainWindow::wireLocalModelSignals()
{
    connect(m_localModel, &LocalModelServer::logLine, this, [](const QString &line) {
        LogManager::instance().addLog(line.toHtmlEscaped());
    });
    connect(m_localModel, &LocalModelServer::stateChanged, this,
            [this](LocalModelServer::State state, const QString &detailZh, const QString &detailEn) {
                m_localStatusDetailZh = detailZh;
                m_localStatusDetailEn = detailEn;
                if (state != LocalModelServer::State::Downloading) {
                    m_localDownloadStage.clear();
                    m_localDownloadReceived = 0;
                    m_localDownloadTotal = -1;
                }
                if (state == LocalModelServer::State::Starting || state == LocalModelServer::State::Running
                    || state == LocalModelServer::State::Error) {
                    refreshLocalModelList();
                }
                refreshLocalModelUi();
            });
    connect(m_localModel, &LocalModelServer::downloadProgress, this,
            [this](const QString &stage, qint64 received, qint64 total) {
                m_localDownloadStage = stage;
                m_localDownloadReceived = received;
                m_localDownloadTotal = total;
                refreshLocalModelUi();
            });

    connect(m_localVlmModel, &LocalModelServer::logLine, this, [](const QString &line) {
        LogManager::instance().addLog(line.toHtmlEscaped());
    });
    connect(m_localVlmModel, &LocalModelServer::stateChanged, this,
            [this](LocalModelServer::State state, const QString &detailZh, const QString &detailEn) {
                m_vlmStatusDetailZh = detailZh;
                m_vlmStatusDetailEn = detailEn;
                if (state != LocalModelServer::State::Downloading) {
                    m_vlmDownloadStage.clear();
                    m_vlmDownloadReceived = 0;
                    m_vlmDownloadTotal = -1;
                }
                if (state == LocalModelServer::State::Starting || state == LocalModelServer::State::Running
                    || state == LocalModelServer::State::Error) {
                    refreshVlmModelList();
                }
                refreshVlmModelUi();
            });
    connect(m_localVlmModel, &LocalModelServer::downloadProgress, this,
            [this](const QString &stage, qint64 received, qint64 total) {
                m_vlmDownloadStage = stage;
                m_vlmDownloadReceived = received;
                m_vlmDownloadTotal = total;
                refreshVlmModelUi();
            });
}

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
    if (!m_settingsPage) return;
    m_settingsPage->updateTranslationSourceUi();
    refreshLocalModelUi();
}

void MainWindow::refreshLocalModelList(const QString &preferredFileName)
{
    if (!m_localModel || !m_settingsPage || !m_settingsPage->localLlmPanel()) return;
    auto *panel = m_settingsPage->localLlmPanel();
    const QString wantedRaw = !preferredFileName.isEmpty() ? preferredFileName : panel->selectedModelFileName();
    panel->setModels(mapEntries(m_localModel->listModels()), LocalModelServer::normalizeModelFileName(wantedRaw));
}

void MainWindow::refreshLocalModelUi()
{
    if (!m_localModel || !m_settingsPage || !m_settingsPage->localLlmPanel()) return;
    auto *panel = m_settingsPage->localLlmPanel();

    AppConfig cfg;
    cfg.local_model_path = LocalModelServer::normalizeModelFileName(panel->selectedModelFileName());
    cfg.local_model_port = panel->portSpin()->value();
    cfg.local_model_gpu = panel->gpuSwitch()->isChecked();
    cfg.local_model_auto_start = panel->autoStartSwitch()->isChecked();

    agt::uikit::LocalModelPanelState st;
    st.state = mapState(m_localModel->state());
    st.backend = mapBackend(m_localModel->activeBackend());
    st.activePort = m_localModel->activePort();
    st.isBuiltInSelected = LocalModelServer::findBuiltInModel(cfg.local_model_path) != nullptr;
    st.runtimeReady = m_localModel->isRuntimeReady();
    st.modelReady = m_localModel->isModelReady(cfg);
    st.statusDetailZh = m_localStatusDetailZh;
    st.statusDetailEn = m_localStatusDetailEn;
    st.lastErrorZh = m_localModel->lastErrorZh();
    st.lastErrorEn = m_localModel->lastErrorEn();
    st.downloadStage = m_localDownloadStage;
    st.downloadReceived = m_localDownloadReceived;
    st.downloadTotal = m_localDownloadTotal;
    panel->setState(st);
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

void MainWindow::onLocalModelSelected(const QString &fileName)
{
    if (m_localModel) m_localModel->clearErrorIfStopped();
    const AppConfig cfg = getUiConfig();
    ConfigManager::saveConfig(cfg);
    if (m_isServerRunning && server) server->updateConfig(cfg);
    refreshLocalModelUi();
    if (m_localModel && m_localModel->isRunning()) {
        const QString selected = LocalModelServer::normalizeModelFileName(fileName);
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

void MainWindow::refreshVlmModelList(const QString &preferredFileName)
{
    if (!m_localVlmModel || !m_settingsPage || !m_settingsPage->localVlmPanel()) return;
    auto *panel = m_settingsPage->localVlmPanel();
    const QString wantedRaw = !preferredFileName.isEmpty() ? preferredFileName : panel->selectedModelFileName();
    panel->setModels(mapEntries(m_localVlmModel->listVlmModels()), LocalModelServer::normalizeVlmModelFileName(wantedRaw));
}

void MainWindow::refreshVlmModelUi()
{
    if (!m_localVlmModel || !m_settingsPage || !m_settingsPage->localVlmPanel()) return;
    auto *panel = m_settingsPage->localVlmPanel();
    auto *llmPanel = m_settingsPage->localLlmPanel();

    AppConfig vlmCfg;
    vlmCfg.local_model_path = LocalModelServer::normalizeVlmModelFileName(panel->selectedModelFileName());
    vlmCfg.local_model_port = (llmPanel && llmPanel->portSpin()) ? llmPanel->portSpin()->value() : 8080;
    vlmCfg.local_model_gpu = (llmPanel && llmPanel->gpuSwitch()) ? llmPanel->gpuSwitch()->isChecked() : true;

    agt::uikit::LocalModelPanelState st;
    st.state = mapState(m_localVlmModel->state());
    st.backend = mapBackend(m_localVlmModel->activeBackend());
    st.activePort = m_localVlmModel->activePort();
    st.isBuiltInSelected = LocalModelServer::findBuiltInVlmModel(vlmCfg.local_model_path) != nullptr;
    st.runtimeReady = m_localVlmModel->isRuntimeReady();
    st.modelReady = m_localVlmModel->isModelReady(vlmCfg);
    st.statusDetailZh = m_vlmStatusDetailZh;
    st.statusDetailEn = m_vlmStatusDetailEn;
    st.lastErrorZh = m_localVlmModel->lastErrorZh();
    st.lastErrorEn = m_localVlmModel->lastErrorEn();
    st.downloadStage = m_vlmDownloadStage;
    st.downloadReceived = m_vlmDownloadReceived;
    st.downloadTotal = m_vlmDownloadTotal;
    panel->setState(st);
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

void MainWindow::onVlmModelSelected(const QString &fileName)
{
    if (m_localVlmModel) m_localVlmModel->clearErrorIfStopped();
    const AppConfig cfg = getUiConfig();
    ConfigManager::saveConfig(cfg);
    refreshVlmModelUi();
    if (m_localVlmModel && m_localVlmModel->isRunning()) {
        const QString selected = LocalModelServer::normalizeVlmModelFileName(fileName);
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

void MainWindow::fetchModelList(llm::ApiFormat format, const QString &address, const QString &keysCsv,
                                QComboBox *target, LoadingOverlay *overlay)
{
    // Wave 0B Batch 2 Minor #2: register redaction secrets eagerly BEFORE any network request or log line.
    syncLogRedactionSecrets(keysCsv);
    const QString base = addressKey(address);
    if (overlay->isBusy()) return;
    if (base.isEmpty()) {
        showToast(this, t("请先填写接口地址", "Enter the endpoint address first"), true);
        return;
    }
    overlay->start();
    server->injectLog(t("🔍 正在获取模型列表…", "🔍 Fetching the model list…"));
    const QString firstKey = keysCsv.section(',', 0, 0).trimmed();
    requestModelIds(format, base, firstKey, [this, target, overlay](QStringList ids, QString error) {
        overlay->stop();
        if (error.isEmpty() && ids.isEmpty()) error = t("回复里没有可用的模型列表", "The reply has no usable model list");
        if (!error.isEmpty()) {
            server->injectLog(QStringLiteral("❌ ") + error);
            showToast(this, t("拉取列表失败：%1", "Couldn't list models: %1").arg(error), true);
            return;
        }
        {
            const QSignalBlocker quiet(target);
            const QString current = target->currentText();
            target->clear();
            target->addItems(ids);
            if (const int row = target->findText(current); row >= 0) target->setCurrentIndex(row);
            else target->setEditText(current);
        }
        target->setFocus();
        server->injectLog(t("✅ 拿到 %1 个模型", "✅ Got %1 models").arg(ids.size()));
        showToast(this, t("已拉取 %1 个模型", "Got %1 models").arg(ids.size()));
    });
}

void MainWindow::requestModelIds(llm::ApiFormat format, const QString &base, const QString &key,
                                 std::function<void(QStringList, QString error)> done)
{
    syncLogRedactionSecrets(key);
    QNetworkRequest request(llm::listUrl(format, base));
    request.setTransferTimeout(10'000);
    llm::applyAuth(format, request, key);
    QNetworkReply *reply = m_network.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, format, done = std::move(done)] {
        reply->deleteLater();
        if (reply->error() == QNetworkReply::NoError) done(llm::parseModelIds(format, reply->readAll()), QString());
        else done({}, llm::httpErrorText(replyStatus(reply), m_currentLang));
    });
}

void MainWindow::testCurrentEndpoint()
{
    const AppConfig config = getUiConfig();
    const auto ep = TranslationServer::effectiveEndpoint(config);
    if (ep.isBuiltInLocal) {
        if (!m_localModel || !m_localModel->isRunning()) {
            showToast(this, t("本地模型尚未启动，请先点击「启动模型」",
                              "Local model is not running; click Start model first"),
                      true);
            return;
        }
        testModelEndpoint(ep.format, ep.apiAddress, m_localModel ? m_localModel->runtimeApiKey() : QString(),
                          ep.modelName, m_settingsPage->localLlmPanel()->testOverlay(), true);
        return;
    }
    testModelEndpoint(ep.format, ep.apiAddress, m_settingsPage->apiKeyEdit()->text(), ep.modelName,
                      m_settingsPage->testLoadingOverlay(), true);
}

void MainWindow::testModelEndpoint(llm::ApiFormat format, const QString &address, const QString &keysCsv,
                                   const QString &model, LoadingOverlay *overlay, bool toast)
{
    // Wave 0B Batch 2 Minor #2: register redaction secrets eagerly BEFORE any network request or log line.
    syncLogRedactionSecrets(keysCsv);
    if (overlay && overlay->isBusy()) return;
    if (addressKey(address).isEmpty()) {
        if (toast) showToast(this, t("请先填写接口地址", "Enter the endpoint address first"), true);
        return;
    }
    server->injectLog(t("🔌 测试连接：%1", "🔌 Testing connection: %1").arg((address + QStringLiteral(" · ") + model).toHtmlEscaped()));
    QStringList keys = keysCsv.split(',', Qt::SkipEmptyParts);
    if (keys.isEmpty()) keys << QString();
    if (overlay) overlay->start();

    const bool stream = m_settingsPage->streamSwitch()->isChecked();
    const QUrl url = llm::endpointUrl(format, address, model, stream);
    QJsonObject body = llm::buildBody(format, model, QString(),
                                      QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                                             {QStringLiteral("content"), QStringLiteral("Hi")}}},
                                      {}, std::nullopt, stream);
    switch (format) {
    case llm::ApiFormat::Responses: body[QStringLiteral("max_output_tokens")] = 16; break;
    case llm::ApiFormat::Gemini: body[QStringLiteral("generationConfig")] = QJsonObject{{QStringLiteral("maxOutputTokens"), 16}}; break;
    case llm::ApiFormat::Chat: body[QStringLiteral("max_tokens")] = 5; break;
    default: body[QStringLiteral("max_tokens")] = 16; break;
    }
    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);

    struct Tally {
        qsizetype total, waiting, passed;
        QString reason;
    };
    const auto tally = std::make_shared<Tally>(Tally{keys.size(), keys.size(), 0, QString()});
    const QString dangerHex = Theme::tone(Theme::Tone::Danger).name();
    for (qsizetype index = 0; index < keys.size(); ++index) {
        const QString key = keys[index].trimmed();
        QNetworkRequest request(url);
        request.setTransferTimeout(10'000);
        llm::applyAuth(format, request, key);
        QNetworkReply *reply = m_network.post(request, payload);
        connect(reply, &QNetworkReply::finished, this, [this, reply, format, tally, overlay, index, toast, dangerHex] {
            reply->deleteLater();
            llm::SseAccumulator accumulator(format);
            accumulator.setEventStream(reply->header(QNetworkRequest::ContentTypeHeader).toString().contains(QStringLiteral("text/event-stream"), Qt::CaseInsensitive));
            accumulator.feed(reply->readAll());
            const QByteArray answer = accumulator.finish();
            const llm::Result parsed = llm::parse(format, answer);
            const bool passed = reply->error() == QNetworkReply::NoError && parsed.ok;
            QString verdict;
            if (passed) {
                ++tally->passed;
                verdict = t("测试通过", "PASS") + (parsed.text.isEmpty() ? QString() : QStringLiteral(" · ") + parsed.text.toHtmlEscaped());
            } else if (reply->error() != QNetworkReply::NoError) {
                tally->reason = llm::httpErrorText(replyStatus(reply), m_currentLang);
                verdict = QStringLiteral("<font color='%1'>%2</font>").arg(dangerHex, tally->reason.toHtmlEscaped());
            } else {
                const QJsonObject root = QJsonDocument::fromJson(answer).object();
                QString reason;
                for (const QJsonObject &holder : {root.value(QStringLiteral("error")).toObject(),
                                                  root.value(QStringLiteral("response")).toObject().value(QStringLiteral("error")).toObject(),
                                                  root}) {
                    if (reason.isEmpty()) reason = holder.value(QStringLiteral("message")).toString();
                }
                tally->reason = reason.isEmpty() ? t("回复无法解析", "Unreadable reply") : reason;
                verdict = QStringLiteral("<font color='%1'>%2</font>").arg(dangerHex, tally->reason.toHtmlEscaped());
            }
            server->injectLog(QStringLiteral("%1 Key-%2 → %3").arg(passed ? QStringLiteral("✅") : QStringLiteral("❌")).arg(index + 1).arg(verdict));
            if (--tally->waiting > 0) return;
            if (overlay) overlay->stop();
            server->injectLog(QString(24, QChar(0x2500)));
            const QString good = Theme::tone(Theme::Tone::Success).name();
            const QString bad = Theme::tone(Theme::Tone::Danger).name();
            server->injectLog(t("<b><font color='%1'>📊 测试结束！</font> <b>成功: %3</b>, <font color='%2'>失败: %4</font></b>",
                                "<b><font color='%1'>📊 Finished!</font> <b>Success: %3</b>, <font color='%2'>Failed: %4</font></b>")
                                  .arg(good, bad)
                                  .arg(tally->passed)
                                  .arg(tally->total - tally->passed));
            const qsizetype failed = tally->total - tally->passed;
            if (!toast) return;
            if (!failed) {
                showToast(this, t("测试通过", "Test passed"));
            } else {
                showToast(this,
                          t("测试未通过：%1", "Test failed: %1")
                              .arg(tally->total == 1
                                       ? tally->reason
                                       : t("%1/%2 把密钥失败", "%1 of %2 keys failed").arg(failed).arg(tally->total)),
                          true);
            }
        });
    }
}
