#include "detail/MemoryCheatEngineInternal.h"

#include <chrono>

using namespace memory_cheat_detail;

// ============================================================================
// Direct Read / Write / Freeze (dedicated worker thread) / Revert
// ============================================================================
qsizetype MemoryCheatEngine::pushUndoEntry(quint64 address, ValueType type,
                                           const QByteArray &oldBytes, const QByteArray &newBytes)
{
    const auto it = m_undoIndexByAddr.constFind(address);
    const qsizetype prev = (it != m_undoIndexByAddr.constEnd()) ? it.value() : -1;
    const qsizetype idx = m_undoStack.size();
    m_undoStack.append(UndoEntry{address, type, oldBytes, newBytes, prev});
    m_undoIndexByAddr.insert(address, idx);
    return idx;
}

qsizetype MemoryCheatEngine::findLatestUndoIndex(quint64 address) const
{
    m_lastUndoLookupOps = 1;
    const auto it = m_undoIndexByAddr.constFind(address);
    return (it != m_undoIndexByAddr.constEnd()) ? it.value() : -1;
}

MemoryCheatEngine::UndoEntry MemoryCheatEngine::popUndoEntry()
{
    const UndoEntry entry = m_undoStack.takeLast();
    if (entry.prevSameAddrIdx >= 0) {
        m_undoIndexByAddr.insert(entry.address, entry.prevSameAddrIdx);
    } else {
        m_undoIndexByAddr.remove(entry.address);
    }
    return entry;
}

void MemoryCheatEngine::clearUndoStack()
{
    m_undoStack.clear();
    m_undoIndexByAddr.clear();
}

QJsonObject MemoryCheatEngine::readValue(quint64 address, const QString &type, int maxStringBytes) const
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    ValueType vt = ValueType::I32;
    if (!parseValueType(type, &vt)) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-value-type")}};
    }

    const int readBytes = isStringType(vt) ? qBound(2, maxStringBytes, 4096) : valueTypeByteSize(vt);
    QByteArray buf(readBytes, '\0');
    size_t got = 0;
    const bool ok = readProcessBytes(address, buf.data(), size_t(readBytes), &got);
    if (!ok && (!isStringType(vt) || got == 0)) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("read-memory-failed")},
            {"address", formatAddress(address)},
            {"hint", QStringLiteral("Address could not be read (unmapped, protected, or process exited).")}
        };
    }
    if (isStringType(vt) && got < size_t(readBytes))
        buf.truncate(int(got));

    return QJsonObject{
        {"ok", true},
        {"address", formatAddress(address)},
        {"type", valueTypeName(vt)},
        {"value", decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(buf.constData()), size_t(buf.size()))},
        {"rawHex", QString::fromLatin1(buf.toHex(' ').toUpper())},
        {"moduleOffset", formatModuleOffset(address)}
    };
}

QJsonObject MemoryCheatEngine::writeValue(quint64 address, const QString &type, const QJsonValue &value)
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    ValueType vt = ValueType::I32;
    if (!parseValueType(type, &vt)) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-value-type")}};
    }

    QByteArray newBytes;
    QString encodeErr;
    if (!encodeNumericValue(vt, value, &newBytes, &encodeErr)) {
        return QJsonObject{{"ok", false}, {"error", encodeErr}, {"address", formatAddress(address)}};
    }

    QByteArray oldBytes(newBytes.size(), '\0');
    if (!readProcessBytes(address, oldBytes.data(), size_t(oldBytes.size()))) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("prewrite-read-failed")},
            {"address", formatAddress(address)},
            {"hint", QStringLiteral("Could not read original memory before writing.")}
        };
    }

    if (!hasValidTaggedSlot(vt, reinterpret_cast<const quint8 *>(oldBytes.constData()), size_t(oldBytes.size()))) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("stale-tagged-slot")},
            {"address", formatAddress(address)},
            {"type", valueTypeName(vt)},
            {"message", QStringLiteral("Target slot no longer holds a valid V8 Smi / Ruby Fixnum (likely moved by GC); re-scan before writing.")}
        };
    }

    if (!writeProcessBytes(address, newBytes.constData(), size_t(newBytes.size()))) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("write-memory-failed")},
            {"address", formatAddress(address)},
            {"hint", QStringLiteral("WriteProcessMemory failed (address may be read-only or unmapped).")}
        };
    }

    QByteArray readBack(newBytes.size(), '\0');
    const bool readBackOk = readProcessBytes(address, readBack.data(), size_t(readBack.size()));
    const bool verified = readBackOk && (readBack == newBytes);

    pushUndoEntry(address, vt, oldBytes, newBytes);

    return QJsonObject{
        {"ok", true},
        {"verified", verified},
        {"address", formatAddress(address)},
        {"type", valueTypeName(vt)},
        {"before", decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(oldBytes.constData()), size_t(oldBytes.size()))},
        {"target", decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(newBytes.constData()), size_t(newBytes.size()))},
        {"after", readBackOk ? decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(readBack.constData()), size_t(readBack.size())) : QJsonValue()},
        {"moduleOffset", formatModuleOffset(address)},
        {"undoDepth", int(m_undoStack.size())}
    };
}

QJsonObject MemoryCheatEngine::setFreeze(quint64 address, const QString &type, const QJsonValue &value, int intervalMs)
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    ValueType vt = ValueType::I32;
    if (!parseValueType(type, &vt)) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-value-type")}};
    }

    QByteArray bytes;
    QString encodeErr;
    if (!encodeNumericValue(vt, value, &bytes, &encodeErr)) {
        return QJsonObject{{"ok", false}, {"error", encodeErr}, {"address", formatAddress(address)}};
    }

    const int clampedInterval = qBound(10, intervalMs, 5000);
    QJsonValue beforeVal;
    QJsonValue afterVal;
    bool verified = false;

    bool alreadyFrozen = false;
    {
        std::lock_guard<std::mutex> flk(m_freezeMutex);
        alreadyFrozen = m_freezes.contains(address);
    }

    if (!alreadyFrozen) {
        const QJsonObject initialWrite = writeValue(address, type, value);
        if (!initialWrite.value(QStringLiteral("ok")).toBool()) return initialWrite;
        beforeVal = initialWrite.value(QStringLiteral("before"));
        afterVal = initialWrite.value(QStringLiteral("after"));
        verified = initialWrite.value(QStringLiteral("verified")).toBool();
    } else {
        // Re-freezing an already frozen address: pre-read current value, preserve original undo bytes
        // (widening UndoEntry with any newly covered tail bytes BEFORE overwriting), write, and read back.
        QByteArray currentBytes(bytes.size(), '\0');
        if (!readProcessBytes(address, currentBytes.data(), size_t(currentBytes.size()))) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("prewrite-read-failed")},
                {"address", formatAddress(address)},
                {"hint", QStringLiteral("Could not read current memory before updating freeze.")}
            };
        }
        if (!hasValidTaggedSlot(vt, reinterpret_cast<const quint8 *>(currentBytes.constData()), size_t(currentBytes.size()))) {
            {
                std::lock_guard<std::mutex> flk(m_freezeMutex);
                m_freezes.remove(address);
            }
            m_freezeCv.notify_all();
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("stale-tagged-slot")},
                {"address", formatAddress(address)},
                {"type", valueTypeName(vt)},
                {"message", QStringLiteral("Target slot no longer holds a valid V8 Smi / Ruby Fixnum (likely moved by GC); re-scan before writing.")}
            };
        }
        beforeVal = decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(currentBytes.constData()), size_t(currentBytes.size()));

        if (!writeProcessBytes(address, bytes.constData(), size_t(bytes.size()))) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("write-memory-failed")},
                {"address", formatAddress(address)},
                {"hint", QStringLiteral("WriteProcessMemory failed (address may be read-only or unmapped).")}
            };
        }

        const qsizetype existingUndoIdx = findLatestUndoIndex(address);
        if (existingUndoIdx >= 0) {
            UndoEntry &undo = m_undoStack[existingUndoIdx];
            if (bytes.size() > undo.oldBytes.size()) {
                const int oldLen = int(undo.oldBytes.size());
                undo.oldBytes.append(currentBytes.constData() + oldLen, int(bytes.size()) - oldLen);
                undo.type = vt;
            }
            undo.newBytes = bytes;
        } else {
            pushUndoEntry(address, vt, currentBytes, bytes);
        }

        QByteArray readBack(bytes.size(), '\0');
        const bool readBackOk = readProcessBytes(address, readBack.data(), size_t(readBack.size()));
        verified = readBackOk && (readBack == bytes);
        afterVal = readBackOk
            ? decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(readBack.constData()), size_t(readBack.size()))
            : QJsonValue();
    }

    FreezeEntry entry;
    entry.address = address;
    entry.type = vt;
    entry.bytes = bytes;
    entry.displayValue = decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(bytes.constData()), size_t(bytes.size()));
    entry.intervalMs = clampedInterval;
    entry.lastWriteMs = m_freezeClock.elapsed();

    int activeCount = 0;
    {
        std::lock_guard<std::mutex> flk(m_freezeMutex);
        m_freezes.insert(address, entry);
        activeCount = int(m_freezes.size());
    }
    ensureFreezeWorkerStarted();
    m_freezeCv.notify_all();

    return QJsonObject{
        {"ok", true},
        {"verified", verified},
        {"address", formatAddress(address)},
        {"type", valueTypeName(vt)},
        {"value", entry.displayValue},
        {"before", beforeVal},
        {"after", afterVal},
        {"intervalMs", clampedInterval},
        {"moduleOffset", formatModuleOffset(address)},
        {"activeFreezeCount", activeCount}
    };
}

QJsonObject MemoryCheatEngine::unfreeze(quint64 address)
{
    bool removed = false;
    int remaining = 0;
    {
        std::lock_guard<std::mutex> flk(m_freezeMutex);
        removed = m_freezes.remove(address);
        remaining = int(m_freezes.size());
    }
    m_freezeCv.notify_all();
    return QJsonObject{
        {"ok", true},
        {"address", formatAddress(address)},
        {"removed", removed},
        {"activeFreezeCount", remaining}
    };
}

void MemoryCheatEngine::clearFreezes()
{
    {
        std::lock_guard<std::mutex> flk(m_freezeMutex);
        m_freezes.clear();
    }
    m_freezeCv.notify_all();
}

QJsonArray MemoryCheatEngine::listFreezes() const
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    QJsonArray out;
    if (!isAttached()) return out;
    QList<FreezeEntry> snapshot;
    {
        std::lock_guard<std::mutex> flk(m_freezeMutex);
        snapshot = m_freezes.values();
    }
    for (const auto &entry : std::as_const(snapshot)) {
        out.append(QJsonObject{
            {"address", formatAddress(entry.address)},
            {"type", valueTypeName(entry.type)},
            {"value", entry.displayValue},
            {"intervalMs", entry.intervalMs},
            {"moduleOffset", formatModuleOffset(entry.address)}
        });
    }
    return out;
}

void MemoryCheatEngine::ensureFreezeWorkerStarted()
{
#ifdef Q_OS_WIN
    if (!m_processHandle) return;
    if (m_freezeThread.joinable()) return;

    HANDLE dupHandle = nullptr;
    DWORD access = PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION;
    if (m_hasSynchronize) access |= SYNCHRONIZE;
    if (!DuplicateHandle(GetCurrentProcess(),
                         static_cast<HANDLE>(m_processHandle),
                         GetCurrentProcess(),
                         &dupHandle,
                         access,
                         FALSE,
                         0)) {
        return;
    }
    {
        std::lock_guard<std::mutex> flk(m_freezeMutex);
        m_freezeStop = false;
    }
    const bool hasSync = m_hasSynchronize;
    m_freezeThread = std::thread([this, dupHandle, hasSync]() {
        freezeWorkerLoop(dupHandle, hasSync);
    });
#endif
}

void MemoryCheatEngine::stopFreezeWorker()
{
    {
        std::lock_guard<std::mutex> flk(m_freezeMutex);
        m_freezeStop = true;
        m_freezes.clear();
    }
    m_freezeCv.notify_all();
    if (m_freezeThread.joinable()) {
        if (m_freezeThread.get_id() != std::this_thread::get_id()) {
            m_freezeThread.join();
        }
    }
}

void MemoryCheatEngine::freezeWorkerLoop(void *freezeHandle, bool hasSync)
{
#ifdef Q_OS_WIN
    HANDLE hProc = static_cast<HANDLE>(freezeHandle);
    if (!hProc) return;
    struct HandleCloser {
        HANDLE h = nullptr;
        ~HandleCloser() { if (h) CloseHandle(h); }
    } closer{hProc};

    struct DueItem {
        quint64 address = 0;
        ValueType type = ValueType::I32;
        QByteArray bytes;
    };

    QVector<DueItem> due;
    QVector<quint64> staleAddrs;

    while (true) {
        due.clear();
        staleAddrs.clear();
        {
            std::unique_lock<std::mutex> lk(m_freezeMutex);
            if (m_freezeStop) break;
            if (m_freezes.isEmpty()) {
                m_freezeCv.wait(lk, [this]() { return m_freezeStop || !m_freezes.isEmpty(); });
                continue;
            }
            const qint64 now = m_freezeClock.elapsed();
            qint64 minWaitMs = 250;
            for (auto it = m_freezes.cbegin(); it != m_freezes.cend(); ++it) {
                const qint64 elapsed = now - it->lastWriteMs;
                if (elapsed + 2 >= it->intervalMs) {
                    due.append(DueItem{it->address, it->type, it->bytes});
                } else {
                    const qint64 rem = qMax<qint64>(1, it->intervalMs - elapsed);
                    if (rem < minWaitMs) minWaitMs = rem;
                }
            }
            if (due.isEmpty()) {
                m_freezeCv.wait_for(lk, std::chrono::milliseconds(std::clamp<qint64>(minWaitMs, 1, 250)));
                continue;
            }
        }

        DWORD exitCode = 0;
        const bool alive = GetExitCodeProcess(hProc, &exitCode)
            && exitCode == STILL_ACTIVE
            && (!hasSync || WaitForSingleObject(hProc, 0) == WAIT_TIMEOUT);
        if (!alive) {
            std::lock_guard<std::mutex> lk(m_freezeMutex);
            m_freezes.clear();
            continue;
        }

        for (const auto &item : std::as_const(due)) {
            if (isTaggedValueType(item.type)) {
                quint8 liveBuf[4]{};
                SIZE_T got = 0;
                const BOOL rOk = ReadProcessMemory(
                    hProc, reinterpret_cast<LPCVOID>(item.address), liveBuf, sizeof(liveBuf), &got);
                if (!rOk || got != sizeof(liveBuf) || !hasValidTaggedSlot(item.type, liveBuf, sizeof(liveBuf))) {
                    staleAddrs.append(item.address);
                    continue;
                }
            }
            SIZE_T wrote = 0;
            WriteProcessMemory(
                hProc, reinterpret_cast<LPVOID>(item.address), item.bytes.constData(), size_t(item.bytes.size()), &wrote);
        }

        const qint64 afterMs = m_freezeClock.elapsed();
        {
            std::lock_guard<std::mutex> lk(m_freezeMutex);
            for (quint64 stale : std::as_const(staleAddrs)) {
                m_freezes.remove(stale);
            }
            for (const auto &item : std::as_const(due)) {
                auto it = m_freezes.find(item.address);
                if (it != m_freezes.end()) {
                    it->lastWriteMs = afterMs;
                }
            }
        }
    }
#else
    Q_UNUSED(freezeHandle);
    Q_UNUSED(hasSync);
#endif
}

QJsonObject MemoryCheatEngine::revertLast()
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    if (m_undoStack.isEmpty()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("nothing-to-revert")}, {"hint", QStringLiteral("The memory undo stack is empty.")}};
    }
    const UndoEntry entry = popUndoEntry();
    {
        std::lock_guard<std::mutex> flk(m_freezeMutex);
        m_freezes.remove(entry.address);
    }
    m_freezeCv.notify_all();

    if (!writeProcessBytes(entry.address, entry.oldBytes.constData(), size_t(entry.oldBytes.size()))) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("revert-write-failed")}, {"address", formatAddress(entry.address)}};
    }
    QByteArray readBack(entry.oldBytes.size(), '\0');
    const bool readBackOk = readProcessBytes(entry.address, readBack.data(), size_t(readBack.size()));
    return QJsonObject{
        {"ok", true},
        {"verified", readBackOk && (readBack == entry.oldBytes)},
        {"address", formatAddress(entry.address)},
        {"type", valueTypeName(entry.type)},
        {"revertedTo", decodeNumericBytes(entry.type, reinterpret_cast<const quint8 *>(entry.oldBytes.constData()), size_t(entry.oldBytes.size()))},
        {"after", readBackOk ? decodeNumericBytes(entry.type, reinterpret_cast<const quint8 *>(readBack.constData()), size_t(readBack.size())) : QJsonValue()},
        {"remainingUndoDepth", int(m_undoStack.size())}
    };
}

QJsonObject MemoryCheatEngine::revertAll()
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    int stoppedFreezes = 0;
    {
        std::lock_guard<std::mutex> flk(m_freezeMutex);
        stoppedFreezes = int(m_freezes.size());
        m_freezes.clear();
    }
    m_freezeCv.notify_all();
    QJsonArray results;
    int reverted = 0;
    while (!m_undoStack.isEmpty()) {
        const QJsonObject r = revertLast();
        if (r.value(QStringLiteral("ok")).toBool()) ++reverted;
        results.append(r);
    }
    return QJsonObject{
        {"ok", true},
        {"stoppedFreezes", stoppedFreezes},
        {"revertedCount", reverted},
        {"results", results}
    };
}
