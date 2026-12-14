// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "llm/ILlmProtocolAdapter.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <initializer_list>

namespace llm::detail {

inline const QRegularExpression &thinkEndRegex()
{
    static const QRegularExpression re(QStringLiteral(R"(</think(?:ing)?>)"), QRegularExpression::CaseInsensitiveOption);
    return re;
}

inline const QRegularExpression &thinkOpenRegex()
{
    static const QRegularExpression re(QStringLiteral(R"(<think(?:ing)?>)"), QRegularExpression::CaseInsensitiveOption);
    return re;
}

inline const QRegularExpression &thinkStartRegex()
{
    static const QRegularExpression re(QStringLiteral(R"(^\s*<think(?:ing)?>)"), QRegularExpression::CaseInsensitiveOption);
    return re;
}

// Inline <think>: only splits reasoning when an opening <think>/<thinking> precedes the last closing tag.
inline bool findValidatedThinkEnd(const QString &s, QRegularExpressionMatch *outMatch)
{
    QRegularExpressionMatch endMatch;
    if (s.lastIndexOf(thinkEndRegex(), -1, &endMatch) < 0) return false;
    const QRegularExpressionMatch openMatch = thinkOpenRegex().match(s);
    if (!openMatch.hasMatch() || openMatch.capturedStart() >= endMatch.capturedStart()) return false;
    if (outMatch) *outMatch = endMatch;
    return true;
}

inline void applyInlineThinkSplit(Result &result)
{
    QRegularExpressionMatch match;
    if (findValidatedThinkEnd(result.text, &match)) {
        if (result.reasoning.isEmpty()) {
            result.reasoning = result.text.left(match.capturedStart()).remove(thinkStartRegex()).trimmed();
        }
        result.text = result.text.mid(match.capturedEnd());
    }
}

inline QString stripVisibleThink(const QString &content)
{
    QRegularExpressionMatch match;
    if (findValidatedThinkEnd(content, &match)) return content.mid(match.capturedEnd());
    return content.contains(thinkStartRegex()) ? QString() : content;
}

// Any JSON literal (including scalars) -> QJsonValue; non-JSON text kept verbatim as string.
inline QJsonValue jsonValue(const QString &text)
{
    QJsonParseError error;
    const QJsonArray wrapped = QJsonDocument::fromJson("[" + text.toUtf8() + "]", &error).array();
    return error.error == QJsonParseError::NoError && wrapped.size() == 1 ? wrapped.first() : QJsonValue(text);
}

struct ImageAttachment {
    QString mime;
    QString base64;
};

// Extracts both singular `_image` and plural `_images` attachments, removing them from `message`.
inline QList<ImageAttachment> extractImages(QJsonObject &message)
{
    QList<ImageAttachment> out;
    const QJsonObject single = message.take(QStringLiteral("_image")).toObject();
    const QString b64 = single.value(QStringLiteral("base64")).toString();
    if (!b64.isEmpty()) {
        out.append({single.value(QStringLiteral("mime")).toString(QStringLiteral("image/jpeg")), b64});
    }
    const QJsonArray many = message.take(QStringLiteral("_images")).toArray();
    for (const QJsonValue &v : many) {
        const QJsonObject obj = v.toObject();
        const QString itemB64 = obj.value(QStringLiteral("base64")).toString();
        if (!itemB64.isEmpty()) {
            out.append({obj.value(QStringLiteral("mime")).toString(QStringLiteral("image/jpeg")), itemB64});
        }
    }
    return out;
}

inline void mergeAdjacentTurn(QJsonArray &turns, const QString &turnRole, const char *field, const QJsonArray &items)
{
    if (items.isEmpty()) return;
    const QLatin1String fieldKey(field);
    if (!turns.isEmpty() && turns.last().toObject().value(QStringLiteral("role")).toString() == turnRole) {
        QJsonObject last = turns.last().toObject();
        QJsonArray merged = last.value(fieldKey).toArray();
        for (const QJsonValue &item : items) merged.append(item);
        last[fieldKey] = merged;
        turns[turns.size() - 1] = last;
    } else {
        turns.append(QJsonObject{{QStringLiteral("role"), turnRole}, {fieldKey, items}});
    }
}

inline QJsonArray buildCanonicalToolCalls(const QList<ToolCall> &toolCalls)
{
    QJsonArray calls;
    for (const ToolCall &call : toolCalls) {
        calls.append(QJsonObject{
            {QStringLiteral("id"), call.id},
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), call.name}, {QStringLiteral("arguments"), call.arguments}}}
        });
    }
    return calls;
}

inline int sumUsageTokens(const QJsonObject &root, const char *usageField, std::initializer_list<const char *> keys)
{
    const QJsonValue usageVal = root.value(QLatin1String(usageField));
    if (!usageVal.isObject()) return -1;
    const QJsonObject usageObj = usageVal.toObject();
    int total = 0;
    for (const char *key : keys) total += usageObj.value(QLatin1String(key)).toInt();
    return total;
}

inline bool isStreamErrorEvent(const QJsonObject &root, const QString &type)
{
    return type == QLatin1String("error")
        || type == QLatin1String("response.failed")
        || root.value(QStringLiteral("error")).isObject();
}

inline void consumeTrailingSseLine(ILlmStreamSession &session, const QByteArray &rawBuffer)
{
    const QByteArray trimmed = rawBuffer.trimmed();
    if (!trimmed.startsWith("data:")) return;
    const QJsonObject root = QJsonDocument::fromJson(trimmed.mid(5)).object();
    if (!root.isEmpty()) session.processEvent(root);
}

inline QStringList parseStandardModelIds(const QByteArray &body)
{
    QStringList ids;
    for (const QJsonValue &value : QJsonDocument::fromJson(body).object().value(QStringLiteral("data")).toArray()) {
        const QJsonValue id = value.toObject().value(QStringLiteral("id"));
        if (id.isString()) ids << id.toString();
    }
    return ids;
}

} // namespace llm::detail
