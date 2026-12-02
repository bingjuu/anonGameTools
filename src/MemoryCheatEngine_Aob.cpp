#include "MemoryCheatEngineInternal.h"

#include <QRegularExpression>

using namespace memory_cheat_detail;

// ============================================================================
// AOB scanning, pointer chains & CE-style hardware write breakpoints / patching
// ============================================================================
QJsonObject MemoryCheatEngine::scanAob(const QString &pattern, const QString &moduleName, int limit) const
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    const int maxResults = qBound(1, limit, 200);
    const QStringList tokens = pattern.trimmed().split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (tokens.isEmpty()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-aob-pattern")}, {"hint", QStringLiteral("Provide space-separated hex bytes with optional ?? wildcards, e.g. \"48 8B ?? ?? 89 43 10\".")}};
    }

    std::vector<quint8> bytes;
    std::vector<bool> mask; // true = exact match, false = wildcard
    bytes.reserve(size_t(tokens.size()));
    mask.reserve(size_t(tokens.size()));
    int firstFixed = -1;
    for (int i = 0; i < tokens.size(); ++i) {
        const QString &tok = tokens[i];
        if (tok == QStringLiteral("?") || tok == QStringLiteral("??") || tok == QStringLiteral("**")) {
            bytes.push_back(0);
            mask.push_back(false);
            continue;
        }
        if (tok.size() != 2) {
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-aob-pattern")}, {"hint", QStringLiteral("Invalid token \"%1\" in AOB pattern; each byte must be 2 hex digits or ??.").arg(tok)}};
        }
        bool ok = false;
        const uint val = tok.toUInt(&ok, 16);
        if (!ok || val > 0xFFu) {
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-aob-pattern")}, {"hint", QStringLiteral("Invalid hex byte \"%1\" in AOB pattern.").arg(tok)}};
        }
        if (firstFixed < 0) firstFixed = i;
        bytes.push_back(static_cast<quint8>(val));
        mask.push_back(true);
    }
    if (firstFixed < 0) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-aob-pattern")}, {"hint", QStringLiteral("AOB pattern must contain at least one non-wildcard byte.")}};
    }

#ifdef Q_OS_WIN
    quint64 rangeStart = 0;
    quint64 rangeEnd = 0;
    QString resolvedModule;
    if (!moduleName.trimmed().isEmpty()) {
        const QString wanted = moduleName.trimmed();
        bool found = false;
        for (const auto &m : std::as_const(m_modules)) {
            if (m.name.compare(wanted, Qt::CaseInsensitive) == 0) {
                rangeStart = m.base;
                rangeEnd = m.base + m.size;
                resolvedModule = m.name;
                found = true;
                break;
            }
        }
        if (!found) {
            for (const auto &m : std::as_const(m_modules)) {
                if (m.name.contains(wanted, Qt::CaseInsensitive)) {
                    rangeStart = m.base;
                    rangeEnd = m.base + m.size;
                    resolvedModule = m.name;
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("module-not-found")}, {"module", wanted}};
        }
    }

    const QList<MemoryRegionSlice> regions = enumerateRegions(static_cast<HANDLE>(m_processHandle), false, rangeStart, rangeEnd);
    const size_t patLen = bytes.size();
    const size_t overlap = patLen > 1 ? patLen - 1 : 0;
    std::vector<quint8> buf(kScanChunkBytes + overlap);
    const quint8 anchorByte = bytes[size_t(firstFixed)];

    QJsonArray matches;
    bool truncated = false;

    for (const auto &reg : regions) {
        if (matches.size() >= maxResults) { truncated = true; break; }
        size_t offset = 0;
        while (offset < reg.size) {
            if (matches.size() >= maxResults) { truncated = true; break; }
            const size_t scanLen = qMin(kScanChunkBytes, reg.size - offset);
            const size_t readLen = qMin(reg.size - offset, scanLen + overlap);
            size_t got = 0;
            if (readProcessBytes(reg.base + offset, buf.data(), readLen, &got) && got >= patLen) {
                const size_t validEnd = qMin(scanLen, got - patLen + 1);
                size_t searchPos = 0;
                while (searchPos < validEnd) {
                    const size_t anchorStart = searchPos + size_t(firstFixed);
                    const size_t anchorAvail = (validEnd - searchPos);
                    const void *hit = std::memchr(buf.data() + anchorStart, anchorByte, anchorAvail);
                    if (!hit) break;
                    const size_t foundAnchor = size_t(static_cast<const quint8 *>(hit) - buf.data());
                    const size_t candPos = foundAnchor - size_t(firstFixed);
                    bool fullMatch = true;
                    for (size_t k = 0; k < patLen; ++k) {
                        if (mask[k] && buf[candPos + k] != bytes[k]) {
                            fullMatch = false;
                            break;
                        }
                    }
                    if (fullMatch) {
                        const quint64 matchAddr = reg.base + offset + candPos;
                        const QByteArray matchedBytes(reinterpret_cast<const char *>(buf.data() + candPos), int(patLen));
                        matches.append(QJsonObject{
                            {"address", formatAddress(matchAddr)},
                            {"moduleOffset", formatModuleOffset(matchAddr)},
                            {"matchedHex", QString::fromLatin1(matchedBytes.toHex(' ').toUpper())}
                        });
                        if (matches.size() >= maxResults) { truncated = true; break; }
                    }
                    searchPos = candPos + 1;
                }
            }
            offset += scanLen;
        }
    }

    return QJsonObject{
        {"ok", true},
        {"pattern", pattern.trimmed()},
        {"module", resolvedModule},
        {"totalMatches", int(matches.size())},
        {"truncated", truncated},
        {"matches", matches}
    };
#else
    Q_UNUSED(moduleName);
    return QJsonObject{{"ok", false}, {"error", QStringLiteral("unsupported-platform")}};
#endif
}

QJsonObject MemoryCheatEngine::resolvePointerChain(const QString &moduleName, quint64 baseOffset,
                                                   const QList<qint64> &offsets, const QString &valueType) const
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }

    quint64 startAddress = 0;
    QString resolvedModule;
    if (!moduleName.trimmed().isEmpty()) {
        const QString wanted = moduleName.trimmed();
        bool found = false;
        for (const auto &m : std::as_const(m_modules)) {
            if (m.name.compare(wanted, Qt::CaseInsensitive) == 0) {
                startAddress = m.base + baseOffset;
                resolvedModule = m.name;
                found = true;
                break;
            }
        }
        if (!found) {
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("module-not-found")}, {"module", wanted}};
        }
    } else {
        // If baseOffset is already directly readable as an absolute address, use it; otherwise add mainModuleBase
        quint8 probe = 0;
        if (baseOffset >= 0x10000u && readProcessBytes(baseOffset, &probe, 1)) {
            startAddress = baseOffset;
        } else {
            startAddress = m_attached.mainModuleBase + baseOffset;
            resolvedModule = m_attached.name;
        }
    }

    const size_t ptrSize = m_is64Bit ? 8u : 4u;
    quint64 current = startAddress;
    QJsonArray steps;

    for (int i = 0; i < offsets.size(); ++i) {
        quint64 ptrVal = 0;
        if (ptrSize == 8u) {
            if (!readProcessBytes(current, &ptrVal, 8u)) {
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("pointer-read-failed")},
                    {"failedStep", i},
                    {"pointerAddress", formatAddress(current)},
                    {"steps", steps}
                };
            }
        } else {
            quint32 ptr32 = 0;
            if (!readProcessBytes(current, &ptr32, 4u)) {
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("pointer-read-failed")},
                    {"failedStep", i},
                    {"pointerAddress", formatAddress(current)},
                    {"steps", steps}
                };
            }
            ptrVal = quint64(ptr32);
        }
        if (ptrVal == 0) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("null-pointer-in-chain")},
                {"failedStep", i},
                {"pointerAddress", formatAddress(current)},
                {"steps", steps}
            };
        }
        const qint64 off = offsets[i];
        quint64 next = ptrVal + static_cast<quint64>(off);
        if (!m_is64Bit) next &= 0xFFFFFFFFULL;
        steps.append(QJsonObject{
            {"step", i},
            {"pointerAddress", formatAddress(current)},
            {"dereferenced", formatAddress(ptrVal)},
            {"offset", formatSignedOffset(off)},
            {"nextAddress", formatAddress(next)}
        });
        current = next;
    }

    QJsonObject out{
        {"ok", true},
        {"module", resolvedModule},
        {"baseAddress", formatAddress(startAddress)},
        {"address", formatAddress(current)},
        {"moduleOffset", formatModuleOffset(current)},
        {"pointerWidth", int(ptrSize)},
        {"steps", steps}
    };

    if (!valueType.trimmed().isEmpty()) {
        const QJsonObject valObj = readValue(current, valueType);
        out.insert(QStringLiteral("type"), valueType.trimmed().toLower());
        if (valObj.value(QStringLiteral("ok")).toBool()) {
            out.insert(QStringLiteral("value"), valObj.value(QStringLiteral("value")));
            out.insert(QStringLiteral("rawHex"), valObj.value(QStringLiteral("rawHex")));
        } else {
            out.insert(QStringLiteral("readError"), valObj.value(QStringLiteral("error")));
        }
    }
    return out;
}

// ============================================================================
// CE-style hardware write breakpoints & code patching delegation
// ============================================================================
MemoryCheatEngine::WriterAnalyzeSnapshot MemoryCheatEngine::snapshotForWriterAnalysis()
{
    WriterAnalyzeSnapshot snap;
    if (!isAttached()) {
        snap.error = QStringLiteral("mem-not-attached");
        return snap;
    }
#ifdef Q_OS_WIN
    refreshModules();
    HANDLE dupHandle = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(),
                         static_cast<HANDLE>(m_processHandle),
                         GetCurrentProcess(),
                         &dupHandle,
                         PROCESS_VM_READ | PROCESS_QUERY_INFORMATION,
                         FALSE,
                         0)) {
        snap.error = QStringLiteral("duplicate-handle-failed");
        return snap;
    }
    snap.ok = true;
    snap.readHandle = dupHandle;
    snap.pid = m_attached.pid;
    snap.is64Bit = m_is64Bit;
    snap.modules = m_modules;
    return snap;
#else
    snap.error = QStringLiteral("unsupported-platform");
    return snap;
#endif
}

QJsonObject MemoryCheatEngine::analyzeValueWriter(quint64 address, const QString &type,
                                                  const QString &intent, int timeoutMs,
                                                  const std::atomic<bool> *cancelFlag)
{
    WriterAnalyzeSnapshot snap = snapshotForWriterAnalysis();
    if (!snap.ok) {
        return QJsonObject{{"ok", false}, {"error", snap.error.isEmpty() ? QStringLiteral("mem-not-attached") : snap.error}};
    }
    ValueType vt = ValueType::I32;
    int watchSize = 4;
    if (parseValueType(type, &vt)) {
        const int sz = valueTypeByteSize(vt);
        if (sz > 0) watchSize = sz;
    }
    return MemoryCodePatcher::analyzeValueWriter(snap.readHandle, snap.pid, snap.is64Bit, snap.modules,
                                                 address, watchSize, intent, timeoutMs, cancelFlag);
}

QJsonObject MemoryCheatEngine::previewCodePatch(const QJsonObject &params) const
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    return m_patcher->previewCodePatch(m_processHandle, m_is64Bit, m_modules, params);
}

QJsonObject MemoryCheatEngine::applyCodePatch(const QJsonObject &params)
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    refreshModules();
    return m_patcher->applyCodePatch(m_processHandle, m_is64Bit, m_modules, params);
}

QJsonObject MemoryCheatEngine::revertCodePatch(const QString &patchId)
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    return m_patcher->revertPatch(m_processHandle, patchId);
}

QJsonObject MemoryCheatEngine::revertAllCodePatches()
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    return m_patcher->revertAllPatches(m_processHandle);
}

QJsonArray MemoryCheatEngine::listCodePatches() const
{
    if (!m_patcher) return {};
    return m_patcher->listPatches();
}
