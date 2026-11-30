#include "MemoryCodePatcher.h"

#include <QElapsedTimer>
#include <QHash>
#include <QStringList>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include <Zydis.h>
#ifdef emit
#undef emit
#endif
#include <asmjit/x86.h>
#include <asmtk/asmtk.h>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace {

constexpr DWORD kStatusWx86Breakpoint = 0x4000001Fu;
constexpr DWORD kStatusWx86SingleStep = 0x4000001Eu;

QString formatHexBytes(const QByteArray &bytes)
{
    QStringList parts;
    parts.reserve(bytes.size());
    for (unsigned char b : bytes) {
        parts << QStringLiteral("%1").arg(int(b), 2, 16, QLatin1Char('0')).toUpper();
    }
    return parts.join(QLatin1Char(' '));
}

QString formatModuleOffsetFromList(const QList<MemoryCheatEngine::ModuleInfo> &modules, quint64 address)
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

int normalizeWatchSize(int requested, bool is64Bit)
{
    if (requested <= 1) return 1;
    if (requested <= 2) return 2;
    if (requested <= 4) return 4;
    return is64Bit ? 8 : 4;
}

quint64 dr7LenBitsForSize(int watchSize)
{
    switch (watchSize) {
    case 1: return 0x0ULL; // 00b = 1 byte
    case 2: return 0x1ULL; // 01b = 2 bytes
    case 4: return 0x3ULL; // 11b = 4 bytes
    case 8: return 0x2ULL; // 10b = 8 bytes (x64 only)
    default: return 0x3ULL;
    }
}

void initZydis(ZydisDecoder *decoder, ZydisFormatter *formatter, bool is64Bit)
{
    ZydisDecoderInit(decoder,
                     is64Bit ? ZYDIS_MACHINE_MODE_LONG_64 : ZYDIS_MACHINE_MODE_LEGACY_32,
                     is64Bit ? ZYDIS_STACK_WIDTH_64 : ZYDIS_STACK_WIDTH_32);
    ZydisFormatterInit(formatter, ZYDIS_FORMATTER_STYLE_INTEL);
}

QString formatDecodedInstruction(const ZydisFormatter *formatter,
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

bool instructionWritesMemory(const ZydisDecodedInstruction &insn, const ZydisDecodedOperand *operands)
{
    for (ZyanU8 i = 0; i < insn.operand_count; ++i) {
        if (operands[i].type == ZYDIS_OPERAND_TYPE_MEMORY
            && (operands[i].actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0) {
            return true;
        }
    }
    return false;
}

bool isNegativeAddImmediate(const ZydisDecodedInstruction &insn, const ZydisDecodedOperand *operands)
{
    if (insn.mnemonic != ZYDIS_MNEMONIC_ADD) return false;
    for (ZyanU8 i = 0; i < insn.operand_count_visible; ++i) {
        if (operands[i].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            if (operands[i].imm.is_signed && operands[i].imm.value.s < 0) return true;
        }
    }
    return false;
}

QString classifyWriterInstruction(const ZydisDecodedInstruction &insn, const ZydisDecodedOperand *operands)
{
    if (isNegativeAddImmediate(insn, operands)) return QStringLiteral("decrease");
    switch (insn.mnemonic) {
    case ZYDIS_MNEMONIC_SUB:
    case ZYDIS_MNEMONIC_DEC:
    case ZYDIS_MNEMONIC_SBB:
    case ZYDIS_MNEMONIC_SUBSS:
    case ZYDIS_MNEMONIC_SUBSD:
    case ZYDIS_MNEMONIC_SUBPS:
    case ZYDIS_MNEMONIC_SUBPD:
    case ZYDIS_MNEMONIC_VSUBSS:
    case ZYDIS_MNEMONIC_VSUBSD:
    case ZYDIS_MNEMONIC_VSUBPS:
    case ZYDIS_MNEMONIC_VSUBPD:
    case ZYDIS_MNEMONIC_PSUBB:
    case ZYDIS_MNEMONIC_PSUBW:
    case ZYDIS_MNEMONIC_PSUBD:
    case ZYDIS_MNEMONIC_PSUBQ:
        return QStringLiteral("decrease");

    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_INC:
    case ZYDIS_MNEMONIC_ADC:
    case ZYDIS_MNEMONIC_XADD:
    case ZYDIS_MNEMONIC_ADDSS:
    case ZYDIS_MNEMONIC_ADDSD:
    case ZYDIS_MNEMONIC_ADDPS:
    case ZYDIS_MNEMONIC_ADDPD:
    case ZYDIS_MNEMONIC_VADDSS:
    case ZYDIS_MNEMONIC_VADDSD:
    case ZYDIS_MNEMONIC_VADDPS:
    case ZYDIS_MNEMONIC_VADDPD:
    case ZYDIS_MNEMONIC_PADDB:
    case ZYDIS_MNEMONIC_PADDW:
    case ZYDIS_MNEMONIC_PADDD:
    case ZYDIS_MNEMONIC_PADDQ:
        return QStringLiteral("increase");

    case ZYDIS_MNEMONIC_MOV:
    case ZYDIS_MNEMONIC_MOVSS:
    case ZYDIS_MNEMONIC_MOVSD:
    case ZYDIS_MNEMONIC_VMOVSS:
    case ZYDIS_MNEMONIC_VMOVSD:
    case ZYDIS_MNEMONIC_MOVAPS:
    case ZYDIS_MNEMONIC_MOVUPS:
    case ZYDIS_MNEMONIC_MOVD:
    case ZYDIS_MNEMONIC_MOVQ:
    case ZYDIS_MNEMONIC_MOVSX:
    case ZYDIS_MNEMONIC_MOVZX:
    case ZYDIS_MNEMONIC_XCHG:
    case ZYDIS_MNEMONIC_STOSB:
    case ZYDIS_MNEMONIC_STOSW:
    case ZYDIS_MNEMONIC_STOSD:
    case ZYDIS_MNEMONIC_STOSQ:
        return QStringLiteral("write");

    default:
        return QStringLiteral("other");
    }
}

QString normalizeAsmForAsmTk(const QString &raw)
{
    // AsmTK's tokenizer treats ';' as a comment delimiter (like NASM/MASM), while callers and LLMs
    // commonly write inline multi-instruction sequences like "nop; nop" or "xor eax, eax; ret".
    // Convert ';' outside string literals and '//' comments into newlines.
    QString out;
    out.reserve(raw.size() + 8);
    bool inSingle = false;
    bool inDouble = false;
    bool inLineComment = false;
    for (int i = 0; i < raw.size(); ++i) {
        const QChar c = raw.at(i);
        if (inLineComment) {
            out.append(c);
            if (c == QLatin1Char('\n')) inLineComment = false;
            continue;
        }
        if (!inSingle && !inDouble && c == QLatin1Char('/') && i + 1 < raw.size() && raw.at(i + 1) == QLatin1Char('/')) {
            inLineComment = true;
            out.append(c);
            continue;
        }
        if (c == QLatin1Char('\'') && !inDouble) {
            inSingle = !inSingle;
            out.append(c);
            continue;
        }
        if (c == QLatin1Char('"') && !inSingle) {
            inDouble = !inDouble;
            out.append(c);
            continue;
        }
        if (!inSingle && !inDouble && c == QLatin1Char(';')) {
            out.append(QLatin1Char('\n'));
            continue;
        }
        out.append(c);
    }
    return out;
}

class CapturingAsmJitErrorHandler final : public asmjit::ErrorHandler
{
public:
    asmjit::Error lastError = asmjit::Error::kOk;
    QString message;

    void handle_error(asmjit::Error err, const char *msg, asmjit::BaseEmitter *) override
    {
        lastError = err;
        message = msg ? QString::fromUtf8(msg) : QString::fromLatin1(asmjit::DebugUtils::error_as_string(err));
    }
};

bool assembleWithAsmJit(const QString &asmCode,
                        quint64 baseAddress,
                        bool is64Bit,
                        QByteArray *outBytes,
                        QString *errMsg)
{
    if (!outBytes) return false;
    outBytes->clear();

    const QString normalized = normalizeAsmForAsmTk(asmCode).trimmed();
    if (normalized.isEmpty()) {
        if (errMsg) *errMsg = QStringLiteral("Assembly code is empty.");
        return false;
    }

    asmjit::Environment env(is64Bit ? asmjit::Arch::kX64 : asmjit::Arch::kX86);
    asmjit::CodeHolder code;
    asmjit::Error err = code.init(env, baseAddress);
    if (err != asmjit::Error::kOk) {
        if (errMsg) *errMsg = QString::fromLatin1(asmjit::DebugUtils::error_as_string(err));
        return false;
    }

    CapturingAsmJitErrorHandler errHandler;
    code.set_error_handler(&errHandler);

    asmjit::x86::Assembler assembler(&code);
    asmtk::AsmParser parser(&assembler);

    const QByteArray utf8 = normalized.toUtf8();
    err = parser.parse(utf8.constData(), size_t(utf8.size()));
    if (err != asmjit::Error::kOk) {
        if (errMsg) {
            *errMsg = errHandler.message.isEmpty()
                ? QString::fromLatin1(asmjit::DebugUtils::error_as_string(err))
                : errHandler.message;
        }
        return false;
    }

    err = code.flatten();
    if (err == asmjit::Error::kOk) err = code.resolve_cross_section_fixups();
    if (err != asmjit::Error::kOk) {
        if (errMsg) {
            *errMsg = errHandler.message.isEmpty()
                ? QString::fromLatin1(asmjit::DebugUtils::error_as_string(err))
                : errHandler.message;
        }
        return false;
    }

    if (code.has_unresolved_fixups()) {
        if (errMsg) *errMsg = QStringLiteral("Assembly references an unresolved label or symbol.");
        return false;
    }

    err = code.relocate_to_base(baseAddress);
    if (err != asmjit::Error::kOk) {
        if (errMsg) {
            *errMsg = errHandler.message.isEmpty()
                ? QString::fromLatin1(asmjit::DebugUtils::error_as_string(err))
                : errHandler.message;
        }
        return false;
    }

    const asmjit::Section *textSec = code.text_section();
    if (!textSec || textSec->buffer().size() == 0) {
        if (errMsg) *errMsg = QStringLiteral("Assembly produced 0 machine-code bytes.");
        return false;
    }

    const auto &buf = textSec->buffer();
    *outBytes = QByteArray(reinterpret_cast<const char *>(buf.data()), int(buf.size()));
    return true;
}

QString disassembleBufferSummary(const QByteArray &bytes, quint64 baseAddress, bool is64Bit, int *insnCountOut = nullptr)
{
    ZydisDecoder decoder{};
    ZydisFormatter formatter{};
    initZydis(&decoder, &formatter, is64Bit);

    QStringList lines;
    size_t offset = 0;
    int count = 0;
    while (offset < size_t(bytes.size())) {
        ZydisDecodedInstruction insn{};
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT]{};
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(
                &decoder,
                reinterpret_cast<const ZyanU8 *>(bytes.constData()) + offset,
                size_t(bytes.size()) - offset,
                &insn,
                operands)) || insn.length == 0) {
            lines << QStringLiteral("db 0x%1").arg(int(static_cast<unsigned char>(bytes[int(offset)])), 2, 16, QLatin1Char('0')).toUpper();
            ++offset;
            ++count;
            continue;
        }
        lines << formatDecodedInstruction(&formatter, insn, operands, baseAddress + offset);
        offset += insn.length;
        ++count;
    }
    if (insnCountOut) *insnCountOut = count;
    return lines.join(QStringLiteral("; "));
}

#ifdef Q_OS_WIN
bool readRemoteMemory(HANDLE hProc, quint64 address, void *buf, size_t size, size_t *gotOut = nullptr)
{
    if (!hProc || !buf || size == 0) return false;
    SIZE_T got = 0;
    const BOOL ok = ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(address), buf, size, &got);
    if (gotOut) *gotOut = size_t(got);
    return ok != FALSE && got == size;
}

QByteArray readRemoteWindow(HANDLE hProc, quint64 startAddr, size_t maxBytes, quint64 *actualStartOut = nullptr)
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

bool writeCodeBytesProtected(HANDLE hProc, quint64 address, const QByteArray &bytes, QString *errOut = nullptr)
{
    if (!hProc || bytes.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("invalid-patch-arguments");
        return false;
    }
    DWORD oldProtect = 0;
    if (!VirtualProtectEx(hProc, reinterpret_cast<LPVOID>(address), size_t(bytes.size()), PAGE_EXECUTE_READWRITE, &oldProtect)) {
        if (errOut) {
            *errOut = QStringLiteral("VirtualProtectEx failed at %1 (Win32 error %2).")
                          .arg(MemoryCheatEngine::formatAddress(address)).arg(GetLastError());
        }
        return false;
    }
    SIZE_T written = 0;
    const BOOL ok = WriteProcessMemory(hProc, reinterpret_cast<LPVOID>(address), bytes.constData(), size_t(bytes.size()), &written);
    const DWORD writeErr = ok ? 0 : GetLastError();

    DWORD dummyProtect = 0;
    VirtualProtectEx(hProc, reinterpret_cast<LPVOID>(address), size_t(bytes.size()), oldProtect, &dummyProtect);
    FlushInstructionCache(hProc, reinterpret_cast<LPCVOID>(address), size_t(bytes.size()));

    if (!ok || written != size_t(bytes.size())) {
        if (errOut) {
            *errOut = QStringLiteral("WriteProcessMemory failed at %1 (Win32 error %2).")
                          .arg(MemoryCheatEngine::formatAddress(address)).arg(writeErr);
        }
        return false;
    }
    return true;
}

std::vector<DWORD> enumerateProcessThreads(DWORD pid)
{
    std::vector<DWORD> tids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return tids;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.dwSize >= FIELD_OFFSET(THREADENTRY32, th32OwnerProcessID) + sizeof(te.th32OwnerProcessID)
                && te.th32OwnerProcessID == pid) {
                tids.push_back(te.th32ThreadID);
            }
            te.dwSize = sizeof(te);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return tids;
}

DWORD suspendTargetThread(HANDLE hThread, bool is64Bit)
{
    return is64Bit ? SuspendThread(hThread) : Wow64SuspendThread(hThread);
}

bool setThreadDr0Handle(HANDLE hThread, quint64 watchAddr, int watchSize, bool is64Bit, bool enable, bool needSuspend)
{
    if (!hThread) return false;

    bool suspended = false;
    if (needSuspend) {
        if (suspendTargetThread(hThread, is64Bit) == DWORD(-1)) {
            return false;
        }
        suspended = true;
    }

    bool ok = false;
    const quint64 dr7ClearMask = ~(0x3ULL | (0xFULL << 16));
    const quint64 lenBits = dr7LenBitsForSize(watchSize);
    const quint64 dr7EnableBits = 0x1ULL | (((lenBits << 2) | 0x1ULL) << 16); // L0=1, RW0=01 (write), LEN0=lenBits

    if (is64Bit) {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(hThread, &ctx)) {
            if (enable) {
                ctx.Dr0 = watchAddr;
                ctx.Dr6 = 0;
                ctx.Dr7 = (ctx.Dr7 & dr7ClearMask) | dr7EnableBits;
            } else {
                // Clear Dr0/Dr7 to prevent future traps while preserving Dr6 so drainQueuedDebugEvents()
                // can accurately distinguish already-queued DR0 traps (Dr6 & 1) from game VEH single-steps.
                ctx.Dr0 = 0;
                ctx.Dr7 &= dr7ClearMask;
            }
            ok = SetThreadContext(hThread, &ctx) != FALSE;
        }
    } else {
        WOW64_CONTEXT ctx{};
        ctx.ContextFlags = WOW64_CONTEXT_DEBUG_REGISTERS;
        if (Wow64GetThreadContext(hThread, &ctx)) {
            const DWORD mask32 = static_cast<DWORD>(dr7ClearMask);
            const DWORD enable32 = static_cast<DWORD>(dr7EnableBits);
            if (enable) {
                ctx.Dr0 = static_cast<DWORD>(watchAddr & 0xFFFFFFFFULL);
                ctx.Dr6 = 0;
                ctx.Dr7 = (ctx.Dr7 & mask32) | enable32;
            } else {
                ctx.Dr0 = 0;
                ctx.Dr7 &= mask32;
            }
            ok = Wow64SetThreadContext(hThread, &ctx) != FALSE;
        }
    }

    if (suspended) ResumeThread(hThread);
    return ok;
}

bool setThreadDr0(DWORD tid, quint64 watchAddr, int watchSize, bool is64Bit, bool enable, bool needSuspend)
{
    const DWORD access = THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | (needSuspend ? THREAD_SUSPEND_RESUME : 0);
    HANDLE hThread = OpenThread(access, FALSE, tid);
    if (!hThread) return false;
    const bool ok = setThreadDr0Handle(hThread, watchAddr, watchSize, is64Bit, enable, needSuspend);
    CloseHandle(hThread);
    return ok;
}

struct CapturedHit {
    quint64 trapRip = 0;
    int hitCount = 0;
    QJsonObject registers;
};

struct DebugDetachGuard {
    DWORD pid = 0;
    bool is64Bit = true;
    bool attached = false;
    bool initialBreakHandled = false;
    bool hasPendingEvent = false;
    DWORD pendingPid = 0;
    DWORD pendingTid = 0;
    DWORD pendingContinueStatus = DBG_CONTINUE;

    void drainQueuedDebugEvents()
    {
        DEBUG_EVENT ev{};
        while (WaitForDebugEvent(&ev, 0)) {
            if (ev.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT && ev.u.CreateProcessInfo.hFile)
                CloseHandle(ev.u.CreateProcessInfo.hFile);
            else if (ev.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT && ev.u.LoadDll.hFile)
                CloseHandle(ev.u.LoadDll.hFile);

            DWORD status = DBG_CONTINUE;
            if (ev.dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
                const DWORD code = ev.u.Exception.ExceptionRecord.ExceptionCode;
                if (!initialBreakHandled && (code == EXCEPTION_BREAKPOINT || code == kStatusWx86Breakpoint)) {
                    initialBreakHandled = true;
                    status = DBG_CONTINUE;
                } else if (code == EXCEPTION_SINGLE_STEP || code == kStatusWx86SingleStep) {
                    bool ours = false;
                    HANDLE hThread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, ev.dwThreadId);
                    if (hThread) {
                        if (is64Bit) {
                            CONTEXT ctx{};
                            ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                            if (GetThreadContext(hThread, &ctx) && (ctx.Dr6 & 0x1ULL) != 0) {
                                ours = true;
                                ctx.Dr6 = 0;
                                SetThreadContext(hThread, &ctx);
                            }
                        } else {
                            WOW64_CONTEXT ctx{};
                            ctx.ContextFlags = WOW64_CONTEXT_DEBUG_REGISTERS;
                            if (Wow64GetThreadContext(hThread, &ctx) && (ctx.Dr6 & 0x1u) != 0) {
                                ours = true;
                                ctx.Dr6 = 0;
                                Wow64SetThreadContext(hThread, &ctx);
                            }
                        }
                        CloseHandle(hThread);
                    }
                    status = ours ? DBG_CONTINUE : DBG_EXCEPTION_NOT_HANDLED;
                } else {
                    status = DBG_EXCEPTION_NOT_HANDLED;
                }
            }
            ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, status);
        }
    }

    void disarmAllThreads(bool processFrozenByDebugEvent)
    {
        if (!attached) return;
        const auto tids = enumerateProcessThreads(pid);
        if (processFrozenByDebugEvent) {
            for (DWORD tid : tids) {
                setThreadDr0(tid, 0, 4, is64Bit, false, false);
            }
            return;
        }
        // Suspend all threads while clearing DR0/DR7 and draining any queued debug events
        std::vector<HANDLE> suspendedHandles;
        suspendedHandles.reserve(tids.size());
        for (DWORD tid : tids) {
            HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tid);
            if (!h) continue;
            if (suspendTargetThread(h, is64Bit) != DWORD(-1)) {
                setThreadDr0Handle(h, 0, 4, is64Bit, false, false);
                suspendedHandles.push_back(h);
            } else {
                CloseHandle(h);
            }
        }
        drainQueuedDebugEvents();
        for (HANDLE h : suspendedHandles) {
            ResumeThread(h);
            CloseHandle(h);
        }
    }

    ~DebugDetachGuard()
    {
        if (!attached) return;
        if (hasPendingEvent) {
            disarmAllThreads(true);
            ContinueDebugEvent(pendingPid, pendingTid, pendingContinueStatus);
            hasPendingEvent = false;
            drainQueuedDebugEvents();
        } else {
            disarmAllThreads(false);
        }
        DebugActiveProcessStop(pid);
        attached = false;
    }
};

struct DecodedEntry {
    quint64 address = 0;
    QByteArray bytes;
    QString text;
    ZydisDecodedInstruction insn{};
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT]{};
};

QJsonObject buildWriterAnalysisJson(HANDLE hProc,
                                    bool is64Bit,
                                    const QList<MemoryCheatEngine::ModuleInfo> &modules,
                                    const CapturedHit &hit,
                                    const QString &intent)
{
    ZydisDecoder decoder{};
    ZydisFormatter formatter{};
    initZydis(&decoder, &formatter, is64Bit);

    const quint64 trapRip = hit.trapRip;
    quint64 windowStart = trapRip;
    QByteArray preBuf;
    const quint64 pageOffset = trapRip & 0xFFFu;
    std::vector<quint64> lookbacks{48u, 32u, 24u, 16u, 8u};
    if (pageOffset > 0 && pageOffset < 48u) {
        lookbacks.push_back(pageOffset);
    }
    std::sort(lookbacks.begin(), lookbacks.end(), std::greater<quint64>());
    lookbacks.erase(std::unique(lookbacks.begin(), lookbacks.end()), lookbacks.end());
    for (quint64 candBack : lookbacks) {
        if (candBack == 0 || candBack > trapRip) continue;
        QByteArray buf(int(candBack), Qt::Uninitialized);
        if (readRemoteMemory(hProc, trapRip - candBack, buf.data(), size_t(candBack))) {
            windowStart = trapRip - candBack;
            preBuf = std::move(buf);
            break;
        }
    }
    const QByteArray postBuf = readRemoteWindow(hProc, trapRip, 48u);

    // Find best instruction sequence inside preBuf landing cleanly at trapRip
    std::vector<DecodedEntry> bestBefore;
    int bestScore = -1;
    const size_t preLen = size_t(preBuf.size());

    if (preLen > 0) {
        const auto *raw = reinterpret_cast<const ZyanU8 *>(preBuf.constData());
        for (size_t startOff = 0; startOff < preLen; ++startOff) {
            std::vector<DecodedEntry> chain;
            size_t cur = startOff;
            bool valid = true;
            while (cur < preLen) {
                DecodedEntry e{};
                e.address = windowStart + cur;
                if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, raw + cur, preLen - cur, &e.insn, e.operands))
                    || e.insn.length == 0
                    || cur + e.insn.length > preLen) {
                    valid = false;
                    break;
                }
                e.bytes = preBuf.mid(int(cur), int(e.insn.length));
                e.text = formatDecodedInstruction(&formatter, e.insn, e.operands, e.address);
                cur += e.insn.length;
                chain.push_back(std::move(e));
            }
            if (!valid || cur != preLen || chain.empty()) continue;

            const auto &last = chain.back();
            const bool memWrite = instructionWritesMemory(last.insn, last.operands);
            const int score = (memWrite ? 10000 : 0) + int(chain.size()) * 10 + int(preLen - startOff);
            if (score > bestScore) {
                bestScore = score;
                bestBefore = std::move(chain);
            }
        }
    }

    // Decode up to 8 instructions starting at trapRip
    std::vector<DecodedEntry> afterList;
    if (!postBuf.isEmpty()) {
        const auto *raw = reinterpret_cast<const ZyanU8 *>(postBuf.constData());
        size_t cur = 0;
        while (cur < size_t(postBuf.size()) && afterList.size() < 8) {
            DecodedEntry e{};
            e.address = trapRip + cur;
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, raw + cur, size_t(postBuf.size()) - cur, &e.insn, e.operands))
                || e.insn.length == 0) {
                break;
            }
            e.bytes = postBuf.mid(int(cur), int(e.insn.length));
            e.text = formatDecodedInstruction(&formatter, e.insn, e.operands, e.address);
            cur += e.insn.length;
            afterList.push_back(std::move(e));
        }
    }

    QJsonArray contextDisasm;
    DecodedEntry writerEntry{};
    bool hasWriter = !bestBefore.empty();
    if (hasWriter) {
        writerEntry = bestBefore.back();
        const size_t keepBefore = bestBefore.size() > 7 ? bestBefore.size() - 7 : 0;
        for (size_t i = keepBefore; i < bestBefore.size(); ++i) {
            const auto &e = bestBefore[i];
            const bool isWriter = (i + 1 == bestBefore.size());
            contextDisasm.append(QJsonObject{
                {"address", MemoryCheatEngine::formatAddress(e.address)},
                {"moduleOffset", formatModuleOffsetFromList(modules, e.address)},
                {"bytesHex", formatHexBytes(e.bytes)},
                {"length", int(e.bytes.size())},
                {"instruction", e.text},
                {"isWriter", isWriter}
            });
        }
    }
    for (const auto &e : afterList) {
        contextDisasm.append(QJsonObject{
            {"address", MemoryCheatEngine::formatAddress(e.address)},
            {"moduleOffset", formatModuleOffsetFromList(modules, e.address)},
            {"bytesHex", formatHexBytes(e.bytes)},
            {"length", int(e.bytes.size())},
            {"instruction", e.text},
            {"isWriter", false}
        });
    }

    const quint64 writerAddr = hasWriter ? writerEntry.address : trapRip;
    const QString writerModOff = formatModuleOffsetFromList(modules, writerAddr);
    const QString category = hasWriter ? classifyWriterInstruction(writerEntry.insn, writerEntry.operands)
                                       : QStringLiteral("other");
    const QString writerInsnText = hasWriter ? writerEntry.text : QStringLiteral("(unable to decode)");
    const QString writerBytesHex = hasWriter ? formatHexBytes(writerEntry.bytes) : QString();
    const int writerLen = hasWriter ? int(writerEntry.bytes.size()) : 0;

    // Build intent-aware patch recommendations
    QJsonArray recommendations;
    if (hasWriter && writerLen > 0) {
        const QString cleanIntent = intent.trimmed().toLower();
        QString summary;
        QString riskNote;

        if (category == QStringLiteral("decrease")) {
            if (cleanIntent == QStringLiteral("god_mode")) {
                summary = QStringLiteral("NOP this decrease instruction (%1) to prevent HP/health loss.").arg(writerInsnText);
            } else if (cleanIntent == QStringLiteral("no_spend")) {
                summary = QStringLiteral("NOP this decrease instruction (%1) so currency/resources are not deducted.").arg(writerInsnText);
            } else if (cleanIntent == QStringLiteral("infinite_ammo")) {
                summary = QStringLiteral("NOP this decrease instruction (%1) so ammo/consumables never decrement.").arg(writerInsnText);
            } else {
                summary = QStringLiteral("NOP this decrease instruction (%1) to stop the value from decreasing.").arg(writerInsnText);
            }
            riskNote = QStringLiteral("Reversible with revert_patch or detach(). If this code is shared with enemies/NPCs, they may also stop losing this stat.");
        } else if (category == QStringLiteral("write")) {
            summary = QStringLiteral("NOP this store instruction (%1) to prevent the new value from being written back.").arg(writerInsnText);
            riskNote = QStringLiteral("This is a generic write/store instruction; NOPing it may also prevent legitimate increases (healing/earning) or affect other entities sharing this function. Inspect contextDisassembly or use custom_asm if needed.");
        } else if (category == QStringLiteral("increase")) {
            summary = QStringLiteral("This instruction increases the value (%1); usually keep it intact unless you want to block growth.").arg(writerInsnText);
            riskNote = QStringLiteral("Captured an increase instruction — make sure you triggered a decrease/spend event if you wanted to stop loss.");
        } else {
            summary = QStringLiteral("NOP this instruction (%1) to suppress writes at %2.").arg(writerInsnText, writerModOff.isEmpty() ? MemoryCheatEngine::formatAddress(writerAddr) : writerModOff);
            riskNote = QStringLiteral("Verify surrounding instructions in contextDisassembly before patching; reversible via revert_patch.");
        }

        if (category != QStringLiteral("increase")) {
            recommendations.append(QJsonObject{
                {"patch_action", QStringLiteral("nop_instruction")},
                {"address", MemoryCheatEngine::formatAddress(writerAddr)},
                {"moduleOffset", writerModOff},
                {"instruction", writerInsnText},
                {"length", writerLen},
                {"summary", summary},
                {"riskNote", riskNote}
            });
        }
    }

    return QJsonObject{
        {"writerAddress", MemoryCheatEngine::formatAddress(writerAddr)},
        {"trapAddress", MemoryCheatEngine::formatAddress(trapRip)},
        {"moduleOffset", writerModOff},
        {"hitCount", hit.hitCount},
        {"instruction", writerInsnText},
        {"bytesHex", writerBytesHex},
        {"length", writerLen},
        {"category", category},
        {"registers", hit.registers},
        {"contextDisassembly", contextDisasm},
        {"recommendations", recommendations}
    };
}
#endif

} // namespace

// ============================================================================
// Hardware Write Breakpoint Analysis (DR0 + Zydis)
// ============================================================================
QJsonObject MemoryCodePatcher::analyzeValueWriter(void *duplicatedReadHandle,
                                                  qint64 pid,
                                                  bool is64Bit,
                                                  const QList<MemoryCheatEngine::ModuleInfo> &modules,
                                                  quint64 address,
                                                  int watchSize,
                                                  const QString &intent,
                                                  int timeoutMs,
                                                  const std::atomic<bool> *cancelFlag)
{
#ifdef Q_OS_WIN
    struct ScopedReadHandle {
        HANDLE h = nullptr;
        ~ScopedReadHandle()
        {
            if (h && h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
            }
        }
    } readHandleGuard{static_cast<HANDLE>(duplicatedReadHandle)};

    if (!readHandleGuard.h || pid <= 0) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    if (address == 0) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-address")}};
    }

    const int effWatchSize = normalizeWatchSize(watchSize, is64Bit);
    const quint64 alignedAddr = address & ~quint64(effWatchSize - 1);
    const int clampedTimeout = qBound(500, timeoutMs, 30000);
    const QString effIntent = intent.trimmed().isEmpty() ? QStringLiteral("inspect_writer") : intent.trimmed().toLower();

    struct ThreadOutcome {
        bool attachFailed = false;
        DWORD win32Err = 0;
        bool timedOut = false;
        bool cancelled = false;
        bool processExited = false;
        int totalHits = 0;
        QHash<quint64, CapturedHit> hitsByRip;
    };

    ThreadOutcome outcome;
    std::thread dbgThread([&]() {
        const DWORD targetPid = DWORD(pid);
        if (!DebugActiveProcess(targetPid)) {
            outcome.attachFailed = true;
            outcome.win32Err = GetLastError();
            return;
        }
        DebugSetProcessKillOnExit(FALSE);

        DebugDetachGuard guard;
        guard.pid = targetPid;
        guard.is64Bit = is64Bit;
        guard.attached = true;

        QElapsedTimer timer;
        timer.start();
        bool initialBreakHandled = false;
        bool armed = false;
        qint64 firstHitMs = -1;

        while (true) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                outcome.cancelled = true;
                break;
            }
            const qint64 elapsed = timer.elapsed();
            if (outcome.totalHits > 0 && (outcome.totalHits >= 8 || (firstHitMs >= 0 && elapsed - firstHitMs >= 250))) {
                break;
            }
            if (elapsed >= clampedTimeout) {
                outcome.timedOut = (outcome.totalHits == 0);
                break;
            }

            const DWORD waitMs = DWORD(qMin<qint64>(50, qMax<qint64>(1, clampedTimeout - elapsed)));
            DEBUG_EVENT ev{};
            if (!WaitForDebugEvent(&ev, waitMs)) {
                const DWORD err = GetLastError();
                if (err == ERROR_SEM_TIMEOUT) {
                    continue;
                }
                break;
            }

            guard.hasPendingEvent = true;
            guard.pendingPid = ev.dwProcessId;
            guard.pendingTid = ev.dwThreadId;
            guard.pendingContinueStatus = DBG_CONTINUE;

            DWORD continueStatus = DBG_CONTINUE;
            bool stopNow = false;

            switch (ev.dwDebugEventCode) {
            case CREATE_PROCESS_DEBUG_EVENT:
                if (ev.u.CreateProcessInfo.hFile) CloseHandle(ev.u.CreateProcessInfo.hFile);
                break;

            case LOAD_DLL_DEBUG_EVENT:
                if (ev.u.LoadDll.hFile) CloseHandle(ev.u.LoadDll.hFile);
                break;

            case CREATE_THREAD_DEBUG_EVENT:
                if (armed) {
                    setThreadDr0(ev.dwThreadId, alignedAddr, effWatchSize, is64Bit, true, false);
                }
                break;

            case EXIT_PROCESS_DEBUG_EVENT:
                outcome.processExited = true;
                stopNow = true;
                break;

            case EXCEPTION_DEBUG_EVENT: {
                const DWORD code = ev.u.Exception.ExceptionRecord.ExceptionCode;
                if (!initialBreakHandled && (code == EXCEPTION_BREAKPOINT || code == kStatusWx86Breakpoint)) {
                    initialBreakHandled = true;
                    guard.initialBreakHandled = true;
                    // All debuggee threads are paused during this debug event; arm DR0 across all of them atomically
                    const auto tids = enumerateProcessThreads(targetPid);
                    for (DWORD tid : tids) {
                        setThreadDr0(tid, alignedAddr, effWatchSize, is64Bit, true, false);
                    }
                    armed = true;
                    continueStatus = DBG_CONTINUE;
                } else if (code == EXCEPTION_SINGLE_STEP || code == kStatusWx86SingleStep) {
                    HANDLE hThread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, ev.dwThreadId);
                    bool matchedDr0 = false;
                    if (hThread) {
                        if (is64Bit) {
                            CONTEXT ctx{};
                            ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_DEBUG_REGISTERS;
                            if (GetThreadContext(hThread, &ctx) && (ctx.Dr6 & 0x1ULL) != 0) {
                                matchedDr0 = true;
                                const quint64 trapRip = ctx.Rip;
                                auto &entry = outcome.hitsByRip[trapRip];
                                entry.trapRip = trapRip;
                                entry.hitCount += 1;
                                if (entry.registers.isEmpty()) {
                                    entry.registers = QJsonObject{
                                        {"rax", MemoryCheatEngine::formatAddress(ctx.Rax)},
                                        {"rbx", MemoryCheatEngine::formatAddress(ctx.Rbx)},
                                        {"rcx", MemoryCheatEngine::formatAddress(ctx.Rcx)},
                                        {"rdx", MemoryCheatEngine::formatAddress(ctx.Rdx)},
                                        {"rsi", MemoryCheatEngine::formatAddress(ctx.Rsi)},
                                        {"rdi", MemoryCheatEngine::formatAddress(ctx.Rdi)},
                                        {"rbp", MemoryCheatEngine::formatAddress(ctx.Rbp)},
                                        {"rsp", MemoryCheatEngine::formatAddress(ctx.Rsp)},
                                        {"r8",  MemoryCheatEngine::formatAddress(ctx.R8)},
                                        {"r9",  MemoryCheatEngine::formatAddress(ctx.R9)},
                                        {"r10", MemoryCheatEngine::formatAddress(ctx.R10)},
                                        {"r11", MemoryCheatEngine::formatAddress(ctx.R11)}
                                    };
                                }
                                ctx.Dr6 = 0;
                                ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                                SetThreadContext(hThread, &ctx);
                            }
                        } else {
                            WOW64_CONTEXT ctx{};
                            ctx.ContextFlags = WOW64_CONTEXT_CONTROL | WOW64_CONTEXT_INTEGER | WOW64_CONTEXT_DEBUG_REGISTERS;
                            if (Wow64GetThreadContext(hThread, &ctx) && (ctx.Dr6 & 0x1u) != 0) {
                                matchedDr0 = true;
                                const quint64 trapRip = ctx.Eip;
                                auto &entry = outcome.hitsByRip[trapRip];
                                entry.trapRip = trapRip;
                                entry.hitCount += 1;
                                if (entry.registers.isEmpty()) {
                                    entry.registers = QJsonObject{
                                        {"eax", MemoryCheatEngine::formatAddress(ctx.Eax)},
                                        {"ebx", MemoryCheatEngine::formatAddress(ctx.Ebx)},
                                        {"ecx", MemoryCheatEngine::formatAddress(ctx.Ecx)},
                                        {"edx", MemoryCheatEngine::formatAddress(ctx.Edx)},
                                        {"esi", MemoryCheatEngine::formatAddress(ctx.Esi)},
                                        {"edi", MemoryCheatEngine::formatAddress(ctx.Edi)},
                                        {"ebp", MemoryCheatEngine::formatAddress(ctx.Ebp)},
                                        {"esp", MemoryCheatEngine::formatAddress(ctx.Esp)}
                                    };
                                }
                                ctx.Dr6 = 0;
                                ctx.ContextFlags = WOW64_CONTEXT_DEBUG_REGISTERS;
                                Wow64SetThreadContext(hThread, &ctx);
                            }
                        }
                        CloseHandle(hThread);
                    }

                    if (matchedDr0) {
                        outcome.totalHits += 1;
                        if (firstHitMs < 0) firstHitMs = timer.elapsed();
                        continueStatus = DBG_CONTINUE;
                        if (outcome.totalHits >= 8 || (timer.elapsed() - firstHitMs >= 250)) {
                            // Keep pending event open so DebugDetachGuard disarms DR0 while all threads are frozen
                            guard.pendingContinueStatus = continueStatus;
                            stopNow = true;
                        }
                    } else {
                        continueStatus = DBG_EXCEPTION_NOT_HANDLED;
                    }
                } else {
                    // Forward game's own SEH/VEH exceptions untouched
                    continueStatus = DBG_EXCEPTION_NOT_HANDLED;
                }
                break;
            }

            default:
                continueStatus = DBG_CONTINUE;
                break;
            }

            guard.pendingContinueStatus = continueStatus;
            if (stopNow) {
                break;
            }
            ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, continueStatus);
            guard.hasPendingEvent = false;
        }
        // DebugDetachGuard::~DebugDetachGuard() atomically disarms DR0/DR6/DR7 on all threads and calls DebugActiveProcessStop!
    });

    dbgThread.join();

    if (outcome.attachFailed) {
        QString hint;
        if (outcome.win32Err == ERROR_ACCESS_DENIED) {
            hint = QStringLiteral("DebugActiveProcess denied (Win32 error 5). Another debugger may already be attached, or the target requires administrator privileges / has debugger protection.");
        } else {
            hint = QStringLiteral("DebugActiveProcess failed for PID %1 (Win32 error %2).").arg(pid).arg(outcome.win32Err);
        }
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("debug-attach-failed")},
            {"win32Error", qint64(outcome.win32Err)},
            {"hint", hint}
        };
    }

    QList<CapturedHit> sortedHits = outcome.hitsByRip.values();
    std::sort(sortedHits.begin(), sortedHits.end(), [](const CapturedHit &a, const CapturedHit &b) {
        return a.hitCount > b.hitCount;
    });

    QJsonArray writers;
    HANDLE hProc = readHandleGuard.h;
    for (const auto &hit : sortedHits) {
        writers.append(buildWriterAnalysisJson(hProc, is64Bit, modules, hit, effIntent));
    }

    QString nextAction = QStringLiteral("ready_to_patch");
    QString guidance;
    if (outcome.processExited) {
        nextAction = QStringLiteral("process_exited");
        guidance = QStringLiteral("The target process exited while watching for writes.");
    } else if (outcome.cancelled) {
        nextAction = QStringLiteral("cancelled");
        guidance = QStringLiteral("Write watch was cancelled before capturing a writer.");
    } else if (writers.isEmpty()) {
        nextAction = QStringLiteral("ask_user_to_trigger_event");
        guidance = QStringLiteral("No instruction wrote to this address within %1 ms. Ask the user to trigger the event in-game (e.g., take damage, spend currency, or fire ammo) while calling mem_analyze_value_writer again.").arg(clampedTimeout);
    } else {
        guidance = QStringLiteral("Captured %1 writer instruction(s). Review category and recommendations, then call mem_apply_code_patch (single confirmation card) to apply a safe reversible patch.").arg(writers.size());
    }

    return QJsonObject{
        {"ok", true},
        {"address", MemoryCheatEngine::formatAddress(address)},
        {"watchedAddress", MemoryCheatEngine::formatAddress(alignedAddr)},
        {"moduleOffset", formatModuleOffsetFromList(modules, address)},
        {"watchSize", effWatchSize},
        {"intent", effIntent},
        {"timedOut", outcome.timedOut},
        {"cancelled", outcome.cancelled},
        {"totalHits", outcome.totalHits},
        {"writers", writers},
        {"next_action", nextAction},
        {"guidance", guidance}
    };
#else
    Q_UNUSED(duplicatedReadHandle);
    Q_UNUSED(pid);
    Q_UNUSED(is64Bit);
    Q_UNUSED(modules);
    Q_UNUSED(address);
    Q_UNUSED(watchSize);
    Q_UNUSED(intent);
    Q_UNUSED(timeoutMs);
    Q_UNUSED(cancelFlag);
    return QJsonObject{{"ok", false}, {"error", QStringLiteral("unsupported-platform")}};
#endif
}

// ============================================================================
// Boundary-Aligned Code Patching (Zydis + AsmJit + AsmTK)
// ============================================================================
MemoryCodePatcher::PlannedPatch MemoryCodePatcher::planPatch(void *processHandle,
                                                             bool is64Bit,
                                                             const QList<MemoryCheatEngine::ModuleInfo> &modules,
                                                             const QJsonObject &params) const
{
    PlannedPatch plan;
#ifdef Q_OS_WIN
    if (!processHandle) {
        plan.error = QStringLiteral("mem-not-attached");
        return plan;
    }

    const QString action = params.value("action").toString().trimmed().toLower();
    plan.action = action;

    if (action != QStringLiteral("nop_instruction") && action != QStringLiteral("custom_asm")) {
        plan.error = QStringLiteral("invalid-patch-action");
        plan.hint = QStringLiteral("Use action \"nop_instruction\", \"custom_asm\", \"revert_patch\", \"revert_all\", or \"list_patches\".");
        return plan;
    }

    quint64 address = 0;
    if (!MemoryCheatEngine::parseAddress(params.value("address"), &address) || address == 0) {
        plan.error = QStringLiteral("invalid-address");
        plan.hint = QStringLiteral("Provide a valid hex instruction address returned by mem_analyze_value_writer.");
        return plan;
    }
    plan.address = address;
    plan.moduleOffset = formatModuleOffsetFromList(modules, address);

    QByteArray assembled;
    if (action == QStringLiteral("custom_asm")) {
        const QString asmCode = params.value("asm_code").toString();
        QString asmErr;
        if (!assembleWithAsmJit(asmCode, address, is64Bit, &assembled, &asmErr)) {
            plan.error = QStringLiteral("asm-assemble-failed");
            plan.hint = asmErr;
            return plan;
        }
    }

    const size_t minNeeded = action == QStringLiteral("nop_instruction") ? 1u : size_t(assembled.size());
    const size_t readSize = qMin<size_t>(qMax<size_t>(minNeeded + 64u, 64u), 256u);

    HANDLE hProc = static_cast<HANDLE>(processHandle);
    const QByteArray targetBytes = readRemoteWindow(hProc, address, readSize);
    if (size_t(targetBytes.size()) < minNeeded) {
        plan.error = QStringLiteral("code-read-failed");
        plan.hint = QStringLiteral("Failed to read executable bytes at %1.").arg(MemoryCheatEngine::formatAddress(address));
        return plan;
    }

    // Walk exact Zydis instruction boundaries starting at address
    ZydisDecoder decoder{};
    ZydisFormatter formatter{};
    initZydis(&decoder, &formatter, is64Bit);

    const auto *raw = reinterpret_cast<const ZyanU8 *>(targetBytes.constData());
    size_t covered = 0;
    int insnsReplaced = 0;
    QStringList origAsmLines;

    while (covered < minNeeded) {
        ZydisDecodedInstruction insn{};
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT]{};
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, raw + covered, size_t(targetBytes.size()) - covered, &insn, operands))
            || insn.length == 0) {
            plan.error = QStringLiteral("zydis-decode-failed");
            plan.hint = QStringLiteral("Could not decode a valid x86/x64 instruction boundary at %1.")
                            .arg(MemoryCheatEngine::formatAddress(address + covered));
            return plan;
        }
        origAsmLines << formatDecodedInstruction(&formatter, insn, operands, address + covered);
        covered += insn.length;
        ++insnsReplaced;
        if (action == QStringLiteral("nop_instruction")) break;
    }

    if (covered < minNeeded) {
        plan.error = QStringLiteral("code-boundary-insufficient");
        plan.hint = QStringLiteral("Assembled code (%1 bytes) exceeded readable instruction span at %2.")
                        .arg(minNeeded).arg(MemoryCheatEngine::formatAddress(address));
        return plan;
    }

    // Prevent double-patching an overlapping range without reverting first
    const quint64 newEnd = address + covered;
    for (const auto &rec : m_patches) {
        const quint64 recEnd = rec.address + quint64(rec.originalBytes.size());
        if (address < recEnd && rec.address < newEnd) {
            plan.error = QStringLiteral("address-already-patched");
            plan.existingPatchId = rec.id;
            plan.hint = QStringLiteral("Address range overlaps active patch %1 (%2). Revert %1 first before applying another patch here.")
                            .arg(rec.id, rec.moduleOffset.isEmpty() ? MemoryCheatEngine::formatAddress(rec.address) : rec.moduleOffset);
            return plan;
        }
    }

    plan.originalBytes = targetBytes.left(int(covered));
    plan.originalAsm = origAsmLines.join(QStringLiteral("; "));
    plan.instructionsReplaced = insnsReplaced;

    if (action == QStringLiteral("nop_instruction")) {
        plan.patchedBytes = QByteArray(int(covered), char(0x90));
    } else {
        plan.patchedBytes = assembled;
        if (size_t(plan.patchedBytes.size()) < covered) {
            plan.patchedBytes.append(int(covered - size_t(plan.patchedBytes.size())), char(0x90));
        }
    }
    plan.patchedAsm = disassembleBufferSummary(plan.patchedBytes, address, is64Bit);
    plan.ok = true;
    return plan;
#else
    Q_UNUSED(processHandle);
    Q_UNUSED(is64Bit);
    Q_UNUSED(modules);
    Q_UNUSED(params);
    plan.error = QStringLiteral("unsupported-platform");
    return plan;
#endif
}

QJsonObject MemoryCodePatcher::previewCodePatch(void *processHandle,
                                                bool is64Bit,
                                                const QList<MemoryCheatEngine::ModuleInfo> &modules,
                                                const QJsonObject &params) const
{
    const QString action = params.value("action").toString().trimmed().toLower();
    if (action == QStringLiteral("list_patches")) {
        return QJsonObject{{"ok", true}, {"action", action}, {"patches", listPatches()}};
    }
    if (action == QStringLiteral("revert_patch")) {
        const QString patchId = params.value("patch_id").toString().trimmed();
        for (const auto &rec : m_patches) {
            if (rec.id == patchId) {
                return QJsonObject{
                    {"ok", true},
                    {"action", action},
                    {"patchId", rec.id},
                    {"address", MemoryCheatEngine::formatAddress(rec.address)},
                    {"moduleOffset", rec.moduleOffset},
                    {"oldAsm", rec.patchedAsm},
                    {"newAsm", rec.originalAsm},
                    {"oldBytesHex", formatHexBytes(rec.patchedBytes)},
                    {"newBytesHex", formatHexBytes(rec.originalBytes)},
                    {"byteLength", rec.originalBytes.size()}
                };
            }
        }
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("patch-not-found")},
            {"patchId", patchId},
            {"hint", QStringLiteral("Patch ID \"%1\" was not found. Call mem_apply_code_patch with action=\"list_patches\" to see active patches.").arg(patchId)}
        };
    }
    if (action == QStringLiteral("revert_all")) {
        return QJsonObject{
            {"ok", true},
            {"action", action},
            {"activePatchCount", m_patches.size()},
            {"patches", listPatches()}
        };
    }

    const PlannedPatch plan = planPatch(processHandle, is64Bit, modules, params);
    if (!plan.ok) {
        QJsonObject out{{"ok", false}, {"error", plan.error}};
        if (!plan.hint.isEmpty()) out["hint"] = plan.hint;
        if (!plan.existingPatchId.isEmpty()) out["existingPatchId"] = plan.existingPatchId;
        return out;
    }

    return QJsonObject{
        {"ok", true},
        {"action", plan.action},
        {"address", MemoryCheatEngine::formatAddress(plan.address)},
        {"moduleOffset", plan.moduleOffset},
        {"oldAsm", plan.originalAsm},
        {"newAsm", plan.patchedAsm},
        {"oldBytesHex", formatHexBytes(plan.originalBytes)},
        {"newBytesHex", formatHexBytes(plan.patchedBytes)},
        {"byteLength", plan.patchedBytes.size()},
        {"instructionsReplaced", plan.instructionsReplaced}
    };
}

QJsonObject MemoryCodePatcher::applyCodePatch(void *processHandle,
                                              bool is64Bit,
                                              const QList<MemoryCheatEngine::ModuleInfo> &modules,
                                              const QJsonObject &params)
{
    const QString action = params.value("action").toString().trimmed().toLower();
    if (action == QStringLiteral("list_patches")) {
        return QJsonObject{{"ok", true}, {"action", action}, {"patches", listPatches()}};
    }
    if (action == QStringLiteral("revert_patch")) {
        return revertPatch(processHandle, params.value("patch_id").toString().trimmed());
    }
    if (action == QStringLiteral("revert_all")) {
        return revertAllPatches(processHandle);
    }

#ifdef Q_OS_WIN
    const PlannedPatch plan = planPatch(processHandle, is64Bit, modules, params);
    if (!plan.ok) {
        QJsonObject out{{"ok", false}, {"error", plan.error}};
        if (!plan.hint.isEmpty()) out["hint"] = plan.hint;
        if (!plan.existingPatchId.isEmpty()) out["existingPatchId"] = plan.existingPatchId;
        return out;
    }

    HANDLE hProc = static_cast<HANDLE>(processHandle);
    QString writeErr;
    if (!writeCodeBytesProtected(hProc, plan.address, plan.patchedBytes, &writeErr)) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("code-write-failed")},
            {"hint", writeErr}
        };
    }

    // Independent readback verification
    QByteArray readback(plan.patchedBytes.size(), Qt::Uninitialized);
    const bool verified = readRemoteMemory(hProc, plan.address, readback.data(), size_t(readback.size()))
        && readback == plan.patchedBytes;

    PatchRecord rec;
    rec.id = QStringLiteral("patch_%1").arg(m_nextPatchSeq++);
    rec.address = plan.address;
    rec.moduleOffset = plan.moduleOffset;
    rec.originalBytes = plan.originalBytes;
    rec.patchedBytes = plan.patchedBytes;
    rec.originalAsm = plan.originalAsm;
    rec.patchedAsm = plan.patchedAsm;
    rec.action = plan.action;
    m_patches.append(rec);

    return QJsonObject{
        {"ok", true},
        {"action", plan.action},
        {"patchId", rec.id},
        {"address", MemoryCheatEngine::formatAddress(rec.address)},
        {"moduleOffset", rec.moduleOffset},
        {"oldAsm", rec.originalAsm},
        {"newAsm", rec.patchedAsm},
        {"oldBytesHex", formatHexBytes(rec.originalBytes)},
        {"newBytesHex", formatHexBytes(rec.patchedBytes)},
        {"byteLength", rec.patchedBytes.size()},
        {"instructionsReplaced", plan.instructionsReplaced},
        {"verified", verified},
        {"activePatchCount", m_patches.size()}
    };
#else
    Q_UNUSED(processHandle);
    Q_UNUSED(is64Bit);
    Q_UNUSED(modules);
    return QJsonObject{{"ok", false}, {"error", QStringLiteral("unsupported-platform")}};
#endif
}

QJsonObject MemoryCodePatcher::revertPatch(void *processHandle, const QString &patchId)
{
#ifdef Q_OS_WIN
    if (!processHandle) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    int idx = -1;
    for (int i = 0; i < m_patches.size(); ++i) {
        if (m_patches[i].id == patchId) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("patch-not-found")},
            {"patchId", patchId},
            {"hint", QStringLiteral("Patch ID \"%1\" was not found in active patches.").arg(patchId)}
        };
    }

    const PatchRecord rec = m_patches[idx];
    HANDLE hProc = static_cast<HANDLE>(processHandle);

    // Live-byte verification: never overwrite code that was externally modified or remapped
    QByteArray liveBytes(rec.patchedBytes.size(), Qt::Uninitialized);
    const bool readOk = readRemoteMemory(hProc, rec.address, liveBytes.data(), size_t(liveBytes.size()));
    if (readOk && liveBytes == rec.originalBytes) {
        m_patches.removeAt(idx);
        return QJsonObject{
            {"ok", true},
            {"action", QStringLiteral("revert_patch")},
            {"patchId", rec.id},
            {"address", MemoryCheatEngine::formatAddress(rec.address)},
            {"moduleOffset", rec.moduleOffset},
            {"restoredAsm", rec.originalAsm},
            {"restoredBytesHex", formatHexBytes(rec.originalBytes)},
            {"alreadyRestored", true},
            {"verified", true},
            {"activePatchCount", m_patches.size()}
        };
    }
    if (!readOk || liveBytes != rec.patchedBytes) {
        const QString msg = !readOk
            ? QStringLiteral("Cannot read live code bytes at %1; refusing to overwrite possibly unmapped or remapped memory.")
                  .arg(MemoryCheatEngine::formatAddress(rec.address))
            : QStringLiteral("Live bytes at %1 (%2) differ from expected patched bytes (%3); refusing to overwrite modified or remapped code.")
                  .arg(MemoryCheatEngine::formatAddress(rec.address), formatHexBytes(liveBytes), formatHexBytes(rec.patchedBytes));
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("patch-bytes-changed")},
            {"message", msg},
            {"hint", msg},
            {"patchId", rec.id},
            {"address", MemoryCheatEngine::formatAddress(rec.address)},
            {"moduleOffset", rec.moduleOffset},
            {"expectedPatchedBytesHex", formatHexBytes(rec.patchedBytes)},
            {"actualLiveBytesHex", readOk ? formatHexBytes(liveBytes) : QString()},
            {"activePatchCount", m_patches.size()}
        };
    }

    QString writeErr;
    if (!writeCodeBytesProtected(hProc, rec.address, rec.originalBytes, &writeErr)) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("code-revert-failed")},
            {"patchId", rec.id},
            {"hint", writeErr}
        };
    }

    QByteArray readback(rec.originalBytes.size(), Qt::Uninitialized);
    const bool verified = readRemoteMemory(hProc, rec.address, readback.data(), size_t(readback.size()))
        && readback == rec.originalBytes;
    m_patches.removeAt(idx);

    return QJsonObject{
        {"ok", true},
        {"action", QStringLiteral("revert_patch")},
        {"patchId", rec.id},
        {"address", MemoryCheatEngine::formatAddress(rec.address)},
        {"moduleOffset", rec.moduleOffset},
        {"restoredAsm", rec.originalAsm},
        {"restoredBytesHex", formatHexBytes(rec.originalBytes)},
        {"verified", verified},
        {"activePatchCount", m_patches.size()}
    };
#else
    Q_UNUSED(processHandle);
    Q_UNUSED(patchId);
    return QJsonObject{{"ok", false}, {"error", QStringLiteral("unsupported-platform")}};
#endif
}

QJsonObject MemoryCodePatcher::revertAllPatches(void *processHandle)
{
#ifdef Q_OS_WIN
    if (m_patches.isEmpty()) {
        return QJsonObject{
            {"ok", true},
            {"action", QStringLiteral("revert_all")},
            {"revertedCount", 0},
            {"skippedCount", 0},
            {"failedCount", 0},
            {"activePatchCount", 0}
        };
    }
    if (!processHandle) {
        const int dropped = m_patches.size();
        m_patches.clear();
        return QJsonObject{
            {"ok", true},
            {"action", QStringLiteral("revert_all")},
            {"revertedCount", 0},
            {"skippedCount", 0},
            {"droppedCount", dropped},
            {"activePatchCount", 0}
        };
    }

    HANDLE hProc = static_cast<HANDLE>(processHandle);
    int reverted = 0;
    int skipped = 0;
    int failed = 0;
    QJsonArray rows;
    for (int i = m_patches.size() - 1; i >= 0; --i) {
        const PatchRecord rec = m_patches[i];
        QByteArray liveBytes(rec.patchedBytes.size(), Qt::Uninitialized);
        const bool readOk = readRemoteMemory(hProc, rec.address, liveBytes.data(), size_t(liveBytes.size()));
        if (readOk && liveBytes == rec.originalBytes) {
            ++reverted;
            rows.append(QJsonObject{
                {"patchId", rec.id},
                {"address", MemoryCheatEngine::formatAddress(rec.address)},
                {"moduleOffset", rec.moduleOffset},
                {"alreadyRestored", true},
                {"verified", true},
                {"ok", true}
            });
            m_patches.removeAt(i);
            continue;
        }
        if (!readOk || liveBytes != rec.patchedBytes) {
            const QString msg = !readOk
                ? QStringLiteral("Cannot read live code bytes at %1; skipped to avoid corrupting unmapped/remapped memory.")
                      .arg(MemoryCheatEngine::formatAddress(rec.address))
                : QStringLiteral("Live bytes at %1 (%2) differ from expected patched bytes (%3); skipped to avoid corrupting modified/remapped code.")
                      .arg(MemoryCheatEngine::formatAddress(rec.address), formatHexBytes(liveBytes), formatHexBytes(rec.patchedBytes));
            ++skipped;
            ++failed;
            rows.append(QJsonObject{
                {"patchId", rec.id},
                {"address", MemoryCheatEngine::formatAddress(rec.address)},
                {"moduleOffset", rec.moduleOffset},
                {"ok", false},
                {"skipped", true},
                {"error", QStringLiteral("patch-bytes-changed")},
                {"message", msg}
            });
            continue;
        }

        QString writeErr;
        if (writeCodeBytesProtected(hProc, rec.address, rec.originalBytes, &writeErr)) {
            QByteArray readback(rec.originalBytes.size(), Qt::Uninitialized);
            const bool verified = readRemoteMemory(hProc, rec.address, readback.data(), size_t(readback.size()))
                && readback == rec.originalBytes;
            ++reverted;
            rows.append(QJsonObject{
                {"patchId", rec.id},
                {"address", MemoryCheatEngine::formatAddress(rec.address)},
                {"moduleOffset", rec.moduleOffset},
                {"verified", verified},
                {"ok", true}
            });
            m_patches.removeAt(i);
        } else {
            ++failed;
            rows.append(QJsonObject{
                {"patchId", rec.id},
                {"address", MemoryCheatEngine::formatAddress(rec.address)},
                {"ok", false},
                {"error", writeErr}
            });
        }
    }
    return QJsonObject{
        {"ok", failed == 0},
        {"action", QStringLiteral("revert_all")},
        {"revertedCount", reverted},
        {"skippedCount", skipped},
        {"failedCount", failed},
        {"results", rows},
        {"activePatchCount", m_patches.size()}
    };
#else
    Q_UNUSED(processHandle);
    m_patches.clear();
    return QJsonObject{{"ok", false}, {"error", QStringLiteral("unsupported-platform")}};
#endif
}

QJsonArray MemoryCodePatcher::listPatches() const
{
    QJsonArray arr;
    for (const auto &rec : m_patches) {
        arr.append(QJsonObject{
            {"patchId", rec.id},
            {"action", rec.action},
            {"address", MemoryCheatEngine::formatAddress(rec.address)},
            {"moduleOffset", rec.moduleOffset},
            {"oldAsm", rec.originalAsm},
            {"newAsm", rec.patchedAsm},
            {"oldBytesHex", formatHexBytes(rec.originalBytes)},
            {"newBytesHex", formatHexBytes(rec.patchedBytes)},
            {"byteLength", rec.patchedBytes.size()}
        });
    }
    return arr;
}

void MemoryCodePatcher::clearRecords()
{
    m_patches.clear();
}
