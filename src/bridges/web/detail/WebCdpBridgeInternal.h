#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QString>

namespace webcdp_detail {

// Escape U+2028/U+2029 so compact UTF-8 JSON is always valid inside a JS expression literal.
inline QString jsonToJsLiteral(const QByteArray &compactJson)
{
    QString s = QString::fromUtf8(compactJson);
    s.replace(QChar(0x2028), QStringLiteral("\\u2028"));
    s.replace(QChar(0x2029), QStringLiteral("\\u2029"));
    return s;
}

inline QString jsStringLiteral(const QString &value)
{
    const QByteArray arr = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    // Strip outer '[' and ']' to obtain a valid JSON/JS quoted string literal
    return jsonToJsLiteral(arr.mid(1, arr.size() - 2));
}

} // namespace webcdp_detail
