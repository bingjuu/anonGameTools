#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Internal shared helpers between MToolTranslationStore.cpp and MToolTranslationStore_Export.cpp.

#include "mtool/MToolTranslationStore.h"

#include <cstddef>

namespace mtool_detail {

void replayNdjsonJournal(const QString &journalPath, MToolDictionary &dict, size_t &skippedUntranslated);

} // namespace mtool_detail
