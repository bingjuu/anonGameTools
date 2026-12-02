// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "OfflineSimpleZip.h"

#include <QSaveFile>
#include <algorithm>
#include <cstring>
#include <limits>

namespace workshop::detail {

uint32_t zipCrc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= uint32_t(data[i]);
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

bool inflateRawDeflate(const uint8_t *src, size_t srcLen, QByteArray &out, size_t maxOut)
{
    out.clear();
    struct BitReader {
        const uint8_t *buf;
        size_t len;
        size_t bytePos = 0;
        uint32_t bitBuf = 0;
        int bitCount = 0;

        bool ensureBits(int n)
        {
            while (bitCount < n) {
                if (bytePos >= len) return false;
                bitBuf |= uint32_t(buf[bytePos++]) << bitCount;
                bitCount += 8;
            }
            return true;
        }
        bool readBits(int n, uint32_t &val)
        {
            if (n == 0) { val = 0; return true; }
            if (!ensureBits(n)) return false;
            val = bitBuf & ((1u << n) - 1u);
            bitBuf >>= n;
            bitCount -= n;
            return true;
        }
        void alignByte()
        {
            const int drop = bitCount & 7;
            bitBuf >>= drop;
            bitCount -= drop;
        }
        bool readAlignedBytes(uint8_t *dst, size_t n)
        {
            alignByte();
            size_t copied = 0;
            while (copied < n && bitCount >= 8) {
                dst[copied++] = uint8_t(bitBuf & 0xFFu);
                bitBuf >>= 8;
                bitCount -= 8;
            }
            const size_t rem = n - copied;
            if (rem > len - bytePos) return false;
            if (rem > 0) {
                std::memcpy(dst + copied, buf + bytePos, rem);
                bytePos += rem;
            }
            return true;
        }
    };

    struct HuffTable {
        enum { kMaxBits = 15 };
        int counts[kMaxBits + 1] = {};
        int symbols[320] = {};

        bool build(const int *lengths, int numSyms)
        {
            std::memset(counts, 0, sizeof(counts));
            for (int i = 0; i < numSyms; ++i) {
                if (lengths[i] < 0 || lengths[i] > kMaxBits) return false;
                if (lengths[i] > 0) ++counts[lengths[i]];
            }
            int offsets[kMaxBits + 1] = {};
            int total = 0;
            int left = 1;
            for (int len = 1; len <= kMaxBits; ++len) {
                offsets[len] = total;
                total += counts[len];
                left <<= 1;
                left -= counts[len];
                if (left < 0) return false;
            }
            for (int i = 0; i < numSyms; ++i) {
                if (lengths[i] > 0) {
                    symbols[offsets[lengths[i]]++] = i;
                }
            }
            return true;
        }

        bool decode(BitReader &br, int &symOut) const
        {
            int code = 0;
            int first = 0;
            int index = 0;
            for (int len = 1; len <= kMaxBits; ++len) {
                uint32_t bit = 0;
                if (!br.readBits(1, bit)) return false;
                code |= int(bit);
                const int cnt = counts[len];
                if (code - cnt < first) {
                    symOut = symbols[index + (code - first)];
                    return true;
                }
                index += cnt;
                first = (first + cnt) << 1;
                code <<= 1;
            }
            return false;
        }
    };

    static constexpr int kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static constexpr int kLenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static constexpr int kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static constexpr int kDistExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static constexpr int kCodeLenOrder[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    BitReader br{src, srcLen};
    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.readBits(1, bfinal) || !br.readBits(2, btype)) return false;
        if (btype == 0u) {
            uint8_t hdr[4] = {};
            if (!br.readAlignedBytes(hdr, 4)) return false;
            const uint16_t len = uint16_t(hdr[0]) | (uint16_t(hdr[1]) << 8);
            const uint16_t nlen = uint16_t(hdr[2]) | (uint16_t(hdr[3]) << 8);
            if ((len ^ nlen) != 0xFFFFu) return false;
            if (size_t(out.size()) + size_t(len) > maxOut) return false;
            const int oldSz = out.size();
            out.resize(oldSz + int(len));
            if (len > 0 && !br.readAlignedBytes(reinterpret_cast<uint8_t *>(out.data() + oldSz), len)) return false;
        } else if (btype == 1u || btype == 2u) {
            HuffTable litLenTbl;
            HuffTable distTbl;
            if (btype == 1u) {
                int ll[288] = {};
                for (int i = 0; i <= 143; ++i) ll[i] = 8;
                for (int i = 144; i <= 255; ++i) ll[i] = 9;
                for (int i = 256; i <= 279; ++i) ll[i] = 7;
                for (int i = 280; i <= 287; ++i) ll[i] = 8;
                int dl[32] = {};
                for (int i = 0; i < 32; ++i) dl[i] = 5;
                if (!litLenTbl.build(ll, 288) || !distTbl.build(dl, 32)) return false;
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!br.readBits(5, hlit) || !br.readBits(5, hdist) || !br.readBits(4, hclen)) return false;
                const int nLit = int(hlit) + 257;
                const int nDist = int(hdist) + 1;
                const int nClen = int(hclen) + 4;
                if (nLit > 286 || nDist > 30) return false;

                int clLens[19] = {};
                for (int i = 0; i < nClen; ++i) {
                    uint32_t v = 0;
                    if (!br.readBits(3, v)) return false;
                    clLens[kCodeLenOrder[i]] = int(v);
                }
                HuffTable clTbl;
                if (!clTbl.build(clLens, 19)) return false;

                int lengths[320] = {};
                const int totalCodes = nLit + nDist;
                int idx = 0;
                while (idx < totalCodes) {
                    int sym = 0;
                    if (!clTbl.decode(br, sym)) return false;
                    if (sym < 16) {
                        lengths[idx++] = sym;
                    } else if (sym == 16) {
                        if (idx == 0) return false;
                        uint32_t extra = 0;
                        if (!br.readBits(2, extra)) return false;
                        const int rep = 3 + int(extra);
                        const int prev = lengths[idx - 1];
                        if (idx + rep > totalCodes) return false;
                        for (int r = 0; r < rep; ++r) lengths[idx++] = prev;
                    } else if (sym == 17) {
                        uint32_t extra = 0;
                        if (!br.readBits(3, extra)) return false;
                        const int rep = 3 + int(extra);
                        if (idx + rep > totalCodes) return false;
                        for (int r = 0; r < rep; ++r) lengths[idx++] = 0;
                    } else if (sym == 18) {
                        uint32_t extra = 0;
                        if (!br.readBits(7, extra)) return false;
                        const int rep = 11 + int(extra);
                        if (idx + rep > totalCodes) return false;
                        for (int r = 0; r < rep; ++r) lengths[idx++] = 0;
                    } else {
                        return false;
                    }
                }
                if (!litLenTbl.build(lengths, nLit) || !distTbl.build(lengths + nLit, nDist)) return false;
            }

            for (;;) {
                int sym = 0;
                if (!litLenTbl.decode(br, sym)) return false;
                if (sym < 256) {
                    if (size_t(out.size()) + 1u > maxOut) return false;
                    out.append(char(uint8_t(sym)));
                } else if (sym == 256) {
                    break;
                } else {
                    const int lenIdx = sym - 257;
                    if (lenIdx < 0 || lenIdx >= 29) return false;
                    uint32_t lextra = 0;
                    if (!br.readBits(kLenExtra[lenIdx], lextra)) return false;
                    const size_t copyLen = size_t(kLenBase[lenIdx]) + size_t(lextra);

                    int dsym = 0;
                    if (!distTbl.decode(br, dsym) || dsym < 0 || dsym >= 30) return false;
                    uint32_t dextra = 0;
                    if (!br.readBits(kDistExtra[dsym], dextra)) return false;
                    const size_t dist = size_t(kDistBase[dsym]) + size_t(dextra);

                    if (dist == 0 || dist > size_t(out.size())) return false;
                    if (size_t(out.size()) + copyLen > maxOut) return false;
                    const int oldSz = out.size();
                    out.resize(oldSz + int(copyLen));
                    for (size_t k = 0; k < copyLen; ++k) {
                        out[oldSz + int(k)] = out[oldSz + int(k) - int(dist)];
                    }
                }
            }
        } else {
            return false;
        }
    } while (bfinal == 0u);
    return true;
}

bool SimpleZipArchive::open(const QString &path)
{
    m_path = path;
        m_entries.clear();
        m_zipBaseOffset = 0;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return false;
        const uint64_t fileSize = uint64_t(f.size());
        if (fileSize < 22ULL) return false;

        const uint64_t tailLen = std::min<uint64_t>(fileSize, 65557ULL);
        const uint64_t tailStart = fileSize - tailLen;
        if (!f.seek(qint64(tailStart))) return false;
        const QByteArray tail = f.read(qint64(tailLen));
        if (tail.size() < 22) return false;

        auto u16 = [](const QByteArray &b, int off) -> uint16_t {
            return uint16_t(uint8_t(b[off])) | (uint16_t(uint8_t(b[off + 1])) << 8);
        };
        auto u32 = [](const QByteArray &b, int off) -> uint32_t {
            return uint32_t(uint8_t(b[off]))
                 | (uint32_t(uint8_t(b[off + 1])) << 8)
                 | (uint32_t(uint8_t(b[off + 2])) << 16)
                 | (uint32_t(uint8_t(b[off + 3])) << 24);
        };

        int eocdRel = -1;
        for (int pos = tail.size() - 22; pos >= 0; --pos) {
            if (u32(tail, pos) == 0x06054B50u) {
                const uint16_t commentLen = u16(tail, pos + 20);
                if (pos + 22 + int(commentLen) == tail.size()) {
                    eocdRel = pos;
                    break;
                }
            }
        }
        if (eocdRel < 0) return false;

        const uint64_t eocdAbs = tailStart + uint64_t(eocdRel);
        const uint16_t totalEntries = u16(tail, eocdRel + 10);
        const uint32_t cdSize = u32(tail, eocdRel + 12);
        const uint32_t cdOffset = u32(tail, eocdRel + 16);
        if (uint64_t(cdSize) > eocdAbs || uint64_t(cdOffset) + uint64_t(cdSize) > eocdAbs) return false;

        // Handle fused .exe (SFX/LÖVE fused binary) where ZIP starts at zipBaseOffset > 0
        m_zipBaseOffset = eocdAbs - uint64_t(cdSize) - uint64_t(cdOffset);
        const uint64_t cdAbs = m_zipBaseOffset + uint64_t(cdOffset);
        if (cdSize > 64u * 1024u * 1024u || !f.seek(qint64(cdAbs))) return false;
        const QByteArray cd = f.read(qint64(cdSize));
        if (uint32_t(cd.size()) != cdSize) return false;

        int p = 0;
        m_entries.reserve(totalEntries);
        for (int i = 0; i < int(totalEntries); ++i) {
            if (p + 46 > cd.size() || u32(cd, p) != 0x02014B50u) return false;
            const uint16_t flags = u16(cd, p + 8);
            const uint16_t method = u16(cd, p + 10);
            const uint32_t crc = u32(cd, p + 16);
            const uint32_t compSz = u32(cd, p + 20);
            const uint32_t uncompSz = u32(cd, p + 24);
            const uint16_t nameLen = u16(cd, p + 28);
            const uint16_t extraLen = u16(cd, p + 30);
            const uint16_t commLen = u16(cd, p + 32);
            const uint32_t localOff = u32(cd, p + 42);
            if (p + 46 + int(nameLen) + int(extraLen) + int(commLen) > cd.size()) return false;

            const QByteArray rawName = cd.mid(p + 46, int(nameLen));
            QString name = QString::fromUtf8(rawName);
            name.replace(QLatin1Char('\\'), QLatin1Char('/'));
            while (name.startsWith(QLatin1Char('/'))) name.remove(0, 1);

            auto isSafeZipPath = [](const QString &zp) -> bool {
                if (zp.isEmpty()) return false;
                for (const QChar ch : zp) {
                    if (ch.unicode() < 0x20u) return false;
                }
                if (zp.size() >= 2 && zp[1] == QLatin1Char(':') && zp[0].isLetter()) return false;
                const QStringList segs = zp.split(QLatin1Char('/'), Qt::KeepEmptyParts);
                for (const QString &seg : segs) {
                    if (seg == QLatin1String("..")) return false;
                }
                return true;
            };

            const uint64_t absLocal = m_zipBaseOffset + uint64_t(localOff);
            if (absLocal < fileSize && isSafeZipPath(name)) {
                Entry e;
                e.name = name;
                e.rawName = rawName;
                e.method = method;
                e.flags = flags;
                e.crc32 = crc;
                e.compressedSize = compSz;
                e.uncompressedSize = uncompSz;
                e.localHeaderOffset = absLocal;
                m_entries.push_back(std::move(e));
            }
            p += 46 + int(nameLen) + int(extraLen) + int(commLen);
        }
        return true;
    }


bool SimpleZipArchive::locateEntryData(QFile &f, const Entry &e, uint64_t &outDataPos) const
{
        const uint64_t fileSize = uint64_t(f.size());
        if (e.localHeaderOffset + 30ULL > fileSize || !f.seek(qint64(e.localHeaderOffset))) return false;
        const QByteArray lfh = f.read(30);
        if (lfh.size() != 30) return false;
        const uint32_t sig = uint32_t(uint8_t(lfh[0])) | (uint32_t(uint8_t(lfh[1])) << 8)
                           | (uint32_t(uint8_t(lfh[2])) << 16) | (uint32_t(uint8_t(lfh[3])) << 24);
        if (sig != 0x04034B50u) return false;
        const uint16_t nameLen = uint16_t(uint8_t(lfh[26])) | (uint16_t(uint8_t(lfh[27])) << 8);
        const uint16_t extraLen = uint16_t(uint8_t(lfh[28])) | (uint16_t(uint8_t(lfh[29])) << 8);
        const uint64_t dataPos = e.localHeaderOffset + 30ULL + uint64_t(nameLen) + uint64_t(extraLen);
        if (dataPos > fileSize || uint64_t(e.compressedSize) > fileSize - dataPos) return false;
        outDataPos = dataPos;
        return true;
    }


bool SimpleZipArchive::readRawCompressed(const Entry &e, QByteArray &outComp) const
{
        outComp.clear();
        QFile f(m_path);
        if (!f.open(QIODevice::ReadOnly)) return false;
        uint64_t dataPos = 0;
        if (!locateEntryData(f, e, dataPos)) return false;
        if (e.compressedSize > 64u * 1024u * 1024u) return false;
        if (!f.seek(qint64(dataPos))) return false;
        outComp = f.read(qint64(e.compressedSize));
        return uint32_t(outComp.size()) == e.compressedSize;
    }


bool SimpleZipArchive::readEntry(const Entry &e, QByteArray &outBytes) const
{
        outBytes.clear();
        if (e.uncompressedSize > 64u * 1024u * 1024u) return false;
        QByteArray comp;
        if (!readRawCompressed(e, comp)) return false;
        if (e.method == 0u) {
            outBytes = std::move(comp);
            return true;
        }
        if (e.method == 8u) {
            return inflateRawDeflate(reinterpret_cast<const uint8_t *>(comp.constData()), size_t(comp.size()), outBytes);
        }
        return false;
    }


bool SimpleZipArchive::rebuildWithReplacements(const QString &destPath, const QHash<QString, QByteArray> &replacements, QString *errOut) const
{
        if (m_zipBaseOffset != 0ULL) {
            if (errOut) *errOut = QStringLiteral("Refusing to rewrite fused executable ZIP");
            return false;
        }
        if (m_entries.size() > 65535) {
            if (errOut) *errOut = QStringLiteral("ZIP entry count exceeds 65535 standard ZIP limit");
            return false;
        }
        auto putU16 = [](QByteArray &b, uint16_t v) {
            b.append(char(v & 0xFFu));
            b.append(char((v >> 8) & 0xFFu));
        };
        auto putU32 = [](QByteArray &b, uint32_t v) {
            b.append(char(v & 0xFFu));
            b.append(char((v >> 8) & 0xFFu));
            b.append(char((v >> 16) & 0xFFu));
            b.append(char((v >> 24) & 0xFFu));
        };

        QFile srcFile(m_path);
        if (!srcFile.open(QIODevice::ReadOnly)) {
            if (errOut) *errOut = QStringLiteral("Failed opening source ZIP %1: %2").arg(m_path, srcFile.errorString());
            return false;
        }

        QSaveFile sf(destPath);
        if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errOut) *errOut = QStringLiteral("Failed opening %1: %2").arg(destPath, sf.errorString());
            return false;
        }

        struct CdInfo {
            QByteArray rawName;
            uint16_t flags;
            uint16_t method;
            uint32_t crc;
            uint32_t compSize;
            uint32_t uncompSize;
            uint32_t localOff;
        };
        QVector<CdInfo> cds;
        cds.reserve(m_entries.size());

        constexpr uint64_t kMaxU32 = uint64_t(std::numeric_limits<uint32_t>::max());
        QByteArray streamBuf;
        streamBuf.resize(64 * 1024);

        for (const auto &e : m_entries) {
            if (e.rawName.size() > 65535) {
                sf.cancelWriting();
                if (errOut) *errOut = QStringLiteral("ZIP entry filename exceeds 65535 bytes");
                return false;
            }
            const uint64_t curPos = uint64_t(sf.pos());
            if (curPos > kMaxU32) {
                sf.cancelWriting();
                if (errOut) *errOut = QStringLiteral("ZIP archive offset exceeds 4GB standard ZIP limit");
                return false;
            }
            const uint32_t localOff = uint32_t(curPos);

            uint16_t method = e.method;
            uint16_t flags = uint16_t(e.flags & ~0x0008u); // clear data-descriptor bit since sizes are written inline
            uint32_t crc = e.crc32;
            uint32_t compSize = e.compressedSize;
            uint32_t uncompSize = e.uncompressedSize;
            const QByteArray *repPtr = nullptr;
            uint64_t srcDataPos = 0;

            auto rit = replacements.constFind(e.name);
            if (rit != replacements.constEnd()) {
                repPtr = &rit.value();
                if (uint64_t(repPtr->size()) > kMaxU32) {
                    sf.cancelWriting();
                    if (errOut) *errOut = QStringLiteral("Replaced ZIP entry exceeds 4GB limit");
                    return false;
                }
                method = 0u; // STORE
                flags = 0x0800u; // UTF-8
                crc = zipCrc32(reinterpret_cast<const uint8_t *>(repPtr->constData()), size_t(repPtr->size()));
                compSize = uint32_t(repPtr->size());
                uncompSize = uint32_t(repPtr->size());
            } else {
                if (!locateEntryData(srcFile, e, srcDataPos)) {
                    sf.cancelWriting();
                    if (errOut) *errOut = QStringLiteral("Failed locating ZIP entry: %1").arg(e.name);
                    return false;
                }
            }

            QByteArray lfh;
            lfh.reserve(30 + e.rawName.size());
            putU32(lfh, 0x04034B50u);
            putU16(lfh, 20u);
            putU16(lfh, flags);
            putU16(lfh, method);
            putU16(lfh, 0u);
            putU16(lfh, 0u);
            putU32(lfh, crc);
            putU32(lfh, compSize);
            putU32(lfh, uncompSize);
            putU16(lfh, uint16_t(e.rawName.size()));
            putU16(lfh, 0u);
            lfh.append(e.rawName);
            if (sf.write(lfh) != lfh.size()) {
                sf.cancelWriting();
                if (errOut) *errOut = QStringLiteral("Failed writing ZIP header: %1").arg(e.name);
                return false;
            }

            if (repPtr) {
                if (!repPtr->isEmpty() && sf.write(*repPtr) != repPtr->size()) {
                    sf.cancelWriting();
                    if (errOut) *errOut = QStringLiteral("Failed writing replaced ZIP entry: %1").arg(e.name);
                    return false;
                }
            } else if (compSize > 0u) {
                // Stream unmodified entries in 64KB chunks without 64MB in-memory cap
                if (!srcFile.seek(qint64(srcDataPos))) {
                    sf.cancelWriting();
                    if (errOut) *errOut = QStringLiteral("Failed seeking source ZIP entry: %1").arg(e.name);
                    return false;
                }
                uint64_t rem = compSize;
                while (rem > 0ULL) {
                    const qint64 chunk = qint64(std::min<uint64_t>(rem, uint64_t(streamBuf.size())));
                    if (srcFile.read(streamBuf.data(), chunk) != chunk || sf.write(streamBuf.constData(), chunk) != chunk) {
                        sf.cancelWriting();
                        if (errOut) *errOut = QStringLiteral("Failed streaming ZIP entry: %1").arg(e.name);
                        return false;
                    }
                    rem -= uint64_t(chunk);
                }
            }
            cds.push_back(CdInfo{e.rawName, flags, method, crc, compSize, uncompSize, localOff});
        }

        const uint64_t cdOff64 = uint64_t(sf.pos());
        if (cdOff64 > kMaxU32) {
            sf.cancelWriting();
            if (errOut) *errOut = QStringLiteral("ZIP central directory offset exceeds 4GB limit");
            return false;
        }
        const uint32_t cdOff = uint32_t(cdOff64);
        QByteArray cdBuf;
        for (const auto &c : cds) {
            putU32(cdBuf, 0x02014B50u);
            putU16(cdBuf, 20u);
            putU16(cdBuf, 20u);
            putU16(cdBuf, c.flags);
            putU16(cdBuf, c.method);
            putU16(cdBuf, 0u);
            putU16(cdBuf, 0u);
            putU32(cdBuf, c.crc);
            putU32(cdBuf, c.compSize);
            putU32(cdBuf, c.uncompSize);
            putU16(cdBuf, uint16_t(c.rawName.size()));
            putU16(cdBuf, 0u);
            putU16(cdBuf, 0u);
            putU16(cdBuf, 0u);
            putU16(cdBuf, 0u);
            putU32(cdBuf, 0u);
            putU32(cdBuf, c.localOff);
            cdBuf.append(c.rawName);
        }
        if (uint64_t(cdBuf.size()) > kMaxU32) {
            sf.cancelWriting();
            if (errOut) *errOut = QStringLiteral("ZIP central directory exceeds 4GB limit");
            return false;
        }
        const uint32_t cdSize = uint32_t(cdBuf.size());
        putU32(cdBuf, 0x06054B50u);
        putU16(cdBuf, 0u);
        putU16(cdBuf, 0u);
        putU16(cdBuf, uint16_t(cds.size()));
        putU16(cdBuf, uint16_t(cds.size()));
        putU32(cdBuf, cdSize);
        putU32(cdBuf, cdOff);
        putU16(cdBuf, 0u);

        if (sf.write(cdBuf) != cdBuf.size()) {
            sf.cancelWriting();
            if (errOut) *errOut = QStringLiteral("Failed writing ZIP central directory: %1").arg(sf.errorString());
            return false;
        }
        // Close source handle BEFORE atomic commit so in-place rename succeeds on Windows!
        srcFile.close();
        if (!sf.commit()) {
            if (errOut) *errOut = QStringLiteral("Failed committing rebuilt ZIP: %1").arg(sf.errorString());
            return false;
        }
        return true;
    }

} // namespace workshop::detail
