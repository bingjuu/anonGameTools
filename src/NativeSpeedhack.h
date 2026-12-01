#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include <QHash>
#include <QObject>
#include <QString>
#include <QtGlobal>

struct SpeedhackSharedState;

// On-demand native Win32 speedhack manager (x64 & WOW64 x86).
// Zero injection when multiplier == 1.0 or when target has anti-cheat.
class NativeSpeedhack : public QObject
{
    Q_OBJECT
public:
    explicit NativeSpeedhack(QObject *parent = nullptr);
    ~NativeSpeedhack() override;

    static constexpr double kMinMultiplier = 0.1;
    static constexpr double kMaxMultiplier = 10.0;

    static double clampMultiplier(double multiplier);
    static QString sharedMemoryName(qint64 pid);
    static QString speedhackDir();
    static bool isTargetWow64X86(qint64 pid, bool *okOut = nullptr);

    // Sets process speed multiplier (0.1..10.0).
    // - If multiplier == 1.0 and pid is not yet injected: pure no-op, returns true.
    // - If hasAntiCheat == true: refuses injection, returns false with reason in errorOut.
    // - Injects speedhack_x64.dll or speedhack_x86.dll strictly on first non-1.0x call.
    // - Subsequent calls update shared memory in O(1) without spawning remote threads.
    bool setSpeed(qint64 pid, double multiplier, bool hasAntiCheat, QString *errorOut = nullptr);

    // Detaches pid (or all tracked pids if pid == 0): restores multiplier to 1.0,
    // signals DLL unload, and closes shared memory handles.
    void detach(qint64 pid = 0);

    bool isInjected(qint64 pid) const;
    double currentSpeed(qint64 pid) const;

signals:
    void speedChanged(qint64 pid, double multiplier, bool injected);

private:
    struct TrackedProcess {
        void *mappingHandle = nullptr;
        SpeedhackSharedState *view = nullptr;
        bool isX86 = false;
        double multiplier = 1.0;
    };

    bool ensureInjected(qint64 pid, TrackedProcess &entry, QString *errorOut);
    bool injectX64(qint64 pid, const QString &dllPath, QString *errorOut);
    bool injectX86(qint64 pid, const QString &dllPath, QString *errorOut);
    void releaseEntry(qint64 pid, TrackedProcess &entry);

    QHash<qint64, TrackedProcess> m_tracked;
};
