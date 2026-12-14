// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QJsonObject>
#include <QString>
#include <functional>

namespace agt::llm_meta {

struct ToolDisplayMeta {
    QString en;
    QString zh;
    QString confirmEn;
    QString confirmZh;
};

using ToolMetaResolver = std::function<ToolDisplayMeta(const QString &tool, const QJsonObject &summary)>;

void setToolMetaResolver(ToolMetaResolver resolver);
ToolDisplayMeta resolveToolDisplayMeta(const QString &tool, const QJsonObject &summary = {});

} // namespace agt::llm_meta
