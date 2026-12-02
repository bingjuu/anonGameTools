#include "MemoryCheatEngineInternal.h"

using namespace memory_cheat_detail;

// ============================================================================
// Direct Read / Write / Freeze / Revert
// ============================================================================
QJsonObject MemoryCheatEngine::readValue(quint64 address, const QString &type, int maxStringBytes) const
{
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

    m_undoStack.append(UndoEntry{address, vt, oldBytes, newBytes});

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

    if (!m_freezes.contains(address)) {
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
            m_freezes.remove(address);
            updateFreezeTimerInterval();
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

        int existingUndoIdx = -1;
        for (int i = int(m_undoStack.size()) - 1; i >= 0; --i) {
            if (m_undoStack[i].address == address) {
                existingUndoIdx = i;
                break;
            }
        }
        if (existingUndoIdx >= 0) {
            UndoEntry &undo = m_undoStack[existingUndoIdx];
            if (bytes.size() > undo.oldBytes.size()) {
                const int oldLen = int(undo.oldBytes.size());
                undo.oldBytes.append(currentBytes.constData() + oldLen, int(bytes.size()) - oldLen);
                undo.type = vt;
            }
            undo.newBytes = bytes;
        } else {
            m_undoStack.append(UndoEntry{address, vt, currentBytes, bytes});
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
    m_freezes.insert(address, entry);
    updateFreezeTimerInterval();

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
        {"activeFreezeCount", int(m_freezes.size())}
    };
}

QJsonObject MemoryCheatEngine::unfreeze(quint64 address)
{
    const bool removed = m_freezes.remove(address);
    updateFreezeTimerInterval();
    return QJsonObject{
        {"ok", true},
        {"address", formatAddress(address)},
        {"removed", removed},
        {"activeFreezeCount", int(m_freezes.size())}
    };
}

void MemoryCheatEngine::clearFreezes()
{
    m_freezes.clear();
    if (m_freezeTimer) m_freezeTimer->stop();
}

QJsonArray MemoryCheatEngine::listFreezes() const
{
    QJsonArray out;
    if (!isAttached()) return out;
    for (auto it = m_freezes.cbegin(); it != m_freezes.cend(); ++it) {
        out.append(QJsonObject{
            {"address", formatAddress(it->address)},
            {"type", valueTypeName(it->type)},
            {"value", it->displayValue},
            {"intervalMs", it->intervalMs},
            {"moduleOffset", formatModuleOffset(it->address)}
        });
    }
    return out;
}

void MemoryCheatEngine::updateFreezeTimerInterval()
{
    if (!m_freezeTimer) return;
    if (m_freezes.isEmpty()) {
        m_freezeTimer->stop();
        return;
    }
    int minMs = 50;
    for (auto it = m_freezes.cbegin(); it != m_freezes.cend(); ++it) {
        minMs = qMin(minMs, it->intervalMs);
    }
    const int tick = qBound(10, minMs, 1000);
    if (!m_freezeTimer->isActive() || m_freezeTimer->interval() != tick) {
        m_freezeTimer->start(tick);
    }
}

void MemoryCheatEngine::onFreezeTick()
{
    if (m_freezes.isEmpty()) {
        if (m_freezeTimer) m_freezeTimer->stop();
        return;
    }
    if (!isAttached()) {
        // isAttached() already called detach() -> clearFreezes()
        return;
    }
    const qint64 now = m_freezeClock.elapsed();
    bool removedAny = false;
    for (auto it = m_freezes.begin(); it != m_freezes.end(); ) {
        if (now - it->lastWriteMs + 2 >= it->intervalMs) {
            if (isTaggedValueType(it->type)) {
                quint8 liveBuf[4]{};
                if (!readProcessBytes(it->address, liveBuf, sizeof(liveBuf))
                    || !hasValidTaggedSlot(it->type, liveBuf, sizeof(liveBuf))) {
                    it = m_freezes.erase(it);
                    removedAny = true;
                    continue;
                }
            }
            writeProcessBytes(it->address, it->bytes.constData(), size_t(it->bytes.size()));
            it->lastWriteMs = now;
        }
        ++it;
    }
    if (removedAny) updateFreezeTimerInterval();
}

QJsonObject MemoryCheatEngine::revertLast()
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    if (m_undoStack.isEmpty()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("nothing-to-revert")}, {"hint", QStringLiteral("The memory undo stack is empty.")}};
    }
    const UndoEntry entry = m_undoStack.takeLast();
    m_freezes.remove(entry.address);
    updateFreezeTimerInterval();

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
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    const int stoppedFreezes = int(m_freezes.size());
    clearFreezes();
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
