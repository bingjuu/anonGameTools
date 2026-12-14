// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "agent/ToolSpec.h"
#include "llm/ToolDisplayMeta.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <optional>
#include <unordered_map>
#include <vector>

namespace agt::agent {

struct QStringHasher {
    size_t operator()(const QString &s) const noexcept
    {
        return static_cast<size_t>(qHash(s, 0x9e3779b9u));
    }
};

class ToolRegistry
{
public:
    explicit ToolRegistry(bool loadBuiltins = false);

    static ToolRegistry &instance();
    static void ensurePresentationBridge();

    void registerTool(ToolSpec spec);
    bool unregisterTool(const QString &name);

    const ToolSpec *find(const QString &name, size_t *probesOut = nullptr) const;
    const std::vector<ToolSpec> &orderedSpecs() const { return m_specs; }

    QStringList allowedTools(const ToolAvailabilityContext &ctx) const;
    QJsonArray buildToolDefinitions(const ToolAvailabilityContext &availCtx,
                                    const ToolSchemaContext &schemaCtx) const;
    QStringList confirmationGatedToolNames() const;
    QString routeFor(const QString &name) const;
    agt::llm_meta::ToolDisplayMeta resolveDisplayMeta(const QString &tool,
                                                      const QJsonObject &summary = {}) const;

    class ScopedRegistration
    {
    public:
        ScopedRegistration(ToolRegistry &registry, ToolSpec spec);
        ~ScopedRegistration();
        ScopedRegistration(const ScopedRegistration &) = delete;
        ScopedRegistration &operator=(const ScopedRegistration &) = delete;

    private:
        ToolRegistry &m_registry;
        QString m_name;
        std::optional<ToolSpec> m_previous;
    };

private:
    void rebuildIndex();

    struct EntryMeta {
        quint64 seq = 0;
    };

    std::vector<ToolSpec> m_specs;
    std::vector<EntryMeta> m_meta;
    std::unordered_map<QString, size_t, QStringHasher> m_index;
    quint64 m_nextSeq = 1;
};

} // namespace agt::agent
