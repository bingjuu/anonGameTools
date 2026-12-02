#pragma once

#include <QElapsedTimer>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <memory>
#include <mutex>
#include "ConfigManager.h"

// 本地翻译模型管理器：
// 负责内置 4 预设元数据与 models/ 目录扫描、llama-server 运行时与预设 GGUF 模型的官方直连流式下载
// （O(1) 内存 + .partial 断点续传）、llama-server.exe 子进程生命周期、Windows Job Object 绑定、
// /health 异步探活与 GPU→CPU 自动回退。
class LocalModelServer final : public QObject
{
    Q_OBJECT

public:
    struct BuiltInModel {
        const char *displayName;
        const char *fileName;
        const char *alias;
        const char *downloadUrl;
        const char *descZh;
        const char *descEn;
        const char *mmprojFileName = nullptr;
        const char *mmprojDownloadUrl = nullptr;
    };

    struct ModelEntry {
        QString fileName;
        QString displayName;
        QString descZh;
        QString descEn;
        bool isBuiltIn = false;
        bool installed = false;
        qint64 fileSize = 0;
    };

    enum class State {
        Stopped,
        Downloading,
        Starting,
        Running,
        Stopping,
        Error
    };
    Q_ENUM(State)

    enum class Backend {
        None,
        Gpu,
        Cpu,
        CpuFallback
    };
    Q_ENUM(Backend)

    static constexpr const char *kDefaultRuntimeUrl =
        "https://github.com/ggml-org/llama.cpp/releases/download/b12843/llama-b12843-bin-win-vulkan-x64.zip";
    static constexpr const char *kDefaultRuntimeSha256 =
        "36c21a6f74695b573a9099cc78073d2b880e01c71faf43414c2bc3c1dea90826";
    static constexpr const char *kDefaultModelUrl =
        "https://huggingface.co/SakuraLLM/GalTransl-v4-4B-2601/resolve/main/Galtransl-v4-4B-2601-Q5_K_S.gguf";
    static constexpr const char *kDefaultModelFileName =
        "Galtransl-v4-4B-2601-Q5_K_S.gguf";

    static const QList<BuiltInModel> &builtInModels();
    static const QList<BuiltInModel> &builtInVlmModels();
    static const BuiltInModel *findBuiltInModel(const QString &fileName);
    static const BuiltInModel *findBuiltInVlmModel(const QString &fileName);
    static const BuiltInModel *findAnyBuiltInModel(const QString &fileName);
    static QString normalizeModelFileName(const QString &raw);
    static QString normalizeVlmModelFileName(const QString &raw);
    static int defaultVlmPort(const AppConfig &cfg);

    explicit LocalModelServer(QObject *parent = nullptr);
    ~LocalModelServer() override;

    // 路径、目录扫描与就绪状态
    QString baseDir() const;
    QString modelsDir() const;
    QString runtimeDir() const;
    QString runtimeExePath() const;
    QString defaultModelPath() const;
    QString effectiveModelPath(const AppConfig &cfg) const;
    QString effectiveMmprojPath(const AppConfig &cfg) const;
    QList<ModelEntry> listModels() const;
    QList<ModelEntry> listVlmModels() const;
    bool isRuntimeReady() const;
    bool isModelReady(const AppConfig &cfg) const;
    bool isReadyToStart(const AppConfig &cfg) const;

    static QStringList buildLaunchArgs(const QString &modelPath, int port, bool gpu, const QString &alias,
                                       const QString &mmprojPath = {}, const QString &apiKey = {});

    // 状态查询
    State state() const { return m_state; }
    Backend activeBackend() const { return m_activeBackend; }
    int activePort() const { return m_activePort; }
    QString activeModelFileName() const { return m_activeModelFileName; }
    QString runtimeApiKey() const;
    std::function<QString()> apiKeyProvider() const;
    QString lastErrorZh() const { return m_lastErrorZh; }
    QString lastErrorEn() const { return m_lastErrorEn; }
    bool isRunning() const { return m_state == State::Running; }

    // 生命周期操作
    void startOrDownload(const AppConfig &cfg);
    void startOnly(const AppConfig &cfg);
    void cancelDownload();
    void stop();
    void stopSync(int timeoutMs = 3000);
    void clearErrorIfStopped();
    bool waitForReady(int timeoutMs = 125000);

    // 测试覆盖钩子与端口覆盖（仅用于离线单元测试或独立 VLM 端口，不增加运行期配置膨胀）
    void setBaseDir(const QString &dir);
    void setRuntimeUrl(const QString &url);
    void setRuntimeSha256ForTest(const QString &hex);
    void setModelUrl(const QString &url);
    void setMmprojUrl(const QString &url);
    void setPortOverride(int port);
    void setHealthPollIntervalMs(int ms);
    void setStartupTimeoutMs(int ms);
    void setDownloadIdleTimeoutMs(int ms);
    void setDownloadProxyDisabledForTest(bool disabled);
    void setLaunchProgramOverrideForTest(const QString &program, const QStringList &prefixArgs = {});
    bool isHealthTimerActiveForTest() const { return m_healthTimer.isActive(); }

signals:
    void stateChanged(LocalModelServer::State state, const QString &detailZh, const QString &detailEn);
    void downloadProgress(const QString &stage, qint64 received, qint64 total);
    void logLine(const QString &line);

private:
    void setState(State next, const QString &detailZh, const QString &detailEn);
    void failWithError(const QString &errZh, const QString &errEn);

    // 流式下载
    void startNextDownloadStage();
    void beginDownloadFile(const QString &stage, const QString &url, const QString &targetPath);
    void startDownloadAttempt();
    void drainDownloadReply(QNetworkReply *reply);
    void onDownloadReadyRead();
    void onDownloadProgressReply(qint64 bytesReceived, qint64 bytesTotal);
    void onDownloadIdleTimeout();
    void onDownloadFinished();
    bool installRuntimeFromZip(const QString &zipPath, QString *errZh, QString *errEn);

    // 子进程、Job Object 与 /health 探活
    void beginLaunch();
    void launchProcessAttempt(bool useGpu);
    void onProcessStarted();
    void onProcessReadyRead();
    void flushProcessLogs();
    void onProcessError(QProcess::ProcessError error);
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onHealthPollTick();
    void onHealthReplyFinished();
    void abortHealthProbe();

    bool ensureJobObject();
    void assignProcessToJob(qint64 pid);
    void closeJobObject();

    // 状态
    State m_state = State::Stopped;
    Backend m_activeBackend = Backend::None;
    int m_activePort = 0;
    QString m_activeModelFileName;
    QString m_lastErrorZh;
    QString m_lastErrorEn;
    AppConfig m_activeConfig;

    // 路径与可覆盖参数
    QString m_baseDirOverride;
    QString m_runtimeUrl = QString::fromLatin1(kDefaultRuntimeUrl);
    QString m_runtimeSha256OverrideForTest;
    QString m_modelUrlOverride;
    QString m_mmprojUrlOverride;
    int m_portOverride = 0;
    int m_healthPollIntervalMs = 250;
    int m_startupTimeoutMs = 120000;
    int m_downloadIdleTimeoutMs = 60000;
    bool m_downloadProxyDisabledForTest = false;
    QString m_launchProgramOverride;
    QStringList m_launchPrefixArgs;

    // 网络管理器声明在 reply 指针之前，保证析构时先销毁 reply 再销毁 manager
    QNetworkAccessManager m_downloadNam;
    QNetworkAccessManager m_healthNam;

    // 下载状态
    bool m_needDownloadRuntime = false;
    bool m_needDownloadModel = false;
    bool m_needDownloadMmproj = false;
    QString m_downloadStage;
    QString m_downloadUrl;
    QString m_downloadTargetPath;
    QString m_downloadPartialPath;
    QFile m_downloadFile;
    QPointer<QNetworkReply> m_downloadReply;
    QTimer m_downloadIdleTimer;
    qint64 m_downloadResumeOffset = 0;
    qint64 m_downloadBaseOffset = 0;
    qint64 m_downloadBytesWritten = 0;
    qint64 m_downloadTotalBytes = -1;
    bool m_downloadRetried416 = false;
    bool m_downloadCancelled = false;
    bool m_downloadIdleTimedOut = false;
    QString m_downloadDiskError;
    QString m_downloadProtocolError;

    // 受管子进程与探活状态
    QProcess *m_process = nullptr;
    void *m_jobHandle = nullptr;
    QTimer m_healthTimer;
    QPointer<QNetworkReply> m_healthReply;
    QElapsedTimer m_startupTimer;
    quint64 m_launchGeneration = 0;
    bool m_currentAttemptGpu = true;
    bool m_triedCpuFallback = false;
    bool m_stoppingProcess = false;
    QByteArray m_logLineBuffer;
    QStringList m_recentLogs;

    struct ApiKeyHolder {
        mutable std::mutex mtx;
        QString key;
    };
    std::shared_ptr<ApiKeyHolder> m_apiKeyHolder;
};
