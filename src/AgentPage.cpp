#include "AgentPage.h"
#include "ChatView.h"
#include "ConsolePresentation.h"
#include "LogManager.h"
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStyle>
#include <QTextDocument>
#include <QVBoxLayout>

AgentPage::AgentPage(QWidget *parent) : QWidget(parent)
{
    setObjectName("agentPage");
    m_agent.setParent(this);
    auto *agentLayout = new QVBoxLayout(this);
    agentLayout->setContentsMargins(20, 20, 20, 20); // 与其它顶层页同为 20px 内边距
    m_agentLog = new ChatView(this); m_agentLog->setObjectName("agentLog");
    agentLayout->addWidget(m_agentLog, 1);
    // 上下文整理连续失败 3 次后才显示（spec §4）：系统行样式的说明 + 行尾纯文字按钮，不另加框
    m_compactionRow = new QWidget(this); m_compactionRow->setObjectName("compactionStopped");
    auto *compactionLayout = new QHBoxLayout(m_compactionRow);
    compactionLayout->setContentsMargins(0, 0, 0, 0);
    m_compactionText = new QLabel(m_compactionRow); m_compactionText->setObjectName("systemLine"); m_compactionText->setWordWrap(true);
    m_clearContext = new QPushButton(m_compactionRow); m_clearContext->setObjectName("clearContext");
    m_clearContext->setProperty("variant", "plain"); m_clearContext->setProperty("flushRight", true); m_clearContext->setAutoDefault(false);
    compactionLayout->addWidget(m_compactionText, 1); compactionLayout->addWidget(m_clearContext);
    m_compactionRow->hide();
    agentLayout->addWidget(m_compactionRow);
    connect(&m_agent, &UnityAgentController::compactionStopped, m_compactionRow, &QWidget::show);
    connect(m_clearContext, &QPushButton::clicked, this, [this] { m_agentLog->clear(); m_agent.clearConversation(); m_compactionRow->hide(); });
    auto *composer = new QFrame(this); composer->setObjectName("composer"); composer->setProperty("focused", false);
    auto *composerRow = new QHBoxLayout(composer);
    m_agentInput = new QPlainTextEdit(composer); m_agentInput->setObjectName("agentRequest");
    m_agentInput->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_agentRun = new QPushButton(QStringLiteral("↑"), composer); m_agentRun->setObjectName("agentRun"); m_agentRun->setProperty("variant", "primary");
    // 获焦的 QPushButton 会成为自动默认按钮，误触 Enter/空格会再按一次（■ 时 = 取消任务）：不取焦点、不做默认
    m_agentRun->setAutoDefault(false); m_agentRun->setDefault(false); m_agentRun->setFocusPolicy(Qt::NoFocus);
    composerRow->addWidget(m_agentInput, 1); composerRow->addWidget(m_agentRun, 0, Qt::AlignBottom);
    agentLayout->addWidget(composer);
    connect(m_agentInput->document(), &QTextDocument::contentsChanged, this, &AgentPage::fitAgentInput);
    fitAgentInput();
    m_agentInput->installEventFilter(this);
    connect(m_agentRun, &QPushButton::clicked, this, [this] { if (agentRunning()) m_agent.cancel(); else submitAgentRequest(); m_agentInput->setFocus(); });
    connect(&m_agent, &UnityAgentController::stateChanged, this, [this](const QString &state) {
        const bool leftConfirmation = (m_agentState == "awaiting-confirmation" || m_agentState == "awaiting-key-input" || m_agentState == "awaiting-checkin") && state != m_agentState;
        m_agentState = state;
        if (leftConfirmation) {
            m_agentLog->resolveConfirmation(m_confirmReply.isEmpty() ? consoleui::text(m_lang, "已取消", "Cancelled")
                                                                     : consoleui::text(m_lang, "你回复了：%1", "You replied: %1").arg(m_confirmReply));
            m_confirmReply.clear();
        }
        updateRunButton();
    });
    connect(&m_agent, &UnityAgentController::confirmationRequired, this, [this](QJsonObject summary) {
        const bool keyInput = summary.value("tool").toString() == "request_key_input";
        if (summary.value("tool").toString() == "set_settings" && m_settingLabel) {
            QJsonObject labels, changes = summary.value("changes").toObject();   // 只改卡片显示用的副本
            for (auto it = changes.begin(); it != changes.end(); ++it) {
                QJsonValue value = it.value();
                if (const QString label = m_settingLabel(it.key(), value); !label.isEmpty()) { labels[it.key()] = label; it.value() = value; }
            }
            summary["changes"] = changes;
            summary["labels"] = labels;
        }
        m_agentLog->showConfirmation(summary, [this, keyInput](const QString &input) { if (keyInput) m_agent.submitKeyInput(input); else m_agent.confirm(); },
                                     [this] { m_agent.rejectConfirmation(); });
    });
    connect(&m_agent, &UnityAgentController::demosaicModulesChanged, this, &AgentPage::demosaicModulesChanged);
    connect(&m_agent, &UnityAgentController::userMessage, this, [this](const QString &text) {
        if (m_agentState == "awaiting-confirmation" || m_agentState == "awaiting-key-input" || m_agentState == "awaiting-checkin") m_confirmReply = text; // 确认期间的输入 = 对确认的回复
        m_agentLog->appendUser(text);
    });
    connect(&m_agent, &UnityAgentController::assistantResponse, m_agentLog, &ChatView::appendAssistant);
    connect(&m_agent, &UnityAgentController::assistantDelta, m_agentLog, &ChatView::setStreamingAssistant);
    connect(&m_agent, &UnityAgentController::assistantThinking, m_agentLog, &ChatView::setThinking);
    connect(&m_agent, &UnityAgentController::finished, m_agentLog, [this] {
        m_agentLog->setThinking({}, false);
        m_agentLog->finalizeStreamingAssistant();
    });   // 中途结束：去掉残留的「思考中…」并收口未定稿的流式回答
    connect(&m_agent, &UnityAgentController::questionRequired, m_agentLog, &ChatView::appendAssistant);
    connect(&m_agent, &UnityAgentController::message, this, [this](const QString &error) {
        m_agentLog->appendSystem(consoleui::error(error, m_lang), true);
        LogManager::instance().addLog(QStringLiteral("[Agent] ") + error.toHtmlEscaped());
    });
    connect(&m_agent, &UnityAgentController::evidenceChanged, this, [](const QJsonObject &evidence) {
        LogManager::instance().addLog(QStringLiteral("[Agent] ") + QString::fromUtf8(QJsonDocument(evidence).toJson(QJsonDocument::Compact)).toHtmlEscaped());
    });
    connect(&m_agent, &UnityAgentController::workEvent, this, [this](const QJsonObject &event) {
        const auto tool = event.value("tool").toString();
        if (event.value("phase").toString() == "start") m_agentLog->startTool(tool, event.value("arguments").toObject());
        else m_agentLog->endTool(tool, event.value("state").toString(), event.value("error").toString());
    });
    updateLanguage(1);
}
bool AgentPage::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_agentInput && (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut)) {
        auto *composer = m_agentInput->parentWidget();
        composer->setProperty("focused", event->type() == QEvent::FocusIn);
        composer->style()->unpolish(composer); composer->style()->polish(composer);
    }
    if (watched == m_agentInput && event->type() == QEvent::Resize) fitAgentInput();
    // QPlainTextEdit 只按 document()->isEmpty() 画占位，不看输入法预编辑（QTBUG-61210）：组字期间撤掉占位，结束/取消后恢复
    if (watched == m_agentInput && event->type() == QEvent::InputMethod)
        m_agentInput->setPlaceholderText(static_cast<QInputMethodEvent *>(event)->preeditString().isEmpty() ? m_agentPlaceholder : QString());
    if (watched == m_agentInput && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
            && !(key->modifiers() & Qt::ShiftModifier)) {
            // Enter 发送、Shift+Enter 换行（多行内容同样可 Enter 直发）
            submitAgentRequest();
            return true;
        }
        if (key->key() == Qt::Key_Escape && m_agent.isActive()) { m_agent.cancel(); return true; } // 任务进行中（含等待回复/确认）Esc = 停止，不关窗口
    }
    return QWidget::eventFilter(watched, event);
}
bool AgentPage::agentRunning() const
{
    return m_agent.isActive() && m_agentState != "awaiting-question" && m_agentState != "awaiting-confirmation" && m_agentState != "awaiting-key-input"
        && m_agentState != "awaiting-checkin";
}
void AgentPage::fitAgentInput()
{
    const int lines = qBound(1, int(m_agentInput->document()->size().height()), 6); // QPlainTextEdit 文档高度以行为单位
    m_agentInput->setFixedHeight(lines * m_agentInput->fontMetrics().lineSpacing() + int(2 * m_agentInput->document()->documentMargin()) + 2 * m_agentInput->frameWidth());
}
void AgentPage::submitAgentRequest()
{
    const QString text = m_agentInput->toPlainText().trimmed();
    if (text.isEmpty() || agentRunning()) return;
    if (m_agentState == "awaiting-question") { m_agent.answerQuestion(text); m_agentInput->clear(); return; }
    m_agent.start(text, m_client && m_client->isConnected() ? m_client->session() : GameSession{}); // 无游戏 = 应用模式
    m_agentInput->clear();
    updateRunButton();
}
void AgentPage::updateRunButton()
{
    m_agentRun->setText(agentRunning() ? QStringLiteral("■") : QStringLiteral("↑"));
    const auto runLabel = agentRunning() ? consoleui::text(m_lang, "停止", "Stop") : consoleui::text(m_lang, "发送", "Send");
    m_agentRun->setToolTip(runLabel); m_agentRun->setAccessibleName(runLabel);
}
void AgentPage::setAgentConfiguration(const QString &address, const QString &key, const QString &model,
                                      int contextWindow, double temperature, int timeoutMs, bool sendTemperature,
                                      llm::ApiFormat format, bool stream, bool vision, const QString &reasoningEffort)
{
    m_agent.setReasoningEffort(reasoningEffort);
    if (m_agent.configure(address, key, model, contextWindow, temperature, timeoutMs, sendTemperature, format, stream, vision)) m_compactionRow->hide();
}
void AgentPage::bindGame(CheatBridgeClient *client, const QJsonObject &capabilities)
{
    m_client = client;
    m_agent.bindClient(client, capabilities);
    updateRunButton();
}
void AgentPage::unbindGame()
{
    m_client = nullptr;
    m_agent.bindClient(nullptr, {});
    updateRunButton();
}
void AgentPage::updateLanguage(int lang)
{
    m_lang = lang;
    m_agentLog->setLanguage(lang); m_agent.setLanguage(lang);
    m_agentPlaceholder = lang == 1 ? QStringLiteral("问点什么，比如：我现在有多少金币？") : QStringLiteral("Ask anything, e.g. how much gold do I have?");
    m_agentInput->setPlaceholderText(m_agentPlaceholder);
    m_compactionText->setText(consoleui::text(lang, "上下文整理连续失败，已停止自动整理。", "Context compaction failed 3 times in a row; auto-compaction is off."));
    m_clearContext->setText(consoleui::text(lang, "清空上下文", "Clear context"));
    updateRunButton();
}
void AgentPage::prefillPrompt(const QString &prompt)
{
    if (!m_agentInput) return;
    if (!prompt.isEmpty()) {
        m_agentInput->setPlainText(prompt);
        QTextCursor cursor = m_agentInput->textCursor();
        cursor.movePosition(QTextCursor::End);
        m_agentInput->setTextCursor(cursor);
    }
    m_agentInput->setFocus();
}
