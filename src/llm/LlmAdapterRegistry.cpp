// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "llm/LlmAdapterRegistry.h"

#include "detail/LlmAnthropicAdapter.h"
#include "detail/LlmChatAdapter.h"
#include "detail/LlmGeminiAdapter.h"
#include "detail/LlmResponsesAdapter.h"

#include <array>
#include <atomic>

namespace llm {
namespace {

int formatIndex(ApiFormat format)
{
    const int idx = static_cast<int>(format);
    return (idx >= 0 && idx < LlmAdapterRegistry::kFormatCount) ? idx : 0;
}

const std::array<const ILlmProtocolAdapter *, LlmAdapterRegistry::kFormatCount> &builtinSlots()
{
    static const detail::LlmChatAdapter chat;
    static const detail::LlmResponsesAdapter responses;
    static const detail::LlmAnthropicAdapter anthropic;
    static const detail::LlmGeminiAdapter gemini;
    static const std::array<const ILlmProtocolAdapter *, LlmAdapterRegistry::kFormatCount> table = {
        &chat, &responses, &anthropic, &gemini
    };
    return table;
}

std::array<std::atomic<const ILlmProtocolAdapter *>, LlmAdapterRegistry::kFormatCount> &activeSlots()
{
    static const auto &builtins = builtinSlots();
    static std::array<std::atomic<const ILlmProtocolAdapter *>, LlmAdapterRegistry::kFormatCount> table{{
        builtins[0], builtins[1], builtins[2], builtins[3]
    }};
    return table;
}

} // namespace

const ILlmProtocolAdapter &LlmAdapterRegistry::adapter(ApiFormat format)
{
    return *activeSlots()[static_cast<size_t>(formatIndex(format))].load(std::memory_order_acquire);
}

const ILlmProtocolAdapter &LlmAdapterRegistry::builtinAdapter(ApiFormat format)
{
    return *builtinSlots()[static_cast<size_t>(formatIndex(format))];
}

const ILlmProtocolAdapter *LlmAdapterRegistry::byKey(const QString &key)
{
    if (key.isEmpty()) return nullptr;
    auto &table = activeSlots();
    for (int i = 0; i < kFormatCount; ++i) {
        const ILlmProtocolAdapter *candidate = table[static_cast<size_t>(i)].load(std::memory_order_acquire);
        if (candidate && key == candidate->key()) return candidate;
    }
    return nullptr;
}

const ILlmProtocolAdapter *LlmAdapterRegistry::swapAdapter(ApiFormat format, const ILlmProtocolAdapter *replacement)
{
    const size_t idx = static_cast<size_t>(formatIndex(format));
    const ILlmProtocolAdapter *target = replacement ? replacement : builtinSlots()[idx];
    return activeSlots()[idx].exchange(target, std::memory_order_acq_rel);
}

LlmAdapterRegistry::ScopedOverride::ScopedOverride(ApiFormat format, const ILlmProtocolAdapter *replacement)
    : m_format(format)
    , m_previous(swapAdapter(format, replacement))
{}

LlmAdapterRegistry::ScopedOverride::~ScopedOverride()
{
    swapAdapter(m_format, m_previous);
}

} // namespace llm
