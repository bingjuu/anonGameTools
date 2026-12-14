// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "ui_kit/SettingSpec.h"

#include <QVector>

namespace agt::appui::settings_schema {

const QVector<agt::uikit::SettingSpec> &allSettingSpecs();
const agt::uikit::SettingSpec &specByKey(const char *key);
const QVector<agt::uikit::SettingOption> &proxyModeOptions();
const QVector<agt::uikit::SettingOption> &seedListOptions();

} // namespace agt::appui::settings_schema
