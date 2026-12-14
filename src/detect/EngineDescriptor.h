// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "detect/EngineDetector.h"

#include <QList>
#include <QString>

namespace agt::detect {

struct EngineDescriptor {
    engine::EngineKind kind = engine::EngineKind::Unknown;
    engine::RuntimeFamily family = engine::RuntimeFamily::Unknown;
    const char *kindId = "";
    const char *displayNameZh = "";
    const char *displayNameEn = "";
    const char *hintString = "";
    const char *bridgeKey = "";
    const char *gameDataKey = "";
    const char *offlineCodecKey = "";
    const char *imageScannerKey = "";
    const char *saveFinderKey = "";
    const char *speedStrategyKey = "";
    bool supportsTranslation = false;
    bool supportsDemosaic = false;
    bool supportsNativeBridge = false;
    bool supportsSpeedhack = false;
    bool isNwjsCandidate = false;
    bool usesExternalBrowser = false;
};

const QList<EngineDescriptor> &allEngineDescriptors();
const EngineDescriptor *findEngineDescriptor(engine::EngineKind kind);
const EngineDescriptor *findEngineDescriptorById(const QString &kindId);
const EngineDescriptor *findEngineDescriptorByHint(const QString &hint);
QString descriptorDisplayName(engine::EngineKind kind, int language);

} // namespace agt::detect
