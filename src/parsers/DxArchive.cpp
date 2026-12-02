// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "DxArchiveInternal.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace parsers::dxarchive {
using namespace detail;

namespace {

enum class CipherKind : uint8_t {
    None = 0,
    Legacy12,
    V8PerFile,
    WolfTable
};

struct InternalEntry {
    DxEntryInfo info;
    uint64_t dataOffset = 0;
    uint64_t pressSize = kNone64;
    uint64_t huffSize = kNone64;
    std::array<uint8_t, 7> perFileKey{};
    bool hasPerFileKey = false;
};

struct ArchiveData {
    QString archivePath;
    uint64_t fileSize = 0;
    CipherKind cipherKind = CipherKind::None;
    std::array<uint8_t, 12> legacyKey{};
    std::array<uint8_t, 7> v8ArchiveKey{};
    WolfXorTable wolfReadKey;
    WolfFileLayers layers;
    uint8_t huffmanKb = 0xFFu;
    bool absolutePositions = false;
    QVector<DxEntryInfo> publicEntries;
    std::vector<InternalEntry> internalEntries;

    bool readSlice(QFile &f, uint64_t offset, uint64_t len, std::vector<uint8_t> &out) const
    {
        out.clear();
        if (len == 0) return true;
        if (offset > fileSize || len > fileSize - offset) return false;
        if (!f.seek(static_cast<qint64>(offset))) return false;
        out.resize(static_cast<size_t>(len));
        const qint64 got = f.read(reinterpret_cast<char *>(out.data()), static_cast<qint64>(len));
        if (got != static_cast<qint64>(len)) return false;
        layers.apply(offset, out.data(), out.size());
        return true;
    }

    void applyCipher(const InternalEntry *entry, uint64_t logicalPos, uint64_t absolutePos, uint8_t *buf, size_t len) const
    {
        const uint64_t pos = absolutePositions ? absolutePos : logicalPos;
        switch (cipherKind) {
        case CipherKind::None:
            break;
        case CipherKind::Legacy12:
            xorCycle(buf, len, legacyKey.data(), legacyKey.size(), pos);
            break;
        case CipherKind::V8PerFile:
            if (entry && entry->hasPerFileKey) {
                xorCycle(buf, len, entry->perFileKey.data(), entry->perFileKey.size(), pos);
            } else {
                xorCycle(buf, len, v8ArchiveKey.data(), v8ArchiveKey.size(), pos);
            }
            break;
        case CipherKind::WolfTable:
            wolfReadKey.xorAt(pos, buf, len);
            break;
        }
    }

    bool extractEntryBytes(QFile &f, const InternalEntry &e, QByteArray &out) const
    {
        out.clear();
        if (e.info.isDirectory || e.info.originalSize == 0) return true;
        if (e.info.originalSize > kMaxFileOutputBytes) return false;

        auto readDecrypted = [&](uint64_t off, uint64_t len, uint64_t logicalPos, std::vector<uint8_t> &dst) -> bool {
            if (!readSlice(f, off, len, dst)) return false;
            applyCipher(&e, logicalPos, off, dst.data(), dst.size());
            return true;
        };

        const uint64_t kb = uint64_t(huffmanKb) * 1024ULL;
        auto huffStage = [&](uint64_t targetSize, std::vector<uint8_t> &dst) -> bool {
            if (targetSize > kMaxFileOutputBytes) return false;
            if (e.huffSize != kNone64 && e.huffSize > kMaxFileOutputBytes) return false;
            if (e.huffSize == kNone64) {
                return readDecrypted(e.dataOffset, targetSize, e.info.originalSize, dst);
            }
            std::vector<uint8_t> huffBlob;
            if (!readDecrypted(e.dataOffset, e.huffSize, e.info.originalSize, huffBlob)) return false;
            if (huffmanKb != 0xFFu && targetSize > kb * 2ULL) {
                std::vector<uint8_t> ends;
                if (!decodeHuffman(huffBlob.data(), huffBlob.size(), kb * 2ULL, kMaxFileOutputBytes, ends)) {
                    return false;
                }
                const uint64_t midLen = targetSize - kb * 2ULL;
                std::vector<uint8_t> middle;
                if (!readDecrypted(e.dataOffset + e.huffSize, midLen, e.info.originalSize + e.huffSize, middle)) {
                    return false;
                }
                dst.clear();
                dst.reserve(static_cast<size_t>(targetSize));
                dst.insert(dst.end(), ends.begin(), ends.begin() + static_cast<ptrdiff_t>(kb));
                dst.insert(dst.end(), middle.begin(), middle.end());
                dst.insert(dst.end(), ends.begin() + static_cast<ptrdiff_t>(kb), ends.end());
                return true;
            }
            return decodeHuffman(huffBlob.data(), huffBlob.size(), targetSize, kMaxFileOutputBytes, dst);
        };

        std::vector<uint8_t> decoded;
        if (e.pressSize != kNone64) {
            std::vector<uint8_t> packed;
            if (!huffStage(e.pressSize, packed)) return false;
            if (!decodeLzss(packed.data(), packed.size(), e.info.originalSize, kMaxFileOutputBytes, decoded)) {
                return false;
            }
        } else {
            if (!huffStage(e.info.originalSize, decoded)) return false;
        }
        out = QByteArray(reinterpret_cast<const char *>(decoded.data()), static_cast<int>(decoded.size()));
        return true;
    }
};

struct WalkLayout {
    uint64_t word = 8;
    bool hasPress = true;
    bool hasHuff = true;
    uint64_t dataStart = 0;
    uint64_t namesStart = 0;
    uint64_t filesOff = 0;
    uint64_t dirsOff = 0;
    uint32_t codePage = 932;
    uint8_t huffmanKb = 0xFFu;
    bool usesPerFileKeys = false;
    std::vector<uint8_t> keyString;

    uint64_t noneSentinel() const { return (word == 4) ? uint64_t(0xFFFFFFFFu) : kNone64; }
    uint64_t fileEntryLen() const { return word * (4ULL + (hasPress ? 1ULL : 0ULL) + (hasHuff ? 1ULL : 0ULL)) + 24ULL; }
};

bool walkTables(const std::vector<uint8_t> &buf,
                const WalkLayout &layout,
                uint64_t archiveSize,
                std::vector<InternalEntry> &outEntries)
{
    outEntries.clear();
    const uint64_t bufLen = buf.size();
    auto readWord = [&](uint64_t off, uint64_t &val) -> bool {
        if (off > bufLen || layout.word > bufLen - off) return false;
        val = (layout.word == 4) ? uint64_t(readU32LE(buf.data() + off)) : readU64LE(buf.data() + off);
        return true;
    };
    auto readName = [&](uint64_t off, std::string &upperOut, std::string &origOut) -> bool {
        if (off > bufLen || 4 > bufLen - off) return false;
        const uint64_t packs = readU16LE(buf.data() + off);
        const uint64_t segLen = packs * 4ULL;
        if (segLen == 0 || segLen > 4096ULL) return false;
        if (off + 4ULL > bufLen || segLen * 2ULL > bufLen - (off + 4ULL)) return false;
        const char *uPtr = reinterpret_cast<const char *>(buf.data() + off + 4ULL);
        const char *oPtr = reinterpret_cast<const char *>(buf.data() + off + 4ULL + segLen);
        size_t uLen = 0;
        while (uLen < segLen && uPtr[uLen] != '\0') ++uLen;
        size_t oLen = 0;
        while (oLen < segLen && oPtr[oLen] != '\0') ++oLen;
        upperOut.assign(uPtr, uLen);
        origOut.assign(oPtr, oLen);
        return true;
    };

    // Root directory parent must be sentinel
    uint64_t rootParent = 0;
    if (!readWord(layout.dirsOff + layout.word, rootParent) || rootParent != layout.noneSentinel()) {
        return false;
    }

    std::unordered_set<uint64_t> visitedDirs;
    std::vector<std::string> dirUpperChain;

    std::function<bool(uint64_t, const QString &, int)> walkDir =
        [&](uint64_t dirOff, const QString &prefix, int depth) -> bool {
        if (depth > kMaxDirDepth) return false;
        if (!visitedDirs.insert(dirOff).second) return false;
        if (dirOff > bufLen || layout.dirsOff > bufLen - dirOff) return false;
        const uint64_t base = layout.dirsOff + dirOff;
        uint64_t count = 0, first = 0;
        if (!readWord(base + 2ULL * layout.word, count)) return false;
        if (!readWord(base + 3ULL * layout.word, first)) return false;
        const uint64_t entryLen = layout.fileEntryLen();
        if (count > kMaxEntries || outEntries.size() + count > kMaxEntries) return false;
        const uint64_t fileTableBytes = layout.dirsOff - layout.filesOff;
        if (count > 0 && (first > fileTableBytes || count > (fileTableBytes - first) / entryLen)) return false;

        for (uint64_t i = 0; i < count; ++i) {
            const uint64_t fe = layout.filesOff + first + i * entryLen;
            uint64_t nameAddr = 0, attrs = 0, dataAddr = 0, origSize = 0;
            if (!readWord(fe, nameAddr) || nameAddr >= layout.filesOff) return false;
            if (!readWord(fe + layout.word, attrs)) return false;
            const uint64_t afterTimes = fe + 2ULL * layout.word + 24ULL;
            if (!readWord(afterTimes, dataAddr)) return false;
            if (!readWord(afterTimes + layout.word, origSize)) return false;
            uint64_t cursor = afterTimes + 2ULL * layout.word;
            uint64_t pressSize = kNone64;
            uint64_t huffSize = kNone64;
            if (layout.hasPress) {
                uint64_t v = 0;
                if (!readWord(cursor, v)) return false;
                if (v != layout.noneSentinel()) pressSize = v;
                cursor += layout.word;
            }
            if (layout.hasHuff) {
                uint64_t v = 0;
                if (!readWord(cursor, v)) return false;
                if (v != layout.noneSentinel()) huffSize = v;
            }

            std::string upperBytes, origBytes;
            if (!readName(nameAddr, upperBytes, origBytes)) return false;
            const QString comp = decodeEntryName(reinterpret_cast<const uint8_t *>(origBytes.data()),
                                                 origBytes.size(), layout.codePage);
            if (!isSafeComponent(comp)) return false;
            const QString relPath = prefix.isEmpty() ? comp : (prefix + QLatin1Char('/') + comp);

            if ((attrs & kAttrDirectory) != 0) {
                InternalEntry dirEnt;
                dirEnt.info.relPath = relPath;
                dirEnt.info.isDirectory = true;
                outEntries.push_back(std::move(dirEnt));

                dirUpperChain.insert(dirUpperChain.begin(), upperBytes);
                const bool ok = walkDir(dataAddr, relPath, depth + 1);
                dirUpperChain.erase(dirUpperChain.begin());
                if (!ok) return false;
                continue;
            }

            if (layout.dataStart > archiveSize || dataAddr > archiveSize - layout.dataStart) return false;
            const uint64_t absOffset = layout.dataStart + dataAddr;

            const uint64_t targetSize = (pressSize != kNone64) ? pressSize : origSize;
            uint64_t storedSize = targetSize;
            if (huffSize != kNone64) {
                const uint64_t kb = uint64_t(layout.huffmanKb) * 1024ULL;
                if (layout.huffmanKb != 0xFFu && targetSize > kb * 2ULL) {
                    const uint64_t extra = targetSize - kb * 2ULL;
                    if (huffSize > archiveSize || extra > archiveSize - huffSize) return false;
                    storedSize = huffSize + extra;
                } else {
                    storedSize = huffSize;
                }
            }
            if (origSize > 0 && (storedSize > archiveSize - absOffset || absOffset + storedSize > layout.namesStart)) {
                return false;
            }

            InternalEntry ent;
            ent.info.relPath = relPath;
            ent.info.originalSize = origSize;
            ent.info.packedSize = storedSize;
            ent.info.isDirectory = false;
            ent.dataOffset = absOffset;
            ent.pressSize = pressSize;
            ent.huffSize = huffSize;
            if (layout.usesPerFileKeys) {
                std::vector<std::string> parts;
                parts.reserve(1 + dirUpperChain.size());
                parts.push_back(upperBytes);
                for (const auto &d : dirUpperChain) parts.push_back(d);
                ent.perFileKey = deriveV8FileKey(layout.keyString, parts);
                ent.hasPerFileKey = true;
            }
            outEntries.push_back(std::move(ent));
        }
        return true;
    };

    return walkDir(0, QString(), 0);
}

// =========================================================================
// Public WOLF RPG 2.x / 3.x key tables
// =========================================================================

struct PublicKeyDef {
    uint16_t cryptVersion;
    const uint8_t *bytes;
    size_t len;
};

const uint8_t kKeyWolf201[12] = {0x0F,0x53,0xE1,0x3E,0x04,0x37,0x12,0x17,0x60,0x0F,0x53,0xE1};
const uint8_t kKeyWolf210[12] = {0x4C,0xD9,0x2A,0xB7,0x28,0x9B,0xAC,0x07,0x3E,0x77,0xEC,0x4C};
const uint8_t kKeyWolf220[12] = {0x38,0x50,0x40,0x28,0x72,0x4F,0x21,0x70,0x3B,0x73,0x35,0x38};

const uint8_t kKeyWolf2225[] = "WLFRPrO!p(;s5((8P@((UFWlu$#5(=";
const uint8_t kKeyWolf300[40] = {
    0x0F,0x53,0xE1,0x3E,0x8E,0xB5,0x41,0x91,0x52,0x16,0x55,0xAE,0x34,0xC9,0x8F,0x79,
    0x59,0x2F,0x59,0x6B,0x95,0x19,0x9B,0x1B,0x35,0x9A,0x2F,0xDE,0xC9,0x7C,0x12,0x96,
    0xC3,0x14,0xB5,0x0F,0x53,0xE1,0x3E,0x8E
};
const uint8_t kKeyWolf314[45] = {
    0x31,0xF9,0x01,0x36,0xA3,0xE3,0x8D,0x3C,0x7B,0xC3,0x7D,0x25,0xAD,0x63,0x28,0x19,
    0x1B,0xF7,0x8E,0x6C,0xC4,0xE5,0xE2,0x76,0x82,0xEA,0x4F,0xED,0x61,0xDA,0xE0,0x44,
    0x5B,0xB6,0x46,0x3B,0x06,0xD5,0xCE,0xB6,0x78,0x58,0xD0,0x7C,0x82
};
const uint8_t kKeyWolf331[52] = {
    0xCA,0x08,0x4C,0x5D,0x17,0x0D,0xDA,0xA1,0xD7,0x27,0xC8,0x41,0x54,0x38,0x82,0x32,
    0x54,0xB7,0xF9,0x46,0x8E,0x13,0x6B,0xCA,0xD0,0x5C,0x95,0x95,0xE2,0xDC,0x03,0x53,
    0x60,0x9B,0x4A,0x38,0x17,0xF3,0x69,0x59,0xA4,0xC7,0x9A,0x43,0x63,0xE6,0x54,0xAF,
    0xDB,0xBB,0x43,0x58
};
const uint8_t kKeyWolf350[52] = {
    0xD2,0x84,0xCE,0x28,0xCE,0x88,0x82,0xE4,0x2A,0x18,0x2E,0x4C,0x06,0xB4,0xEA,0x84,
    0x06,0xB8,0xC6,0x88,0x5A,0xA0,0x9E,0x7C,0x56,0x40,0xBA,0x34,0x52,0xCC,0xC6,0x7C,
    0x2E,0x14,0x12,0x68,0xFE,0x5C,0x76,0x94,0x86,0x78,0x8E,0x4C,0xBE,0x88,0x66,0x9C,
    0x1E,0xE0,0x8E,0x6C
};
const uint8_t kKeyOwh[] = "nGui9('&1=@3#a";
const uint8_t kKeyOwhPlus[] = "Ph=X3^]o2A(,1=@3#a";

const PublicKeyDef kClassicV8Keys[] = {
    {0, kKeyWolf2225, sizeof(kKeyWolf2225) - 1},
    {0x12Cu, kKeyWolf300, sizeof(kKeyWolf300)},
    {0x13Au, kKeyWolf314, sizeof(kKeyWolf314)},
    {0, kKeyOwh, sizeof(kKeyOwh) - 1},
    {0, kKeyOwhPlus, sizeof(kKeyOwhPlus) - 1},
    {0, nullptr, 0}, // default DXBDXARC
};

QString customKeyBilingualMessage()
{
    return QStringLiteral(
        "检测到 Wolf Pro 或自定义密钥加密归档，当前仅支持公开标准 WOLF 2.x/3.x 归档（请先使用外部工具解包或改用其他模式） / "
        "Unsupported Wolf Pro or custom-key encrypted DXArchive (only standard public WOLF 2.x/3.x keys are supported)");
}

bool tryOpenV8WithKey(QFile &f,
                      const uint8_t rawHeader[64],
                      uint64_t fileSize,
                      uint16_t cv,
                      const uint8_t *keyBytes,
                      size_t keyLen,
                      bool layered,
                      ArchiveData &outData)
{
    uint8_t h[64];
    std::memcpy(h, rawHeader, 64);
    const uint32_t flags = readU32LE(h + 44);
    const uint8_t *pwd = h + 49;

    ArchiveData cand;
    cand.archivePath = f.fileName();
    cand.fileSize = fileSize;
    cand.huffmanKb = h[48];
    cand.absolutePositions = false;

    const size_t cappedKeyLen = std::min<size_t>(keyLen, kV8KeyStringMax);
    std::vector<uint8_t> keyStr(keyBytes ? keyBytes : nullptr,
                                keyBytes ? (keyBytes + cappedKeyLen) : nullptr);

    if (isWolfNewCrypt(cv)) {
        if (!buildWolfXorTable(cv, pwd, false, keyStr, cand.wolfReadKey)) return false;
        cand.cipherKind = CipherKind::WolfTable;
        if (layered) {
            wolfCryptHeaderAddresses(h, pwd, cv);
            const uint64_t namesStart = readU64LE(h + 16);
            if (namesStart < kV8HeaderLen || namesStart > fileSize) return false;
            cand.layers.enabled = true;
            cand.layers.fileSize = fileSize;
            cand.layers.wholeEnd = (fileSize > kV8HeaderLen) ? (fileSize - kV8HeaderLen) : 0;
            cand.layers.tablesStart = namesStart;
            if (!buildWolfXorTable(cv, pwd, true, keyStr, cand.layers.whole)) return false;
            cand.layers.aes = initWolfAes(pwd, cv);
            uint64_t body = 0x400ULL;
            if (isWolfV35(cv)) {
                uint32_t seed = uint32_t(pwd[2]) * uint32_t(pwd[4]) + uint32_t(pwd[12]);
                if (seed == 0) seed = 1;
                Xorshift32 xs(seed);
                xs.next();
                if (fileSize >= uint64_t(xs.next() % 500u + 800u)) xs.next();
                body = fileSize - kV8HeaderLen;
                if (body >= uint64_t(xs.next() % 500u + 800u)) {
                    body = uint64_t(xs.next() % 500u + 800u);
                }
            }
            cand.layers.bodyEnd = std::min<uint64_t>(fileSize, kV8HeaderLen + body);
        }
    } else {
        cand.cipherKind = CipherKind::V8PerFile;
        cand.v8ArchiveKey = deriveV8Key(keyStr.data(), keyStr.size());
    }

    if ((flags & kFlagNoKey) != 0) {
        cand.cipherKind = CipherKind::None;
    }

    const uint64_t headSize = readU32LE(h + 4);
    const uint64_t dataStart = readU64LE(h + 8);
    const uint64_t namesStart = readU64LE(h + 16);
    const uint64_t filesOff = readU64LE(h + 24);
    const uint64_t dirsOff = readU64LE(h + 32);
    const uint32_t codePage = readU32LE(h + 40);

    if (headSize == 0 || headSize > kMaxHeaderTableBytes) return false;
    if (namesStart < kV8HeaderLen || namesStart > fileSize) return false;
    if (filesOff > dirsOff || dirsOff > headSize) return false;
    if (dataStart < kV8HeaderLen || dataStart > namesStart) return false;

    std::vector<uint8_t> tables;
    if ((flags & kFlagNoHeadPress) != 0) {
        if (!cand.readSlice(f, namesStart, headSize, tables)) return false;
        cand.applyCipher(nullptr, 0, namesStart, tables.data(), tables.size());
    } else {
        const uint64_t packedLen = fileSize - namesStart;
        if (packedLen == 0 || packedLen > kMaxHeaderTableBytes) return false;
        std::vector<uint8_t> packed;
        if (!cand.readSlice(f, namesStart, packedLen, packed)) return false;
        cand.applyCipher(nullptr, 0, namesStart, packed.data(), packed.size());

        std::vector<uint8_t> lzBuf;
        if (!decodeHuffman(packed.data(), packed.size(), kNone64, kMaxHeaderTableBytes, lzBuf)) {
            return false;
        }
        if (!decodeLzss(lzBuf.data(), lzBuf.size(), headSize, kMaxHeaderTableBytes, tables)) {
            return false;
        }
    }

    WalkLayout layout;
    layout.word = 8;
    layout.hasPress = true;
    layout.hasHuff = true;
    layout.dataStart = dataStart;
    layout.namesStart = namesStart;
    layout.filesOff = filesOff;
    layout.dirsOff = dirsOff;
    layout.codePage = codePage;
    layout.huffmanKb = cand.huffmanKb;
    layout.usesPerFileKeys = (cand.cipherKind == CipherKind::V8PerFile);
    layout.keyString = keyStr;

    if (!walkTables(tables, layout, fileSize, cand.internalEntries)) return false;

    cand.publicEntries.reserve(static_cast<int>(cand.internalEntries.size()));
    for (const auto &e : cand.internalEntries) cand.publicEntries.push_back(e.info);
    outData = std::move(cand);
    return true;
}

bool tryOpenLegacy(QFile &f,
                   const uint8_t rawHead[48],
                   uint64_t fileSize,
                   bool isV6,
                   const std::array<uint8_t, 12> &key,
                   ArchiveData &outData,
                   bool &outMagicMatched)
{
    outMagicMatched = false;
    const uint64_t hdrLen = isV6 ? kV6HeaderLen : kV5HeaderLen;
    if (fileSize < hdrLen) return false;

    uint8_t h[48];
    std::memcpy(h, rawHead, static_cast<size_t>(hdrLen));
    xorCycle(h, static_cast<size_t>(hdrLen), key.data(), key.size(), 0);

    if (readU16LE(h) != kDxaMagic) return false;
    const uint16_t ver = readU16LE(h + 2);
    if (isV6 ? (ver != 6u) : (ver > 5u)) return false;
    outMagicMatched = true;

    const uint64_t word = isV6 ? 8ULL : 4ULL;
    auto field = [&](uint64_t idx) -> uint64_t {
        const uint8_t *p = h + 8 + idx * word;
        return (word == 8) ? readU64LE(p) : uint64_t(readU32LE(p));
    };

    const uint64_t headSize = readU32LE(h + 4);
    const uint64_t dataStart = field(0);
    const uint64_t namesStart = field(1);
    const uint64_t filesOff = field(2);
    const uint64_t dirsOff = field(3);
    const uint32_t codePage = static_cast<uint32_t>(field(4));

    if (headSize == 0 || headSize > kMaxHeaderTableBytes) return false;
    if (namesStart < hdrLen || namesStart > fileSize || headSize > fileSize - namesStart) return false;
    if (filesOff > dirsOff || dirsOff > headSize) return false;
    if (dataStart < hdrLen || dataStart > namesStart) return false;

    ArchiveData cand;
    cand.archivePath = f.fileName();
    cand.fileSize = fileSize;
    cand.cipherKind = CipherKind::Legacy12;
    cand.legacyKey = key;
    cand.huffmanKb = 0;
    cand.absolutePositions = (!isV6 && ver < 5u);

    std::vector<uint8_t> tables;
    if (!cand.readSlice(f, namesStart, headSize, tables)) return false;
    cand.applyCipher(nullptr, 0, namesStart, tables.data(), tables.size());

    WalkLayout layout;
    layout.word = word;
    layout.hasPress = (isV6 || ver >= 2u);
    layout.hasHuff = false;
    layout.dataStart = dataStart;
    layout.namesStart = namesStart;
    layout.filesOff = filesOff;
    layout.dirsOff = dirsOff;
    layout.codePage = codePage;
    layout.huffmanKb = 0;
    layout.usesPerFileKeys = false;

    if (!walkTables(tables, layout, fileSize, cand.internalEntries)) return false;

    cand.publicEntries.reserve(static_cast<int>(cand.internalEntries.size()));
    for (const auto &e : cand.internalEntries) cand.publicEntries.push_back(e.info);
    outData = std::move(cand);
    return true;
}

} // namespace

struct DxArchive::Impl {
    ArchiveData data;
};

DxArchive::DxArchive() = default;
DxArchive::~DxArchive() = default;
DxArchive::DxArchive(DxArchive &&other) noexcept = default;
DxArchive &DxArchive::operator=(DxArchive &&other) noexcept = default;

DxArchiveStatus DxArchive::open(const QString &archivePath, DxArchive &out, QString *errorOut)
{
    out = DxArchive{};
    QFile f(archivePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open DXArchive: %1").arg(archivePath);
        return DxArchiveStatus::IoError;
    }
    const qint64 rawSize = f.size();
    if (rawSize < static_cast<qint64>(kV5HeaderLen)) {
        if (errorOut) *errorOut = QStringLiteral("File too small to be a DXArchive");
        return DxArchiveStatus::InvalidMagic;
    }
    const uint64_t fileSize = static_cast<uint64_t>(rawSize);

    uint8_t head[64] = {};
    const qint64 want = std::min<qint64>(rawSize, 64);
    if (f.read(reinterpret_cast<char *>(head), want) != want) {
        if (errorOut) *errorOut = QStringLiteral("Failed to read DXArchive header");
        return DxArchiveStatus::IoError;
    }

    ArchiveData parsed;

    // 1. Unencrypted "DX" header -> DXArchive v8 (or unencrypted v6)
    if (readU16LE(head) == kDxaMagic) {
        const uint16_t ver = readU16LE(head + 2);
        if (ver != 8u) {
            if (errorOut) *errorOut = QStringLiteral("Unsupported unencrypted DXArchive version %1").arg(ver);
            return DxArchiveStatus::InvalidMagic;
        }
        if (fileSize < kV8HeaderLen) {
            if (errorOut) *errorOut = QStringLiteral("Truncated DXArchive v8 header");
            return DxArchiveStatus::InvalidMagic;
        }

        const uint32_t flags = readU32LE(head + 44);
        const uint16_t cv = static_cast<uint16_t>(flags >> 16);

        // Wolf Pro (cv >= 1000) or unsupported custom crypt versions
        if (cv >= 1000u || (cv != 0u && cv != 0x12Cu && cv != 0x13Au && cv != 0x14Bu && cv != 0x15Eu)) {
            if (errorOut) *errorOut = customKeyBilingualMessage();
            return DxArchiveStatus::UnsupportedCustomKey;
        }

        // Modern Wolf 3.31 (0x14B) / 3.50 (0x15E)
        if (cv == 0x14Bu || cv == 0x15Eu) {
            const uint8_t *kPtr = (cv == 0x15Eu) ? kKeyWolf350 : kKeyWolf331;
            const size_t kLen = (cv == 0x15Eu) ? sizeof(kKeyWolf350) : sizeof(kKeyWolf331);
            bool ok = false;
            if (fileSize >= kMinNewCryptSize) {
                ok = tryOpenV8WithKey(f, head, fileSize, cv, kPtr, kLen, true, parsed);
            } else {
                ok = tryOpenV8WithKey(f, head, fileSize, cv, kPtr, kLen, true, parsed)
                    || tryOpenV8WithKey(f, head, fileSize, cv, kPtr, kLen, false, parsed);
            }
            if (ok) {
                out.m_impl = std::make_unique<Impl>();
                out.m_impl->data = std::move(parsed);
                return DxArchiveStatus::Ok;
            }
            if (errorOut) *errorOut = customKeyBilingualMessage();
            return DxArchiveStatus::UnsupportedCustomKey;
        }

        // Classic DX8 (cv == 0, 0x12C, 0x13A) or DXA_FLAG_NO_KEY
        const uint64_t headSize = readU32LE(head + 4);
        const uint64_t dataStart = readU64LE(head + 8);
        const uint64_t namesStart = readU64LE(head + 16);
        const uint64_t filesOff = readU64LE(head + 24);
        const uint64_t dirsOff = readU64LE(head + 32);
        const bool headerOffsetsPlausible =
            (headSize > 0 && headSize <= kMaxHeaderTableBytes
             && namesStart >= kV8HeaderLen && namesStart < fileSize
             && dataStart >= kV8HeaderLen && dataStart <= namesStart
             && filesOff <= dirsOff && dirsOff <= headSize);

        if (!headerOffsetsPlausible) {
            if (errorOut) *errorOut = QStringLiteral("Corrupt DXArchive v8 header offsets");
            return DxArchiveStatus::CorruptArchive;
        }

        if ((flags & kFlagNoKey) != 0) {
            if (tryOpenV8WithKey(f, head, fileSize, cv, nullptr, 0, false, parsed)) {
                out.m_impl = std::make_unique<Impl>();
                out.m_impl->data = std::move(parsed);
                return DxArchiveStatus::Ok;
            }
            if (errorOut) *errorOut = QStringLiteral("Corrupt unencrypted DXArchive v8 tables");
            return DxArchiveStatus::CorruptArchive;
        }

        // Try matching cv key first, then remaining public classic keys
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto &kd : kClassicV8Keys) {
                const bool exactCv = (cv != 0 && kd.cryptVersion == cv);
                if ((pass == 0) != exactCv) continue;
                if (tryOpenV8WithKey(f, head, fileSize, cv, kd.bytes, kd.len, false, parsed)) {
                    out.m_impl = std::make_unique<Impl>();
                    out.m_impl->data = std::move(parsed);
                    return DxArchiveStatus::Ok;
                }
            }
        }

        // Header offsets are valid DX8, check if header tables had a traversal/corrupt entry vs wrong key:
        // If Huffman header could not be parsed by any standard key -> UnsupportedCustomKey.
        // If a known key decoded Huffman+LZSS cleanly but walkTables rejected (e.g. path traversal) -> CorruptArchive.
        for (const auto &kd : kClassicV8Keys) {
            if ((flags & kFlagNoHeadPress) != 0) continue;
            const uint64_t packedLen = fileSize - namesStart;
            if (packedLen == 0 || packedLen > kMaxHeaderTableBytes) break;
            if (!f.seek(static_cast<qint64>(namesStart))) break;
            std::vector<uint8_t> packed(static_cast<size_t>(packedLen));
            if (f.read(reinterpret_cast<char *>(packed.data()), static_cast<qint64>(packedLen)) != static_cast<qint64>(packedLen)) break;
            const auto key7 = deriveV8Key(kd.bytes, kd.len);
            xorCycle(packed.data(), packed.size(), key7.data(), key7.size(), 0);
            std::vector<uint8_t> lzBuf, tables;
            if (decodeHuffman(packed.data(), packed.size(), kNone64, kMaxHeaderTableBytes, lzBuf)
                && decodeLzss(lzBuf.data(), lzBuf.size(), headSize, kMaxHeaderTableBytes, tables)) {
                if (errorOut) *errorOut = QStringLiteral("Corrupt DXArchive v8 directory or unsafe entry path");
                return DxArchiveStatus::CorruptArchive;
            }
        }

        if (errorOut) *errorOut = customKeyBilingualMessage();
        return DxArchiveStatus::UnsupportedCustomKey;
    }

    // 2. Encrypted header: try public WOLF v6 (2.20) & v5 (2.01, 2.10, 0xFF) keys
    bool anyMagicMatched = false;
    if (fileSize >= kV6HeaderLen) {
        const auto k220 = deriveLegacyKey(kKeyWolf220, sizeof(kKeyWolf220));
        bool matched = false;
        if (tryOpenLegacy(f, head, fileSize, true, k220, parsed, matched)) {
            out.m_impl = std::make_unique<Impl>();
            out.m_impl->data = std::move(parsed);
            return DxArchiveStatus::Ok;
        }
        anyMagicMatched |= matched;
    }
    {
        const std::array<uint8_t, 12> kInvert = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
        const std::array<uint8_t, 12> v5Keys[] = {
            deriveLegacyKey(kKeyWolf201, sizeof(kKeyWolf201)),
            deriveLegacyKey(kKeyWolf210, sizeof(kKeyWolf210)),
            kInvert,
        };
        for (const auto &k : v5Keys) {
            bool matched = false;
            if (tryOpenLegacy(f, head, fileSize, false, k, parsed, matched)) {
                out.m_impl = std::make_unique<Impl>();
                out.m_impl->data = std::move(parsed);
                return DxArchiveStatus::Ok;
            }
            anyMagicMatched |= matched;
        }
    }

    if (anyMagicMatched) {
        if (errorOut) *errorOut = QStringLiteral("Corrupt DXArchive v5/v6 structure");
        return DxArchiveStatus::CorruptArchive;
    }

    // Detect custom-keyed DXArchive v6 headers cleanly:
    // In any 48-byte v6 header (<4GB), plaintext bytes [12..15] == 0 (high 32 bits of DataStartAddress=0x30),
    // and 12 % 12 == 0, so head[0..3] ^ head[12..15] == "DX\x06\x00" and head[12..15] == head[36..39]!
    if (fileSize >= kV6HeaderLen) {
        const uint8_t d0 = static_cast<uint8_t>(head[0] ^ head[12]);
        const uint8_t d1 = static_cast<uint8_t>(head[1] ^ head[13]);
        const uint8_t d2 = static_cast<uint8_t>(head[2] ^ head[14]);
        const uint8_t d3 = static_cast<uint8_t>(head[3] ^ head[15]);
        if (d0 == 'D' && d1 == 'X' && d2 == 6u && d3 == 0u
            && std::memcmp(head + 12, head + 36, 4) == 0) {
            if (errorOut) *errorOut = customKeyBilingualMessage();
            return DxArchiveStatus::UnsupportedCustomKey;
        }
    }

    if (errorOut) *errorOut = QStringLiteral("Not a valid DXArchive file (invalid magic)");
    return DxArchiveStatus::InvalidMagic;
}

const QVector<DxEntryInfo> &DxArchive::entries() const
{
    static const QVector<DxEntryInfo> kEmpty;
    return m_impl ? m_impl->data.publicEntries : kEmpty;
}

DxArchiveStatus DxArchive::extractMatching(
    const std::function<bool(const QString &relPath)> &predicate,
    const std::function<bool(const QString &relPath, const QByteArray &bytes)> &onFile,
    const std::atomic<bool> &cancelFlag,
    QString *errorOut) const
{
    if (!m_impl) {
        if (errorOut) *errorOut = QStringLiteral("DXArchive is not open");
        return DxArchiveStatus::InvalidMagic;
    }
    if (cancelFlag.load(std::memory_order_relaxed)) {
        return DxArchiveStatus::Cancelled;
    }

    QFile f(m_impl->data.archivePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to reopen DXArchive for extraction");
        return DxArchiveStatus::IoError;
    }

    for (const InternalEntry &e : m_impl->data.internalEntries) {
        if (cancelFlag.load(std::memory_order_relaxed)) {
            return DxArchiveStatus::Cancelled;
        }
        if (e.info.isDirectory) continue;
        if (predicate && !predicate(e.info.relPath)) continue;

        QByteArray bytes;
        if (!m_impl->data.extractEntryBytes(f, e, bytes)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to decompress DXArchive entry: %1").arg(e.info.relPath);
            return DxArchiveStatus::CorruptArchive;
        }
        if (onFile && !onFile(e.info.relPath, bytes)) {
            if (cancelFlag.load(std::memory_order_relaxed)) return DxArchiveStatus::Cancelled;
            if (errorOut) *errorOut = QStringLiteral("Extraction callback aborted on entry: %1").arg(e.info.relPath);
            return DxArchiveStatus::IoError;
        }
    }
    return DxArchiveStatus::Ok;
}

DxArchiveStatus DxArchive::extractAll(
    const QString &destDir,
    const std::atomic<bool> &cancelFlag,
    QString *errorOut) const
{
    if (!m_impl) {
        if (errorOut) *errorOut = QStringLiteral("DXArchive is not open");
        return DxArchiveStatus::InvalidMagic;
    }
    if (cancelFlag.load(std::memory_order_relaxed)) {
        return DxArchiveStatus::Cancelled;
    }

    QDir root(destDir);
    if (!root.exists() && !root.mkpath(QStringLiteral("."))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create extraction directory: %1").arg(destDir);
        return DxArchiveStatus::IoError;
    }

    // Create directories first
    for (const InternalEntry &e : m_impl->data.internalEntries) {
        if (cancelFlag.load(std::memory_order_relaxed)) return DxArchiveStatus::Cancelled;
        if (!e.info.isDirectory) continue;
        if (!root.mkpath(e.info.relPath)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to create subdirectory: %1").arg(e.info.relPath);
            return DxArchiveStatus::IoError;
        }
    }

    return extractMatching(
        [](const QString &) { return true; },
        [&](const QString &relPath, const QByteArray &bytes) -> bool {
            const QString outPath = root.filePath(relPath);
            const QFileInfo fi(outPath);
            if (!QDir().mkpath(fi.absolutePath())) return false;
            QSaveFile sf(outPath);
            if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            if (!bytes.isEmpty() && sf.write(bytes) != bytes.size()) {
                sf.cancelWriting();
                return false;
            }
            return sf.commit();
        },
        cancelFlag,
        errorOut);
}

} // namespace parsers::dxarchive
