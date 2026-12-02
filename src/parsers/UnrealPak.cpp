// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "UnrealPakLocresInternal.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QtEndian>

#include <algorithm>
#include <cstring>
#include <limits>

namespace parsers::unreal {
using detail::ByteReader;
using detail::appendFString;
using detail::appendI32LE;
using detail::appendU32LE;
using detail::appendU64LE;

namespace {

constexpr uint32_t kPakMagic = 0x5A6F12E1u;
constexpr uint32_t kMaxPakBlocks = 65536u;

QString normalizeVirtualPath(const QString &mountPoint, const QString &relPath)
{
    QString mp = mountPoint;
    mp.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (mp.startsWith(QStringLiteral("../"))) mp.remove(0, 3);
    while (mp.startsWith(QStringLiteral("./"))) mp.remove(0, 2);
    while (mp.startsWith(QLatin1Char('/'))) mp.remove(0, 1);

    QString rel = relPath;
    rel.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (rel.startsWith(QStringLiteral("./"))) rel.remove(0, 2);
    while (rel.startsWith(QLatin1Char('/'))) rel.remove(0, 1);

    if (mp.isEmpty()) return rel;
    if (!mp.endsWith(QLatin1Char('/'))) mp.append(QLatin1Char('/'));
    return mp + rel;
}

QString resolveCompressionName(const QStringList &methods, uint32_t idx)
{
    if (idx == 0) return {};
    const qsizetype slot = static_cast<qsizetype>(idx - 1u);
    if (slot >= 0 && slot < methods.size()) return methods[slot];
    return QStringLiteral("Method#%1").arg(idx);
}

bool parseFullPakEntry(ByteReader &br,
                       const QStringList &methods,
                       PakEntryInfo &outEntry)
{
    const size_t startPos = br.pos();
    uint64_t offset = 0, compSize = 0, uncompSize = 0;
    uint32_t compMethodIdx = 0;
    if (!br.readU64(offset) || !br.readU64(compSize) || !br.readU64(uncompSize) || !br.readU32(compMethodIdx)) {
        return false;
    }
    if (!br.skip(20)) return false; // 20-byte SHA-1

    QVector<PakCompressedBlock> blocks;
    if (compMethodIdx != 0) {
        uint32_t blockCount = 0;
        if (!br.readU32(blockCount) || blockCount > kMaxPakBlocks) return false;
        blocks.reserve(static_cast<qsizetype>(blockCount));
        for (uint32_t i = 0; i < blockCount; ++i) {
            PakCompressedBlock blk;
            if (!br.readU64(blk.startOffset) || !br.readU64(blk.endOffset)) return false;
            blocks.push_back(blk);
        }
    }

    uint8_t flags = 0;
    uint32_t compBlockSize = 0;
    if (!br.readU8(flags) || !br.readU32(compBlockSize)) return false;

    outEntry.dataOffset = offset;
    outEntry.compressedSize = compSize;
    outEntry.uncompressedSize = uncompSize;
    outEntry.compressionMethodIdx = compMethodIdx;
    outEntry.compressionName = resolveCompressionName(methods, compMethodIdx);
    outEntry.encrypted = (flags & 1u) != 0;
    outEntry.compressionBlockSize = compBlockSize;
    outEntry.headerSize = static_cast<uint32_t>(br.pos() - startPos);
    outEntry.blocks = std::move(blocks);
    return true;
}

bool decodeEncodedPakEntry(const QByteArray &encBuf,
                           int32_t encOffset,
                           const QStringList &methods,
                           PakEntryInfo &outEntry)
{
    if (encOffset < 0 || static_cast<size_t>(encOffset) >= static_cast<size_t>(encBuf.size())) {
        return false;
    }
    ByteReader br(encBuf);
    if (!br.seek(static_cast<size_t>(encOffset))) return false;

    uint32_t flags = 0;
    if (!br.readU32(flags)) return false;

    const bool bOffset32 = ((flags >> 31) & 1u) != 0;
    const bool bUncomp32 = ((flags >> 30) & 1u) != 0;
    const bool bComp32 = ((flags >> 29) & 1u) != 0;
    const uint32_t compMethodIdx = (flags >> 23) & 0x3Fu;
    const bool bEncrypted = ((flags >> 22) & 1u) != 0;
    const uint32_t blockCount = (flags >> 6) & 0xFFFFu;
    uint32_t compBlockSize = flags & 0x3Fu;
    if (compBlockSize == 0x3Fu) {
        if (!br.readU32(compBlockSize)) return false;
    } else {
        compBlockSize <<= 11;
    }

    uint64_t dataOffset = 0;
    if (bOffset32) {
        uint32_t v = 0;
        if (!br.readU32(v)) return false;
        dataOffset = v;
    } else {
        if (!br.readU64(dataOffset)) return false;
    }

    uint64_t uncompSize = 0;
    if (bUncomp32) {
        uint32_t v = 0;
        if (!br.readU32(v)) return false;
        uncompSize = v;
    } else {
        if (!br.readU64(uncompSize)) return false;
    }

    uint64_t compSize = uncompSize;
    if (compMethodIdx != 0) {
        if (bComp32) {
            uint32_t v = 0;
            if (!br.readU32(v)) return false;
            compSize = v;
        } else {
            if (!br.readU64(compSize)) return false;
        }
    }

    const uint32_t hdrSize = 28u + 20u + (compMethodIdx != 0 ? (4u + blockCount * 16u) : 0u) + 1u + 4u;

    outEntry.dataOffset = dataOffset;
    outEntry.compressedSize = compSize;
    outEntry.uncompressedSize = uncompSize;
    outEntry.compressionMethodIdx = compMethodIdx;
    outEntry.compressionName = resolveCompressionName(methods, compMethodIdx);
    outEntry.encrypted = bEncrypted;
    outEntry.compressionBlockSize = compBlockSize;
    outEntry.headerSize = hdrSize;
    outEntry.blocks.clear();
    return true;
}


} // namespace

// PakReader
// =========================================================================

PakStatus PakReader::open(const QString &pakPath, PakReader &out, QString *errorOut)
{
    out = PakReader{};
    QFile file(pakPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open PAK file %1: %2").arg(pakPath, file.errorString());
        return PakStatus::IoError;
    }

    const qint64 rawSize = file.size();
    if (rawSize < 44) {
        if (errorOut) *errorOut = QStringLiteral("PAK file too small: %1 bytes").arg(rawSize);
        return PakStatus::InvalidMagic;
    }
    const uint64_t fileSize = static_cast<uint64_t>(rawSize);

    // O(1) tail seek: read at most last 256 bytes and probe standard FPakInfo footer sizes.
    const uint64_t peekLen = std::min<uint64_t>(fileSize, 256ULL);
    if (!file.seek(static_cast<qint64>(fileSize - peekLen))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to seek to PAK footer");
        return PakStatus::IoError;
    }
    const QByteArray tailBuf = file.read(static_cast<qint64>(peekLen));
    if (static_cast<uint64_t>(tailBuf.size()) != peekLen) {
        if (errorOut) *errorOut = QStringLiteral("Short read on PAK footer");
        return PakStatus::IoError;
    }

    struct FooterInfo {
        bool found = false;
        uint8_t encryptedIndex = 0;
        uint8_t frozenIndex = 0;
        uint32_t version = 0;
        uint64_t indexOffset = 0;
        uint64_t indexSize = 0;
        QStringList methods;
    };

    FooterInfo footer;
    static constexpr uint32_t kCandidateTailSizes[] = {221u, 222u, 189u, 61u, 45u, 44u};
    for (uint32_t tailSize : kCandidateTailSizes) {
        if (peekLen < tailSize) continue;
        const size_t baseOff = static_cast<size_t>(peekLen - tailSize);
        ByteReader br(tailBuf);
        br.seek(baseOff);

        uint8_t encIdx = 0;
        if (tailSize >= 61u) {
            if (!br.skip(16) || !br.readU8(encIdx)) continue;
        } else if (tailSize == 45u) {
            if (!br.readU8(encIdx)) continue;
        }

        uint32_t magic = 0, version = 0;
        uint64_t indexOffset = 0, indexSize = 0;
        if (!br.readU32(magic) || !br.readU32(version) || !br.readU64(indexOffset) || !br.readU64(indexSize)) {
            continue;
        }
        if (magic != kPakMagic) continue;
        if (version == 0 || version > 32u) continue;
        if (!br.skip(20)) continue; // 20B IndexHash

        uint8_t frozenIdx = 0;
        if (tailSize == 222u) {
            if (!br.readU8(frozenIdx)) continue; // bFrozenIndex (v9)
        }

        QStringList methods;
        if (tailSize == 221u || tailSize == 222u || tailSize == 189u) {
            const int slotCount = (tailSize == 189u) ? 4 : 5;
            for (int i = 0; i < slotCount; ++i) {
                QByteArray slot;
                if (!br.readBytes(32, slot)) break;
                const int nul = slot.indexOf('\0');
                const QByteArray trimmed = (nul >= 0) ? slot.left(nul) : slot;
                methods.append(QString::fromLatin1(trimmed));
            }
        }

        footer.found = true;
        footer.encryptedIndex = encIdx;
        footer.frozenIndex = frozenIdx;
        footer.version = version;
        footer.indexOffset = indexOffset;
        footer.indexSize = indexSize;
        footer.methods = std::move(methods);
        break;
    }

    if (!footer.found) {
        if (errorOut) *errorOut = QStringLiteral("Invalid PAK magic (expected 0x5A6F12E1)");
        return PakStatus::InvalidMagic;
    }

    if (footer.encryptedIndex != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("PAK index is encrypted (bEncryptedIndex=1); use UE4SS or in-place live translation");
        }
        return PakStatus::EncryptedIndex;
    }

    if (footer.version == 9u && footer.frozenIndex != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("PAK v9 frozen index (bFrozenIndex=1) is not supported offline; use UE4SS or in-place live translation");
        }
        return PakStatus::UnsupportedVersion;
    }

    if (footer.version < 8u || footer.version > 12u) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported PAK version: %1").arg(footer.version);
        return PakStatus::UnsupportedVersion;
    }

    if (footer.indexSize > kMaxPakIndexBytes || footer.indexOffset > fileSize || footer.indexSize > fileSize - footer.indexOffset) {
        if (errorOut) *errorOut = QStringLiteral("Corrupt PAK index bounds");
        return PakStatus::CorruptArchive;
    }

    if (!file.seek(static_cast<qint64>(footer.indexOffset))) {
        if (errorOut) *errorOut = QStringLiteral("Cannot seek to PAK index");
        return PakStatus::IoError;
    }
    const QByteArray indexBuf = file.read(static_cast<qint64>(footer.indexSize));
    if (static_cast<uint64_t>(indexBuf.size()) != footer.indexSize) {
        if (errorOut) *errorOut = QStringLiteral("Short read on PAK index");
        return PakStatus::CorruptArchive;
    }

    ByteReader ir(indexBuf);
    QString mountPoint;
    if (!ir.readFString(mountPoint, 65536u)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to read PAK MountPoint");
        return PakStatus::CorruptArchive;
    }

    QVector<PakEntryInfo> entries;

    if (footer.version <= 9u) {
        // PAK v8 / v9 sequential index
        uint32_t entryCount = 0;
        if (!ir.readU32(entryCount) || entryCount > kMaxPakEntries) {
            if (errorOut) *errorOut = QStringLiteral("Invalid PAK v8/v9 entry count");
            return PakStatus::CorruptArchive;
        }
        entries.reserve(static_cast<qsizetype>(entryCount));
        for (uint32_t i = 0; i < entryCount; ++i) {
            QString relName;
            if (!ir.readFString(relName, 65536u)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated filename in PAK v8/v9 index");
                return PakStatus::CorruptArchive;
            }
            PakEntryInfo info;
            if (!parseFullPakEntry(ir, footer.methods, info)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated FPakEntry in PAK v8/v9 index");
                return PakStatus::CorruptArchive;
            }
            info.virtualPath = normalizeVirtualPath(mountPoint, relName);
            entries.push_back(std::move(info));
        }
    } else {
        // PAK v10 / v11 / v12 PrimaryIndex + FullDirectoryIndex + EncodedPakEntries
        uint32_t numEntries = 0;
        uint64_t pathHashSeed = 0;
        uint32_t bHasPathHash = 0;
        if (!ir.readU32(numEntries) || numEntries > kMaxPakEntries
            || !ir.readU64(pathHashSeed) || !ir.readU32(bHasPathHash)) {
            if (errorOut) *errorOut = QStringLiteral("Corrupt PAK v11 primary index header");
            return PakStatus::CorruptArchive;
        }
        if (bHasPathHash != 0) {
            if (!ir.skip(8 + 8 + 20)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated PathHashIndex header");
                return PakStatus::CorruptArchive;
            }
        }
        uint32_t bHasFullDir = 0;
        uint64_t fullDirOffset = 0, fullDirSize = 0;
        if (!ir.readU32(bHasFullDir)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated FullDirectoryIndex flag");
            return PakStatus::CorruptArchive;
        }
        if (bHasFullDir != 0) {
            if (!ir.readU64(fullDirOffset) || !ir.readU64(fullDirSize) || !ir.skip(20)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated FullDirectoryIndex header");
                return PakStatus::CorruptArchive;
            }
        }

        uint32_t encodedEntriesSize = 0;
        if (!ir.readU32(encodedEntriesSize) || encodedEntriesSize > kMaxPakIndexBytes) {
            if (errorOut) *errorOut = QStringLiteral("Invalid EncodedPakEntries size");
            return PakStatus::CorruptArchive;
        }
        QByteArray encodedBuf;
        if (!ir.readBytes(encodedEntriesSize, encodedBuf)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated EncodedPakEntries buffer");
            return PakStatus::CorruptArchive;
        }

        uint32_t legacyCount = 0;
        if (!ir.readU32(legacyCount) || legacyCount > kMaxPakEntries) {
            if (errorOut) *errorOut = QStringLiteral("Invalid legacy files count in PAK v11 index");
            return PakStatus::CorruptArchive;
        }
        QVector<PakEntryInfo> legacyFiles;
        legacyFiles.reserve(static_cast<qsizetype>(legacyCount));
        for (uint32_t i = 0; i < legacyCount; ++i) {
            PakEntryInfo le;
            if (!parseFullPakEntry(ir, footer.methods, le)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated legacy FPakEntry");
                return PakStatus::CorruptArchive;
            }
            legacyFiles.push_back(std::move(le));
        }

        if (bHasFullDir != 0 && fullDirSize > 0) {
            if (fullDirSize > kMaxPakIndexBytes || fullDirOffset > fileSize || fullDirSize > fileSize - fullDirOffset) {
                if (errorOut) *errorOut = QStringLiteral("Corrupt FullDirectoryIndex bounds");
                return PakStatus::CorruptArchive;
            }
            if (!file.seek(static_cast<qint64>(fullDirOffset))) {
                if (errorOut) *errorOut = QStringLiteral("Failed to seek to FullDirectoryIndex");
                return PakStatus::IoError;
            }
            const QByteArray fullDirBuf = file.read(static_cast<qint64>(fullDirSize));
            if (static_cast<uint64_t>(fullDirBuf.size()) != fullDirSize) {
                if (errorOut) *errorOut = QStringLiteral("Short read on FullDirectoryIndex");
                return PakStatus::CorruptArchive;
            }

            ByteReader fr(fullDirBuf);
            uint32_t dirCount = 0;
            if (!fr.readU32(dirCount) || dirCount > kMaxPakEntries) {
                if (errorOut) *errorOut = QStringLiteral("Invalid directory count in FullDirectoryIndex");
                return PakStatus::CorruptArchive;
            }
            entries.reserve(static_cast<qsizetype>(std::min<uint32_t>(numEntries, kMaxPakEntries)));

            for (uint32_t d = 0; d < dirCount; ++d) {
                QString dirName;
                uint32_t fileCount = 0;
                if (!fr.readFString(dirName, 65536u) || !fr.readU32(fileCount)) {
                    if (errorOut) *errorOut = QStringLiteral("Truncated directory in FullDirectoryIndex");
                    return PakStatus::CorruptArchive;
                }
                if (static_cast<uint64_t>(entries.size()) + fileCount > kMaxPakEntries) {
                    if (errorOut) *errorOut = QStringLiteral("PAK FullDirectoryIndex exceeds max entries");
                    return PakStatus::CorruptArchive;
                }
                for (uint32_t f = 0; f < fileCount; ++f) {
                    QString fileName;
                    int32_t encOff = 0;
                    if (!fr.readFString(fileName, 65536u) || !fr.readI32(encOff)) {
                        if (errorOut) *errorOut = QStringLiteral("Truncated file entry in FullDirectoryIndex");
                        return PakStatus::CorruptArchive;
                    }
                    if (encOff == std::numeric_limits<int32_t>::min()) {
                        continue; // Deleted marker
                    }

                    PakEntryInfo info;
                    if (encOff >= 0) {
                        if (!decodeEncodedPakEntry(encodedBuf, encOff, footer.methods, info)) {
                            if (errorOut) *errorOut = QStringLiteral("Invalid EncodedPakEntry offset %1").arg(encOff);
                            return PakStatus::CorruptArchive;
                        }
                    } else {
                        const int64_t legIdx = -static_cast<int64_t>(encOff) - 1;
                        if (legIdx < 0 || legIdx >= legacyFiles.size()) {
                            if (errorOut) *errorOut = QStringLiteral("Invalid legacy FPakEntry index %1").arg(legIdx);
                            return PakStatus::CorruptArchive;
                        }
                        info = legacyFiles[static_cast<qsizetype>(legIdx)];
                    }

                    QString combinedRel = dirName;
                    if (!combinedRel.isEmpty() && !combinedRel.endsWith(QLatin1Char('/')) && !combinedRel.endsWith(QLatin1Char('\\'))) {
                        combinedRel.append(QLatin1Char('/'));
                    }
                    combinedRel.append(fileName);
                    info.virtualPath = normalizeVirtualPath(mountPoint, combinedRel);
                    entries.push_back(std::move(info));
                }
            }
        }
    }

    out.m_pakPath = pakPath;
    out.m_fileSize = fileSize;
    out.m_version = footer.version;
    out.m_mountPoint = mountPoint;
    out.m_compressionMethods = std::move(footer.methods);
    out.m_entries = std::move(entries);
    return PakStatus::Ok;
}

PakStatus PakReader::readEntry(const PakEntryInfo &entry, QByteArray &outBytes, QString *errorOut) const
{
    outBytes.clear();
    if (entry.encrypted) {
        if (errorOut) *errorOut = QStringLiteral("PAK entry is encrypted: %1").arg(entry.virtualPath);
        return PakStatus::EncryptedEntry;
    }
    if (entry.uncompressedSize > kMaxSingleEntryOutputBytes) {
        if (errorOut) {
            *errorOut = QStringLiteral("PAK entry exceeds 64MB single-entry output cap: %1 bytes").arg(entry.uncompressedSize);
        }
        return PakStatus::CorruptArchive;
    }
    if (entry.dataOffset >= m_fileSize) {
        if (errorOut) *errorOut = QStringLiteral("PAK entry dataOffset out of file bounds");
        return PakStatus::CorruptArchive;
    }

    QFile file(m_pakPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot reopen PAK file %1").arg(m_pakPath);
        return PakStatus::IoError;
    }

    // Read authoritative inline FPakEntry header at entry.dataOffset
    if (!file.seek(static_cast<qint64>(entry.dataOffset))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to seek to PAK entry header");
        return PakStatus::IoError;
    }

    // First read fixed 48 bytes (offset + size + uncompSize + compMethod + sha1)
    const QByteArray fixedHdr = file.read(48);
    if (fixedHdr.size() != 48) {
        if (errorOut) *errorOut = QStringLiteral("Truncated inline FPakEntry header");
        return PakStatus::CorruptArchive;
    }
    ByteReader fbr(fixedHdr);
    uint64_t inlineOffset = 0, inlineCompSize = 0, inlineUncompSize = 0;
    uint32_t inlineCompMethod = 0;
    fbr.readU64(inlineOffset);
    fbr.readU64(inlineCompSize);
    fbr.readU64(inlineUncompSize);
    fbr.readU32(inlineCompMethod);

    QVector<PakCompressedBlock> blocks;
    uint64_t hdrSize = 48;
    if (inlineCompMethod != 0) {
        const QByteArray bcBytes = file.read(4);
        if (bcBytes.size() != 4) {
            if (errorOut) *errorOut = QStringLiteral("Truncated block count in FPakEntry header");
            return PakStatus::CorruptArchive;
        }
        ByteReader bcr(bcBytes);
        uint32_t blockCount = 0;
        bcr.readU32(blockCount);
        if (blockCount == 0 || blockCount > kMaxPakBlocks) {
            if (errorOut) *errorOut = QStringLiteral("Invalid compressed block count: %1").arg(blockCount);
            return PakStatus::CorruptArchive;
        }
        const uint64_t blkTableBytes = static_cast<uint64_t>(blockCount) * 16ULL;
        const QByteArray blkBuf = file.read(static_cast<qint64>(blkTableBytes));
        if (static_cast<uint64_t>(blkBuf.size()) != blkTableBytes) {
            if (errorOut) *errorOut = QStringLiteral("Truncated compressed block table");
            return PakStatus::CorruptArchive;
        }
        ByteReader btr(blkBuf);
        blocks.reserve(static_cast<qsizetype>(blockCount));
        for (uint32_t i = 0; i < blockCount; ++i) {
            PakCompressedBlock blk;
            btr.readU64(blk.startOffset);
            btr.readU64(blk.endOffset);
            blocks.push_back(blk);
        }
        hdrSize += 4ULL + blkTableBytes;
    }

    const QByteArray tailHdr = file.read(5);
    if (tailHdr.size() != 5) {
        if (errorOut) *errorOut = QStringLiteral("Truncated FPakEntry flags/blockSize");
        return PakStatus::CorruptArchive;
    }
    const uint8_t inlineFlags = static_cast<uint8_t>(tailHdr[0]);
    uint32_t inlineCompBlockSize = 0;
    {
        ByteReader tr(tailHdr);
        tr.skip(1);
        tr.readU32(inlineCompBlockSize);
    }
    hdrSize += 5ULL;

    if ((inlineFlags & 1u) != 0) {
        if (errorOut) *errorOut = QStringLiteral("PAK entry is encrypted: %1").arg(entry.virtualPath);
        return PakStatus::EncryptedEntry;
    }

    const uint64_t expectedUncomp = entry.uncompressedSize;
    if (inlineCompMethod == 0) {
        if (entry.dataOffset + hdrSize > m_fileSize || expectedUncomp > m_fileSize - (entry.dataOffset + hdrSize)) {
            if (errorOut) *errorOut = QStringLiteral("Uncompressed PAK entry out of bounds");
            return PakStatus::CorruptArchive;
        }
        if (!file.seek(static_cast<qint64>(entry.dataOffset + hdrSize))) {
            if (errorOut) *errorOut = QStringLiteral("Failed to seek to uncompressed entry payload");
            return PakStatus::IoError;
        }
        outBytes = file.read(static_cast<qint64>(expectedUncomp));
        if (static_cast<uint64_t>(outBytes.size()) != expectedUncomp) {
            outBytes.clear();
            if (errorOut) *errorOut = QStringLiteral("Short read on uncompressed PAK entry");
            return PakStatus::CorruptArchive;
        }
        return PakStatus::Ok;
    }

    // Compressed entry: only Zlib is supported offline via Qt6::Core qUncompress
    const QString methodName = resolveCompressionName(m_compressionMethods, inlineCompMethod);
    if (methodName.compare(QStringLiteral("Zlib"), Qt::CaseInsensitive) != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("Unsupported PAK compression method '%1' for offline extraction; use UE4SS or in-place live translation")
                            .arg(methodName.isEmpty() ? QString::number(inlineCompMethod) : methodName);
        }
        return PakStatus::UnsupportedCompression;
    }

    outBytes.reserve(static_cast<qsizetype>(expectedUncomp));
    uint64_t remainingUncomp = expectedUncomp;

    for (qsizetype bi = 0; bi < blocks.size(); ++bi) {
        const PakCompressedBlock &blk = blocks[bi];
        if (blk.endOffset < blk.startOffset || blk.startOffset > m_fileSize || blk.endOffset > m_fileSize
            || blk.startOffset > m_fileSize - entry.dataOffset) {
            outBytes.clear();
            if (errorOut) *errorOut = QStringLiteral("Corrupt compressed block range");
            return PakStatus::CorruptArchive;
        }
        const uint64_t compLen = blk.endOffset - blk.startOffset;
        if (compLen > kMaxSingleEntryOutputBytes) {
            outBytes.clear();
            if (errorOut) *errorOut = QStringLiteral("Compressed block exceeds single-entry cap");
            return PakStatus::CorruptArchive;
        }

        // PAK v8+ stores block offsets relative to entry.dataOffset
        const uint64_t absStart = entry.dataOffset + blk.startOffset;
        if (absStart > m_fileSize || compLen > m_fileSize - absStart) {
            outBytes.clear();
            if (errorOut) *errorOut = QStringLiteral("Compressed block out of PAK file bounds");
            return PakStatus::CorruptArchive;
        }
        if (!file.seek(static_cast<qint64>(absStart))) {
            outBytes.clear();
            if (errorOut) *errorOut = QStringLiteral("Failed to seek to compressed block");
            return PakStatus::IoError;
        }

        QByteArray prefixed;
        prefixed.resize(static_cast<qsizetype>(4ULL + compLen));
        const uint32_t blockExpectedUncomp = static_cast<uint32_t>(
            (bi + 1 < blocks.size() && inlineCompBlockSize > 0)
                ? std::min<uint64_t>(inlineCompBlockSize, remainingUncomp)
                : remainingUncomp);
        qToBigEndian<quint32>(blockExpectedUncomp, reinterpret_cast<uchar *>(prefixed.data()));

        const qint64 got = file.read(prefixed.data() + 4, static_cast<qint64>(compLen));
        if (got != static_cast<qint64>(compLen)) {
            outBytes.clear();
            if (errorOut) *errorOut = QStringLiteral("Short read on compressed block");
            return PakStatus::CorruptArchive;
        }

        const QByteArray decomp = qUncompress(prefixed);
        if (decomp.isEmpty() && blockExpectedUncomp > 0) {
            outBytes.clear();
            if (errorOut) *errorOut = QStringLiteral("Zlib decompression failed on block %1").arg(bi);
            return PakStatus::CorruptArchive;
        }
        if (static_cast<uint64_t>(outBytes.size()) + static_cast<uint64_t>(decomp.size()) > kMaxSingleEntryOutputBytes) {
            outBytes.clear();
            if (errorOut) *errorOut = QStringLiteral("Decompressed PAK entry exceeds 64MB cap");
            return PakStatus::CorruptArchive;
        }
        outBytes.append(decomp);
        remainingUncomp = (static_cast<uint64_t>(decomp.size()) >= remainingUncomp)
                              ? 0ULL
                              : (remainingUncomp - static_cast<uint64_t>(decomp.size()));
    }

    if (static_cast<uint64_t>(outBytes.size()) != expectedUncomp) {
        outBytes.clear();
        if (errorOut) {
            *errorOut = QStringLiteral("Decompressed size mismatch (expected %1)").arg(expectedUncomp);
        }
        return PakStatus::CorruptArchive;
    }

    return PakStatus::Ok;
}

// =========================================================================
// writePatchPakV8
// =========================================================================

bool writePatchPakV8(const QString &destPakPath,
                     const QString &mountPoint,
                     const QVector<PakPatchFile> &files,
                     QString *errorOut)
{
    const QFileInfo fi(destPakPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create output directory: %1").arg(fi.absolutePath());
        return false;
    }

    QSaveFile sf(destPakPath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open %1 for writing: %2").arg(destPakPath, sf.errorString());
        return false;
    }

    struct WrittenRecord {
        QString relPath;
        uint64_t dataOffset = 0;
        uint64_t size = 0;
        QByteArray sha1;
    };
    QVector<WrittenRecord> records;
    records.reserve(files.size());

    uint64_t curOffset = 0;
    for (const PakPatchFile &pf : files) {
        QString rel = pf.relativePathFromMount;
        rel.replace(QLatin1Char('\\'), QLatin1Char('/'));
        while (rel.startsWith(QLatin1Char('/'))) rel.remove(0, 1);

        const QByteArray sha1 = QCryptographicHash::hash(pf.bytes, QCryptographicHash::Sha1);
        const uint64_t sz = static_cast<uint64_t>(pf.bytes.size());

        // 53-byte inline FPakEntry header (offset=0, uncompressed)
        QByteArray hdr;
        hdr.reserve(53);
        appendU64LE(hdr, 0ULL);
        appendU64LE(hdr, sz);
        appendU64LE(hdr, sz);
        appendU32LE(hdr, 0u); // compressionMethod = 0 (None)
        hdr.append(sha1);
        hdr.append(char(0));  // flags = 0 (unencrypted)
        appendU32LE(hdr, 0u); // compressionBlockSize = 0

        if (sf.write(hdr) != hdr.size() || (!pf.bytes.isEmpty() && sf.write(pf.bytes) != pf.bytes.size())) {
            sf.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Write error while emitting PAK entry %1").arg(rel);
            return false;
        }

        records.push_back(WrittenRecord{rel, curOffset, sz, sha1});
        curOffset += static_cast<uint64_t>(hdr.size()) + sz;
    }

    // Build PAK v8b Index
    const uint64_t indexOffset = curOffset;
    QByteArray indexBuf;
    appendFString(indexBuf, mountPoint.isEmpty() ? QStringLiteral("../../../") : mountPoint);
    appendU32LE(indexBuf, static_cast<uint32_t>(records.size()));
    for (const WrittenRecord &rec : records) {
        appendFString(indexBuf, rec.relPath);
        appendU64LE(indexBuf, rec.dataOffset);
        appendU64LE(indexBuf, rec.size);
        appendU64LE(indexBuf, rec.size);
        appendU32LE(indexBuf, 0u);
        indexBuf.append(rec.sha1);
        indexBuf.append(char(0));
        appendU32LE(indexBuf, 0u);
    }

    const QByteArray indexSha1 = QCryptographicHash::hash(indexBuf, QCryptographicHash::Sha1);

    // 221-byte FPakInfo footer (v8b: 16B GUID + 1B enc + 4B magic + 4B ver + 8B idxOff + 8B idxSz + 20B sha1 + 160B methods)
    QByteArray footer;
    footer.reserve(221);
    footer.append(QByteArray(16, '\0'));
    footer.append(char(0)); // bEncryptedIndex = 0
    appendU32LE(footer, kPakMagic);
    appendU32LE(footer, 8u);
    appendU64LE(footer, indexOffset);
    appendU64LE(footer, static_cast<uint64_t>(indexBuf.size()));
    footer.append(indexSha1);
    footer.append(QByteArray(5 * 32, '\0'));

    if (sf.write(indexBuf) != indexBuf.size() || sf.write(footer) != footer.size() || !sf.commit()) {
        sf.cancelWriting();
        if (errorOut) *errorOut = QStringLiteral("Failed to commit PAK v8 file %1: %2").arg(destPakPath, sf.errorString());
        return false;
    }
    return true;
}

} // namespace parsers::unreal
