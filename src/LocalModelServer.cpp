#include "LocalModelServer.h"

#include "Deployment.h"
#include "TranslationServer.h"
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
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

bool atomicReplaceFile(const QString &srcPath, const QString &dstPath, QString *errOut)
{
#ifdef Q_OS_WIN
    const QString srcNative = QDir::toNativeSeparators(srcPath);
    const QString dstNative = QDir::toNativeSeparators(dstPath);
    if (MoveFileExW(reinterpret_cast<const wchar_t *>(srcNative.utf16()),
                    reinterpret_cast<const wchar_t *>(dstNative.utf16()),
                    MOVEFILE_REPLACE_EXISTING)) {
        return true;
    }
    if (errOut)
        *errOut = QStringLiteral("MoveFileExW failed (GetLastError=%1)").arg(GetLastError());
    return false;
#else
    QFile::remove(dstPath);
    if (QFile::rename(srcPath, dstPath))
        return true;
    if (errOut)
        *errOut = QStringLiteral("QFile::rename failed");
    return false;
#endif
}

struct ParsedContentRange {
    bool valid = false;
    qint64 start = -1;
    qint64 end = -1;
    qint64 total = -1; // -1 when '*'
};

ParsedContentRange parseContentRange(const QByteArray &rawHeader)
{
    ParsedContentRange res;
    const QByteArray h = rawHeader.trimmed();
    if (h.size() < 6 || h.left(6).toLower() != "bytes ")
        return res;
    const QByteArray spec = h.mid(6).trimmed();
    const int slash = spec.indexOf('/');
    if (slash <= 0 || slash + 1 >= spec.size())
        return res;
    const QByteArray rangePart = spec.left(slash).trimmed();
    const QByteArray totalPart = spec.mid(slash + 1).trimmed();

    const int dash = rangePart.indexOf('-');
    if (dash <= 0 || dash + 1 >= rangePart.size())
        return res;

    bool okStart = false;
    bool okEnd = false;
    const qint64 start = rangePart.left(dash).trimmed().toLongLong(&okStart);
    const qint64 end = rangePart.mid(dash + 1).trimmed().toLongLong(&okEnd);
    if (!okStart || !okEnd || start < 0 || end < start)
        return res;

    qint64 total = -1;
    if (totalPart != "*") {
        bool okTotal = false;
        total = totalPart.toLongLong(&okTotal);
        if (!okTotal || total <= end)
            return res;
    }

    res.valid = true;
    res.start = start;
    res.end = end;
    res.total = total;
    return res;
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

bool isRedirecting(const QNetworkReply *reply)
{
    return reply && reply->attribute(QNetworkRequest::RedirectionTargetAttribute).isValid();
}

QString formatSize(qint64 bytes)
{
    if (bytes < 0)
        return QStringLiteral("?");
    const double gb = double(bytes) / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 1.0)
        return QStringLiteral("%1 GB").arg(gb, 0, 'f', 1);
    const double mb = double(bytes) / (1024.0 * 1024.0);
    if (mb >= 1.0)
        return QStringLiteral("%1 MB").arg(mb, 0, 'f', 1);
    const double kb = double(bytes) / 1024.0;
    if (kb >= 1.0)
        return QStringLiteral("%1 KB").arg(kb, 0, 'f', 0);
    return QStringLiteral("%1 B").arg(bytes);
}

} // namespace

const QList<LocalModelServer::BuiltInModel> &LocalModelServer::builtInModels()
{
    static const QList<BuiltInModel> kModels = {
        {
            "Sakura-4B",
            "Galtransl-v4-4B-2601-Q5_K_S.gguf",
            "galtransl-v4-4b",
            "https://huggingface.co/SakuraLLM/GalTransl-v4-4B-2601/resolve/main/Galtransl-v4-4B-2601-Q5_K_S.gguf",
            "SakuraLLM（2026-02）· 日译中专精（Galgame / 轻小说 / 二次元对话）· 约 2.6 GB，建议 4G+ 显存",
            "SakuraLLM (2026-02) · Japanese-to-Chinese specialist (visual novels / light novels) · ~2.6 GB, 4 GB+ VRAM recommended"
        },
        {
            "HY-MT3-1.8B",
            "Hy-MT3-1.8B-Q8_0.gguf",
            "hy-mt3-1.8b",
            "https://huggingface.co/tencent/Hy-MT3-1.8B-GGUF/resolve/main/Hy-MT3-1.8B-Q8_0.gguf",
            "腾讯混元（2026-11）· 英 / 日 / 韩等 102 语种通用，游戏文本与占位符优化 · 约 1.8 GB，轻量快速",
            "Tencent Hunyuan (2026-11) · 102 languages (EN/JA/KO/ZH), optimized for game text & placeholders · ~1.8 GB, fast & lightweight"
        },
        {
            "Index-Translate-2B",
            "Index-Translate-2B.Q6_K.gguf",
            "index-translate-2b",
            "https://huggingface.co/IndexTeam/Index-Translate-2B-GGUF/resolve/main/Index-Translate-2B.Q6_K.gguf",
            "Bilibili IndexTeam（2026-10）· 英 / 日 / 韩等 150 语种通用，术语与格式保持稳定 · 约 1.5 GB，轻量省资源",
            "Bilibili IndexTeam (2026-10) · 150 languages (EN/JA/KO/ZH), strong glossary & formatting fidelity · ~1.5 GB, lightweight"
        },
        {
            "TranslateGemma-4B",
            "translategemma-4b-it-Q4_K_M.gguf",
            "translategemma-4b",
            "https://huggingface.co/bullerwins/translategemma-4b-it-GGUF/resolve/main/translategemma-4b-it-Q4_K_M.gguf",
            "Google（2026-01）· 英 / 日 / 韩等 55 语种通用，欧美游戏英译中自然 · 约 2.3 GB，建议 4G+ 显存",
            "Google (2026-01) · 55 languages (EN/JA/KO/ZH), natural general/Western game translation · ~2.3 GB, 4 GB+ VRAM recommended"
        }
    };
    return kModels;
}

const LocalModelServer::BuiltInModel *LocalModelServer::findBuiltInModel(const QString &fileName)
{
    const QString trimmed = fileName.trimmed();
    if (trimmed.isEmpty())
        return nullptr;
    for (const BuiltInModel &m : builtInModels()) {
        if (trimmed.compare(QLatin1String(m.fileName), Qt::CaseInsensitive) == 0)
            return &m;
    }
    return nullptr;
}

QString LocalModelServer::normalizeModelFileName(const QString &raw)
{
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return QString::fromLatin1(kDefaultModelFileName);

    QString normalized = trimmed;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString base = QFileInfo(normalized).fileName().trimmed();
    if (base.isEmpty() || base == QLatin1String(".") || base == QLatin1String("..")
        || base.contains(QLatin1Char('/')) || base.contains(QLatin1Char('\\'))
        || base.contains(QLatin1Char(':'))) {
        return QString::fromLatin1(kDefaultModelFileName);
    }
    if (const BuiltInModel *preset = findBuiltInModel(base))
        return QString::fromLatin1(preset->fileName);
    return base;
}

LocalModelServer::LocalModelServer(QObject *parent)
    : QObject(parent)
{
    // 回环 /health 探活绝不走代理
    m_healthNam.setProxy(QNetworkProxy::NoProxy);

    m_downloadIdleTimer.setSingleShot(true);
    connect(&m_downloadIdleTimer, &QTimer::timeout, this, &LocalModelServer::onDownloadIdleTimeout);

    connect(&m_healthTimer, &QTimer::timeout, this, &LocalModelServer::onHealthPollTick);
}

LocalModelServer::~LocalModelServer()
{
    blockSignals(true);
    stopSync(3000);
    closeJobObject();
}

QString LocalModelServer::baseDir() const
{
    if (!m_baseDirOverride.isEmpty())
        return QDir::cleanPath(m_baseDirOverride);
    return QDir::cleanPath(deployment::vendorDir().absoluteFilePath(QStringLiteral("local-llm")));
}

QString LocalModelServer::modelsDir() const
{
    if (!m_baseDirOverride.isEmpty())
        return QDir::cleanPath(m_baseDirOverride) + QStringLiteral("/models");
    return QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/models"));
}

QString LocalModelServer::runtimeDir() const
{
    return baseDir() + QStringLiteral("/llama-server");
}

QString LocalModelServer::runtimeExePath() const
{
    return runtimeDir() + QStringLiteral("/llama-server.exe");
}

QString LocalModelServer::defaultModelPath() const
{
    return modelsDir() + QLatin1Char('/') + QLatin1String(kDefaultModelFileName);
}

QString LocalModelServer::effectiveModelPath(const AppConfig &cfg) const
{
    return modelsDir() + QLatin1Char('/') + normalizeModelFileName(cfg.local_model_path);
}

QList<LocalModelServer::ModelEntry> LocalModelServer::listModels() const
{
    const QString dirPath = modelsDir();
    QList<ModelEntry> entries;
    const auto &presets = builtInModels();
    entries.reserve(presets.size());

    for (const BuiltInModel &p : presets) {
        const QString fileName = QString::fromLatin1(p.fileName);
        const QFileInfo fi(dirPath + QLatin1Char('/') + fileName);
        const bool ok = fi.exists() && fi.isFile() && fi.size() > 0;
        ModelEntry entry;
        entry.fileName = fileName;
        entry.displayName = QString::fromUtf8(p.displayName);
        entry.descZh = QString::fromUtf8(p.descZh);
        entry.descEn = QString::fromUtf8(p.descEn);
        entry.isBuiltIn = true;
        entry.installed = ok;
        entry.fileSize = ok ? fi.size() : 0;
        entries.append(entry);
    }

    const QDir dir(dirPath);
    if (dir.exists()) {
        const QFileInfoList files = dir.entryInfoList(QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo &fi : files) {
            const QString name = fi.fileName();
            if (!name.endsWith(QStringLiteral(".gguf"), Qt::CaseInsensitive))
                continue;
            if (name.contains(QStringLiteral("mmproj"), Qt::CaseInsensitive))
                continue;
            if (findBuiltInModel(name) != nullptr)
                continue;
            if (fi.size() <= 0)
                continue;

            ModelEntry entry;
            entry.fileName = name;
            const QString shortName = fi.completeBaseName();
            entry.displayName = shortName.isEmpty() ? name : shortName;
            entry.isBuiltIn = false;
            entry.installed = true;
            entry.fileSize = fi.size();
            const QString sizeStr = formatSize(fi.size());
            entry.descZh = QStringLiteral("本地模型文件 · models/%1（%2）").arg(name, sizeStr);
            entry.descEn = QStringLiteral("Local model file · models/%1 (%2)").arg(name, sizeStr);
            entries.append(entry);
        }
    }

    return entries;
}

bool LocalModelServer::isRuntimeReady() const
{
    const QFileInfo fi(runtimeExePath());
    return fi.exists() && fi.isFile();
}

bool LocalModelServer::isModelReady(const AppConfig &cfg) const
{
    const QFileInfo fi(effectiveModelPath(cfg));
    return fi.exists() && fi.isFile() && fi.size() > 0;
}

bool LocalModelServer::isReadyToStart(const AppConfig &cfg) const
{
    return isRuntimeReady() && isModelReady(cfg);
}

QStringList LocalModelServer::buildLaunchArgs(const QString &modelPath, int port, bool gpu, const QString &alias)
{
    return QStringList{
        QStringLiteral("-m"), modelPath,
        QStringLiteral("-c"), QStringLiteral("16384"),
        QStringLiteral("-ngl"), gpu ? QStringLiteral("99") : QStringLiteral("0"),
        QStringLiteral("-fa"), QStringLiteral("on"),
        QStringLiteral("--host"), QStringLiteral("127.0.0.1"),
        QStringLiteral("--port"), QString::number(port),
        QStringLiteral("-a"), alias
    };
}

void LocalModelServer::setBaseDir(const QString &dir) { m_baseDirOverride = dir; }
void LocalModelServer::setRuntimeUrl(const QString &url) { m_runtimeUrl = url; }
void LocalModelServer::setModelUrl(const QString &url) { m_modelUrlOverride = url; }
void LocalModelServer::setHealthPollIntervalMs(int ms) { m_healthPollIntervalMs = qMax(10, ms); }
void LocalModelServer::setStartupTimeoutMs(int ms) { m_startupTimeoutMs = qMax(100, ms); }
void LocalModelServer::setDownloadIdleTimeoutMs(int ms) { m_downloadIdleTimeoutMs = qMax(100, ms); }
void LocalModelServer::setDownloadProxyDisabledForTest(bool disabled) { m_downloadProxyDisabledForTest = disabled; }

void LocalModelServer::setLaunchProgramOverrideForTest(const QString &program, const QStringList &prefixArgs)
{
    m_launchProgramOverride = program;
    m_launchPrefixArgs = prefixArgs;
}

void LocalModelServer::setState(State next, const QString &detailZh, const QString &detailEn)
{
    m_state = next;
    emit stateChanged(m_state, detailZh, detailEn);
}

void LocalModelServer::failWithError(const QString &errZh, const QString &errEn)
{
    m_lastErrorZh = errZh;
    m_lastErrorEn = errEn;
    m_activeBackend = Backend::None;
    m_activePort = 0;
    m_activeModelFileName.clear();
    emit logLine(QStringLiteral("[LocalModel] ERROR: %1").arg(errZh));
    setState(State::Error, errZh, errEn);
}

void LocalModelServer::startOrDownload(const AppConfig &cfg)
{
    if (m_state == State::Downloading || m_state == State::Starting
        || m_state == State::Running || m_state == State::Stopping) {
        return;
    }

    m_lastErrorZh.clear();
    m_lastErrorEn.clear();
    m_activeConfig = cfg;

    const QString fileName = normalizeModelFileName(cfg.local_model_path);
    const BuiltInModel *preset = findBuiltInModel(fileName);
    const bool modelReady = isModelReady(cfg);

    // 非内置预设（用户自定义 .gguf）在 models/ 中不存在时，立即报错，绝不静默下载默认模型
    if (!modelReady && preset == nullptr) {
        failWithError(
            QStringLiteral("未在 models 目录找到所选模型文件（%1），请将 .gguf 放入 models 目录或点击刷新").arg(fileName),
            QStringLiteral("Selected model file (%1) not found in models/; place the .gguf into models/ or click Refresh").arg(fileName));
        return;
    }

    const bool needRuntime = !isRuntimeReady();
    const bool needModel = !modelReady;
    if (!needRuntime && !needModel) {
        beginLaunch();
        return;
    }

    m_needDownloadRuntime = needRuntime;
    m_needDownloadModel = needModel;
    m_downloadCancelled = false;
    m_state = State::Downloading;
    startNextDownloadStage();
}

void LocalModelServer::startOnly(const AppConfig &cfg)
{
    if (m_state == State::Downloading || m_state == State::Starting
        || m_state == State::Running || m_state == State::Stopping) {
        return;
    }

    m_lastErrorZh.clear();
    m_lastErrorEn.clear();
    m_activeConfig = cfg;

    if (!isRuntimeReady()) {
        failWithError(
            QStringLiteral("本地推理程序尚未下载，请先到「设置 → 翻译」下载本地模型"),
            QStringLiteral("Local runtime is not downloaded yet; please download it in Settings -> Translation first"));
        return;
    }
    if (!isModelReady(cfg)) {
        const QString fileName = normalizeModelFileName(cfg.local_model_path);
        if (findBuiltInModel(fileName) == nullptr) {
            failWithError(
                QStringLiteral("未在 models 目录找到所选模型文件（%1），请将 .gguf 放入 models 目录或点击刷新").arg(fileName),
                QStringLiteral("Selected model file (%1) not found in models/; place the .gguf into models/ or click Refresh").arg(fileName));
        } else {
            failWithError(
                QStringLiteral("本地模型尚未下载，请先到「设置 → 翻译」下载模型或将 .gguf 放入 models 目录"),
                QStringLiteral("Local model is not downloaded yet; download it in Settings -> Translation or place a .gguf into models/"));
        }
        return;
    }

    beginLaunch();
}

void LocalModelServer::cancelDownload()
{
    if (m_state != State::Downloading)
        return;

    m_downloadCancelled = true;
    m_downloadIdleTimer.stop();

    if (m_downloadReply) {
        QNetworkReply *reply = m_downloadReply;
        m_downloadReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }

    // 保留 .partial 以便下次断点续传，仅确保落盘并关闭句柄
    if (m_downloadFile.isOpen()) {
        m_downloadFile.flush();
        m_downloadFile.close();
    }

    m_needDownloadRuntime = false;
    m_needDownloadModel = false;
    emit logLine(QStringLiteral("[LocalModel] 下载已取消（已保留断点续传缓存）"));
    setState(State::Stopped, QStringLiteral("已取消下载"), QStringLiteral("Download cancelled"));
}

void LocalModelServer::stop()
{
    stopSync(3000);
}

void LocalModelServer::stopSync(int timeoutMs)
{
    if (m_stoppingProcess)
        return;

    ++m_launchGeneration;

    if (m_state == State::Downloading) {
        cancelDownload();
        return;
    }

    QPointer<LocalModelServer> self(this);
    {
        struct StoppingGuard {
            QPointer<LocalModelServer> obj;
            explicit StoppingGuard(LocalModelServer *o) : obj(o) { obj->m_stoppingProcess = true; }
            ~StoppingGuard() {
                if (obj)
                    obj->m_stoppingProcess = false;
            }
        } stoppingGuard(this);

        m_healthTimer.stop();
        abortHealthProbe();

        if (m_process) {
            m_process->disconnect(this);
            if (m_process->state() != QProcess::NotRunning) {
                if (m_state == State::Starting || m_state == State::Running) {
                    setState(State::Stopping,
                             QStringLiteral("正在停止本地模型…"),
                             QStringLiteral("Stopping local model..."));
                    if (!self)
                        return;
                }
                if (m_process && m_process->state() != QProcess::NotRunning) {
                    m_process->terminate();
                    const int graceMs = qMin(150, qMax(50, timeoutMs / 5));
                    if (m_process && !m_process->waitForFinished(graceMs)) {
                        if (m_process) {
                            m_process->kill();
                            m_process->waitForFinished(qMax(100, timeoutMs - graceMs));
                        }
                    }
                }
            }
            if (m_process) {
                delete m_process;
                m_process = nullptr;
            }
        }

        // 关闭 Job Object，确保任何遗留孙进程由内核一并终止；下次启动时再按需重建
        closeJobObject();
    }

    if (!self)
        return;

    m_logLineBuffer.clear();
    m_activeBackend = Backend::None;
    m_activePort = 0;
    m_activeModelFileName.clear();

    if (m_state != State::Stopped) {
        setState(State::Stopped, QStringLiteral("已停止"), QStringLiteral("Stopped"));
    }
}

void LocalModelServer::clearErrorIfStopped()
{
    if (m_state != State::Error || m_downloadReply || (m_process && m_process->state() != QProcess::NotRunning))
        return;
    m_lastErrorZh.clear();
    m_lastErrorEn.clear();
    setState(State::Stopped, QString(), QString());
}

bool LocalModelServer::waitForReady(int timeoutMs)
{
    if (m_state == State::Running)
        return true;
    if (m_state != State::Starting && m_state != State::Downloading)
        return false;

    QPointer<LocalModelServer> guard(this);
    QEventLoop loop;
    QTimer deadline;
    deadline.setSingleShot(true);

    const auto cState = connect(this, &LocalModelServer::stateChanged, &loop,
        [&loop](State s, const QString &, const QString &) {
            if (s == State::Running || s == State::Error || s == State::Stopped)
                loop.quit();
        });
    const auto cDestroyed = connect(this, &QObject::destroyed, &loop, &QEventLoop::quit);
    const auto cTimer = connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);

    deadline.start(qMax(1, timeoutMs));
    loop.exec();

    disconnect(cState);
    disconnect(cDestroyed);
    disconnect(cTimer);
    return guard && m_state == State::Running;
}

void LocalModelServer::startNextDownloadStage()
{
    if (m_downloadCancelled || m_state != State::Downloading)
        return;

    QPointer<LocalModelServer> self(this);

    if (m_needDownloadRuntime) {
        const QString zipDest = baseDir() + QStringLiteral("/llama-server.zip");
        setState(State::Downloading,
                 QStringLiteral("正在下载推理程序 (llama-server)…"),
                 QStringLiteral("Downloading runtime (llama-server)..."));
        if (!self || m_state != State::Downloading || m_downloadCancelled)
            return;
        beginDownloadFile(QStringLiteral("runtime"), m_runtimeUrl, zipDest);
        return;
    }

    if (m_needDownloadModel) {
        const QString fileName = normalizeModelFileName(m_activeConfig.local_model_path);
        const BuiltInModel *preset = findBuiltInModel(fileName);
        if (!preset) {
            failWithError(
                QStringLiteral("未在 models 目录找到所选模型文件（%1），请将 .gguf 放入 models 目录或点击刷新").arg(fileName),
                QStringLiteral("Selected model file (%1) not found in models/; place the .gguf into models/ or click Refresh").arg(fileName));
            return;
        }
        const QString targetPath = modelsDir() + QLatin1Char('/') + QString::fromLatin1(preset->fileName);
        const QString modelUrl = m_modelUrlOverride.isEmpty()
                                     ? QString::fromUtf8(preset->downloadUrl)
                                     : m_modelUrlOverride;
        setState(State::Downloading,
                 QStringLiteral("正在下载翻译模型 (%1)…").arg(QString::fromUtf8(preset->displayName)),
                 QStringLiteral("Downloading translation model (%1)...").arg(QString::fromUtf8(preset->displayName)));
        if (!self || m_state != State::Downloading || m_downloadCancelled)
            return;
        beginDownloadFile(QStringLiteral("model"), modelUrl, targetPath);
        return;
    }

    beginLaunch();
}

void LocalModelServer::beginDownloadFile(const QString &stage, const QString &url, const QString &targetPath)
{
    m_downloadStage = stage;
    m_downloadUrl = url;
    m_downloadTargetPath = targetPath;
    m_downloadPartialPath = targetPath + QStringLiteral(".partial");
    m_downloadRetried416 = false;
    m_downloadCancelled = false;

    const QString parentDir = QFileInfo(targetPath).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        failWithError(
            QStringLiteral("无法创建目录: %1").arg(parentDir),
            QStringLiteral("Failed to create directory: %1").arg(parentDir));
        return;
    }

    emit logLine(QStringLiteral("[LocalModel] 开始下载 (%1): %2").arg(stage, url));
    startDownloadAttempt();
}

void LocalModelServer::startDownloadAttempt()
{
    if (m_downloadFile.isOpen())
        m_downloadFile.close();

    m_downloadIdleTimedOut = false;
    m_downloadDiskError.clear();
    m_downloadProtocolError.clear();
    m_downloadBytesWritten = 0;
    m_downloadTotalBytes = -1;

    const QFileInfo partialInfo(m_downloadPartialPath);
    m_downloadResumeOffset = (partialInfo.exists() && partialInfo.isFile() && partialInfo.size() > 0)
                                 ? partialInfo.size()
                                 : 0;
    m_downloadBaseOffset = 0;
    m_downloadFile.setFileName(m_downloadPartialPath);

    m_downloadNam.setProxy(m_downloadProxyDisabledForTest ? QNetworkProxy(QNetworkProxy::NoProxy)
                                                          : QNetworkProxy(QNetworkProxy::DefaultProxy));

    QNetworkRequest req{QUrl(m_downloadUrl)};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("anonGameTools/1.0"));
    req.setRawHeader("Accept-Encoding", "identity");
    if (m_downloadResumeOffset > 0) {
        req.setRawHeader("Range", QByteArray("bytes=") + QByteArray::number(m_downloadResumeOffset) + "-");
    }

    QNetworkReply *reply = m_downloadNam.get(req);
    reply->setReadBufferSize(4 * 1024 * 1024);
    m_downloadReply = reply;
    connect(reply, &QNetworkReply::readyRead, this, &LocalModelServer::onDownloadReadyRead);
    connect(reply, &QNetworkReply::downloadProgress, this, &LocalModelServer::onDownloadProgressReply);
    connect(reply, &QNetworkReply::finished, this, &LocalModelServer::onDownloadFinished);

    m_downloadIdleTimer.start(m_downloadIdleTimeoutMs);
}

void LocalModelServer::drainDownloadReply(QNetworkReply *reply)
{
    if (!reply || isRedirecting(reply))
        return;

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 0 && status != 200 && status != 206) {
        // 丢弃错误页正文，绝不污染 .partial
        while (reply->bytesAvailable() > 0)
            reply->read(65536);
        return;
    }

    if (!m_downloadFile.isOpen()) {
        QIODevice::OpenMode mode = QIODevice::WriteOnly | QIODevice::Truncate;
        if (status == 206) {
            const QByteArray rawRange = reply->rawHeader("Content-Range");
            const ParsedContentRange cr = parseContentRange(rawRange);
            if (!cr.valid || cr.start != m_downloadResumeOffset) {
                m_downloadProtocolError = QStringLiteral("Invalid or mismatched Content-Range header (expected offset %1, got '%2')")
                                              .arg(m_downloadResumeOffset)
                                              .arg(QString::fromLatin1(rawRange));
                reply->abort();
                return;
            }
            m_downloadBaseOffset = m_downloadResumeOffset;
            mode = (m_downloadResumeOffset > 0)
                       ? (QIODevice::WriteOnly | QIODevice::Append)
                       : (QIODevice::WriteOnly | QIODevice::Truncate);
            if (cr.total > 0) {
                m_downloadTotalBytes = cr.total;
            } else {
                const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
                if (cl.isValid() && cl.toLongLong() > 0)
                    m_downloadTotalBytes = m_downloadBaseOffset + cl.toLongLong();
                else
                    m_downloadTotalBytes = cr.end + 1;
            }
        } else {
            m_downloadBaseOffset = 0;
            mode = QIODevice::WriteOnly | QIODevice::Truncate;
            const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
            if (cl.isValid() && cl.toLongLong() > 0)
                m_downloadTotalBytes = cl.toLongLong();
        }

        if (!m_downloadFile.open(mode)) {
            m_downloadDiskError = m_downloadFile.errorString();
            reply->abort();
            return;
        }
    }

    while (reply->bytesAvailable() > 0) {
        const QByteArray chunk = reply->read(65536);
        if (chunk.isEmpty())
            break;
        const qint64 written = m_downloadFile.write(chunk);
        if (written != chunk.size()) {
            m_downloadDiskError = m_downloadFile.errorString();
            reply->abort();
            return;
        }
        m_downloadBytesWritten += written;
    }

    emit downloadProgress(m_downloadStage, m_downloadBaseOffset + m_downloadBytesWritten, m_downloadTotalBytes);
}

void LocalModelServer::onDownloadReadyRead()
{
    auto *reply = qobject_cast<QNetworkReply *>(sender());
    if (!reply || reply != m_downloadReply || m_downloadCancelled)
        return;

    m_downloadIdleTimer.start(m_downloadIdleTimeoutMs);
    drainDownloadReply(reply);
}

void LocalModelServer::onDownloadProgressReply(qint64 /*bytesReceived*/, qint64 bytesTotal)
{
    auto *reply = qobject_cast<QNetworkReply *>(sender());
    if (!reply || reply != m_downloadReply || m_downloadCancelled || isRedirecting(reply))
        return;

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 0 && status != 200 && status != 206)
        return;

    if (status == 206) {
        const ParsedContentRange cr = parseContentRange(reply->rawHeader("Content-Range"));
        if (cr.valid && cr.start == m_downloadResumeOffset) {
            if (cr.total > 0)
                m_downloadTotalBytes = cr.total;
            else if (bytesTotal > 0)
                m_downloadTotalBytes = m_downloadResumeOffset + bytesTotal;
            else
                m_downloadTotalBytes = cr.end + 1;
        }
    } else if (bytesTotal > 0) {
        m_downloadTotalBytes = bytesTotal;
    }
}

void LocalModelServer::onDownloadIdleTimeout()
{
    if (!m_downloadReply || m_downloadCancelled)
        return;

    m_downloadIdleTimedOut = true;
    m_downloadReply->abort();
}

void LocalModelServer::onDownloadFinished()
{
    auto *reply = qobject_cast<QNetworkReply *>(sender());
    if (!reply)
        return;
    if (reply != m_downloadReply) {
        reply->deleteLater();
        return;
    }

    QPointer<LocalModelServer> self(this);
    m_downloadIdleTimer.stop();
    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    const QString finalUrl = reply->url().toString();

    if (!m_downloadCancelled && m_downloadDiskError.isEmpty() && m_downloadProtocolError.isEmpty()
        && !m_downloadIdleTimedOut
        && (netErr == QNetworkReply::NoError || netErr == QNetworkReply::RemoteHostClosedError)
        && (httpStatus == 0 || httpStatus == 200 || httpStatus == 206)) {
        drainDownloadReply(reply);
        if (!self || m_downloadReply != reply)
            return;
    }

    m_downloadReply = nullptr;
    reply->deleteLater();

    if (m_downloadCancelled) {
        if (m_downloadFile.isOpen()) {
            m_downloadFile.flush();
            m_downloadFile.close();
        }
        return;
    }

    if (!m_downloadProtocolError.isEmpty()) {
        if (m_downloadFile.isOpen())
            m_downloadFile.close();
        failWithError(
            QStringLiteral("断点续传响应校验失败（已拒绝污染缓存）: %1").arg(m_downloadProtocolError),
            QStringLiteral("Download resume validation failed: %1").arg(m_downloadProtocolError));
        return;
    }

    if (!m_downloadDiskError.isEmpty()) {
        if (m_downloadFile.isOpen())
            m_downloadFile.close();
        failWithError(
            QStringLiteral("写入下载文件失败: %1").arg(m_downloadDiskError),
            QStringLiteral("Failed to write downloaded file: %1").arg(m_downloadDiskError));
        return;
    }

    if (m_downloadIdleTimedOut) {
        if (m_downloadFile.isOpen()) {
            m_downloadFile.flush();
            m_downloadFile.close();
        }
        failWithError(
            QStringLiteral("下载超时（无数据响应），请检查网络或「设置 → 通用 → 网络」代理: %1").arg(finalUrl),
            QStringLiteral("Download timed out (idle); check network or proxy in Settings -> General -> Network: %1").arg(finalUrl));
        return;
    }

    // HTTP 416：断点位置超出服务端文件范围 → 删掉 .partial 从 0 重试一次
    if (httpStatus == 416 && !m_downloadRetried416) {
        if (m_downloadFile.isOpen())
            m_downloadFile.close();
        QFile::remove(m_downloadPartialPath);
        m_downloadRetried416 = true;
        emit logLine(QStringLiteral("[LocalModel] 服务端返回 HTTP 416，清理续传缓存并从头重试下载"));
        if (!self || m_downloadCancelled || m_state != State::Downloading)
            return;
        startDownloadAttempt();
        return;
    }

    if (netErr != QNetworkReply::NoError || (httpStatus != 0 && httpStatus != 200 && httpStatus != 206)) {
        if (m_downloadFile.isOpen()) {
            m_downloadFile.flush();
            m_downloadFile.close();
        }
        // HTTP 4xx（非已重试的 416）删除 .partial；网络中断/5xx 保留 .partial 以便续传
        if (httpStatus >= 400 && httpStatus < 500) {
            QFile::remove(m_downloadPartialPath);
        }
        const QString codePart = httpStatus > 0
                                     ? QStringLiteral("HTTP %1").arg(httpStatus)
                                     : netErrStr;
        failWithError(
            QStringLiteral("下载失败 (%1)，请检查「设置 → 通用 → 网络」代理: %2").arg(codePart, finalUrl),
            QStringLiteral("Download failed (%1); check proxy in Settings -> General -> Network: %2").arg(codePart, finalUrl));
        return;
    }

    // 正常完成前必须校验文件非空且长度完整，绝不提交 0 字节或截断文件
    if (!m_downloadFile.isOpen()) {
        failWithError(
            QStringLiteral("下载响应为空，未写入有效文件: %1").arg(finalUrl),
            QStringLiteral("Downloaded response was empty (0 bytes): %1").arg(finalUrl));
        return;
    }
    if (!m_downloadFile.flush()) {
        const QString err = m_downloadFile.errorString();
        m_downloadFile.close();
        failWithError(
            QStringLiteral("刷新下载缓存到磁盘失败: %1").arg(err),
            QStringLiteral("Failed to flush downloaded file to disk: %1").arg(err));
        return;
    }
    m_downloadFile.close();

    const qint64 partialSize = QFileInfo(m_downloadPartialPath).size();
    if (partialSize <= 0) {
        QFile::remove(m_downloadPartialPath);
        failWithError(
            QStringLiteral("下载文件为空（0 字节），已取消提交: %1").arg(finalUrl),
            QStringLiteral("Downloaded file is empty (0 bytes): %1").arg(finalUrl));
        return;
    }
    if (m_downloadTotalBytes > 0 && partialSize != m_downloadTotalBytes) {
        if (partialSize > m_downloadTotalBytes)
            QFile::remove(m_downloadPartialPath);
        failWithError(
            QStringLiteral("下载文件不完整（已收到 %1 / %2 字节），已保留断点缓存可重试")
                .arg(partialSize)
                .arg(m_downloadTotalBytes),
            QStringLiteral("Downloaded file is truncated (%1 / %2 bytes); partial cache kept for resume")
                .arg(partialSize)
                .arg(m_downloadTotalBytes));
        return;
    }

    QString replaceErr;
    if (!atomicReplaceFile(m_downloadPartialPath, m_downloadTargetPath, &replaceErr)) {
        failWithError(
            QStringLiteral("提交下载文件失败: %1").arg(replaceErr),
            QStringLiteral("Failed to commit downloaded file: %1").arg(replaceErr));
        return;
    }

    const qint64 finalSize = QFileInfo(m_downloadTargetPath).size();
    emit downloadProgress(m_downloadStage, finalSize, finalSize);
    emit logLine(QStringLiteral("[LocalModel] 下载完成 (%1): %2 (%3 bytes)")
                     .arg(m_downloadStage, m_downloadTargetPath)
                     .arg(finalSize));
    if (!self || m_downloadCancelled || m_state != State::Downloading)
        return;

    if (m_downloadStage == QStringLiteral("runtime")) {
        QString errZh;
        QString errEn;
        if (!installRuntimeFromZip(m_downloadTargetPath, &errZh, &errEn)) {
            QFile::remove(m_downloadTargetPath);
            failWithError(errZh, errEn);
            return;
        }
        QFile::remove(m_downloadTargetPath);
        m_needDownloadRuntime = false;
    } else if (m_downloadStage == QStringLiteral("model")) {
        m_needDownloadModel = false;
    }

    startNextDownloadStage();
}

bool LocalModelServer::installRuntimeFromZip(const QString &zipPath, QString *errZh, QString *errEn)
{
    const QString stagingDir = baseDir() + QStringLiteral("/llama-server.staging");
    QDir(stagingDir).removeRecursively();
    if (!QDir().mkpath(stagingDir)) {
        if (errZh) *errZh = QStringLiteral("无法创建运行时解压临时目录");
        if (errEn) *errEn = QStringLiteral("Failed to create temporary runtime extraction directory");
        return false;
    }

    QString extractErr;
    if (!deployment::extractZip(zipPath, stagingDir, &extractErr)) {
        QDir(stagingDir).removeRecursively();
        if (errZh) *errZh = QStringLiteral("解压推理程序压缩包失败: %1").arg(extractErr);
        if (errEn) *errEn = QStringLiteral("Failed to extract runtime archive: %1").arg(extractErr);
        return false;
    }

    QString foundExe;
    {
        QDirIterator it(stagingDir, QStringList{QStringLiteral("llama-server.exe")}, QDir::Files, QDirIterator::Subdirectories);
        if (it.hasNext())
            foundExe = it.next();
    }

    if (foundExe.isEmpty()) {
        QDir(stagingDir).removeRecursively();
        if (errZh) *errZh = QStringLiteral("压缩包中未找到 llama-server.exe");
        if (errEn) *errEn = QStringLiteral("llama-server.exe was not found in the runtime archive");
        return false;
    }

    const QString sourceDir = QDir::cleanPath(QFileInfo(foundExe).absolutePath());
    const QString targetDir = QDir::cleanPath(runtimeDir());
    const QString backupDir = QDir::cleanPath(baseDir() + QStringLiteral("/llama-server.old"));
    QDir().mkpath(baseDir());

    bool movedExistingToBackup = false;
    if (QDir(targetDir).exists()) {
        if (QDir(backupDir).exists() && !QDir(backupDir).removeRecursively()) {
            QDir(stagingDir).removeRecursively();
            if (errZh) *errZh = QStringLiteral("无法清理旧运行时备份目录: %1").arg(backupDir);
            if (errEn) *errEn = QStringLiteral("Failed to remove stale runtime backup directory: %1").arg(backupDir);
            return false;
        }
        if (!QDir().rename(targetDir, backupDir)) {
            QDir(stagingDir).removeRecursively();
            if (errZh) *errZh = QStringLiteral("无法替换现有推理程序目录（可能正被占用）: %1").arg(targetDir);
            if (errEn) *errEn = QStringLiteral("Failed to move existing runtime directory aside (may be in use): %1").arg(targetDir);
            return false;
        }
        movedExistingToBackup = true;
    }

    if (!QDir().rename(sourceDir, targetDir)) {
        if (movedExistingToBackup)
            QDir().rename(backupDir, targetDir);
        QDir(stagingDir).removeRecursively();
        if (errZh) *errZh = QStringLiteral("部署推理程序目录失败: 无法移动到 %1").arg(targetDir);
        if (errEn) *errEn = QStringLiteral("Failed to install runtime directory: cannot move into %1").arg(targetDir);
        return false;
    }

    if (!QFileInfo::exists(runtimeExePath())) {
        QDir(targetDir).removeRecursively();
        if (movedExistingToBackup)
            QDir().rename(backupDir, targetDir);
        QDir(stagingDir).removeRecursively();
        if (errZh) *errZh = QStringLiteral("部署完成后未找到 llama-server.exe");
        if (errEn) *errEn = QStringLiteral("llama-server.exe missing after installation");
        return false;
    }

    if (movedExistingToBackup)
        QDir(backupDir).removeRecursively();
    // 若 zip 含嵌套顶层目录，清理残余 staging 壳目录
    if (QDir(stagingDir).exists())
        QDir(stagingDir).removeRecursively();
    return true;
}

void LocalModelServer::beginLaunch()
{
    const int port = m_activeConfig.local_model_port;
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
    const QString alias = TranslationServer::localModelAlias(m_activeConfig);
    const QStringList launchArgs = buildLaunchArgs(modelPath, m_activePort, useGpu, alias);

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
                     .arg(program, args.join(QLatin1Char(' '))));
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
