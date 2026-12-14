// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "ui_kit/ThemeTokens.h"

#include <QSyntaxHighlighter>
#include <QTextCharFormat>

// 术语表编辑器着色：XUnity 以每行第一个 '=' 分隔「原文=译文」；去空白后以 // 开头的行整行按注释着色。
// 颜色统一来自 ThemeTokens 的浅 / 深两套语法色令牌。
class GlossaryHighlighter final : public QSyntaxHighlighter
{
public:
    explicit GlossaryHighlighter(QTextDocument *document) : QSyntaxHighlighter(document) {}

    void setTheme(bool dark)
    {
        const auto tokens = agt::uikit::syntaxTokens(dark);
        m_source.setForeground(tokens.source);
        m_source.setFontWeight(QFont::Bold);
        m_equals.setForeground(tokens.equals);
        m_target.setForeground(tokens.target);
        m_comment.setForeground(tokens.comment);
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
