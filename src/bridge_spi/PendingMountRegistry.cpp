// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "bridge_spi/PendingMountRegistry.h"

#include "foundation/AppPaths.h"
#include "foundation/SafeFs.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>

#include <memory>
#include <optional>
#include <utility>

namespace agt::session {

namespace {

QString cleanAbsoluteDir(const QString &dir)
{
    if (dir.trimmed().isEmpty()) return {};
    return QDir::cleanPath(QFileInfo(dir).absoluteFilePath());
}

QString entryKey(const QString &kind, const QString &gameDir)
{
    return kind.trimmed().toLower() + QLatin1Char('|') + PendingMountRegistry::normalizeGameDirKey(gameDir);
}

std::shared_ptr<QMutex> storeMutexFor(const QString &path)
{
    static QMutex regMutex;
    static QHash<QString, std::weak_ptr<QMutex>> reg;
    const QString key = QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toLower();
    QMutexLocker lk(&regMutex);
    std::shared_ptr<QMutex> mtx = reg.value(key).lock();
    if (!mtx) {
        mtx = std::make_shared<QMutex>();
        reg.insert(key, mtx);
        if (reg.size() > 64) {
            for (auto it = reg.begin(); it != reg.end();) {
                if (it.value().expired()) it = reg.erase(it);
                else ++it;
            }
        }
    }
    return mtx;
}

class ScopedRegistryLock {
public:
    ScopedRegistryLock(const QString &storePath, bool createParent)
        : m_mutex(storeMutexFor(storePath))
    {
        m_mutex->lock();
        const QString lockPath = storePath + QStringLiteral(".lock");
        if (createParent || QFileInfo::exists(storePath) || QFileInfo::exists(lockPath)) {
            m_fileLock.emplace(lockPath, createParent);
        }
    }

    ~ScopedRegistryLock()
    {
        m_fileLock.reset();
        m_mutex->unlock();
    }

    ScopedRegistryLock(const ScopedRegistryLock &) = delete;
    ScopedRegistryLock &operator=(const ScopedRegistryLock &) = delete;

private:
    std::shared_ptr<QMutex> m_mutex;
    std::optional<agt::fs::ScopedFileLock> m_fileLock;
};

QJsonObject entryToJson(const PendingMountEntry &e)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("kind"), e.kind.trimmed().toLower());
    obj.insert(QStringLiteral("gameDir"), cleanAbsoluteDir(e.gameDir));
    if (!e.modDir.isEmpty()) obj.insert(QStringLiteral("modDir"), QDir::cleanPath(e.modDir));
    if (!e.backupPath.isEmpty()) obj.insert(QStringLiteral("backupPath"), e.backupPath);
    if (!e.scriptPath.isEmpty()) obj.insert(QStringLiteral("scriptPath"), QDir::cleanPath(e.scriptPath));
    if (e.pid > 0) obj.insert(QStringLiteral("pid"), e.pid);
    if (e.createdUtcMs > 0) obj.insert(QStringLiteral("createdUtcMs"), e.createdUtcMs);
    if (!e.extra.isEmpty()) obj.insert(QStringLiteral("extra"), e.extra);
    return obj;
}

PendingMountEntry entryFromJson(const QJsonObject &obj)
{
    PendingMountEntry e;
    e.kind = obj.value(QStringLiteral("kind")).toString().trimmed().toLower();
    e.gameDir = obj.value(QStringLiteral("gameDir")).toString();
    e.modDir = obj.value(QStringLiteral("modDir")).toString();
    e.backupPath = obj.value(QStringLiteral("backupPath")).toString();
    e.scriptPath = obj.value(QStringLiteral("scriptPath")).toString();
    e.pid = obj.value(QStringLiteral("pid")).toInteger(0);
    e.createdUtcMs = obj.value(QStringLiteral("createdUtcMs")).toInteger(0);
    e.extra = obj.value(QStringLiteral("extra")).toObject();
    return e;
}

QList<PendingMountEntry> readEntriesLocked(const QString &storePath,
                                           bool *okOut = nullptr,
                                           QString *errOut = nullptr)
{
    if (okOut) *okOut = true;
    QFile f(storePath);
    if (!f.exists()) return {};
    if (!f.open(QIODevice::ReadOnly)) {
        if (okOut) *okOut = false;
        if (errOut) {
            *errOut = QStringLiteral("Failed to open pending mounts registry %1: %2").arg(storePath, f.errorString());
        }
        return {};
    }
    const QByteArray raw = f.readAll();
    if (raw.trimmed().isEmpty()) return {};

    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
        if (okOut) *okOut = false;
        if (errOut) {
            *errOut = QStringLiteral("Failed to parse pending mounts registry %1: %2")
                          .arg(storePath,
                               parseErr.error != QJsonParseError::NoError
                                   ? parseErr.errorString()
                                   : QStringLiteral("root JSON must be an object or array"));
        }
        return {};
    }

    QJsonArray arr;
    if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("entries")).toArray();
    } else if (doc.isArray()) {
        arr = doc.array();
    }
    QList<PendingMountEntry> out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) continue;
        PendingMountEntry e = entryFromJson(v.toObject());
        if (!e.kind.isEmpty() && !e.gameDir.isEmpty()) {
            out.append(std::move(e));
        }
    }
    return out;
}

bool writeEntriesLocked(const QString &storePath, const QList<PendingMountEntry> &list, QString *err)
{
    if (list.isEmpty()) {
        const bool ok = agt::fs::removeFileIfExists(storePath);
        if (!ok && err) *err = QStringLiteral("Failed to remove empty pending mounts registry: %1").arg(storePath);
        return ok;
    }
    QJsonArray arr;
    for (const PendingMountEntry &e : list) {
        arr.append(entryToJson(e));
    }
    const QJsonObject root{
        {QStringLiteral("version"), 1},
        {QStringLiteral("entries"), arr}
    };
    return agt::fs::writeAtomic(storePath, QJsonDocument(root).toJson(QJsonDocument::Compact), err);
}

QJsonDocument readJsonDoc(const QString &path)
{
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll());
}

} // namespace

PendingMountRegistry::PendingMountRegistry(QString storePath)
    : m_storePath(storePath.isEmpty() ? defaultStorePath() : QDir::cleanPath(storePath))
{
}

QString PendingMountRegistry::defaultStorePath()
{
    return QDir(agt::paths::runtimeDir()).filePath(QStringLiteral("pending_mounts.json"));
}

QString PendingMountRegistry::normalizeGameDirKey(const QString &gameDir)
{
    if (gameDir.trimmed().isEmpty()) return {};
    QString norm = QDir::cleanPath(QFileInfo(gameDir).absoluteFilePath());
    norm.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (norm.size() > 3 && norm.endsWith(QLatin1Char('/'))) {
        norm.chop(1);
    }
    return norm.toLower();
}

bool PendingMountRegistry::record(const PendingMountEntry &entry, QString *err)
{
    if (entry.kind.trimmed().isEmpty() || entry.gameDir.trimmed().isEmpty()) {
        if (err) *err = QStringLiteral("PendingMountEntry requires non-empty kind and gameDir");
        return false;
    }
    PendingMountEntry normalized = entry;
    normalized.kind = entry.kind.trimmed().toLower();
    normalized.gameDir = cleanAbsoluteDir(entry.gameDir);
    if (normalized.createdUtcMs <= 0) {
        normalized.createdUtcMs = QDateTime::currentMSecsSinceEpoch();
    }

    ScopedRegistryLock lock(m_storePath, true);
    bool readOk = false;
    QList<PendingMountEntry> current = readEntriesLocked(m_storePath, &readOk, err);
    if (!readOk) return false;
    const QString targetKey = entryKey(normalized.kind, normalized.gameDir);

    bool replaced = false;
    for (PendingMountEntry &existing : current) {
        if (entryKey(existing.kind, existing.gameDir) == targetKey) {
            existing = normalized;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        current.append(std::move(normalized));
    }
    return writeEntriesLocked(m_storePath, current, err);
}

bool PendingMountRegistry::removeByKey(const QString &kind, const QString &gameDir, QString *err)
{
    if (kind.trimmed().isEmpty() || gameDir.trimmed().isEmpty()) return true;
    ScopedRegistryLock lock(m_storePath, false);
    if (!QFileInfo::exists(m_storePath)) return true;

    const QString targetKey = entryKey(kind, gameDir);
    bool readOk = false;
    const QList<PendingMountEntry> current = readEntriesLocked(m_storePath, &readOk, err);
    if (!readOk) return false;
    QList<PendingMountEntry> remaining;
    remaining.reserve(current.size());
    bool removed = false;
    for (const PendingMountEntry &e : current) {
        if (entryKey(e.kind, e.gameDir) == targetKey) {
            removed = true;
            continue;
        }
        remaining.append(e);
    }
    if (!removed && !current.isEmpty()) return true;
    return writeEntriesLocked(m_storePath, remaining, err);
}

QList<PendingMountEntry> PendingMountRegistry::entries() const
{
    ScopedRegistryLock lock(m_storePath, false);
    if (!QFileInfo::exists(m_storePath)) return {};
    return readEntriesLocked(m_storePath);
}

QList<PendingMountEntry> PendingMountRegistry::entriesForKind(const QString &kind) const
{
    const QString normKind = kind.trimmed().toLower();
    const QList<PendingMountEntry> all = entries();
    QList<PendingMountEntry> out;
    for (const PendingMountEntry &e : all) {
        if (e.kind == normKind) out.append(e);
    }
    return out;
}

void PendingMountRegistry::migrateLegacyFiles(const QString &runtimeDir)
{
    if (runtimeDir.trimmed().isEmpty()) return;
    const QDir dir(runtimeDir);
    if (!dir.exists()) return;

    const QString nwjsPath = dir.filePath(QStringLiteral("nwjs_pending_cleanup.json"));
    const QString renpyPath = dir.filePath(QStringLiteral("renpy_pending_cleanup.json"));
    const QString ue4ssPath = dir.filePath(QStringLiteral("ue4ss_pending_cleanup.json"));

    const bool hasNwjs = QFileInfo::exists(nwjsPath) && normalizeGameDirKey(nwjsPath) != normalizeGameDirKey(m_storePath);
    const bool hasRenpy = QFileInfo::exists(renpyPath) && normalizeGameDirKey(renpyPath) != normalizeGameDirKey(m_storePath);
    const bool hasUe4ss = QFileInfo::exists(ue4ssPath) && normalizeGameDirKey(ue4ssPath) != normalizeGameDirKey(m_storePath);
    if (!hasNwjs && !hasRenpy && !hasUe4ss) return;

    ScopedRegistryLock lock(m_storePath, true);
    bool readOk = false;
    QList<PendingMountEntry> current = readEntriesLocked(m_storePath, &readOk, nullptr);
    if (!readOk) return;
    QHash<QString, int> indexByKey;
    for (int i = 0; i < current.size(); ++i) {
        indexByKey.insert(entryKey(current[i].kind, current[i].gameDir), i);
    }

    bool changed = false;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    auto mergeEntry = [&](PendingMountEntry e) {
        if (e.kind.isEmpty() || e.gameDir.isEmpty()) return;
        e.gameDir = cleanAbsoluteDir(e.gameDir);
        if (e.createdUtcMs <= 0) e.createdUtcMs = nowMs;
        const QString k = entryKey(e.kind, e.gameDir);
        if (!indexByKey.contains(k)) {
            indexByKey.insert(k, current.size());
            current.append(std::move(e));
            changed = true;
        }
    };

    if (hasNwjs) {
        const QJsonDocument doc = readJsonDoc(nwjsPath);
        if (doc.isArray()) {
            for (const QJsonValue &v : doc.array()) {
                if (!v.isObject()) continue;
                const QJsonObject obj = v.toObject();
                PendingMountEntry e;
                e.kind = QStringLiteral("nwjs");
                e.gameDir = obj.value(QStringLiteral("gameDir")).toString();
                e.scriptPath = obj.value(QStringLiteral("pluginFile")).toString();
                const QJsonArray patched = obj.value(QStringLiteral("patchedFiles")).toArray();
                if (!patched.isEmpty() && patched.first().isObject()) {
                    e.backupPath = patched.first().toObject().value(QStringLiteral("backup")).toString();
                }
                e.extra = obj;
                mergeEntry(std::move(e));
            }
        }
    }

    if (hasRenpy) {
        const QJsonDocument doc = readJsonDoc(renpyPath);
        QJsonArray dirs;
        if (doc.isArray()) dirs = doc.array();
        else if (doc.isObject()) dirs = doc.object().value(QStringLiteral("gameDirs")).toArray();
        for (const QJsonValue &v : dirs) {
            const QString gd = v.toString();
            if (gd.isEmpty()) continue;
            PendingMountEntry e;
            e.kind = QStringLiteral("renpy");
            e.gameDir = gd;
            e.scriptPath = QDir(gd).filePath(QStringLiteral("game/_anongametools_bridge.rpy"));
            mergeEntry(std::move(e));
        }
    }

    if (hasUe4ss) {
        const QJsonDocument doc = readJsonDoc(ue4ssPath);
        if (doc.isArray()) {
            for (const QJsonValue &v : doc.array()) {
                if (!v.isObject()) continue;
                const QJsonObject obj = v.toObject();
                PendingMountEntry e;
                e.kind = QStringLiteral("ue4ss");
                e.gameDir = obj.value(QStringLiteral("gameDir")).toString();
                e.modDir = obj.value(QStringLiteral("modDir")).toString();
                e.backupPath = obj.value(QStringLiteral("modsTxtBackupPath")).toString();
                e.extra = obj;
                mergeEntry(std::move(e));
            }
        }
    }

    if (!changed || writeEntriesLocked(m_storePath, current, nullptr)) {
        if (hasNwjs) agt::fs::removeFileIfExists(nwjsPath);
        if (hasRenpy) agt::fs::removeFileIfExists(renpyPath);
        if (hasUe4ss) agt::fs::removeFileIfExists(ue4ssPath);
    }
}

} // namespace agt::session
