#include "LocalModelServer.h"
#include "LocalModelServerInternal.h"

#include "TranslationServer.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QUrl>

#ifdef Q_OS_WIN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <vector>
#else
#include <QTcpServer>
#endif

namespace {

QStringList redactLaunchArgsForLog(const QStringList &args)
{
    QStringList redacted = args;
    for (qsizetype i = 0; i < redacted.size(); ++i) {
        if (redacted[i] == QLatin1String("--api-key") && i + 1 < redacted.size()) {
            redacted[i + 1] = QStringLiteral("***");
            ++i;
        } else if (redacted[i].startsWith(QLatin1String("--api-key="))) {
            redacted[i] = QStringLiteral("--api-key=***");
        }
    }
    return redacted;
}

#ifdef Q_OS_WIN
bool isPortInWindowsTcpListenTable(int port)
{
    ULONG bufSize = 0;
    DWORD ret = GetTcpTable(nullptr, &bufSize, FALSE);
    if (ret != ERROR_INSUFFICIENT_BUFFER || bufSize == 0)
        return false;

    std::vector<BYTE> buf;
    for (int attempt = 0; attempt < 3; ++attempt) {
        buf.resize(bufSize);
        auto *table = reinterpret_cast<PMIB_TCPTABLE>(buf.data());
        ret = GetTcpTable(table, &bufSize, FALSE);
        if (ret == NO_ERROR) {
            const DWORD loopbackAddr = htonl(INADDR_LOOPBACK);
            for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                const MIB_TCPROW &row = table->table[i];
                if (row.dwState != MIB_TCP_STATE_LISTEN)
                    continue;
                const int localPort = static_cast<int>(ntohs(static_cast<u_short>(row.dwLocalPort & 0xFFFFu)));
                if (localPort != port)
                    continue;
                if (row.dwLocalAddr == 0 || row.dwLocalAddr == loopbackAddr)
                    return true;
            }
            return false;
        }
        if (ret != ERROR_INSUFFICIENT_BUFFER)
            return false;
    }
    return false;
}
#endif

bool isLocalIpv4PortAvailable(int port)
{
    if (port <= 0 || port > 65535)
        return false;
#ifdef Q_OS_WIN
    // Passive read-only OS table check catches 0.0.0.0:<port> and 127.0.0.1:<port> listeners
    // without binding a wildcard socket (never triggers Windows Defender Firewall).
    if (isPortInWindowsTcpListenTable(port))
        return false;

    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
        return false;
    struct WsaCleanupGuard {
        ~WsaCleanupGuard() { WSACleanup(); }
    } wsaGuard;

    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET)
        return false;

    BOOL exclusive = TRUE;
    if (setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   reinterpret_cast<const char *>(&exclusive), sizeof(exclusive)) != 0) {
        closesocket(sock);
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<u_short>(port));

    const bool ok = (bind(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0);
    closesocket(sock);
    return ok;
#else
    QTcpServer portProbe;
    if (!portProbe.listen(QHostAddress::LocalHost, static_cast<quint16>(port)))
        return false;
    portProbe.close();
    return true;
#endif
}

} // namespace

void LocalModelServer::beginLaunch()
{
    const int port = m_portOverride > 0 ? m_portOverride : m_activeConfig.local_model_port;
    if (!isLocalIpv4PortAvailable(port)) {
        failWithError(
            QStringLiteral("本地端口 %1 已被占用，请更换端口或先关闭占用程序").arg(port),
            QStringLiteral("Local port %1 is already in use; choose another port or close the conflicting program").arg(port));
        return;
    }

    ++m_launchGeneration;
    m_triedCpuFallback = false;
    m_activePort = port;
    m_activeModelFileName = normalizeModelFileName(m_activeConfig.local_model_path);
    m_activeBackend = Backend::None;
    if (m_apiKeyHolder) {
        std::lock_guard<std::mutex> lock(m_apiKeyHolder->mtx);
        m_apiKeyHolder->key = local_model_internal::generateEphemeralApiKey();
    }
    launchProcessAttempt(m_activeConfig.local_model_gpu);
}

void LocalModelServer::launchProcessAttempt(bool useGpu)
{
    QPointer<LocalModelServer> self(this);

    m_healthTimer.stop();
    abortHealthProbe();

    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->kill();
            m_process->waitForFinished(1000);
        }
        m_process->deleteLater();
        m_process = nullptr;
    }

    m_currentAttemptGpu = useGpu;
    m_stoppingProcess = false;
    m_logLineBuffer.clear();
    m_recentLogs.clear();

    const QString modelPath = effectiveModelPath(m_activeConfig);
    const QString mmprojPath = effectiveMmprojPath(m_activeConfig);
    const QString alias = TranslationServer::localModelAlias(m_activeConfig);
    const QStringList launchArgs = buildLaunchArgs(modelPath, m_activePort, useGpu, alias, mmprojPath, runtimeApiKey());

    QString program;
    QStringList args;
    QString workDir;
    if (!m_launchProgramOverride.isEmpty()) {
        program = m_launchProgramOverride;
        args = m_launchPrefixArgs + launchArgs;
        workDir = QDir(runtimeDir()).exists() ? runtimeDir() : QFileInfo(program).absolutePath();
    } else {
        program = runtimeExePath();
        args = launchArgs;
        workDir = runtimeDir();
    }

    setState(State::Starting,
             m_triedCpuFallback ? QStringLiteral("正在以 CPU 模式回退启动本地模型…")
                                : QStringLiteral("正在加载本地模型…"),
             m_triedCpuFallback ? QStringLiteral("Retrying local model in CPU fallback mode...")
                                : QStringLiteral("Loading local model..."));
    if (!self || m_state != State::Starting || m_stoppingProcess)
        return;

    emit logLine(QStringLiteral("[LocalModel] 启动进程 (%1, port=%2): %3 %4")
                     .arg(useGpu ? QStringLiteral("GPU") : QStringLiteral("CPU"))
                     .arg(m_activePort)
                     .arg(program, redactLaunchArgsForLog(args).join(QLatin1Char(' '))));
    if (!self || m_state != State::Starting || m_stoppingProcess)
        return;

    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    m_process->setWorkingDirectory(workDir);
#ifdef Q_OS_WIN
    m_process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *cpArgs) {
        cpArgs->flags |= CREATE_NO_WINDOW;
    });
#endif

    connect(m_process, &QProcess::started, this, &LocalModelServer::onProcessStarted);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &LocalModelServer::onProcessReadyRead);
    connect(m_process, &QProcess::errorOccurred, this, &LocalModelServer::onProcessError);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &LocalModelServer::onProcessFinished);

    m_startupTimer.start();
    m_process->start(program, args);
    if (!self || m_state != State::Starting || !m_process)
        return;
    m_healthTimer.start(m_healthPollIntervalMs);
}

void LocalModelServer::onProcessStarted()
{
    if (!m_process)
        return;
    assignProcessToJob(m_process->processId());
}

void LocalModelServer::onProcessReadyRead()
{
    if (!m_process)
        return;
    m_logLineBuffer.append(m_process->readAllStandardOutput());

    QStringList parsedLines;
    int pos = 0;
    int nl = -1;
    while ((nl = m_logLineBuffer.indexOf('\n', pos)) >= 0) {
        int len = nl - pos;
        if (len > 0 && m_logLineBuffer.at(pos + len - 1) == '\r')
            --len;
        if (len > 0) {
            const QString line = QString::fromUtf8(m_logLineBuffer.constData() + pos, len);
            if (!line.isEmpty())
                parsedLines.append(line);
        }
        pos = nl + 1;
    }
    if (pos > 0)
        m_logLineBuffer.remove(0, pos);

    QPointer<LocalModelServer> self(this);
    for (const QString &line : parsedLines) {
        if (!self)
            return;
        m_recentLogs.append(line);
        while (m_recentLogs.size() > 8)
            m_recentLogs.removeFirst();
        emit logLine(line);
    }
}

void LocalModelServer::flushProcessLogs()
{
    onProcessReadyRead();
    if (!m_logLineBuffer.isEmpty()) {
        QByteArray raw = m_logLineBuffer;
        m_logLineBuffer.clear();
        if (raw.endsWith('\r'))
            raw.chop(1);
        const QString line = QString::fromUtf8(raw);
        if (!line.isEmpty()) {
            m_recentLogs.append(line);
            while (m_recentLogs.size() > 8)
                m_recentLogs.removeFirst();
            emit logLine(line);
        }
    }
}

void LocalModelServer::onProcessError(QProcess::ProcessError error)
{
    if (m_stoppingProcess)
        return;
    if (error != QProcess::FailedToStart)
        return;

    m_healthTimer.stop();
    abortHealthProbe();

    const QString errStr = m_process ? m_process->errorString() : QStringLiteral("FailedToStart");
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    closeJobObject();

    failWithError(
        QStringLiteral("无法启动本地模型进程: %1").arg(errStr),
        QStringLiteral("Failed to start local model process: %1").arg(errStr));
}

void LocalModelServer::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    QPointer<LocalModelServer> self(this);
    flushProcessLogs();
    if (!self || m_stoppingProcess)
        return;

    m_healthTimer.stop();
    abortHealthProbe();

    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }

    if (m_state == State::Starting) {
        // GPU 模式在就绪前非零退出 → 自动回退 CPU (-ngl 0) 重试一次
        if (m_currentAttemptGpu && !m_triedCpuFallback && (exitStatus == QProcess::CrashExit || exitCode != 0)) {
            m_triedCpuFallback = true;
            const quint64 gen = m_launchGeneration;
            emit logLine(QStringLiteral("[LocalModel] GPU 启动失败（退出码 %1），自动以 CPU 模式 (-ngl 0) 重试…")
                             .arg(exitCode));
            QTimer::singleShot(0, this, [this, gen]() {
                if (gen != m_launchGeneration || m_state != State::Starting || m_stoppingProcess)
                    return;
                launchProcessAttempt(false);
            });
            return;
        }

        closeJobObject();
        const QString tail = m_recentLogs.isEmpty() ? QString() : (QStringLiteral(" — ") + m_recentLogs.last());
        failWithError(
            QStringLiteral("本地模型启动失败（退出码 %1）%2").arg(exitCode).arg(tail),
            QStringLiteral("Local model failed to start (exit code %1)%2").arg(exitCode).arg(tail));
        return;
    }

    if (m_state == State::Running) {
        closeJobObject();
        failWithError(
            QStringLiteral("本地模型进程意外退出（退出码 %1）").arg(exitCode),
            QStringLiteral("Local model process exited unexpectedly (exit code %1)").arg(exitCode));
    }
}

void LocalModelServer::onHealthPollTick()
{
    if (m_state != State::Starting) {
        m_healthTimer.stop();
        return;
    }

    if (m_startupTimer.elapsed() >= m_startupTimeoutMs) {
        ++m_launchGeneration;
        m_healthTimer.stop();
        abortHealthProbe();
        m_stoppingProcess = true;
        if (m_process) {
            m_process->disconnect(this);
            if (m_process->state() != QProcess::NotRunning) {
                m_process->kill();
                m_process->waitForFinished(2000);
            }
            delete m_process;
            m_process = nullptr;
        }
        closeJobObject();
        m_stoppingProcess = false;

        const int secs = qMax(1, m_startupTimeoutMs / 1000);
        failWithError(
            QStringLiteral("本地模型启动超时（%1 秒内未就绪）").arg(secs),
            QStringLiteral("Local model startup timed out (not ready within %1 s)").arg(secs));
        return;
    }

    if (m_healthReply)
        return;

    QNetworkRequest req{QUrl(QStringLiteral("http://127.0.0.1:%1/health").arg(m_activePort))};
    req.setTransferTimeout(qMin(2000, m_startupTimeoutMs));
    const QString apiKey = runtimeApiKey();
    if (!apiKey.isEmpty())
        req.setRawHeader("Authorization", QByteArray("Bearer ") + apiKey.toUtf8());
    QNetworkReply *reply = m_healthNam.get(req);
    m_healthReply = reply;
    connect(reply, &QNetworkReply::finished, this, &LocalModelServer::onHealthReplyFinished);
}

void LocalModelServer::onHealthReplyFinished()
{
    auto *reply = qobject_cast<QNetworkReply *>(sender());
    if (!reply)
        return;
    if (reply != m_healthReply) {
        reply->deleteLater();
        return;
    }

    m_healthReply = nullptr;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QByteArray body = (netErr == QNetworkReply::NoError && status == 200) ? reply->readAll() : QByteArray();
    reply->deleteLater();

    if (m_state != State::Starting)
        return;

    if (netErr == QNetworkReply::NoError && status == 200) {
        const QJsonObject obj = QJsonDocument::fromJson(body).object();
        if (obj.value(QStringLiteral("status")).toString() == QStringLiteral("ok")) {
            m_healthTimer.stop();
            if (m_currentAttemptGpu)
                m_activeBackend = Backend::Gpu;
            else if (m_triedCpuFallback)
                m_activeBackend = Backend::CpuFallback;
            else
                m_activeBackend = Backend::Cpu;

            QString detailZh;
            QString detailEn;
            if (m_activeBackend == Backend::Gpu) {
                detailZh = QStringLiteral("运行中 · 127.0.0.1:%1 (GPU)").arg(m_activePort);
                detailEn = QStringLiteral("Running · 127.0.0.1:%1 (GPU)").arg(m_activePort);
            } else if (m_activeBackend == Backend::CpuFallback) {
                detailZh = QStringLiteral("运行中 · 127.0.0.1:%1 (CPU 回退)").arg(m_activePort);
                detailEn = QStringLiteral("Running · 127.0.0.1:%1 (CPU fallback)").arg(m_activePort);
            } else {
                detailZh = QStringLiteral("运行中 · 127.0.0.1:%1 (CPU)").arg(m_activePort);
                detailEn = QStringLiteral("Running · 127.0.0.1:%1 (CPU)").arg(m_activePort);
            }
            emit logLine(QStringLiteral("[LocalModel] %1").arg(detailZh));
            setState(State::Running, detailZh, detailEn);
        }
    }
}

void LocalModelServer::abortHealthProbe()
{
    if (m_healthReply) {
        QNetworkReply *reply = m_healthReply;
        m_healthReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
}

bool LocalModelServer::ensureJobObject()
{
#ifdef Q_OS_WIN
    if (m_jobHandle)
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
    m_jobHandle = job;
    return true;
#else
    return false;
#endif
}

void LocalModelServer::assignProcessToJob(qint64 pid)
{
#ifdef Q_OS_WIN
    if (pid <= 0)
        return;
    if (!ensureJobObject())
        return;
    HANDLE proc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!proc)
        return;
    if (!AssignProcessToJobObject(static_cast<HANDLE>(m_jobHandle), proc)) {
        emit logLine(QStringLiteral("[LocalModel] AssignProcessToJobObject warning: GetLastError=%1").arg(GetLastError()));
    }
    CloseHandle(proc);
#else
    Q_UNUSED(pid);
#endif
}

void LocalModelServer::closeJobObject()
{
#ifdef Q_OS_WIN
    if (m_jobHandle) {
        CloseHandle(static_cast<HANDLE>(m_jobHandle));
        m_jobHandle = nullptr;
    }
#endif
}
