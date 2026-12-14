#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "parsers/WolfDatParser.h"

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

namespace parsers::wolf::detail {

constexpr uint32_t kMaxTypes = 4096;
constexpr uint32_t kMaxFields = 4096;
constexpr uint32_t kMaxRows = 200000;
constexpr size_t kMaxTotalRows = 250000;
constexpr size_t kMaxZeroFieldRowsDefault = 8192;
constexpr uint32_t kMaxEvents = 200000;
constexpr uint32_t kMaxStringBytes = 4u * 1024u * 1024u;
constexpr qint64 kMaxFileBytes = 128LL * 1024LL * 1024LL;

inline bool isValidUtf8Bytes(const char *data, size_t n)
{
    const auto *s = reinterpret_cast<const uint8_t *>(data);
    size_t i = 0;
    while (i < n) {
        const uint8_t c = s[i];
        if (c < 0x80) {
            ++i;
        } else if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= n || (s[i + 1] & 0xC0) != 0x80 || c < 0xC2) return false;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= n || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80) return false;
            if (c == 0xE0 && s[i + 1] < 0xA0) return false;
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= n || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80 || (s[i + 3] & 0xC0) != 0x80) return false;
            if (c > 0xF4 || (c == 0xF0 && s[i + 1] < 0x90) || (c == 0xF4 && s[i + 1] > 0x8F)) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

inline QString decodeWolfText(const char *data, size_t len, bool preferUtf8)
{
    while (len > 0 && data[len - 1] == '\0') --len;
    if (len == 0) return {};
    if (preferUtf8 && isValidUtf8Bytes(data, len)) {
        return QString::fromUtf8(data, static_cast<int>(len));
    }
    if (!preferUtf8 && isValidUtf8Bytes(data, len)) {
        // Pure ASCII or unambiguous UTF-8
        bool hasHigh = false;
        for (size_t i = 0; i < len; ++i) {
            if (static_cast<uint8_t>(data[i]) >= 0x80) {
                hasHigh = true;
                break;
            }
        }
        if (!hasHigh) return QString::fromUtf8(data, static_cast<int>(len));
    }
#ifdef _WIN32
    const int wlen = MultiByteToWideChar(932, 0, data, static_cast<int>(len), nullptr, 0);
    if (wlen > 0) {
        QString out(wlen, Qt::Uninitialized);
        MultiByteToWideChar(932, 0, data, static_cast<int>(len),
                            reinterpret_cast<LPWSTR>(out.data()), wlen);
        return out;
    }
#endif
    return QString::fromUtf8(data, static_cast<int>(len));
}

struct BinCursor {
    const uint8_t *data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    bool preferUtf8 = true;

    size_t remaining() const { return pos <= size ? (size - pos) : 0; }

    bool skip(size_t n)
    {
        if (n > remaining()) return false;
        pos += n;
        return true;
    }

    bool readU8(uint8_t &out)
    {
        if (remaining() < 1) return false;
        out = data[pos++];
        return true;
    }

    bool readU32(uint32_t &out)
    {
        if (remaining() < 4) return false;
        out = uint32_t(data[pos])
            | (uint32_t(data[pos + 1]) << 8)
            | (uint32_t(data[pos + 2]) << 16)
            | (uint32_t(data[pos + 3]) << 24);
        pos += 4;
        return true;
    }

    bool readI32(int32_t &out)
    {
        uint32_t u = 0;
        if (!readU32(u)) return false;
        out = static_cast<int32_t>(u);
        return true;
    }

    bool readString(QString &out)
    {
        uint32_t len = 0;
        if (!readU32(len)) return false;
        if (len > kMaxStringBytes || len > remaining()) return false;
        out = decodeWolfText(reinterpret_cast<const char *>(data + pos), len, preferUtf8);
        pos += len;
        return true;
    }

    bool skipString()
    {
        uint32_t len = 0;
        if (!readU32(len)) return false;
        if (len > kMaxStringBytes || len > remaining()) return false;
        pos += len;
        return true;
    }
};

} // namespace parsers::wolf::detail
