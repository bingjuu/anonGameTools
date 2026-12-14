// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "foundation/BackupStore.h"

#include "foundation/LogManager.h"
#include "foundation/AppPaths.h"
#include "foundation/BilingualText.h"
#include "foundation/SafeFs.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QUuid>

#include <atomic>
#include <memory>
#include <optional>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

namespace agt::backup {

namespace {

std::atomic<int> g_language{1};

QString text(const char *chinese, const char *english)
{
    return agt::bilingual(g_language.load(std::memory_order_relaxed), chinese, english);
}

bool isLink(const QFileInfo &fi)
{
    return fi.isSymLink() || fi.isJunction();
}

void listTree(const QString &dir, QStringList *out)
{
    for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        *out << fi.absoluteFilePath();
        if (fi.isDir() && !isLink(fi))
            listTree(fi.absoluteFilePath(), out);
    }
}

bool removeTree(const QString &path)
{
    const QFileInfo fi(path);
    if (!fi.exists() && !isLink(fi))
        return true;
    if (fi.isDir() && !isLink(fi)) {
        bool ok = true;
        for (const QFileInfo &child : QDir(path).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System))
            ok = removeTree(child.absoluteFilePath()) && ok;
        return ok && QDir().rmdir(path);
    }
    if (fi.isDir())
        return QDir().rmdir(path);
    QFile::setPermissions(path, fi.permissions() | QFileDevice::WriteOwner);
    return QFile::remove(path);
}

bool insideGame(const QString &rel)
{
    if (rel.contains(QLatin1Char('\\')))
        return false;
    return agt::fs::isSafeRelativePath(rel);
}

std::shared_ptr<QMutex> storeMutexFor(const QString &store)
{
    static QMutex registryMutex;
    static QHash<QString, std::weak_ptr<QMutex>> registry;
    const QString key = QDir::cleanPath(QFileInfo(store).absoluteFilePath()).toLower();
    QMutexLocker lock(&registryMutex);
    std::shared_ptr<QMutex> mtx = registry.value(key).lock();
    if (!mtx) {
        mtx = std::make_shared<QMutex>();
        registry.insert(key, mtx);
        if (registry.size() > 64) {
            for (auto it = registry.begin(); it != registry.end(); ) {
                if (it.value().expired())
                    it = registry.erase(it);
                else
                    ++it;
            }
        }
    }
    return mtx;
}

class ScopedStoreLock {
public:
    ScopedStoreLock(const QString &store, bool createParent)
        : m_mutex(storeMutexFor(store))
    {
        m_mutex->lock();
        const QString lockPath = store + QStringLiteral(".lock");
        const bool shouldLock = createParent || QFileInfo::exists(store) || QFileInfo::exists(lockPath);
        if (shouldLock) {
            m_fileLock.emplace(lockPath, createParent);
        }
    }

    ~ScopedStoreLock()
    {
        m_fileLock.reset();
        m_mutex->unlock();
    }

    ScopedStoreLock(const ScopedStoreLock &) = delete;
    ScopedStoreLock &operator=(const ScopedStoreLock &) = delete;

private:
    std::shared_ptr<QMutex> m_mutex;
    std::optional<agt::fs::ScopedFileLock> m_fileLock;
};

bool atomicCommitBlob(const QString &partial, const QString &blob)
{
    if (agt::fs::replaceFileAtomic(partial, blob))
        return true;
    removeTree(partial);
    return false;
}

bool readManifest(const QString &store, QJsonObject *manifest, QString *err, bool *found = nullptr)
{
    QFile file(store + QStringLiteral("/manifest.json"));
    *manifest = {};
    if (found)
        *found = file.exists();
    if (!file.exists())
        return true;
    const QJsonDocument doc = file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()) : QJsonDocument();
    if (doc.isObject() && (!doc.object().contains(QStringLiteral("points")) || doc.object()[QStringLiteral("points")].isArray())) {
        *manifest = doc.object();
        return true;
    }
    const QString message = text("备份清单损坏或读不出：%1（备份已原样保留，本次没有改动游戏）",
                                 "The backup list is damaged or unreadable: %1 (the backup was left as is; the game was not changed)")
                                .arg(QDir::toNativeSeparators(file.fileName()));
    bool shouldLog = false;
    {
        static QMutex loggedMutex;
        static QSet<QString> logged;
        QMutexLocker guard(&loggedMutex);
        if (!logged.contains(message)) {
            if (logged.size() >= 256)
                logged.clear();
            logged.insert(message);
            shouldLog = true;
        }
    }
    if (shouldLog)
        LogManager::instance().addLog(QStringLiteral("❌ ") + message);
    if (err)
        *err = message;
    return false;
}

QJsonArray pointsOf(const QJsonObject &manifest, const QString &store)
{
    if (manifest.contains(QStringLiteral("points")) || manifest.isEmpty())
        return manifest[QStringLiteral("points")].toArray();
    return {QJsonObject{
        {QStringLiteral("time"), QFileInfo(store + QStringLiteral("/manifest.json")).lastModified().toString(Qt::ISODate)},
        {QStringLiteral("label"), QJsonArray{QStringLiteral("注入"), QStringLiteral("Injection")}},
        {QStringLiteral("installed"), manifest[QStringLiteral("installed")]},
        {QStringLiteral("originals"), manifest[QStringLiteral("originals")]}
    }};
}

bool writePoints(const QString &store, QJsonObject manifest, const QJsonArray &points, QString *err)
{
    if (points.isEmpty()) {
        if (!removeTree(store + QStringLiteral("/manifest.json"))) {
            if (err)
                *err = text("备份失败：%1", "Backup failed: %1").arg(QDir::toNativeSeparators(store + QStringLiteral("/manifest.json")));
            return false;
        }
        removeTree(store);
        return true;
    }
    manifest.remove(QStringLiteral("installed"));
    manifest.remove(QStringLiteral("originals"));
    manifest[QStringLiteral("points")] = points;
    QString writeErr;
    if (agt::fs::writeAtomic(store + QStringLiteral("/manifest.json"), QJsonDocument(manifest).toJson(), &writeErr))
        return true;
    if (err)
        *err = text("备份失败：%1", "Backup failed: %1").arg(writeErr);
    return false;
}

QSet<QString> collectUsedBlobs(const QJsonArray &points)
{
    QSet<QString> used;
    for (const QJsonValue &point : points) {
        const QJsonObject originals = point[QStringLiteral("originals")].toObject();
        for (const QJsonValue &blob : originals) {
            const QString s = blob.toString();
            if (!s.isEmpty())
                used.insert(s);
        }
    }
    return used;
}

void collectBlobs(const QString &store, const QJsonArray &points)
{
    const QSet<QString> used = collectUsedBlobs(points);
    for (const QString &name : QDir(store + QStringLiteral("/blobs")).entryList(QDir::Files)) {
        if (!used.contains(name))
            removeTree(store + QStringLiteral("/blobs/") + name);
    }
    QDir().rmdir(store + QStringLiteral("/blobs"));
}

struct FileStatMeta {
    qint64 fileSize = -1;
    quint64 mtimeNs = 0;
    quint64 usn = 0;
    bool hasUsn = false;
    bool valid = false;
};

#ifdef Q_OS_WIN
quint64 winFileTimeToUnixNs(quint64 ft100ns)
{
    constexpr quint64 kWinToUnix100ns = 116444736000000000ULL;
    return (ft100ns >= kWinToUnix100ns) ? (ft100ns - kWinToUnix100ns) * 100ULL : ft100ns;
}
#endif

FileStatMeta readFileStatMeta(const QString &path, const QFileInfo &fi)
{
    FileStatMeta meta;
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(path);
    HANDLE h = CreateFileW(
        reinterpret_cast<LPCWSTR>(native.utf16()),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        FILE_BASIC_INFO basicInfo{};
        FILE_STANDARD_INFO stdInfo{};
        const BOOL gotBasic = GetFileInformationByHandleEx(h, FileBasicInfo, &basicInfo, sizeof(basicInfo));
        const BOOL gotStd = GetFileInformationByHandleEx(h, FileStandardInfo, &stdInfo, sizeof(stdInfo));
        if (gotBasic && gotStd && (basicInfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            meta.fileSize = static_cast<qint64>(stdInfo.EndOfFile.QuadPart);
            meta.mtimeNs = winFileTimeToUnixNs(static_cast<quint64>(basicInfo.LastWriteTime.QuadPart));
            READ_FILE_USN_DATA usnReq{2, 3};
            alignas(8) unsigned char usnBuf[1024]{};
            DWORD bytesReturned = 0;
            if (DeviceIoControl(h, FSCTL_READ_FILE_USN_DATA, &usnReq, sizeof(usnReq),
                                usnBuf, sizeof(usnBuf), &bytesReturned, nullptr)
                && bytesReturned >= sizeof(USN_RECORD_COMMON_HEADER)) {
                const auto *hdr = reinterpret_cast<const USN_RECORD_COMMON_HEADER *>(usnBuf);
                if (hdr->MajorVersion == 2 && bytesReturned >= sizeof(USN_RECORD_V2)) {
                    const auto *v2 = reinterpret_cast<const USN_RECORD_V2 *>(usnBuf);
                    if (v2->Usn > 0) {
                        meta.usn = static_cast<quint64>(v2->Usn);
                        meta.hasUsn = true;
                    }
                } else if (hdr->MajorVersion == 3 && bytesReturned >= sizeof(USN_RECORD_V3)) {
                    const auto *v3 = reinterpret_cast<const USN_RECORD_V3 *>(usnBuf);
                    if (v3->Usn > 0) {
                        meta.usn = static_cast<quint64>(v3->Usn);
                        meta.hasUsn = true;
                    }
                }
            }
            meta.valid = true;
        }
        CloseHandle(h);
        if (meta.valid)
            return meta;
    }

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(reinterpret_cast<LPCWSTR>(native.utf16()), GetFileExInfoStandard, &fad)
        && (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        meta.fileSize = (static_cast<qint64>(fad.nFileSizeHigh) << 32) | static_cast<qint64>(fad.nFileSizeLow);
        const quint64 ft100ns = (static_cast<quint64>(fad.ftLastWriteTime.dwHighDateTime) << 32)
                              | static_cast<quint64>(fad.ftLastWriteTime.dwLowDateTime);
        meta.mtimeNs = winFileTimeToUnixNs(ft100ns);
        meta.valid = true;
        return meta;
    }
#endif
    if (fi.exists() && fi.isFile()) {
        meta.fileSize = fi.size();
        const qint64 ms = fi.lastModified().toMSecsSinceEpoch();
        meta.mtimeNs = ms > 0 ? static_cast<quint64>(ms) * 1000000ULL : 0ULL;
        meta.valid = true;
    }
    return meta;
}

bool lookupStatCache(const QJsonObject &statCache,
                     const QString &key,
                     const FileStatMeta &meta,
                     quint64 manifestMtimeNs,
                     QString *shaOut)
{
    if (!meta.valid)
        return false;
    const QJsonValue val = statCache.value(key);
    if (!val.isObject())
        return false;
    const QJsonObject obj = val.toObject();
    const QJsonValue sizeVal = obj.value(QStringLiteral("fileSize"));
    qint64 cachedSize = -1;
    if (sizeVal.isDouble()) {
        cachedSize = static_cast<qint64>(sizeVal.toDouble(-1.0));
    } else if (sizeVal.isString()) {
        bool ok = false;
        const qint64 parsed = sizeVal.toString().toLongLong(&ok);
        if (ok) cachedSize = parsed;
    }
    if (cachedSize != meta.fileSize)
        return false;

    const QJsonValue mtimeVal = obj.value(QStringLiteral("mtimeNs"));
    bool mtimeOk = false;
    quint64 cachedMtimeNs = 0;
    if (mtimeVal.isString()) {
        cachedMtimeNs = mtimeVal.toString().toULongLong(&mtimeOk);
    } else if (mtimeVal.isDouble()) {
        const double d = mtimeVal.toDouble(-1.0);
        if (d >= 0.0) {
            cachedMtimeNs = static_cast<quint64>(d);
            mtimeOk = true;
        }
    }
    if (!mtimeOk || cachedMtimeNs != meta.mtimeNs)
        return false;

    // Close the racy same-tick equal-size edit window:
    // - On NTFS/ReFS with active USN journal, require exact 64-bit USN match (strictly advances on any write, even with restored mtime).
    // - On non-USN volumes (FAT32/exFAT/legacy cache entries), require a Git-style 2s racy-stat safety margin before trusting mtime.
    const QJsonValue usnVal = obj.value(QStringLiteral("usn"));
    bool cachedHasUsn = false;
    quint64 cachedUsn = 0;
    if (usnVal.isString()) {
        const quint64 parsed = usnVal.toString().toULongLong(&cachedHasUsn);
        if (cachedHasUsn && parsed > 0) cachedUsn = parsed;
        else cachedHasUsn = false;
    }
    if (meta.hasUsn && cachedHasUsn) {
        if (cachedUsn != meta.usn)
            return false;
    } else {
        constexpr quint64 kRacyStatMarginNs = 2000000000ULL;
        if (meta.mtimeNs == 0 || manifestMtimeNs == 0 || meta.mtimeNs + kRacyStatMarginNs >= manifestMtimeNs)
            return false;
    }

    const QString sha = obj.value(QStringLiteral("sha256")).toString();
    if (sha.size() != 64)
        return false;
    *shaOut = sha;
    return true;
}

QJsonObject makeStatEntry(const FileStatMeta &meta, const QString &sha)
{
    QJsonObject entry{
        {QStringLiteral("fileSize"), static_cast<double>(meta.fileSize)},
        {QStringLiteral("mtimeNs"), QString::number(meta.mtimeNs)},
        {QStringLiteral("sha256"), sha}
    };
    if (meta.hasUsn)
        entry.insert(QStringLiteral("usn"), QString::number(meta.usn));
    return entry;
}

void pruneStatCache(QJsonObject &manifest, const QSet<QString> &usedBlobs)
{
    const QJsonObject existing = manifest.value(QStringLiteral("statCache")).toObject();
    if (existing.isEmpty()) {
        manifest.remove(QStringLiteral("statCache"));
        return;
    }
    QJsonObject kept;
    for (auto it = existing.begin(); it != existing.end(); ++it) {
        const QJsonObject obj = it.value().toObject();
        const QString sha = obj.value(QStringLiteral("sha256")).toString();
        if (!sha.isEmpty() && usedBlobs.contains(sha))
            kept.insert(it.key(), obj);
    }
    if (kept.isEmpty())
        manifest.remove(QStringLiteral("statCache"));
    else
        manifest[QStringLiteral("statCache")] = kept;
}

} // namespace

void setLanguage(int language)
{
    g_language.store(language, std::memory_order_relaxed);
}

QString backupDir(const QString &gameDir)
{
    const QString root = agt::paths::backupsRoot();
    const QString normalized = QDir::cleanPath(QFileInfo(gameDir).absoluteFilePath()).toLower();
    const QString exe = QFileInfo(agt::paths::findGameExe(gameDir)).completeBaseName();
    return root + QLatin1Char('/') + (exe.isEmpty() ? QFileInfo(normalized).fileName() : exe) + QLatin1Char('-')
         + QString::fromLatin1(QCryptographicHash::hash(normalized.toUtf8(), QCryptographicHash::Sha256).toHex().left(12));
}

bool backupPaths(const QString &gameDir, const QStringList &paths, QString *err)
{
    return backupBatch(gameDir, paths, err, nullptr);
}

bool backupBatch(const QString &gameDir, const QStringList &paths, QString *err, BackupBatchStats *statsOut)
{
    if (statsOut) *statsOut = {};
    if (paths.isEmpty())
        return true;
    const QString store = backupDir(gameDir);
    ScopedStoreLock storeLock(store, true);
    QJsonObject manifest;
    if (!readManifest(store, &manifest, err))
        return false;
    QJsonArray points = pointsOf(manifest, store);
    if (points.isEmpty() || points.last()[QStringLiteral("label")].isArray())
        points.append(QJsonObject{{QStringLiteral("time"), QDateTime::currentDateTime().toString(Qt::ISODate)}});
    QJsonObject point = points.last().toObject();
    QJsonObject installed = point[QStringLiteral("installed")].toObject();
    QJsonObject originals = point[QStringLiteral("originals")].toObject();
    QJsonObject pointStatCache = point[QStringLiteral("statCache")].toObject();
    const QJsonObject committedStatCache = manifest.value(QStringLiteral("statCache")).toObject();
    quint64 manifestMtimeNs = 0;
    if (!committedStatCache.isEmpty()) {
        const QString manifestPath = store + QStringLiteral("/manifest.json");
        const FileStatMeta manifestMeta = readFileStatMeta(manifestPath, QFileInfo(manifestPath));
        if (manifestMeta.valid)
            manifestMtimeNs = manifestMeta.mtimeNs;
    }
    QSet<QString> knownBlobs = collectUsedBlobs(points);
    const qsizetype before = installed.size() + originals.size();
    const QDir game(gameDir);
    bool blobsDirEnsured = false;
    for (const QString &path : paths) {
        const QFileInfo fi(path);
        const QString rel = game.relativeFilePath(path);
        if (!insideGame(rel) || isLink(fi)) {
            LogManager::instance().addLog(text("备份跳过：%1", "Backup skipped: %1").arg(QDir::toNativeSeparators(path)));
            continue;
        }
        const QString key = rel + (fi.isDir() || path.endsWith(QLatin1Char('/')) ? QStringLiteral("/") : QString());
        if (!fi.isDir())
            removeTree(path + QStringLiteral(".unitytools-restore"));
        if (installed.contains(key) || originals.contains(key))
            continue;
        if (fi.isDir()) {
            originals.insert(key, QString());
            continue;
        }
        if (!fi.exists()) {
            installed.insert(key, true);
            for (QString up = QFileInfo(rel).path(); up != QLatin1String(".") && !game.exists(up); up = QFileInfo(up).path())
                installed.insert(up + QLatin1Char('/'), true);
            continue;
        }
        if (statsOut) ++statsOut->filesProcessed;
        const FileStatMeta meta = readFileStatMeta(path, fi);
        QString sha;
        bool stored = false;

        // Fast path: cached (fileSize, mtimeNs, usn/racy-margin, sha256) matches and referenced blob exists on disk.
        QString cachedSha;
        if (lookupStatCache(committedStatCache, key, meta, manifestMtimeNs, &cachedSha)) {
            const QString cachedBlob = store + QStringLiteral("/blobs/") + cachedSha;
            const QFileInfo cachedBlobFi(cachedBlob);
            if (cachedBlobFi.isFile() && cachedBlobFi.size() == meta.fileSize && knownBlobs.contains(cachedSha)) {
                sha = cachedSha;
                stored = true;
                if (statsOut) ++statsOut->statCacheHits;
            }
        }

        if (sha.isEmpty()) {
            sha = agt::fs::fileSha256(path);
            if (statsOut) ++statsOut->sha256Calls;
            if (!sha.isEmpty()) {
                const QString blob = store + QStringLiteral("/blobs/") + sha;
                const QFileInfo blobFi(blob);
                if (blobFi.isFile() && meta.valid && blobFi.size() == meta.fileSize && knownBlobs.contains(sha)) {
                    // Already referenced by a committed point or earlier file in this batch with matching size.
                    stored = true;
                } else if (blobFi.isFile() && (!meta.valid || blobFi.size() == meta.fileSize)) {
                    // Unreferenced existing blob on disk: verify its content before reusing.
                    stored = (agt::fs::fileSha256(blob) == sha);
                    if (statsOut) ++statsOut->sha256Calls;
                }
            }
        }

        const QString blob = store + QStringLiteral("/blobs/") + sha;
        const QString partial = blob + QStringLiteral(".partial.") + QUuid::createUuid().toString(QUuid::Id128);
        if (sha.isEmpty() || (!stored && !((blobsDirEnsured || (blobsDirEnsured = QDir().mkpath(store + QStringLiteral("/blobs"))))
                                           && QFile::copy(path, partial)
                                           && atomicCommitBlob(partial, blob)))) {
            removeTree(partial);
            if (err)
                *err = text("备份失败：%1", "Backup failed: %1").arg(QDir::toNativeSeparators(path));
            return false;
        }
        knownBlobs.insert(sha);
        originals.insert(key, sha);
        if (meta.valid)
            pointStatCache.insert(key, makeStatEntry(meta, sha));
    }
    if (installed.size() + originals.size() == before)
        return true;
    if (!manifest.contains(QStringLiteral("earlier"))) {
        bool earlier = false;
        for (const char *marker : {"BepInEx/plugins/UnityToolsBridge.dll",
                                   "BepInEx/plugins/XUnity.AutoTranslator/Translators/UnityToolsTranslate.dll",
                                   "fonts/MapleMono-NF-CN-Regular.ttf"}) {
            earlier = earlier || (game.exists(QLatin1String(marker)) && !installed.contains(QLatin1String(marker)));
        }
        manifest[QStringLiteral("earlier")] = earlier;
    }
    manifest[QStringLiteral("gameDir")] = QDir::toNativeSeparators(gameDir);
    point[QStringLiteral("installed")] = installed;
    point[QStringLiteral("originals")] = originals;
    if (!pointStatCache.isEmpty())
        point[QStringLiteral("statCache")] = pointStatCache;
    points.replace(points.size() - 1, point);
    if (statsOut) ++statsOut->manifestWrites;
    return writePoints(store, manifest, points, err);
}

void finishRestorePoint(const QString &gameDir, const QString &chinese, const QString &english)
{
    const QString store = backupDir(gameDir);
    ScopedStoreLock storeLock(store, false);
    QJsonObject manifest;
    if (!readManifest(store, &manifest, nullptr))
        return;
    QJsonArray points = pointsOf(manifest, store);
    if (points.isEmpty() || points.last()[QStringLiteral("label")].isArray())
        return;
    QJsonObject point = points.last().toObject();
    points.removeLast();
    const QJsonObject pointStatCache = point.take(QStringLiteral("statCache")).toObject();
    const QDir game(gameDir);
    QJsonObject installed = point[QStringLiteral("installed")].toObject();
    QJsonObject originals = point[QStringLiteral("originals")].toObject();
    for (const QString &key : installed.keys()) {
        const QFileInfo fi(game.filePath(key));
        if (!fi.exists() && !isLink(fi))
            installed.remove(key);
    }
    for (const QString &key : originals.keys()) {
        const QFileInfo fi(game.filePath(key));
        const QString blob = originals[key].toString();
        if (!isLink(fi) && (blob.isEmpty() ? fi.isDir() : fi.isFile() && agt::fs::fileSha256(fi.filePath()) == blob))
            originals.remove(key);
    }
    if (!installed.isEmpty() || !originals.isEmpty()) {
        point[QStringLiteral("installed")] = installed;
        point[QStringLiteral("originals")] = originals;
        point[QStringLiteral("label")] = QJsonArray{chinese, english};
        points.append(point);

        QJsonObject statCache = manifest.value(QStringLiteral("statCache")).toObject();
        for (auto it = pointStatCache.begin(); it != pointStatCache.end(); ++it) {
            if (originals.contains(it.key()))
                statCache.remove(it.key());
            else
                statCache.insert(it.key(), it.value());
        }
        for (auto it = originals.begin(); it != originals.end(); ++it)
            statCache.remove(it.key());
        for (auto it = installed.begin(); it != installed.end(); ++it)
            statCache.remove(it.key());
        if (!statCache.isEmpty())
            manifest[QStringLiteral("statCache")] = statCache;
        else
            manifest.remove(QStringLiteral("statCache"));
        pruneStatCache(manifest, collectUsedBlobs(points));
    }
    if (writePoints(store, manifest, points, nullptr))
        collectBlobs(store, points);
}

QJsonArray restorePoints(const QString &gameDir, QString *err)
{
    const QString store = backupDir(gameDir);
    ScopedStoreLock storeLock(store, false);
    QJsonObject manifest;
    return readManifest(store, &manifest, err) ? pointsOf(manifest, store) : QJsonArray();
}

int filesAddedSinceInjection(const QString &gameDir, int point)
{
    const QString store = backupDir(gameDir);
    QJsonArray points;
    {
        ScopedStoreLock storeLock(store, false);
        QJsonObject manifest;
        points = readManifest(store, &manifest, nullptr) ? pointsOf(manifest, store) : QJsonArray();
    }
    QJsonObject installed;
    for (qsizetype i = point; i < points.size(); ++i) {
        const QJsonObject added = points.at(i).toObject().value(QStringLiteral("installed")).toObject();
        for (auto it = added.begin(); it != added.end(); ++it)
            installed.insert(it.key(), true);
    }
    const QDir game(gameDir);
    QSet<QString> counted;
    for (auto it = installed.begin(); it != installed.end(); ++it) {
        if (!it.key().endsWith(QLatin1Char('/')) || !insideGame(it.key()))
            continue;
        QStringList tree;
        listTree(game.filePath(it.key()), &tree);
        for (const QString &path : tree) {
            const QFileInfo fi(path);
            if ((!fi.isDir() || isLink(fi)) && !installed.contains(game.relativeFilePath(path)))
                counted.insert(game.relativeFilePath(path));
        }
    }
    return int(counted.size());
}

bool restoreBackup(const QString &gameDir, QString *err, bool *earlier, int point)
{
    const QString store = backupDir(gameDir);
    ScopedStoreLock storeLock(store, false);
    bool found = false;
    QJsonObject manifest;
    if (!readManifest(store, &manifest, err, &found))
        return false;
    if (!found) {
        if (err)
            *err = text("该游戏没有备份", "There is no backup for this game");
        return false;
    }
    if (earlier)
        *earlier = manifest[QStringLiteral("earlier")].toBool();
    const QDir game(gameDir);
    const auto outside = [](const QString &key) {
        if (insideGame(key))
            return false;
        LogManager::instance().addLog(text("还原跳过游戏目录外的路径：%1", "Restore skipped a path outside the game folder: %1").arg(key));
        return true;
    };
    QJsonArray points = pointsOf(manifest, store);
    while (points.size() > point) {
        const QJsonValue undo = points.last();
        QStringList failed;
        const QJsonObject installed = undo[QStringLiteral("installed")].toObject();
        for (auto it = installed.begin(); it != installed.end(); ++it) {
            if (!outside(it.key()) && !removeTree(game.filePath(it.key())))
                failed << game.filePath(it.key());
        }
        const QJsonObject originals = undo[QStringLiteral("originals")].toObject();
        for (auto it = originals.begin(); it != originals.end(); ++it) {
            if (outside(it.key()))
                continue;
            const QString path = game.filePath(it.key());
            const QString blob = it.value().toString();
            if (blob.isEmpty()) {
                QDir().mkpath(path);
                continue;
            }
            QDir().mkpath(QFileInfo(path).absolutePath());
            const QString temp = path + QStringLiteral(".unitytools-restore");
            const QFileInfo target(path);
            const bool ready = removeTree(temp) && QFile::copy(store + QStringLiteral("/blobs/") + blob, temp)
                && agt::fs::fileSha256(temp) == blob
                && (!(target.isDir() || isLink(target)) || removeTree(path));
            if (ready && target.exists())
                QFile::setPermissions(path, target.permissions() | QFileDevice::WriteOwner);
            if (ready && agt::fs::replaceFileAtomic(temp, path))
                continue;
            removeTree(temp);
            failed << path;
        }
        if (!failed.isEmpty()) {
            if (err)
                *err = text("还原未完成：%1（游戏是否仍在运行？）", "Restore incomplete: %1 (is the game still running?)").arg(QDir::toNativeSeparators(failed.first()));
            return false;
        }
        points.removeLast();
        QJsonObject statCache = manifest.value(QStringLiteral("statCache")).toObject();
        if (!statCache.isEmpty()) {
            for (auto it = installed.begin(); it != installed.end(); ++it)
                statCache.remove(it.key());
            for (auto it = originals.begin(); it != originals.end(); ++it)
                statCache.remove(it.key());
            manifest[QStringLiteral("statCache")] = statCache;
            pruneStatCache(manifest, collectUsedBlobs(points));
        }
        if (!writePoints(store, manifest, points, err))
            return false;
    }
    collectBlobs(store, points);
    return true;
}

} // namespace agt::backup
