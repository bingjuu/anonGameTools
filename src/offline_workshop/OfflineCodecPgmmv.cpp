// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"
#include "foundation/BackupStore.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <algorithm>
#include <array>
#include <cstring>

namespace workshop::detail {
namespace {
// Codec 6: PgmmvJsonCodec (Pixel Game Maker MV — plain & Twofish-CBC enc)
// Clean-room Apache-2.0 Twofish-128 implementation (Bruce Schneier, 1998)
// =========================================================================

namespace pgmmv_crypto {

constexpr std::array<uint8_t, 16> kPgmmvIv = {
    0xA0, 0x47, 0xE9, 0x3D, 0x23, 0x0A, 0x4C, 0x62,
    0xA7, 0x44, 0xB1, 0xA4, 0xEE, 0x85, 0x7F, 0xBA
};

inline uint32_t rotl32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
inline uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

inline uint32_t readU32LE(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline void writeU32LE(uint8_t *p, uint32_t v)
{
    p[0] = uint8_t(v & 0xFFu);
    p[1] = uint8_t((v >> 8) & 0xFFu);
    p[2] = uint8_t((v >> 16) & 0xFFu);
    p[3] = uint8_t((v >> 24) & 0xFFu);
}

struct TwofishTables {
    std::array<uint8_t, 256> q0{};
    std::array<uint8_t, 256> q1{};
    std::array<uint32_t, 256> mds0{}, mds1{}, mds2{}, mds3{};

    static uint8_t gfMul(uint8_t a, uint8_t b, uint16_t mod)
    {
        uint8_t r = 0;
        for (int i = 0; i < 8; ++i) {
            if (b & 1u) r ^= a;
            const bool hi = (a & 0x80u) != 0;
            a = uint8_t(a << 1);
            if (hi) a ^= uint8_t(mod & 0xFFu);
            b >>= 1;
        }
        return r;
    }

    static std::array<uint8_t, 256> buildQ(const uint8_t t[4][16])
    {
        std::array<uint8_t, 256> out{};
        for (int x = 0; x < 256; ++x) {
            const uint8_t a0 = uint8_t(x >> 4), b0 = uint8_t(x & 0xF);
            const uint8_t a1 = a0 ^ b0;
            const uint8_t b1 = a0 ^ uint8_t((b0 >> 1) | ((b0 & 1u) << 3)) ^ uint8_t((8u * a0) & 0xFu);
            const uint8_t a2 = t[0][a1], b2 = t[1][b1];
            const uint8_t a3 = a2 ^ b2;
            const uint8_t b3 = a2 ^ uint8_t((b2 >> 1) | ((b2 & 1u) << 3)) ^ uint8_t((8u * a2) & 0xFu);
            out[size_t(x)] = uint8_t((t[3][b3] << 4) | t[2][a3]);
        }
        return out;
    }

    TwofishTables()
    {
        static constexpr uint8_t kQ0[4][16] = {
            {0x8,0x1,0x7,0xD,0x6,0xF,0x3,0x2,0x0,0xB,0x5,0x9,0xE,0xC,0xA,0x4},
            {0xE,0xC,0xB,0x8,0x1,0x2,0x3,0x5,0xF,0x4,0xA,0x6,0x7,0x0,0x9,0xD},
            {0xB,0xA,0x5,0xE,0x6,0xD,0x9,0x0,0xC,0x8,0xF,0x3,0x2,0x4,0x7,0x1},
            {0xD,0x7,0xF,0x4,0x1,0x2,0x6,0xE,0x9,0xB,0x3,0x0,0x8,0x5,0xC,0xA}
        };
        static constexpr uint8_t kQ1[4][16] = {
            {0x2,0x8,0xB,0xD,0xF,0x7,0x6,0xE,0x3,0x1,0x9,0x4,0x0,0xA,0xC,0x5},
            {0x1,0xE,0x2,0xB,0x4,0xC,0x3,0x7,0x6,0xD,0xA,0x5,0xF,0x9,0x0,0x8},
            {0x4,0xC,0x7,0x5,0x1,0x6,0x9,0xA,0x0,0xE,0xD,0x8,0x2,0xB,0x3,0xF},
            {0xB,0x9,0x5,0x1,0xC,0x3,0xD,0xE,0x6,0x4,0x7,0xF,0x2,0x0,0x8,0xA}
        };
        q0 = buildQ(kQ0);
        q1 = buildQ(kQ1);
        static constexpr uint8_t kMds[4][4] = {
            {0x01,0xEF,0x5B,0x5B},
            {0x5B,0xEF,0xEF,0x01},
            {0xEF,0x5B,0x01,0xEF},
            {0xEF,0x01,0xEF,0x5B}
        };
        for (int x = 0; x < 256; ++x) {
            auto col = [&](int j, uint8_t v) -> uint32_t {
                return uint32_t(gfMul(kMds[0][j], v, 0x169))
                     | (uint32_t(gfMul(kMds[1][j], v, 0x169)) << 8)
                     | (uint32_t(gfMul(kMds[2][j], v, 0x169)) << 16)
                     | (uint32_t(gfMul(kMds[3][j], v, 0x169)) << 24);
            };
            mds0[size_t(x)] = col(0, uint8_t(x));
            mds1[size_t(x)] = col(1, uint8_t(x));
            mds2[size_t(x)] = col(2, uint8_t(x));
            mds3[size_t(x)] = col(3, uint8_t(x));
        }
    }
};

const TwofishTables &tables()
{
    static const TwofishTables t;
    return t;
}

class Twofish128 {
public:
    explicit Twofish128(const std::array<uint8_t, 16> &key)
    {
        const auto &tb = tables();
        static constexpr uint8_t kRs[4][8] = {
            {0x01,0xA4,0x55,0x87,0x5A,0x58,0xDB,0x9E},
            {0xA4,0x56,0x82,0xF3,0x1E,0xC6,0x68,0xE5},
            {0x02,0xA1,0xFC,0xC1,0x47,0xAE,0x3D,0x19},
            {0xA4,0x55,0x87,0x5A,0x58,0xDB,0x9E,0x03}
        };
        const uint32_t me[2] = {readU32LE(key.data()), readU32LE(key.data() + 8)};
        const uint32_t mo[2] = {readU32LE(key.data() + 4), readU32LE(key.data() + 12)};
        uint32_t s[2] = {};
        for (int i = 0; i < 2; ++i) {
            uint32_t w = 0;
            for (int r = 0; r < 4; ++r) {
                uint8_t v = 0;
                for (int c = 0; c < 8; ++c) v ^= TwofishTables::gfMul(kRs[r][c], key[size_t(8 * i + c)], 0x14D);
                w |= (uint32_t(v) << (8 * r));
            }
            s[1 - i] = w;
        }
        auto hFunc = [&](uint32_t x, const uint32_t l[2]) -> uint32_t {
            uint8_t y0 = tb.q0[x & 0xFFu];
            uint8_t y1 = tb.q1[(x >> 8) & 0xFFu];
            uint8_t y2 = tb.q0[(x >> 16) & 0xFFu];
            uint8_t y3 = tb.q1[(x >> 24) & 0xFFu];
            y0 = tb.q0[y0 ^ (l[1] & 0xFFu)];
            y1 = tb.q0[y1 ^ ((l[1] >> 8) & 0xFFu)];
            y2 = tb.q1[y2 ^ ((l[1] >> 16) & 0xFFu)];
            y3 = tb.q1[y3 ^ ((l[1] >> 24) & 0xFFu)];
            y0 = tb.q1[y0 ^ (l[0] & 0xFFu)];
            y1 = tb.q0[y1 ^ ((l[0] >> 8) & 0xFFu)];
            y2 = tb.q1[y2 ^ ((l[0] >> 16) & 0xFFu)];
            y3 = tb.q0[y3 ^ ((l[0] >> 24) & 0xFFu)];
            return tb.mds0[y0] ^ tb.mds1[y1] ^ tb.mds2[y2] ^ tb.mds3[y3];
        };
        constexpr uint32_t kRho = 0x01010101u;
        for (uint32_t i = 0; i < 20; ++i) {
            const uint32_t a = hFunc(2u * i * kRho, me);
            const uint32_t b = rotl32(hFunc((2u * i + 1u) * kRho, mo), 8);
            m_k[2 * i] = a + b;
            m_k[2 * i + 1] = rotl32(a + 2u * b, 9);
        }
        // Precompute full 4x256 S-box tables for fast C++ encryption/decryption (~10ms for 14MB!)
        for (uint32_t x = 0; x < 256; ++x) {
            const uint8_t b0 = tb.q1[tb.q0[tb.q0[x] ^ (s[1] & 0xFFu)] ^ (s[0] & 0xFFu)];
            const uint8_t b1 = tb.q0[tb.q0[tb.q1[x] ^ ((s[1] >> 8) & 0xFFu)] ^ ((s[0] >> 8) & 0xFFu)];
            const uint8_t b2 = tb.q1[tb.q1[tb.q0[x] ^ ((s[1] >> 16) & 0xFFu)] ^ ((s[0] >> 16) & 0xFFu)];
            const uint8_t b3 = tb.q0[tb.q1[tb.q1[x] ^ ((s[1] >> 24) & 0xFFu)] ^ ((s[0] >> 24) & 0xFFu)];
            m_s0[x] = tb.mds0[b0];
            m_s1[x] = tb.mds1[b1];
            m_s2[x] = tb.mds2[b2];
            m_s3[x] = tb.mds3[b3];
        }
    }

    inline uint32_t g(uint32_t x) const
    {
        return m_s0[x & 0xFFu] ^ m_s1[(x >> 8) & 0xFFu] ^ m_s2[(x >> 16) & 0xFFu] ^ m_s3[(x >> 24) & 0xFFu];
    }

    void encryptBlock(const uint8_t in[16], uint8_t out[16]) const
    {
        uint32_t r0 = readU32LE(in) ^ m_k[0];
        uint32_t r1 = readU32LE(in + 4) ^ m_k[1];
        uint32_t r2 = readU32LE(in + 8) ^ m_k[2];
        uint32_t r3 = readU32LE(in + 12) ^ m_k[3];
        for (int r = 0; r < 16; ++r) {
            const uint32_t t0 = g(r0);
            const uint32_t t1 = g(rotl32(r1, 8));
            const uint32_t f0 = t0 + t1 + m_k[2 * r + 8];
            const uint32_t f1 = t0 + 2u * t1 + m_k[2 * r + 9];
            const uint32_t n2 = rotr32(r2 ^ f0, 1);
            const uint32_t n3 = rotl32(r3, 1) ^ f1;
            r2 = r0; r3 = r1; r0 = n2; r1 = n3;
        }
        writeU32LE(out, r2 ^ m_k[4]);
        writeU32LE(out + 4, r3 ^ m_k[5]);
        writeU32LE(out + 8, r0 ^ m_k[6]);
        writeU32LE(out + 12, r1 ^ m_k[7]);
    }

    void decryptBlock(const uint8_t in[16], uint8_t out[16]) const
    {
        uint32_t r0 = readU32LE(in) ^ m_k[4];
        uint32_t r1 = readU32LE(in + 4) ^ m_k[5];
        uint32_t r2 = readU32LE(in + 8) ^ m_k[6];
        uint32_t r3 = readU32LE(in + 12) ^ m_k[7];
        for (int r = 15; r >= 0; --r) {
            const uint32_t t0 = g(r0);
            const uint32_t t1 = g(rotl32(r1, 8));
            const uint32_t f0 = t0 + t1 + m_k[2 * r + 8];
            const uint32_t f1 = t0 + 2u * t1 + m_k[2 * r + 9];
            const uint32_t o2 = rotl32(r2, 1) ^ f0;
            const uint32_t o3 = rotr32(r3 ^ f1, 1);
            r2 = r0; r3 = r1; r0 = o2; r1 = o3;
        }
        writeU32LE(out, r2 ^ m_k[0]);
        writeU32LE(out + 4, r3 ^ m_k[1]);
        writeU32LE(out + 8, r0 ^ m_k[2]);
        writeU32LE(out + 12, r1 ^ m_k[3]);
    }

private:
    uint32_t m_k[40] = {};
    uint32_t m_s0[256] = {}, m_s1[256] = {}, m_s2[256] = {}, m_s3[256] = {};
};

bool deriveBaseKeyFromInfoJson(const QString &infoJsonPath, std::array<uint8_t, 16> &outKey)
{
    QByteArray raw;
    if (!readAllBytes(infoJsonPath, raw)) return false;
    const QByteArray clean = stripUtf8Bom(raw);
    const Json info = Json::parse(clean.constData(), clean.constData() + clean.size(), nullptr, false);
    if (info.is_discarded() || !info.is_object() || !info.contains("key") || !info["key"].is_string()) return false;
    const QByteArray decoded = QByteArray::fromBase64(QByteArray::fromStdString(info["key"].get<std::string>()));
    if (decoded.size() != 16) return false;

    uint32_t w[4];
    for (int i = 0; i < 4; ++i) w[i] = readU32LE(reinterpret_cast<const uint8_t *>(decoded.constData() + i * 4));
    for (int r = 0; r < 8; ++r) {
        w[2] = rotl32(w[2], 1);
        w[3] = rotr32(w[3], 1);
        w[0] = rotl32(w[0], 1);
        w[1] = rotr32(w[1], 1);
    }
    std::swap(w[0], w[2]);
    std::swap(w[1], w[3]);

    uint8_t tmp[16];
    for (int i = 0; i < 4; ++i) writeU32LE(tmp + i * 4, w[i]);
    for (size_t i = 0; i < 16; ++i) outKey[i] = tmp[i] ^ kPgmmvIv[i];
    return true;
}

std::array<uint8_t, 16> mixLengthIntoKey(const std::array<uint8_t, 16> &baseKey, uint64_t plainLen)
{
    std::array<uint8_t, 16> k = baseKey;
    size_t i = 0;
    uint64_t h = plainLen;
    while (h > 0 && i < 16) {
        const uint8_t t = uint8_t((h ^ k[i]) & 0xFFu);
        k[i] = (t < 1u) ? 1u : t;
        h >>= 8;
        ++i;
    }
    return k;
}

bool decryptEncPayload(const QByteArray &encBytes, const std::array<uint8_t, 16> &baseKey, QByteArray &outPlain)
{
    if (encBytes.size() < 20 || std::memcmp(encBytes.constData(), "enc", 3) != 0) return false;
    const uint8_t padLen = uint8_t(encBytes[3]);
    const size_t bodyLen = size_t(encBytes.size() - 4);
    if ((bodyLen % 16) != 0 || padLen >= 16 || bodyLen < padLen) return false;
    const uint64_t plainLen = uint64_t(bodyLen - padLen);
    const Twofish128 tf(mixLengthIntoKey(baseKey, plainLen));

    outPlain.resize(int(bodyLen));
    std::array<uint8_t, 16> xora = kPgmmvIv;
    const uint8_t *src = reinterpret_cast<const uint8_t *>(encBytes.constData() + 4);
    uint8_t *dst = reinterpret_cast<uint8_t *>(outPlain.data());
    for (size_t off = 0; off < bodyLen; off += 16) {
        uint8_t pt[16];
        tf.decryptBlock(src + off, pt);
        for (size_t j = 0; j < 16; ++j) dst[off + j] = pt[j] ^ xora[j];
        std::memcpy(xora.data(), src + off, 16);
    }
    outPlain.truncate(int(plainLen));
    return true;
}

QByteArray encryptEncPayload(const QByteArray &plainBytes, const std::array<uint8_t, 16> &baseKey)
{
    const uint64_t plainLen = uint64_t(plainBytes.size());
    const uint8_t padLen = uint8_t((16u - (plainLen % 16u)) % 16u);
    const size_t bodyLen = size_t(plainLen + padLen);
    const Twofish128 tf(mixLengthIntoKey(baseKey, plainLen));

    QByteArray out(int(4 + bodyLen), '\0');
    out[0] = 'e'; out[1] = 'n'; out[2] = 'c'; out[3] = char(padLen);

    std::array<uint8_t, 16> prev = kPgmmvIv;
    uint8_t *dst = reinterpret_cast<uint8_t *>(out.data() + 4);
    for (size_t off = 0; off < bodyLen; off += 16) {
        uint8_t blk[16] = {};
        for (size_t j = 0; j < 16; ++j) {
            const uint8_t p = (off + j < size_t(plainLen)) ? uint8_t(plainBytes[int(off + j)]) : 0u;
            blk[j] = p ^ prev[j];
        }
        tf.encryptBlock(blk, dst + off);
        std::memcpy(prev.data(), dst + off, 16);
    }
    return out;
}

} // namespace pgmmv_crypto

class PgmmvJsonCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("pgmmv-json"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("Pixel Game Maker MV (project.json)") : QStringLiteral("Pixel Game Maker MV (project.json)");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        return matchesOfflineCodec(profile, codecId())
               && QFileInfo::exists(QDir(profile.gameDir).filePath(QStringLiteral("Resources/data/project.json")));
    }

    bool extract(const engine::EngineProfile &profile,
                 ExtractionResult &out,
                 const std::atomic<bool> &cancelFlag,
                 QString *errorOut) const override
    {
        QElapsedTimer timer;
        timer.start();
        out = ExtractionResult{};
        out.codecId = codecId();
        out.supportsDirectApply = true;

        if (cancelFlag.load()) { if (errorOut) *errorOut = QStringLiteral("Cancelled"); return false; }

        OJson doc;
        bool wasEncrypted = false;
        std::array<uint8_t, 16> baseKey{};
        if (!loadProjectJson(profile.gameDir, doc, wasEncrypted, baseKey, errorOut)) {
            return false;
        }

        EntryCollector collector(out);
        const QString relPath = QStringLiteral("Resources/data/project.json");
        int replaced = 0, skipped = 0;
        processPgmmvDoc(doc, relPath, &collector, nullptr, replaced, skipped);
        out.elapsedMs = timer.elapsed();
        return true;
    }

    bool apply(const engine::EngineProfile &profile,
               const MToolDictionary &dict,
               ApplyReport &outReport,
               const std::atomic<bool> &cancelFlag,
               QString *errorOut) const override
    {
        outReport = ApplyReport{};
        if (cancelFlag.load()) {
            outReport.error = QStringLiteral("Cancelled");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        OJson doc;
        bool wasEncrypted = false;
        std::array<uint8_t, 16> baseKey{};
        QString err;
        if (!loadProjectJson(profile.gameDir, doc, wasEncrypted, baseKey, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        const QString relPath = QStringLiteral("Resources/data/project.json");
        int replaced = 0, skipped = 0;
        processPgmmvDoc(doc, relPath, nullptr, &dict, replaced, skipped);
        outReport.entriesSkipped = skipped;
        if (replaced == 0) return true;

        const QString projPath = QDir(profile.gameDir).filePath(relPath);
        if (!agt::backup::backupPaths(profile.gameDir, {projPath}, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        const std::string dumped = doc.dump();
        QByteArray outBytes(dumped.data(), int(dumped.size()));
        if (wasEncrypted) {
            outBytes = pgmmv_crypto::encryptEncPayload(outBytes, baseKey);
        }
        if (!writeAtomicBytes(projPath, outBytes, &err)) {
            agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
        outReport.filesModified = 1;
        outReport.entriesReplaced = replaced;
        return true;
    }

private:
    static bool loadProjectJson(const QString &gameDir,
                                OJson &outDoc,
                                bool &wasEncrypted,
                                std::array<uint8_t, 16> &baseKey,
                                QString *errorOut)
    {
        const QDir root(gameDir);
        const QString projPath = root.filePath(QStringLiteral("Resources/data/project.json"));
        QByteArray raw;
        if (!readAllBytes(projPath, raw, errorOut)) return false;

        QByteArray jsonBytes;
        if (raw.size() >= 20 && std::memcmp(raw.constData(), "enc", 3) == 0) {
            wasEncrypted = true;
            const QString infoPath = root.filePath(QStringLiteral("Resources/data/info.json"));
            if (!pgmmv_crypto::deriveBaseKeyFromInfoJson(infoPath, baseKey)
                || !pgmmv_crypto::decryptEncPayload(raw, baseKey, jsonBytes)) {
                if (errorOut) *errorOut = QStringLiteral("Failed to decrypt PGMMV Resources/data/project.json using info.json");
                return false;
            }
        } else {
            wasEncrypted = false;
            jsonBytes = stripUtf8Bom(raw);
        }

        outDoc = OJson::parse(jsonBytes.constData(), jsonBytes.constData() + jsonBytes.size(), nullptr, false);
        if (outDoc.is_discarded() || !outDoc.is_object()) {
            if (errorOut) *errorOut = QStringLiteral("Malformed PGMMV project.json");
            return false;
        }
        return true;
    }

    static void visitPgmmvString(OJson &node,
                                 const QString &ctxKey,
                                 const QString &category,
                                 const QString &relPath,
                                 EntryCollector *collector,
                                 const MToolDictionary *dict,
                                 int &replaced,
                                 int &skipped)
    {
        if (!node.is_string()) return;
        const QString src = toQString(node.get_ref<const std::string &>());
        if (!hasTranslatableContent(src)) return;
        if (collector) collector->add(src, ctxKey, category, relPath);
        if (dict) {
            QString tr;
            if (dict->lookup(src, tr) && !tr.isEmpty() && tr != src) {
                node = toStdUtf8(tr);
                ++replaced;
            } else {
                ++skipped;
            }
        }
    }

    // Recursively visits textList (handles both flat items and nested PGMMV folder groups)
    static void visitTextListNode(OJson &arr,
                                  const QString &prefix,
                                  const QString &relPath,
                                  EntryCollector *collector,
                                  const MToolDictionary *dict,
                                  int &replaced,
                                  int &skipped,
                                  int depth = 0)
    {
        if (depth > 24 || !arr.is_array()) return;
        for (size_t i = 0; i < arr.size(); ++i) {
            if (!arr[i].is_object()) continue;
            OJson &item = arr[i];
            const QString idTag = (item.contains("id") && item["id"].is_number_integer())
                ? QString::number(item["id"].get<int64_t>())
                : QString::number(i);
            const QString itemPrefix = QStringLiteral("%1[%2]").arg(prefix, idTag);

            if (item.contains("text")) {
                if (item["text"].is_string()) {
                    visitPgmmvString(item["text"], itemPrefix + QStringLiteral(".text"), QStringLiteral("dialogue"),
                                     relPath, collector, dict, replaced, skipped);
                } else if (item["text"].is_object()) {
                    for (auto it = item["text"].begin(); it != item["text"].end(); ++it) {
                        visitPgmmvString(it.value(), itemPrefix + QStringLiteral(".text.") + toQString(it.key()),
                                         QStringLiteral("dialogue"), relPath, collector, dict, replaced, skipped);
                    }
                }
            }
            if (item.contains("localeText") && item["localeText"].is_object()) {
                for (auto it = item["localeText"].begin(); it != item["localeText"].end(); ++it) {
                    visitPgmmvString(it.value(), itemPrefix + QStringLiteral(".localeText.") + toQString(it.key()),
                                     QStringLiteral("dialogue"), relPath, collector, dict, replaced, skipped);
                }
            }
            if (item.contains("children") && item["children"].is_array()) {
                visitTextListNode(item["children"], itemPrefix + QStringLiteral(".children"),
                                  relPath, collector, dict, replaced, skipped, depth + 1);
            }
        }
    }

    static bool isShowMessageAction(const OJson &obj)
    {
        for (const char *k : {"pluginName", "commandName", "actionName", "type"}) {
            const auto it = obj.find(k);
            if (it != obj.end() && it->is_string()) {
                const QString s = toQString(it->get_ref<const std::string &>()).toLower();
                if (s.contains(QStringLiteral("showmessage"))
                    || s.contains(QStringLiteral("displaytext"))
                    || s.contains(QStringLiteral("showtext"))
                    || s.contains(QStringLiteral("show_message"))) {
                    return true;
                }
            }
        }
        return false;
    }

    // Strictly traverses objectList action commands ONLY for ShowMessage plugin text fields
    static void visitShowMessageActions(OJson &node,
                                        const QString &prefix,
                                        const QString &relPath,
                                        EntryCollector *collector,
                                        const MToolDictionary *dict,
                                        int &replaced,
                                        int &skipped,
                                        int depth = 0)
    {
        if (depth > 20) return;
        if (node.is_array()) {
            for (size_t i = 0; i < node.size(); ++i) {
                visitShowMessageActions(node[i], QStringLiteral("%1[%2]").arg(prefix).arg(i),
                                        relPath, collector, dict, replaced, skipped, depth + 1);
            }
            return;
        }
        if (!node.is_object()) return;

        if (isShowMessageAction(node)) {
            for (const char *paramKey : {"parameters", "parameter", "pluginParameter"}) {
                auto pit = node.find(paramKey);
                if (pit != node.end() && pit->is_object()) {
                    for (const char *tk : {"text", "message", "showText"}) {
                        auto tit = pit->find(tk);
                        if (tit != pit->end() && tit->is_string()) {
                            visitPgmmvString(*tit, QStringLiteral("%1.%2.%3").arg(prefix, QLatin1String(paramKey), QLatin1String(tk)),
                                             QStringLiteral("dialogue"), relPath, collector, dict, replaced, skipped);
                        }
                    }
                }
            }
            return;
        }

        // Only descend into known PGMMV structural containers — NEVER into resource/variable/switch/ID nodes
        static constexpr const char *kActionContainers[] = {
            "children", "objectActionProgram", "actionList", "runtimeActionList",
            "commonActionList", "objectCommandList", "commandList", "actions"
        };
        for (const char *ck : kActionContainers) {
            auto it = node.find(ck);
            if (it != node.end() && (it->is_array() || it->is_object())) {
                visitShowMessageActions(*it, QStringLiteral("%1.%2").arg(prefix, QLatin1String(ck)),
                                        relPath, collector, dict, replaced, skipped, depth + 1);
            }
        }
    }

    static void processPgmmvDoc(OJson &doc,
                                const QString &relPath,
                                EntryCollector *collector,
                                const MToolDictionary *dict,
                                int &replaced,
                                int &skipped)
    {
        if (doc.contains("textList") && doc["textList"].is_array()) {
            visitTextListNode(doc["textList"], QStringLiteral("textList"), relPath, collector, dict, replaced, skipped);
        }
        if (doc.contains("objectList") && doc["objectList"].is_array()) {
            visitShowMessageActions(doc["objectList"], QStringLiteral("objectList"), relPath, collector, dict, replaced, skipped);
        }
    }
};


} // namespace

const IOfflineTextCodec *pgmmvJsonCodec()
{
    static const PgmmvJsonCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
