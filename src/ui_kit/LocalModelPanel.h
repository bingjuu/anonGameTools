// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QList>
#include <QString>
#include <QWidget>

class LoadingOverlay;
class QComboBox;
class QEvent;
class QLabel;
class QPushButton;
class QSpinBox;
class SwitchCheckBox;

namespace agt::uikit {

// Pure view-model structs — ZERO dependency on local_model/ (preserves Layer 4 DAG).
struct LocalModelEntryView {
    QString fileName;
    QString displayName;
    QString descZh;
    QString descEn;
    bool isBuiltIn = false;
    bool installed = false;
};

enum class LocalModelRuntimeState {
    Stopped,
    Downloading,
    Starting,
    Running,
    Stopping,
    Error,
};

enum class LocalModelBackendKind {
    None,
    Gpu,
    Cpu,
    CpuFallback,
};

struct LocalModelPanelState {
    LocalModelRuntimeState state = LocalModelRuntimeState::Stopped;
    LocalModelBackendKind backend = LocalModelBackendKind::None;
    int activePort = 0;
    bool isBuiltInSelected = true;
    bool runtimeReady = false;
    bool modelReady = false;
    QString statusDetailZh;
    QString statusDetailEn;
    QString lastErrorZh;
    QString lastErrorEn;
    QString downloadStage; // "runtime", "mmproj", or "model"
    qint64 downloadReceived = 0;
    qint64 downloadTotal = -1;
};

enum class LocalModelPanelMode {
    Llm,
    Vlm,
};

// Reusable local-model card body supporting both translation LLM mode and vision VLM mode.
class LocalModelPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit LocalModelPanel(LocalModelPanelMode mode, QWidget *parent = nullptr);

    [[nodiscard]] LocalModelPanelMode mode() const { return m_mode; }
    [[nodiscard]] int language() const { return m_lang; }
    void setModels(const QList<LocalModelEntryView> &entries, const QString &preferredFileName = QString());
    void setState(const LocalModelPanelState &state);
    void setLanguage(int lang);

    [[nodiscard]] QString selectedModelFileName() const;

    // Widget accessors (preserving legacy objectNames and test hooks)
    [[nodiscard]] QLabel *statusTitleLabel() const { return m_lblStatus; }
    [[nodiscard]] QLabel *statusLabel() const { return m_statusLabel; }
    [[nodiscard]] QPushButton *actionButton() const { return m_actionBtn; }
    [[nodiscard]] QPushButton *testButton() const { return m_testBtn; }
    [[nodiscard]] LoadingOverlay *testOverlay() const { return m_testOverlay; }
    [[nodiscard]] QLabel *modelTitleLabel() const { return m_lblModelFile; }
    [[nodiscard]] QComboBox *modelCombo() const { return m_modelCombo; }
    [[nodiscard]] QPushButton *refreshButton() const { return m_refreshBtn; }
    [[nodiscard]] QPushButton *openDirButton() const { return m_openDirBtn; }
    [[nodiscard]] QLabel *portTitleLabel() const { return m_lblPort; }
    [[nodiscard]] QSpinBox *portSpin() const { return m_portSpin; }
    [[nodiscard]] SwitchCheckBox *gpuSwitch() const { return m_gpuSwitch; }
    [[nodiscard]] SwitchCheckBox *autoStartSwitch() const { return m_autoStartSwitch; }
    [[nodiscard]] QLabel *workshopTitleLabel() const { return m_lblWorkshop; }
    [[nodiscard]] QPushButton *workshopButton() const { return m_workshopBtn; }

signals:
    void actionClicked();
    void testClicked();
    void modelSelected(const QString &fileName);
    void refreshClicked();
    void openDirClicked();
    void workshopClicked();
    void portChanged(int port);
    void configChanged();

protected:
    void changeEvent(QEvent *event) override;

private:
    void rebuildComboItems(const QString &preferredFileName);
    void refreshLanguageTexts();
    void refreshStateUi();
    static QString formatByteSize(qint64 bytes);

    LocalModelPanelMode m_mode = LocalModelPanelMode::Llm;
    int m_lang = 1;
    QList<LocalModelEntryView> m_entries;
    LocalModelPanelState m_state;
    QList<QWidget *> m_rows;

    QLabel *m_lblStatus = nullptr;
    QLabel *m_statusLabel = nullptr;
    QPushButton *m_actionBtn = nullptr;
    QPushButton *m_testBtn = nullptr;
    LoadingOverlay *m_testOverlay = nullptr;
    QLabel *m_lblModelFile = nullptr;
    QComboBox *m_modelCombo = nullptr;
    QPushButton *m_refreshBtn = nullptr;
    QPushButton *m_openDirBtn = nullptr;
    QLabel *m_lblPort = nullptr;
    QSpinBox *m_portSpin = nullptr;
    SwitchCheckBox *m_gpuSwitch = nullptr;
    SwitchCheckBox *m_autoStartSwitch = nullptr;
    QLabel *m_lblWorkshop = nullptr;
    QPushButton *m_workshopBtn = nullptr;
};

} // namespace agt::uikit
