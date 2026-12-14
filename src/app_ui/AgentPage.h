#pragma once
#include <QWidget>
#include <QJsonObject>
#include "agent/UnityAgentController.h"
class ChatView;
class QLabel;
class QPlainTextEdit;
class QPushButton;

// 顶层「AnonAgent」标签：对话记录与输入框，独立于游戏会话（会话开关只绑定 / 解绑桥接客户端）
class AgentPage : public QWidget
{
    Q_OBJECT
public:
    explicit AgentPage(QWidget *parent = nullptr);
    void setAgentConfiguration(const QString &address, const QString &key, const QString &model,
                               int contextWindow, double temperature, int timeoutMs, bool sendTemperature,
                               llm::ApiFormat format = llm::ApiFormat::Chat, bool stream = false, bool vision = false,
                               const QString &reasoningEffort = QStringLiteral("default"));
    void bindGame(agt::spi::IGameBridge *bridge, const QJsonObject &capabilities);
    void unbindGame();
    void updateLanguage(int lang);
    void prefillPrompt(const QString &prompt);
    QString agentTaskState() const { return m_agent.currentState(); }
    UnityAgentController &controller() { return m_agent; }
    // set_settings 卡片上的键名：设置页的行名（界面语言），空串 = 没有对应行，用原键；value 可改写成页面上的写法（主窗口提供）
    void setSettingLabel(std::function<QString(const QString &key, QJsonValue &value)> label) { m_settingLabel = std::move(label); }
    void setBilingualSettingLabel(std::function<QString(const QString &key, QJsonValue &value, int lang)> label) { m_bilingualSettingLabel = std::move(label); }
signals:
    void demosaicModulesChanged(const QString &gameDir); // Agent 已确认改写下次启动的去马赛克模块
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
private:
    void submitAgentRequest();
    void fitAgentInput();
    bool agentRunning() const;
    void updateRunButton();

    UnityAgentController m_agent;
    QPointer<agt::spi::IGameBridge> m_bridge; // bindGame 绑定的活动桥接实例；未绑定 = 没有游戏
    ChatView *m_agentLog = nullptr;
    QPlainTextEdit *m_agentInput = nullptr;
    QString m_agentPlaceholder; // 当前语言的输入框占位；输入法组字期间暂撤
    QPushButton *m_agentRun = nullptr;
    QWidget *m_compactionRow = nullptr;      // 自动整理停止后才出现的一行：说明 +「清空上下文」
    QLabel *m_compactionText = nullptr;
    QPushButton *m_clearContext = nullptr;
    QString m_agentState;
    QString m_confirmReply;
    std::function<QString(const QString &, QJsonValue &)> m_settingLabel;
    std::function<QString(const QString &, QJsonValue &, int)> m_bilingualSettingLabel;
    int m_lang = -1;
};
