#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "parsers/DxArchive.h"

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace parsers::dxarchive::detail {

constexpr uint16_t kDxaMagic = 0x5844u; // "DX" LE
constexpr uint64_t kNone64 = std::numeric_limits<uint64_t>::max();
constexpr uint64_t kAttrDirectory = 0x10ULL;
constexpr uint32_t kFlagNoKey = 0x1u;
constexpr uint32_t kFlagNoHeadPress = 0x2u;
constexpr uint64_t kV8HeaderLen = 64ULL;
constexpr uint64_t kV6HeaderLen = 48ULL;
constexpr uint64_t kV5HeaderLen = 28ULL;
constexpr uint64_t kMinNewCryptSize = kV8HeaderLen + 0x400ULL;
constexpr size_t kV8KeyStringMax = 63;
constexpr size_t kV8FileKeyMax = 2040;
constexpr uint64_t kMaxHeaderTableBytes = 64ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxFileOutputBytes = 128ULL * 1024ULL * 1024ULL;
constexpr int kMaxDirDepth = 128;
constexpr size_t kMaxEntries = 500000;

inline uint16_t readU16LE(const uint8_t *p)
{
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readU32LE(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0])
        | (static_cast<uint32_t>(p[1]) << 8)
        | (static_cast<uint32_t>(p[2]) << 16)
        | (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t readU64LE(const uint8_t *p)
{
    return static_cast<uint64_t>(readU32LE(p)) | (static_cast<uint64_t>(readU32LE(p + 4)) << 32);
}

inline void writeU16LE(uint8_t *p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void writeU32LE(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline uint8_t rol8(uint8_t x, int r) { return static_cast<uint8_t>((x << r) | (x >> (8 - r))); }
inline uint8_t ror8(uint8_t x, int r) { return static_cast<uint8_t>((x >> r) | (x << (8 - r))); }


struct Xorshift32 {
    uint32_t state = 1;
    explicit Xorshift32(uint32_t s);
    uint32_t next();
};

struct WolfAesCtr {
    std::array<uint8_t, 176> roundKeys{};
    std::array<uint8_t, 16> baseIv{};

    void initWolf(const std::array<uint8_t, 16> &key, const std::array<uint8_t, 16> &iv);
    void encryptBlock(uint8_t s[16]) const;
    static std::array<uint8_t, 16> addCounterBE(const std::array<uint8_t, 16> &iv, uint64_t delta);
    std::array<uint8_t, 16> counterAfter(uint64_t priorBytes) const;
    void xorAt(const std::array<uint8_t, 16> &regionCounter, uint64_t offset, uint8_t *data, size_t len) const;
};

struct WolfXorTable {
    std::array<uint8_t, 768> table{};
    bool v35 = false;

    void xorAt(uint64_t position, uint8_t *data, size_t len) const;
};

inline bool isWolfV35(uint16_t cv) { return (cv >= 0x15Eu && cv < 0x3E8u) || cv >= 0x3FCu; }
inline bool isWolfNewCrypt(uint16_t cv) { return (cv >= 331u && cv < 1000u) || cv >= 1010u; }

bool buildWolfXorTable(uint16_t cv, const uint8_t pwd[15], bool wholeFile, const std::vector<uint8_t> &saltSrc, WolfXorTable &out);
void wolfCryptHeaderAddresses(uint8_t header[64], const uint8_t pwd[15], uint16_t cv);
WolfAesCtr initWolfAes(const uint8_t pwd[15], uint16_t cv);

struct WolfFileLayers {
    bool enabled = false;
    WolfXorTable whole;
    uint64_t wholeEnd = 0;
    WolfAesCtr aes;
    uint64_t bodyEnd = 0;
    uint64_t tablesStart = 0;
    uint64_t fileSize = 0;

    void apply(uint64_t offset, uint8_t *buf, size_t len) const;
};

std::array<uint8_t, 7> deriveV8Key(const uint8_t *src, size_t len);
std::array<uint8_t, 7> deriveV8FileKey(const std::vector<uint8_t> &keyStr, const std::vector<std::string> &upperChain);
std::array<uint8_t, 12> deriveLegacyKey(const uint8_t *src, size_t len);
void xorCycle(uint8_t *data, size_t len, const uint8_t *key, size_t keyLen, uint64_t position);

bool decodeHuffman(const uint8_t *data, size_t size, uint64_t expectedSize, uint64_t maxAllowed, std::vector<uint8_t> &out);
bool decodeLzss(const uint8_t *src, size_t srcLen, uint64_t expectedSize, uint64_t maxAllowed, std::vector<uint8_t> &out);

QString decodeEntryName(const uint8_t *raw, size_t len, uint32_t codePage);
bool isSafeComponent(const QString &name);

} // namespace parsers::dxarchive::detail
