#include "MemoryCodePatcher.h"
#include "MemoryCodePatcherInternal.h"

#include <QElapsedTimer>
#include <QHash>
#include <QStringList>
#include <algorithm>
#include <cstdint>
#include <thread>
#include <vector>

#include <Zydis.h>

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

using namespace mempatch_detail;

namespace {

constexpr DWORD kStatusWx86Breakpoint = 0x4000001Fu;
constexpr DWORD kStatusWx86SingleStep = 0x4000001Eu;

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

#ifdef Q_OS_WIN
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
