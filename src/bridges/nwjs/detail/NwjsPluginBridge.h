#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detect/EngineDetector.h"

#include <QByteArray>
#include <QList>
#include <QString>
#include <cstdint>
#include <functional>

enum class NwjsFlavor : uint8_t {
    NotNwjs = 0,
    Normal,
    SdkCandidate,
    SdkConfirmed
};

struct NwjsPatchedFile {
    QString target;
    QString backup;
};

struct NwjsMountSession {
    QString gameDir;
    QString mode; // "rpgmaker-plugins" | "nwjs-package" | "nwjs-html"
    QString pluginFile;
    QString createdPluginDir;
    QList<NwjsPatchedFile> patchedFiles;
    QString handshakePath;
    QString sessionId;
    QString token;

    bool isMounted() const { return !gameDir.isEmpty() && !mode.isEmpty(); }
};

class NwjsPluginBridge
{
public:
    static constexpr qint64 kSdkResourcesPakThresholdBytes = 8LL * 1024 * 1024;
    static constexpr int kProbeChunkSizeBytes = 64 * 1024;
    static constexpr int kProbeOverlapBytes = 64;

    static QString defaultProbeCachePath();
    static QString defaultCleanupRegistryPath();

    // Tier 1: O(1) metadata + probe cache lookup. Never reads large binaries on the UI thread.
    static NwjsFlavor detectFlavor(const engine::EngineProfile &profile,
                                   const QString &cachePathOverride = {});

    // Tier 2: Background 64KB rolling-buffer scan for DevTools symbols, persisting to probe cache.
    static void probeBinaryAsync(const engine::EngineProfile &profile,
                                 const QString &cachePathOverride = {},
                                 std::function<void(NwjsFlavor)> onDone = {});

    // Synchronous 64KB rolling-buffer scanner (used by Tier 2 worker and unit tests).
    static NwjsFlavor scanBinaryForDevToolsSync(const QString &binaryPath);

    static void recordProbeResult(const engine::EngineProfile &profile,
                                  NwjsFlavor flavor,
                                  const QString &cachePathOverride = {});

    static QString loadPluginShellScript();
    static QString buildCombinedPluginScript();

    // Preserves UTF-8 BOM, header/block comments (even containing ']'), line endings, trailing commas.
    // Idempotently strips any prior "_anongametools_bridge" entry before appending ours.
    static QByteArray patchPluginsJsBytes(const QByteArray &originalBytes,
                                          QString *errorOut = nullptr);

    static bool mountSession(const engine::EngineProfile &profile,
                             NwjsMountSession &outSession,
                             QString *errorOut = nullptr,
                             const QString &cleanupRegistryOverride = {});

    static bool unmountSession(const NwjsMountSession &session,
                               QString *errorOut = nullptr,
                               const QString &cleanupRegistryOverride = {});

    static int sweepPendingCleanups(const QString &cleanupRegistryOverride = {});
};
