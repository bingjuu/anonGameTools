#include "detail/MemoryCheatEngineInternal.h"

#include <QRegularExpression>
#include <algorithm>
#include <array>
#include <cstring>
#include <thread>
#include <vector>

using namespace memory_cheat_detail;

namespace {

int byteCommonnessScore(quint8 b)
{
    switch (b) {
    case 0x00:
    case 0xCC:
    case 0xFF:
    case 0x90:
        return 100;
    case 0x48:
    case 0x8B:
    case 0x89:
    case 0x4C:
    case 0x41:
    case 0x0F:
    case 0xE8:
    case 0x83:
    case 0x85:
    case 0x74:
    case 0x75:
    case 0x24:
    case 0x01:
    case 0x02:
    case 0x04:
    case 0x08:
    case 0x20:
    case 0x33:
    case 0xC3:
    case 0x05:
        return 60;
    default:
        if ((b >= 0x21 && b <= 0x7E) || (b >= 0x40 && b <= 0x5F))
            return 30;
        return 5;
    }
}

struct CompiledAobPattern {
    std::vector<quint8> bytes;
    std::vector<bool> mask;
    size_t patLen = 0;
    size_t rarestAnchorIdx = 0;
    size_t lastFixedIdx = 0;
    size_t bmhDefaultShift = 1;
    std::array<size_t, 256> bmhSkip{};
    std::vector<size_t> verifyOrderBmh;
    std::vector<size_t> verifyOrderAnchor;
    bool ok = false;
    QString errorHint;
};

CompiledAobPattern compileAobPattern(const QString &pattern)
{
    CompiledAobPattern p;
    static const QRegularExpression kWhitespaceRe(QStringLiteral("\\s+"));
    const QStringList tokens = pattern.trimmed().split(kWhitespaceRe, Qt::SkipEmptyParts);
    if (tokens.isEmpty()) {
        p.errorHint = QStringLiteral("Provide space-separated hex bytes with optional ?? wildcards, e.g. \"48 8B ?? ?? 89 43 10\".");
        return p;
    }

    p.bytes.reserve(size_t(tokens.size()));
    p.mask.reserve(size_t(tokens.size()));
    int firstFixed = -1;
    int lastFixed = -1;
    for (int i = 0; i < tokens.size(); ++i) {
        const QString &tok = tokens[i];
        if (tok == QStringLiteral("?") || tok == QStringLiteral("??") || tok == QStringLiteral("**")) {
            p.bytes.push_back(0);
            p.mask.push_back(false);
            continue;
        }
        if (tok.size() != 2) {
            p.errorHint = QStringLiteral("Invalid token \"%1\" in AOB pattern; each byte must be 2 hex digits or ??.").arg(tok);
            return p;
        }
        bool ok = false;
        const uint val = tok.toUInt(&ok, 16);
        if (!ok || val > 0xFFu) {
            p.errorHint = QStringLiteral("Invalid hex byte \"%1\" in AOB pattern.").arg(tok);
            return p;
        }
        if (firstFixed < 0) firstFixed = i;
        lastFixed = i;
        p.bytes.push_back(static_cast<quint8>(val));
        p.mask.push_back(true);
    }
    if (firstFixed < 0) {
        p.errorHint = QStringLiteral("AOB pattern must contain at least one non-wildcard byte.");
        return p;
    }

    p.patLen = p.bytes.size();
    p.lastFixedIdx = size_t(lastFixed);

    // Pick rarest fixed byte as anchor for memchr fallback & sort verification checks rarest-first.
    std::vector<size_t> fixedIndices;
    fixedIndices.reserve(p.patLen);
    int bestScore = 1000;
    p.rarestAnchorIdx = size_t(firstFixed);
    for (size_t i = 0; i < p.patLen; ++i) {
        if (!p.mask[i]) continue;
        fixedIndices.push_back(i);
        const int score = byteCommonnessScore(p.bytes[i]);
        if (score < bestScore) {
            bestScore = score;
            p.rarestAnchorIdx = i;
        }
    }

    std::sort(fixedIndices.begin(), fixedIndices.end(), [&](size_t a, size_t b) {
        const int sa = byteCommonnessScore(p.bytes[a]);
        const int sb = byteCommonnessScore(p.bytes[b]);
        return sa != sb ? (sa < sb) : (a > b);
    });

    p.verifyOrderBmh.reserve(fixedIndices.size());
    p.verifyOrderAnchor.reserve(fixedIndices.size());
    for (size_t idx : fixedIndices) {
        if (idx != p.lastFixedIdx) p.verifyOrderBmh.push_back(idx);
        if (idx != p.rarestAnchorIdx) p.verifyOrderAnchor.push_back(idx);
    }

    // Wildcard-aware Boyer-Moore-Horspool skip table anchored at lastFixedIdx.
    int lastWildBeforeLastFixed = -1;
    for (int i = lastFixed - 1; i >= 0; --i) {
        if (!p.mask[size_t(i)]) {
            lastWildBeforeLastFixed = i;
            break;
        }
    }
    p.bmhDefaultShift = size_t(lastFixed - lastWildBeforeLastFixed);
    p.bmhSkip.fill(p.bmhDefaultShift);
    for (int j = lastWildBeforeLastFixed + 1; j < lastFixed; ++j) {
        if (p.mask[size_t(j)]) {
            const size_t shift = size_t(lastFixed - j);
            if (shift < p.bmhSkip[p.bytes[size_t(j)]]) {
                p.bmhSkip[p.bytes[size_t(j)]] = shift;
            }
        }
    }

    p.ok = true;
    return p;
}

void scanCompiledAob(const quint8 *data, size_t size, size_t validEnd,
                     const CompiledAobPattern &pat, int limit,
                     QVector<size_t> &out, uint64_t *byteChecksOut = nullptr)
{
    if (!data || size < pat.patLen || validEnd == 0 || limit <= 0) return;
    const size_t clampedEnd = std::min(validEnd, size - pat.patLen + 1);
    uint64_t checks = 0;

    if (pat.bmhDefaultShift >= 3) {
        const size_t probeIdx = pat.lastFixedIdx;
        const quint8 probeByte = pat.bytes[probeIdx];
        size_t pos = 0;
        while (pos < clampedEnd && out.size() < limit) {
            const quint8 c = data[pos + probeIdx];
            ++checks;
            if (c == probeByte) {
                bool fullMatch = true;
                for (size_t k : pat.verifyOrderBmh) {
                    ++checks;
                    if (data[pos + k] != pat.bytes[k]) {
                        fullMatch = false;
                        break;
                    }
                }
                if (fullMatch) out.append(pos);
            }
            pos += pat.bmhSkip[c];
        }
    } else {
        const size_t anchorIdx = pat.rarestAnchorIdx;
        const quint8 anchorByte = pat.bytes[anchorIdx];
        size_t searchPos = 0;
        while (searchPos < clampedEnd && out.size() < limit) {
            const size_t anchorStart = searchPos + anchorIdx;
            const size_t anchorAvail = clampedEnd - searchPos;
            const void *hit = std::memchr(data + anchorStart, anchorByte, anchorAvail);
            if (!hit) {
                checks += anchorAvail;
                break;
            }
            const size_t foundAnchor = size_t(static_cast<const quint8 *>(hit) - data);
            checks += (foundAnchor - anchorStart + 1);
            const size_t candPos = foundAnchor - anchorIdx;
            bool fullMatch = true;
            for (size_t k : pat.verifyOrderAnchor) {
                ++checks;
                if (data[candPos + k] != pat.bytes[k]) {
                    fullMatch = false;
                    break;
                }
            }
            if (fullMatch) out.append(candPos);
            searchPos = candPos + 1;
        }
    }
    if (byteChecksOut) *byteChecksOut += checks;
}

} // namespace

// ============================================================================
// AOB scanning, pointer chains & CE-style hardware write breakpoints / patching
// ============================================================================
QVector<size_t> MemoryCheatEngine::scanAobBuffer(const quint8 *data, size_t size, const QString &pattern,
                                                 int limit, uint64_t *byteChecksOut)
{
    if (byteChecksOut) *byteChecksOut = 0;
    QVector<size_t> out;
    if (!data || size == 0 || limit <= 0) return out;
    const CompiledAobPattern compiled = compileAobPattern(pattern);
    if (!compiled.ok || size < compiled.patLen) return out;
    scanCompiledAob(data, size, size - compiled.patLen + 1, compiled, limit, out, byteChecksOut);
    return out;
}

QJsonObject MemoryCheatEngine::scanAob(const QString &pattern, const QString &moduleName, int limit) const
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    const int maxResults = qBound(1, limit, 200);
    const CompiledAobPattern compiled = compileAobPattern(pattern);
    if (!compiled.ok) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-aob-pattern")}, {"hint", compiled.errorHint}};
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

    HANDLE hProc = static_cast<HANDLE>(m_processHandle);
    const QList<MemoryRegionSlice> regions = enumerateRegions(hProc, false, rangeStart, rangeEnd);
    const size_t patLen = compiled.patLen;
    const size_t overlap = patLen > 1 ? patLen - 1 : 0;

    struct ChunkTask {
        quint64 base = 0;
        size_t scanLen = 0;
        size_t readLen = 0;
    };
    std::vector<ChunkTask> tasks;
    tasks.reserve(size_t(regions.size()));
    for (const auto &reg : regions) {
        size_t offset = 0;
        while (offset < reg.size) {
            const size_t scanLen = qMin(kScanChunkBytes, reg.size - offset);
            const size_t readLen = qMin(reg.size - offset, scanLen + overlap);
            if (readLen >= patLen) {
                tasks.push_back(ChunkTask{reg.base + offset, scanLen, readLen});
            }
            offset += scanLen;
        }
    }

    struct RawAobHit {
        quint64 address = 0;
        QByteArray matchedBytes;
    };

    QJsonArray matches;
    bool truncated = false;

    auto appendHit = [&](const RawAobHit &hit) {
        if (matches.size() >= maxResults) {
            truncated = true;
            return false;
        }
        matches.append(QJsonObject{
            {"address", formatAddress(hit.address)},
            {"moduleOffset", formatModuleOffset(hit.address)},
            {"matchedHex", QString::fromLatin1(hit.matchedBytes.toHex(' ').toUpper())}
        });
        return true;
    };

    auto scanOneChunk = [&](const ChunkTask &task, std::vector<quint8> &buf, std::vector<RawAobHit> &chunkOut) {
        chunkOut.clear();
        if (buf.size() < task.readLen) buf.resize(task.readLen);
        SIZE_T got = 0;
        const BOOL ok = ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(task.base), buf.data(), task.readLen, &got);
        if (!ok || got < patLen) return;
        const size_t validEnd = qMin(task.scanLen, size_t(got) - patLen + 1);
        QVector<size_t> offsets;
        scanCompiledAob(buf.data(), size_t(got), validEnd, compiled, maxResults + 1, offsets, nullptr);
        chunkOut.reserve(size_t(offsets.size()));
        for (size_t candPos : offsets) {
            chunkOut.push_back(RawAobHit{
                task.base + candPos,
                QByteArray(reinterpret_cast<const char *>(buf.data() + candPos), int(patLen))
            });
        }
    };

    const size_t maxWorkers = std::min<size_t>(std::max<size_t>(1u, size_t(std::thread::hardware_concurrency())), 4u);
    if (tasks.size() < 4 || maxWorkers <= 1) {
        std::vector<quint8> buf(kScanChunkBytes + overlap);
        std::vector<RawAobHit> chunkHits;
        for (size_t i = 0; i < tasks.size(); ++i) {
            if (matches.size() >= maxResults) { truncated = true; break; }
            scanOneChunk(tasks[i], buf, chunkHits);
            for (const RawAobHit &h : chunkHits) {
                if (!appendHit(h)) break;
            }
            if (truncated) break;
        }
    } else {
        // Wave-batched parallel scan across disjoint chunks: merges in strict ascending task order.
        for (size_t waveStart = 0; waveStart < tasks.size(); waveStart += maxWorkers) {
            if (matches.size() >= maxResults) { truncated = true; break; }
            const size_t waveCount = std::min(maxWorkers, tasks.size() - waveStart);
            std::vector<std::vector<RawAobHit>> waveHits(waveCount);
            std::vector<std::thread> workers;
            workers.reserve(waveCount);
            struct WorkerJoinGuard {
                std::vector<std::thread> &threads;
                ~WorkerJoinGuard() noexcept {
                    for (auto &t : threads) {
                        if (t.joinable()) t.join();
                    }
                }
            } joinGuard{workers};
            for (size_t w = 0; w < waveCount; ++w) {
                workers.emplace_back([&, w, task = tasks[waveStart + w]]() {
                    std::vector<quint8> localBuf(task.readLen);
                    scanOneChunk(task, localBuf, waveHits[w]);
                });
            }
            for (auto &t : workers) {
                if (t.joinable()) t.join();
            }

            for (size_t w = 0; w < waveCount; ++w) {
                for (const RawAobHit &h : waveHits[w]) {
                    if (!appendHit(h)) break;
                }
                if (truncated) break;
            }
            if (truncated) break;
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
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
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
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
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
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    return m_patcher->previewCodePatch(m_processHandle, m_is64Bit, m_modules, params);
}

QJsonObject MemoryCheatEngine::applyCodePatch(const QJsonObject &params)
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    refreshModules();
    return m_patcher->applyCodePatch(m_processHandle, m_is64Bit, m_modules, params);
}

QJsonObject MemoryCheatEngine::revertCodePatch(const QString &patchId)
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    return m_patcher->revertPatch(m_processHandle, patchId);
}

QJsonObject MemoryCheatEngine::revertAllCodePatches()
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    return m_patcher->revertAllPatches(m_processHandle);
}

QJsonArray MemoryCheatEngine::listCodePatches() const
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!m_patcher) return {};
    return m_patcher->listPatches();
}
