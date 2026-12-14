#include "parsers/GodotPck.h"
#include "foundation/SafeFs.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cstring>

namespace parsers::godot {
namespace {

constexpr uint32_t kPckMagic = 0x43504447u; // "GDPC" little-endian
constexpr uint32_t kPackDirEncrypted = 1u << 0;
constexpr uint32_t kPackRelFileBase  = 1u << 1;
constexpr uint32_t kPackFileEncrypted = 1u << 0;

constexpr uint32_t kMaxFileCount = 1000000u;
constexpr uint32_t kMaxPathLen = 4096u;
constexpr uint64_t kMaxReadEntryBytes = 64ULL * 1024ULL * 1024ULL;
constexpr qint64 kStreamChunkBytes = 64 * 1024;

bool readExact(QFile &f, void *dst, qint64 n)
{
    if (n <= 0) return true;
    return f.read(reinterpret_cast<char *>(dst), n) == n;
}

bool readU32LE(QFile &f, uint32_t &out)
{
    uint8_t b[4] = {};
    if (!readExact(f, b, 4)) return false;
    out = uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
    return true;
}

bool readU64LE(QFile &f, uint64_t &out)
{
    uint32_t lo = 0, hi = 0;
    if (!readU32LE(f, lo) || !readU32LE(f, hi)) return false;
    out = uint64_t(lo) | (uint64_t(hi) << 32);
    return true;
}

void putU32LE(QByteArray &out, uint32_t v)
{
    out.append(char(v & 0xFFu));
    out.append(char((v >> 8) & 0xFFu));
    out.append(char((v >> 16) & 0xFFu));
    out.append(char((v >> 24) & 0xFFu));
}

void putU64LE(QByteArray &out, uint64_t v)
{
    putU32LE(out, uint32_t(v & 0xFFFFFFFFULL));
    putU32LE(out, uint32_t((v >> 32) & 0xFFFFFFFFULL));
}

uint64_t align16(uint64_t v)
{
    return (v + 15ULL) & ~15ULL;
}

uint32_t pad4Len(uint32_t n)
{
    return (n + 3u) & ~3u;
}

bool writeAll(agt::fs::AtomicTempFile &dev, const char *data, qint64 len)
{
    qint64 written = 0;
    while (written < len) {
        const qint64 w = dev.write(data + written, len - written);
        if (w <= 0) return false;
        written += w;
    }
    return true;
}

bool writeZeros(agt::fs::AtomicTempFile &dev, uint64_t count)
{
    static const char kZeroBuf[4096] = {};
    while (count > 0) {
        const uint64_t chunk = std::min<uint64_t>(count, sizeof(kZeroBuf));
        if (!writeAll(dev, kZeroBuf, qint64(chunk))) return false;
        count -= chunk;
    }
    return true;
}

bool streamCopy(QFile &src, uint64_t srcOffset, uint64_t byteCount, agt::fs::AtomicTempFile &dst, const std::atomic<bool> &cancelFlag, bool *cancelledOut = nullptr)
{
    if (byteCount == 0) return true;
    if (!src.seek(qint64(srcOffset))) return false;
    QByteArray buf;
    buf.resize(int(std::min<uint64_t>(byteCount, uint64_t(kStreamChunkBytes))));
    uint64_t remaining = byteCount;
    while (remaining > 0) {
        if (cancelFlag.load()) {
            if (cancelledOut) *cancelledOut = true;
            return false;
        }
        const qint64 toRead = qint64(std::min<uint64_t>(remaining, uint64_t(buf.size())));
        const qint64 n = src.read(buf.data(), toRead);
        if (n != toRead) return false;
        if (!writeAll(dst, buf.constData(), n)) return false;
        remaining -= uint64_t(n);
    }
    return true;
}

QString stripResPrefix(const QString &p)
{
    if (p.startsWith(QStringLiteral("res://"), Qt::CaseInsensitive)) {
        return p.mid(6);
    }
    return p;
}

bool isSafeRelativeResPath(const QString &rawPath, QString &outNormalized)
{
    QString norm = rawPath;
    norm.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (norm.isEmpty()) return false;
    for (const QChar c : norm) {
        if (c.unicode() < 0x20u) return false;
    }
    QString body = stripResPrefix(norm);
    while (body.startsWith(QLatin1Char('/'))) body.remove(0, 1);
    if (body.isEmpty()) return false;
    // Reject Windows drive letters (e.g. "C:/...")
    if (body.size() >= 2 && body[1] == QLatin1Char(':') && body[0].isLetter()) return false;
    const QStringList parts = body.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    for (const QString &seg : parts) {
        if (seg == QLatin1String("..")) return false;
    }
    outNormalized = body;
    return true;
}

QByteArray serializeHeader(const PckHeader &h)
{
    QByteArray out;
    out.reserve(104);
    putU32LE(out, kPckMagic);
    putU32LE(out, h.formatVersion);
    putU32LE(out, h.engineMajor);
    putU32LE(out, h.engineMinor);
    putU32LE(out, h.enginePatch);
    if (h.formatVersion >= 2) {
        putU32LE(out, h.flags);
        putU64LE(out, h.fileBase);
    }
    if (h.formatVersion >= 3) {
        putU64LE(out, h.directoryOffset);
    }
    out.append(QByteArray(64, '\0'));
    return out;
}

void appendDirectoryEntry(QByteArray &out,
                          uint32_t fmtVer,
                          const QByteArray &rawPath,
                          uint64_t storedOffset,
                          uint64_t size,
                          const QByteArray &md5,
                          uint32_t entryFlags)
{
    const uint32_t paddedLen = pad4Len(uint32_t(rawPath.size()));
    putU32LE(out, paddedLen);
    out.append(rawPath);
    if (paddedLen > uint32_t(rawPath.size())) {
        out.append(QByteArray(int(paddedLen - uint32_t(rawPath.size())), '\0'));
    }
    putU64LE(out, storedOffset);
    putU64LE(out, size);
    if (md5.size() == 16) {
        out.append(md5);
    } else {
        out.append(QByteArray(16, '\0'));
    }
    if (fmtVer >= 2) {
        putU32LE(out, entryFlags);
    }
}

} // namespace

PckStatus GodotPck::open(const QString &path, GodotPck &out, QString *errorOut)
{
    out = GodotPck{};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open Godot PCK %1: %2").arg(path, f.errorString());
        return PckStatus::IoError;
    }

    const uint64_t fileSize = uint64_t(f.size());
    if (fileSize < 84ULL) {
        if (errorOut) *errorOut = QStringLiteral("File too small to be a Godot PCK");
        return PckStatus::InvalidMagic;
    }

    uint32_t magic = 0;
    if (!readU32LE(f, magic)) {
        if (errorOut) *errorOut = QStringLiteral("Failed reading PCK magic");
        return PckStatus::IoError;
    }

    PckHeader hdr;
    uint64_t packEnd = fileSize;
    if (magic == kPckMagic) {
        hdr.isEmbeddedExe = false;
        hdr.embeddedStartOffset = 0;
    } else {
        // Probe embedded .exe trailer: [uint64_t packSize][4B "GDPC"] at end of file
        if (fileSize < 96ULL || !f.seek(qint64(fileSize - 12ULL))) {
            if (errorOut) *errorOut = QStringLiteral("Invalid Godot PCK magic");
            return PckStatus::InvalidMagic;
        }
        uint64_t embeddedSize = 0;
        uint32_t trailerMagic = 0;
        if (!readU64LE(f, embeddedSize) || !readU32LE(f, trailerMagic) || trailerMagic != kPckMagic) {
            if (errorOut) *errorOut = QStringLiteral("Invalid Godot PCK magic / missing embedded GDPC trailer");
            return PckStatus::InvalidMagic;
        }
        if (embeddedSize < 84ULL || embeddedSize > fileSize - 12ULL) {
            if (errorOut) *errorOut = QStringLiteral("Embedded Godot PCK size out of bounds");
            return PckStatus::CorruptArchive;
        }
        const uint64_t startOff = fileSize - 12ULL - embeddedSize;
        if (!f.seek(qint64(startOff)) || !readU32LE(f, magic) || magic != kPckMagic) {
            if (errorOut) *errorOut = QStringLiteral("Embedded Godot PCK header magic mismatch");
            return PckStatus::CorruptArchive;
        }
        hdr.isEmbeddedExe = true;
        hdr.embeddedStartOffset = startOff;
        packEnd = fileSize - 12ULL;
    }

    if (!readU32LE(f, hdr.formatVersion)
        || !readU32LE(f, hdr.engineMajor)
        || !readU32LE(f, hdr.engineMinor)
        || !readU32LE(f, hdr.enginePatch)) {
        if (errorOut) *errorOut = QStringLiteral("Truncated Godot PCK header");
        return PckStatus::CorruptArchive;
    }

    if (hdr.formatVersion < 1u || hdr.formatVersion > 4u) {
        out.m_header = hdr;
        if (errorOut) *errorOut = QStringLiteral("Unsupported Godot PCK format version: %1").arg(hdr.formatVersion);
        return PckStatus::UnsupportedVersion;
    }

    if (hdr.formatVersion >= 2u) {
        if (!readU32LE(f, hdr.flags) || !readU64LE(f, hdr.fileBase)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated Godot PCK v2+ header");
            return PckStatus::CorruptArchive;
        }
    }
    if (hdr.formatVersion >= 3u) {
        if (!readU64LE(f, hdr.directoryOffset)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated Godot PCK v3+ directoryOffset");
            return PckStatus::CorruptArchive;
        }
    }

    // Skip 16 * uint32_t reserved bytes (64 bytes)
    const uint64_t afterReserved = uint64_t(f.pos()) + 64ULL;
    if (afterReserved > packEnd || !f.seek(qint64(afterReserved))) {
        if (errorOut) *errorOut = QStringLiteral("Truncated Godot PCK reserved header");
        return PckStatus::CorruptArchive;
    }

    out.m_filePath = path;
    out.m_header = hdr;

    if (hdr.formatVersion >= 2u && (hdr.flags & kPackDirEncrypted) != 0u) {
        if (errorOut) {
            *errorOut = QStringLiteral(
                "该 Godot .pck 开启了目录加密 (flags & 1)，无法离线解包，请改用原位文本钩子实时翻译 / "
                "Godot .pck directory is encrypted (PACK_DIR_ENCRYPTED); use in-place live text hook instead.");
        }
        return PckStatus::EncryptedDirectory;
    }

    // Seek to directory table
    if (hdr.formatVersion >= 3u) {
        if (hdr.directoryOffset > packEnd - hdr.embeddedStartOffset) {
            if (errorOut) *errorOut = QStringLiteral("Godot PCK directoryOffset out of bounds");
            return PckStatus::CorruptArchive;
        }
        const uint64_t dirPos = hdr.embeddedStartOffset + hdr.directoryOffset;
        if (dirPos + 4ULL > packEnd || !f.seek(qint64(dirPos))) {
            if (errorOut) *errorOut = QStringLiteral("Failed seeking to Godot PCK directory");
            return PckStatus::CorruptArchive;
        }
    }

    uint32_t fileCount = 0;
    if (!readU32LE(f, fileCount)) {
        if (errorOut) *errorOut = QStringLiteral("Failed reading Godot PCK fileCount");
        return PckStatus::CorruptArchive;
    }
    if (fileCount > kMaxFileCount) {
        if (errorOut) *errorOut = QStringLiteral("Godot PCK fileCount exceeds safety cap: %1").arg(fileCount);
        return PckStatus::CorruptArchive;
    }
    // Each entry is at least 36 bytes (v1) or 40 bytes (v2+)
    const uint64_t minEntryBytes = (hdr.formatVersion >= 2u) ? 40ULL : 36ULL;
    if (uint64_t(fileCount) * minEntryBytes > packEnd - uint64_t(f.pos())) {
        if (errorOut) *errorOut = QStringLiteral("Godot PCK directory truncated for fileCount=%1").arg(fileCount);
        return PckStatus::CorruptArchive;
    }

    // Effective base offset for entry payloads
    uint64_t effectiveFileBase = hdr.embeddedStartOffset;
    if (hdr.formatVersion >= 2u) {
        if ((hdr.flags & kPackRelFileBase) != 0u || !hdr.isEmbeddedExe) {
            if (hdr.fileBase > packEnd - hdr.embeddedStartOffset) {
                if (errorOut) *errorOut = QStringLiteral("Godot PCK fileBase out of bounds");
                return PckStatus::CorruptArchive;
            }
            effectiveFileBase = hdr.embeddedStartOffset + hdr.fileBase;
        } else {
            // Legacy Godot 4.0-4.2 embedded exe without PACK_REL_FILEBASE stored absolute fileBase
            if (hdr.fileBase >= hdr.embeddedStartOffset && hdr.fileBase <= packEnd) {
                effectiveFileBase = hdr.fileBase;
            } else if (hdr.fileBase <= packEnd - hdr.embeddedStartOffset) {
                effectiveFileBase = hdr.embeddedStartOffset + hdr.fileBase;
            } else {
                if (errorOut) *errorOut = QStringLiteral("Godot PCK embedded fileBase out of bounds");
                return PckStatus::CorruptArchive;
            }
        }
    }

    out.m_entries.reserve(int(fileCount));
    for (uint32_t i = 0; i < fileCount; ++i) {
        uint32_t pathLen = 0;
        if (!readU32LE(f, pathLen) || pathLen == 0u || pathLen > kMaxPathLen) {
            if (errorOut) *errorOut = QStringLiteral("Invalid Godot PCK pathLen at entry %1").arg(i);
            return PckStatus::CorruptArchive;
        }
        const uint64_t curPos = uint64_t(f.pos());
        if (curPos > packEnd || uint64_t(pathLen) > packEnd - curPos) {
            if (errorOut) *errorOut = QStringLiteral("Truncated Godot PCK path at entry %1").arg(i);
            return PckStatus::CorruptArchive;
        }
        QByteArray rawPathBuf(int(pathLen), '\0');
        if (!readExact(f, rawPathBuf.data(), qint64(pathLen))) {
            if (errorOut) *errorOut = QStringLiteral("Short read of Godot PCK path at entry %1").arg(i);
            return PckStatus::CorruptArchive;
        }
        // Strip trailing NUL padding bytes
        int trimmedLen = rawPathBuf.size();
        while (trimmedLen > 0 && rawPathBuf[trimmedLen - 1] == '\0') --trimmedLen;
        const QByteArray rawPath = rawPathBuf.left(trimmedLen);

        QString normPath;
        if (!isSafeRelativeResPath(QString::fromUtf8(rawPath), normPath)) {
            if (errorOut) *errorOut = QStringLiteral("Unsafe/traversal path in Godot PCK at entry %1").arg(i);
            return PckStatus::CorruptArchive;
        }

        uint64_t rawOffset = 0;
        uint64_t entrySize = 0;
        QByteArray md5(16, '\0');
        uint32_t entryFlags = 0;
        if (!readU64LE(f, rawOffset) || !readU64LE(f, entrySize) || !readExact(f, md5.data(), 16)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated Godot PCK entry metadata at %1").arg(i);
            return PckStatus::CorruptArchive;
        }
        if (hdr.formatVersion >= 2u && !readU32LE(f, entryFlags)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated Godot PCK entry flags at %1").arg(i);
            return PckStatus::CorruptArchive;
        }

        if (rawOffset > packEnd - effectiveFileBase) {
            if (errorOut) *errorOut = QStringLiteral("Godot PCK entry offset out of bounds: %1").arg(normPath);
            return PckStatus::CorruptArchive;
        }
        const uint64_t absOffset = effectiveFileBase + rawOffset;
        if (entrySize > packEnd - absOffset) {
            if (errorOut) *errorOut = QStringLiteral("Godot PCK entry size out of bounds: %1").arg(normPath);
            return PckStatus::CorruptArchive;
        }

        PckEntry entry;
        entry.resPath = std::move(normPath);
        entry.rawPath = rawPath;
        entry.offset = absOffset;
        entry.size = entrySize;
        entry.md5 = std::move(md5);
        entry.flags = entryFlags;
        out.m_entries.push_back(std::move(entry));
    }

    return PckStatus::Ok;
}

PckStatus GodotPck::readEntry(const PckEntry &entry, QByteArray &outBytes, QString *errorOut) const
{
    outBytes.clear();
    if (m_filePath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("GodotPck is not open");
        return PckStatus::IoError;
    }
    if ((entry.flags & kPackFileEncrypted) != 0u) {
        if (errorOut) *errorOut = QStringLiteral("Godot PCK entry is encrypted: %1").arg(entry.resPath);
        return PckStatus::EncryptedDirectory;
    }
    if (entry.size > kMaxReadEntryBytes) {
        if (errorOut) *errorOut = QStringLiteral("Godot PCK entry exceeds 64MB read cap: %1").arg(entry.resPath);
        return PckStatus::CorruptArchive;
    }

    QFile f(m_filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open %1: %2").arg(m_filePath, f.errorString());
        return PckStatus::IoError;
    }
    const uint64_t fileSize = uint64_t(f.size());
    if (entry.offset > fileSize || entry.size > fileSize - entry.offset) {
        if (errorOut) *errorOut = QStringLiteral("Godot PCK entry out of file bounds: %1").arg(entry.resPath);
        return PckStatus::CorruptArchive;
    }
    if (!f.seek(qint64(entry.offset))) {
        if (errorOut) *errorOut = QStringLiteral("Failed seeking to entry: %1").arg(entry.resPath);
        return PckStatus::IoError;
    }
    outBytes.resize(int(entry.size));
    if (entry.size > 0 && !readExact(f, outBytes.data(), qint64(entry.size))) {
        outBytes.clear();
        if (errorOut) *errorOut = QStringLiteral("Short read of Godot PCK entry: %1").arg(entry.resPath);
        return PckStatus::IoError;
    }
    return PckStatus::Ok;
}

PckStatus GodotPck::rebuildWithReplacements(const QString &srcPckPath,
                                            const QString &destPckPath,
                                            const QHash<QString, QByteArray> &replacements,
                                            const std::atomic<bool> &cancelFlag,
                                            QString *errorOut)
{
    GodotPck srcPck;
    const PckStatus st = open(srcPckPath, srcPck, errorOut);
    if (st != PckStatus::Ok) return st;

    // Normalize replacement keys (support both "res://foo" and "foo")
    QHash<QString, QByteArray> normRepl;
    normRepl.reserve(replacements.size());
    for (auto it = replacements.cbegin(); it != replacements.cend(); ++it) {
        QString key = stripResPrefix(QString(it.key()).replace(QLatin1Char('\\'), QLatin1Char('/')));
        while (key.startsWith(QLatin1Char('/'))) key.remove(0, 1);
        normRepl.insert(key, it.value());
    }

    QFile srcFile(srcPckPath);
    if (!srcFile.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open source PCK: %1").arg(srcFile.errorString());
        return PckStatus::IoError;
    }

    const QFileInfo dstInfo(destPckPath);
    if (!QDir().mkpath(dstInfo.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create output directory: %1").arg(dstInfo.absolutePath());
        return PckStatus::IoError;
    }

    agt::fs::AtomicTempFile out(destPckPath);
    if (!out.open()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open destination PCK: %1").arg(out.errorString());
        return PckStatus::IoError;
    }

    bool cancelled = false;
    const PckHeader &oldHdr = srcPck.header();
    PckHeader newHdr = oldHdr;
    if (newHdr.formatVersion >= 2u && newHdr.isEmbeddedExe) {
        newHdr.flags |= kPackRelFileBase;
    }

    // 1. Copy embedded .exe prefix verbatim in 64KB chunks
    if (oldHdr.isEmbeddedExe && oldHdr.embeddedStartOffset > 0) {
        if (!streamCopy(srcFile, 0, oldHdr.embeddedStartOffset, out, cancelFlag, &cancelled)) {
            out.cancelWriting();
            if (cancelled) {
                if (errorOut) *errorOut = QStringLiteral("Cancelled");
                return PckStatus::Cancelled;
            }
            if (errorOut) *errorOut = QStringLiteral("Failed copying embedded EXE prefix");
            return PckStatus::IoError;
        }
    }

    const uint64_t packStart = uint64_t(out.pos());
    const auto &entries = srcPck.entries();

    if (newHdr.formatVersion == 1u || newHdr.formatVersion == 2u) {
        // Directory precedes payload data
        const uint64_t headerSize = (newHdr.formatVersion == 1u) ? 84ULL : 96ULL;
        uint64_t dirSize = 4ULL;
        for (const auto &e : entries) {
            dirSize += 4ULL + uint64_t(pad4Len(uint32_t(e.rawPath.size()))) + 8ULL + 8ULL + 16ULL
                     + (newHdr.formatVersion >= 2u ? 4ULL : 0ULL);
        }
        const uint64_t newFileBase = align16(headerSize + dirSize);
        newHdr.fileBase = newFileBase;

        // Precompute new offsets, sizes, and MD5s
        struct PlanItem {
            uint64_t storedOffset = 0;
            uint64_t newSize = 0;
            QByteArray md5;
            uint32_t flags = 0;
            const QByteArray *replacement = nullptr;
        };
        QVector<PlanItem> plan;
        plan.reserve(entries.size());
        uint64_t relCursor = 0;
        for (const auto &e : entries) {
            relCursor = align16(relCursor);
            PlanItem pi;
            auto rit = normRepl.constFind(e.resPath);
            if (rit != normRepl.constEnd()) {
                pi.replacement = &rit.value();
                pi.newSize = uint64_t(rit.value().size());
                pi.md5 = QCryptographicHash::hash(rit.value(), QCryptographicHash::Md5);
                pi.flags = e.flags & ~kPackFileEncrypted;
            } else {
                pi.newSize = e.size;
                pi.md5 = e.md5;
                pi.flags = e.flags;
            }
            pi.storedOffset = (newHdr.formatVersion == 1u) ? (newFileBase + relCursor) : relCursor;
            relCursor += pi.newSize;
            plan.push_back(pi);
        }

        const QByteArray hdrBytes = serializeHeader(newHdr);
        if (!writeAll(out, hdrBytes.constData(), hdrBytes.size())) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed writing PCK v1/v2 header");
            return PckStatus::IoError;
        }

        constexpr uint64_t kMaxDirBytes = 256ULL * 1024ULL * 1024ULL;
        if (dirSize > kMaxDirBytes) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("PCK v1/v2 directory size exceeds safety cap");
            return PckStatus::CorruptArchive;
        }
        QByteArray dirBuf;
        dirBuf.reserve(int(dirSize));
        putU32LE(dirBuf, uint32_t(entries.size()));
        for (int i = 0; i < entries.size(); ++i) {
            appendDirectoryEntry(dirBuf, newHdr.formatVersion, entries[i].rawPath,
                                 plan[i].storedOffset, plan[i].newSize, plan[i].md5, plan[i].flags);
        }
        if (!writeAll(out, dirBuf.constData(), dirBuf.size())) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed writing PCK v1/v2 directory");
            return PckStatus::IoError;
        }

        const uint64_t curRel = uint64_t(out.pos()) - packStart;
        if (newFileBase > curRel && !writeZeros(out, newFileBase - curRel)) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed writing PCK fileBase padding");
            return PckStatus::IoError;
        }

        for (int i = 0; i < entries.size(); ++i) {
            const uint64_t posRel = uint64_t(out.pos()) - packStart - newFileBase;
            const uint64_t alignedPos = align16(posRel);
            if (alignedPos > posRel && !writeZeros(out, alignedPos - posRel)) {
                out.cancelWriting();
                if (errorOut) *errorOut = QStringLiteral("Failed writing entry alignment padding");
                return PckStatus::IoError;
            }
            if (plan[i].replacement) {
                if (!writeAll(out, plan[i].replacement->constData(), plan[i].replacement->size())) {
                    out.cancelWriting();
                    if (errorOut) *errorOut = QStringLiteral("Failed writing replaced entry: %1").arg(entries[i].resPath);
                    return PckStatus::IoError;
                }
            } else {
                if (!streamCopy(srcFile, entries[i].offset, entries[i].size, out, cancelFlag, &cancelled)) {
                    out.cancelWriting();
                    if (cancelled) {
                        if (errorOut) *errorOut = QStringLiteral("Cancelled");
                        return PckStatus::Cancelled;
                    }
                    if (errorOut) *errorOut = QStringLiteral("Failed streaming entry: %1").arg(entries[i].resPath);
                    return PckStatus::IoError;
                }
            }
        }
    } else {
        // fmtVer 3 & 4: file payloads start at fileBase = 112, directory sits at end of pack
        const uint64_t newFileBase = 112ULL;
        newHdr.fileBase = newFileBase;
        newHdr.directoryOffset = 0ULL;

        const QByteArray placeholderHdr = serializeHeader(newHdr);
        if (!writeAll(out, placeholderHdr.constData(), placeholderHdr.size())
            || !writeZeros(out, newFileBase - uint64_t(placeholderHdr.size()))) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed writing PCK v3/v4 placeholder header");
            return PckStatus::IoError;
        }

        QByteArray dirBuf;
        putU32LE(dirBuf, uint32_t(entries.size()));

        for (int i = 0; i < entries.size(); ++i) {
            if (cancelFlag.load()) {
                out.cancelWriting();
                if (errorOut) *errorOut = QStringLiteral("Cancelled");
                return PckStatus::Cancelled;
            }
            const uint64_t posRelFromPack = uint64_t(out.pos()) - packStart;
            const uint64_t alignedFromPack = align16(posRelFromPack);
            if (alignedFromPack > posRelFromPack && !writeZeros(out, alignedFromPack - posRelFromPack)) {
                out.cancelWriting();
                if (errorOut) *errorOut = QStringLiteral("Failed writing alignment padding");
                return PckStatus::IoError;
            }
            const uint64_t storedOff = (uint64_t(out.pos()) - packStart) - newFileBase;

            auto rit = normRepl.constFind(entries[i].resPath);
            if (rit != normRepl.constEnd()) {
                const QByteArray &rep = rit.value();
                if (!writeAll(out, rep.constData(), rep.size())) {
                    out.cancelWriting();
                    if (errorOut) *errorOut = QStringLiteral("Failed writing replaced entry: %1").arg(entries[i].resPath);
                    return PckStatus::IoError;
                }
                appendDirectoryEntry(dirBuf, newHdr.formatVersion, entries[i].rawPath,
                                     storedOff, uint64_t(rep.size()),
                                     QCryptographicHash::hash(rep, QCryptographicHash::Md5),
                                     entries[i].flags & ~kPackFileEncrypted);
            } else {
                if (!streamCopy(srcFile, entries[i].offset, entries[i].size, out, cancelFlag, &cancelled)) {
                    out.cancelWriting();
                    if (cancelled) {
                        if (errorOut) *errorOut = QStringLiteral("Cancelled");
                        return PckStatus::Cancelled;
                    }
                    if (errorOut) *errorOut = QStringLiteral("Failed streaming entry: %1").arg(entries[i].resPath);
                    return PckStatus::IoError;
                }
                appendDirectoryEntry(dirBuf, newHdr.formatVersion, entries[i].rawPath,
                                     storedOff, entries[i].size, entries[i].md5, entries[i].flags);
            }
        }

        const uint64_t endDataRel = uint64_t(out.pos()) - packStart;
        const uint64_t newDirOffset = align16(endDataRel);
        if (newDirOffset > endDataRel && !writeZeros(out, newDirOffset - endDataRel)) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed writing directory alignment padding");
            return PckStatus::IoError;
        }
        newHdr.directoryOffset = newDirOffset;

        if (!writeAll(out, dirBuf.constData(), dirBuf.size())) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed writing PCK v3/v4 directory");
            return PckStatus::IoError;
        }
        const uint64_t packEndPos = uint64_t(out.pos());

        // Patch final header with exact directoryOffset
        if (!out.seek(qint64(packStart))) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed seeking back to PCK header");
            return PckStatus::IoError;
        }
        const QByteArray finalHdr = serializeHeader(newHdr);
        if (!writeAll(out, finalHdr.constData(), finalHdr.size()) || !out.seek(qint64(packEndPos))) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed patching PCK v3/v4 header");
            return PckStatus::IoError;
        }
    }

    if (newHdr.isEmbeddedExe) {
        const uint64_t packTotalSize = uint64_t(out.pos()) - packStart;
        QByteArray trailer;
        trailer.reserve(12);
        putU64LE(trailer, packTotalSize);
        putU32LE(trailer, kPckMagic);
        if (!writeAll(out, trailer.constData(), trailer.size())) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed writing embedded GDPC trailer");
            return PckStatus::IoError;
        }
    }

    // Close source file BEFORE AtomicTempFile::commit() so in-place rename succeeds on Windows!
    srcFile.close();

    if (!out.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Failed committing rebuilt PCK: %1").arg(out.errorString());
        return PckStatus::IoError;
    }
    return PckStatus::Ok;
}

} // namespace parsers::godot
