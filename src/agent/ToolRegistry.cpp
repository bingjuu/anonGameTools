// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "agent/ToolRegistry.h"
#include "detail/ToolSpecRegistration.h"

#include <QCoreApplication>
#include <algorithm>
#include <numeric>

namespace agt::agent {

namespace {

struct StaticPresentationRegistrar {
    StaticPresentationRegistrar()
    {
        ToolRegistry::ensurePresentationBridge();
    }
};

const StaticPresentationRegistrar s_staticPresentationRegistrar;

} // namespace

ToolRegistry::ToolRegistry(bool loadBuiltins)
{
    m_index.max_load_factor(0.5f);
    if (loadBuiltins) {
        detail::registerGameDataToolSpecs(*this);
        detail::registerBridgeInspectToolSpecs(*this);
        detail::registerBridgeActionToolSpecs(*this);
        detail::registerAppToolSpecs(*this);
        detail::registerMemoryToolSpecs(*this);
    }
}

ToolRegistry &ToolRegistry::instance()
{
    static ToolRegistry s_instance(/*loadBuiltins=*/true);
    return s_instance;
}

void ToolRegistry::ensurePresentationBridge()
{
    agt::llm_meta::setToolMetaResolver([](const QString &tool, const QJsonObject &summary) {
        return ToolRegistry::instance().resolveDisplayMeta(tool, summary);
    });
}

void ToolRegistry::rebuildIndex()
{
    m_index.clear();
    m_index.max_load_factor(0.5f);
    m_index.reserve(m_specs.size());
    for (size_t i = 0; i < m_specs.size(); ++i) {
        m_index.emplace(m_specs[i].name, i);
    }
}

void ToolRegistry::registerTool(ToolSpec spec)
{
    const auto existing = m_index.find(spec.name);
    if (existing != m_index.end()) {
        const size_t idx = existing->second;
        const bool orderChanged = (m_specs[idx].schemaOrder != spec.schemaOrder);
        m_specs[idx] = std::move(spec);
        if (!orderChanged) {
            return;
        }
    } else if (m_specs.empty() || spec.schemaOrder >= m_specs.back().schemaOrder) {
        const size_t idx = m_specs.size();
        const QString key = spec.name;
        m_specs.push_back(std::move(spec));
        m_meta.push_back(EntryMeta{m_nextSeq++});
        m_index.emplace(key, idx);
        return;
    } else {
        m_specs.push_back(std::move(spec));
        m_meta.push_back(EntryMeta{m_nextSeq++});
    }

    std::vector<size_t> order(m_specs.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(), [this](size_t a, size_t b) {
        if (m_specs[a].schemaOrder != m_specs[b].schemaOrder) {
            return m_specs[a].schemaOrder < m_specs[b].schemaOrder;
        }
        return m_meta[a].seq < m_meta[b].seq;
    });

    std::vector<ToolSpec> sortedSpecs;
    std::vector<EntryMeta> sortedMeta;
    sortedSpecs.reserve(m_specs.size());
    sortedMeta.reserve(m_meta.size());
    for (size_t idx : order) {
        sortedSpecs.push_back(std::move(m_specs[idx]));
        sortedMeta.push_back(m_meta[idx]);
    }
    m_specs = std::move(sortedSpecs);
    m_meta = std::move(sortedMeta);
    rebuildIndex();
}

bool ToolRegistry::unregisterTool(const QString &name)
{
    const auto it = m_index.find(name);
    if (it == m_index.end()) return false;
    const size_t idx = it->second;
    m_specs.erase(m_specs.begin() + static_cast<std::ptrdiff_t>(idx));
    m_meta.erase(m_meta.begin() + static_cast<std::ptrdiff_t>(idx));
    rebuildIndex();
    return true;
}

const ToolSpec *ToolRegistry::find(const QString &name, size_t *probesOut) const
{
    if (m_index.empty()) {
        if (probesOut) *probesOut = 0;
        return nullptr;
    }
    const size_t bucketIdx = m_index.bucket(name);
    size_t probes = 0;
    for (auto it = m_index.begin(bucketIdx), end = m_index.end(bucketIdx); it != end; ++it) {
        ++probes;
        if (it->first == name) {
            if (probesOut) *probesOut = probes;
            return &m_specs[it->second];
        }
    }
    if (probesOut) *probesOut = qMax<size_t>(1, probes);
    return nullptr;
}

QStringList ToolRegistry::allowedTools(const ToolAvailabilityContext &ctx) const
{
    QStringList out;
    out.reserve(static_cast<int>(m_specs.size()));
    for (const ToolSpec &spec : m_specs) {
        if (spec.isAvailable(ctx)) {
            out.append(spec.name);
        }
    }
    return out;
}

QJsonArray ToolRegistry::buildToolDefinitions(const ToolAvailabilityContext &availCtx,
                                              const ToolSchemaContext &schemaCtx) const
{
    QJsonArray tools;
    for (const ToolSpec &spec : m_specs) {
        if (!spec.isAvailable(availCtx)) continue;
        const QString desc = spec.descriptionBuilder ? spec.descriptionBuilder(schemaCtx) : QString();
        const QJsonObject params = spec.parametersBuilder
            ? spec.parametersBuilder(schemaCtx)
            : QJsonObject{
                  {QStringLiteral("type"), QStringLiteral("object")},
                  {QStringLiteral("properties"), QJsonObject{}},
                  {QStringLiteral("required"), QJsonArray{}}
              };
        tools.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"), QJsonObject{
                {QStringLiteral("name"), spec.name},
                {QStringLiteral("description"), desc},
                {QStringLiteral("parameters"), params}
            }}
        });
    }
    return tools;
}

QStringList ToolRegistry::confirmationGatedToolNames() const
{
    QStringList names;
    for (const ToolSpec &spec : m_specs) {
        if (spec.listInConfirmationPrompt) {
            names.append(spec.name);
        }
    }
    return names;
}

QString ToolRegistry::routeFor(const QString &name) const
{
    const ToolSpec *spec = find(name);
    return spec ? spec->bridgeRoute : QString();
}

agt::llm_meta::ToolDisplayMeta ToolRegistry::resolveDisplayMeta(const QString &tool,
                                                                const QJsonObject &summary) const
{
    if (tool == QLatin1String("check-in")) {
        return {QString(), QString(), QStringLiteral("Keep going?"), QStringLiteral("要继续吗？")};
    }
    const ToolSpec *spec = find(tool);
    if (!spec) {
        return {};
    }
    const BilingualTitle ct = spec->resolveConfirmTitle(summary);
    return {spec->displayLabelEn, spec->displayLabelZh, ct.en, ct.zh};
}

ToolRegistry::ScopedRegistration::ScopedRegistration(ToolRegistry &registry, ToolSpec spec)
    : m_registry(registry)
    , m_name(spec.name)
{
    if (const ToolSpec *prev = m_registry.find(m_name)) {
        m_previous = *prev;
    }
    m_registry.registerTool(std::move(spec));
}

ToolRegistry::ScopedRegistration::~ScopedRegistration()
{
    if (m_previous.has_value()) {
        m_registry.registerTool(std::move(*m_previous));
    } else {
        m_registry.unregisterTool(m_name);
    }
}

} // namespace agt::agent

static void agtRegisterAgentToolMetaOnStartup()
{
    agt::agent::ToolRegistry::ensurePresentationBridge();
}
Q_COREAPP_STARTUP_FUNCTION(agtRegisterAgentToolMetaOnStartup)
