#include "local_model/LocalModelServer.h"
#include "detail/LocalModelServerInternal.h"

#include "foundation/AppPaths.h"
#include "llm/EndpointPolicy.h"
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QNetworkProxy>
#include <QRandomGenerator>

namespace local_model_internal {

QString generateEphemeralApiKey()
{
    QByteArray bytes(32, Qt::Uninitialized);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(bytes.data()),
                                          bytes.size() / int(sizeof(quint32)));
    return QString::fromLatin1(bytes.toHex());
}

} // namespace local_model_internal

namespace {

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

bool hasVisionKeyword(const QString &fileName)
{
    const QString base = QFileInfo(fileName).completeBaseName();
    return base.contains(QStringLiteral("vl"), Qt::CaseInsensitive)
           || base.contains(QStringLiteral("vision"), Qt::CaseInsensitive)
           || base.contains(QStringLiteral("ocr"), Qt::CaseInsensitive);
}

bool isBuiltInVlmMmprojFile(const QString &fileName)
{
    for (const auto &m : LocalModelServer::builtInVlmModels()) {
        if (m.mmprojFileName && fileName.compare(QLatin1String(m.mmprojFileName), Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

QString findCustomMmprojForModel(const QString &modelsDirPath, const QString &modelFileName)
{
    if (!hasVisionKeyword(modelFileName))
        return {};
    const QDir dir(modelsDirPath);
    if (!dir.exists())
        return {};

    const QString stem = QFileInfo(modelFileName).completeBaseName();
    QStringList candidates;
    const QFileInfoList files = dir.entryInfoList(QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &fi : files) {
        const QString name = fi.fileName();
        if (!name.endsWith(QStringLiteral(".gguf"), Qt::CaseInsensitive))
            continue;
        if (!name.contains(QStringLiteral("mmproj"), Qt::CaseInsensitive))
            continue;
        if (fi.size() <= 0 || isBuiltInVlmMmprojFile(name))
            continue;
        if (!stem.isEmpty() && fi.completeBaseName().contains(stem, Qt::CaseInsensitive))
            return fi.absoluteFilePath();
        candidates.append(fi.absoluteFilePath());
    }
    return candidates.size() == 1 ? candidates.first() : QString();
}

} // namespace

const QList<LocalModelServer::BuiltInModel> &LocalModelServer::builtInModels()
{
    return agt::llm_policy::builtInModels();
}

const QList<LocalModelServer::BuiltInModel> &LocalModelServer::builtInVlmModels()
{
    return agt::llm_policy::builtInVlmModels();
}

const LocalModelServer::BuiltInModel *LocalModelServer::findBuiltInModel(const QString &fileName)
{
    return agt::llm_policy::findBuiltInModel(fileName);
}

const LocalModelServer::BuiltInModel *LocalModelServer::findBuiltInVlmModel(const QString &fileName)
{
    return agt::llm_policy::findBuiltInVlmModel(fileName);
}

const LocalModelServer::BuiltInModel *LocalModelServer::findAnyBuiltInModel(const QString &fileName)
{
    return agt::llm_policy::findAnyBuiltInModel(fileName);
}

int LocalModelServer::defaultVlmPort(const AppConfig &cfg)
{
    return agt::llm_policy::defaultVlmPort(cfg);
}

QString LocalModelServer::normalizeModelFileName(const QString &raw)
{
    return agt::llm_policy::normalizeModelFileName(raw);
}

QString LocalModelServer::normalizeVlmModelFileName(const QString &raw)
{
    return agt::llm_policy::normalizeVlmModelFileName(raw);
}

LocalModelServer::LocalModelServer(QObject *parent)
    : QObject(parent)
    , m_apiKeyHolder(std::make_shared<ApiKeyHolder>())
{
    m_apiKeyHolder->key = local_model_internal::generateEphemeralApiKey();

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
    m_job.close();
}

QString LocalModelServer::baseDir() const
{
    if (!m_baseDirOverride.isEmpty())
        return QDir::cleanPath(m_baseDirOverride);
    return QDir::cleanPath(QDir(agt::paths::vendorDir()).absoluteFilePath(QStringLiteral("local-llm")));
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

QString LocalModelServer::effectiveMmprojPath(const AppConfig &cfg) const
{
    const QString fileName = normalizeModelFileName(cfg.local_model_path);
    if (const BuiltInModel *vlm = findBuiltInVlmModel(fileName)) {
        if (vlm->mmprojFileName)
            return modelsDir() + QLatin1Char('/') + QLatin1String(vlm->mmprojFileName);
        return {};
    }
    if (findBuiltInModel(fileName) != nullptr)
        return {};
    return findCustomMmprojForModel(modelsDir(), fileName);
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
            if (findAnyBuiltInModel(name) != nullptr)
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

QList<LocalModelServer::ModelEntry> LocalModelServer::listVlmModels() const
{
    const QString dirPath = modelsDir();
    QList<ModelEntry> entries;
    const auto &presets = builtInVlmModels();
    entries.reserve(presets.size());

    for (const BuiltInModel &p : presets) {
        const QString fileName = QString::fromLatin1(p.fileName);
        const QString mmprojName = p.mmprojFileName ? QString::fromLatin1(p.mmprojFileName) : QString();
        const QFileInfo mainFi(dirPath + QLatin1Char('/') + fileName);
        const QFileInfo mmprojFi(mmprojName.isEmpty() ? QString() : (dirPath + QLatin1Char('/') + mmprojName));
        const bool mainOk = mainFi.exists() && mainFi.isFile() && mainFi.size() > 0;
        const bool mmprojOk = mmprojName.isEmpty() || (mmprojFi.exists() && mmprojFi.isFile() && mmprojFi.size() > 0);
        const bool ok = mainOk && mmprojOk;

        ModelEntry entry;
        entry.fileName = fileName;
        entry.displayName = QString::fromUtf8(p.displayName);
        entry.descZh = QString::fromUtf8(p.descZh);
        entry.descEn = QString::fromUtf8(p.descEn);
        entry.isBuiltIn = true;
        entry.installed = ok;
        entry.fileSize = ok ? (mainFi.size() + (mmprojName.isEmpty() ? 0 : mmprojFi.size())) : 0;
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
            if (findAnyBuiltInModel(name) != nullptr)
                continue;
            if (fi.size() <= 0)
                continue;
            const QString mmproj = findCustomMmprojForModel(dirPath, name);
            if (mmproj.isEmpty())
                continue;

            const qint64 totalSize = fi.size() + QFileInfo(mmproj).size();
            ModelEntry entry;
            entry.fileName = name;
            const QString shortName = fi.completeBaseName();
            entry.displayName = shortName.isEmpty() ? name : shortName;
            entry.isBuiltIn = false;
            entry.installed = true;
            entry.fileSize = totalSize;
            const QString sizeStr = formatSize(totalSize);
            entry.descZh = QStringLiteral("本地视觉模型 · models/%1（%2）").arg(name, sizeStr);
            entry.descEn = QStringLiteral("Local VLM model · models/%1 (%2)").arg(name, sizeStr);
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
    if (!(fi.exists() && fi.isFile() && fi.size() > 0))
        return false;
    const QString fileName = normalizeModelFileName(cfg.local_model_path);
    if (const BuiltInModel *vlm = findBuiltInVlmModel(fileName)) {
        if (vlm->mmprojFileName) {
            const QFileInfo mmprojFi(effectiveMmprojPath(cfg));
            return mmprojFi.exists() && mmprojFi.isFile() && mmprojFi.size() > 0;
        }
    }
    return true;
}

bool LocalModelServer::isReadyToStart(const AppConfig &cfg) const
{
    return isRuntimeReady() && isModelReady(cfg);
}

QString LocalModelServer::runtimeApiKey() const
{
    if (!m_apiKeyHolder)
        return {};
    std::lock_guard<std::mutex> lock(m_apiKeyHolder->mtx);
    return m_apiKeyHolder->key;
}

std::function<QString()> LocalModelServer::apiKeyProvider() const
{
    std::shared_ptr<ApiKeyHolder> holder = m_apiKeyHolder;
    return [holder]() -> QString {
        if (!holder)
            return {};
        std::lock_guard<std::mutex> lock(holder->mtx);
        return holder->key;
    };
}

QStringList LocalModelServer::buildLaunchArgs(const QString &modelPath, int port, bool gpu, const QString &alias,
                                             const QString &mmprojPath, const QString &apiKey)
{
    const QString mmproj = mmprojPath.trimmed();
    const QString contextSize = mmproj.isEmpty() ? QStringLiteral("4096") : QStringLiteral("8192");
    QStringList args{
        QStringLiteral("-m"), modelPath,
        QStringLiteral("-c"), contextSize,
        QStringLiteral("-ngl"), gpu ? QStringLiteral("99") : QStringLiteral("0"),
        QStringLiteral("-fa"), QStringLiteral("on"),
        QStringLiteral("--host"), QStringLiteral("127.0.0.1"),
        QStringLiteral("--port"), QString::number(port),
        QStringLiteral("-a"), alias
    };
    if (!mmproj.isEmpty()) {
        args << QStringLiteral("--mmproj") << mmproj
             << (gpu ? QStringLiteral("--mmproj-offload") : QStringLiteral("--no-mmproj-offload"))
             << QStringLiteral("--image-min-tokens") << QStringLiteral("256")
             << QStringLiteral("--image-max-tokens") << QStringLiteral("2048");
    }
    // API key is delivered via the LLAMA_API_KEY process environment variable so command lines never expose secrets.
    Q_UNUSED(apiKey);
    return args;
}

void LocalModelServer::setBaseDir(const QString &dir) { m_baseDirOverride = dir; }
void LocalModelServer::setRuntimeUrl(const QString &url) { m_runtimeUrl = url; }
void LocalModelServer::setRuntimeSha256ForTest(const QString &hex) { m_runtimeSha256OverrideForTest = hex.trimmed().toLower(); }
void LocalModelServer::setModelUrl(const QString &url) { m_modelUrlOverride = url; }
void LocalModelServer::setModelSha256ForTest(const QString &hex) { m_modelSha256OverrideForTest = hex.trimmed().toLower(); }
void LocalModelServer::setMmprojUrl(const QString &url) { m_mmprojUrlOverride = url; }
void LocalModelServer::setMmprojSha256ForTest(const QString &hex) { m_mmprojSha256OverrideForTest = hex.trimmed().toLower(); }
void LocalModelServer::setPortOverride(int port) { m_portOverride = port; }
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
    const BuiltInModel *preset = findAnyBuiltInModel(fileName);
    const QFileInfo mainFi(effectiveModelPath(cfg));
    const bool mainReady = mainFi.exists() && mainFi.isFile() && mainFi.size() > 0;
    const bool hasMmprojPreset = preset && preset->mmprojFileName && preset->mmprojDownloadUrl;
    const QFileInfo mmprojFi(hasMmprojPreset ? effectiveMmprojPath(cfg) : QString());
    const bool mmprojReady = !hasMmprojPreset || (mmprojFi.exists() && mmprojFi.isFile() && mmprojFi.size() > 0);
    const bool modelReady = mainReady && mmprojReady;

    // 非内置预设（用户自定义 .gguf）在 models/ 中不存在时，立即报错，绝不静默下载默认模型
    if (!modelReady && preset == nullptr) {
        failWithError(
            QStringLiteral("未在 models 目录找到所选模型文件（%1），请将 .gguf 放入 models 目录或点击刷新").arg(fileName),
            QStringLiteral("Selected model file (%1) not found in models/; place the .gguf into models/ or click Refresh").arg(fileName));
        return;
    }

    const bool needRuntime = !isRuntimeReady();
    const bool needModel = !mainReady;
    const bool needMmproj = !mmprojReady;
    if (!needRuntime && !needModel && !needMmproj) {
        beginLaunch();
        return;
    }

    m_needDownloadRuntime = needRuntime;
    m_needDownloadModel = needModel;
    m_needDownloadMmproj = needMmproj;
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
        if (findAnyBuiltInModel(fileName) == nullptr) {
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
            if (m_process->isRunning()) {
                if (m_state == State::Starting || m_state == State::Running) {
                    setState(State::Stopping,
                             QStringLiteral("正在停止本地模型…"),
                             QStringLiteral("Stopping local model..."));
                    if (!self)
                        return;
                }
                if (m_process && m_process->isRunning()) {
                    m_process->stopSync(timeoutMs);
                }
            }
            if (m_process) {
                delete m_process;
                m_process = nullptr;
            }
        }

        // 关闭 Job Object，确保任何遗留孙进程由内核一并终止；下次启动时再按需重建
        m_job.close();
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
    if (m_state != State::Error || m_downloadReply || (m_process && m_process->isRunning()))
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
