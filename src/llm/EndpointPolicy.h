// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "foundation/ConfigManager.h"
#include "llm/LlmApi.h"

#include <QList>
#include <QString>

namespace agt::llm_policy {

struct BuiltInModel {
    const char *displayName;
    const char *fileName;
    const char *alias;
    const char *downloadUrl;
    const char *descZh;
    const char *descEn;
    const char *mmprojFileName = nullptr;
    const char *mmprojDownloadUrl = nullptr;
    const char *expectedSha256 = nullptr;
    const char *mmprojExpectedSha256 = nullptr;
};

struct EffectiveEndpoint {
    QString apiAddress;
    llm::ApiFormat format = llm::ApiFormat::Chat;
    QString modelName;
    bool allowEmptyKey = false;
    bool isBuiltInLocal = false;
};

inline constexpr const char *kDefaultModelUrl =
    "https://huggingface.co/SakuraLLM/GalTransl-v4-4B-2601/resolve/d56c8770a37d93b2bd408a13ddd24d55c53f8578/Galtransl-v4-4B-2601-Q5_K_S.gguf";
inline constexpr const char *kDefaultModelFileName =
    "Galtransl-v4-4B-2601-Q5_K_S.gguf";

const QList<BuiltInModel> &builtInModels();
const QList<BuiltInModel> &builtInVlmModels();
const BuiltInModel *findBuiltInModel(const QString &fileName);
const BuiltInModel *findBuiltInVlmModel(const QString &fileName);
const BuiltInModel *findAnyBuiltInModel(const QString &fileName);
QString normalizeModelFileName(const QString &raw);
QString normalizeVlmModelFileName(const QString &raw);
int defaultVlmPort(const AppConfig &cfg);
QString localModelAlias(const AppConfig &cfg);
bool isLoopbackHostUrl(const QString &url);
EffectiveEndpoint effectiveEndpoint(const AppConfig &cfg);

} // namespace agt::llm_policy
