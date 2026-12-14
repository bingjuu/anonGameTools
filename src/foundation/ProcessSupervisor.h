// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>

struct AppConfig;

namespace agt::proc {

struct LaunchSpec {
    QString program;
    QStringList args;
    QString workingDir;
    QProcessEnvironment env; // empty => inherit current environment
    bool hiddenWindow = true;
    bool mergeChannels = false;
    bool nullStdIo = false;
};

// Move-only RAII wrapper for a Win32 Job Object configured with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE.
class JobObject {
public:
    JobObject() = default;
    ~JobObject();

    JobObject(const JobObject &) = delete;
    JobObject &operator=(const JobObject &) = delete;

    JobObject(JobObject &&other) noexcept;
    JobObject &operator=(JobObject &&other) noexcept;

    bool ensure();
    bool assignPid(qint64 pid, QString *errorOut = nullptr);
    void close() noexcept;
    bool isValid() const noexcept { return m_handle != nullptr; }

private:
    void *m_handle = nullptr;
};

// Supervised child process with unified CREATE_NO_WINDOW, optional JobObject attachment,
// and non-blocking async terminate->kill escalation.
class ManagedProcess : public QObject {
    Q_OBJECT
public:
    explicit ManagedProcess(QObject *parent = nullptr);
    ~ManagedProcess() override;

    bool start(const LaunchSpec &spec, JobObject *job = nullptr);
    static bool startDetached(const LaunchSpec &spec, qint64 *pidOut = nullptr);

    // Non-blocking: sends terminate(), schedules kill() after graceMs, and invokes onDone on finish.
    void terminateThenKillAsync(int graceMs, std::function<void()> onDone = {});

    // Explicit synchronous stop ONLY for destructor/shutdown paths that must release resources first.
    void stopSync(int timeoutMs = 2000);

    bool isRunning() const;
    qint64 processId() const;
    QString errorString() const;
    qint64 write(const QByteArray &data);
    QByteArray readAllStandardOutput();
    QByteArray readAllStandardError();
    QProcess *rawProcess() noexcept { return m_process; }

signals:
    void started(qint64 pid);
    void outputReady(const QByteArray &bytes);
    void errorOccurred(QProcess::ProcessError error, const QString &errorString);
    void finished(int exitCode, QProcess::ExitStatus exitStatus);

private:
    QProcess *m_process = nullptr;
    JobObject *m_attachedJob = nullptr;
    QTimer m_killTimer;
    quint64 m_stopGeneration = 0;
    std::function<void()> m_onStopDone;
};

// Checks whether a process PID is currently alive (distinguishing exited handles via STILL_ACTIVE).
bool isProcessAliveWin32(qint64 pid);

// Non-blocking check whether a Win32 HANDLE is signaled (WaitForSingleObject(h, 0) == WAIT_OBJECT_0).
bool isHandleSignaled(void *nativeHandle) noexcept;

// Waits on a Win32 HANDLE up to timeoutMs (must only be called on worker threads, never UI thread for >0ms).
bool waitHandle(void *nativeHandle, unsigned long timeoutMs) noexcept;

// Checks whether any process (excluding self) has its executable image inside dir.
bool isAnyProcessRunningInDir(const QString &dir);

// Queries whether a running target PID is a 32-bit WOW64 x86 process.
bool isTargetWow64X86(qint64 pid, bool *okOut = nullptr);

// Runs a short-lived helper executable hidden (CREATE_NO_WINDOW) synchronously with a hard timeout.
bool runHiddenHelperSync(const QString &program,
                         const QStringList &args,
                         int timeoutMs,
                         QByteArray *stdOut = nullptr,
                         QByteArray *stdErr = nullptr,
                         int *exitCodeOut = nullptr,
                         QString *errorOut = nullptr);

// Injects HTTP(S)_PROXY and NO_PROXY=127.0.0.1,localhost into child environment when custom proxy is active.
void applyProxyEnvironment(QProcessEnvironment &env, const AppConfig &cfg);

} // namespace agt::proc
