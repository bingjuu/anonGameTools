// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>
#include <optional>

namespace llm {

enum class AnthropicThinkingMode {
    Adaptive,           // Claude 4.6 / 4.7+ / 5+
    LegacyBudgetOnly,   // Claude 3.x / 4.0 / 4.1 / Sonnet & Haiku 4.5
    LegacyBudgetEffort, // Claude Opus 4.5 (budget_tokens + output_config.effort)
};

enum class GeminiThinkingMode {
    Level,              // Gemini 3+ / 4+ (thinkingLevel)
    Budget,             // Gemini 2.5 (thinkingBudget)
};

struct ModelCapabilities {
    AnthropicThinkingMode anthropicThinkingMode = AnthropicThinkingMode::Adaptive;
    bool anthropicCapXHighToHigh = false;
    bool anthropicCapMaxToHigh = false;
    bool omitTemperatureWhenThinking = true;

    GeminiThinkingMode geminiThinkingMode = GeminiThinkingMode::Level;
    int geminiBudgetFloor = 0;               // 128 for Gemini 2.5 Pro, 0 for Flash
    bool geminiSupportsMinimalLevel = false; // Gemini 3.0 / 3.1 Flash
    bool geminiMediumMapsToHigh = false;     // Gemini 3.0 Pro (not 3.1 Pro)
    bool supportsXHighLevel = false;         // Neon / Hydrogen
    bool geminiUseJsonSchema = true;

    std::optional<double> preferredTopP;     // 0.8 for Sakura / GalTransl translation models
    bool supportsVision = true;              // Advisory only; false for text-only translation models
};

class ModelCapabilityTable {
public:
    static ModelCapabilities resolve(const QString &model);
};

} // namespace llm
