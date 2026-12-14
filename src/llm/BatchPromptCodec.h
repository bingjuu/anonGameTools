// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "foundation/ConfigManager.h"
#include "llm/LlmApi.h"

#include <QJsonArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

namespace agt::llm_batch {

// Pure prompt builder: puts formatting constraints in *system and returns user/history JSON messages.
QJsonArray buildTranslationMessages(const AppConfig &cfg,
                                    const QString &text,
                                    const QList<QPair<QString, QString>> &history,
                                    const QString &glossaryBlock,
                                    QString *system);

// Pure response parser: parses batchCount JSON strings (optional line fallback when batch items have no newlines).
bool parseTranslationBatch(const llm::Result &r,
                           int batchCount,
                           QStringList *out,
                           bool allowLineFallback = false);

// Returns true for non-empty text consisting exclusively of Unicode punctuation, symbols, and whitespace.
bool isPunctuationOnlyText(const QString &text);

} // namespace agt::llm_batch
