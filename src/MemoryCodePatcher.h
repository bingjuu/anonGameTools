#pragma once

#include "MemoryCheatEngine.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <atomic>

class MemoryCodePatcher
{
public:
    struct PatchRecord {
        QString id;
        quint64 address = 0;
        QString moduleOffset;
        QByteArray originalBytes;
        QByteArray patchedBytes;
        QString originalAsm;
        QString patchedAsm;
        QString action;
    };

    MemoryCodePatcher() = default;
    ~MemoryCodePatcher() = default;

    // Goal-oriented Win32 DR0 hardware write breakpoint + automatic Zydis disassembly & classification.
    // Static & self-contained: takes ownership of duplicatedReadHandle and closes it before returning.
    static QJsonObject analyzeValueWriter(void *duplicatedReadHandle,
                                          qint64 pid,
                                          bool is64Bit,
                                          const QList<MemoryCheatEngine::ModuleInfo> &modules,
                                          quint64 address,
                                          int watchSize,
                                          const QString &intent,
                                          int timeoutMs = 8000,
                                          const std::atomic<bool> *cancelFlag = nullptr);

    // Read-only preview used to populate the confirmation card with exact oldAsm -> newAsm & byte diff
    QJsonObject previewCodePatch(void *processHandle,
                                 bool is64Bit,
                                 const QList<MemoryCheatEngine::ModuleInfo> &modules,
                                 const QJsonObject &params) const;

    // Apply boundary-aligned NOP or custom_asm patch, or revert_patch / revert_all / list_patches
    QJsonObject applyCodePatch(void *processHandle,
                               bool is64Bit,
                               const QList<MemoryCheatEngine::ModuleInfo> &modules,
                               const QJsonObject &params);

    QJsonObject revertPatch(void *processHandle, const QString &patchId);
    QJsonObject revertAllPatches(void *processHandle);
    QJsonArray listPatches() const;
    void clearRecords();

private:
    struct PlannedPatch {
        bool ok = false;
        QString error;
        QString hint;
        QString existingPatchId;
        QString action;
        quint64 address = 0;
        QString moduleOffset;
        QByteArray originalBytes;
        QByteArray patchedBytes;
        QString originalAsm;
        QString patchedAsm;
        int instructionsReplaced = 0;
    };

    PlannedPatch planPatch(void *processHandle,
                           bool is64Bit,
                           const QList<MemoryCheatEngine::ModuleInfo> &modules,
                           const QJsonObject &params) const;

    QList<PatchRecord> m_patches;
    int m_nextPatchSeq = 1;
};
