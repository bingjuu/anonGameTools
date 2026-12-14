#include "detail/MemoryCheatEngineInternal.h"

using namespace memory_cheat_detail;

// ============================================================================
// Bounded-memory multi-threaded scanner: locateValue
// ============================================================================
QJsonObject MemoryCheatEngine::locateValue(const QJsonObject &params)
{
    std::lock_guard<std::recursive_mutex> lk(m_engineMutex);
    if (!isAttached()) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("mem-not-attached")},
            {"hint", QStringLiteral("No game process is attached. Call mem_attach_game first.")}
        };
    }

    const QString action = params.value(QStringLiteral("action")).toString().trimmed().toLower();
    const int limit = qBound(1, params.value(QStringLiteral("limit")).toInt(24), 100);

    if (action == QStringLiteral("reset")) {
        resetScanState();
        return QJsonObject{
            {"ok", true},
            {"action", QStringLiteral("reset")},
            {"attachedPid", m_attached.pid},
            {"processName", m_attached.name},
            {"totalHits", 0},
            {"hitsByType", QJsonObject{}},
            {"candidates", QJsonArray{}},
            {"next_action", QStringLiteral("start_new_scan")},
            {"hint", QStringLiteral("Scan session cleared. Call mem_locate_value with action=\"start\" to begin a new search.")}
        };
    }

    if (action == QStringLiteral("status")) {
        return buildLocateResponse(QStringLiteral("status"), limit);
    }

    if (action != QStringLiteral("start") && action != QStringLiteral("narrow")) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("invalid-locate-action")},
            {"hint", QStringLiteral("action must be one of: start, narrow, status, reset.")}
        };
    }

#ifdef Q_OS_WIN
    CompareOp compareOp = CompareOp::Exact;
    const QString compareStr = params.value(QStringLiteral("compare")).toString();
    if (!parseCompareOp(compareStr, &compareOp)) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("invalid-compare")},
            {"hint", QStringLiteral("compare must be one of: exact, range, unknown, changed, unchanged, increased, decreased, increased_by, decreased_by.")}
        };
    }

    // Bounded HitSink (in-memory up to m_maxInMemoryHits, then spills cleanly to thread-safe TempBinaryFile)
    struct HitSink {
        qsizetype maxInMemory = 1000000;
        quint64 totalHits = 0;
        QHash<quint8, quint64> hitsByType;
        QVector<ScanHitRecord> inMemory;
        bool spilled = false;
        bool ioError = false;
        std::atomic<bool> hasIoError{false};
        std::unique_ptr<TempBinaryFile> spillFile;
        std::mutex mu;

        void failIo()
        {
            ioError = true;
            hasIoError.store(true, std::memory_order_relaxed);
            spillFile.reset();
            inMemory.clear();
            inMemory.squeeze();
        }

        bool addBatch(const std::vector<ScanHitRecord> &batch)
        {
            if (batch.empty()) return !hasIoError.load(std::memory_order_relaxed);
            std::lock_guard<std::mutex> lock(mu);
            if (ioError) return false;
            if (!spilled && qsizetype(inMemory.size()) + qsizetype(batch.size()) <= maxInMemory) {
                const int oldSize = int(inMemory.size());
                inMemory.resize(oldSize + int(batch.size()));
                std::memcpy(inMemory.data() + oldSize, batch.data(), batch.size() * sizeof(ScanHitRecord));
                for (const auto &rec : batch) {
                    ++totalHits;
                    hitsByType[rec.valueType] = hitsByType.value(rec.valueType, 0) + 1;
                }
                return true;
            }
            if (!spilled) {
                auto f = std::make_unique<TempBinaryFile>();
                if (!f->open(L"ag_memhits_")) {
                    failIo();
                    return false;
                }
                if (!inMemory.isEmpty()) {
                    const size_t prevBytes = size_t(inMemory.size()) * sizeof(ScanHitRecord);
                    if (!f->writeAll(inMemory.constData(), prevBytes)) {
                        f.reset();
                        failIo();
                        return false;
                    }
                }
                inMemory.clear();
                inMemory.squeeze();
                spillFile = std::move(f);
                spilled = true;
            }
            const size_t batchBytes = batch.size() * sizeof(ScanHitRecord);
            if (!spillFile || !spillFile->writeAll(batch.data(), batchBytes)) {
                failIo();
                return false;
            }
            for (const auto &rec : batch) {
                ++totalHits;
                hitsByType[rec.valueType] = hitsByType.value(rec.valueType, 0) + 1;
            }
            return true;
        }
    };

    if (action == QStringLiteral("start")) {
        // Validate all start arguments BEFORE resetting any active scan state
        const bool fastScan = !params.contains(QStringLiteral("fast_scan")) || params.value(QStringLiteral("fast_scan")).toBool(true);
        const QString typeStr = params.value(QStringLiteral("type")).toString(QStringLiteral("auto")).trimmed().toLower();
        bool autoMode = true;
        QList<ValueType> scanTypes;
        if (typeStr.isEmpty() || typeStr == QStringLiteral("auto")) {
            autoMode = true;
            scanTypes = autoScanTypesForEngine(m_attached.engineHint);
        } else {
            ValueType explicitType = ValueType::I32;
            if (!parseValueType(typeStr, &explicitType)) {
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("invalid-value-type")},
                    {"hint", QStringLiteral("Unsupported type. Use auto, i8, i16, i32, i64, u8, u16, u32, u64, f32, f64, v8_smi, ruby_fixnum, utf8, or utf16.")}
                };
            }
            autoMode = false;
            scanTypes = {explicitType};
        }

        const bool stringScan = (scanTypes.size() == 1 && isStringType(scanTypes.first()));
        QByteArray strPat;
        if (stringScan) {
            if (compareOp != CompareOp::Exact) {
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("string-scan-requires-exact")},
                    {"hint", QStringLiteral("utf8/utf16 scans only support compare=\"exact\".")}
                };
            }
            const QString needle = params.value(QStringLiteral("value")).toString();
            if (needle.isEmpty()) {
                return QJsonObject{{"ok", false}, {"error", QStringLiteral("value-required")}, {"hint", QStringLiteral("Provide a non-empty string value.")}};
            }
            if (scanTypes.first() == ValueType::Utf8) {
                strPat = needle.toUtf8();
            } else {
                strPat.resize(needle.size() * 2);
                std::memcpy(strPat.data(), needle.utf16(), size_t(needle.size() * 2));
            }
        } else if (compareOp != CompareOp::Exact && compareOp != CompareOp::Range && compareOp != CompareOp::Unknown) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("compare-requires-previous-scan")},
                {"hint", QStringLiteral("Relative comparisons (changed/unchanged/increased/decreased) require action=\"narrow\" after an initial start scan.")}
            };
        }

        NumericQuery query;
        if (!stringScan) {
            QString errCode;
            if (!parseNumericQuery(params, compareOp, &query, &errCode)) {
                return QJsonObject{
                    {"ok", false},
                    {"error", errCode},
                    {"hint", QStringLiteral("Provide a valid numeric value (and value_max for range scans).")}
                };
            }
        }

        resetScanState();
        m_scanFastScan = fastScan;
        m_scanAutoMode = autoMode;
        m_scanTypes = scanTypes;
        m_scanStringPattern = strPat;

        const QList<MemoryRegionSlice> regions = enumerateRegions(static_cast<HANDLE>(m_processHandle), true);

        // Unknown initial value scan: stream writable regions into a bounded temp file snapshot
        if (compareOp == CompareOp::Unknown) {
            auto snapFile = std::make_unique<TempBinaryFile>();
            if (!snapFile->open(L"ag_memsnap_")) {
                resetScanState();
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("disk-io-failed")},
                    {"hint", QStringLiteral("Could not create temporary snapshot file.")}
                };
            }
            std::vector<quint8> buf(kScanChunkBytes);
            quint64 chunks = 0;
            quint64 totalBytes = 0;
            for (const auto &reg : regions) {
                size_t offset = 0;
                while (offset < reg.size) {
                    const size_t chunkLen = qMin(kScanChunkBytes, reg.size - offset);
                    size_t got = 0;
                    if (readProcessBytes(reg.base + offset, buf.data(), chunkLen, &got) && got > 0) {
                        SnapshotChunkHeader hdr{reg.base + offset, quint32(got), 0};
                        if (!snapFile->writeAll(&hdr, sizeof(hdr)) || !snapFile->writeAll(buf.data(), got)) {
                            snapFile.reset();
                            resetScanState();
                            return QJsonObject{
                                {"ok", false},
                                {"error", QStringLiteral("disk-io-failed")},
                                {"hint", QStringLiteral("Failed to write temporary snapshot file (disk full or I/O error).")}
                            };
                        }
                        ++chunks;
                        totalBytes += got;
                    }
                    offset += chunkLen;
                }
            }
            m_unknownSnapshotFile = std::move(snapFile);
            m_unknownSnapshotChunkCount = chunks;
            m_unknownSnapshotBytes = totalBytes;
            m_scanMode = ScanMode::UnknownSnapshot;
            m_totalHits = 0;
            m_hitsByType.clear();
            for (ValueType t : std::as_const(m_scanTypes)) {
                const int step = m_scanFastScan ? naturalAlignment(t) : 1;
                const quint64 est = totalBytes / quint64(qMax(1, step));
                m_hitsByType[quint8(t)] = est;
                m_totalHits += est;
            }
            return buildLocateResponse(QStringLiteral("start"), limit);
        }

        // Build chunk work items (2 MB each)
        struct ChunkWork {
            quint64 base = 0;
            size_t scanLen = 0;
            size_t readLen = 0;
        };
        const size_t maxOverlap = stringScan ? size_t(qMax(0, int(m_scanStringPattern.size()) - 1)) : 7u;
        std::vector<ChunkWork> works;
        works.reserve(size_t(regions.size()) * 2u);
        for (const auto &reg : regions) {
            size_t offset = 0;
            while (offset < reg.size) {
                const size_t len = qMin(kScanChunkBytes, reg.size - offset);
                const size_t remain = reg.size - offset;
                const size_t readLen = qMin(remain, len + maxOverlap);
                works.push_back({reg.base + offset, len, readLen});
                offset += len;
            }
        }

        HitSink sink;
        sink.maxInMemory = m_maxInMemoryHits;

        const int threadCount = qBound(1, qMin(QThread::idealThreadCount(), 8), int(qMax<size_t>(1, works.size())));
        std::atomic<size_t> nextIndex{0};
        HANDLE hProc = static_cast<HANDLE>(m_processHandle);

        auto worker = [&]() {
            std::vector<quint8> buf(kScanChunkBytes + maxOverlap);
            std::vector<ScanHitRecord> localHits;
            localHits.reserve(4096);

            auto flushLocal = [&]() -> bool {
                if (!localHits.empty()) {
                    const bool ok = sink.addBatch(localHits);
                    localHits.clear();
                    return ok;
                }
                return !sink.hasIoError.load(std::memory_order_relaxed);
            };

            while (!sink.hasIoError.load(std::memory_order_relaxed)) {
                const size_t idx = nextIndex.fetch_add(1, std::memory_order_relaxed);
                if (idx >= works.size()) break;
                const ChunkWork &w = works[idx];
                SIZE_T got = 0;
                if (!ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(w.base), buf.data(), w.readLen, &got) || got == 0)
                    continue;
                const size_t validLen = size_t(got);
                const size_t scanLimit = qMin(w.scanLen, validLen);

                if (stringScan) {
                    const size_t patLen = size_t(strPat.size());
                    const size_t step = (scanTypes.first() == ValueType::Utf16 && fastScan) ? 2u : 1u;
                    const quint8 firstByte = static_cast<quint8>(strPat[0]);
                    for (size_t pos = 0; pos < scanLimit && pos + patLen <= validLen; pos += step) {
                        if (buf[pos] != firstByte) continue;
                        if (std::memcmp(buf.data() + pos, strPat.constData(), patLen) == 0) {
                            ScanHitRecord rec{};
                            rec.address = w.base + pos;
                            rec.valueType = quint8(scanTypes.first());
                            rec.rawSize = quint8(qMin<size_t>(patLen, 8u));
                            std::memcpy(rec.rawValue, buf.data() + pos, rec.rawSize);
                            localHits.push_back(rec);
                            if (localHits.size() >= 4096 && !flushLocal()) break;
                        }
                    }
                    continue;
                }

                if (autoMode) {
                    // Single-pass engine-aware auto ladder
                    const bool scanV8Smi = scanTypes.contains(ValueType::V8Smi);
                    const bool scanRubyFixnum = scanTypes.contains(ValueType::RubyFixnum);
                    const bool scanI32 = scanTypes.contains(ValueType::I32);
                    const bool scanF32 = scanTypes.contains(ValueType::F32);
                    const bool scanF64 = scanTypes.contains(ValueType::F64);
                    const bool scanI64 = scanTypes.contains(ValueType::I64);
                    const bool preferI64 = !scanTypes.isEmpty() && scanTypes.first() == ValueType::I64;
                    const size_t step4 = fastScan ? 4u : 1u;
                    for (size_t pos = 0; pos < scanLimit; pos += step4) {
                        const quint64 addr = w.base + pos;
                        bool i32Matched = false;
                        if (pos + 4 <= validLen) {
                            if (scanV8Smi && matchesInitialNumeric(ValueType::V8Smi, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::V8Smi);
                                rec.rawSize = 4;
                                std::memcpy(rec.rawValue, buf.data() + pos, 4);
                                localHits.push_back(rec);
                            }
                            if (scanRubyFixnum && matchesInitialNumeric(ValueType::RubyFixnum, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::RubyFixnum);
                                rec.rawSize = 4;
                                std::memcpy(rec.rawValue, buf.data() + pos, 4);
                                localHits.push_back(rec);
                            }
                            if (scanI32 && matchesInitialNumeric(ValueType::I32, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::I32);
                                rec.rawSize = 4;
                                std::memcpy(rec.rawValue, buf.data() + pos, 4);
                                localHits.push_back(rec);
                                i32Matched = true;
                            }
                            if (scanF32 && matchesInitialNumeric(ValueType::F32, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::F32);
                                rec.rawSize = 4;
                                std::memcpy(rec.rawValue, buf.data() + pos, 4);
                                localHits.push_back(rec);
                            }
                        }
                        if (pos + 8 <= validLen && (!fastScan || (addr & 7u) == 0)) {
                            if (scanF64 && matchesInitialNumeric(ValueType::F64, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::F64);
                                rec.rawSize = 8;
                                std::memcpy(rec.rawValue, buf.data() + pos, 8);
                                localHits.push_back(rec);
                            }
                            // Deduplicate i64 when i32 already matched at the exact same address unless engine prioritizes i64
                            if (scanI64 && (preferI64 || !i32Matched) && matchesInitialNumeric(ValueType::I64, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::I64);
                                rec.rawSize = 8;
                                std::memcpy(rec.rawValue, buf.data() + pos, 8);
                                localHits.push_back(rec);
                            }
                        }
                        if (localHits.size() >= 4096 && !flushLocal()) break;
                    }
                } else {
                    const ValueType vt = scanTypes.first();
                    const size_t valSize = size_t(valueTypeByteSize(vt));
                    const size_t step = fastScan ? size_t(naturalAlignment(vt)) : 1u;
                    for (size_t pos = 0; pos < scanLimit && pos + valSize <= validLen; pos += step) {
                        if (matchesInitialNumeric(vt, buf.data() + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = w.base + pos;
                            rec.valueType = quint8(vt);
                            rec.rawSize = quint8(valSize);
                            std::memcpy(rec.rawValue, buf.data() + pos, valSize);
                            localHits.push_back(rec);
                            if (localHits.size() >= 4096 && !flushLocal()) break;
                        }
                    }
                }
            }
            flushLocal();
        };

        if (threadCount <= 1) {
            worker();
        } else {
            std::vector<std::thread> threads;
            threads.reserve(size_t(threadCount));
            for (int i = 0; i < threadCount; ++i) threads.emplace_back(worker);
            for (auto &t : threads) t.join();
        }

        if (sink.ioError) {
            sink.spillFile.reset();
            resetScanState();
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("disk-io-failed")},
                {"hint", QStringLiteral("Failed to write scan hits to temporary spill file (disk full or I/O error).")}
            };
        }

        m_scanMode = ScanMode::HitList;
        m_totalHits = sink.totalHits;
        m_hitsByType = std::move(sink.hitsByType);
        m_inMemoryHits = std::move(sink.inMemory);
        m_scanSpilled = sink.spilled;
        m_hitSpillFile = std::move(sink.spillFile);

        return buildLocateResponse(QStringLiteral("start"), limit);
    }

    // action == "narrow"
    if (m_scanMode == ScanMode::None) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("no-active-scan")},
            {"hint", QStringLiteral("No active scan to narrow. Call mem_locate_value with action=\"start\" first.")}
        };
    }

    const bool stringScan = (m_scanTypes.size() == 1 && isStringType(m_scanTypes.first()));
    NumericQuery query;
    if (!stringScan) {
        if (compareOp == CompareOp::Unknown) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("invalid-narrow-compare")},
                {"hint", QStringLiteral("compare=\"unknown\" is only for action=\"start\". Use exact, range, changed, unchanged, increased, decreased, increased_by, or decreased_by for narrow.")}
            };
        }
        QString errCode;
        if (!parseNumericQuery(params, compareOp, &query, &errCode)) {
            return QJsonObject{
                {"ok", false},
                {"error", errCode},
                {"hint", QStringLiteral("Provide a valid numeric value for narrow.")}
            };
        }
    }

    HitSink nextSink;
    nextSink.maxInMemory = m_maxInMemoryHits;
    QHash<QPair<quint64, quint8>, QJsonValue> previousValues;
    bool ioReadError = false;

    if (m_scanMode == ScanMode::UnknownSnapshot) {
        if (!m_unknownSnapshotFile || !m_unknownSnapshotFile->isOpen()) {
            resetScanState();
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("snapshot-unavailable")}};
        }
        if (!m_unknownSnapshotFile->seek(0)) {
            resetScanState();
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("disk-io-failed")}, {"hint", QStringLiteral("Failed to seek temporary snapshot file.")}};
        }
        std::vector<quint8> oldBuf(kScanChunkBytes);
        std::vector<quint8> newBuf(kScanChunkBytes);
        std::vector<ScanHitRecord> localHits;
        localHits.reserve(4096);

        auto flushLocal = [&]() -> bool {
            if (!localHits.empty()) {
                const bool ok = nextSink.addBatch(localHits);
                localHits.clear();
                return ok;
            }
            return !nextSink.ioError;
        };

        const bool scanV8Smi = m_scanTypes.contains(ValueType::V8Smi);
        const bool scanRubyFixnum = m_scanTypes.contains(ValueType::RubyFixnum);
        const bool scanI32 = m_scanTypes.contains(ValueType::I32);
        const bool scanF32 = m_scanTypes.contains(ValueType::F32);
        const bool scanF64 = m_scanTypes.contains(ValueType::F64);
        const bool scanI64 = m_scanTypes.contains(ValueType::I64);
        const bool preferI64 = !m_scanTypes.isEmpty() && m_scanTypes.first() == ValueType::I64;

        auto scanSlice = [&](quint64 sliceBase, const quint8 *oldPtr, const quint8 *newPtr, size_t sliceLen) {
            if (m_scanAutoMode) {
                const size_t step4 = m_scanFastScan ? 4u : 1u;
                const size_t startPos = m_scanFastScan ? size_t((step4 - (sliceBase % step4)) % step4) : 0u;
                for (size_t pos = startPos; pos < sliceLen; pos += step4) {
                    const quint64 addr = sliceBase + pos;
                    bool i32Matched = false;
                    if (pos + 4 <= sliceLen) {
                        if (scanV8Smi && matchesNarrowNumeric(ValueType::V8Smi, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::V8Smi);
                            rec.rawSize = 4;
                            std::memcpy(rec.rawValue, newPtr + pos, 4);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::V8Smi)}, decodeNumericBytes(ValueType::V8Smi, oldPtr + pos, 4));
                        }
                        if (scanRubyFixnum && matchesNarrowNumeric(ValueType::RubyFixnum, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::RubyFixnum);
                            rec.rawSize = 4;
                            std::memcpy(rec.rawValue, newPtr + pos, 4);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::RubyFixnum)}, decodeNumericBytes(ValueType::RubyFixnum, oldPtr + pos, 4));
                        }
                        if (scanI32 && matchesNarrowNumeric(ValueType::I32, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::I32);
                            rec.rawSize = 4;
                            std::memcpy(rec.rawValue, newPtr + pos, 4);
                            localHits.push_back(rec);
                            i32Matched = true;
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::I32)}, decodeNumericBytes(ValueType::I32, oldPtr + pos, 4));
                        }
                        if (scanF32 && matchesNarrowNumeric(ValueType::F32, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::F32);
                            rec.rawSize = 4;
                            std::memcpy(rec.rawValue, newPtr + pos, 4);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::F32)}, decodeNumericBytes(ValueType::F32, oldPtr + pos, 4));
                        }
                    }
                    if (pos + 8 <= sliceLen && (!m_scanFastScan || (addr & 7u) == 0)) {
                        if (scanF64 && matchesNarrowNumeric(ValueType::F64, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::F64);
                            rec.rawSize = 8;
                            std::memcpy(rec.rawValue, newPtr + pos, 8);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::F64)}, decodeNumericBytes(ValueType::F64, oldPtr + pos, 8));
                        }
                        if (scanI64 && (preferI64 || !i32Matched) && matchesNarrowNumeric(ValueType::I64, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::I64);
                            rec.rawSize = 8;
                            std::memcpy(rec.rawValue, newPtr + pos, 8);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::I64)}, decodeNumericBytes(ValueType::I64, oldPtr + pos, 8));
                        }
                    }
                    if (localHits.size() >= 4096 && !flushLocal()) return;
                }
            } else {
                const ValueType vt = m_scanTypes.first();
                const size_t valSize = size_t(valueTypeByteSize(vt));
                const size_t step = m_scanFastScan ? size_t(naturalAlignment(vt)) : 1u;
                const size_t startPos = m_scanFastScan ? size_t((step - (sliceBase % step)) % step) : 0u;
                for (size_t pos = startPos; pos + valSize <= sliceLen; pos += step) {
                    if (matchesNarrowNumeric(vt, oldPtr + pos, newPtr + pos, query)) {
                        ScanHitRecord rec{};
                        rec.address = sliceBase + pos;
                        rec.valueType = quint8(vt);
                        rec.rawSize = quint8(valSize);
                        std::memcpy(rec.rawValue, newPtr + pos, valSize);
                        localHits.push_back(rec);
                        if (previousValues.size() < 64)
                            previousValues.insert({rec.address, quint8(vt)}, decodeNumericBytes(vt, oldPtr + pos, valSize));
                        if (localHits.size() >= 4096 && !flushLocal()) return;
                    }
                }
            }
        };

        while (!nextSink.ioError) {
            SnapshotChunkHeader hdr{};
            size_t hdrRead = 0;
            if (!m_unknownSnapshotFile->readUpTo(&hdr, sizeof(hdr), &hdrRead)) {
                ioReadError = true;
                break;
            }
            if (hdrRead == 0) break; // clean EOF
            if (hdrRead != sizeof(hdr) || hdr.byteSize == 0 || hdr.byteSize > kScanChunkBytes) {
                ioReadError = true;
                break;
            }
            if (!m_unknownSnapshotFile->readExact(oldBuf.data(), hdr.byteSize)) {
                ioReadError = true;
                break;
            }

            size_t got = 0;
            if (readProcessBytes(hdr.baseAddress, newBuf.data(), hdr.byteSize, &got) && got == hdr.byteSize) {
                scanSlice(hdr.baseAddress, oldBuf.data(), newBuf.data(), hdr.byteSize);
            } else {
                // Full 2 MB read failed (e.g. ERROR_PARTIAL_COPY from a freed/guarded page inside the chunk):
                // fall back to 4 KB page-level reads, skipping only unreadable pages and coalescing readable runs.
                constexpr size_t kFallbackPageBytes = 4096u;
                size_t pageOff = 0;
                size_t runStart = 0;
                size_t runLen = 0;
                while (pageOff < hdr.byteSize && !nextSink.ioError) {
                    const quint64 curAddr = hdr.baseAddress + pageOff;
                    const size_t toPageEnd = kFallbackPageBytes - size_t(curAddr & (kFallbackPageBytes - 1u));
                    const size_t sliceLen = qMin(toPageEnd, size_t(hdr.byteSize) - pageOff);
                    size_t sliceGot = 0;
                    if (readProcessBytes(curAddr, newBuf.data() + pageOff, sliceLen, &sliceGot) && sliceGot == sliceLen) {
                        if (runLen == 0) runStart = pageOff;
                        runLen += sliceLen;
                    } else if (runLen > 0) {
                        scanSlice(hdr.baseAddress + runStart, oldBuf.data() + runStart, newBuf.data() + runStart, runLen);
                        runLen = 0;
                    }
                    pageOff += sliceLen;
                }
                if (runLen > 0 && !nextSink.ioError) {
                    scanSlice(hdr.baseAddress + runStart, oldBuf.data() + runStart, newBuf.data() + runStart, runLen);
                }
            }
        }
        flushLocal();
        m_unknownSnapshotFile.reset();
        m_unknownSnapshotChunkCount = 0;
        m_unknownSnapshotBytes = 0;
    } else {
        // Narrow existing HitList (either in-memory or spilled to temp file) in bounded batches
        QByteArray newStringPattern;
        if (stringScan) {
            const QString needle = params.value(QStringLiteral("value")).toString();
            if (needle.isEmpty()) {
                return QJsonObject{{"ok", false}, {"error", QStringLiteral("value-required")}};
            }
            if (m_scanTypes.first() == ValueType::Utf8) {
                newStringPattern = needle.toUtf8();
            } else {
                newStringPattern.resize(needle.size() * 2);
                std::memcpy(newStringPattern.data(), needle.utf16(), size_t(needle.size() * 2));
            }
            m_scanStringPattern = newStringPattern;
        }

        constexpr size_t kBatchCount = 16384;
        std::vector<ScanHitRecord> batch;
        batch.reserve(kBatchCount);
        std::vector<quint8> coalesceBuf(64 * 1024 + 64);
        std::vector<ScanHitRecord> kept;
        kept.reserve(4096);

        auto processBatch = [&]() {
            if (batch.empty() || nextSink.ioError) return;
            std::sort(batch.begin(), batch.end(), [](const ScanHitRecord &a, const ScanHitRecord &b) {
                if (a.address != b.address) return a.address < b.address;
                return a.valueType < b.valueType;
            });

            size_t i = 0;
            while (i < batch.size() && !nextSink.ioError) {
                // Coalesce nearby addresses within 64 KB window
                const quint64 winStart = batch[i].address;
                size_t j = i;
                quint64 winEnd = winStart + qMax<quint64>(8u, stringScan ? quint64(newStringPattern.size()) : 8u);
                while (j + 1 < batch.size()) {
                    const quint64 nextAddr = batch[j + 1].address;
                    const quint64 nextEnd = nextAddr + qMax<quint64>(8u, stringScan ? quint64(newStringPattern.size()) : 8u);
                    if (nextAddr >= winStart && nextEnd - winStart <= 64u * 1024u) {
                        winEnd = qMax(winEnd, nextEnd);
                        ++j;
                    } else {
                        break;
                    }
                }

                const size_t winLen = size_t(winEnd - winStart);
                bool windowReadOk = (winLen <= coalesceBuf.size()) && readProcessBytes(winStart, coalesceBuf.data(), winLen);

                for (size_t k = i; k <= j; ++k) {
                    const ScanHitRecord &oldRec = batch[k];
                    const ValueType vt = static_cast<ValueType>(oldRec.valueType);
                    const size_t need = stringScan ? size_t(newStringPattern.size()) : size_t(valueTypeByteSize(vt));
                    if (need == 0) continue;

                    quint8 singleBuf[256];
                    const quint8 *livePtr = nullptr;
                    if (windowReadOk && oldRec.address >= winStart && (oldRec.address - winStart + need) <= winLen) {
                        livePtr = coalesceBuf.data() + (oldRec.address - winStart);
                    } else if (need <= sizeof(singleBuf) && readProcessBytes(oldRec.address, singleBuf, need)) {
                        livePtr = singleBuf;
                    }
                    if (!livePtr) continue;

                    bool matched = false;
                    if (stringScan) {
                        matched = (std::memcmp(livePtr, newStringPattern.constData(), need) == 0);
                    } else {
                        matched = matchesNarrowNumeric(vt, oldRec.rawValue, livePtr, query);
                    }
                    if (matched) {
                        ScanHitRecord updated = oldRec;
                        updated.rawSize = quint8(qMin<size_t>(need, 8u));
                        std::memcpy(updated.rawValue, livePtr, updated.rawSize);
                        kept.push_back(updated);
                        if (!stringScan && previousValues.size() < 64) {
                            previousValues.insert({oldRec.address, oldRec.valueType}, decodeNumericBytes(vt, oldRec.rawValue, oldRec.rawSize));
                        }
                        if (kept.size() >= 4096) {
                            const bool ok = nextSink.addBatch(kept);
                            kept.clear();
                            if (!ok) break;
                        }
                    }
                }
                i = j + 1;
            }
            batch.clear();
        };

        if (!m_scanSpilled) {
            size_t offset = 0;
            const size_t total = size_t(m_inMemoryHits.size());
            while (offset < total && !nextSink.ioError) {
                const size_t take = qMin(kBatchCount, total - offset);
                batch.assign(m_inMemoryHits.constData() + offset, m_inMemoryHits.constData() + offset + take);
                processBatch();
                offset += take;
            }
        } else {
            if (!m_hitSpillFile || !m_hitSpillFile->isOpen() || !m_hitSpillFile->seek(0)) {
                ioReadError = true;
            } else {
                while (!nextSink.ioError) {
                    batch.resize(kBatchCount);
                    size_t gotBytes = 0;
                    if (!m_hitSpillFile->readUpTo(batch.data(), kBatchCount * sizeof(ScanHitRecord), &gotBytes)) {
                        ioReadError = true;
                        break;
                    }
                    if (gotBytes == 0) break;
                    if ((gotBytes % sizeof(ScanHitRecord)) != 0) {
                        ioReadError = true;
                        break;
                    }
                    batch.resize(gotBytes / sizeof(ScanHitRecord));
                    processBatch();
                }
            }
        }
        if (!kept.empty() && !nextSink.ioError && !ioReadError) {
            nextSink.addBatch(kept);
            kept.clear();
        }
    }

    if (ioReadError || nextSink.ioError) {
        nextSink.spillFile.reset();
        resetScanState();
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("disk-io-failed")},
            {"hint", QStringLiteral("Failed to read or write temporary scan file (disk full or I/O error).")}
        };
    }

    m_scanMode = ScanMode::HitList;
    m_totalHits = nextSink.totalHits;
    m_hitsByType = std::move(nextSink.hitsByType);
    m_inMemoryHits = std::move(nextSink.inMemory);
    m_scanSpilled = nextSink.spilled;
    m_hitSpillFile = std::move(nextSink.spillFile);

    return buildLocateResponse(QStringLiteral("narrow"), limit, previousValues);
#else
    Q_UNUSED(params);
    return QJsonObject{{"ok", false}, {"error", QStringLiteral("unsupported-platform")}};
#endif
}
