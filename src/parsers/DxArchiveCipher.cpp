// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/DxArchiveInternal.h"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace parsers::dxarchive::detail {
namespace {

struct MsvcLcg {
    uint32_t state = 1;
    explicit MsvcLcg(uint32_t seed) : state(seed) {}
    uint32_t next()
    {
        state = state * 214013u + 2531011u;
        return (state >> 16) & 0x7FFFu;
    }
};


constexpr uint8_t kAesSbox[256] = {
    0x63,0x7C,0x77,0x7B,0xF2,0x6B,0x6F,0xC5,0x30,0x01,0x67,0x2B,0xFE,0xD7,0xAB,0x76,
    0xCA,0x82,0xC9,0x7D,0xFA,0x59,0x47,0xF0,0xAD,0xD4,0xA2,0xAF,0x9C,0xA4,0x72,0xC0,
    0xB7,0xFD,0x93,0x26,0x36,0x3F,0xF7,0xCC,0x34,0xA5,0xE5,0xF1,0x71,0xD8,0x31,0x15,
    0x04,0xC7,0x23,0xC3,0x18,0x96,0x05,0x9A,0x07,0x12,0x80,0xE2,0xEB,0x27,0xB2,0x75,
    0x09,0x83,0x2C,0x1A,0x1B,0x6E,0x5A,0xA0,0x52,0x3B,0xD6,0xB3,0x29,0xE3,0x2F,0x84,
    0x53,0xD1,0x00,0xED,0x20,0xFC,0xB1,0x5B,0x6A,0xCB,0xBE,0x39,0x4A,0x4C,0x58,0xCF,
    0xD0,0xEF,0xAA,0xFB,0x43,0x4D,0x33,0x85,0x45,0xF9,0x02,0x7F,0x50,0x3C,0x9F,0xA8,
    0x51,0xA3,0x40,0x8F,0x92,0x9D,0x38,0xF5,0xBC,0xB6,0xDA,0x21,0x10,0xFF,0xF3,0xD2,
    0xCD,0x0C,0x13,0xEC,0x5F,0x97,0x44,0x17,0xC4,0xA7,0x7E,0x3D,0x64,0x5D,0x19,0x73,
    0x60,0x81,0x4F,0xDC,0x22,0x2A,0x90,0x88,0x46,0xEE,0xB8,0x14,0xDE,0x5E,0x0B,0xDB,
    0xE0,0x32,0x3A,0x0A,0x49,0x06,0x24,0x5C,0xC2,0xD3,0xAC,0x62,0x91,0x95,0xE4,0x79,
    0xE7,0xC8,0x37,0x6D,0x8D,0xD5,0x4E,0xA9,0x6C,0x56,0xF4,0xEA,0x65,0x7A,0xAE,0x08,
    0xBA,0x78,0x25,0x2E,0x1C,0xA6,0xB4,0xC6,0xE8,0xDD,0x74,0x1F,0x4B,0xBD,0x8B,0x8A,
    0x70,0x3E,0xB5,0x66,0x48,0x03,0xF6,0x0E,0x61,0x35,0x57,0xB9,0x86,0xC1,0x1D,0x9E,
    0xE1,0xF8,0x98,0x11,0x69,0xD9,0x8E,0x94,0x9B,0x1E,0x87,0xE9,0xCE,0x55,0x28,0xDF,
    0x8C,0xA1,0x89,0x0D,0xBF,0xE6,0x42,0x68,0x41,0x99,0x2D,0x0F,0xB0,0x54,0xBB,0x16,
};

constexpr uint8_t kAesRcon[11] = {
    0x8D, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36
};

inline uint8_t gfMul2(uint8_t x)
{
    return static_cast<uint8_t>((x << 1) ^ ((x & 0x80u) ? 0x1Bu : 0x00u));
}


} // namespace

Xorshift32::Xorshift32(uint32_t s) : state(s ? s : 1u) {}

uint32_t Xorshift32::next()
{
    uint32_t s = state;
    s ^= s << 11;
    s ^= s >> 19;
    s ^= s << 7;
    state = s;
    return s;
}

void WolfAesCtr::initWolf(const std::array<uint8_t, 16> &key, const std::array<uint8_t, 16> &iv)
{
    baseIv = iv;
    std::memcpy(roundKeys.data(), key.data(), 16);
    for (int i = 4; i < 44; ++i) {
        const int k = (i - 1) * 4;
        uint8_t t[4] = {roundKeys[k], roundKeys[k + 1], roundKeys[k + 2], roundKeys[k + 3]};
        if ((i & 3) == 0) {
            const uint8_t r[4] = {t[1], t[2], t[3], t[0]};
            t[0] = static_cast<uint8_t>(kAesSbox[r[0]] ^ kAesRcon[i / 4]);
            t[1] = static_cast<uint8_t>(kAesSbox[r[1]] >> 4);
            t[2] = static_cast<uint8_t>(~kAesSbox[r[2]]);
            t[3] = ror8(kAesSbox[r[3]], 7);
        }
        const int j = i * 4;
        const int p = (i - 4) * 4;
        for (int n = 0; n < 4; ++n) {
            roundKeys[j + n] = static_cast<uint8_t>(roundKeys[p + n] ^ t[n]);
        }
    }
}

void WolfAesCtr::encryptBlock(uint8_t s[16]) const
{
    auto addRoundKey = [&](int round) {
        const uint8_t *rk = roundKeys.data() + round * 16;
        for (int i = 0; i < 16; ++i) s[i] ^= rk[i];
    };
    addRoundKey(0);
    for (int round = 1; round <= 10; ++round) {
        // SubBytes
        for (int i = 0; i < 16; ++i) s[i] = kAesSbox[s[i]];
        // ShiftRows (column-major 4x4)
        uint8_t tmp;
        tmp = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = tmp;
        std::swap(s[2], s[10]); std::swap(s[6], s[14]);
        tmp = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = tmp;
        // MixColumns (rounds 1..9)
        if (round < 10) {
            for (int c = 0; c < 4; ++c) {
                uint8_t *col = s + c * 4;
                const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                const uint8_t x = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);
                col[0] ^= x ^ gfMul2(static_cast<uint8_t>(a0 ^ a1));
                col[1] ^= x ^ gfMul2(static_cast<uint8_t>(a1 ^ a2));
                col[2] ^= x ^ gfMul2(static_cast<uint8_t>(a2 ^ a3));
                col[3] ^= x ^ gfMul2(static_cast<uint8_t>(a3 ^ a0));
            }
        }
        addRoundKey(round);
    }
}

std::array<uint8_t, 16> WolfAesCtr::addCounterBE(const std::array<uint8_t, 16> &iv, uint64_t delta)
{
    std::array<uint8_t, 16> out = iv;
    uint64_t carry = delta;
    for (int i = 15; i >= 0 && carry > 0; --i) {
        const uint64_t sum = uint64_t(out[i]) + (carry & 0xFFULL);
        out[i] = static_cast<uint8_t>(sum & 0xFFULL);
        carry = (carry >> 8) + (sum >> 8);
    }
    return out;
}

std::array<uint8_t, 16> WolfAesCtr::counterAfter(uint64_t priorBytes) const
{
    const uint64_t blocks = (priorBytes + 15ULL) / 16ULL;
    return addCounterBE(baseIv, blocks);
}

void WolfAesCtr::xorAt(const std::array<uint8_t, 16> &regionCounter, uint64_t offset, uint8_t *data, size_t len) const
{
    uint64_t blockIdx = offset / 16ULL;
    size_t inBlock = static_cast<size_t>(offset % 16ULL);
    size_t pos = 0;
    while (pos < len) {
        std::array<uint8_t, 16> ks = addCounterBE(regionCounter, blockIdx);
        encryptBlock(ks.data());
        const size_t n = std::min<size_t>(16 - inBlock, len - pos);
        for (size_t i = 0; i < n; ++i) {
            data[pos + i] ^= ks[inBlock + i];
        }
        pos += n;
        inBlock = 0;
        ++blockIdx;
    }
}

void WolfXorTable::xorAt(uint64_t position, uint8_t *data, size_t len) const
{
    if (v35) {
        for (size_t i = 0; i < len; ++i) {
            const uint64_t p = position + i;
            const size_t a = static_cast<size_t>(p & 0xFFu);
            const size_t b = static_cast<size_t>((p >> 8) & 0xFFu) + 256u;
            data[i] ^= static_cast<uint8_t>((table[a & 0xFFu] ^ static_cast<uint8_t>(7u * a))
                                            ^ (table[b & 0xFFu] ^ static_cast<uint8_t>(7u * b)));
        }
    } else {
        for (size_t i = 0; i < len; ++i) {
            const uint64_t p = position + i;
            data[i] ^= static_cast<uint8_t>(table[p & 0xFFu]
                                            ^ table[256u + ((p >> 8) & 0xFFu)]
                                            ^ table[512u + ((p >> 16) & 0xFFu)]);
        }
    }
}

bool buildWolfXorTable(uint16_t cv, const uint8_t pwd[15], bool wholeFile, const std::vector<uint8_t> &saltSrc, WolfXorTable &out)
{
    const bool v35 = isWolfV35(cv);
    out.v35 = v35;
    uint8_t s3 = 0;
    if (!wholeFile) {
        const uint8_t lim = static_cast<uint8_t>(pwd[11] / 3u);
        for (uint8_t i = 0; i < lim; ++i) {
            s3 = static_cast<uint8_t>(i ^ ror8(static_cast<uint8_t>(s3 ^ pwd[i % 15u]), 3));
        }
    } else {
        const uint8_t lim = static_cast<uint8_t>(pwd[8] / 4u);
        for (uint8_t i = 0; i < lim; ++i) {
            s3 = static_cast<uint8_t>(i ^ ror8(static_cast<uint8_t>(s3 ^ pwd[i % 15u]), 2));
        }
    }

    const uint32_t seed = uint32_t(pwd[2]) * uint32_t(pwd[5]) + uint32_t(pwd[12]) + uint32_t(s3);
    MsvcLcg rng(seed);
    uint8_t fac[3] = {0, 0, 0};
    fac[s3 % 3u] = static_cast<uint8_t>(rng.next() % 256u);
    if (!wholeFile && v35) {
        fac[1] = static_cast<uint8_t>(rng.next() % 0xFBu);
    }
    for (int i = 0; i < 256; ++i) {
        const uint32_t rn = rng.next() & 0xFFFFu;
        out.table[i] = static_cast<uint8_t>(fac[0] ^ (rng.next() & 0xFFu));
        out.table[i + 256] = static_cast<uint8_t>(fac[1] ^ ((rn >> 8) & 0xFFu));
        out.table[i + 512] = static_cast<uint8_t>(fac[2] ^ (rn & 0xFFu));
    }

    if (wholeFile) {
        const uint8_t v35Literal[3] = {'9', '5', '8'};
        const uint8_t *src = (cv == 0x15Eu) ? v35Literal : saltSrc.data();
        const size_t srcLen = (cv == 0x15Eu) ? 3u : saltSrc.size();
        if (srcLen == 0) return false;
        uint8_t salt[128] = {};
        for (size_t i = 0; i < 128; ++i) {
            salt[i] = static_cast<uint8_t>((i / srcLen) + src[i % srcLen]);
        }
        const uint8_t effS3 = v35 ? static_cast<uint8_t>(s3 + 0x22u) : s3;
        const uint32_t modFactor = v35 ? 16u : 7u;
        const bool lateRounds = !(cv < 0x154u || (cv > 0x3E8u && cv < 0x3FCu));
        for (size_t i = 0; i < 3; ++i) {
            int32_t t = int32_t(effS3);
            for (size_t j = 0; j < 256; ++j) {
                const uint8_t curS = salt[j & 0x7Fu];
                const uint8_t curS2 = salt[(j + i) & 0x7Fu];
                const uint8_t curK = out.table[i * 256 + j];
                const uint8_t sxk = static_cast<uint8_t>(curS ^ curK);
                const size_t round = static_cast<size_t>((uint32_t(curS2) | (uint32_t(curS) << 8)) % modFactor);
                uint8_t newK = sxk;
                bool skip = false;
                switch (round) {
                case 1: if ((curS2 % 0xBu) == 0) newK = curK; break;
                case 2: if ((curS % 0x1Du) == 0) newK = static_cast<uint8_t>(~sxk); break;
                case 3: if (((round + j) % 0x25u) == 0) newK = static_cast<uint8_t>(curS2 ^ sxk); break;
                case 4: if (((uint32_t(curS) + uint32_t(curS2)) % 97u) == 0) newK = static_cast<uint8_t>(curS + sxk); break;
                case 5: if (((j * round) % 0x7Bu) == 0) newK = static_cast<uint8_t>(sxk ^ uint8_t(t)); break;
                case 6: if (curS == 0xFFu && curS2 == 0) { newK = 0; skip = true; } break;
                case 7: if (lateRounds && (((round + j) % 0x33u) == 0 || cv >= 0x3FCu)) newK ^= curS; break;
                case 8: if (lateRounds && ((curS % 0x1Du) == 0 || cv >= 0x3FCu)) newK ^= curS; break;
                default: break;
                }
                if (((j + i) % (size_t(curS % 5u) + 1u)) == 0) {
                    newK ^= static_cast<uint8_t>(t);
                } else if (skip) {
                    newK = static_cast<uint8_t>(~sxk);
                }
                out.table[i * 256 + j] = newK;
                t += int32_t(i);
            }
        }
    }
    return true;
}

void wolfCryptHeaderAddresses(uint8_t header[64], const uint8_t pwd[15], uint16_t cv)
{
    auto xorWord = [&](size_t idx, uint32_t v) {
        const size_t o = idx * 2;
        const uint16_t w = static_cast<uint16_t>(readU16LE(header + o) ^ (v & 0xFFFFu));
        writeU16LE(header + o, w);
    };
    if (isWolfV35(cv)) {
        const uint32_t seed = 0xCu + uint32_t(pwd[9]) * uint32_t(pwd[10]) + uint32_t(pwd[3]);
        MsvcLcg rng(seed);
        for (int g = 0; g < 2; ++g) {
            for (int j = 3; j >= 0; --j) {
                xorWord(size_t(4 + g * 4 + j), rng.next());
            }
        }
        const uint64_t r0 = uint64_t(rng.next()) << 17;
        const uint64_t r1 = uint64_t(rng.next()) << 31;
        const uint32_t v0 = static_cast<uint32_t>(r0) | static_cast<uint32_t>(r1) | rng.next();
        const uint32_t v1 = static_cast<uint32_t>((r0 >> 32) | (r1 >> 32));
        writeU32LE(header + 24, readU32LE(header + 24) ^ v0);
        writeU32LE(header + 28, readU32LE(header + 28) ^ v1);
        for (int j = 3; j >= 0; --j) {
            xorWord(size_t(16 + j), rng.next());
        }
    } else {
        const uint32_t seed = uint32_t(pwd[0]) + uint32_t(pwd[7]) * uint32_t(pwd[12]);
        MsvcLcg rng(seed);
        for (int g = 0; g < 4; ++g) {
            for (int j = 3; j >= 0; --j) {
                xorWord(size_t(4 + g * 4 + j), rng.next());
            }
        }
    }
}

WolfAesCtr initWolfAes(const uint8_t pwd[15], uint16_t cv)
{
    std::array<uint8_t, 16> key{};
    std::array<uint8_t, 16> iv{};
    if (isWolfV35(cv)) {
        for (size_t i = 0; i < 15; ++i) {
            const uint32_t iu = static_cast<uint32_t>(i);
            const size_t idxKey = size_t(((iu * 7u) ^ (3u * uint32_t(pwd[i]))) % 15u);
            const size_t idxIv = size_t(((iu * 0xBu) ^ (5u * uint32_t(pwd[(i + 3) % 15]))) % 15u);
            key[i] ^= static_cast<uint8_t>((iu + (uint32_t(pwd[idxKey]) << (i % 3))) % 0xFBu);
            iv[i] ^= static_cast<uint8_t>(((uint32_t(pwd[idxIv]) >> (i % 2)) + (iu * iu)) % 0xF6u);
            key[15] ^= static_cast<uint8_t>((7u * (uint32_t(pwd[i]) + (iu + 1u))) % 0xFDu);
            const uint16_t diff = static_cast<uint16_t>(uint32_t(pwd[i]) - (iu * 2u));
            iv[15] ^= static_cast<uint8_t>((11u * uint32_t(diff)) % 0x100u);
        }
    } else {
        for (size_t i = 0; i < 15; ++i) {
            const uint32_t iu = static_cast<uint32_t>(i);
            key[i] ^= static_cast<uint8_t>(uint32_t(pwd[(i * 7) % 15]) + iu * iu);
            iv[i] ^= static_cast<uint8_t>(uint32_t(pwd[(i * 11) % 15]) - iu * iu);
            key[15] ^= static_cast<uint8_t>(uint32_t(pwd[i]) + iu * 3u);
            iv[15] ^= static_cast<uint8_t>(uint32_t(pwd[i]) + iu * 5u);
        }
    }
    WolfAesCtr ctr;
    ctr.initWolf(key, iv);
    return ctr;
}

void WolfFileLayers::apply(uint64_t offset, uint8_t *buf, size_t len) const
{
    if (!enabled || len == 0) return;
    const uint64_t end = offset + len;
    auto overlap = [&](uint64_t b0, uint64_t b1, uint64_t &a, uint64_t &b) -> bool {
        a = std::max(offset, b0);
        b = std::min(end, b1);
        return a < b;
    };
    uint64_t a = 0, b = 0;
    if (overlap(kV8HeaderLen, wholeEnd, a, b)) {
        whole.xorAt(a, buf + (a - offset), static_cast<size_t>(b - a));
    }
    const auto bodyCtr = aes.counterAfter(0);
    if (overlap(kV8HeaderLen, bodyEnd, a, b)) {
        aes.xorAt(bodyCtr, a - kV8HeaderLen, buf + (a - offset), static_cast<size_t>(b - a));
    }
    const auto tablesCtr = aes.counterAfter(bodyEnd - kV8HeaderLen);
    if (overlap(tablesStart, fileSize, a, b)) {
        aes.xorAt(tablesCtr, a - tablesStart, buf + (a - offset), static_cast<size_t>(b - a));
    }
}

uint32_t crc32Strided(const uint8_t *data, size_t len, size_t start, size_t step)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = start; i < len; i += step) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

std::array<uint8_t, 7> deriveV8Key(const uint8_t *src, size_t len)
{
    std::vector<uint8_t> buf(src, src + len);
    if (buf.size() < 4) {
        static constexpr char kDef[] = "DXBDXARC";
        buf.insert(buf.end(), kDef, kDef + 8);
    }
    const uint32_t c0 = crc32Strided(buf.data(), buf.size(), 0, 2);
    const uint32_t c1 = crc32Strided(buf.data(), buf.size(), 1, 2);
    return {
        static_cast<uint8_t>(c0 & 0xFFu),
        static_cast<uint8_t>((c0 >> 8) & 0xFFu),
        static_cast<uint8_t>((c0 >> 16) & 0xFFu),
        static_cast<uint8_t>((c0 >> 24) & 0xFFu),
        static_cast<uint8_t>(c1 & 0xFFu),
        static_cast<uint8_t>((c1 >> 8) & 0xFFu),
        static_cast<uint8_t>((c1 >> 16) & 0xFFu),
    };
}

std::array<uint8_t, 7> deriveV8FileKey(const std::vector<uint8_t> &keyStr,
                                       const std::vector<std::string> &upperChain)
{
    std::vector<uint8_t> combined = keyStr;
    for (const std::string &part : upperChain) {
        combined.insert(combined.end(), part.begin(), part.end());
        if (combined.size() >= kV8FileKeyMax) {
            combined.resize(kV8FileKeyMax);
            break;
        }
    }
    return deriveV8Key(combined.data(), combined.size());
}

std::array<uint8_t, 12> deriveLegacyKey(const uint8_t *src, size_t len)
{
    std::array<uint8_t, 12> k{};
    k.fill(0xAAu);
    if (src && len > 0) {
        for (size_t i = 0; i < 12; ++i) k[i] = src[i % len];
    }
    k[0] = static_cast<uint8_t>(~k[0]);
    k[1] = rol8(k[1], 4);
    k[2] ^= 0x8Au;
    k[3] = static_cast<uint8_t>(~rol8(k[3], 4));
    k[4] = static_cast<uint8_t>(~k[4]);
    k[5] ^= 0xACu;
    k[6] = static_cast<uint8_t>(~k[6]);
    k[7] = static_cast<uint8_t>(~ror8(k[7], 3));
    k[8] = ror8(k[8], 5);
    k[9] ^= 0x7Fu;
    k[10] = static_cast<uint8_t>(rol8(k[10], 4) ^ 0xD6u);
    k[11] ^= 0xCCu;
    return k;
}

void xorCycle(uint8_t *data, size_t len, const uint8_t *key, size_t keyLen, uint64_t position)
{
    if (!key || keyLen == 0 || len == 0) return;
    size_t j = static_cast<size_t>(position % keyLen);
    for (size_t i = 0; i < len; ++i) {
        data[i] ^= key[j];
        if (++j == keyLen) j = 0;
    }
}

namespace {
struct MsbBitReader {
    const uint8_t *data = nullptr;
    size_t size = 0;
    size_t bytePos = 0;
    uint8_t bitPos = 0;

    bool readBits(uint32_t n, uint64_t &out)
    {
        if (n > 64) return false;
        uint64_t acc = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (bytePos >= size) return false;
            const uint8_t b = data[bytePos];
            acc = (acc << 1) | uint64_t((b >> (7u - bitPos)) & 1u);
            if (++bitPos == 8u) {
                bitPos = 0;
                ++bytePos;
            }
        }
        out = acc;
        return true;
    }

    size_t consumedBytes() const { return bytePos + (bitPos != 0 ? 1u : 0u); }
};

struct HuffmanHeader {
    uint64_t originalSize = 0;
    std::array<uint16_t, 256> weights{};
    size_t bodyStart = 0;
};

bool parseHuffmanHeader(const uint8_t *data, size_t size, HuffmanHeader &out)
{
    MsbBitReader r{data, size, 0, 0};
    uint64_t wOrig = 0, wComp = 0, dummyComp = 0;
    if (!r.readBits(6, wOrig)) return false;
    if (!r.readBits(static_cast<uint32_t>(wOrig + 1), out.originalSize)) return false;
    if (!r.readBits(6, wComp)) return false;
    if (!r.readBits(static_cast<uint32_t>(wComp + 1), dummyComp)) return false;

    for (int i = 0; i < 256; ++i) {
        uint64_t halfW = 0, signBit = 0, delta = 0;
        if (!r.readBits(3, halfW)) return false;
        if (!r.readBits(1, signBit)) return false;
        const uint32_t nbits = static_cast<uint32_t>((halfW + 1) * 2);
        if (!r.readBits(nbits, delta)) return false;
        const uint16_t d16 = static_cast<uint16_t>(delta);
        if (i == 0) {
            out.weights[0] = d16;
        } else if (signBit == 1) {
            out.weights[i] = static_cast<uint16_t>(out.weights[i - 1] - d16);
        } else {
            out.weights[i] = static_cast<uint16_t>(out.weights[i - 1] + d16);
        }
    }
    out.bodyStart = r.consumedBytes();
    return out.bodyStart <= size;
}


} // namespace

bool decodeHuffman(const uint8_t *data, size_t size, uint64_t expectedSize, uint64_t maxAllowed, std::vector<uint8_t> &out)
{
    out.clear();
    HuffmanHeader hdr;
    if (!parseHuffmanHeader(data, size, hdr)) return false;
    if (expectedSize != kNone64 && hdr.originalSize != expectedSize) return false;
    if (hdr.originalSize > maxAllowed) return false;
    const size_t bodyLen = size - hdr.bodyStart;
    if (hdr.originalSize > uint64_t(bodyLen) * 8ULL) return false;

    // Rebuild exact 511-node Huffman tree (256 leaves + 255 merges in ascending index order)
    std::array<uint64_t, 511> nodeWeight{};
    std::array<std::array<uint16_t, 2>, 255> children{};
    std::vector<uint16_t> freeNodes;
    freeNodes.reserve(256);
    for (uint16_t i = 0; i < 256; ++i) {
        nodeWeight[i] = hdr.weights[i];
        freeNodes.push_back(i);
    }
    for (uint16_t internalIdx = 0; internalIdx < 255; ++internalIdx) {
        int m1 = -1, m2 = -1;
        for (uint16_t n : freeNodes) {
            if (m1 < 0 || nodeWeight[n] < nodeWeight[m1]) {
                m2 = m1;
                m1 = n;
            } else if (m2 < 0 || nodeWeight[n] < nodeWeight[m2]) {
                m2 = n;
            }
        }
        if (m1 < 0 || m2 < 0) return false;
        freeNodes.erase(std::remove_if(freeNodes.begin(), freeNodes.end(),
                                       [m1, m2](uint16_t n) { return n == m1 || n == m2; }),
                        freeNodes.end());
        const uint16_t newNode = static_cast<uint16_t>(256u + internalIdx);
        nodeWeight[newNode] = nodeWeight[m1] + nodeWeight[m2];
        children[internalIdx] = {static_cast<uint16_t>(m1), static_cast<uint16_t>(m2)};
        freeNodes.push_back(newNode);
    }

    out.resize(static_cast<size_t>(hdr.originalSize));
    const uint8_t *body = data + hdr.bodyStart;
    size_t bytePos = 0;
    uint8_t bitPos = 0;
    for (size_t i = 0; i < out.size(); ++i) {
        uint16_t node = 510u; // root
        while (node >= 256u) {
            if (bytePos >= bodyLen) return false;
            const uint8_t dir = static_cast<uint8_t>((body[bytePos] >> bitPos) & 1u);
            if (++bitPos == 8u) {
                bitPos = 0;
                ++bytePos;
            }
            node = children[node - 256u][dir];
        }
        out[i] = static_cast<uint8_t>(node);
    }
    return true;
}

bool decodeLzss(const uint8_t *src, size_t size, uint64_t expectedSize, uint64_t maxAllowed, std::vector<uint8_t> &out)
{
    out.clear();
    if (size < 9) return false;
    const uint32_t destLen = readU32LE(src);
    const uint32_t streamLen = readU32LE(src + 4);
    if (expectedSize != kNone64 && uint64_t(destLen) != expectedSize) return false;
    if (uint64_t(destLen) > maxAllowed) return false;
    if (streamLen < 9u || streamLen > size) return false;
    if (uint64_t(destLen) > uint64_t(streamLen) * 2100ULL + 64ULL) return false;

    const uint8_t marker = src[8];
    out.reserve(destLen);
    size_t i = 9;
    while (i < streamLen) {
        const uint8_t b = src[i++];
        if (b != marker) {
            if (out.size() >= destLen) return false;
            out.push_back(b);
            continue;
        }
        if (i >= streamLen) return false;
        uint8_t code = src[i++];
        if (code == marker) {
            if (out.size() >= destLen) return false;
            out.push_back(marker);
            continue;
        }
        if (code > marker) --code;
        size_t len = static_cast<size_t>(code >> 3);
        if ((code & 0x04u) != 0) {
            if (i >= streamLen) return false;
            len |= static_cast<size_t>(src[i++]) << 5;
        }
        len += 4u;
        const size_t width = static_cast<size_t>(code & 0x03u) + 1u;
        if (width == 4u || i + width > streamLen) return false;
        size_t dist = 0;
        for (size_t k = 0; k < width; ++k) {
            dist |= static_cast<size_t>(src[i++]) << (8u * k);
        }
        dist += 1u;
        if (dist > out.size()) return false;
        if (len > destLen - out.size()) return false;
        const size_t start = out.size() - dist;
        for (size_t k = 0; k < len; ++k) {
            out.push_back(out[start + k]);
        }
    }
    return out.size() == destLen;
}

// =========================================================================
// Name decoding & path safety validation
// =========================================================================

QString decodeEntryName(const uint8_t *raw, size_t len, uint32_t codePage)
{
    if (len == 0) return {};
    if (codePage == 65001u) {
        return QString::fromUtf8(reinterpret_cast<const char *>(raw), static_cast<int>(len));
    }
#ifdef _WIN32
    const UINT cp = (codePage == 936u || codePage == 932u || codePage == 949u || codePage == 950u)
        ? UINT(codePage)
        : 932u;
    const int wlen = MultiByteToWideChar(cp, 0, reinterpret_cast<const char *>(raw), static_cast<int>(len), nullptr, 0);
    if (wlen > 0) {
        QString out(wlen, Qt::Uninitialized);
        MultiByteToWideChar(cp, 0, reinterpret_cast<const char *>(raw), static_cast<int>(len),
                            reinterpret_cast<LPWSTR>(out.data()), wlen);
        return out;
    }
#endif
    return QString::fromLatin1(reinterpret_cast<const char *>(raw), static_cast<int>(len));
}

bool isSafeComponent(const QString &name)
{
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..")) return false;
    for (QChar ch : name) {
        const ushort u = ch.unicode();
        if (u < 0x20u || ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QLatin1Char(':')) {
            return false;
        }
    }
    return true;
}

} // namespace parsers::dxarchive::detail
