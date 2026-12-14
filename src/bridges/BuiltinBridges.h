// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QByteArray>
#include <QString>

namespace agt::bridges {

// Registers all 7 built-in IGameBridge factories, runtime asset providers,
// startup cleanup sweepers, and profile probes into agt::spi::BridgeRegistry.
// Idempotent and thread-safe.
void registerBuiltinBridges();

// Convenience wrapper that ensures built-in assets are registered before lookup.
QByteArray runtimeAssetBytes(const QString &key);

} // namespace agt::bridges
