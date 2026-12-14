// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QByteArray>
#include <QFile>
#include <QHash>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

namespace agt::archive {

struct Limits {
    quint32 maxEntries = 32768;
    quint64 maxSingleEntryBytes = 256ULL * 1024ULL * 1024ULL;
    quint64 maxTotalBytes = 1024ULL * 1024ULL * 1024ULL;
    quint32 maxInflationRatio = 100;
    quint64 ratioCheckThresholdBytes = 1024ULL * 1024ULL;
};

struct EntryInfo {
    quint32 index = 0;
    QString name;       // Sanitized relative path (leading "./" stripped; empty for "." / "./")
    QString rawName;    // Original UTF-8 entry name in central directory
    quint16 method = 0; // 0 = STORE, 8 = DEFLATE
    quint32 crc32 = 0;
    quint64 compressedSize = 0;
    quint64 uncompressedSize = 0;
    quint32 externalAttr = 0;
    bool isDirectory = false;
    bool isEncrypted = false;
};

// Detects the ZIP base offset inside a file (0 for standard ZIPs, >0 for fused LÖVE/SFX .exe archives).
bool findZipBaseOffset(QFile &file, quint64 &outBaseOffset, QString *err = nullptr);

// Validates an archive entry name (rejects backslashes, '..', drive prefixes, ADS ':', control chars).
// Allows harmless "." / "./" root entries (setting *isDotRootOut = true and *cleanRelOut = empty).
bool isSafeEntryName(const QString &rawName, QString *cleanRelOut = nullptr, bool *isDotRootOut = nullptr);

// Secure streaming ZIP reader backed by miniz 3.1.2 with QFile callbacks (full Unicode path support).
class ZipReader {
public:
    ZipReader();
    ~ZipReader();

    ZipReader(const ZipReader &) = delete;
    ZipReader &operator=(const ZipReader &) = delete;

    bool openFile(const QString &path, QString *err = nullptr, const Limits &limits = {});
    bool openMemory(const QByteArray &bytes, QString *err = nullptr, const Limits &limits = {});
    void close();

    bool isOpen() const noexcept;
    quint64 zipBaseOffset() const noexcept;
    const QVector<EntryInfo> &entries() const noexcept;

    bool readEntry(quint32 index, QByteArray &outBytes, QString *err = nullptr, quint64 maxBytesOverride = 0) const;
    bool readEntry(const EntryInfo &entry, QByteArray &outBytes, QString *err = nullptr) const;

    // Internal opaque handle for ArchiveUtil.cpp (zero-recompression passthrough rebuild).
    struct Impl;
    Impl *impl() noexcept { return m_impl.get(); }
    const Impl *impl() const noexcept { return m_impl.get(); }

private:
    std::unique_ptr<Impl> m_impl;
};

// Lists and security-validates every entry in a ZIP file on disk.
bool listAndVerifyEntries(const QString &zipPath,
                          QStringList *safeRelPaths,
                          QString *err = nullptr,
                          const Limits &limits = {});

// Pre-scans all entries then extracts atomically into destDir (never creates destDir on pre-scan failure).
bool extractFile(const QString &zipPath,
                 const QString &destDir,
                 QString *err = nullptr,
                 const Limits &limits = {});

// Pre-scans all entries in memory then extracts atomically into destDir.
bool extractMemory(const QByteArray &zipBytes,
                   const QString &destDir,
                   QString *err = nullptr,
                   const Limits &limits = {});

// Verifies an in-memory buffer is a valid, safe ZIP archive (zero temp files, zero subprocesses).
bool isValidZipBytes(const QByteArray &data, QString *err = nullptr, const Limits &limits = {});

// Verifies an in-memory ZIP buffer is safe and contains at least one non-directory entry with extension (e.g. ".dll").
bool containsExtension(const QByteArray &zipBytes, const QString &extension, const Limits &limits = {});

// Rebuilds zipPath atomically replacing matched entries while copying untouched entries with zero recompression.
bool rebuildWithReplacements(const QString &zipPath,
                             const QHash<QString, QByteArray> &replacements,
                             QString *err = nullptr,
                             const Limits &limits = {});

// Creates a ZIP archive atomically via agt::fs::AtomicTempFile callbacks (supports full Unicode paths).
bool createZip(const QString &zipPath,
               const QList<QPair<QString, QByteArray>> &entries,
               QString *err = nullptr);

} // namespace agt::archive
