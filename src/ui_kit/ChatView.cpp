#include "ui_kit/ChatView.h"
#include "ui_kit/ConsolePresentation.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/Theme.h"
#include <QAbstractTextDocumentLayout>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QToolButton>
#include <QApplication>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextTable>
#include <QVBoxLayout>
#include <climits>
#include <cmath>

namespace {
constexpr int kBubblePaddingH = 28; // 与 QSS QLabel#userBubble 的 padding 8px 14px 一致

// 工具行展开提示：收起 ▸ / 展开 ▾
QString toolLabel(const QString &text, int repeat, bool open)
{
    return (open ? QStringLiteral("▾ ") : QStringLiteral("▸ ")) + text + (repeat > 1 ? QStringLiteral(" ×%1").arg(repeat) : QString());
}
// QToolButton 把文字居中在按钮里：按钮宽 = 文字宽，行文字墨迹才落在对话左缘（与气泡/卡片/输入框同一左缘）
void setToolText(QToolButton *button, const QString &text)
{
    button->setText(text);
    button->setFixedWidth(button->fontMetrics().horizontalAdvance(text) + 1); // +1：整数测量的安全余量，防末字被裁
}

// Markdown 导入时把颜色/表格格式固化进文档：每次（含换主题）按当前调色板重新导入并整理
void renderMarkdown(QTextDocument *document, const QString &markdown)
{
    document->setMarkdown(markdown, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) | QTextDocument::MarkdownNoHTML);
    const auto palette = qApp->palette();
    // 先收集再修改：改格式会拆合片段，不能边遍历边改
    QList<std::pair<int, int>> links; // 位置, 长度
    QList<QTextTable *> tables;
    for (auto block = document->begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it)
            if (it.fragment().charFormat().isAnchor()) links.append({it.fragment().position(), it.fragment().length()});
        auto *table = QTextCursor(block).currentTable();
        if (table && (tables.isEmpty() || tables.last() != table)) tables << table;
    }
    QTextCharFormat link;
    link.setForeground(palette.color(QPalette::Link));
    for (const auto &[position, length] : std::as_const(links)) {
        QTextCursor cursor(document);
        cursor.setPosition(position);
        cursor.setPosition(position + length, QTextCursor::KeepAnchor);
        cursor.mergeCharFormat(link);
    }
    for (auto *table : std::as_const(tables)) {
        // 细线表格：1px Mid 实线合并边框，单元格 6px 12px，表头 600
        auto format = table->format();
        format.setBorder(1);
        format.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
        format.setBorderBrush(palette.color(QPalette::Mid));
        format.setBorderCollapse(true);
        format.setCellSpacing(0);
        table->setFormat(format);
        for (int row = 0; row < table->rows(); ++row)
            for (int column = 0; column < table->columns(); ++column) {
                auto cell = table->cellAt(row, column);
                auto cellFormat = cell.format().toTableCellFormat();
                cellFormat.setPadding(6);
                cellFormat.setLeftPadding(12);
                cellFormat.setRightPadding(12);
                cell.setFormat(cellFormat);
                if (row > 0) continue;
                auto cursor = cell.firstCursorPosition();
                cursor.setPosition(cell.lastCursorPosition().position(), QTextCursor::KeepAnchor);
                QTextCharFormat header;
                header.setFontWeight(600);
                cursor.mergeCharFormat(header);
            }
    }
}
}

ConsoleAnswerView::ConsoleAnswerView(QWidget *parent) : QTextBrowser(parent)
{
    setOpenExternalLinks(false);
    setOpenLinks(false);
    document()->setDocumentMargin(0); // 文字左缘 = 气泡/卡片/输入框左缘（默认 4px 文档边距会内缩）
}
QVariant ConsoleAnswerView::loadResource(int, const QUrl &) { return {}; }

ChatView::ChatView(QWidget *parent)
    : QScrollArea(parent)
    , m_lang(agt::uikit::I18nManager::instance().language())
{
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list = new QWidget(this);
    m_list->setObjectName("chatList");
    m_list->setAttribute(Qt::WA_StyledBackground);
    m_layout = new QVBoxLayout(m_list);
    m_layout->setContentsMargins(0, 12, 0, 12); // 左右贴齐：气泡与上方状态卡、下方输入框同宽
    m_layout->setSpacing(12);
    m_layout->addStretch();
    setWidget(m_list);
    // 仅当已在底部时自动滚动：用户上翻后 valueChanged 解除粘底，内容增长不再拉回
    auto *bar = verticalScrollBar();
    connect(bar, &QScrollBar::valueChanged, this, [this, bar](int value) { m_stickToBottom = value >= bar->maximum(); });
    connect(bar, &QScrollBar::rangeChanged, this, [this, bar](int, int max) { if (m_stickToBottom) bar->setValue(max); });
}

bool ChatView::repeatLast(Kind kind, const QString &text)
{
    if (m_entries.isEmpty() || kind == Kind::User) return false;
    auto &last = m_entries.last();
    if (last.kind != kind || last.text != text) return false;
    const auto shown = text + QStringLiteral(" ×%1").arg(++last.repeat);
    if (kind == Kind::System) last.label->setText(shown);
    if (kind == Kind::Tool) setToolText(last.button, toolLabel(text, last.repeat, last.button->isChecked()));
    return true;
}

void ChatView::addRow(Entry entry, int at)
{
    if (at < 0) {
        if (!m_entries.isEmpty() && m_entries.last().kind == Kind::Assistant && m_entries.last().running)
            m_entries.last().running = false;
        m_layout->insertWidget(m_layout->count() - 1, entry.row);
        m_entries.append(entry);
        return;
    }
    if (m_confirmEntryIndex >= at) ++m_confirmEntryIndex;
    m_layout->insertWidget(m_layout->indexOf(m_entries[at].row), entry.row);
    m_entries.insert(at, entry);
}

void ChatView::fitBubble(const Entry &entry)
{
    entry.label->ensurePolished();
    // 气泡总宽（含左右内边距）不超过视口 75%
    const int maxWidth = qMax(1, viewport()->width() * 3 / 4 - kBubblePaddingH);
    const QFontMetrics metrics(entry.label->font());
    // QLabel 只在词边界换行：超宽的无空白长串（URL 等）插入零宽空格作为断点；中日韩文字本身可在字间折行，不参与
    static const QRegularExpression token(QStringLiteral("[^\\s\\p{Han}\\p{Hiragana}\\p{Katakana}\\p{Hangul}]+"));
    QString shown;
    qsizetype done = 0;
    for (auto it = token.globalMatch(entry.text); it.hasNext();) {
        const auto match = it.next();
        if (metrics.horizontalAdvance(match.captured()) <= maxWidth) continue;
        shown += entry.text.mid(done, match.capturedStart() - done);
        for (const QChar ch : match.captured()) shown += QString(ch) + QChar(0x200B);
        done = match.capturedEnd();
    }
    shown += entry.text.mid(done);
    entry.label->setText(shown);
    // 可选中的 QLabel 内部用 QTextDocument 排版，其默认 4px 文档边距会让测量宽度不够而提前折行；
    // 内边距统一交给 QSS（8px 14px）
    if (auto *document = entry.label->findChild<QTextDocument *>()) document->setDocumentMargin(0);
    const int textWidth = metrics.boundingRect(QRect(0, 0, maxWidth, INT_MAX), Qt::TextWordWrap, shown).width();
    entry.label->setFixedWidth(qMin(textWidth + 1, maxWidth) + kBubblePaddingH); // +1：整数测量的安全余量
}

void ChatView::appendUser(const QString &text)
{
    Entry entry{Kind::User, text};
    entry.row = new QWidget(m_list);
    auto *layout = new QHBoxLayout(entry.row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addStretch();
    entry.label = new QLabel(entry.row);
    entry.label->setObjectName("userBubble");
    entry.label->setIndent(0); // 默认 -1 在样式表下会自动缩进约半个 x 宽，挤掉测量宽度
    entry.label->setTextFormat(Qt::PlainText);
    entry.label->setWordWrap(true);
    entry.label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(entry.label);
    addRow(entry);
    fitBubble(entry);
}

void ChatView::appendAssistant(const QString &markdown)
{
    const bool streaming = !m_entries.isEmpty() && m_entries.last().kind == Kind::Assistant && m_entries.last().running;
    if (markdown.trimmed().isEmpty()) {
        if (streaming) m_entries.takeLast().row->deleteLater();   // 定稿为空白：移除进行中的行，不留旧文本
        return;
    }
    if (streaming) {
        auto &last = m_entries.last();   // 流式行原地定稿，不追加第二行（Ruling 20）
        last.running = false; last.text = markdown;
        renderMarkdown(last.answer->document(), markdown);
        return;
    }
    if (repeatLast(Kind::Assistant, markdown)) return;
    Entry entry{Kind::Assistant, markdown};
    entry.answer = new ConsoleAnswerView(m_list);
    entry.answer->setObjectName("assistantText");
    entry.answer->setFrameShape(QFrame::NoFrame);
    entry.answer->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    entry.answer->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    entry.answer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *answer = entry.answer;
    connect(answer->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, answer,
            [answer](const QSizeF &size) { answer->setFixedHeight(int(std::ceil(size.height()))); });
    renderMarkdown(answer->document(), markdown);
    entry.row = answer;
    addRow(entry);
}

void ChatView::setStreamingAssistant(const QString &markdown)
{
    // 进行中的行 = 末行且 running；其他行一旦追加在后，它自然定格
    if (markdown.trimmed().isEmpty()) return;   // 空白增量（如思考未闭合）不建行也不删行
    const bool streaming = !m_entries.isEmpty() && m_entries.last().kind == Kind::Assistant && m_entries.last().running;
    const auto count = m_entries.size();
    appendAssistant(markdown);   // 有进行中的行则原地更新，否则新建
    if (streaming || m_entries.size() > count) m_entries.last().running = true;
}

void ChatView::finalizeStreamingAssistant()
{
    if (!m_entries.isEmpty() && m_entries.last().kind == Kind::Assistant) m_entries.last().running = false;
}

void ChatView::appendSystem(const QString &text, bool error)
{
    if (repeatLast(Kind::System, text)) return;
    Entry entry{Kind::System, text};
    entry.label = new QLabel(text, m_list);
    entry.label->setObjectName("systemLine");
    entry.label->setTextFormat(Qt::PlainText);
    entry.label->setWordWrap(true);
    entry.label->setAlignment(Qt::AlignCenter);
    entry.label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (error) Theme::setTone(entry.label, "danger");
    entry.row = entry.label;
    addRow(entry);
}

void ChatView::appendSystemError(const QString &errorCode)
{
    const QString text = consoleui::error(errorCode, m_lang);
    if (repeatLast(Kind::System, text)) return;
    Entry entry{Kind::System, text};
    entry.systemErrorCode = errorCode;
    entry.label = new QLabel(text, m_list);
    entry.label->setObjectName("systemLine");
    entry.label->setTextFormat(Qt::PlainText);
    entry.label->setWordWrap(true);
    entry.label->setAlignment(Qt::AlignCenter);
    entry.label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    Theme::setTone(entry.label, "danger");
    entry.row = entry.label;
    addRow(entry);
}

QString ChatView::formatToolTitle(const Entry &entry) const
{
    const QString name = consoleui::toolDisplayName(entry.tool, m_lang, entry.toolMeta);
    if (entry.running) return name + QStringLiteral(" …");
    if (!entry.toolError.isEmpty()) return name + QStringLiteral(" ✗ ") + consoleui::error(entry.toolError, m_lang);
    if (entry.toolState == QLatin1String("cancelled")) return name + consoleui::text(m_lang, " 已取消", " cancelled");
    if (entry.toolState == QLatin1String("awaiting-user")) return name + consoleui::text(m_lang, " 等你回复", " waiting for you");
    return name + QStringLiteral(" ✓");
}

QString ChatView::formatToolDetail(const Entry &entry) const
{
    QString detail = consoleui::text(m_lang, "参数：", "Arguments: ")
                     + QString::fromUtf8(QJsonDocument(entry.toolArgs).toJson(QJsonDocument::Compact));
    if (!entry.running) {
        detail += consoleui::text(m_lang, "\n结果：", "\nResult: ")
                  + (entry.toolError.isEmpty()
                         ? entry.toolState
                         : entry.toolError + consoleui::text(m_lang, "（", " (") + entry.toolState + consoleui::text(m_lang, "）", ")"));
    }
    return detail;
}

void ChatView::startTool(const QString &tool, const QJsonObject &arguments, const QJsonObject &eventMeta)
{
    Entry entry{Kind::Tool, QString()};
    entry.tool = tool;
    entry.toolArgs = arguments;
    entry.toolMeta = eventMeta;
    entry.running = true;
    entry.text = formatToolTitle(entry);
    if (repeatLast(Kind::Tool, entry.text)) return;
    buildFoldRow(entry, formatToolDetail(entry));
    addRow(entry);
}

void ChatView::setThinking(const QString &reasoning, bool running)
{
    // 本轮的思考行 = 上一条用户消息之后、仍在进行中的那一行
    int index = int(m_entries.size()) - 1;
    while (index >= 0 && m_entries[index].kind != Kind::User && !(m_entries[index].kind == Kind::Thinking && m_entries[index].running)) --index;
    const bool found = index >= 0 && m_entries[index].kind == Kind::Thinking;
    if (!running && reasoning.trimmed().isEmpty()) {   // 这一轮没有推理：去掉指示行
        if (found) {
            if (m_confirmEntryIndex > index) --m_confirmEntryIndex;
            m_entries.takeAt(index).row->deleteLater();
        }
        return;
    }
    if (found && running) return;
    const QString text = running ? consoleui::text(m_lang, "思考中…", "Thinking…") : consoleui::text(m_lang, "思考过程", "Thinking");
    if (found) {
        auto &entry = m_entries[index];
        entry.running = false; entry.text = text;
        entry.label->setText(reasoning);
        setToolText(entry.button, toolLabel(text, 1, entry.button->isChecked()));
        return;
    }
    Entry entry{Kind::Thinking, text};
    entry.running = running;
    buildFoldRow(entry, reasoning);
    // 推理结束才拿到（如 Responses）而回答已在流式显示：插到进行中的回答之前，回答仍原地定稿
    const bool streaming = !m_entries.isEmpty() && m_entries.last().kind == Kind::Assistant && m_entries.last().running;
    addRow(entry, streaming ? int(m_entries.size()) - 1 : -1);
}

void ChatView::buildFoldRow(Entry &entry, const QString &detail)
{
    const bool thinking = entry.kind == Kind::Thinking;
    entry.row = new QWidget(m_list);
    auto *layout = new QVBoxLayout(entry.row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    entry.button = new QToolButton(entry.row);
    entry.button->setObjectName(thinking ? "thinkingRow" : "toolRow");
    entry.button->setCheckable(true);
    entry.button->setAutoRaise(true);
    entry.label = new QLabel(detail, entry.row);
    entry.label->setObjectName(thinking ? "thinkingDetail" : "toolDetail");
    entry.label->setTextFormat(Qt::PlainText);
    entry.label->setWordWrap(true);
    entry.label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    entry.label->hide();
    // 紧凑行高 = 一行文字（字号来自 QSS，先 polish 再量）；行文字与详情都从对话左缘起
    entry.button->ensurePolished();
    entry.button->setFixedHeight(entry.button->fontMetrics().height());
    setToolText(entry.button, toolLabel(entry.text, 1, false));
    auto *button = entry.button;
    connect(button, &QToolButton::toggled, entry.label, [button, label = entry.label](bool open) {
        label->setVisible(open);
        setToolText(button, (open ? QStringLiteral("▾") : QStringLiteral("▸")) + button->text().mid(1));
    });
    layout->addWidget(entry.button, 0, Qt::AlignLeft);
    layout->addWidget(entry.label);
}

void ChatView::endTool(const QString &tool, const QString &state, const QString &error)
{
    // 从末尾回找最近一个运行中的同名工具行；遇到用户/回答条目停止（不跨轮）
    for (auto index = m_entries.size() - 1; index >= 0; --index) {
        auto &entry = m_entries[index];
        if (entry.kind == Kind::User || entry.kind == Kind::Assistant) return;
        if (entry.kind != Kind::Tool || !entry.running || entry.tool != tool) continue;
        entry.running = false;
        entry.toolState = state;
        entry.toolError = error;
        entry.label->setText(formatToolDetail(entry));
        entry.text = formatToolTitle(entry);
        setToolText(entry.button, toolLabel(entry.text, entry.repeat, entry.button->isChecked()));
        return;
    }
}

QString ChatView::formatConfirmOutcome(ConfirmOutcome outcome, const QString &arg) const
{
    switch (outcome) {
    case ConfirmOutcome::Confirmed: return consoleui::text(m_lang, "已确认", "Confirmed");
    case ConfirmOutcome::Saved: return consoleui::text(m_lang, "已保存", "Saved");
    case ConfirmOutcome::Continued: return consoleui::text(m_lang, "已继续", "Continued");
    case ConfirmOutcome::Stopped: return consoleui::text(m_lang, "已停止", "Stopped");
    case ConfirmOutcome::Cancelled: return consoleui::text(m_lang, "已取消", "Cancelled");
    case ConfirmOutcome::Replied: return consoleui::text(m_lang, "你回复了：%1", "You replied: %1").arg(arg);
    case ConfirmOutcome::Custom: return arg;
    case ConfirmOutcome::None: return {};
    }
    return {};
}

void ChatView::showConfirmation(const QJsonObject &summary, std::function<void(const QString &input)> onConfirm, std::function<void()> onReject)
{
    // 控制器已转入新的确认：旧卡就地标记取消（不再回调旧的 onReject），按钮随之移除
    if (m_confirmCard) resolveConfirmationCancelled();
    const auto tool = summary.value("tool").toString();
    const bool checkIn = tool == "check-in";   // 轮间 check-in 卡：继续 / 停止
    Entry entry{Kind::Confirm, consoleui::confirmationText(summary, m_lang)};
    entry.confirmSummary = summary;
    m_confirmCard = new QFrame(m_list);
    m_confirmCard->setObjectName("agentConfirmCard");
    m_confirmCard->setProperty("card", true);
    auto *layout = new QVBoxLayout(m_confirmCard);
    layout->setContentsMargins(16, 12, 16, 12);
    auto *title = new QLabel(consoleui::resolveConfirmTitle(tool, summary, m_lang), m_confirmCard);
    title->setObjectName("confirmTitle");
    auto *text = new QLabel(entry.text, m_confirmCard);
    text->setObjectName("agentConfirmText");
    text->setTextFormat(Qt::PlainText);
    text->setWordWrap(true);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_confirmButtons = new QWidget(m_confirmCard);
    auto *buttons = new QHBoxLayout(m_confirmButtons);
    buttons->setContentsMargins(0, 4, 0, 0);
    const bool password = summary.value("input").toString() == "password";
    auto *confirm = new QPushButton(password ? consoleui::text(m_lang, "确定", "OK") : checkIn ? consoleui::text(m_lang, "继续", "Continue")
                                             : consoleui::text(m_lang, "确认", "Confirm"), m_confirmButtons);
    confirm->setObjectName("agentConfirm");
    confirm->setProperty("variant", "primary");
    auto *reject = new QPushButton(checkIn ? consoleui::text(m_lang, "停止", "Stop") : consoleui::text(m_lang, "取消", "Cancel"), m_confirmButtons);
    reject->setObjectName("agentReject");
    buttons->addWidget(confirm);
    buttons->addWidget(reject);
    buttons->addStretch();
    layout->addWidget(title);
    layout->addWidget(text);
    QLineEdit *input = nullptr;
    if (password) {   // 密钥输入卡：输入只交给回调，不进对话流
        input = new QLineEdit(m_confirmCard);
        input->setObjectName("agentKeyInput");
        input->setEchoMode(QLineEdit::Password);
        input->setProperty("leading", true); // 文字与卡片标签左缘对齐
        input->setPlaceholderText(consoleui::text(m_lang, "在这里输入或粘贴密钥", "Type or paste the key here"));
        layout->addWidget(input);
    }
    layout->addWidget(m_confirmButtons);
    m_onConfirm = std::move(onConfirm);
    m_onReject = std::move(onReject);
    // 只响应仍待处理的那张卡：旧卡按钮在 deleteLater 生效前的点击被忽略
    auto *card = m_confirmCard;
    connect(confirm, &QPushButton::clicked, this, [this, card, input, checkIn] {
        if (card != m_confirmCard) return;
        auto callback = m_onConfirm;
        const QString typed = input ? input->text() : QString();
        const ConfirmOutcome outcome = !input
            ? (checkIn ? ConfirmOutcome::Continued : ConfirmOutcome::Confirmed)
            : (typed.trimmed().isEmpty() ? ConfirmOutcome::Cancelled : ConfirmOutcome::Saved);
        resolveConfirmationWithOutcome(outcome);
        if (callback) callback(typed);
    });
    if (input) connect(input, &QLineEdit::returnPressed, confirm, &QPushButton::click);   // 输完回车 = 确定
    connect(reject, &QPushButton::clicked, this, [this, card, checkIn] {
        if (card != m_confirmCard) return;
        auto callback = m_onReject;
        resolveConfirmationWithOutcome(checkIn ? ConfirmOutcome::Stopped : ConfirmOutcome::Cancelled);
        if (callback) callback();
    });
    entry.row = m_confirmCard;
    entry.confirmTitle = title;
    entry.confirmBody = text;
    entry.confirmOk = confirm;
    entry.confirmReject = reject;
    entry.confirmKeyInput = input;
    addRow(entry);
    m_confirmEntryIndex = int(m_entries.size()) - 1;
    if (input) input->setFocus(); // 密钥卡出现即可直接输入
}

void ChatView::resolveConfirmationWithOutcome(ConfirmOutcome outcome, const QString &arg)
{
    if (!m_confirmCard) return;
    if (auto *input = m_confirmCard->findChild<QLineEdit *>("agentKeyInput")) { input->clear(); input->hide(); input->deleteLater(); } // 密钥不留在控件里
    m_confirmButtons->hide();
    m_confirmButtons->deleteLater(); // 可能正处于按钮的 clicked 回调中，延后删除
    auto *line = new QLabel(formatConfirmOutcome(outcome, arg), m_confirmCard);
    line->setObjectName("confirmResult");
    line->setTextFormat(Qt::PlainText);
    line->setWordWrap(true);
    Theme::setTone(line, "secondary");
    m_confirmCard->layout()->addWidget(line);
    if (m_confirmEntryIndex >= 0 && m_confirmEntryIndex < m_entries.size()) {
        auto &e = m_entries[m_confirmEntryIndex];
        e.confirmOk = nullptr;
        e.confirmReject = nullptr;
        e.confirmKeyInput = nullptr;
        e.confirmResultLabel = line;
        e.confirmOutcome = outcome;
        e.confirmOutcomeArg = arg;
    }
    m_confirmCard = nullptr;
    m_confirmButtons = nullptr;
    m_confirmEntryIndex = -1;
    m_onConfirm = nullptr;
    m_onReject = nullptr;
}

void ChatView::resolveConfirmation(const QString &result)
{
    resolveConfirmationWithOutcome(ConfirmOutcome::Custom, result);
}

void ChatView::resolveConfirmationReply(const QString &replyText)
{
    resolveConfirmationWithOutcome(ConfirmOutcome::Replied, replyText);
}

void ChatView::resolveConfirmationCancelled()
{
    resolveConfirmationWithOutcome(ConfirmOutcome::Cancelled);
}

void ChatView::clear()
{
    for (const auto &entry : std::as_const(m_entries)) entry.row->deleteLater(); // 可能在行内按钮的 clicked 回调中被调用
    m_entries.clear();
    m_confirmCard = nullptr;
    m_confirmButtons = nullptr;
    m_confirmEntryIndex = -1;
    m_onConfirm = nullptr;
    m_onReject = nullptr;
}

QString ChatView::plainText() const
{
    QStringList lines;
    for (const auto &entry : m_entries) {
        switch (entry.kind) {
        case Kind::User: lines << entry.text; break;
        case Kind::Assistant: lines << entry.answer->toPlainText(); break;
        case Kind::System: lines << entry.label->text(); break;
        case Kind::Tool:
        case Kind::Thinking:
            lines << entry.button->text();
            if (!entry.label->isHidden()) lines << entry.label->text();
            break;
        case Kind::Confirm:
            for (auto *label : entry.row->findChildren<QLabel *>()) lines << label->text();
            break;
        }
    }
    return lines.join(QLatin1Char('\n'));
}

void ChatView::setLanguage(int language)
{
    const int normalized = (language == 0) ? 0 : 1;
    m_lang = normalized;
    retranslateEntries();
}

void ChatView::retranslateEntries()
{
    for (auto &entry : m_entries) {
        switch (entry.kind) {
        case Kind::User:
        case Kind::Assistant:
            break;
        case Kind::System:
            if (!entry.systemErrorCode.isEmpty() && entry.label) {
                entry.text = consoleui::error(entry.systemErrorCode, m_lang);
                entry.label->setText(entry.repeat > 1 ? entry.text + QStringLiteral(" ×%1").arg(entry.repeat) : entry.text);
            }
            break;
        case Kind::Tool:
            entry.text = formatToolTitle(entry);
            if (entry.button) {
                setToolText(entry.button, toolLabel(entry.text, entry.repeat, entry.button->isChecked()));
            }
            if (entry.label) {
                entry.label->setText(formatToolDetail(entry));
            }
            break;
        case Kind::Thinking:
            entry.text = entry.running ? consoleui::text(m_lang, "思考中…", "Thinking…") : consoleui::text(m_lang, "思考过程", "Thinking");
            if (entry.button) {
                setToolText(entry.button, toolLabel(entry.text, 1, entry.button->isChecked()));
            }
            break;
        case Kind::Confirm: {
            const QString tool = entry.confirmSummary.value("tool").toString();
            const bool checkIn = tool == QLatin1String("check-in");
            const bool password = entry.confirmSummary.value("input").toString() == QLatin1String("password");
            entry.text = consoleui::confirmationText(entry.confirmSummary, m_lang);
            if (entry.confirmTitle) entry.confirmTitle->setText(consoleui::resolveConfirmTitle(tool, entry.confirmSummary, m_lang));
            if (entry.confirmBody) entry.confirmBody->setText(entry.text);
            if (entry.confirmOk) {
                entry.confirmOk->setText(password ? consoleui::text(m_lang, "确定", "OK")
                                                  : checkIn ? consoleui::text(m_lang, "继续", "Continue")
                                                            : consoleui::text(m_lang, "确认", "Confirm"));
            }
            if (entry.confirmReject) {
                entry.confirmReject->setText(checkIn ? consoleui::text(m_lang, "停止", "Stop")
                                                     : consoleui::text(m_lang, "取消", "Cancel"));
            }
            if (entry.confirmKeyInput) {
                entry.confirmKeyInput->setPlaceholderText(consoleui::text(m_lang, "在这里输入或粘贴密钥", "Type or paste the key here"));
            }
            if (entry.confirmResultLabel && entry.confirmOutcome != ConfirmOutcome::None) {
                entry.confirmResultLabel->setText(formatConfirmOutcome(entry.confirmOutcome, entry.confirmOutcomeArg));
            }
            break;
        }
        }
    }
}

void ChatView::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange) {
        for (const auto &entry : std::as_const(m_entries))
            if (entry.kind == Kind::Assistant) renderMarkdown(entry.answer->document(), entry.text);
    } else if (event->type() == QEvent::LanguageChange) {
        const int target = agt::uikit::I18nManager::instance().language();
        if (m_lang != target) {
            setLanguage(target);
        }
    }
    QScrollArea::changeEvent(event);
}

bool ChatView::viewportEvent(QEvent *event)
{
    if (event->type() == QEvent::Resize)
        for (const auto &entry : std::as_const(m_entries))
            if (entry.kind == Kind::User) fitBubble(entry);
    return QScrollArea::viewportEvent(event);
}
