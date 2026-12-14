#pragma once

#include "memory/MemoryCheatEngine.h"
#include "memory/MemoryCodePatcher.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QPair>
#include <QSet>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#endif

// ============================================================================
// Non-QObject thread-safe RAII temporary binary file (OS delete-on-close)
// ============================================================================
struct MemoryCheatEngine::TempBinaryFile {
#ifdef Q_OS_WIN
    HANDLE handle = INVALID_HANDLE_VALUE;

    TempBinaryFile() = default;
    ~TempBinaryFile() { close(); }
    TempBinaryFile(const TempBinaryFile &) = delete;
    TempBinaryFile &operator=(const TempBinaryFile &) = delete;

    bool isOpen() const { return handle != INVALID_HANDLE_VALUE; }

    void close()
    {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }

    bool open(const wchar_t *prefix)
    {
        close();
        wchar_t tempDir[MAX_PATH + 2]{};
        const DWORD dirLen = GetTempPathW(MAX_PATH + 1, tempDir);
        if (dirLen == 0 || dirLen > MAX_PATH) return false;

        static std::atomic<quint64> s_seq{0};
        const DWORD pid = GetCurrentProcessId();
        const ULONGLONG tick = GetTickCount64();
        const std::wstring dirStr(tempDir, size_t(dirLen));
        const QString prefixStr = QString::fromWCharArray(prefix);

        for (int attempt = 0; attempt < 32; ++attempt) {
            const quint64 seq = s_seq.fetch_add(1, std::memory_order_relaxed);
            const QString fileName = QStringLiteral("%1%2_%3_%4.bin")
                .arg(prefixStr)
                .arg(qulonglong(pid))
                .arg(qulonglong(tick))
                .arg(qulonglong(seq));
            const std::wstring fullPath = dirStr + fileName.toStdWString();
            HANDLE h = CreateFileW(
                fullPath.c_str(),
                GENERIC_READ | GENERIC_WRITE,
                0,
                nullptr,
                CREATE_NEW,
                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                handle = h;
                return true;
            }
            if (GetLastError() != ERROR_FILE_EXISTS) {
                return false;
            }
        }
        return false;
    }

    bool writeAll(const void *data, size_t bytes)
    {
        if (!isOpen()) return false;
        if (bytes == 0) return true;
        const auto *ptr = static_cast<const quint8 *>(data);
        size_t remaining = bytes;
        while (remaining > 0) {
            const DWORD chunk = static_cast<DWORD>(qMin<size_t>(remaining, 0x7FFFFFFFu));
            DWORD written = 0;
            if (!WriteFile(handle, ptr, chunk, &written, nullptr) || written == 0) {
                return false;
            }
            ptr += written;
            remaining -= size_t(written);
        }
        return true;
    }

    bool seek(quint64 offset)
    {
        if (!isOpen()) return false;
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(offset);
        return SetFilePointerEx(handle, li, nullptr, FILE_BEGIN) != FALSE;
    }

    bool pos(quint64 *outOffset) const
    {
        if (!isOpen()) return false;
        LARGE_INTEGER zero{};
        LARGE_INTEGER cur{};
        if (!SetFilePointerEx(handle, zero, &cur, FILE_CURRENT)) return false;
        if (outOffset) *outOffset = static_cast<quint64>(cur.QuadPart);
        return true;
    }

    bool readUpTo(void *buf, size_t maxBytes, size_t *outRead)
    {
        if (outRead) *outRead = 0;
        if (!isOpen()) return false;
        if (maxBytes == 0) return true;
        auto *ptr = static_cast<quint8 *>(buf);
        size_t total = 0;
        while (total < maxBytes) {
            const DWORD chunk = static_cast<DWORD>(qMin<size_t>(maxBytes - total, 0x7FFFFFFFu));
            DWORD got = 0;
            if (!ReadFile(handle, ptr + total, chunk, &got, nullptr)) {
                if (outRead) *outRead = total;
                return false;
            }
            if (got == 0) break;
            total += size_t(got);
        }
        if (outRead) *outRead = total;
        return true;
    }

    bool readExact(void *buf, size_t bytes)
    {
        size_t got = 0;
        return readUpTo(buf, bytes, &got) && got == bytes;
    }
#else
    std::FILE *fp = nullptr;

    TempBinaryFile() = default;
    ~TempBinaryFile() { close(); }
    TempBinaryFile(const TempBinaryFile &) = delete;
    TempBinaryFile &operator=(const TempBinaryFile &) = delete;

    bool isOpen() const { return fp != nullptr; }
    void close() { if (fp) { std::fclose(fp); fp = nullptr; } }
    bool open(const wchar_t *) { close(); fp = std::tmpfile(); return fp != nullptr; }
    bool writeAll(const void *data, size_t bytes) { return isOpen() && (bytes == 0 || std::fwrite(data, 1, bytes, fp) == bytes); }
    bool seek(quint64 offset) { return isOpen() && std::fseek(fp, long(offset), SEEK_SET) == 0; }
    bool pos(quint64 *outOffset) const
    {
        if (!isOpen()) return false;
        const long p = std::ftell(fp);
        if (p < 0) return false;
        if (outOffset) *outOffset = quint64(p);
        return true;
    }
    bool readUpTo(void *buf, size_t maxBytes, size_t *outRead)
    {
        if (outRead) *outRead = 0;
        if (!isOpen()) return false;
        const size_t got = std::fread(buf, 1, maxBytes, fp);
        if (outRead) *outRead = got;
        return std::ferror(fp) == 0;
    }
    bool readExact(void *buf, size_t bytes)
    {
        size_t got = 0;
        return readUpTo(buf, bytes, &got) && got == bytes;
    }
#endif
};

namespace memory_cheat_detail {

using ValueType = MemoryCheatEngine::ValueType;

inline constexpr size_t kScanChunkBytes = 2u * 1024u * 1024u; // 2 MB fixed chunk size
inline constexpr quint64 kMirrorProbeRadius = 0x200u;         // ±0x200 mirror/sibling probe window
inline constexpr double kFloatDiffEpsilon = 1e-6;
inline constexpr qint64 kTagged31Min = -1073741824LL;         // -(1 << 30)
inline constexpr qint64 kTagged31Max = 1073741823LL;          // (1 << 30) - 1

inline qint32 arithmeticShiftRight1(qint32 raw)
{
    const quint32 u = static_cast<quint32>(raw);
    return static_cast<qint32>((u >> 1) | (raw < 0 ? 0x80000000u : 0u));
}

inline bool decodeV8Smi(const quint8 *data, qint32 *out)
{
    qint32 raw = 0;
    std::memcpy(&raw, data, 4);
    if ((raw & 1) != 0) return false;
    *out = arithmeticShiftRight1(raw);
    return true;
}

inline bool decodeRubyFixnum(const quint8 *data, qint32 *out)
{
    qint32 raw = 0;
    std::memcpy(&raw, data, 4);
    if ((raw & 1) == 0) return false;
    *out = arithmeticShiftRight1(raw);
    return true;
}

inline bool isTaggedValueType(ValueType type)
{
    return type == ValueType::V8Smi || type == ValueType::RubyFixnum;
}

inline bool hasValidTaggedSlot(ValueType type, const quint8 *data, size_t size)
{
    if (type == ValueType::V8Smi) {
        qint32 unused = 0;
        return size >= 4 && decodeV8Smi(data, &unused);
    }
    if (type == ValueType::RubyFixnum) {
        qint32 unused = 0;
        return size >= 4 && decodeRubyFixnum(data, &unused);
    }
    return true;
}

enum class CompareOp : quint8 {
    Exact = 0,
    Range,
    Unknown,
    Changed,
    Unchanged,
    Increased,
    Decreased,
    IncreasedBy,
    DecreasedBy
};

struct NumericQuery {
    CompareOp op = CompareOp::Exact;
    double target = 0.0;
    double targetMax = 0.0;
    double floatTol = 0.5;
    bool hasExactI64 = false;
    qint64 exactI64 = 0;
    bool hasExactU64 = false;
    quint64 exactU64 = 0;
};

#pragma pack(push, 1)
struct SnapshotChunkHeader {
    quint64 baseAddress = 0;
    quint32 byteSize = 0;
    quint32 reserved = 0;
};
#pragma pack(pop)
static_assert(sizeof(SnapshotChunkHeader) == 16, "SnapshotChunkHeader must stay 16 bytes");

#ifdef Q_OS_WIN
struct MemoryRegionSlice {
    quint64 base = 0;
    size_t size = 0;
};

QString queryProcessImagePath(HANDLE hProc);
QString queryProcessImagePath(DWORD pid);
quint64 queryProcessWorkingSet(HANDLE hProc);
quint64 queryProcessWorkingSet(DWORD pid);
QString queryProcessCommandLine(HANDLE hProc);
QString queryProcessCommandLine(DWORD pid);
qint64 queryParentPid(HANDLE hProc);
QString detectProcessArch(HANDLE hProc);
QHash<DWORD, QString> collectVisibleWindowTitles();
QList<MemoryCheatEngine::ModuleInfo> enumerateProcessModules(DWORD pid);
QList<MemoryRegionSlice> enumerateRegions(HANDLE hProc, bool writableOnly,
                                          quint64 rangeStart = 0, quint64 rangeEnd = 0);
#endif

int naturalAlignment(ValueType type);
bool isStringType(ValueType type);
bool isFloatType(ValueType type);
bool parseDoubleFlexible(const QJsonValue &val, double *out, bool *isIntegerLooking = nullptr);
bool parseSigned64Flexible(const QJsonValue &val, qint64 *out);
bool parseUnsigned64Flexible(const QJsonValue &val, quint64 *out);
bool encodeNumericValue(ValueType type, const QJsonValue &val, QByteArray *outBytes, QString *err = nullptr);
QJsonValue decodeNumericBytes(ValueType type, const quint8 *data, size_t size);
bool readNumericAsDouble(ValueType type, const quint8 *data, double *out);
bool parseCompareOp(const QString &name, CompareOp *out);
bool parseNumericQuery(const QJsonObject &params, CompareOp compareOp, NumericQuery *outQuery, QString *errCode);
bool matchesInitialNumeric(ValueType type, const quint8 *data, const NumericQuery &q);
bool matchesNarrowNumeric(ValueType type, const quint8 *oldData, const quint8 *newData, const NumericQuery &q);
QString formatSignedOffset(qint64 delta);

} // namespace memory_cheat_detail
