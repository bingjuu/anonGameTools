#include "MemoryCodePatcher.h"
#include "MemoryCodePatcherInternal.h"

#include <QStringList>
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
#endif

using namespace mempatch_detail;

namespace {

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
#endif

} // namespace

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
