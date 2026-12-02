#include "UnityAgentControllerInternal.h"

bool UnityAgentController::dispatchMemoryTool(const QString &name)
{
    if (name == "mem_attach_game") {
        if (!m_memoryEngine) { toolError("mem-engine-unavailable"); return true; }
        const auto action = m_arguments.value("action").toString().trimmed().toLower();
        if (action == "list") {
            const auto filter = m_arguments.value("name_filter").toString();
            const auto procs = m_memoryEngine->listGameProcesses(filter);
            QJsonArray arr;
            const int cap = qMin<int>(int(procs.size()), 50);
            for (int i = 0; i < cap; ++i) arr.append(procs[i].toJson());
            const bool attached = m_memoryEngine->isAttached();
            QJsonObject out{
                {"ok", true},
                {"action", "list"},
                {"totalFound", int(procs.size())},
                {"processes", arr},
                {"attached", attached}
            };
            if (attached) out["attachedProcess"] = m_memoryEngine->attachedProcess().toJson();
            if (!m_evidence.contains("target")) m_evidence["state"] = "read";
            completeTool(out);
            return true;
        }
        if (action == "status") {
            const bool attached = m_memoryEngine->isAttached();
            QJsonObject out{
                {"ok", true},
                {"action", "status"},
                {"attached", attached},
                {"activeFreezes", m_memoryEngine->listFreezes().size()},
                {"activePatches", m_memoryEngine->listCodePatches().size()}
            };
            if (attached) {
                const auto proc = m_memoryEngine->attachedProcess();
                const QString effEngine = proc.engineHint.isEmpty() ? QStringLiteral("native") : proc.engineHint;
                out["process"] = proc.toJson();
                out["role"] = proc.role.isEmpty() ? QStringLiteral("main") : proc.role;
                out["engineHint"] = effEngine;
                out["encodingHint"] = MemoryCheatEngine::encodingHintForEngine(effEngine);
            }
            completeTool(out);
            return true;
        }
        if (action == "detach") {
            m_memoryEngine->detach();
            completeTool({{"ok", true}, {"action", "detach"}, {"attached", false}});
            return true;
        }
        if (action == "attach") {
            const bool autoSelectRenderer = !m_arguments.contains("auto_select_renderer")
                || m_arguments.value("auto_select_renderer").toBool(true);
            qint64 pid = m_arguments.value("pid").toVariant().toLongLong();
            qint64 redirectedFromBrowserPid = 0;

            if (pid <= 0) {
                const auto filter = m_arguments.value("name_filter").toString().trimmed();
                if (filter.isEmpty()) {
                    if (m_activeEnginePid > 0 && m_activeEngineProfile.family == engine::RuntimeFamily::NativeMemory) {
                        pid = m_activeEnginePid;
                    } else {
                        toolError("pid-or-filter-required"); return true;
                    }
                }
                if (pid <= 0) {
                    const auto procs = m_memoryEngine->listGameProcesses(filter);
                    if (procs.isEmpty()) {
                        toolError("process-not-found", "not-executed", {{"name_filter", filter}, {"hint", QStringLiteral("No running process matched name_filter. Call mem_attach_game with action \"list\" to inspect running games.")}});
                        return true;
                    }
                    QList<MemoryCheatEngine::ProcessInfo> attachable;
                    for (const auto &p : procs) if (p.attachable) attachable.append(p);
                    QList<MemoryCheatEngine::ProcessInfo> primaryAttachable;
                    for (const auto &p : attachable) {
                        if (p.role != QStringLiteral("gpu") && p.role != QStringLiteral("utility") && p.role != QStringLiteral("crashpad")) {
                            primaryAttachable.append(p);
                        }
                    }
                    if (primaryAttachable.isEmpty()) primaryAttachable = attachable;

                    if (primaryAttachable.size() == 1) {
                        pid = primaryAttachable.first().pid;
                    } else if (procs.size() == 1) {
                        pid = procs.first().pid;
                    } else if (!primaryAttachable.isEmpty()) {
                        auto exeKey = [](const MemoryCheatEngine::ProcessInfo &p) {
                            return !p.exePath.isEmpty()
                                ? QDir::cleanPath(p.exePath).replace(QLatin1Char('\\'), QLatin1Char('/')).toLower()
                                : p.name.trimmed().toLower();
                        };
                        const QString firstKey = exeKey(primaryAttachable.first());
                        bool sameExe = true;
                        for (int i = 1; i < primaryAttachable.size(); ++i) {
                            if (exeKey(primaryAttachable[i]) != firstKey) { sameExe = false; break; }
                        }
                        if (sameExe) {
                            // Multi-process single game (e.g. NW.js / Electron / RPG Maker MV/MZ):
                            // prefer highest-RAM renderer when autoSelectRenderer is enabled, else browser/windowed main.
                            int bestIdx = -1;
                            qint64 browserPid = 0;
                            for (int i = 0; i < primaryAttachable.size(); ++i) {
                                const auto &p = primaryAttachable[i];
                                if (p.role == QStringLiteral("browser") && browserPid == 0) browserPid = p.pid;
                                if (autoSelectRenderer && p.role == QStringLiteral("renderer")) {
                                    if (bestIdx < 0 || p.workingSetBytes > primaryAttachable[bestIdx].workingSetBytes)
                                        bestIdx = i;
                                }
                            }
                            if (bestIdx >= 0) {
                                pid = primaryAttachable[bestIdx].pid;
                                if (browserPid > 0 && browserPid != pid) redirectedFromBrowserPid = browserPid;
                            } else {
                                // Prefer visible window, then highest working set
                                int winIdx = 0;
                                for (int i = 1; i < primaryAttachable.size(); ++i) {
                                    const bool curWin = !primaryAttachable[i].windowTitle.isEmpty();
                                    const bool bestWin = !primaryAttachable[winIdx].windowTitle.isEmpty();
                                    if ((curWin && !bestWin)
                                        || (curWin == bestWin && primaryAttachable[i].workingSetBytes > primaryAttachable[winIdx].workingSetBytes)) {
                                        winIdx = i;
                                    }
                                }
                                pid = primaryAttachable[winIdx].pid;
                            }
                        } else {
                            QJsonArray matches;
                            for (int i = 0; i < qMin<int>(int(procs.size()), 20); ++i) matches.append(procs[i].toJson());
                            completeTool({{"ok", false}, {"action", "attach"}, {"ambiguous", true}, {"matches", matches},
                                          {"hint", QStringLiteral("Multiple processes matched name_filter. Pick the exact pid and call mem_attach_game with action=\"attach\" and pid.")}});
                            return true;
                        }
                    } else {
                        QJsonArray matches;
                        for (int i = 0; i < qMin<int>(int(procs.size()), 20); ++i) matches.append(procs[i].toJson());
                        completeTool({{"ok", false}, {"action", "attach"}, {"ambiguous", true}, {"matches", matches},
                                      {"hint", QStringLiteral("Multiple processes matched name_filter. Pick the exact pid and call mem_attach_game with action=\"attach\" and pid.")}});
                        return true;
                    }
                }
            }

            if (autoSelectRenderer && pid > 0) {
                const qint64 recPid = m_memoryEngine->resolveRecommendedRendererPid(pid);
                if (recPid > 0 && recPid != pid) {
                    redirectedFromBrowserPid = pid;
                    pid = recPid;
                }
            }

            QString err;
            if (!m_memoryEngine->attach(pid, &err)) {
                toolError("mem-attach-failed", "not-executed", {{"pid", pid}, {"hint", err}});
                return true;
            }
            const auto attachedProc = m_memoryEngine->attachedProcess();
            const QString effRole = attachedProc.role.isEmpty() ? QStringLiteral("main") : attachedProc.role;
            const QString effEngine = attachedProc.engineHint.isEmpty() ? QStringLiteral("native") : attachedProc.engineHint;
            const QString encHint = MemoryCheatEngine::encodingHintForEngine(effEngine);
            QString hint = QStringLiteral("Attached successfully (engine=%1, encoding=%2). Next call mem_locate_value with action=\"start\" and the value currently shown in-game (type defaults to engine-aware \"auto\").")
                .arg(effEngine, encHint);
            if (redirectedFromBrowserPid > 0) {
                hint = QStringLiteral("Auto-redirected from browser PID %1 to V8 renderer PID %2. ").arg(redirectedFromBrowserPid).arg(attachedProc.pid) + hint;
            }
            QJsonObject out{
                {"ok", true},
                {"action", "attach"},
                {"attached", true},
                {"process", attachedProc.toJson()},
                {"role", effRole},
                {"engineHint", effEngine},
                {"encodingHint", encHint},
                {"hint", hint}
            };
            if (redirectedFromBrowserPid > 0) {
                out["redirectedFromBrowserPid"] = redirectedFromBrowserPid;
            }
            if (!m_evidence.contains("target")) m_evidence["state"] = "read";
            completeTool(out);
            return true;
        }
        toolError("invalid-mem-action");
        return true;
    }
    if (name == "mem_locate_value") {
        if (!m_memoryEngine) { toolError("mem-engine-unavailable"); return true; }
        const QJsonObject res = m_memoryEngine->locateValue(m_arguments);
        if (!res.value("ok").toBool()) {
            toolError(res.value("error").toString(QStringLiteral("mem-locate-failed")), "not-executed", res);
            return true;
        }
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        completeTool(res);
        return true;
    }
    if (name == "mem_inspect_memory") {
        if (!m_memoryEngine) { toolError("mem-engine-unavailable"); return true; }
        if (!m_memoryEngine->isAttached()) { toolError("mem-not-attached"); return true; }
        const auto action = m_arguments.value("action").toString().trimmed().toLower();
        QJsonObject res;
        if (action == "read") {
            quint64 addr = 0;
            if (!MemoryCheatEngine::parseAddress(m_arguments.value("address"), &addr)) { toolError("invalid-address"); return true; }
            const auto type = m_arguments.value("type").toString(QStringLiteral("i32"));
            res = m_memoryEngine->readValue(addr, type);
        } else if (action == "aob_scan") {
            res = m_memoryEngine->scanAob(m_arguments.value("pattern").toString(),
                                          m_arguments.value("module").toString(),
                                          m_arguments.value("limit").toInt(20));
        } else if (action == "pointer_chain") {
            quint64 baseOff = 0;
            if (!MemoryCheatEngine::parseAddress(m_arguments.value("base_offset"), &baseOff)) { toolError("invalid-address"); return true; }
            QList<qint64> offsets;
            for (const auto &v : m_arguments.value("offsets").toArray()) offsets.append(v.toVariant().toLongLong());
            res = m_memoryEngine->resolvePointerChain(m_arguments.value("module").toString(), baseOff, offsets, m_arguments.value("type").toString());
        } else if (action == "list_freezes") {
            res = QJsonObject{{"ok", true}, {"action", "list_freezes"}, {"freezes", m_memoryEngine->listFreezes()}};
        } else {
            toolError("invalid-mem-action");
            return true;
        }
        if (!res.value("ok").toBool()) {
            toolError(res.value("error").toString(QStringLiteral("mem-inspect-failed")), "not-executed", res);
            return true;
        }
        if (!m_evidence.contains("target")) m_evidence["state"] = "read";
        completeTool(res);
        return true;
    }
    if (name == "mem_apply_value_cheat") {
        if (!m_memoryEngine) { toolError("mem-engine-unavailable"); return true; }
        if (!m_memoryEngine->isAttached()) { toolError("mem-not-attached"); return true; }
        const auto action = m_arguments.value("action").toString().trimmed().toLower();
        if (action != "set" && action != "freeze" && action != "unfreeze" && action != "revert" && action != "clear_all") {
            toolError("invalid-mem-action");
            return true;
        }
        QJsonArray enrichedTargets;
        QJsonArray invalidTargets;
        if (action == "set" || action == "freeze" || action == "unfreeze") {
            const auto targets = m_arguments.value("targets").toArray();
            if (targets.isEmpty()) { toolError("mem-targets-required"); return true; }
            for (const auto &item : targets) {
                const auto obj = item.toObject();
                quint64 addr = 0;
                if (!MemoryCheatEngine::parseAddress(obj.value("address"), &addr)) { toolError("invalid-address"); return true; }
                const QString typeStr = obj.value("type").toString(QStringLiteral("i32"));
                if (action == "set" || action == "freeze") {
                    MemoryCheatEngine::ValueType vt{};
                    if (!MemoryCheatEngine::parseValueType(typeStr, &vt)) { toolError("invalid-value-type"); return true; }
                    if (obj.value("value").isUndefined() || obj.value("value").isNull()) { toolError("value-required"); return true; }
                }
                QJsonObject row{
                    {"address", MemoryCheatEngine::formatAddress(addr)},
                    {"moduleOffset", m_memoryEngine->formatModuleOffset(addr)},
                    {"type", typeStr}
                };
                if (action == "set" || action == "freeze") {
                    const QJsonObject cur = m_memoryEngine->readValue(addr, typeStr);
                    const bool curOk = cur.value("ok").toBool();
                    const QJsonValue curVal = cur.value("value");
                    if (!curOk || curVal.isNull() || curVal.isUndefined()) {
                        invalidTargets.append(QJsonObject{
                            {"address", MemoryCheatEngine::formatAddress(addr)},
                            {"type", typeStr},
                            {"error", curOk ? QStringLiteral("stale-tagged-slot") : cur.value("error").toString(QStringLiteral("read-memory-failed"))}
                        });
                        continue;
                    }
                    row["before"] = curVal;
                    row["value"] = obj.value("value");
                }
                enrichedTargets.append(row);
            }
        }
        if (!m_memoryEngine->isAttached()) {
            toolError("mem-not-attached");
            return true;
        }
        if (!invalidTargets.isEmpty()) {
            toolError(QStringLiteral("stale-memory-target"), QStringLiteral("not-executed"), QJsonObject{
                {"invalidTargets", invalidTargets},
                {"hint", QStringLiteral("One or more target addresses failed live pre-read or returned null (e.g. a V8 Smi / Ruby Fixnum slot was relocated by GC into a pointer). Run mem_locate_value(action=\"narrow\") or re-scan before calling mem_apply_value_cheat, and never include null/stale targets.")}
            });
            return true;
        }
        if (confirmationKey(name, m_arguments) != m_repliedKey) {
            const auto proc = m_memoryEngine->attachedProcess();
            QJsonObject summary{
                {"tool", name},
                {"action", action},
                {"processName", proc.name},
                {"pid", proc.pid},
                {"targets", enrichedTargets},
                {"count", enrichedTargets.size()}
            };
            if (action == "freeze") summary["intervalMs"] = qBound(10, m_arguments.value("interval_ms").toInt(50), 5000);
            requestConfirmation(summary);
            return true;
        }
        m_repliedKey.clear();
        applyMemoryCheat();
        return true;
    }
    if (name == "mem_analyze_value_writer") {
        if (!m_memoryEngine) { toolError("mem-engine-unavailable"); return true; }
        if (!m_memoryEngine->isAttached()) { toolError("mem-not-attached"); return true; }
        quint64 addr = 0;
        if (!MemoryCheatEngine::parseAddress(m_arguments.value("address"), &addr) || addr == 0) {
            toolError("invalid-address");
            return true;
        }
        const QString typeStr = m_arguments.value("type").toString(QStringLiteral("i32"));
        MemoryCheatEngine::ValueType vt = MemoryCheatEngine::ValueType::I32;
        int watchSize = 4;
        if (MemoryCheatEngine::parseValueType(typeStr, &vt)) {
            const int sz = MemoryCheatEngine::valueTypeByteSize(vt);
            if (sz > 0) watchSize = sz;
        }
        const QString intent = m_arguments.value("intent").toString(QStringLiteral("inspect_writer"));
        const int timeoutMs = qBound(500, m_arguments.value("timeout_ms").toInt(8000), 30000);

        if (m_memAnalyzeWatcher && m_memAnalyzeWatcher->isRunning()) {
            if (m_memAnalyzeCancel) m_memAnalyzeCancel->store(true, std::memory_order_relaxed);
            m_memAnalyzeWatcher->waitForFinished();
        }

        // Capture a self-contained value snapshot + duplicated read HANDLE on the main thread
        // so the background worker NEVER touches MemoryCheatEngine, m_patcher, m_modules, or m_processHandle.
        MemoryCheatEngine::WriterAnalyzeSnapshot snap = m_memoryEngine->snapshotForWriterAnalysis();
        if (!snap.ok) {
            toolError(snap.error.isEmpty() ? QStringLiteral("mem-not-attached") : snap.error);
            return true;
        }

        if (!m_memAnalyzeWatcher) {
            m_memAnalyzeWatcher = new QFutureWatcher<QJsonObject>(this);
        }
        disconnect(m_memAnalyzeWatcher, nullptr, this, nullptr);

        auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
        m_memAnalyzeCancel = cancelFlag;
        const quint64 generation = m_generation;
        m_stage = QStringLiteral("mem-analyze");
        setState(QStringLiteral("reading"));

        connect(m_memAnalyzeWatcher, &QFutureWatcher<QJsonObject>::finished, this, [this, generation]() {
            if (generation != m_generation || !active()) return;
            const QJsonObject res = m_memAnalyzeWatcher->result();
            if (!res.value("ok").toBool()) {
                toolError(res.value("error").toString(QStringLiteral("mem-analyze-failed")), "not-executed", res);
                return;
            }
            if (!m_evidence.contains("target")) m_evidence["state"] = "read";
            completeTool(res);
        });

        void *dupReadHandle = snap.readHandle;
        const qint64 pid = snap.pid;
        const bool is64Bit = snap.is64Bit;
        const QList<MemoryCheatEngine::ModuleInfo> modulesCopy = std::move(snap.modules);
        m_memAnalyzeWatcher->setFuture(QtConcurrent::run(
            [dupReadHandle, pid, is64Bit, modulesCopy, addr, watchSize, intent, timeoutMs, cancelFlag]() {
                return MemoryCodePatcher::analyzeValueWriter(
                    dupReadHandle, pid, is64Bit, modulesCopy, addr, watchSize, intent, timeoutMs, cancelFlag.get());
            }));
        return true;
    }
    if (name == "mem_apply_code_patch") {
        if (!m_memoryEngine) { toolError("mem-engine-unavailable"); return true; }
        if (!m_memoryEngine->isAttached()) { toolError("mem-not-attached"); return true; }
        const auto action = m_arguments.value("action").toString().trimmed().toLower();
        if (action == "list_patches") {
            const QJsonArray patches = m_memoryEngine->listCodePatches();
            if (!m_evidence.contains("target")) m_evidence["state"] = "read";
            completeTool(QJsonObject{{"ok", true}, {"action", "list_patches"}, {"activePatchCount", patches.size()}, {"patches", patches}});
            return true;
        }
        if (action != "nop_instruction" && action != "custom_asm" && action != "revert_patch" && action != "revert_all") {
            toolError("invalid-patch-action");
            return true;
        }
        const QJsonObject preview = m_memoryEngine->previewCodePatch(m_arguments);
        if (!preview.value("ok").toBool()) {
            toolError(preview.value("error").toString(QStringLiteral("code-patch-preview-failed")), "not-executed", preview);
            return true;
        }
        if (confirmationKey(name, m_arguments) != m_repliedKey) {
            const auto proc = m_memoryEngine->attachedProcess();
            QJsonObject summary = preview;
            summary["tool"] = name;
            summary["action"] = action;
            summary["processName"] = proc.name;
            summary["pid"] = proc.pid;
            requestConfirmation(summary);
            return true;
        }
        m_repliedKey.clear();
        applyMemoryCodePatch();
        return true;
    }
    return false;
}

void UnityAgentController::applyMemoryCheat()
{
    if (!m_memoryEngine || !m_memoryEngine->isAttached()) {
        toolError("mem-not-attached", "not-executed");
        return;
    }
    const auto action = m_arguments.value("action").toString().trimmed().toLower();
    QJsonObject result{{"action", action}, {"confirmed", true}};
    bool anySuccess = false;
    bool allVerified = true;

    if (action == "set" || action == "freeze" || action == "unfreeze") {
        const int intervalMs = qBound(10, m_arguments.value("interval_ms").toInt(50), 5000);
        QJsonArray rows;
        int succeeded = 0, failed = 0;
        for (const auto &item : m_arguments.value("targets").toArray()) {
            const auto obj = item.toObject();
            quint64 addr = 0;
            if (!MemoryCheatEngine::parseAddress(obj.value("address"), &addr)) {
                rows.append(QJsonObject{{"ok", false}, {"error", "invalid-address"}});
                ++failed;
                allVerified = false;
                continue;
            }
            const QString typeStr = obj.value("type").toString(QStringLiteral("i32"));
            QJsonObject row;
            if (action == "set") {
                row = m_memoryEngine->writeValue(addr, typeStr, obj.value("value"));
                if (!row.value("verified").toBool()) allVerified = false;
            } else if (action == "freeze") {
                row = m_memoryEngine->setFreeze(addr, typeStr, obj.value("value"), intervalMs);
                if (!row.value("verified").toBool()) allVerified = false;
            } else {
                row = m_memoryEngine->unfreeze(addr);
            }
            if (row.value("ok").toBool()) { ++succeeded; anySuccess = true; }
            else { ++failed; allVerified = false; }
            rows.append(row);
        }
        result["results"] = rows;
        result["succeeded"] = succeeded;
        result["failed"] = failed;
        result["activeFreezes"] = m_memoryEngine->listFreezes().size();
        if (!anySuccess) {
            const QString firstErr = rows.isEmpty() ? QStringLiteral("all-actions-failed")
                : rows.first().toObject().value("error").toString(QStringLiteral("all-actions-failed"));
            toolError(firstErr, "not-executed", result);
            return;
        }
    } else if (action == "revert") {
        const QJsonObject r = m_memoryEngine->revertLast();
        if (!r.value("ok").toBool()) {
            toolError(r.value("error").toString(QStringLiteral("nothing-to-revert")), "not-executed", r);
            return;
        }
        anySuccess = true;
        allVerified = r.value("verified").toBool();
        result["result"] = r;
    } else if (action == "clear_all") {
        const QJsonObject r = m_memoryEngine->revertAll();
        if (!r.value("ok").toBool()) {
            toolError(r.value("error").toString(QStringLiteral("clear-all-failed")), "not-executed", r);
            return;
        }
        anySuccess = true;
        result["result"] = r;
    }

    result["ok"] = anySuccess;
    result["executed"] = anySuccess;
    result["state"] = (action == "set" || action == "freeze" || action == "revert")
        ? (allVerified ? QStringLiteral("verified") : QStringLiteral("executed-unverified"))
        : QStringLiteral("completed");
    m_roundReset = qMax(m_roundReset, 1);
    m_evidence["result"] = result;
    m_evidence["state"] = result.value("state");
    emit evidenceChanged(m_evidence);
    completeTool(result);
}

void UnityAgentController::applyMemoryCodePatch()
{
    if (!m_memoryEngine) { toolError("mem-engine-unavailable"); return; }
    if (!m_memoryEngine->isAttached()) { toolError("mem-not-attached"); return; }

    QJsonObject res = m_memoryEngine->applyCodePatch(m_arguments);
    if (!res.value("ok").toBool()) {
        toolError(res.value("error").toString(QStringLiteral("code-patch-failed")), "not-executed", res);
        return;
    }

    const bool hasVerified = res.contains("verified");
    const bool verified = res.value("verified").toBool();
    res["executed"] = true;
    res["state"] = hasVerified
        ? (verified ? QStringLiteral("verified") : QStringLiteral("executed-unverified"))
        : QStringLiteral("completed");
    m_roundReset = qMax(m_roundReset, 1);
    m_evidence["result"] = res;
    m_evidence["state"] = res.value("state");
    emit evidenceChanged(m_evidence);
    completeTool(res);
}
