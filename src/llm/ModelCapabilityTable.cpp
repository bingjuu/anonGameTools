// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "llm/ModelCapabilityTable.h"

namespace llm {
namespace {

struct ModelRule {
    const char *const *anyOf = nullptr;
    const char *const *allOf = nullptr;
    const char *const *noneOf = nullptr;
    void (*apply)(ModelCapabilities &) = nullptr;
};

bool matchesTokenListAny(const QString &lower, const char *const *tokens)
{
    if (!tokens) return true;
    for (const char *const *p = tokens; *p != nullptr; ++p) {
        if (lower.contains(QLatin1String(*p))) return true;
    }
    return false;
}

bool matchesTokenListAll(const QString &lower, const char *const *tokens)
{
    if (!tokens) return true;
    for (const char *const *p = tokens; *p != nullptr; ++p) {
        if (!lower.contains(QLatin1String(*p))) return false;
    }
    return true;
}

bool matchesTokenListNone(const QString &lower, const char *const *tokens)
{
    if (!tokens) return true;
    for (const char *const *p = tokens; *p != nullptr; ++p) {
        if (lower.contains(QLatin1String(*p))) return false;
    }
    return true;
}

// Ordered static token lists for capability rules (all lowercase; matched against lowercased model id).
constexpr const char *kAnthropicLegacyTokens[] = {
    "claude-3",
    "sonnet-4-0", "opus-4-0", "sonnet-4.0", "opus-4.0",
    "sonnet-4-20", "opus-4-20", "sonnet-4@", "opus-4@",
    "opus-4-1", "opus-4.1",
    "sonnet-4-5", "haiku-4-5", "opus-4-5",
    "sonnet-4.5", "haiku-4.5", "opus-4.5",
    nullptr
};
constexpr const char *kAnthropicOpus45Tokens[] = {"opus-4-5", "opus-4.5", nullptr};
constexpr const char *kAnthropic46Tokens[] = {"-4-6", "-4.6", nullptr};

constexpr const char *kGemini25Tokens[] = {"gemini-2.5", nullptr};
constexpr const char *kProTokens[] = {"pro", nullptr};
constexpr const char *kGemini3FlashTokens[] = {
    "gemini-3-flash", "gemini-3.0-flash", "gemini-3.1-flash", nullptr
};
constexpr const char *kGemini3ProTokens[] = {"gemini-3-pro", "gemini-3.0-pro", nullptr};
constexpr const char *kGemini31ProExclude[] = {"3.1-pro", nullptr};
constexpr const char *kXHighTokens[] = {"neon", "hydrogen", nullptr};
constexpr const char *kSakuraTokens[] = {"sakura", "galtransl", nullptr};

const ModelRule kCapabilityRules[] = {
    {kAnthropicLegacyTokens, nullptr, nullptr, [](ModelCapabilities &c) {
         c.anthropicThinkingMode = AnthropicThinkingMode::LegacyBudgetOnly;
     }},
    {kAnthropicOpus45Tokens, nullptr, nullptr, [](ModelCapabilities &c) {
         c.anthropicThinkingMode = AnthropicThinkingMode::LegacyBudgetEffort;
         c.anthropicCapXHighToHigh = true;
         c.anthropicCapMaxToHigh = true;
     }},
    {kAnthropic46Tokens, nullptr, nullptr, [](ModelCapabilities &c) {
         if (c.anthropicThinkingMode == AnthropicThinkingMode::Adaptive) {
             c.anthropicCapXHighToHigh = true;
             c.anthropicCapMaxToHigh = false;
         }
     }},
    {kGemini25Tokens, nullptr, nullptr, [](ModelCapabilities &c) {
         c.geminiThinkingMode = GeminiThinkingMode::Budget;
         c.geminiBudgetFloor = 0;
     }},
    {kGemini25Tokens, kProTokens, nullptr, [](ModelCapabilities &c) {
         c.geminiBudgetFloor = 128;
     }},
    {kGemini3FlashTokens, nullptr, nullptr, [](ModelCapabilities &c) {
         c.geminiSupportsMinimalLevel = true;
     }},
    {kGemini3ProTokens, nullptr, kGemini31ProExclude, [](ModelCapabilities &c) {
         c.geminiMediumMapsToHigh = true;
     }},
    {kXHighTokens, nullptr, nullptr, [](ModelCapabilities &c) {
         c.supportsXHighLevel = true;
     }},
    {kSakuraTokens, nullptr, nullptr, [](ModelCapabilities &c) {
         c.preferredTopP = 0.8;
         c.supportsVision = false;
     }},
};

} // namespace

ModelCapabilities ModelCapabilityTable::resolve(const QString &model)
{
    ModelCapabilities caps;
    if (model.isEmpty()) return caps;
    const QString lower = model.toLower();
    for (const ModelRule &rule : kCapabilityRules) {
        if (matchesTokenListAny(lower, rule.anyOf)
            && matchesTokenListAll(lower, rule.allOf)
            && matchesTokenListNone(lower, rule.noneOf)) {
            rule.apply(caps);
        }
    }
    return caps;
}

} // namespace llm
