// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "foundation/ProcessSupervisor.h"
#include "foundation/ConfigManager.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUrl>
#include <QPointer>

#include <iterator>
#include <utility>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace agt::proc {

namespace {

void configureQProcess(QProcess &proc, const LaunchSpec &spec)
{
    proc.setProgram(spec.program);
    proc.setArguments(spec.args);
    if (!spec.workingDir.isEmpty())
        proc.setWorkingDirectory(spec.workingDir);
    if (!spec.env.isEmpty())
        proc.setProcessEnvironment(spec.env);
    proc.setProcessChannelMode(spec.mergeChannels ? QProcess::MergedChannels : QProcess::SeparateChannels);
    if (spec.nullStdIo) {
        proc.setStandardInputFile(QProcess::nullDevice());
        proc.setStandardOutputFile(QProcess::nullDevice());
        proc.setStandardErrorFile(QProcess::nullDevice());
    }
#ifdef Q_OS_WIN
    if (spec.hiddenWindow) {
        proc.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *cpArgs) {
            cpArgs->flags |= CREATE_NO_WINDOW;
        });
    }
#endif
}

} // namespace

// =========================================================================
// JobObject
// =========================================================================

JobObject::~JobObject()
{
    close();
}

JobObject::JobObject(JobObject &&other) noexcept
    : m_handle(other.m_handle)
{
    other.m_handle = nullptr;
}

JobObject &JobObject::operator=(JobObject &&other) noexcept
{
    if (this != &other) {
        close();
        m_handle = other.m_handle;
        other.m_handle = nullptr;
    }
    return *this;
}

bool JobObject::ensure()
{
#ifdef Q_OS_WIN
    if (m_handle)
        return true;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job)
        return false;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
        CloseHandle(job);
        return false;
    }
    m_handle = job;
    return true;
#else
    return false;
#endif
}

bool JobObject::assignPid(qint64 pid, QString *errorOut)
{
#ifdef Q_OS_WIN
    if (pid <= 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid PID for JobObject assignment");
        return false;
    }
    if (!ensure()) {
        if (errorOut) *errorOut = QStringLiteral("CreateJobObjectW failed (win32=%1)").arg(GetLastError());
        return false;
    }
    HANDLE proc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!proc) {
        if (errorOut) *errorOut = QStringLiteral("OpenProcess(pid=%1) failed (win32=%2)").arg(pid).arg(GetLastError());
        return false;
    }
    const BOOL ok = AssignProcessToJobObject(static_cast<HANDLE>(m_handle), proc);
    const DWORD gle = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(proc);
    if (!ok) {
        if (errorOut) *errorOut = QStringLiteral("AssignProcessToJobObject failed (win32=%1)").arg(gle);
        return false;
    }
    return true;
#else
    Q_UNUSED(pid);
    Q_UNUSED(errorOut);
    return false;
#endif
}

void JobObject::close() noexcept
{
#ifdef Q_OS_WIN
    if (m_handle) {
        CloseHandle(static_cast<HANDLE>(m_handle));
        m_handle = nullptr;
    }
#else
    m_handle = nullptr;
#endif
}

// =========================================================================
// ManagedProcess
// =========================================================================

ManagedProcess::ManagedProcess(QObject *parent)
    : QObject(parent)
{
    m_killTimer.setSingleShot(true);
    connect(&m_killTimer, &QTimer::timeout, this, [this]() {
        if (m_process && m_process->state() != QProcess::NotRunning) {
            m_process->kill();
        }
    });
}

ManagedProcess::~ManagedProcess()
{
    m_killTimer.stop();
    m_onStopDone = nullptr;
    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->kill();
            m_process->waitForFinished(1500);
        }
        delete m_process;
        m_process = nullptr;
    }
}

bool ManagedProcess::start(const LaunchSpec &spec, JobObject *job)
{
    if (spec.program.isEmpty())
        return false;

    ++m_stopGeneration;
    m_killTimer.stop();
    m_onStopDone = nullptr;

    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->kill();
            m_process->waitForFinished(1000);
        }
        m_process->deleteLater();
        m_process = nullptr;
    }

    m_attachedJob = job;
    m_process = new QProcess(this);
    configureQProcess(*m_process, spec);

    QProcess *proc = m_process;
    connect(proc, &QProcess::started, this, [this, proc]() {
        if (proc != m_process)
            return;
        const qint64 pid = proc->processId();
        if (m_attachedJob && pid > 0)
            m_attachedJob->assignPid(pid);
        emit started(pid);
    });
    connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc]() {
        if (proc != m_process)
            return;
        const QByteArray bytes = proc->readAllStandardOutput();
        if (!bytes.isEmpty())
            emit outputReady(bytes);
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError err) {
        if (proc != m_process)
            return;
        if (err == QProcess::FailedToStart) {
            m_killTimer.stop();
            auto cb = std::exchange(m_onStopDone, nullptr);
            emit errorOccurred(err, proc->errorString());
            if (cb) cb();
            return;
        }
        emit errorOccurred(err, proc->errorString());
    });
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, proc](int exitCode, QProcess::ExitStatus status) {
                if (proc != m_process)
                    return;
                m_killTimer.stop();
                auto cb = std::exchange(m_onStopDone, nullptr);
                emit finished(exitCode, status);
                if (cb)
                    cb();
            });

    proc->start();
    return true;
}

bool ManagedProcess::startDetached(const LaunchSpec &spec, qint64 *pidOut)
{
    if (pidOut)
        *pidOut = 0;
    if (spec.program.isEmpty())
        return false;
    QProcess proc;
    configureQProcess(proc, spec);
    return proc.startDetached(pidOut);
}

void ManagedProcess::terminateThenKillAsync(int graceMs, std::function<void()> onDone)
{
    ++m_stopGeneration;
    m_killTimer.stop();

    if (!m_process || m_process->state() == QProcess::NotRunning) {
        m_onStopDone = nullptr;
        if (onDone) {
            const quint64 gen = m_stopGeneration;
            QPointer<ManagedProcess> self(this);
            QTimer::singleShot(0, this, [self, gen, cb = std::move(onDone)]() {
                if (self && self->m_stopGeneration == gen && cb)
                    cb();
            });
        }
        return;
    }

    m_onStopDone = std::move(onDone);
    m_process->terminate();
    m_killTimer.start(qMax(1, graceMs));
}

void ManagedProcess::stopSync(int timeoutMs)
{
    ++m_stopGeneration;
    m_killTimer.stop();
    m_onStopDone = nullptr;

    if (!m_process)
        return;

    m_process->disconnect(this);
    if (m_process->state() != QProcess::NotRunning) {
        m_process->terminate();
        const int graceMs = qMin(150, qMax(50, timeoutMs / 5));
        if (!m_process->waitForFinished(graceMs)) {
            m_process->kill();
            m_process->waitForFinished(qMax(100, timeoutMs - graceMs));
        }
    }
    delete m_process;
    m_process = nullptr;
}

bool ManagedProcess::isRunning() const
{
    return m_process && m_process->state() != QProcess::NotRunning;
}

qint64 ManagedProcess::processId() const
{
    return m_process ? m_process->processId() : 0;
}

QString ManagedProcess::errorString() const
{
    return m_process ? m_process->errorString() : QString();
}

qint64 ManagedProcess::write(const QByteArray &data)
{
    return m_process ? m_process->write(data) : -1;
}

QByteArray ManagedProcess::readAllStandardOutput()
{
    return m_process ? m_process->readAllStandardOutput() : QByteArray();
}

QByteArray ManagedProcess::readAllStandardError()
{
    return m_process ? m_process->readAllStandardError() : QByteArray();
}

// =========================================================================
// Win32 process utilities
// =========================================================================

bool isProcessAliveWin32(qint64 pid)
{
#ifdef Q_OS_WIN
    if (pid <= 0)
        return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h)
        return GetLastError() != ERROR_INVALID_PARAMETER;
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return !ok || code == STILL_ACTIVE;
#else
    Q_UNUSED(pid);
    return false;
#endif
}

bool isHandleSignaled(void *nativeHandle) noexcept
{
    return waitHandle(nativeHandle, 0);
}

bool waitHandle(void *nativeHandle, unsigned long timeoutMs) noexcept
{
#ifdef Q_OS_WIN
    if (!nativeHandle || nativeHandle == INVALID_HANDLE_VALUE)
        return false;
    return WaitForSingleObject(static_cast<HANDLE>(nativeHandle), static_cast<DWORD>(timeoutMs)) == WAIT_OBJECT_0;
#else
    Q_UNUSED(nativeHandle);
    Q_UNUSED(timeoutMs);
    return false;
#endif
}

bool isAnyProcessRunningInDir(const QString &dir)
{
#ifdef Q_OS_WIN
    if (dir.isEmpty())
        return false;
    const QFileInfo dirFi(dir);
    QString canonical = dirFi.canonicalFilePath();
    if (canonical.isEmpty())
        canonical = dirFi.absoluteFilePath();
    QString dirPrefix = QDir::cleanPath(canonical).toLower();
    if (!dirPrefix.endsWith(QLatin1Char('/')))
        dirPrefix += QLatin1Char('/');

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    const DWORD selfPid = GetCurrentProcessId();
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == selfPid)
                continue;
            HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!hProc)
                continue;
            wchar_t pathBuf[MAX_PATH * 4] = {};
            DWORD pathLen = static_cast<DWORD>(std::size(pathBuf));
            if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &pathLen) && pathLen > 0) {
                const QString procPath = QDir::cleanPath(QString::fromWCharArray(pathBuf, int(pathLen))).toLower();
                if (procPath.startsWith(dirPrefix))
                    found = true;
            }
            CloseHandle(hProc);
        } while (!found && Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
#else
    Q_UNUSED(dir);
    return false;
#endif
}

bool isTargetWow64X86(qint64 pid, bool *okOut)
{
    if (okOut) *okOut = false;
#ifdef Q_OS_WIN
    if (pid <= 0)
        return false;

    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!hProc)
        return false;

    using IsWow64Process2Fn = BOOL(WINAPI *)(HANDLE, USHORT *, USHORT *);
    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto pIsWow64Process2 = hKernel32
        ? reinterpret_cast<IsWow64Process2Fn>(GetProcAddress(hKernel32, "IsWow64Process2"))
        : nullptr;

    if (pIsWow64Process2) {
        USHORT processMachine = IMAGE_FILE_MACHINE_UNKNOWN;
        USHORT nativeMachine = IMAGE_FILE_MACHINE_UNKNOWN;
        const BOOL ok = pIsWow64Process2(hProc, &processMachine, &nativeMachine);
        CloseHandle(hProc);
        if (!ok)
            return false;
        if (okOut) *okOut = true;
        return processMachine == IMAGE_FILE_MACHINE_I386;
    }

    BOOL wow64 = FALSE;
    const BOOL ok = IsWow64Process(hProc, &wow64);
    CloseHandle(hProc);
    if (!ok)
        return false;
    if (okOut) *okOut = true;
    return wow64 != FALSE;
#else
    Q_UNUSED(pid);
    return false;
#endif
}

bool runHiddenHelperSync(const QString &program,
                         const QStringList &args,
                         int timeoutMs,
                         QByteArray *stdOut,
                         QByteArray *stdErr,
                         int *exitCodeOut,
                         QString *errorOut)
{
    if (stdOut) stdOut->clear();
    if (stdErr) stdErr->clear();
    if (exitCodeOut) *exitCodeOut = -1;

    if (program.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Helper executable path is empty");
        return false;
    }

    LaunchSpec spec;
    spec.program = program;
    spec.args = args;
    spec.hiddenWindow = true;

    QProcess proc;
    configureQProcess(proc, spec);
    proc.start();
    if (!proc.waitForStarted(qMin(5000, qMax(500, timeoutMs)))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to start %1: %2").arg(program, proc.errorString());
        return false;
    }
    if (!proc.waitForFinished(qMax(100, timeoutMs))) {
        proc.kill();
        proc.waitForFinished(1000);
        if (errorOut) *errorOut = QStringLiteral("%1 timed out").arg(QFileInfo(program).fileName());
        return false;
    }
    if (stdOut) *stdOut = proc.readAllStandardOutput();
    if (stdErr) *stdErr = proc.readAllStandardError();
    if (exitCodeOut) *exitCodeOut = proc.exitCode();
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const QString errTxt = QString::fromUtf8(stdErr ? *stdErr : proc.readAllStandardError()).trimmed();
        if (errorOut) {
            *errorOut = QStringLiteral("%1 failed (code=%2): %3")
                            .arg(QFileInfo(program).fileName())
                            .arg(proc.exitCode())
                            .arg(errTxt);
        }
        return false;
    }
    return true;
}

void applyProxyEnvironment(QProcessEnvironment &env, const AppConfig &cfg)
{
    if (cfg.proxy_mode != QStringLiteral("custom")) return;
    const QString address = cfg.proxy_address.trimmed();
    if (address.isEmpty() || address.contains(QRegularExpression(QStringLiteral("\\s")))) return;
    const QUrl url(address.contains(QStringLiteral("://")) ? address : (QStringLiteral("http://") + address));
    if (!url.isValid() || url.host().isEmpty() || url.port() <= 0 || url.port() > 65535) return;

    const QString scheme = (cfg.proxy_type.compare(QStringLiteral("socks5"), Qt::CaseInsensitive) == 0)
                               ? QStringLiteral("socks5")
                               : QStringLiteral("http");
    QString host = url.host();
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    const QString proxyUrl = QStringLiteral("%1://%2:%3").arg(scheme, host).arg(url.port());
    const QString noProxy = QStringLiteral("127.0.0.1,localhost");
    env.insert(QStringLiteral("HTTP_PROXY"), proxyUrl);
    env.insert(QStringLiteral("HTTPS_PROXY"), proxyUrl);
    env.insert(QStringLiteral("http_proxy"), proxyUrl);
    env.insert(QStringLiteral("https_proxy"), proxyUrl);
    env.insert(QStringLiteral("NO_PROXY"), noProxy);
    env.insert(QStringLiteral("no_proxy"), noProxy);
}

} // namespace agt::proc
