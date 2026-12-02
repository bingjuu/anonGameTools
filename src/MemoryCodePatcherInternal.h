#pragma once

#include "MemoryCheatEngine.h"

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <Zydis.h>
#include <algorithm>
#include <cstddef>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mempatch_detail {

inline QString formatHexBytes(const QByteArray &bytes)
{
    QStringList parts;
    parts.reserve(bytes.size());
    for (unsigned char b : bytes) {
        parts << QStringLiteral("%1").arg(int(b), 2, 16, QLatin1Char('0')).toUpper();
    }
    return parts.join(QLatin1Char(' '));
}

inline QString formatModuleOffsetFromList(const QList<MemoryCheatEngine::ModuleInfo> &modules, quint64 address)
{
    if (modules.isEmpty() || address == 0) return QString();
    auto it = std::upper_bound(modules.cbegin(), modules.cend(), address,
                               [](quint64 addr, const MemoryCheatEngine::ModuleInfo &m) { return addr < m.base; });
    if (it == modules.cbegin()) return QString();
    --it;
    if (address >= it->base && address < it->base + it->size) {
        return QStringLiteral("%1+0x%2").arg(it->name, QString::number(address - it->base, 16).toUpper());
    }
    return QString();
}

inline void initZydis(ZydisDecoder *decoder, ZydisFormatter *formatter, bool is64Bit)
{
    ZydisDecoderInit(decoder,
                     is64Bit ? ZYDIS_MACHINE_MODE_LONG_64 : ZYDIS_MACHINE_MODE_LEGACY_32,
                     is64Bit ? ZYDIS_STACK_WIDTH_64 : ZYDIS_STACK_WIDTH_32);
    ZydisFormatterInit(formatter, ZYDIS_FORMATTER_STYLE_INTEL);
}

inline QString formatDecodedInstruction(const ZydisFormatter *formatter,
                                        const ZydisDecodedInstruction &insn,
                                        const ZydisDecodedOperand *operands,
                                        quint64 runtimeAddr)
{
    char buf[256]{};
    if (ZYAN_SUCCESS(ZydisFormatterFormatInstruction(
            formatter, &insn, operands, insn.operand_count_visible, buf, sizeof(buf), runtimeAddr, ZYAN_NULL))) {
        return QString::fromLatin1(buf);
    }
    return QStringLiteral("db ...");
}

#ifdef Q_OS_WIN
inline bool readRemoteMemory(HANDLE hProc, quint64 address, void *buf, size_t size, size_t *gotOut = nullptr)
{
    if (!hProc || !buf || size == 0) return false;
    SIZE_T got = 0;
    const BOOL ok = ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(address), buf, size, &got);
    if (gotOut) *gotOut = size_t(got);
    return ok != FALSE && got == size;
}

inline QByteArray readRemoteWindow(HANDLE hProc, quint64 startAddr, size_t maxBytes, quint64 *actualStartOut = nullptr)
{
    if (actualStartOut) *actualStartOut = startAddr;
    if (!hProc || maxBytes == 0) return {};
    QByteArray buf(int(maxBytes), Qt::Uninitialized);
    SIZE_T got = 0;
    if (ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(startAddr), buf.data(), maxBytes, &got) && got > 0) {
        buf.resize(int(got));
        return buf;
    }
    // Retry with smaller prefix if crossing an unreadable page tail
    for (size_t sz = maxBytes / 2; sz >= 16; sz /= 2) {
        got = 0;
        if (ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(startAddr), buf.data(), sz, &got) && got > 0) {
            buf.resize(int(got));
            return buf;
        }
    }
    return {};
}
#endif

} // namespace mempatch_detail
