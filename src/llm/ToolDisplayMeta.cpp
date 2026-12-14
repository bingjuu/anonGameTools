// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "llm/ToolDisplayMeta.h"

#include <mutex>

namespace agt::llm_meta {

namespace {

struct ResolverSlot {
    std::mutex mutex;
    ToolMetaResolver resolver;
};

ResolverSlot &resolverSlot()
{
    static ResolverSlot slot;
    return slot;
}

} // namespace

void setToolMetaResolver(ToolMetaResolver resolver)
{
    auto &slot = resolverSlot();
    std::lock_guard<std::mutex> lock(slot.mutex);
    slot.resolver = std::move(resolver);
}

ToolDisplayMeta resolveToolDisplayMeta(const QString &tool, const QJsonObject &summary)
{
    ToolMetaResolver fn;
    {
        auto &slot = resolverSlot();
        std::lock_guard<std::mutex> lock(slot.mutex);
        fn = slot.resolver;
    }
    return fn ? fn(tool, summary) : ToolDisplayMeta{};
}

} // namespace agt::llm_meta
