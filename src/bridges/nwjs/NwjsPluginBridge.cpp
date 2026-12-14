// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/NwjsPluginBridge.h"
#include "detail/NwjsPluginBridgeInternal.h"
#include "bridge_runtime_js.h"
#include "bridge_spi/PendingMountRegistry.h"
#include "detect/EngineDescriptor.h"
#include "nwjs_plugin_shell_js.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QtConcurrent/QtConcurrent>
#include <algorithm>

using namespace nwjs_detail;

namespace {

QMutex &probeCacheMutex()
{
    static QMutex m;
    return m;
}

bool isNwjsEngineKind(engine::EngineKind kind)
{
    const auto *desc = agt::detect::findEngineDescriptor(kind);
    return desc && desc->isNwjsCandidate;
}

QString resolveProbeBinaryPath(const engine::EngineProfile &profile)
{
    if (profile.gameDir.isEmpty()) return {};
    const QDir dir(profile.gameDir);
    const QString nwDll = dir.filePath(QStringLiteral("nw.dll"));
    if (QFileInfo(nwDll).isFile()) return QDir::cleanPath(QFileInfo(nwDll).absoluteFilePath());
    if (!profile.targetPath.isEmpty() && QFileInfo(profile.targetPath).isFile()) {
        return QDir::cleanPath(QFileInfo(profile.targetPath).absoluteFilePath());
    }
    const QString gameExe = dir.filePath(QStringLiteral("Game.exe"));
    if (QFileInfo(gameExe).isFile()) return QDir::cleanPath(QFileInfo(gameExe).absoluteFilePath());
    const QString nwExe = dir.filePath(QStringLiteral("nw.exe"));
    if (QFileInfo(nwExe).isFile()) return QDir::cleanPath(QFileInfo(nwExe).absoluteFilePath());
    return {};
}

} // namespace

QString NwjsPluginBridge::defaultProbeCachePath()
{
    return runtimeDirPath() + QStringLiteral("/nwjs_probe_cache.json");
}

QString NwjsPluginBridge::defaultCleanupRegistryPath()
{
    return agt::session::PendingMountRegistry::defaultStorePath();
}

NwjsFlavor NwjsPluginBridge::detectFlavor(const engine::EngineProfile &profile, const QString &cachePathOverride)
{
    if (!isNwjsEngineKind(profile.kind) || profile.gameDir.isEmpty()) {
        return NwjsFlavor::NotNwjs;
    }

    // Require at least one NW.js runtime artifact; Electron-wrapped MV/MZ (resources/electron.asar or app.asar
    // without any nw.* binary/pak) must stay on CDP as NotNwjs.
    const QDir dir(profile.gameDir);
    const bool hasNwRuntime = QFileInfo(dir.filePath(QStringLiteral("nw.dll"))).isFile()
        || QFileInfo(dir.filePath(QStringLiteral("nw.pak"))).isFile()
        || QFileInfo(dir.filePath(QStringLiteral("nw_elf.dll"))).isFile()
        || QFileInfo(dir.filePath(QStringLiteral("nw_100_percent.pak"))).isFile();
    if (!hasNwRuntime) {
        return NwjsFlavor::NotNwjs;
    }

    const QString binaryPath = resolveProbeBinaryPath(profile);
    const QString cachePath = cachePathOverride.isEmpty() ? defaultProbeCachePath() : cachePathOverride;

    // Tier 1a: O(1) probe cache lookup validated by exact fileSize + mtimeUtcMs
    if (!binaryPath.isEmpty()) {
        const QFileInfo binInfo(binaryPath);
        if (binInfo.isFile()) {
            const QString key = normalizeDirKey(binaryPath);
            const qint64 size = binInfo.size();
            const qint64 mtimeUtcMs = binInfo.lastModified().toUTC().toMSecsSinceEpoch();

            QMutexLocker locker(&probeCacheMutex());
            const QJsonObject root = readJsonObjectFile(cachePath);
            if (root.contains(key)) {
                const QJsonObject entry = root.value(key).toObject();
                if (entry.value(QStringLiteral("fileSize")).toInteger(-1) == size
                    && entry.value(QStringLiteral("mtimeUtcMs")).toInteger(-1) == mtimeUtcMs) {
                    const QString flav = entry.value(QStringLiteral("flavor")).toString();
                    if (flav == QLatin1String("normal")) return NwjsFlavor::Normal;
                    if (flav == QLatin1String("sdk-confirmed")) return NwjsFlavor::SdkConfirmed;
                }
            }
        }
    }

    // Tier 1b: O(1) file metadata heuristic (NEVER reads large binaries)
    if (QFileInfo(dir.filePath(QStringLiteral("nw.pak"))).isFile()) {
        return NwjsFlavor::Normal;
    }
    const QFileInfo resPak(dir.filePath(QStringLiteral("resources.pak")));
    if (!resPak.isFile() || resPak.size() < kSdkResourcesPakThresholdBytes) {
        return NwjsFlavor::Normal;
    }
    return NwjsFlavor::SdkCandidate;
}

NwjsFlavor NwjsPluginBridge::scanBinaryForDevToolsSync(const QString &binaryPath)
{
    QFile file(binaryPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return NwjsFlavor::Normal;
    }

    static const QByteArray kDirectMarker = QByteArrayLiteral("DevToolsHttpHandler");
    static const QByteArray kPairA = QByteArrayLiteral("remote-debugging-port");
    static const QByteArray kPairB = QByteArrayLiteral("devtools_frontend");

    bool sawPairA = false;
    bool sawPairB = false;

    QByteArray chunk(kProbeChunkSizeBytes, Qt::Uninitialized);
    QByteArray prevTail;
    prevTail.reserve(kProbeOverlapBytes);
    QByteArray window;
    window.reserve(kProbeChunkSizeBytes + kProbeOverlapBytes);

    while (!file.atEnd()) {
        const qint64 n = file.read(chunk.data(), kProbeChunkSizeBytes);
        if (n <= 0) break;

        window.clear();
        if (!prevTail.isEmpty()) window.append(prevTail);
        window.append(chunk.constData(), static_cast<qsizetype>(n));

        if (window.indexOf(kDirectMarker) >= 0) {
            return NwjsFlavor::SdkConfirmed;
        }
        if (!sawPairA && window.indexOf(kPairA) >= 0) {
            sawPairA = true;
        }
        if (!sawPairB && window.indexOf(kPairB) >= 0) {
            sawPairB = true;
        }
        if (sawPairA && sawPairB) {
            return NwjsFlavor::SdkConfirmed;
        }

        const qsizetype keep = std::min<qsizetype>(kProbeOverlapBytes, window.size());
        prevTail = window.right(keep);
    }

    return NwjsFlavor::Normal;
}

void NwjsPluginBridge::recordProbeResult(const engine::EngineProfile &profile,
                                         NwjsFlavor flavor,
                                         const QString &cachePathOverride)
{
    if (!isNwjsEngineKind(profile.kind)) return;
    if (flavor != NwjsFlavor::Normal && flavor != NwjsFlavor::SdkConfirmed) return;

    const QString binaryPath = resolveProbeBinaryPath(profile);
    if (binaryPath.isEmpty()) return;
    const QFileInfo binInfo(binaryPath);
    if (!binInfo.isFile()) return;

    const QString cachePath = cachePathOverride.isEmpty() ? defaultProbeCachePath() : cachePathOverride;
    const QString key = normalizeDirKey(binaryPath);
    const QJsonObject entry{
        {QStringLiteral("fileSize"), binInfo.size()},
        {QStringLiteral("mtimeUtcMs"), binInfo.lastModified().toUTC().toMSecsSinceEpoch()},
        {QStringLiteral("flavor"), flavor == NwjsFlavor::SdkConfirmed ? QStringLiteral("sdk-confirmed") : QStringLiteral("normal")}
    };

    QMutexLocker locker(&probeCacheMutex());
    QJsonObject root = readJsonObjectFile(cachePath);
    root.insert(key, entry);
    writeBytesAtomic(cachePath, QJsonDocument(root).toJson(QJsonDocument::Compact), nullptr);
}

void NwjsPluginBridge::probeBinaryAsync(const engine::EngineProfile &profile,
                                        const QString &cachePathOverride,
                                        std::function<void(NwjsFlavor)> onDone)
{
    const QString binaryPath = resolveProbeBinaryPath(profile);
    if (!isNwjsEngineKind(profile.kind) || binaryPath.isEmpty()) {
        const NwjsFlavor result = isNwjsEngineKind(profile.kind) ? NwjsFlavor::Normal : NwjsFlavor::NotNwjs;
        if (onDone) onDone(result);
        return;
    }

    const QString cachePath = cachePathOverride.isEmpty() ? defaultProbeCachePath() : cachePathOverride;
    auto cb = std::move(onDone);
    (void)QtConcurrent::run([profile, binaryPath, cachePath, cb = std::move(cb)]() mutable {
        const NwjsFlavor flavor = scanBinaryForDevToolsSync(binaryPath);
        recordProbeResult(profile, flavor, cachePath);
        if (!cb) return;
        if (QCoreApplication *app = QCoreApplication::instance(); app && QThread::currentThread() != app->thread()) {
            QMetaObject::invokeMethod(app, [fn = std::move(cb), flavor]() { fn(flavor); }, Qt::QueuedConnection);
        } else {
            cb(flavor);
        }
    });
}

QString NwjsPluginBridge::loadPluginShellScript()
{
    return QString::fromUtf8(reinterpret_cast<const char *>(kNwjsPluginShellJsBytes),
                             static_cast<qsizetype>(kNwjsPluginShellJsSize));
}

QString NwjsPluginBridge::buildCombinedPluginScript()
{
    static const QString kBootTail = QStringLiteral(
        "\n(function () {\n"
        "  'use strict';\n"
        "  var r = typeof window !== 'undefined' ? window : (typeof self !== 'undefined' ? self : (typeof global !== 'undefined' ? global : this));\n"
        "  if (r && typeof r.__agtStartNwjsPluginServer === 'function') {\n"
        "    r.__agtStartNwjsPluginServer();\n"
        "  }\n"
        "})();\n");
    const QString webRuntime = QString::fromUtf8(reinterpret_cast<const char *>(kBridgeRuntimeJsBytes),
                                                 static_cast<qsizetype>(kBridgeRuntimeJsSize));
    return loadPluginShellScript() + QLatin1Char('\n') + webRuntime + kBootTail;
}
