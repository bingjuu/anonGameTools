// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/UnrealPakLocresInternal.h"

#include <QHash>

#include <array>
#include <cstring>

namespace parsers::unreal {
using detail::ByteReader;
using detail::appendFString;
using detail::appendI32LE;
using detail::appendI64LE;
using detail::appendU32LE;

namespace {

constexpr uint8_t kLocResMagic[16] = {
    0x0E, 0x14, 0x74, 0x75, 0x67, 0x4A, 0x03, 0xFC,
    0x4A, 0x15, 0x90, 0x9D, 0xC3, 0x37, 0x7F, 0x1B
};

const std::array<uint32_t, 256> &crc32Table()
{
    static const std::array<uint32_t, 256> kTable = []() {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256u; ++i) {
            uint32_t c = i;
            for (int b = 0; b < 8; ++b) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    return kTable;
}

} // namespace

uint32_t strCrc32(const QString &s)
{
    const auto &table = crc32Table();
    uint32_t crc = 0xFFFFFFFFu;
    const QChar *data = s.constData();
    const qsizetype len = s.size();
    for (qsizetype i = 0; i < len; ++i) {
        const uint16_t u = data[i].unicode();
        crc = table[(crc ^ (u & 0xFFu)) & 0xFFu] ^ (crc >> 8);
        crc = table[(crc ^ ((u >> 8) & 0xFFu)) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}


// =========================================================================
// LocRes v1 / v2 / v3 Parser & Writer
// =========================================================================

bool parseLocRes(const QByteArray &rawBytes, LocResDoc &outDoc, QString *errorOut)
{
    outDoc = LocResDoc{};
    if (rawBytes.size() < 25) {
        if (errorOut) *errorOut = QStringLiteral("LocRes buffer too small (%1 bytes)").arg(rawBytes.size());
        return false;
    }
    if (std::memcmp(rawBytes.constData(), kLocResMagic, 16) != 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid LocRes magic");
        return false;
    }

    ByteReader br(rawBytes);
    br.skip(16);

    uint8_t version = 0;
    int64_t strArrayOffset = 0;
    if (!br.readU8(version) || !br.readI64(strArrayOffset)) {
        if (errorOut) *errorOut = QStringLiteral("Truncated LocRes header");
        return false;
    }
    if (version < 1u || version > 3u) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported LocRes version: %1").arg(version);
        return false;
    }
    if (strArrayOffset < 25 || strArrayOffset >= rawBytes.size()) {
        if (errorOut) *errorOut = QStringLiteral("LocRes string array offset out of bounds");
        return false;
    }

    // 1. Read LocalizedStringArray
    ByteReader sr(rawBytes);
    if (!sr.seek(static_cast<size_t>(strArrayOffset))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to seek to LocRes string array");
        return false;
    }
    uint32_t strCount = 0;
    if (!sr.readU32(strCount) || strCount > kMaxLocResKeys) {
        if (errorOut) *errorOut = QStringLiteral("Invalid LocRes string array count: %1").arg(strCount);
        return false;
    }
    QVector<QString> stringPool;
    stringPool.reserve(static_cast<qsizetype>(strCount));
    for (uint32_t i = 0; i < strCount; ++i) {
        QString s;
        if (!sr.readFString(s, kMaxLocResStringBytes)) {
            if (errorOut) *errorOut = QStringLiteral("Corrupt FString at string pool index %1").arg(i);
            return false;
        }
        if (version >= 2u) {
            int32_t refCount = 0;
            if (!sr.readI32(refCount)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated RefCount at string pool index %1").arg(i);
                return false;
            }
        }
        stringPool.push_back(std::move(s));
    }

    // 2. Read Namespace / Key entries starting at offset 25
    if (version >= 2u) {
        uint32_t totalEntriesCount = 0;
        if (!br.readU32(totalEntriesCount) || totalEntriesCount > kMaxLocResKeys) {
            if (errorOut) *errorOut = QStringLiteral("Invalid LocRes total entries count");
            return false;
        }
    }

    uint32_t nsCount = 0;
    if (!br.readU32(nsCount) || nsCount > kMaxLocResNamespaces) {
        if (errorOut) *errorOut = QStringLiteral("Invalid LocRes namespace count: %1").arg(nsCount);
        return false;
    }

    QVector<LocResEntry> entries;
    uint64_t totalKeys = 0;

    for (uint32_t n = 0; n < nsCount; ++n) {
        uint32_t nsHash = 0;
        if (version >= 2u && !br.readU32(nsHash)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated namespace hash");
            return false;
        }
        QString ns;
        if (!br.readFString(ns, kMaxLocResStringBytes)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated namespace string");
            return false;
        }
        uint32_t keyCount = 0;
        if (!br.readU32(keyCount)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated key count for namespace %1").arg(ns);
            return false;
        }
        if (totalKeys + keyCount > kMaxLocResKeys) {
            if (errorOut) *errorOut = QStringLiteral("LocRes total key count exceeds cap");
            return false;
        }
        totalKeys += keyCount;
        entries.reserve(static_cast<qsizetype>(totalKeys));

        for (uint32_t k = 0; k < keyCount; ++k) {
            uint32_t keyHash = 0;
            if (version >= 2u && !br.readU32(keyHash)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated key hash");
                return false;
            }
            QString key;
            if (!br.readFString(key, kMaxLocResStringBytes)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated key string");
                return false;
            }
            uint32_t sourceHash = 0;
            int32_t strIndex = -1;
            if (!br.readU32(sourceHash) || !br.readI32(strIndex)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated LocRes entry hash/index");
                return false;
            }
            if (strIndex < 0 || strIndex >= stringPool.size()) {
                if (errorOut) *errorOut = QStringLiteral("LocRes string index out of range: %1").arg(strIndex);
                return false;
            }
            entries.push_back(LocResEntry{ns, key, sourceHash, stringPool[strIndex], nsHash, keyHash});
        }
    }

    outDoc.version = version;
    outDoc.entries = std::move(entries);
    return true;
}

bool serializeLocRes(const LocResDoc &doc,
                     QByteArray &outBytes,
                     QString *errorOut,
                     uint8_t targetVersion)
{
    outBytes.clear();
    const uint8_t ver = (targetVersion == 0u) ? doc.version : targetVersion;
    if (ver < 1u || ver > 3u) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported target LocRes version: %1").arg(ver);
        return false;
    }

    // Group entries by namespace preserving insertion order
    struct NsGroup {
        QString ns;
        uint32_t nsHash = 0;
        QVector<const LocResEntry *> items;
    };
    QVector<NsGroup> groups;
    QHash<QString, int> groupIdxByNs;
    for (const LocResEntry &e : doc.entries) {
        auto it = groupIdxByNs.constFind(e.ns);
        int gi = -1;
        if (it == groupIdxByNs.cend()) {
            gi = static_cast<int>(groups.size());
            groupIdxByNs.insert(e.ns, gi);
            groups.push_back(NsGroup{e.ns, e.nsHash, {}});
        } else {
            gi = it.value();
            if (groups[gi].nsHash == 0 && e.nsHash != 0) groups[gi].nsHash = e.nsHash;
        }
        groups[gi].items.push_back(&e);
    }

    // Deduplicate string pool & track RefCount
    QVector<QString> stringPool;
    QVector<int32_t> refCounts;
    QHash<QString, int32_t> poolIndexByText;
    stringPool.reserve(doc.entries.size());
    refCounts.reserve(doc.entries.size());

    auto internString = [&](const QString &text) -> int32_t {
        auto it = poolIndexByText.constFind(text);
        if (it != poolIndexByText.cend()) {
            const int32_t idx = it.value();
            ++refCounts[idx];
            return idx;
        }
        const int32_t idx = static_cast<int32_t>(stringPool.size());
        poolIndexByText.insert(text, idx);
        stringPool.push_back(text);
        refCounts.push_back(1);
        return idx;
    };

    // Header: 16B magic + 1B version + 8B placeholder offset
    outBytes.append(reinterpret_cast<const char *>(kLocResMagic), 16);
    outBytes.append(static_cast<char>(ver));
    appendI64LE(outBytes, 0); // patched after entries

    if (ver >= 2u) {
        appendU32LE(outBytes, static_cast<uint32_t>(doc.entries.size()));
    }
    appendU32LE(outBytes, static_cast<uint32_t>(groups.size()));

    for (const NsGroup &g : groups) {
        if (ver >= 2u) {
            const uint32_t nsh = (g.nsHash != 0 || g.ns.isEmpty()) ? g.nsHash : strCrc32(g.ns);
            appendU32LE(outBytes, nsh);
        }
        appendFString(outBytes, g.ns);
        appendU32LE(outBytes, static_cast<uint32_t>(g.items.size()));
        for (const LocResEntry *e : g.items) {
            if (ver >= 2u) {
                const uint32_t kh = (e->keyHash != 0 || e->key.isEmpty()) ? e->keyHash : strCrc32(e->key);
                appendU32LE(outBytes, kh);
            }
            appendFString(outBytes, e->key);
            appendU32LE(outBytes, e->sourceHash);
            appendI32LE(outBytes, internString(e->text));
        }
    }

    // Patch LocalizedStringArrayOffset at byte 17..24
    const int64_t strArrayOffset = static_cast<int64_t>(outBytes.size());
    for (int i = 0; i < 8; ++i) {
        outBytes[17 + i] = static_cast<char>((static_cast<uint64_t>(strArrayOffset) >> (i * 8)) & 0xFFu);
    }

    // Emit LocalizedStringArray
    appendU32LE(outBytes, static_cast<uint32_t>(stringPool.size()));
    for (qsizetype i = 0; i < stringPool.size(); ++i) {
        appendFString(outBytes, stringPool[i]);
        if (ver >= 2u) {
            appendI32LE(outBytes, refCounts[i]);
        }
    }

    return true;
}

} // namespace parsers::unreal
