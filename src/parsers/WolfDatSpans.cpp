// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/WolfDatInternal.h"

#include <QFileInfo>

namespace parsers::wolf {
using namespace detail;

namespace {

bool isLikelyAssetOrIdentifierPath(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return true;

    // WOLF special engine directives like <<GET_FILE_EXIST>>
    if (trimmed.startsWith(QStringLiteral("<<")) && trimmed.endsWith(QStringLiteral(">>"))) {
        return true;
    }

    const QString lower = trimmed.toLower();
    static const QStringList kAssetExts = {
        QStringLiteral(".png"), QStringLiteral(".bmp"), QStringLiteral(".jpg"), QStringLiteral(".jpeg"),
        QStringLiteral(".gif"), QStringLiteral(".webp"), QStringLiteral(".tga"),
        QStringLiteral(".ogg"), QStringLiteral(".wav"), QStringLiteral(".mp3"), QStringLiteral(".mid"),
        QStringLiteral(".midi"), QStringLiteral(".wma"), QStringLiteral(".m4a"),
        QStringLiteral(".dat"), QStringLiteral(".mps"), QStringLiteral(".wolf"), QStringLiteral(".project"),
        QStringLiteral(".txt"), QStringLiteral(".csv"), QStringLiteral(".ini"), QStringLiteral(".json"),
        QStringLiteral(".ttf"), QStringLiteral(".otf"), QStringLiteral(".woff"),
        QStringLiteral(".avi"), QStringLiteral(".mp4"), QStringLiteral(".wmv"),
        QStringLiteral(".exe"), QStringLiteral(".dll"), QStringLiteral(".swf"),
    };
    for (const QString &ext : kAssetExts) {
        if (lower.endsWith(ext)) return true;
    }

    static const QStringList kAssetDirPrefixes = {
        QStringLiteral("picture/"), QStringLiteral("picture\\"),
        QStringLiteral("systemfile/"), QStringLiteral("systemfile\\"),
        QStringLiteral("systemgraphic/"), QStringLiteral("systemgraphic\\"),
        QStringLiteral("charachip/"), QStringLiteral("charachip\\"),
        QStringLiteral("mapchip/"), QStringLiteral("mapchip\\"),
        QStringLiteral("bgm/"), QStringLiteral("bgm\\"),
        QStringLiteral("bgs/"), QStringLiteral("bgs\\"),
        QStringLiteral("se/"), QStringLiteral("se\\"),
        QStringLiteral("me/"), QStringLiteral("me\\"),
        QStringLiteral("data/"), QStringLiteral("data\\"),
        QStringLiteral("basicdata/"), QStringLiteral("basicdata\\"),
        QStringLiteral("mapdata/"), QStringLiteral("mapdata\\"),
    };
    for (const QString &pref : kAssetDirPrefixes) {
        if (lower.startsWith(pref)) return true;
    }

    // Must contain at least one letter, CJK/kana, or Hangul character (skip pure digits/punctuation like "0000-0000")
    bool hasReadable = false;
    for (QChar ch : trimmed) {
        if (ch.isLetter()) {
            hasReadable = true;
            break;
        }
    }
    if (!hasReadable) return true;

    return false;
}

bool readStringWithSpan(BinCursor &cur, QString &textOut, uint32_t &offOut, uint32_t &lenOut)
{
    const size_t start = cur.pos;
    uint32_t slen = 0;
    if (!cur.readU32(slen)) return false;
    if (slen > kMaxStringBytes || slen > cur.remaining()) return false;
    textOut = decodeWolfText(reinterpret_cast<const char *>(cur.data + cur.pos), slen, cur.preferUtf8);
    cur.pos += slen;
    offOut = static_cast<uint32_t>(start);
    lenOut = static_cast<uint32_t>(cur.pos - start);
    return true;
}

void collectCommandStringSpans(int32_t cmdCode,
                               int32_t arg1,
                               int32_t arg2,
                               const QVector<WolfStringSpan> &cmdStrs,
                               const QString &ctxPrefix,
                               QVector<WolfStringSpan> &outSpans)
{
    if (cmdStrs.isEmpty()) return;
    if (cmdCode == 101) {
        // Message: first string is dialogue text
        if (!cmdStrs[0].text.trimmed().isEmpty()) {
            WolfStringSpan sp = cmdStrs[0];
            sp.contextKey = ctxPrefix + QStringLiteral(":s0");
            sp.category = QStringLiteral("dialogue");
            outSpans.push_back(std::move(sp));
        }
    } else if (cmdCode == 102) {
        // Choices: every non-empty choice label
        for (int k = 0; k < cmdStrs.size(); ++k) {
            if (!cmdStrs[k].text.trimmed().isEmpty()) {
                WolfStringSpan sp = cmdStrs[k];
                sp.contextKey = ctxPrefix + QStringLiteral(":s%1").arg(k);
                sp.category = QStringLiteral("choice");
                outSpans.push_back(std::move(sp));
            }
        }
    } else if (cmdCode == 122) {
        // SetString: ONLY literal string assign/append ((arg2 & 0xF0) == 0) and NOT asset/file path
        if ((arg2 & 0xF0) == 0 && !isLikelyAssetOrIdentifierPath(cmdStrs[0].text)) {
            WolfStringSpan sp = cmdStrs[0];
            sp.contextKey = ctxPrefix + QStringLiteral(":s0");
            sp.category = QStringLiteral("string");
            outSpans.push_back(std::move(sp));
        }
    } else if (cmdCode == 150) {
        // Picture: ONLY Show Picture ((arg1 & 0x0F) == 0) in Text-Draw mode ((arg1 & 0x70) == 0x20)!
        // Strictly skips file-load mode (0x00/0x10) and free-window image mode (0x30/0x40).
        if ((arg1 & 0x0F) == 0 && (arg1 & 0x70) == 0x20 && !isLikelyAssetOrIdentifierPath(cmdStrs[0].text)) {
            WolfStringSpan sp = cmdStrs[0];
            sp.contextKey = ctxPrefix + QStringLiteral(":s0");
            sp.category = QStringLiteral("ui");
            outSpans.push_back(std::move(sp));
        }
    }
}

bool parseCommandListSpans(BinCursor &cur,
                           uint32_t cmdCount,
                           const QString &ctxPrefix,
                           QVector<WolfStringSpan> &outSpans)
{
    if (cmdCount > 500000u) return false;
    QVector<WolfStringSpan> cmdStrs;
    for (uint32_t c = 0; c < cmdCount; ++c) {
        uint8_t nInts = 0;
        if (!cur.readU8(nInts)) return false;
        int32_t cmdCode = 0, arg1 = 0, arg2 = 0;
        for (uint8_t k = 0; k < nInts; ++k) {
            int32_t v = 0;
            if (!cur.readI32(v)) return false;
            if (k == 0) cmdCode = v;
            else if (k == 1) arg1 = v;
            else if (k == 2) arg2 = v;
        }
        uint8_t indent = 0, nStrs = 0;
        if (!cur.readU8(indent) || !cur.readU8(nStrs)) return false;
        cmdStrs.clear();
        cmdStrs.reserve(nStrs);
        for (uint8_t k = 0; k < nStrs; ++k) {
            WolfStringSpan sp;
            if (!readStringWithSpan(cur, sp.text, sp.byteOffset, sp.byteLength)) return false;
            cmdStrs.push_back(std::move(sp));
        }
        if (cmdCode == 101 || cmdCode == 102 || cmdCode == 122 || cmdCode == 150) {
            collectCommandStringSpans(cmdCode, arg1, arg2, cmdStrs,
                                      ctxPrefix + QStringLiteral(":c%1").arg(c), outSpans);
        }

        uint8_t hasMove = 0;
        if (!cur.readU8(hasMove)) return false;
        if (hasMove) {
            if (!cur.skip(6)) return false;
            uint32_t mc = 0;
            if (!cur.readU32(mc) || mc > 100000u) return false;
            for (uint32_t m = 0; m < mc; ++m) {
                uint8_t mCmd = 0, mNargs = 0;
                if (!cur.readU8(mCmd) || !cur.readU8(mNargs)) return false;
                if (!cur.skip(size_t(mNargs) * 4u + 2u)) return false;
            }
        }
    }
    return true;
}

bool encodeWolfString(const QString &text, WolfTextEncoding encoding, QByteArray &outBytes)
{
    if (encoding == WolfTextEncoding::Utf8) {
        outBytes = text.toUtf8();
        outBytes.replace('\0', ' ');
        return true;
    }
#ifdef _WIN32
    UINT cp = CP_ACP;
    if (encoding == WolfTextEncoding::Cp936) cp = 936u;
    else if (encoding == WolfTextEncoding::Cp932) cp = 932u;
    if (text.isEmpty()) {
        outBytes.clear();
        return true;
    }
    const int needed = WideCharToMultiByte(cp, 0,
                                           reinterpret_cast<LPCWCH>(text.utf16()), text.size(),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return false;
    outBytes.resize(needed);
    WideCharToMultiByte(cp, 0,
                        reinterpret_cast<LPCWCH>(text.utf16()), text.size(),
                        outBytes.data(), needed, nullptr, nullptr);
    outBytes.replace('\0', ' ');
    return true;
#else
    outBytes = text.toUtf8();
    outBytes.replace('\0', ' ');
    return true;
#endif
}

} // namespace

bool extractDatStringSpans(const QByteArray &rawBytes,
                           const QString &relPath,
                           QVector<WolfStringSpan> &outSpans,
                           bool *isUtf8Out,
                           QString *errorOut)
{
    outSpans.clear();
    if (isUtf8Out) *isUtf8Out = false;
    if (rawBytes.size() < 15 || rawBytes.size() > kMaxFileBytes) {
        if (errorOut) *errorOut = QStringLiteral("Invalid WOLF .dat file size: %1").arg(relPath);
        return false;
    }

    const auto *raw = reinterpret_cast<const uint8_t *>(rawBytes.constData());
    const size_t totalSize = static_cast<size_t>(rawBytes.size());
    const QString baseName = QFileInfo(relPath).fileName();

    // 1. Game.dat (10-byte header: 00 57 00 00 4F 4C 00 46 4D <'U'|0>, followed by settingsLen + settings + stringCount)
    if (raw[0] == 0x00u && raw[1] == 'W' && raw[2] == 0x00u && raw[3] == 0x00u
        && raw[4] == 'O' && raw[5] == 'L' && raw[6] == 0x00u && raw[7] == 'F' && raw[8] == 'M'
        && raw[10] != 0xC2u && raw[10] != 0xC1u) {
        const bool isUtf8 = (raw[9] == 'U');
        if (isUtf8Out) *isUtf8Out = isUtf8;
        BinCursor cur{raw, totalSize, 10, isUtf8};
        uint32_t settingsLen = 0;
        if (!cur.readU32(settingsLen) || !cur.skip(settingsLen)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated WOLF Game.dat settings block");
            return false;
        }
        uint32_t strCount = 0;
        if (!cur.readU32(strCount) || strCount > 256u) {
            if (errorOut) *errorOut = QStringLiteral("Invalid WOLF Game.dat string count");
            return false;
        }
        // Only string #0 is the display Game Title (strings #1+ are serial/key/version/font names)
        if (strCount >= 1u) {
            WolfStringSpan sp;
            if (!readStringWithSpan(cur, sp.text, sp.byteOffset, sp.byteLength)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated WOLF Game.dat title string");
                return false;
            }
            if (!sp.text.trimmed().isEmpty()) {
                sp.contextKey = baseName + QStringLiteral(":title");
                sp.category = QStringLiteral("system");
                outSpans.push_back(std::move(sp));
            }
        }
        return true;
    }

    // 2. CommonEvent.dat (11-byte header ending in 'C' 0x00 0x90 or 0x8F)
    if (raw[8] == 'C' && (raw[10] == 0x90u || raw[10] == 0x8Fu)) {
        const bool isUtf8 = (raw[6] == 'U');
        if (isUtf8Out) *isUtf8Out = isUtf8;
        BinCursor cur{raw, totalSize, 11, isUtf8};

        uint32_t eventCount = 0;
        if (!cur.readU32(eventCount) || eventCount > kMaxEvents) {
            if (errorOut) *errorOut = QStringLiteral("Invalid WOLF CommonEvent count");
            return false;
        }
        for (uint32_t i = 0; i < eventCount; ++i) {
            uint8_t magic = 0;
            if (!cur.readU8(magic) || magic != 0x8Eu) {
                if (errorOut) *errorOut = QStringLiteral("WOLF CommonEvent sync mismatch at #%1").arg(i);
                return false;
            }
            uint32_t evId = 0;
            if (!cur.readU32(evId) || !cur.skip(1 + 4 + 4 + 1 + 1) || !cur.skipString()) {
                if (errorOut) *errorOut = QStringLiteral("Truncated WOLF CommonEvent header #%1").arg(i);
                return false;
            }
            uint32_t cmdCount = 0;
            if (!cur.readU32(cmdCount)
                || !parseCommandListSpans(cur, cmdCount, baseName + QStringLiteral(":ce%1").arg(evId), outSpans)) {
                if (errorOut) *errorOut = QStringLiteral("Failed to parse WOLF CommonEvent commands at #%1").arg(i);
                return false;
            }
            // Memo + description
            if (!cur.skipString() || !cur.skipString()) return false;
            // 0x8F argument metadata block
            uint8_t m8f = 0;
            if (!cur.readU8(m8f) || m8f != 0x8Fu) return false;
            uint32_t c1 = 0;
            if (!cur.readU32(c1) || c1 > kMaxFields) return false;
            for (uint32_t k = 0; k < c1; ++k) if (!cur.skipString()) return false;
            uint32_t c2 = 0;
            if (!cur.readU32(c2) || !cur.skip(c2)) return false;
            uint32_t c3 = 0;
            if (!cur.readU32(c3) || c3 > kMaxFields) return false;
            for (uint32_t k = 0; k < c3; ++k) {
                uint32_t sub = 0;
                if (!cur.readU32(sub) || sub > kMaxFields) return false;
                for (uint32_t j = 0; j < sub; ++j) if (!cur.skipString()) return false;
            }
            uint32_t c4 = 0;
            if (!cur.readU32(c4) || c4 > kMaxFields) return false;
            for (uint32_t k = 0; k < c4; ++k) {
                uint32_t sub = 0;
                if (!cur.readU32(sub) || sub > kMaxFields || !cur.skip(size_t(sub) * 4u)) return false;
            }
            uint32_t c5 = 0;
            if (!cur.readU32(c5) || c5 > kMaxFields || !cur.skip(size_t(c5) * 4u)) return false;
            // 0x90 + 4 bytes + 100 self-var names
            uint8_t m90 = 0;
            if (!cur.readU8(m90) || m90 != 0x90u || !cur.skip(4)) return false;
            for (int k = 0; k < 100; ++k) if (!cur.skipString()) return false;
            // 0x91 + optional 0x92 return value
            uint8_t m91 = 0;
            if (!cur.readU8(m91) || m91 != 0x91u || !cur.skipString()) return false;
            if (cur.remaining() >= 1 && cur.data[cur.pos] == 0x92u) {
                cur.pos++;
                if (!cur.skipString() || !cur.skip(4)) return false;
                if (cur.remaining() >= 1 && cur.data[cur.pos] == 0x92u) cur.pos++;
            }
        }
        return true;
    }

    // 3. Database files (SysDatabase.dat / DataBase.dat / CDataBase.dat: 11-byte header ending in 'M' 0x00 0xC2 or 0xC1)
    if (raw[8] == 'M' && (raw[10] == 0xC2u || raw[10] == 0xC1u)) {
        const bool isUtf8 = (raw[6] == 'U');
        if (isUtf8Out) *isUtf8Out = isUtf8;
        BinCursor cur{raw, totalSize, 11, isUtf8};

        uint32_t typeCount = 0;
        if (!cur.readU32(typeCount) || typeCount > kMaxTypes) {
            if (errorOut) *errorOut = QStringLiteral("Invalid WOLF database type count");
            return false;
        }
        size_t totalRows = 0;
        for (uint32_t t = 0; t < typeCount; ++t) {
            uint32_t peek = 0;
            if (!cur.readU32(peek)) return false;
            uint32_t fieldCount = 0;
            if (peek == 0xFFFFFFFEu) {
                uint32_t mode = 0;
                if (!cur.readU32(mode) || !cur.readU32(fieldCount)) return false;
            } else {
                fieldCount = peek;
            }
            if (fieldCount > kMaxFields || size_t(fieldCount) * 4u > cur.remaining()) return false;

            uint32_t intFieldCount = 0, strFieldCount = 0;
            for (uint32_t fi = 0; fi < fieldCount; ++fi) {
                uint32_t ft = 0;
                if (!cur.readU32(ft)) return false;
                if (ft >= 2000u) ++strFieldCount;
                else if (ft >= 1000u) ++intFieldCount;
            }
            uint32_t dataCount = 0;
            if (!cur.readU32(dataCount) || dataCount > kMaxRows || totalRows + dataCount > kMaxTotalRows) {
                return false;
            }
            const size_t minRowBytes = size_t(intFieldCount) * 4u + size_t(strFieldCount) * 4u;
            if (minRowBytes > 0 && size_t(dataCount) > cur.remaining() / minRowBytes) return false;
            totalRows += dataCount;

            for (uint32_t d = 0; d < dataCount; ++d) {
                if (!cur.skip(size_t(intFieldCount) * 4u)) return false;
                for (uint32_t k = 0; k < strFieldCount; ++k) {
                    WolfStringSpan sp;
                    if (!readStringWithSpan(cur, sp.text, sp.byteOffset, sp.byteLength)) return false;
                    if (!isLikelyAssetOrIdentifierPath(sp.text)) {
                        sp.contextKey = QStringLiteral("%1:t%2:r%3:s%4").arg(baseName).arg(t).arg(d).arg(k);
                        sp.category = QStringLiteral("database");
                        outSpans.push_back(std::move(sp));
                    }
                }
            }
        }
        return true;
    }

    if (errorOut) *errorOut = QStringLiteral("Unrecognized WOLF .dat header: %1").arg(relPath);
    return false;
}

bool extractMpsStringSpans(const QByteArray &rawBytes,
                           const QString &relPath,
                           QVector<WolfStringSpan> &outSpans,
                           bool *isUtf8Out,
                           QString *errorOut)
{
    outSpans.clear();
    if (isUtf8Out) *isUtf8Out = false;
    if (rawBytes.size() < 26 || rawBytes.size() > kMaxFileBytes) {
        if (errorOut) *errorOut = QStringLiteral("Invalid WOLF .mps file size: %1").arg(relPath);
        return false;
    }

    const auto *raw = reinterpret_cast<const uint8_t *>(rawBytes.constData());
    const size_t totalSize = static_cast<size_t>(rawBytes.size());
    if (std::memcmp(raw + 10, "WOLFM\0", 6) != 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid WOLF .mps magic (expected WOLFM\\0): %1").arg(relPath);
        return false;
    }

    const bool isUtf8 = (raw[16] == 'U');
    if (isUtf8Out) *isUtf8Out = isUtf8;
    const QString baseName = QFileInfo(relPath).fileName();

    BinCursor cur{raw, totalSize, 24, isUtf8};
    uint8_t marker = 0;
    if (!cur.readU8(marker)) {
        if (errorOut) *errorOut = QStringLiteral("Truncated WOLF .mps header");
        return false;
    }
    if (!cur.skipString()) {
        if (errorOut) *errorOut = QStringLiteral("Truncated WOLF .mps header string");
        return false;
    }
    uint32_t tileset = 0, width = 0, height = 0, declaredEvents = 0;
    if (!cur.readU32(tileset) || !cur.readU32(width) || !cur.readU32(height) || !cur.readU32(declaredEvents)) {
        if (errorOut) *errorOut = QStringLiteral("Truncated WOLF .mps dimensions");
        return false;
    }

    // Skip tile layers verbatim: either 0xFFFFFFFF omitted-tile sentinel or width * height * 3 * 4 bytes
    if (cur.remaining() < 4u) {
        if (errorOut) *errorOut = QStringLiteral("Truncated WOLF .mps tile section");
        return false;
    }
    const uint32_t peekTile = uint32_t(cur.data[cur.pos])
        | (uint32_t(cur.data[cur.pos + 1]) << 8)
        | (uint32_t(cur.data[cur.pos + 2]) << 16)
        | (uint32_t(cur.data[cur.pos + 3]) << 24);
    if (peekTile == 0xFFFFFFFFu) {
        cur.pos += 4u;
    } else {
        const uint64_t tileCells = uint64_t(width) * uint64_t(height);
        if (tileCells > cur.remaining() / 12ULL) {
            if (errorOut) *errorOut = QStringLiteral("WOLF .mps tile layer exceeds file bounds");
            return false;
        }
        cur.pos += static_cast<size_t>(tileCells * 12ULL);
    }

    // Parse map events
    uint32_t evGuard = 0;
    while (cur.remaining() > 0 && cur.data[cur.pos] == 0x6Fu) {
        if (++evGuard > kMaxEvents) {
            if (errorOut) *errorOut = QStringLiteral("WOLF .mps event count cap exceeded");
            return false;
        }
        cur.pos++; // 0x6F
        uint32_t evMagic = 0, evId = 0;
        if (!cur.readU32(evMagic) || !cur.readU32(evId) || !cur.skipString()) {
            if (errorOut) *errorOut = QStringLiteral("Truncated WOLF .mps event header");
            return false;
        }
        uint32_t ex = 0, ey = 0, pageCount = 0, unk = 0;
        if (!cur.readU32(ex) || !cur.readU32(ey) || !cur.readU32(pageCount) || !cur.readU32(unk) || pageCount > 1024u) {
            if (errorOut) *errorOut = QStringLiteral("Invalid WOLF .mps event page count");
            return false;
        }

        for (uint32_t p = 0; p < pageCount; ++p) {
            uint8_t pageMarker = 0;
            if (!cur.readU8(pageMarker) || pageMarker != 0x79u) {
                if (errorOut) *errorOut = QStringLiteral("WOLF .mps page sync mismatch (expected 0x79)");
                return false;
            }
            // tileId(4) + graphicName(string) + 47-byte fixed page condition/movement header
            if (!cur.skip(4) || !cur.skipString() || !cur.skip(47)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated WOLF .mps page header");
                return false;
            }
            uint32_t moveCount = 0;
            if (!cur.readU32(moveCount) || moveCount > 100000u) {
                if (errorOut) *errorOut = QStringLiteral("Invalid WOLF .mps page move route count");
                return false;
            }
            for (uint32_t m = 0; m < moveCount; ++m) {
                uint8_t mCmd = 0, mNargs = 0;
                if (!cur.readU8(mCmd) || !cur.readU8(mNargs)) return false;
                if (!cur.skip(size_t(mNargs) * 4u + 2u)) return false;
            }

            uint32_t cmdCount = 0;
            if (!cur.readU32(cmdCount)
                || !parseCommandListSpans(cur, cmdCount,
                                          QStringLiteral("%1:ev%2:p%3").arg(baseName).arg(evId).arg(p),
                                          outSpans)) {
                if (errorOut) *errorOut = QStringLiteral("Failed to parse WOLF .mps event commands");
                return false;
            }

            // Page footer: 7 bytes + 0x7A (WOLF 2.2+/3.x), 5 bytes + 0x7A (older),
            // or 0x00-terminated last page footer (e.g. 03 00 00 00 00 00 00 00) right before event end 0x70
            if (cur.remaining() >= 8u && cur.data[cur.pos + 7] == 0x7Au) {
                cur.pos += 8u;
            } else if (cur.remaining() >= 6u && cur.data[cur.pos + 5] == 0x7Au) {
                cur.pos += 6u;
            } else if (cur.remaining() >= 9u && cur.data[cur.pos + 7] == 0x00u && cur.data[cur.pos + 8] == 0x70u) {
                cur.pos += 8u;
            } else if (cur.remaining() >= 7u && cur.data[cur.pos + 5] == 0x00u && cur.data[cur.pos + 6] == 0x70u) {
                cur.pos += 6u;
            } else {
                if (errorOut) *errorOut = QStringLiteral("WOLF .mps page end marker 0x7A not found");
                return false;
            }
        }

        uint8_t evEnd = 0;
        if (!cur.readU8(evEnd) || evEnd != 0x70u) {
            if (errorOut) *errorOut = QStringLiteral("WOLF .mps event end marker 0x70 not found");
            return false;
        }
    }

    uint8_t mapEnd = 0;
    if (!cur.readU8(mapEnd) || mapEnd != 0x66u) {
        if (errorOut) *errorOut = QStringLiteral("WOLF .mps map end marker 0x66 not found");
        return false;
    }
    return true;
}

bool rewriteBinaryWithSpans(const QByteArray &originalBytes,
                            const QVector<WolfStringSpan> &spans,
                            const std::function<bool(const QString &, QString &)> &lookupFn,
                            WolfTextEncoding targetEncoding,
                            QByteArray &outBytes,
                            int *replacedCountOut,
                            QString *errorOut)
{
    outBytes.clear();
    if (replacedCountOut) *replacedCountOut = 0;

    QVector<WolfStringSpan> sorted = spans;
    std::sort(sorted.begin(), sorted.end(), [](const WolfStringSpan &a, const WolfStringSpan &b) {
        return a.byteOffset < b.byteOffset;
    });

    const size_t origSize = static_cast<size_t>(originalBytes.size());
    for (int i = 0; i < sorted.size(); ++i) {
        const auto &sp = sorted[i];
        if (sp.byteLength < 4u || uint64_t(sp.byteOffset) + uint64_t(sp.byteLength) > origSize) {
            if (errorOut) *errorOut = QStringLiteral("WolfStringSpan out of bounds");
            return false;
        }
        if (i > 0 && uint64_t(sorted[i - 1].byteOffset) + uint64_t(sorted[i - 1].byteLength) > sp.byteOffset) {
            if (errorOut) *errorOut = QStringLiteral("Overlapping WolfStringSpan entries");
            return false;
        }
    }

    outBytes.reserve(originalBytes.size() + 256);
    size_t cursor = 0;
    int replaced = 0;

    for (const auto &sp : sorted) {
        if (sp.byteOffset > cursor) {
            outBytes.append(originalBytes.constData() + cursor, static_cast<qsizetype>(sp.byteOffset - cursor));
        }

        QString translated;
        const bool hit = lookupFn && lookupFn(sp.text, translated) && translated != sp.text;
        if (hit) {
            QByteArray encoded;
            if (!encodeWolfString(translated, targetEncoding, encoded)) {
                if (errorOut) *errorOut = QStringLiteral("Failed to encode translated WOLF string");
                return false;
            }
            const uint32_t wireLen = static_cast<uint32_t>(encoded.size() + 1);
            char lenBuf[4] = {
                char(wireLen & 0xFFu),
                char((wireLen >> 8) & 0xFFu),
                char((wireLen >> 16) & 0xFFu),
                char((wireLen >> 24) & 0xFFu),
            };
            outBytes.append(lenBuf, 4);
            if (!encoded.isEmpty()) outBytes.append(encoded);
            outBytes.append('\0');
            ++replaced;
        } else {
            outBytes.append(originalBytes.constData() + sp.byteOffset, static_cast<qsizetype>(sp.byteLength));
        }
        cursor = static_cast<size_t>(sp.byteOffset) + static_cast<size_t>(sp.byteLength);
    }

    if (cursor < origSize) {
        outBytes.append(originalBytes.constData() + cursor, static_cast<qsizetype>(origSize - cursor));
    }
    if (replacedCountOut) *replacedCountOut = replaced;
    return true;
}

} // namespace parsers::wolf
