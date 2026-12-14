#include "parsers/GameMakerDataWin.h"
#include "foundation/SafeFs.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cstring>
#include <limits>

namespace parsers::gamemaker {
namespace {

constexpr uint32_t kMaxChunkCount = 1024u;
constexpr uint32_t kMaxStrgCount = 1000000u;
constexpr uint32_t kMaxSingleStringBytes = 16u * 1024u * 1024u;
constexpr uint32_t kMaxTxtrAudoCount = 500000u;
constexpr qint64 kStreamChunkBytes = 64 * 1024;

struct ChunkInfo {
    char id[5] = {};
    uint32_t headerOffset = 0;
    uint32_t dataOffset = 0;
    uint32_t size = 0;
};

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

void putU32LE(QByteArray &out, uint32_t v)
{
    out.append(char(v & 0xFFu));
    out.append(char((v >> 8) & 0xFFu));
    out.append(char((v >> 16) & 0xFFu));
    out.append(char((v >> 24) & 0xFFu));
}

void writeU32LEAt(QByteArray &buf, int off, uint32_t v)
{
    buf[off + 0] = char(v & 0xFFu);
    buf[off + 1] = char((v >> 8) & 0xFFu);
    buf[off + 2] = char((v >> 16) & 0xFFu);
    buf[off + 3] = char((v >> 24) & 0xFFu);
}

uint32_t peekU32LE(const QByteArray &buf, int off)
{
    return uint32_t(uint8_t(buf[off]))
         | (uint32_t(uint8_t(buf[off + 1])) << 8)
         | (uint32_t(uint8_t(buf[off + 2])) << 16)
         | (uint32_t(uint8_t(buf[off + 3])) << 24);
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

bool streamCopyRange(QFile &src, uint64_t srcOffset, uint64_t byteCount, agt::fs::AtomicTempFile &dst)
{
    if (byteCount == 0) return true;
    if (!src.seek(qint64(srcOffset))) return false;
    QByteArray buf;
    buf.resize(int(std::min<uint64_t>(byteCount, uint64_t(kStreamChunkBytes))));
    uint64_t rem = byteCount;
    while (rem > 0) {
        const qint64 toRead = qint64(std::min<uint64_t>(rem, uint64_t(buf.size())));
        if (src.read(buf.data(), toRead) != toRead) return false;
        if (!writeAll(dst, buf.constData(), toRead)) return false;
        rem -= uint64_t(toRead);
    }
    return true;
}

DataWinStatus parseChunks(QFile &f, uint32_t &outFormSize, QVector<ChunkInfo> &outChunks, QString *errorOut)
{
    outChunks.clear();
    const uint64_t fileSize = uint64_t(f.size());
    if (fileSize < 16ULL || fileSize > uint64_t(std::numeric_limits<uint32_t>::max())) {
        if (errorOut) *errorOut = QStringLiteral("Invalid GameMaker data.win file size");
        return DataWinStatus::InvalidMagic;
    }
    if (!f.seek(0)) return DataWinStatus::IoError;
    char magic[4] = {};
    if (!readExact(f, magic, 4) || std::memcmp(magic, "FORM", 4) != 0) {
        if (errorOut) *errorOut = QStringLiteral("Missing FORM magic in data.win");
        return DataWinStatus::InvalidMagic;
    }
    if (!readU32LE(f, outFormSize)) {
        if (errorOut) *errorOut = QStringLiteral("Truncated FORM header");
        return DataWinStatus::CorruptArchive;
    }
    if (uint64_t(outFormSize) > fileSize - 8ULL) {
        if (errorOut) *errorOut = QStringLiteral("FORM size exceeds file size");
        return DataWinStatus::CorruptArchive;
    }

    const uint64_t formEnd = 8ULL + uint64_t(outFormSize);
    uint64_t pos = 8ULL;
    while (pos < formEnd) {
        if (outChunks.size() >= int(kMaxChunkCount)) {
            if (errorOut) *errorOut = QStringLiteral("Too many IFF chunks in data.win");
            return DataWinStatus::CorruptArchive;
        }
        if (pos + 8ULL > formEnd || !f.seek(qint64(pos))) {
            if (errorOut) *errorOut = QStringLiteral("Truncated IFF chunk header in data.win");
            return DataWinStatus::CorruptArchive;
        }
        ChunkInfo ci;
        if (!readExact(f, ci.id, 4) || !readU32LE(f, ci.size)) {
            if (errorOut) *errorOut = QStringLiteral("Short read of IFF chunk header");
            return DataWinStatus::CorruptArchive;
        }
        ci.id[4] = '\0';
        ci.headerOffset = uint32_t(pos);
        ci.dataOffset = uint32_t(pos + 8ULL);
        if (uint64_t(ci.size) > formEnd - (pos + 8ULL)) {
            if (errorOut) *errorOut = QStringLiteral("IFF chunk %1 exceeds FORM size").arg(QLatin1String(ci.id));
            return DataWinStatus::CorruptArchive;
        }
        outChunks.push_back(ci);
        pos += 8ULL + uint64_t(ci.size);
    }
    return DataWinStatus::Ok;
}

bool hasKnownTextureMagic(const QByteArray &probe)
{
    if (probe.size() < 4) return false;
    return probe.startsWith("\x89PNG")
        || probe.startsWith("2zoq")
        || probe.startsWith("2ozb")
        || probe.startsWith("bzo2")
        || probe.startsWith("qoif")
        || probe.startsWith("DDS ");
}

} // namespace

bool isTranslatableString(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return false;

    bool hasLetter = false;
    bool hasNonAscii = false;
    bool hasSpace = false;
    for (const QChar c : trimmed) {
        if (c.isLetter()) hasLetter = true;
        if (c.unicode() >= 0x80u) hasNonAscii = true;
        if (c.isSpace()) hasSpace = true;
    }
    if (!hasLetter) return false;

    // Exclude internal GameMaker symbol/asset prefixes
    static constexpr const char *kInternalPrefixes[] = {
        "gml_", "scr_", "obj_", "spr_", "rm_", "snd_", "bg_", "fnt_",
        "shd_", "path_", "tl_", "room_", "script_", "object_", "sprite_",
        "@@", "__", "http://", "https://"
    };
    for (const char *pfx : kInternalPrefixes) {
        if (trimmed.startsWith(QLatin1String(pfx), Qt::CaseInsensitive)) return false;
    }

    // Exclude GLSL / HLSL shader code
    if (trimmed.contains(QStringLiteral("gl_Position"))
        || trimmed.contains(QStringLiteral("gl_FragColor"))
        || trimmed.contains(QStringLiteral("gm_BaseTexture"))
        || trimmed.contains(QStringLiteral("in_Position"))
        || trimmed.contains(QStringLiteral("sampler2D"))
        || trimmed.contains(QStringLiteral("void main("))
        || trimmed.contains(QStringLiteral("void main ("))
        || trimmed.contains(QStringLiteral("#define "))) {
        return false;
    }

    // Exclude common file paths / extensions
    static constexpr const char *kAssetExts[] = {
        ".png", ".jpg", ".jpeg", ".bmp", ".gif", ".webp", ".ogg", ".wav", ".mp3",
        ".ttf", ".otf", ".json", ".xml", ".ini", ".cfg", ".dat", ".txt", ".csv",
        ".dll", ".exe", ".win", ".yy", ".gml", ".shader", ".vsh", ".fsh"
    };
    const QString lower = trimmed.toLower();
    for (const char *ext : kAssetExts) {
        if (lower.endsWith(QLatin1String(ext)) && !hasSpace) return false;
    }

    // Non-ASCII text (CJK / Kana / Hangul / Cyrillic / accented): translatable unless clearly a file path
    if (hasNonAscii) {
        if (!hasSpace && (trimmed.contains(QLatin1Char('/')) || trimmed.contains(QLatin1Char('\\')))) {
            for (const char *ext : kAssetExts) {
                if (lower.endsWith(QLatin1String(ext))) return false;
            }
        }
        return true;
    }

    // Pure ASCII: reject file paths, identifiers with underscores/colons/slashes, camelCase/lowercase tokens
    if (!hasSpace) {
        if (trimmed.contains(QLatin1Char('/')) || trimmed.contains(QLatin1Char('\\'))
            || trimmed.contains(QLatin1Char('_')) || trimmed.contains(QLatin1Char(':'))
            || trimmed.contains(QLatin1Char('@')) || trimmed.contains(QLatin1Char('$'))) {
            return false;
        }
        // Reject pure lowercase / camelCase / ALL_CAPS code identifiers (e.g. prototype, arguments, gameSpeed)
        if (!trimmed[0].isUpper()) return false;
        bool hasLower = false;
        bool hasInnerUpper = false;
        for (int i = 1; i < trimmed.size(); ++i) {
            if (trimmed[i].isLower()) hasLower = true;
            else if (trimmed[i].isUpper()) hasInnerUpper = true;
            else if (trimmed[i].isDigit()) return false;
        }
        if (!hasLower || hasInnerUpper) return false;
        return trimmed.size() >= 3;
    }

    // Multi-word ASCII text (e.g. "Welcome to the tavern!", "Start New Journey")
    return true;
}

bool extractStrgEntries(const QString &dataWinPath,
                        QVector<StrgEntry> &outEntries,
                        DataWinStatus *statusOut,
                        QString *errorOut)
{
    outEntries.clear();
    auto finish = [&](DataWinStatus st) -> bool {
        if (statusOut) *statusOut = st;
        return st == DataWinStatus::Ok;
    };

    QFile f(dataWinPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open data.win: %1").arg(f.errorString());
        return finish(DataWinStatus::IoError);
    }

    uint32_t formSize = 0;
    QVector<ChunkInfo> chunks;
    const DataWinStatus cst = parseChunks(f, formSize, chunks, errorOut);
    if (cst != DataWinStatus::Ok) return finish(cst);

    const ChunkInfo *strg = nullptr;
    for (const auto &c : chunks) {
        if (std::memcmp(c.id, "STRG", 4) == 0) {
            strg = &c;
            break;
        }
    }
    if (!strg) {
        if (errorOut) *errorOut = QStringLiteral("Missing STRG chunk in data.win");
        return finish(DataWinStatus::MissingStrg);
    }

    const uint64_t strgStart = strg->dataOffset;
    const uint64_t strgEnd = uint64_t(strg->dataOffset) + uint64_t(strg->size);
    if (strg->size < 4u || !f.seek(qint64(strgStart))) {
        if (errorOut) *errorOut = QStringLiteral("Truncated STRG chunk");
        return finish(DataWinStatus::CorruptArchive);
    }

    uint32_t count = 0;
    if (!readU32LE(f, count)) {
        if (errorOut) *errorOut = QStringLiteral("Failed reading STRG count");
        return finish(DataWinStatus::CorruptArchive);
    }
    if (count > kMaxStrgCount || uint64_t(count) * 4ULL > uint64_t(strg->size) - 4ULL) {
        if (errorOut) *errorOut = QStringLiteral("Invalid STRG entry count: %1").arg(count);
        return finish(DataWinStatus::CorruptArchive);
    }

    QVector<uint32_t> offsets;
    offsets.resize(int(count));
    if (count > 0) {
        QByteArray tbl(int(count * 4u), '\0');
        if (!readExact(f, tbl.data(), tbl.size())) {
            if (errorOut) *errorOut = QStringLiteral("Truncated STRG offset table");
            return finish(DataWinStatus::CorruptArchive);
        }
        for (uint32_t i = 0; i < count; ++i) {
            offsets[int(i)] = peekU32LE(tbl, int(i * 4u));
        }
    }

    outEntries.reserve(int(count));
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t off = offsets[int(i)];
        if (uint64_t(off) < strgStart || uint64_t(off) + 4ULL > strgEnd) {
            if (errorOut) *errorOut = QStringLiteral("STRG entry %1 offset out of bounds").arg(i);
            return finish(DataWinStatus::CorruptArchive);
        }
        if (!f.seek(qint64(off))) return finish(DataWinStatus::IoError);
        uint32_t slen = 0;
        if (!readU32LE(f, slen) || slen > kMaxSingleStringBytes || uint64_t(off) + 4ULL + uint64_t(slen) > strgEnd) {
            if (errorOut) *errorOut = QStringLiteral("STRG entry %1 string length out of bounds").arg(i);
            return finish(DataWinStatus::CorruptArchive);
        }
        QByteArray raw(int(slen), '\0');
        if (slen > 0 && !readExact(f, raw.data(), qint64(slen))) {
            if (errorOut) *errorOut = QStringLiteral("Short read of STRG entry %1").arg(i);
            return finish(DataWinStatus::IoError);
        }

        StrgEntry e;
        e.index = i;
        e.tableFileOffset = strg->dataOffset + 4u + i * 4u;
        e.payloadOffset = off;
        e.text = QString::fromUtf8(raw);
        e.translatable = isTranslatableString(e.text);
        outEntries.push_back(std::move(e));
    }

    return finish(DataWinStatus::Ok);
}

bool rewriteDataWinAppendTail(const QString &srcPath,
                              const QString &destPath,
                              const QHash<uint32_t, QString> &indexTranslations,
                              int *replacedCountOut,
                              DataWinStatus *statusOut,
                              QString *errorOut)
{
    if (replacedCountOut) *replacedCountOut = 0;
    auto finish = [&](DataWinStatus st) -> bool {
        if (statusOut) *statusOut = st;
        return st == DataWinStatus::Ok;
    };

    QFile f(srcPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open source data.win: %1").arg(f.errorString());
        return finish(DataWinStatus::IoError);
    }

    uint32_t formSize = 0;
    QVector<ChunkInfo> chunks;
    const DataWinStatus cst = parseChunks(f, formSize, chunks, errorOut);
    if (cst != DataWinStatus::Ok) return finish(cst);

    int strgIdx = -1;
    for (int i = 0; i < chunks.size(); ++i) {
        if (std::memcmp(chunks[i].id, "STRG", 4) == 0) {
            strgIdx = i;
            break;
        }
    }
    if (strgIdx < 0) {
        if (errorOut) *errorOut = QStringLiteral("Missing STRG chunk in data.win");
        return finish(DataWinStatus::MissingStrg);
    }

    // Refuse silently corrupting unknown chunks located after STRG
    for (int i = strgIdx + 1; i < chunks.size(); ++i) {
        if (std::memcmp(chunks[i].id, "TXTR", 4) != 0 && std::memcmp(chunks[i].id, "AUDO", 4) != 0) {
            if (errorOut) {
                *errorOut = QStringLiteral("Unsupported chunk '%1' after STRG; refusing unsafe rewrite")
                    .arg(QLatin1String(chunks[i].id));
            }
            return finish(DataWinStatus::UnsupportedChunkAfterStrg);
        }
    }

    const ChunkInfo &strg = chunks[strgIdx];
    const uint64_t strgEnd = uint64_t(strg.dataOffset) + uint64_t(strg.size);
    if (strg.size < 4u || !f.seek(qint64(strg.dataOffset))) {
        if (errorOut) *errorOut = QStringLiteral("Truncated STRG chunk");
        return finish(DataWinStatus::CorruptArchive);
    }
    uint32_t strgCount = 0;
    if (!readU32LE(f, strgCount) || strgCount > kMaxStrgCount || uint64_t(strgCount) * 4ULL > uint64_t(strg.size) - 4ULL) {
        if (errorOut) *errorOut = QStringLiteral("Invalid STRG count");
        return finish(DataWinStatus::CorruptArchive);
    }

    QByteArray strgTableBytes(int(strgCount * 4u), '\0');
    if (strgCount > 0 && !readExact(f, strgTableBytes.data(), strgTableBytes.size())) {
        if (errorOut) *errorOut = QStringLiteral("Truncated STRG pointer table");
        return finish(DataWinStatus::CorruptArchive);
    }

    // Sort candidate indices for deterministic output and filter out no-op translations
    QVector<uint32_t> sortedIndices;
    sortedIndices.reserve(indexTranslations.size());
    for (auto it = indexTranslations.cbegin(); it != indexTranslations.cend(); ++it) {
        if (it.key() < strgCount) sortedIndices.push_back(it.key());
    }
    std::sort(sortedIndices.begin(), sortedIndices.end());

    QByteArray appendBuf;
    int replacedCount = 0;
    for (uint32_t idx : sortedIndices) {
        const uint32_t oldOff = peekU32LE(strgTableBytes, int(idx * 4u));
        if (uint64_t(oldOff) < strg.dataOffset || uint64_t(oldOff) + 4ULL > strgEnd) continue;
        if (!f.seek(qint64(oldOff))) return finish(DataWinStatus::IoError);
        uint32_t oldLen = 0;
        if (!readU32LE(f, oldLen) || oldLen > kMaxSingleStringBytes || uint64_t(oldOff) + 4ULL + uint64_t(oldLen) > strgEnd) {
            continue;
        }
        QByteArray oldRaw(int(oldLen), '\0');
        if (oldLen > 0 && !readExact(f, oldRaw.data(), qint64(oldLen))) return finish(DataWinStatus::IoError);

        const QByteArray newUtf8 = indexTranslations.value(idx).toUtf8();
        if (newUtf8 == oldRaw) continue;

        // 4-byte align each appended string record
        while (((strgEnd + uint64_t(appendBuf.size())) & 3ULL) != 0ULL) {
            appendBuf.append('\0');
        }
        const uint64_t newRecOff = strgEnd + uint64_t(appendBuf.size());
        if (newRecOff + 4ULL + uint64_t(newUtf8.size()) + 1ULL > uint64_t(std::numeric_limits<uint32_t>::max())) {
            if (errorOut) *errorOut = QStringLiteral("Appended STRG exceeds 32-bit IFF offset limit");
            return finish(DataWinStatus::CorruptArchive);
        }
        writeU32LEAt(strgTableBytes, int(idx * 4u), uint32_t(newRecOff));
        putU32LE(appendBuf, uint32_t(newUtf8.size()));
        appendBuf.append(newUtf8);
        appendBuf.append('\0');
        ++replacedCount;
    }

    const QFileInfo dstInfo(destPath);
    if (!QDir().mkpath(dstInfo.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Failed creating directory: %1").arg(dstInfo.absolutePath());
        return finish(DataWinStatus::IoError);
    }

    // 0 changes -> byte-exact atomic stream copy
    if (replacedCount == 0) {
        agt::fs::AtomicTempFile out(destPath);
        if (!out.open()) {
            if (errorOut) *errorOut = QStringLiteral("Failed opening %1: %2").arg(destPath, out.errorString());
            return finish(DataWinStatus::IoError);
        }
        if (!streamCopyRange(f, 0, uint64_t(f.size()), out)) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed copying unchanged data.win");
            return finish(DataWinStatus::IoError);
        }
        f.close();
        if (!out.commit()) {
            out.cancelWriting();
            if (errorOut) *errorOut = QStringLiteral("Failed committing unchanged data.win: %1").arg(out.errorString());
            return finish(DataWinStatus::IoError);
        }
        if (replacedCountOut) *replacedCountOut = 0;
        return finish(DataWinStatus::Ok);
    }

    // Pad appended tail to a multiple of 128 bytes so all TXTR blobs retain exact 128-byte alignment!
    const uint64_t rem128 = uint64_t(appendBuf.size()) % 128ULL;
    if (rem128 != 0ULL) {
        appendBuf.append(QByteArray(int(128ULL - rem128), '\0'));
    }
    const uint64_t delta64 = uint64_t(appendBuf.size());
    if (uint64_t(formSize) + delta64 > uint64_t(std::numeric_limits<uint32_t>::max())
        || uint64_t(strg.size) + delta64 > uint64_t(std::numeric_limits<uint32_t>::max())
        || uint64_t(f.size()) + delta64 > uint64_t(std::numeric_limits<uint32_t>::max())) {
        if (errorOut) *errorOut = QStringLiteral("Rewritten data.win exceeds 4GB IFF limit");
        return finish(DataWinStatus::CorruptArchive);
    }
    const uint32_t delta = uint32_t(delta64);
    const uint32_t newFormSize = formSize + delta;
    const uint32_t newStrgSize = strg.size + delta;

    // Pre-validate & build patched headers for all post-STRG chunks (TXTR / AUDO) before touching output
    struct PatchedPostChunk {
        ChunkInfo info;
        QByteArray headerPatch;     // Patched bytes from info.dataOffset up to tailStartOffset
        uint64_t tailStartOffset = 0;
        uint64_t tailByteCount = 0;
    };
    QVector<PatchedPostChunk> postChunks;
    postChunks.reserve(chunks.size() - strgIdx - 1);

    for (int ci = strgIdx + 1; ci < chunks.size(); ++ci) {
        const ChunkInfo &c = chunks[ci];
        PatchedPostChunk pc;
        pc.info = c;
        const uint64_t chunkEnd = uint64_t(c.dataOffset) + uint64_t(c.size);

        if (c.size < 4u || !f.seek(qint64(c.dataOffset))) {
            if (errorOut) *errorOut = QStringLiteral("Truncated post-STRG chunk %1").arg(QLatin1String(c.id));
            return finish(DataWinStatus::CorruptArchive);
        }
        uint32_t cnt = 0;
        if (!readU32LE(f, cnt) || cnt > kMaxTxtrAudoCount || uint64_t(cnt) * 4ULL > uint64_t(c.size) - 4ULL) {
            if (errorOut) *errorOut = QStringLiteral("Invalid entry count in %1").arg(QLatin1String(c.id));
            return finish(DataWinStatus::CorruptArchive);
        }

        if (std::memcmp(c.id, "AUDO", 4) == 0) {
            // AUDO: only shift the cnt uint32 entry offsets; audio payloads stay untouched!
            QByteArray hdr(int(4u + cnt * 4u), '\0');
            writeU32LEAt(hdr, 0, cnt);
            if (cnt > 0 && !readExact(f, hdr.data() + 4, qint64(cnt * 4u))) {
                if (errorOut) *errorOut = QStringLiteral("Truncated AUDO offset table");
                return finish(DataWinStatus::CorruptArchive);
            }
            for (uint32_t k = 0; k < cnt; ++k) {
                const uint32_t oldOff = peekU32LE(hdr, int(4u + k * 4u));
                if (oldOff != 0u) {
                    if (uint64_t(oldOff) < c.dataOffset || uint64_t(oldOff) >= chunkEnd) {
                        if (errorOut) *errorOut = QStringLiteral("AUDO entry %1 offset out of bounds").arg(k);
                        return finish(DataWinStatus::CorruptArchive);
                    }
                    if (uint64_t(oldOff) + delta64 > uint64_t(std::numeric_limits<uint32_t>::max())) {
                        if (errorOut) *errorOut = QStringLiteral("AUDO offset overflow");
                        return finish(DataWinStatus::CorruptArchive);
                    }
                    writeU32LEAt(hdr, int(4u + k * 4u), oldOff + delta);
                }
            }
            pc.headerPatch = std::move(hdr);
            pc.tailStartOffset = uint64_t(c.dataOffset) + 4ULL + uint64_t(cnt) * 4ULL;
            pc.tailByteCount = chunkEnd - pc.tailStartOffset;
            postChunks.push_back(std::move(pc));
            continue;
        }

        // TXTR chunk
        if (cnt == 0u) {
            QByteArray hdr(4, '\0');
            writeU32LEAt(hdr, 0, 0u);
            pc.headerPatch = std::move(hdr);
            pc.tailStartOffset = uint64_t(c.dataOffset) + 4ULL;
            pc.tailByteCount = chunkEnd - pc.tailStartOffset;
            postChunks.push_back(std::move(pc));
            continue;
        }

        QVector<uint32_t> entryOffs;
        entryOffs.resize(int(cnt));
        {
            QByteArray tbl(int(cnt * 4u), '\0');
            if (!readExact(f, tbl.data(), tbl.size())) {
                if (errorOut) *errorOut = QStringLiteral("Truncated TXTR pointer table");
                return finish(DataWinStatus::CorruptArchive);
            }
            for (uint32_t k = 0; k < cnt; ++k) {
                entryOffs[int(k)] = peekU32LE(tbl, int(k * 4u));
                if (uint64_t(entryOffs[int(k)]) < c.dataOffset || uint64_t(entryOffs[int(k)]) >= chunkEnd) {
                    if (errorOut) *errorOut = QStringLiteral("TXTR entry %1 offset out of bounds").arg(k);
                    return finish(DataWinStatus::CorruptArchive);
                }
            }
        }

        // Determine TXTR entry header stride (supports 8, 12, 16, 28 bytes across GMS 1.4 .. 2022.5+)
        uint32_t stride = 0;
        if (cnt >= 2u) {
            if (entryOffs[1] <= entryOffs[0]) {
                if (errorOut) *errorOut = QStringLiteral("Non-monotonic TXTR entry offsets");
                return finish(DataWinStatus::CorruptArchive);
            }
            stride = entryOffs[1] - entryOffs[0];
            if (stride < 8u || stride > 64u || (stride % 4u) != 0u) {
                if (errorOut) *errorOut = QStringLiteral("Unsupported TXTR entry stride: %1").arg(stride);
                return finish(DataWinStatus::CorruptArchive);
            }
        } else {
            // Single TXTR entry: probe standard strides (28, 16, 12, 8) by verifying blob magic first,
            // also allowing external GMS 2022.5+ textures with blobOff == 0!
            uint32_t fallbackStride = 0;
            uint32_t zeroBlobStride = 0;
            for (uint32_t cand : {28u, 16u, 12u, 8u}) {
                const uint64_t fieldPos = uint64_t(entryOffs[0]) + uint64_t(cand) - 4ULL;
                if (fieldPos + 4ULL > chunkEnd) continue;
                if (!f.seek(qint64(fieldPos))) return finish(DataWinStatus::IoError);
                uint32_t blobOff = 0;
                if (!readU32LE(f, blobOff)) return finish(DataWinStatus::IoError);
                if (blobOff == 0u) {
                    if (zeroBlobStride == 0u) zeroBlobStride = cand;
                    continue;
                }
                if (uint64_t(blobOff) > fieldPos + 4ULL && uint64_t(blobOff) + 4ULL <= chunkEnd) {
                    if (fallbackStride == 0u) fallbackStride = cand;
                    if (!f.seek(qint64(blobOff))) continue;
                    QByteArray probe(4, '\0');
                    if (readExact(f, probe.data(), 4) && hasKnownTextureMagic(probe)) {
                        stride = cand;
                        break;
                    }
                }
            }
            if (stride == 0u) stride = fallbackStride ? fallbackStride : zeroBlobStride;
            if (stride == 0u) {
                if (errorOut) *errorOut = QStringLiteral("Unable to determine TXTR single-entry header stride");
                return finish(DataWinStatus::CorruptArchive);
            }
        }

        // Compute end of TXTR header table + all entry headers
        uint64_t headerRegionEnd = uint64_t(c.dataOffset) + 4ULL + uint64_t(cnt) * 4ULL;
        for (uint32_t k = 0; k < cnt; ++k) {
            const uint64_t entryEnd = uint64_t(entryOffs[int(k)]) + uint64_t(stride);
            if (entryEnd > chunkEnd) {
                if (errorOut) *errorOut = QStringLiteral("TXTR entry %1 header exceeds chunk").arg(k);
                return finish(DataWinStatus::CorruptArchive);
            }
            headerRegionEnd = std::max(headerRegionEnd, entryEnd);
        }
        const uint64_t headerRegionSize = headerRegionEnd - uint64_t(c.dataOffset);
        if (headerRegionSize > 64ULL * 1024ULL * 1024ULL) {
            if (errorOut) *errorOut = QStringLiteral("TXTR header region unexpectedly large");
            return finish(DataWinStatus::CorruptArchive);
        }

        QByteArray hdrPatch(int(headerRegionSize), '\0');
        if (!f.seek(qint64(c.dataOffset)) || !readExact(f, hdrPatch.data(), hdrPatch.size())) {
            if (errorOut) *errorOut = QStringLiteral("Failed reading TXTR headers");
            return finish(DataWinStatus::IoError);
        }

        // Shift TXTR entry pointer table & each entry's blobOffset (last uint32 of the entry header)
        for (uint32_t k = 0; k < cnt; ++k) {
            const uint32_t origEntryOff = entryOffs[int(k)];
            if (uint64_t(origEntryOff) + delta64 > uint64_t(std::numeric_limits<uint32_t>::max())) {
                if (errorOut) *errorOut = QStringLiteral("TXTR entry offset overflow");
                return finish(DataWinStatus::CorruptArchive);
            }
            writeU32LEAt(hdrPatch, int(4u + k * 4u), origEntryOff + delta);

            const int blobFieldRel = int((uint64_t(origEntryOff) - uint64_t(c.dataOffset)) + uint64_t(stride) - 4ULL);
            const uint32_t oldBlobOff = peekU32LE(hdrPatch, blobFieldRel);
            if (oldBlobOff != 0u) {
                if (uint64_t(oldBlobOff) < c.dataOffset || uint64_t(oldBlobOff) >= chunkEnd) {
                    if (errorOut) *errorOut = QStringLiteral("TXTR entry %1 blob offset out of bounds").arg(k);
                    return finish(DataWinStatus::CorruptArchive);
                }
                if (uint64_t(oldBlobOff) + delta64 > uint64_t(std::numeric_limits<uint32_t>::max())) {
                    if (errorOut) *errorOut = QStringLiteral("TXTR blob offset overflow");
                    return finish(DataWinStatus::CorruptArchive);
                }
                writeU32LEAt(hdrPatch, blobFieldRel, oldBlobOff + delta);
            }
        }

        pc.headerPatch = std::move(hdrPatch);
        pc.tailStartOffset = headerRegionEnd;
        pc.tailByteCount = chunkEnd - headerRegionEnd;
        postChunks.push_back(std::move(pc));
    }

    // Write atomically via agt::fs::AtomicTempFile
    agt::fs::AtomicTempFile out(destPath);
    if (!out.open()) {
        if (errorOut) *errorOut = QStringLiteral("Failed opening %1: %2").arg(destPath, out.errorString());
        return finish(DataWinStatus::IoError);
    }

    // 1. FORM header (with updated total size)
    QByteArray formHdr;
    formHdr.append("FORM", 4);
    putU32LE(formHdr, newFormSize);
    if (!writeAll(out, formHdr.constData(), formHdr.size())) {
        out.cancelWriting();
        return finish(DataWinStatus::IoError);
    }

    // 2. All pre-STRG chunks byte-for-byte untouched!
    if (strg.headerOffset > 8u) {
        if (!streamCopyRange(f, 8ULL, uint64_t(strg.headerOffset) - 8ULL, out)) {
            out.cancelWriting();
            return finish(DataWinStatus::IoError);
        }
    }

    // 3. STRG header (updated size) + count + updated pointer table + untouched original string payloads + 128B-aligned appendBuf
    QByteArray strgHdr;
    strgHdr.append("STRG", 4);
    putU32LE(strgHdr, newStrgSize);
    putU32LE(strgHdr, strgCount);
    if (!writeAll(out, strgHdr.constData(), strgHdr.size())
        || !writeAll(out, strgTableBytes.constData(), strgTableBytes.size())) {
        out.cancelWriting();
        return finish(DataWinStatus::IoError);
    }
    const uint64_t origStrgPayloadStart = uint64_t(strg.dataOffset) + 4ULL + uint64_t(strgCount) * 4ULL;
    const uint64_t origStrgPayloadSize = strgEnd - origStrgPayloadStart;
    if (!streamCopyRange(f, origStrgPayloadStart, origStrgPayloadSize, out)
        || !writeAll(out, appendBuf.constData(), appendBuf.size())) {
        out.cancelWriting();
        return finish(DataWinStatus::IoError);
    }

    // 4. Shifted post-STRG chunks (TXTR / AUDO)
    for (const auto &pc : postChunks) {
        QByteArray chHdr;
        chHdr.append(pc.info.id, 4);
        putU32LE(chHdr, pc.info.size);
        if (!writeAll(out, chHdr.constData(), chHdr.size())
            || !writeAll(out, pc.headerPatch.constData(), pc.headerPatch.size())
            || !streamCopyRange(f, pc.tailStartOffset, pc.tailByteCount, out)) {
            out.cancelWriting();
            return finish(DataWinStatus::IoError);
        }
    }

    // 5. Any trailing bytes after FORM (if any existed)
    const uint64_t origFormEnd = 8ULL + uint64_t(formSize);
    if (uint64_t(f.size()) > origFormEnd) {
        if (!streamCopyRange(f, origFormEnd, uint64_t(f.size()) - origFormEnd, out)) {
            out.cancelWriting();
            return finish(DataWinStatus::IoError);
        }
    }

    // Close source file BEFORE AtomicTempFile::commit() so in-place rename succeeds on Windows!
    f.close();

    if (!out.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Failed committing rewritten data.win: %1").arg(out.errorString());
        return finish(DataWinStatus::IoError);
    }

    if (replacedCountOut) *replacedCountOut = replacedCount;
    return finish(DataWinStatus::Ok);
}

} // namespace parsers::gamemaker
