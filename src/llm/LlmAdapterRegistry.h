// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "llm/ILlmProtocolAdapter.h"

#include <QString>

namespace llm {

// Central O(1) registry mapping ApiFormat -> ILlmProtocolAdapter.
class LlmAdapterRegistry {
public:
    static constexpr int kFormatCount = 4;

    static const ILlmProtocolAdapter &adapter(ApiFormat format);
    static const ILlmProtocolAdapter &builtinAdapter(ApiFormat format);
    static const ILlmProtocolAdapter *byKey(const QString &key);

    // RAII scoped override for unit tests; restores previous adapter on destruction.
    class ScopedOverride {
    public:
        ScopedOverride(ApiFormat format, const ILlmProtocolAdapter *replacement);
        ~ScopedOverride();
        ScopedOverride(const ScopedOverride &) = delete;
        ScopedOverride &operator=(const ScopedOverride &) = delete;

    private:
        ApiFormat m_format;
        const ILlmProtocolAdapter *m_previous = nullptr;
    };

private:
    static const ILlmProtocolAdapter *swapAdapter(ApiFormat format, const ILlmProtocolAdapter *replacement);
};

} // namespace llm
