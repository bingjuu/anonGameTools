// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "agent/ToolRegistry.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace agt::agent::detail {

inline QJsonObject stringType()
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}};
}

inline QJsonObject described(const char *type, const QString &description)
{
    return QJsonObject{
        {QStringLiteral("type"), QLatin1String(type)},
        {QStringLiteral("description"), description}
    };
}

inline QJsonObject offsetProp()
{
    return described("integer", QStringLiteral("Paging offset, default 0; e.g. 20 for the second page."));
}

inline QJsonObject objectIdProp()
{
    return described("string", QStringLiteral("An objectId returned by a tool in this session, copied exactly; e.g. if find_objects returned \"objectId\":\"a1b2\", pass \"a1b2\"."));
}

inline QJsonObject valueProp()
{
    const QJsonObject str = stringType();
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("description"), QStringLiteral("Exactly one of: text / null / objectId. "
            "text keeps integer and decimal precision as text, e.g. {\"text\":\"9999\"}; {\"null\":true} means a null value; {\"objectId\":\"a1b2\"} may only reference an object observed in this session.")},
        {QStringLiteral("properties"), QJsonObject{
            {QStringLiteral("text"), str},
            {QStringLiteral("null"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
            {QStringLiteral("objectId"), str}
        }}
    };
}

inline QJsonObject pathProp()
{
    const QJsonObject str = stringType();
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("array")},
        {QStringLiteral("items"), QJsonObject{
            {QStringLiteral("anyOf"), QJsonArray{
                str,
                QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), QJsonObject{
                        {QStringLiteral("index"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                        {QStringLiteral("key"), str}
                    }}
                }
            }}
        }},
        {QStringLiteral("description"), QStringLiteral("Member or collection path: member names as strings, collection steps as {\"index\":0} or {\"key\":\"coins\"}, "
            "e.g. [\"data\",{\"index\":0},\"cash\"]. Non-empty; give either this or member.")}
    };
}

inline QJsonObject makeParameters(const QJsonObject &properties, const QJsonArray &required = {})
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), properties},
        {QStringLiteral("required"), required}
    };
}

void registerBridgeInspectToolSpecs(ToolRegistry &reg);
void registerBridgeActionToolSpecs(ToolRegistry &reg);
void registerGameDataToolSpecs(ToolRegistry &reg);
void registerAppToolSpecs(ToolRegistry &reg);
void registerMemoryToolSpecs(ToolRegistry &reg);

} // namespace agt::agent::detail
