// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>

namespace agt {

// Unified bilingual helper: lang == 0 selects English, otherwise Chinese (matches AppConfig::language).
inline QString bilingual(int lang, const char *zh, const char *en)
{
    return QString::fromUtf8(lang == 0 ? (en ? en : "") : (zh ? zh : ""));
}

} // namespace agt
