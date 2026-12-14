#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "parsers/UnrealPakLocres.h"

namespace parsers::unreal::detail {

class ByteReader {
public:
    ByteReader(const uint8_t *data, size_t size) : m_data(data), m_size(size) {}
    explicit ByteReader(const QByteArray &buf)
        : m_data(reinterpret_cast<const uint8_t *>(buf.constData())),
          m_size(static_cast<size_t>(buf.size())) {}

    size_t pos() const { return m_pos; }
    size_t size() const { return m_size; }
    size_t remaining() const { return m_size - m_pos; }

    bool seek(size_t offset)
    {
        if (offset > m_size) return false;
        m_pos = offset;
        return true;
    }

    bool skip(size_t count)
    {
        if (count > remaining()) return false;
        m_pos += count;
        return true;
    }

    bool readU8(uint8_t &out)
    {
        if (remaining() < 1) return false;
        out = m_data[m_pos++];
        return true;
    }

    bool readU32(uint32_t &out)
    {
        if (remaining() < 4) return false;
        out = static_cast<uint32_t>(m_data[m_pos])
            | (static_cast<uint32_t>(m_data[m_pos + 1]) << 8)
            | (static_cast<uint32_t>(m_data[m_pos + 2]) << 16)
            | (static_cast<uint32_t>(m_data[m_pos + 3]) << 24);
        m_pos += 4;
        return true;
    }

    bool readI32(int32_t &out)
    {
        uint32_t u = 0;
        if (!readU32(u)) return false;
        out = static_cast<int32_t>(u);
        return true;
    }

    bool readU64(uint64_t &out)
    {
        if (remaining() < 8) return false;
        uint32_t lo = 0, hi = 0;
        if (!readU32(lo) || !readU32(hi)) return false;
        out = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
        return true;
    }

    bool readI64(int64_t &out)
    {
        uint64_t u = 0;
        if (!readU64(u)) return false;
        out = static_cast<int64_t>(u);
        return true;
    }

    bool readBytes(size_t count, QByteArray &out)
    {
        if (count > remaining()) return false;
        out = QByteArray(reinterpret_cast<const char *>(m_data + m_pos), static_cast<qsizetype>(count));
        m_pos += count;
        return true;
    }

    bool readFString(QString &out, uint32_t maxBytes = kMaxLocResStringBytes)
    {
        int32_t len = 0;
        if (!readI32(len)) return false;
        if (len == 0) {
            out.clear();
            return true;
        }
        if (len > 0) {
            const uint64_t byteCount = static_cast<uint64_t>(len);
            if (byteCount > maxBytes || byteCount > remaining()) return false;
            const uint8_t *p = m_data + m_pos;
            m_pos += static_cast<size_t>(byteCount);
            size_t actualLen = static_cast<size_t>(byteCount);
            if (actualLen > 0 && p[actualLen - 1] == 0) --actualLen;
            out = QString::fromUtf8(reinterpret_cast<const char *>(p), static_cast<qsizetype>(actualLen));
            return true;
        }
        // Negative length: UTF-16LE code units (guard against INT32_MIN overflow)
        const int64_t neg64 = -static_cast<int64_t>(len);
        const uint64_t unitCount = static_cast<uint64_t>(neg64);
        if (unitCount > maxBytes / 2u) return false;
        const uint64_t byteCount = unitCount * 2u;
        if (byteCount > remaining()) return false;
        const uint8_t *p = m_data + m_pos;
        m_pos += static_cast<size_t>(byteCount);

        size_t actualUnits = static_cast<size_t>(unitCount);
        if (actualUnits > 0 && p[(actualUnits - 1) * 2] == 0 && p[(actualUnits - 1) * 2 + 1] == 0) {
            --actualUnits;
        }
        out.resize(static_cast<qsizetype>(actualUnits));
        QChar *dst = out.data();
        for (size_t i = 0; i < actualUnits; ++i) {
            const uint16_t cu = static_cast<uint16_t>(p[i * 2])
                              | static_cast<uint16_t>(static_cast<uint16_t>(p[i * 2 + 1]) << 8);
            dst[i] = QChar(cu);
        }
        return true;
    }

private:
    const uint8_t *m_data = nullptr;
    size_t m_size = 0;
    size_t m_pos = 0;
};

inline void appendU32LE(QByteArray &out, uint32_t v)
{
    out.append(static_cast<char>(v & 0xFFu));
    out.append(static_cast<char>((v >> 8) & 0xFFu));
    out.append(static_cast<char>((v >> 16) & 0xFFu));
    out.append(static_cast<char>((v >> 24) & 0xFFu));
}

inline void appendI32LE(QByteArray &out, int32_t v)
{
    appendU32LE(out, static_cast<uint32_t>(v));
}

inline void appendU64LE(QByteArray &out, uint64_t v)
{
    appendU32LE(out, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    appendU32LE(out, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}

inline void appendI64LE(QByteArray &out, int64_t v)
{
    appendU64LE(out, static_cast<uint64_t>(v));
}

inline bool isPureAsciiNoNul(const QString &s)
{
    for (const QChar c : s) {
        const ushort u = c.unicode();
        if (u == 0 || u > 0x7Fu) return false;
    }
    return true;
}

inline void appendFString(QByteArray &out, const QString &s)
{
    if (s.isEmpty()) {
        appendI32LE(out, 0);
        return;
    }
    if (isPureAsciiNoNul(s)) {
        const QByteArray latin = s.toLatin1();
        appendI32LE(out, static_cast<int32_t>(latin.size() + 1));
        out.append(latin);
        out.append('\0');
        return;
    }
    // Non-ASCII (including Chinese/Japanese): negative-length UTF-16LE FString
    const int32_t unitsWithNull = static_cast<int32_t>(s.size() + 1);
    appendI32LE(out, -unitsWithNull);
    const QChar *src = s.constData();
    const qsizetype n = s.size();
    out.reserve(out.size() + (n + 1) * 2);
    for (qsizetype i = 0; i < n; ++i) {
        const uint16_t u = src[i].unicode();
        out.append(static_cast<char>(u & 0xFFu));
        out.append(static_cast<char>((u >> 8) & 0xFFu));
    }
    out.append('\0');
    out.append('\0');
}

} // namespace parsers::unreal::detail
