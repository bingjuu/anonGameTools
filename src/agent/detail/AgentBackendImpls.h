// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "agent/IAgentGameBackend.h"

#include <memory>

namespace agt::agent::detail {

std::unique_ptr<IAgentGameBackend> createWebCdpGameBackend(agt::spi::IGameBridge *bridge);
std::unique_ptr<IAgentGameBackend> createRenPyGameBackend(agt::spi::IGameBridge *bridge);

} // namespace agt::agent::detail
