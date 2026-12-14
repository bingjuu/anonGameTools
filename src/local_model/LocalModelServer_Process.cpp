#include "local_model/LocalModelServer.h"
#include "detail/LocalModelServerInternal.h"

#include "llm/EndpointPolicy.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QProcessEnvironment>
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
        m_process->stopSync(1000);
        m_process->deleteLater();
        m_process = nullptr;
    }

    m_currentAttemptGpu = useGpu;
    m_stoppingProcess = false;
    m_logLineBuffer.clear();
    m_recentLogs.clear();

    const QString modelPath = effectiveModelPath(m_activeConfig);
    const QString mmprojPath = effectiveMmprojPath(m_activeConfig);
    const QString alias = agt::llm_policy::localModelAlias(m_activeConfig);
    const QString key = runtimeApiKey().trimmed();
    const QStringList launchArgs = buildLaunchArgs(modelPath, m_activePort, useGpu, alias, mmprojPath, QString());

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

    emit logLine(QStringLiteral("[LocalModel] 启动进程 (%1, port=%2, LLAMA_API_KEY=%3): %4 %5")
                     .arg(useGpu ? QStringLiteral("GPU") : QStringLiteral("CPU"))
                     .arg(m_activePort)
                     .arg(key.isEmpty() ? QStringLiteral("(none)") : QStringLiteral("***"))
                     .arg(program, redactLaunchArgsForLog(args).join(QLatin1Char(' '))));
    if (!self || m_state != State::Starting || m_stoppingProcess)
        return;

    QProcessEnvironment procEnv = QProcessEnvironment::systemEnvironment();
    if (!key.isEmpty()) {
        procEnv.insert(QStringLiteral("LLAMA_API_KEY"), key);
    } else {
        procEnv.remove(QStringLiteral("LLAMA_API_KEY"));
    }

    agt::proc::LaunchSpec spec;
    spec.program = program;
    spec.args = args;
    spec.workingDir = workDir;
    spec.env = procEnv;
    spec.hiddenWindow = true;
    spec.mergeChannels = true;

    m_process = new agt::proc::ManagedProcess(this);
    connect(m_process, &agt::proc::ManagedProcess::outputReady, this, &LocalModelServer::onProcessOutput);
    connect(m_process, &agt::proc::ManagedProcess::errorOccurred, this, &LocalModelServer::onProcessError);
    connect(m_process, &agt::proc::ManagedProcess::finished, this, &LocalModelServer::onProcessFinished);

    m_startupTimer.start();
    m_process->start(spec, &m_job);
    if (!self || m_state != State::Starting || !m_process)
        return;
    m_healthTimer.start(m_healthPollIntervalMs);
}

void LocalModelServer::onProcessOutput(const QByteArray &bytes)
{
    if (bytes.isEmpty())
        return;
    m_logLineBuffer.append(bytes);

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
    if (m_process) {
        onProcessOutput(m_process->readAllStandardOutput());
    }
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

void LocalModelServer::onProcessError(QProcess::ProcessError error, const QString &errorString)
{
    if (m_stoppingProcess)
        return;
    if (error != QProcess::FailedToStart)
        return;

    m_healthTimer.stop();
    abortHealthProbe();

    const QString errStr = !errorString.isEmpty() ? errorString : QStringLiteral("FailedToStart");
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    m_job.close();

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

        m_job.close();
        const QString tail = m_recentLogs.isEmpty() ? QString() : (QStringLiteral(" — ") + m_recentLogs.last());
        failWithError(
            QStringLiteral("本地模型启动失败（退出码 %1）%2").arg(exitCode).arg(tail),
            QStringLiteral("Local model failed to start (exit code %1)%2").arg(exitCode).arg(tail));
        return;
    }

    if (m_state == State::Running) {
        m_job.close();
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
            m_process->stopSync(2000);
            delete m_process;
            m_process = nullptr;
        }
        m_job.close();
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
