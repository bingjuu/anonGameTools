#pragma once
#include <QSyntaxHighlighter>
#include <QTextCharFormat>

// 术语表编辑器着色：XUnity 以每行第一个 '=' 分隔「原文=译文」；去空白后以 // 开头的行整行按注释着色。
// 颜色取 Apple 系统色的浅 / 深两套：原文橙色加粗、等号灰、译文蓝、注释绿。
class GlossaryHighlighter final : public QSyntaxHighlighter
{
public:
    explicit GlossaryHighlighter(QTextDocument *document) : QSyntaxHighlighter(document) {}

    void setTheme(bool dark)
    {
        m_source.setForeground(QColor(dark ? "#FF9F0A" : "#C93400"));
        m_source.setFontWeight(QFont::Bold);
        m_equals.setForeground(QColor("#8E8E93"));
        m_target.setForeground(QColor(dark ? "#0A84FF" : "#0068D1"));
        m_comment.setForeground(QColor(dark ? "#30D158" : "#248A3D"));
        rehighlight();
    }

protected:
    void highlightBlock(const QString &text) override
    {
        if (text.trimmed().startsWith(QLatin1String("//"))) {
            setFormat(0, int(text.size()), m_comment);
            return;
        }
        const int split = int(text.indexOf(QLatin1Char('=')));
        if (split < 0) return;
        setFormat(0, split, m_source);
        setFormat(split, 1, m_equals);
        setFormat(split + 1, int(text.size()) - split - 1, m_target);
    }

private:
    QTextCharFormat m_source, m_equals, m_target, m_comment;
};
