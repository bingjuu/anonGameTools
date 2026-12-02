#pragma once
#include <QJsonObject>
#include <QList>
#include <QScrollArea>
#include <QTextBrowser>
#include <functional>

class QFrame;
class QLabel;
class QToolButton;
class QVBoxLayout;

// 只读 Markdown 视图：禁外链与外部资源加载
class ConsoleAnswerView final : public QTextBrowser
{
public:
    explicit ConsoleAnswerView(QWidget *parent = nullptr);
protected:
    QVariant loadResource(int, const QUrl &) override;
};

// 控件化对话流：用户气泡 / Agent 回答 / 工具行 / 系统行 / 确认卡
class ChatView final : public QScrollArea
{
    Q_OBJECT
public:
    explicit ChatView(QWidget *parent = nullptr);
    void appendUser(const QString &text);
    void appendAssistant(const QString &markdown);           // 空白文本忽略；有进行中的流式行时原地定稿
    void setStreamingAssistant(const QString &markdown);     // 新建或更新一行进行中的回答（Ruling 20）
    void finalizeStreamingAssistant();                       // 结束/取消任务时收口末行流式状态
    void appendSystem(const QString &text, bool error = false);
    void startTool(const QString &tool, const QJsonObject &arguments);
    void endTool(const QString &tool, const QString &state, const QString &error);
    // 模型推理（三种形式）从不当回答：running = 流式推理中，只显示「思考中…」；结束时 reasoning 非空 = 折叠的「思考过程」行（点开看全文），空 = 去掉指示行
    void setThinking(const QString &reasoning, bool running);
    // summary.input == "password"：卡片带密码输入框 agentKeyInput，确认时把输入交给 onConfirm（其它卡传空串），结果行不含输入
    void showConfirmation(const QJsonObject &summary, std::function<void(const QString &input)> onConfirm, std::function<void()> onReject);
    void resolveConfirmation(const QString &result);         // 移除按钮，追加结果行；无待处理卡时无操作
    void clear();
    QString plainText() const;                                // 按顺序拼接全部可见文本
    void setLanguage(int language) { m_lang = language; }     // 0 = English，1 = 中文；作用于此后新增的行

protected:
    bool viewportEvent(QEvent *event) override;
    void changeEvent(QEvent *event) override;    // 换主题：重新导入回答，刷新导入时固化的表格/链接颜色

private:
    enum class Kind { User, Assistant, System, Tool, Confirm, Thinking };
    struct Entry {
        Kind kind;
        QString text;                    // 用户原文 / 系统文本 / 工具行文本（不含 ×N）
        QWidget *row = nullptr;
        QLabel *label = nullptr;         // 用户气泡 / 系统行 / 工具详情
        QToolButton *button = nullptr;   // 工具行
        ConsoleAnswerView *answer = nullptr;
        QString tool;
        bool running = false;
        int repeat = 1;
    };
    bool repeatLast(Kind kind, const QString &text);
    void addRow(Entry entry, int at = -1);                    // at = 插到第几个条目之前，-1 = 末尾
    void buildFoldRow(Entry &entry, const QString &detail);   // 工具行 / 思考行：一行可点开的按钮 + 隐藏的详情
    void fitBubble(const Entry &entry);

    QWidget *m_list = nullptr;
    QVBoxLayout *m_layout = nullptr;
    QList<Entry> m_entries;
    int m_lang = 1;
    QFrame *m_confirmCard = nullptr;
    QWidget *m_confirmButtons = nullptr;
    std::function<void(const QString &)> m_onConfirm;
    std::function<void()> m_onReject;
    bool m_stickToBottom = true;
};
