#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>

namespace parsers::unreal {

inline constexpr uint64_t kMaxSingleEntryOutputBytes = 64ULL * 1024ULL * 1024ULL;
inline constexpr uint64_t kMaxPakIndexBytes = 128ULL * 1024ULL * 1024ULL;
inline constexpr uint32_t kMaxPakEntries = 1000000u;
inline constexpr uint32_t kMaxLocResNamespaces = 200000u;
inline constexpr uint32_t kMaxLocResKeys = 2000000u;
inline constexpr uint32_t kMaxLocResStringBytes = 16u * 1024u * 1024u;

enum class PakStatus : uint8_t {
    Ok = 0,
    IoError,
    InvalidMagic,
    EncryptedIndex,
    EncryptedEntry,
    UnsupportedVersion,
    UnsupportedCompression,
    CorruptArchive
};

struct PakCompressedBlock {
    uint64_t startOffset = 0;
    uint64_t endOffset = 0;
};

struct PakEntryInfo {
    QString virtualPath;
    uint64_t dataOffset = 0;
    uint64_t compressedSize = 0;
    uint64_t uncompressedSize = 0;
    uint32_t compressionMethodIdx = 0;
    QString compressionName;
    bool encrypted = false;
    uint32_t compressionBlockSize = 0;
    uint32_t headerSize = 0;
    QVector<PakCompressedBlock> blocks;
};

// Clean-room Apache-2.0 Unreal PAK reader (v8a/v8b/v9/v10/v11/v12 unencrypted indices).
// O(1) tail seek — never reads multi-GB archives into memory.
class PakReader {
public:
    static PakStatus open(const QString &pakPath, PakReader &out, QString *errorOut = nullptr);

    uint32_t version() const { return m_version; }
    const QString &mountPoint() const { return m_mountPoint; }
    const QStringList &compressionMethods() const { return m_compressionMethods; }
    const QVector<PakEntryInfo> &entries() const { return m_entries; }

    PakStatus readEntry(const PakEntryInfo &entry, QByteArray &outBytes, QString *errorOut = nullptr) const;

private:
    QString m_pakPath;
    uint64_t m_fileSize = 0;
    uint32_t m_version = 0;
    QString m_mountPoint;
    QStringList m_compressionMethods;
    QVector<PakEntryInfo> m_entries;
};

struct PakPatchFile {
    QString relativePathFromMount;
    QByteArray bytes;
};

// Writes an unencrypted PAK v8b archive atomically via agt::fs::AtomicTempFile (compatible across UE 4.27 - 5.8).
bool writePatchPakV8(const QString &destPakPath,
                     const QString &mountPoint,
                     const QVector<PakPatchFile> &files,
                     QString *errorOut = nullptr);

struct LocResEntry {
    QString ns;
    QString key;
    uint32_t sourceHash = 0;
    QString text;
    uint32_t nsHash = 0;
    uint32_t keyHash = 0;
};

struct LocResDoc {
    uint8_t version = 3;
    QVector<LocResEntry> entries;
};

// Clean-room Apache-2.0 Unreal LocRes v1 (Compact), v2 (Optimized), v3 (Optimized_CRC32) parser/writer.
bool parseLocRes(const QByteArray &rawBytes, LocResDoc &outDoc, QString *errorOut = nullptr);
bool serializeLocRes(const LocResDoc &doc,
                     QByteArray &outBytes,
                     QString *errorOut = nullptr,
                     uint8_t targetVersion = 0);

uint32_t strCrc32(const QString &s);

} // namespace parsers::unreal
