#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "parsers/RubyMarshal.h"

#include <QByteArray>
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

namespace parsers::ruby::detail {

constexpr int kMaxDepth = 128;
constexpr size_t kMaxNodes = 4500000;
constexpr size_t kMaxSymbols = 500000;
constexpr size_t kMaxBlobBytes = 128u * 1024u * 1024u;
constexpr size_t kMaxSerializedBytes = 256u * 1024u * 1024u;

inline bool isValidUtf8(std::string_view sv)
{
    const auto *s = reinterpret_cast<const uint8_t *>(sv.data());
    size_t i = 0;
    const size_t n = sv.size();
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

inline QString decodeShiftJis(std::string_view sv)
{
    if (sv.empty()) return {};
#ifdef _WIN32
    const int wlen = MultiByteToWideChar(932, 0, sv.data(), static_cast<int>(sv.size()), nullptr, 0);
    if (wlen > 0) {
        QString out(wlen, Qt::Uninitialized);
        MultiByteToWideChar(932, 0, sv.data(), static_cast<int>(sv.size()),
                            reinterpret_cast<LPWSTR>(out.data()), wlen);
        return out;
    }
#endif
    return QString::fromLatin1(sv.data(), static_cast<int>(sv.size()));
}

} // namespace parsers::ruby::detail
