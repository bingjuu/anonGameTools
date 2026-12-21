#include "app_ui/GameLauncherWidget.h"
#include "detail/GameLauncherWidgetInternal.h"

#include "deployment/Deployment.h"
#include "detect/EngineDescriptor.h"
#include "foundation/LogManager.h"
#include "memory/MemoryCheatEngine.h"
#include "ui_kit/ThemeOverlays.h"
#include "foundation/AppPaths.h"
#include "foundation/ProcessSupervisor.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>
#include <memory>
#include <tuple>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace gamelauncher_detail;

QProcessEnvironment GameLauncherWidget::buildUnityLaunchEnvironment() const
{
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("UNITYTOOLS_SESSION_ID", m_session.sessionId);
    environment.insert("UNITYTOOLS_TOKEN", m_session.token);
    environment.insert("UNITYTOOLS_HANDSHAKE", m_handshakePath);
    environment.insert("UNITYTOOLS_PORT", "0");
    environment.insert("UNITYTOOLS_TRANSLATION_TOKEN", m_translationToken); // 独立于 UNITYTOOLS_TOKEN 的翻译身份
    // 当前会话翻译初始状态：Bridge/端点据此初始化实时闸门（默认启动翻译偏好）
    environment.insert("UNITYTOOLS_TRANSLATION_DEFAULT", m_launchTranslationEnabled ? "1" : "0");
    const QString preferredFont = m_launchConfig.font_name.trimmed();
    if (!preferredFont.isEmpty())
        environment.insert("UNITYTOOLS_FONT_NAME", preferredFont);
    else
        environment.remove("UNITYTOOLS_FONT_NAME");
    deployment::applyProxyEnvironment(environment, m_launchConfig);
    return environment;
}

bool GameLauncherWidget::startGameProcess(const QString &program, const QString &workDir, qint64 *pid)
{
    QFile::remove(m_handshakePath);
    QDir().mkpath(QFileInfo(m_handshakePath).absolutePath());
    const QProcessEnvironment environment = buildUnityLaunchEnvironment();
    // 独占全屏失焦必定最小化：全屏改用无边框窗口（Unity 命令行参数，仅全屏时生效，窗口化不受影响）
    QStringList launchArgs{QStringLiteral("-window-mode"), QStringLiteral("borderless")};
    // BepInEx 6 原生识别 --enable-console false，避免首启 BepInEx.cfg 尚未生成时黑框闪烁
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_engineProfile);
    if (desc && desc->isIl2CppRuntime) {
        launchArgs << QStringLiteral("--enable-console") << QStringLiteral("false");
    }
    agt::proc::LaunchSpec spec;
    spec.program = program;
    spec.args = launchArgs;
    spec.workingDir = workDir;
    spec.env = environment;
    spec.hiddenWindow = false;
    spec.nullStdIo = true;
    return agt::proc::ManagedProcess::startDetached(spec, pid);
}

void GameLauncherWidget::newControlIdentity(bool il2cpp)
{
    m_session = {QUuid::createUuid().toString(QUuid::WithoutBraces), 0, il2cpp ? "il2cpp" : "mono", 0,
        QUuid::createUuid().toString(QUuid::WithoutBraces) + QUuid::createUuid().toString(QUuid::WithoutBraces)};
    m_translationToken = QUuid::createUuid().toString(QUuid::WithoutBraces) + QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_handshakePath = agt::paths::runtimeDir() + QLatin1Char('/') + m_session.sessionId + QStringLiteral(".json");
}

bool GameLauncherWidget::isUnrealShippingExePath(const QString &exePath)
{
    const QString lower = QFileInfo(exePath).fileName().toLower();
    return lower.endsWith(QLatin1String("-win64-shipping.exe"))
        || lower.endsWith(QLatin1String("-win32-shipping.exe"));
}

void GameLauncherWidget::updateNonUnityPid(qint64 newPid)
{
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_engineProfile);
    if (newPid <= 0 || (desc && desc->requiresPreLaunchDeploy)) return;
    m_pid = newPid;
    m_session.pid = newPid;
    m_unrealPidRedirected = true;
    if (m_pollTimer.isActive() && m_pollTimer.interval() < 2000) {
        m_pollTimer.setInterval(2000);
    }
}

void GameLauncherWidget::trackPlayingSession()
{
    const auto session = m_session;
    const auto handshake = m_handshakePath;
    QStringList runningKeys;
    const auto addRunningKey = [&runningKeys](const QString &dir) {
        const QString key = normalizedDirKey(dir);
        if (!key.isEmpty() && !runningKeys.contains(key)) runningKeys.append(key);
    };
    addRunningKey(m_exePath.isEmpty() ? QString() : QFileInfo(m_exePath).absolutePath());
    addRunningKey(effectiveGameDir()); // 运行期间原始 exe 目录与规范化游戏根目录均不可「还原」或离线写盘
    const auto *desc = agt::detect::findEngineDescriptorForProfile(m_engineProfile);
    const bool isUnrealBootstrap = (desc && desc->supportsShippingPidRedirect)
                                   && !isUnrealShippingExePath(m_launchPath);
    const QString targetExePath = m_launchPath;
    const QDateTime launchStartedUtc = m_launchStartedUtc.isValid()
                                           ? m_launchStartedUtc
                                           : QDateTime::currentDateTimeUtc();
    for (const QString &key : std::as_const(runningKeys)) ++m_runningDirs[key];
    syncRepairButtons();
    emit translationSessionStarted(session.sessionId, session.pid, m_launchTranslationEnabled, m_launchXuat);
    auto *timer = new QTimer(this);
    timer->setInterval(isUnrealBootstrap ? 250 : 2000);
    auto trackedPid = std::make_shared<qint64>(session.pid);
    auto redirected = std::make_shared<bool>(false);
    // 持有目标进程的 SYNCHRONIZE 句柄：防止进程退出后 PID 被操作系统立即复用，或短寿进程退出时丢失退出事件
    auto processHandle = std::make_shared<std::shared_ptr<void>>(
        session.pid > 0
            ? std::shared_ptr<void>(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(session.pid)),
                                    [](void *handle) { if (handle) CloseHandle(handle); })
            : std::shared_ptr<void>());
    connect(timer, &QTimer::timeout, this, [this, timer, session, handshake, runningKeys, trackedPid, redirected, processHandle, isUnrealBootstrap, targetExePath, launchStartedUtc] {
        if (!*redirected && m_session.sessionId == session.sessionId && m_session.pid > 0 && m_session.pid != *trackedPid) {
            *trackedPid = m_session.pid;
            *redirected = true;
            *processHandle = std::shared_ptr<void>(
                OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(*trackedPid)),
                [](void *handle) { if (handle) CloseHandle(handle); });
            if (timer->interval() < 500) timer->setInterval(500);
        }
        const bool alive = (*processHandle) ? !agt::proc::isHandleSignaled(processHandle->get()) : isProcessAlive(*trackedPid);
        if (isUnrealBootstrap && !*redirected) {
            const qint64 elapsedMs = launchStartedUtc.msecsTo(QDateTime::currentDateTimeUtc());
            if (!alive || elapsedMs < 6000) {
                const qint64 shippingPid = MemoryCheatEngine::findLiveUnrealShippingPid(*trackedPid, targetExePath);
                if (shippingPid > 0 && shippingPid != *trackedPid) {
                    const qint64 oldPid = *trackedPid;
                    *trackedPid = shippingPid;
                    *redirected = true;
                    *processHandle = std::shared_ptr<void>(
                        OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(shippingPid)),
                        [](void *handle) { if (handle) CloseHandle(handle); });
                    if (timer->interval() < 500) timer->setInterval(500);
                    if (m_session.sessionId == session.sessionId) {
                        updateNonUnityPid(shippingPid);
                        emit nonUnityPidRedirected(oldPid, shippingPid);
                    }
                    return;
                }
                if (!alive && elapsedMs < 4000) {
                    // UE root bootstrapper exited early while spawning *-Win64-Shipping.exe: hold grace window
                    if (timer->interval() != 250) timer->setInterval(250);
                    return;
                }
            }
        }
        if (alive) return;
        timer->stop();
        for (const QString &key : std::as_const(runningKeys)) {
            if (--m_runningDirs[key] <= 0) m_runningDirs.remove(key);
        }
        syncRepairButtons();
        emit gameSessionEnded(session.sessionId, *trackedPid);
        if (!handshake.isEmpty()) QFile::remove(handshake);
        timer->deleteLater();
    });
    timer->start();
}

void GameLauncherWidget::checkBridgeHandshake()
{
    if (m_phase != Phase::Playing || m_handshakePath.isEmpty() || !isProcessAlive(m_pid)) return;
    QFile file(m_handshakePath);
    if (!file.open(QIODevice::ReadOnly)) {
        const auto *desc = agt::detect::findEngineDescriptorForProfile(m_engineProfile);
        if (!m_handshakeDiagLogged
            && desc && desc->requiresPreLaunchDeploy
            && m_launchStartedUtc.isValid()) {
            const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
            const qint64 elapsedMs = m_launchStartedUtc.msecsTo(nowUtc);
            if (elapsedMs >= 15000
                && (!m_lastHandshakeDiagCheckUtc.isValid() || m_lastHandshakeDiagCheckUtc.msecsTo(nowUtc) >= 5000)) {
                m_lastHandshakeDiagCheckUtc = nowUtc;
                const QString gameDir = QFileInfo(m_exePath).absolutePath();
                if (!QFile::exists(gameDir + QStringLiteral("/BepInEx/plugins/UnityToolsBridge.dll"))) {
                    m_handshakeDiagLogged = true;
                } else {
                    const auto diag = deployment::inspectPlayerLogBridgeErrorDetail(gameDir, {}, m_launchStartedUtc);
                    if (diag.detected()) {
                        m_handshakeDiagLogged = true;
                        LogManager::instance().addLog(QStringLiteral("⚠ ") + (m_lang == 1 ? diag.messageZh : diag.messageEn));
                        showStatus(diag.messageZh, diag.messageEn, "danger");
                    } else if (elapsedMs >= 60000) {
                        m_handshakeDiagLogged = true;
                    }
                }
            }
        }
        return;
    }
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return;
    const auto object = document.object();
    const auto sessionId = object["sessionId"].toString();
    const auto runtime = object["runtime"].toString();
    const auto handshakePid = object["pid"].toInteger();
    const auto port = object["port"].toInteger();
    if (object["protocolVersion"].toString() != "1" || sessionId != m_session.sessionId || runtime != m_session.runtime || handshakePid != m_pid || port <= 0 || port > 65535) return;
    m_session.port = static_cast<quint16>(port);
    m_handshakeTimer.stop();
    emit bridgeSessionReady(m_session);
}

// Playing 阶段允许放弃旧轮询切换新游戏（游戏是 detached 的，会继续独立运行到退出）
void GameLauncherWidget::releasePolling()
{
    if (m_busy && m_phase == Phase::Playing) {
        ++m_launchGen;
        m_pollTimer.stop();
        m_handshakeTimer.stop();
        m_handshakeDiagLogged = false;
        m_lastHandshakeDiagCheckUtc = {};
        m_unrealPidRedirected = false;
        emit controlSessionDetached();
        m_session = {};
        m_busy = false;
        m_startBtn->setEnabled(true);
    }
}

void GameLauncherWidget::launchNonUnityGame(const engine::EngineProfile &profile)
{
    const QString gameDir = profile.gameDir;
    m_launchXuat = false;
    emit aboutToLaunch(gameDir, false); // 保存 UI 配置并同步 m_launchConfig，但不触发 Unity XUAT ini 写入
    const bool supportsLiveTranslation = profile.supportsTranslation;
    m_launchTranslationEnabled = supportsLiveTranslation && m_chkXUAT->isChecked() && m_launchConfig.translation_enabled;

    m_busy = true;
    m_phase = Phase::Deploy;
    m_startBtn->setEnabled(false);
    const quint64 gen = ++m_launchGen;
    if (m_launchTranslationEnabled && m_beforeLaunchHook) {
        QPointer<GameLauncherWidget> self(this);
        const BeforeLaunchHook hook = m_beforeLaunchHook;
        const AppConfig hookConfig = m_launchConfig;
        auto settled = std::make_shared<bool>(false);
        hook(
            hookConfig,
            [self, gen](const QString &zh, const QString &en) {
                if (!self || self->m_launchGen != gen) return;
                self->showStatus(zh, en);
            },
            [self, gen, profile, settled](bool hookOk, const QString &hookErrZh, const QString &hookErrEn) {
                if (*settled) return;
                *settled = true;
                if (!self || self->m_launchGen != gen) return;
                if (!hookOk) {
                    self->m_busy = false;
                    self->m_startBtn->setEnabled(true);
                    self->syncRepairButtons();
                    if (!hookErrZh.isEmpty() || !hookErrEn.isEmpty())
                        self->reportFailure(hookErrZh, hookErrEn);
                    return;
                }
                self->continueNonUnityLaunch(profile, gen);
            });
        return;
    }

    continueNonUnityLaunch(profile, gen);
}

void GameLauncherWidget::continueNonUnityLaunch(const engine::EngineProfile &profile, quint64 gen)
{
    if (gen != m_launchGen) return;
    const QString gameDir = profile.gameDir;
    m_phase = Phase::Playing;
    m_launchPath = profile.targetPath;
    m_ticks = 0;
    m_unrealPidRedirected = false;
    m_launchStartedUtc = QDateTime::currentDateTimeUtc();
    m_injectionFailureReported = false;
    m_chainloaderConfirmed = true; // 非 Unity 游戏不走 BepInEx 日志诊断
    m_handshakeDiagLogged = false;
    m_lastHandshakeDiagCheckUtc = {};
    m_handshakePath.clear();
    m_session = {QUuid::createUuid().toString(QUuid::WithoutBraces), 0, profile.kindId, 0,
                 QUuid::createUuid().toString(QUuid::WithoutBraces) + QUuid::createUuid().toString(QUuid::WithoutBraces)};
    m_translationToken = QUuid::createUuid().toString(QUuid::WithoutBraces) + QUuid::createUuid().toString(QUuid::WithoutBraces);

    qint64 pid = 0;
    if (m_nonUnityLaunchHandler) {
        QString errZh, errEn;
        const bool ok = m_nonUnityLaunchHandler(profile, m_launchTranslationEnabled, m_chkDemosaic->isChecked(), &pid, &errZh, &errEn);
        if (!ok) {
            m_busy = false;
            m_phase = Phase::Deploy;
            m_pid = 0;
            m_startBtn->setEnabled(true);
            syncRepairButtons();
            if (errZh.isEmpty() && errEn.isEmpty()) {
                errZh = QStringLiteral("游戏启动失败（无法执行 %1）").arg(m_exePath);
                errEn = QStringLiteral("The game did not start (could not run %1)").arg(m_exePath);
            }
            reportFailure(errZh, errEn);
            return;
        }
    } else if (const auto *desc = agt::detect::findEngineDescriptor(profile.kind);
               desc && desc->usesExternalBrowser) {
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(profile.targetPath))) {
            m_busy = false;
            m_phase = Phase::Deploy;
            m_pid = 0;
            m_startBtn->setEnabled(true);
            syncRepairButtons();
            reportFailure(QStringLiteral("无法在浏览器中打开 HTML 游戏（%1）").arg(m_exePath),
                          QStringLiteral("Could not open HTML game in browser (%1)").arg(m_exePath));
            return;
        }
    } else {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        deployment::applyProxyEnvironment(env, m_launchConfig);
        agt::proc::LaunchSpec spec;
        spec.program = profile.targetPath;
        spec.workingDir = gameDir;
        spec.env = env;
        spec.hiddenWindow = false;
        spec.nullStdIo = true;
        if (!agt::proc::ManagedProcess::startDetached(spec, &pid)) {
            m_busy = false;
            m_phase = Phase::Deploy;
            m_pid = 0;
            m_startBtn->setEnabled(true);
            syncRepairButtons();
            reportFailure(QStringLiteral("游戏启动失败（无法执行 %1）").arg(m_exePath),
                          QStringLiteral("The game did not start (could not run %1)").arg(m_exePath));
            return;
        }
    }

    m_pid = pid;
    m_session.pid = m_pid;
    if (m_pid <= 0) {
        m_busy = false;
        m_phase = Phase::Deploy;
        m_startBtn->setEnabled(true);
        syncRepairButtons();
        LogManager::instance().addLog(t("已打开游戏: %1 [%2]", "Opened game: %1 [%2]").arg(m_exePath, profile.displayName));
        showStatus(QStringLiteral("已打开 %1").arg(profile.displayName),
                   QStringLiteral("Opened %1").arg(profile.displayName));
        emit nonUnityGameLaunched(profile, 0);
        emit gameLaunched();
        return;
    }

    LogManager::instance().addLog(t("游戏已启动: %1 [%2] (pid %3)", "Game started: %1 [%2] (pid %3)")
                                      .arg(m_exePath, profile.displayName)
                                      .arg(m_pid));
    showStatus(QStringLiteral("游戏运行中（%1 · pid %2）——关闭游戏后此处自动复位；可直接拖入新游戏切换")
                   .arg(profile.displayName)
                   .arg(m_pid),
               QStringLiteral("Game running (%1 · pid %2). This page resets when it closes; drop another game to switch")
                   .arg(profile.displayName)
                   .arg(m_pid));
    trackPlayingSession();
    emit nonUnityGameLaunched(profile, m_pid);
    emit gameLaunched();
    ensurePollConnected();
    m_pollTimer.start(2000);
}

void GameLauncherWidget::launchGame(const QString &exePath)
{
    releasePolling();
    if (m_busy) return;
    const QString nativeExe = QDir::toNativeSeparators(exePath);
    const bool alreadyPrepared = !nativeExe.isEmpty()
        && m_exePath.compare(nativeExe, Qt::CaseInsensitive) == 0
        && m_engineProfile.isValid()
        && QFileInfo::exists(exePath);
    if (!alreadyPrepared) {
        prepareGame(exePath); // 同步路径显示/引擎检测/部署状态（含非法路径提示）
    }

    if (!m_engineProfile.isValid()) {
        const QString reason = t("无效的游戏文件（请选择有效的 .exe、.html 或 .htm 游戏文件）",
                                 "Invalid game file (please pick a valid .exe, .html, or .htm game file)");
        LogManager::instance().addLog("❌ " + reason);
        emit launchFailed(reason);
        return;
    }
    const auto *launchDesc = agt::detect::findEngineDescriptorForProfile(m_engineProfile);
    if (!launchDesc || !launchDesc->requiresPreLaunchDeploy) {
        launchNonUnityGame(m_engineProfile);
        return;
    }
    const QString gameDir = QFileInfo(m_exePath).absolutePath();
    QString version;
    // D1：不兼容的 BepInEx → 不部署、不启动，等用户一键清理；四项全不勾则游戏原样启动（不碰其中任何文件）
    const bool anyComponent = m_chkBepInEx->isChecked() || m_chkXUAT->isChecked() || m_chkDemosaic->isChecked() || m_chkCheat->isChecked();
    const bool bepinexBlocked = deployment::bepinexInstall(gameDir, &version) == deployment::Install::Incompatible;
    if (bepinexBlocked && anyComponent) {
        reportFailure(incompatiblePrompt(true, version, 1), incompatiblePrompt(true, version, 0));
        return;
    }
    // D2：其它版本 XUAT 原样不动（不解压、不接管 ini），本次不启用翻译
    const bool xuatBlocked = deployment::xuatInstall(gameDir, &version) == deployment::Install::Incompatible;
    if (xuatBlocked) LogManager::instance().addLog("⚠ " + incompatiblePrompt(false, version, m_lang));
    m_launchXuat = m_chkXUAT->isChecked() && !xuatBlocked;
    emit aboutToLaunch(gameDir, m_launchXuat); // 部署前同步：主窗口保存当前 UI 配置（含并发/批行数）

    m_busy = true;
    m_phase = Phase::Deploy;   // 上一局留下的 Playing 不代表本轮：部署 / 启动期间都是 Deploy
    m_startBtn->setEnabled(false);
    const quint64 gen = ++m_launchGen;
    if (m_launchXuat && m_launchConfig.translation_enabled && m_beforeLaunchHook) {
        QPointer<GameLauncherWidget> self(this);
        const BeforeLaunchHook hook = m_beforeLaunchHook;
        const AppConfig hookConfig = m_launchConfig;
        auto settled = std::make_shared<bool>(false);
        hook(
            hookConfig,
            [self, gen](const QString &zh, const QString &en) {
                if (!self || self->m_launchGen != gen) return;
                self->showStatus(zh, en);
            },
            [self, gen, gameDir, bepinexBlocked, settled](bool ok, const QString &hookErrZh, const QString &hookErrEn) {
                if (*settled) return;
                *settled = true;
                if (!self || self->m_launchGen != gen) return;
                if (!ok) {
                    self->m_busy = false;
                    self->m_startBtn->setEnabled(true);
                    self->syncRepairButtons();
                    if (!hookErrZh.isEmpty() || !hookErrEn.isEmpty())
                        self->reportFailure(hookErrZh, hookErrEn);
                    return;
                }
                self->startUnityDeployAsync(gameDir, bepinexBlocked, gen);
            });
        return;
    }

    startUnityDeployAsync(gameDir, bepinexBlocked, gen);
}

void GameLauncherWidget::startUnityDeployAsync(const QString &gameDir, bool bepinexBlocked, quint64 gen)
{
    if (gen != m_launchGen) return;

    struct UnityDeployInput {
        QString gameDir;
        QString exePath;
        AppConfig launchConfig;
        QStringList demosaicModules;
        bool chkBepInEx = false;
        bool launchXuat = false;
        bool chkXuatRaw = false;
        bool chkDemosaic = false;
        bool chkCheat = false;
        bool includeRue = false;
        bool bepinexBlocked = false;
        int lang = 1;
    };
    struct UnityDeployOutcome {
        bool ok = false;
        bool il2cpp = false;
        bool needInteropRun = false;
        QString launchPath;
        QString error;
    };

    UnityDeployInput in;
    in.gameDir = gameDir;
    in.exePath = m_exePath;
    in.launchConfig = m_launchConfig;
    in.demosaicModules = m_chkDemosaic->isChecked() ? selectedDemosaicModules() : QStringList{};
    in.chkBepInEx = m_chkBepInEx->isChecked();
    in.launchXuat = m_launchXuat;
    in.chkXuatRaw = m_chkXUAT->isChecked();
    in.chkDemosaic = m_chkDemosaic->isChecked();
    in.chkCheat = m_chkCheat->isChecked();
    in.includeRue = m_chkRue && m_chkRue->isChecked();
    in.bepinexBlocked = bepinexBlocked;
    in.lang = m_lang;

    QPointer<GameLauncherWidget> self(this);
    auto *watcher = new QFutureWatcher<UnityDeployOutcome>(this);
    m_bgWatchers.append(watcher);
    connect(watcher, &QFutureWatcher<UnityDeployOutcome>::finished, this, [watcher, self, gen]() {
        if (self) self->m_bgWatchers.removeAll(watcher);
        const UnityDeployOutcome out = watcher->result();
        watcher->deleteLater();
        if (!self || self->m_launchGen != gen) return;
        if (!out.ok) {
            self->m_busy = false;
            self->m_startBtn->setEnabled(true);
            self->updateDeployStatus();
            self->reportFailure(QStringLiteral("部署失败: %1").arg(out.error),
                                QStringLiteral("Install failed: %1").arg(out.error));
            showToast(self.data(), self->m_statusText[self->m_lang], true);
            return;
        }

        self->updateDeployStatus();
        self->m_phase = out.needInteropRun ? Phase::InteropFirstRun : Phase::Playing;
        self->m_ticks = 0;
        if (out.needInteropRun) {
            self->showStatus("第一次启动：正在生成注入组件（可能需要数分钟，完成后将自动重启游戏）",
                             "First launch: building the injection files (may take a few minutes; the game restarts by itself afterwards)");
        }

        const QString workDir = QFileInfo(out.launchPath).absolutePath();
        self->m_launchPath = out.launchPath;
        self->m_launchTranslationEnabled = self->m_launchXuat && self->m_launchConfig.translation_enabled;
        self->newControlIdentity(out.il2cpp);
        self->m_launchStartedUtc = QDateTime::currentDateTimeUtc();
        self->m_injectionFailureReported = false;
        self->m_chainloaderConfirmed = false;
        self->m_handshakeDiagLogged = false;
        self->m_lastHandshakeDiagCheckUtc = {};
        if (!self->startGameProcess(out.launchPath, workDir, &self->m_pid)) {
            self->m_busy = false;
            self->m_startBtn->setEnabled(true);
            self->reportFailure(QStringLiteral("游戏启动失败（无法执行 %1）").arg(self->m_exePath),
                                QStringLiteral("The game did not start (could not run %1)").arg(self->m_exePath));
            return;
        }
        LogManager::instance().addLog(self->t("游戏已启动: %1 (pid %2)", "Game started: %1 (pid %2)")
                                          .arg(self->m_exePath)
                                          .arg(self->m_pid));
        if (!out.needInteropRun) {
            self->showStatus(QStringLiteral("游戏运行中（pid %1）——关闭游戏后此处自动复位；可直接拖入新游戏切换").arg(self->m_pid),
                             QStringLiteral("Game running (pid %1). This page resets when it closes; drop another game to switch").arg(self->m_pid));
        }
        self->m_session.pid = self->m_pid;
        self->m_handshakeTimer.start();
        emit self->gameLaunched();
        if (self->m_phase == Phase::Playing) self->trackPlayingSession();

        self->ensurePollConnected();
        self->m_pollTimer.start(2000);
    });

    watcher->setFuture(QtConcurrent::run([watcher, self, gen, in]() -> UnityDeployOutcome {
        auto postStatus = [watcher, self, gen](const QString &zh, const QString &en, const char *tone = "secondary") {
            QMetaObject::invokeMethod(
                watcher,
                [self, gen, zh, en, tone]() {
                    if (!self || self->m_launchGen != gen) return;
                    self->showStatus(zh, en, tone);
                },
                Qt::QueuedConnection);
        };
        auto postLog = [watcher, self, gen](const QString &line) {
            QMetaObject::invokeMethod(
                watcher,
                [self, gen, line]() {
                    if (!self || self->m_launchGen != gen) return;
                    LogManager::instance().addLog(line);
                },
                Qt::QueuedConnection);
        };

        UnityDeployOutcome out;
        out.launchPath = in.exePath;
        int step = 0;
        const int total = int(in.chkBepInEx) + int(in.launchXuat) + int(in.chkDemosaic) + int(in.chkCheat);
        auto stepLabel = [&](const char *chinese, const char *english) {
            ++step;
            postStatus(QStringLiteral("[%1/%2] 部署 %3...").arg(step).arg(total).arg(QString::fromUtf8(chinese)),
                       QStringLiteral("[%1/%2] Installing %3...").arg(step).arg(total).arg(QString::fromUtf8(english)));
        };
        const auto finishRestorePoint = [&]() {
            bool injected = false;
            for (const QJsonValue &point : deployment::restorePoints(in.gameDir))
                injected = injected || point["label"][0].toString().startsWith(QStringLiteral("注入"));
            QStringList zh, en;
            for (const auto &[on, chinese, english] :
                 {std::tuple{in.chkBepInEx, "BepInEx", "BepInEx"},
                  std::tuple{in.launchXuat, "XUAT", "XUAT"},
                  std::tuple{in.chkDemosaic, "去马赛克", "demosaic"},
                  std::tuple{in.chkCheat, "作弊", "cheats"}}) {
                if (on) {
                    zh << QString::fromUtf8(chinese);
                    en << QString::fromUtf8(english);
                }
            }
            if (injected || zh.isEmpty()) {
                deployment::finishRestorePoint(in.gameDir, QStringLiteral("更新部署"), QStringLiteral("Deployment update"));
            } else {
                deployment::finishRestorePoint(in.gameDir,
                                               QStringLiteral("注入（%1）").arg(zh.join('/')),
                                               QStringLiteral("Injected (%1)").arg(en.join('/')));
            }
        };

        const deployment::Injector injector = deployment::detectInjector(in.gameDir);
        out.il2cpp = (injector == deployment::Injector::Il2Cpp);
        deployment::UnityVersion unityVer;
        int metadataVer = 0;

        if (in.chkBepInEx) {
            stepLabel("BepInEx", "BepInEx");
            if (injector == deployment::Injector::Mono) {
                if (!deployment::ensureBepInEx(in.gameDir, in.exePath, &out.error)) {
                    finishRestorePoint();
                    return out;
                }
                unityVer = deployment::detectUnityVersion(in.gameDir);
                deployment::ensureMonoUnstrippedCorlibs(in.gameDir, unityVer, [postLog](const QString &msg) {
                    postLog(QStringLiteral("⚠ ") + msg);
                });
                QString compatErr;
                if (!deployment::configureMonoBepInExCompat(in.gameDir, unityVer, true, &compatErr) && !compatErr.isEmpty())
                    postLog(QStringLiteral("⚠ ") + compatErr);
            } else {
                if (!deployment::ensureBepInExIl2Cpp(in.gameDir, in.exePath, &out.error)) {
                    finishRestorePoint();
                    return out;
                }
                unityVer = deployment::detectUnityVersion(in.gameDir);
                metadataVer = deployment::detectIl2CppMetadataVersion(in.gameDir);
                if (metadataVer >= 39) {
                    // TEMPORARY_UPSTREAM_PATCH: remove when BepInEx BE merges BepInEx#1434 + Il2CppInterop#292/#297
                    QString patchErr;
                    bool patchApplied = false;
                    if (!deployment::ensureIl2CppMetadataCompatPatch(in.gameDir, metadataVer, &patchErr, &patchApplied)) {
                        if (!patchErr.isEmpty()) {
                            postLog(QStringLiteral("⚠ ") + patchErr);
                            postStatus(patchErr, patchErr, "secondary");
                        }
                    } else if (patchApplied) {
                        const QString zh = QStringLiteral("已应用 Unity 6000.3+ (Metadata v%1) 临时兼容补丁").arg(metadataVer);
                        const QString en = QStringLiteral("Applied temporary Unity 6000.3+ (Metadata v%1) compatibility patch").arg(metadataVer);
                        postLog(in.lang == 1 ? zh : en);
                        postStatus(zh, en, "secondary");
                    }
                }
                deployment::ensureIl2CppUnityLibs(in.gameDir, unityVer, [postLog](const QString &msg) {
                    postLog(QStringLiteral("⚠ ") + msg);
                });
            }
        }
        if (in.launchXuat) {
            stepLabel("XUAT 翻译插件", "XUAT translation");
            const bool xuatOk = (injector == deployment::Injector::Mono)
                ? deployment::ensureXUAT(in.gameDir, in.launchConfig, &out.error)
                : deployment::ensureXUATIl2Cpp(in.gameDir, in.launchConfig, &out.error);
            if (!xuatOk) {
                finishRestorePoint();
                return out;
            }
        }
        if (in.chkDemosaic) stepLabel("去马赛克插件", "demosaic plugin");
        if (!in.bepinexBlocked) {
            const bool demOk = (injector == deployment::Injector::Mono)
                ? deployment::ensureDemosaic(in.gameDir, in.demosaicModules, &out.error)
                : deployment::ensureDemosaicIl2Cpp(in.gameDir, in.demosaicModules, &out.error);
            if (!demOk) {
                finishRestorePoint();
                return out;
            }
        }
        if (in.chkCheat) {
            stepLabel("作弊支持", "cheat support");
            const bool cheatOk = (injector == deployment::Injector::Mono)
                ? deployment::ensureCheatSupport(in.gameDir, &out.error, in.includeRue)
                : deployment::ensureCheatSupportIl2Cpp(in.gameDir, &out.error, in.includeRue);
            if (!cheatOk) {
                finishRestorePoint();
                return out;
            }
        }
        if ((in.chkXuatRaw || in.chkCheat)
            && !deployment::ensureBridge(in.gameDir, injector == deployment::Injector::Il2Cpp, &out.error)) {
            finishRestorePoint();
            return out;
        }
        finishRestorePoint();

        postStatus(QStringLiteral("启动游戏..."), QStringLiteral("Starting the game..."));
        if (!deployment::isPureAscii(in.exePath) || in.gameDir.size() > 160) {
            postStatus(QStringLiteral("启动路径含非 ASCII 字符或路径过长，正在解析短 ASCII 启动路径..."),
                       QStringLiteral("The path has non-ASCII characters or is very long; finding a short ASCII path to launch from..."));
            QString aerr;
            const QString ascii = deployment::asciiLaunchPath(in.exePath, &aerr);
            if (ascii.isEmpty()) {
                out.error = aerr;
                return out;
            }
            out.launchPath = ascii;
            postLog((in.lang == 1 ? QStringLiteral("ASCII 启动路径: %1") : QStringLiteral("ASCII launch path: %1")).arg(ascii));
        }

        out.needInteropRun = (injector == deployment::Injector::Il2Cpp) && !deployment::interopGenerated(in.gameDir);
        out.ok = true;
        return out;
    }));
}

void GameLauncherWidget::finishInteropRestart(quint64 gen)
{
    if (gen != m_launchGen) return;
    QFile::remove(m_handshakePath);
    newControlIdentity(true);
    qint64 newPid = 0;
    const QString dir2 = QFileInfo(m_launchPath).absolutePath();
    m_launchStartedUtc = QDateTime::currentDateTimeUtc();
    m_injectionFailureReported = false;
    m_chainloaderConfirmed = false;
    m_handshakeDiagLogged = false;
    m_lastHandshakeDiagCheckUtc = {};
    if (!startGameProcess(m_launchPath, dir2, &newPid)) {
        m_pollTimer.stop();
        m_busy = false;
        m_startBtn->setEnabled(true);
        reportFailure(QStringLiteral("注入完成但二次启动失败（无法执行 %1）").arg(m_exePath),
                      QStringLiteral("Injection finished but the restart failed (could not run %1)").arg(m_exePath));
        return;
    }
    m_pid = newPid;
    m_session.pid = m_pid;
    m_phase = Phase::Playing;
    m_handshakeTimer.start();
    trackPlayingSession();
    m_ticks = 0;
    m_pollTimer.start(2000);
    showStatus("注入完成，进入游戏", "Injection done; entering the game");
    LogManager::instance().addLog(t("IL2CPP 注入完成，游戏已重启进入正常游玩", "IL2CPP injection done; the game restarted for normal play"));
}

void GameLauncherWidget::ensurePollConnected()
{
    if (m_pollConnected) return; // 仅连接一次：launchGame 可能被多次调用（重复连接会导致重复拉起）
    m_pollConnected = true;
    connect(&m_pollTimer, &QTimer::timeout, this, [this](){
        const bool alive = isProcessAlive(m_pid);
        const QString gameDir = QFileInfo(m_exePath).absolutePath();
        const auto *desc = agt::detect::findEngineDescriptorForProfile(m_engineProfile);
        const bool isUnity = (desc && desc->requiresPreLaunchDeploy);

        if (isUnity && m_phase == Phase::InteropFirstRun) {
            ++m_ticks;
            if (deployment::interopGenerated(gameDir)) {
                // 组件生成完成：异步结束第一次进程，等待退出后自动二次启动（注入完整生效，零主线程 Sleep）
                m_pollTimer.stop();
                showStatus("注入组件生成完成，正在重启游戏...", "Injection files ready; restarting the game...");
                const quint64 gen = m_launchGen;
#ifdef Q_OS_WIN
                if (alive && m_pid > 0) {
                    HANDLE k = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(m_pid));
                    if (k) {
                        TerminateProcess(k, 0);
                        QPointer<GameLauncherWidget> self(this);
                        auto *waitWatcher = new QFutureWatcher<void>(this);
                        m_bgWatchers.append(waitWatcher);
                        connect(waitWatcher, &QFutureWatcher<void>::finished, this, [waitWatcher, self, gen]() {
                            if (self) self->m_bgWatchers.removeAll(waitWatcher);
                            waitWatcher->deleteLater();
                            if (!self || self->m_launchGen != gen) return;
                            self->finishInteropRestart(gen);
                        });
                        waitWatcher->setFuture(QtConcurrent::run([k]() {
                            agt::proc::waitHandle(k, 2000);
                            CloseHandle(k);
                        }));
                        return;
                    }
                }
#endif
                finishInteropRestart(gen);
            } else if (const deployment::InjectionFailure failure = deployment::inspectInjectionFailure(gameDir, m_launchStartedUtc, !alive);
                       failure.kind != deployment::InjectionFailureKind::None) {
                // 实时日志诊断：不强杀游戏进程，仅停止等待并给出明确原因
                m_injectionFailureReported = true;
                m_pollTimer.stop();
                m_handshakeTimer.stop();
                m_busy = false;
                m_startBtn->setEnabled(true);
                refreshDropLabel();
                updateEngineLabel(m_exePath);
                updateDeployStatus();
                QString zh, en;
                formatInjectionFailure(failure, &zh, &en);
                reportFailure(zh, en);
            } else if (!alive) {
                m_pollTimer.stop();
                m_busy = false;
                m_startBtn->setEnabled(true);
                refreshDropLabel();
                updateEngineLabel(m_exePath);
                updateDeployStatus();
                reportFailure("注入组件生成失败：游戏在组件生成前退出，详见游戏目录 BepInEx 日志",
                              "Building the injection files failed: the game quit first. See the BepInEx log in the game folder");
            } else if (m_ticks >= 240) { // 8 分钟超时
                m_pollTimer.stop();
                m_busy = false;
                m_startBtn->setEnabled(true);
                reportFailure("注入组件生成超时（8 分钟），详见游戏目录 BepInEx 日志",
                              "Building the injection files timed out (8 min). See the BepInEx log in the game folder");
            } else {
                showStatus(QString("第一次启动：正在生成注入组件...（%1 秒）").arg(m_ticks * 2),
                           QString("First launch: building the injection files... (%1 s)").arg(m_ticks * 2));
            }
            return;
        }

        // Playing：Unity 存活轮询 + 确认注入成功前（最多 60 秒）顺带验证注入状态与实时失败诊断
        if (isUnity && alive && !m_injectionFailureReported && !m_chainloaderConfirmed && m_ticks <= 30) {
            if (deployment::chainloaderSucceeded(gameDir, m_launchStartedUtc)) {
                m_chainloaderConfirmed = true;
            } else {
                const deployment::InjectionFailure failure = deployment::inspectInjectionFailure(gameDir, m_launchStartedUtc);
                if (failure.kind != deployment::InjectionFailureKind::None) {
                    // 非破坏性诊断：不杀游戏进程，停止等待并展示原因
                    m_injectionFailureReported = true;
                    m_pollTimer.stop();
                    m_handshakeTimer.stop();
                    m_busy = false;
                    m_startBtn->setEnabled(true);
                    refreshDropLabel();
                    updateEngineLabel(m_exePath);
                    updateDeployStatus();
                    QString zh, en;
                    formatInjectionFailure(failure, &zh, &en);
                    reportFailure(zh, en);
                    return;
                }
                ++m_ticks;
                if (m_ticks == 30)
                    LogManager::instance().addLog(t("警告：未能从日志确认注入状态（游戏可能仍可玩），详见 BepInEx 日志",
                                                    "Warning: the log does not confirm the injection (the game may still work). See the BepInEx log"));
                return;
            }
        }
        if (!alive) {
            if (!isUnity && desc && desc->supportsShippingPidRedirect
                && !m_unrealPidRedirected && !isUnrealShippingExePath(m_launchPath)) {
                const qint64 shippingPid = MemoryCheatEngine::findLiveUnrealShippingPid(m_pid, m_launchPath);
                if (shippingPid > 0 && shippingPid != m_pid) {
                    const qint64 oldPid = m_pid;
                    updateNonUnityPid(shippingPid);
                    emit nonUnityPidRedirected(oldPid, shippingPid);
                    return;
                }
                if (m_launchStartedUtc.isValid()
                    && m_launchStartedUtc.msecsTo(QDateTime::currentDateTimeUtc()) < 4000) {
                    if (m_pollTimer.interval() != 250) m_pollTimer.setInterval(250);
                    return;
                }
            }
            m_pollTimer.stop();
            m_busy = false;
            m_startBtn->setEnabled(true);
            refreshDropLabel();
            updateEngineLabel(m_exePath);
            updateDeployStatus(); // 游戏退出：按磁盘重读部署状态
            m_handshakeTimer.stop();
            if (!m_handshakePath.isEmpty()) QFile::remove(m_handshakePath);
            m_session = GameSession{};
            if (isUnity) {
                const bool confirmed = m_chainloaderConfirmed || deployment::chainloaderSucceeded(gameDir, m_launchStartedUtc);
                const deployment::InjectionFailure failure = (m_injectionFailureReported || confirmed)
                                                                 ? deployment::InjectionFailure{}
                                                                 : deployment::inspectInjectionFailure(gameDir, m_launchStartedUtc, true);
                if (failure.kind != deployment::InjectionFailureKind::None) {
                    m_injectionFailureReported = true;
                    QString zh, en;
                    formatInjectionFailure(failure, &zh, &en);
                    reportFailure(zh, en);
                } else {
                    showStatus("游戏已退出", "The game has closed");
                }
            } else {
                showStatus("游戏已退出", "The game has closed");
            }
            emit gameFinished(0);
        }
    });
}
