#include "GameLauncherWidget.h"
#include "GameLauncherWidgetInternal.h"

#include "Deployment.h"
#include "LogManager.h"
#include "MemoryCheatEngine.h"
#include "ThemeOverlays.h"

#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <memory>
#include <tuple>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace gamelauncher_detail;

bool GameLauncherWidget::startGameProcess(const QString &program, const QString &workDir, qint64 *pid)
{
    QFile::remove(m_handshakePath);
    QDir().mkpath(QFileInfo(m_handshakePath).absolutePath());
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("UNITYTOOLS_SESSION_ID", m_session.sessionId);
    environment.insert("UNITYTOOLS_TOKEN", m_session.token);
    environment.insert("UNITYTOOLS_HANDSHAKE", m_handshakePath);
    environment.insert("UNITYTOOLS_PORT", "0");
    environment.insert("UNITYTOOLS_TRANSLATION_TOKEN", m_translationToken); // 独立于 UNITYTOOLS_TOKEN 的翻译身份
    // 当前会话翻译初始状态：Bridge/端点据此初始化实时闸门（默认启动翻译偏好）
    environment.insert("UNITYTOOLS_TRANSLATION_DEFAULT", m_launchTranslationEnabled ? "1" : "0");
    deployment::applyProxyEnvironment(environment, m_launchConfig);
    QProcess process;
    process.setProgram(program);
    // 独占全屏失焦必定最小化：全屏改用无边框窗口（Unity 命令行参数，仅全屏时生效，窗口化不受影响）
    QStringList launchArgs{QStringLiteral("-window-mode"), QStringLiteral("borderless")};
    // BepInEx 6 原生识别 --enable-console false，避免首启 BepInEx.cfg 尚未生成时黑框闪烁
    if (m_session.runtime == QLatin1String("il2cpp")) {
        launchArgs << QStringLiteral("--enable-console") << QStringLiteral("false");
    }
    process.setArguments(launchArgs);
    process.setWorkingDirectory(workDir);
    process.setProcessEnvironment(environment);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    return process.startDetached(pid);
}

void GameLauncherWidget::newControlIdentity(bool il2cpp)
{
    m_session = {QUuid::createUuid().toString(QUuid::WithoutBraces), 0, il2cpp ? "il2cpp" : "mono", 0,
        QUuid::createUuid().toString(QUuid::WithoutBraces) + QUuid::createUuid().toString(QUuid::WithoutBraces)};
    m_translationToken = QUuid::createUuid().toString(QUuid::WithoutBraces) + QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_handshakePath = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + "/runtime/" + m_session.sessionId + ".json";
}

bool GameLauncherWidget::isUnrealShippingExePath(const QString &exePath)
{
    const QString lower = QFileInfo(exePath).fileName().toLower();
    return lower.endsWith(QLatin1String("-win64-shipping.exe"))
        || lower.endsWith(QLatin1String("-win32-shipping.exe"));
}

void GameLauncherWidget::updateNonUnityPid(qint64 newPid)
{
    if (newPid <= 0 || m_engineProfile.family == engine::RuntimeFamily::Unity) return;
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
    const bool isUnrealBootstrap = (m_engineProfile.kind == engine::EngineKind::Unreal)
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
        const bool alive = (*processHandle) ? WaitForSingleObject(processHandle->get(), 0) == WAIT_TIMEOUT : isProcessAlive(*trackedPid);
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
    if (!file.open(QIODevice::ReadOnly)) return;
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
        m_pollTimer.stop();
        m_handshakeTimer.stop();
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
    if (m_launchTranslationEnabled && m_beforeLaunchHook) {
        QPointer<GameLauncherWidget> self(this);
        const BeforeLaunchHook hook = m_beforeLaunchHook;
        const AppConfig hookConfig = m_launchConfig;
        QString hookErrZh;
        QString hookErrEn;
        const bool hookOk = hook(hookConfig, &hookErrZh, &hookErrEn, [self](const QString &zh, const QString &en) {
            if (!self) return;
            self->showStatus(zh, en);
            QApplication::processEvents();
        });
        if (!self) return;
        if (!hookOk) {
            m_busy = false;
            m_startBtn->setEnabled(true);
            syncRepairButtons();
            if (!hookErrZh.isEmpty() || !hookErrEn.isEmpty())
                reportFailure(hookErrZh, hookErrEn);
            return;
        }
    }

    m_phase = Phase::Playing;
    m_launchPath = profile.targetPath;
    m_ticks = 0;
    m_unrealPidRedirected = false;
    m_launchStartedUtc = QDateTime::currentDateTimeUtc();
    m_injectionFailureReported = false;
    m_chainloaderConfirmed = true; // 非 Unity 游戏不走 BepInEx 日志诊断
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
    } else if (profile.kind == engine::EngineKind::HtmlWeb) {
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
        QProcess process;
        process.setProgram(profile.targetPath);
        process.setWorkingDirectory(gameDir);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        deployment::applyProxyEnvironment(env, m_launchConfig);
        process.setProcessEnvironment(env);
        process.setStandardInputFile(QProcess::nullDevice());
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
        if (!process.startDetached(&pid)) {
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
    prepareGame(exePath); // 同步路径显示/引擎检测/部署状态（含非法路径提示）

    if (!m_engineProfile.isValid()) {
        const QString reason = t("无效的游戏文件（请选择有效的 .exe、.html 或 .htm 游戏文件）",
                                 "Invalid game file (please pick a valid .exe, .html, or .htm game file)");
        LogManager::instance().addLog("❌ " + reason);
        emit launchFailed(reason);
        return;
    }
    if (m_engineProfile.family != engine::RuntimeFamily::Unity) {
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
    if (m_launchXuat && m_launchConfig.translation_enabled && m_beforeLaunchHook) {
        QPointer<GameLauncherWidget> self(this);
        const BeforeLaunchHook hook = m_beforeLaunchHook; // 拷到栈上：嵌套事件循环期间若本控件被销毁，回调捕获物仍有效
        const AppConfig hookConfig = m_launchConfig;
        QString hookErrZh;
        QString hookErrEn;
        const bool ok = hook(hookConfig, &hookErrZh, &hookErrEn, [self](const QString &zh, const QString &en) {
            if (!self) return;
            self->showStatus(zh, en);
            QApplication::processEvents();
        });
        if (!self)
            return;
        if (!ok) {
            m_busy = false;
            m_startBtn->setEnabled(true);
            syncRepairButtons();
            if (!hookErrZh.isEmpty() || !hookErrEn.isEmpty())
                reportFailure(hookErrZh, hookErrEn);
            return;
        }
    }
    QString err;
    QString launchPath = m_exePath;
    QString workDir; // 启动工作目录（goto fail 会跳过初始化，故声明前置）
    bool needInteropRun = false;
    deployment::UnityVersion unityVer;
    int metadataVer = 0;
    int step = 0, total = m_chkBepInEx->isChecked() + m_launchXuat
                        + m_chkDemosaic->isChecked() + m_chkCheat->isChecked();
    auto stepLabel = [&](const char *chinese, const char *english){
        ++step;
        showStatus(QString("[%1/%2] 部署 %3...").arg(step).arg(total).arg(QString::fromUtf8(chinese)),
                   QString("[%1/%2] Installing %3...").arg(step).arg(total).arg(QString::fromUtf8(english)));
        QApplication::processEvents();
    };
    // 本次部署结束（成功或失败）：真改了游戏才留还原点——还没有注入点 =「注入（勾选项）」，之后 =「更新部署」
    const auto finishRestorePoint = [&] {
        bool injected = false;
        for (const QJsonValue &point : deployment::restorePoints(gameDir))
            injected = injected || point["label"][0].toString().startsWith(QStringLiteral("注入"));
        QStringList zh, en;
        for (const auto &[on, chinese, english] : {std::tuple{m_chkBepInEx->isChecked(), "BepInEx", "BepInEx"}, std::tuple{m_launchXuat, "XUAT", "XUAT"},
                                                   std::tuple{m_chkDemosaic->isChecked(), "去马赛克", "demosaic"}, std::tuple{m_chkCheat->isChecked(), "作弊", "cheats"}})
            if (on) { zh << QString::fromUtf8(chinese); en << QString::fromUtf8(english); }
        if (injected || zh.isEmpty()) deployment::finishRestorePoint(gameDir, QStringLiteral("更新部署"), QStringLiteral("Deployment update"));
        else deployment::finishRestorePoint(gameDir, QStringLiteral("注入（%1）").arg(zh.join('/')), QStringLiteral("Injected (%1)").arg(en.join('/'))); // 500 宽对话框里不省略
    };
    const deployment::Injector injector = deployment::detectInjector(gameDir);
    if (m_chkBepInEx->isChecked()) {
        stepLabel("BepInEx", "BepInEx");
        if (injector == deployment::Injector::Mono) {
            if (!deployment::ensureBepInEx(gameDir, m_exePath, &err)) goto fail;
            unityVer = deployment::detectUnityVersion(gameDir);
            deployment::ensureMonoUnstrippedCorlibs(gameDir, unityVer, [](const QString &msg) {
                LogManager::instance().addLog(QStringLiteral("⚠ ") + msg);
            });
            QString compatErr;
            if (!deployment::configureMonoBepInExCompat(gameDir, unityVer, true, &compatErr) && !compatErr.isEmpty())
                LogManager::instance().addLog(QStringLiteral("⚠ ") + compatErr);
        } else {
            if (!deployment::ensureBepInExIl2Cpp(gameDir, m_exePath, &err)) goto fail;
            unityVer = deployment::detectUnityVersion(gameDir);
            metadataVer = deployment::detectIl2CppMetadataVersion(gameDir);
            if (metadataVer >= 107) {
                // TEMPORARY_UPSTREAM_PATCH: remove when BepInEx BE merges BepInEx#1434 + Il2CppInterop#292/#297
                QString patchErr;
                bool patchApplied = false;
                if (!deployment::ensureIl2CppMetadataCompatPatch(gameDir, metadataVer, &patchErr, &patchApplied)) {
                    if (!patchErr.isEmpty()) {
                        LogManager::instance().addLog(QStringLiteral("⚠ ") + patchErr);
                        showStatus(patchErr, patchErr, "secondary");
                        QApplication::processEvents();
                    }
                } else if (patchApplied) {
                    const QString zh = QStringLiteral("已应用 Unity 6000.5+ (Metadata v%1) 临时兼容补丁").arg(metadataVer);
                    const QString en = QStringLiteral("Applied temporary Unity 6000.5+ (Metadata v%1) compatibility patch").arg(metadataVer);
                    LogManager::instance().addLog(m_lang == 1 ? zh : en);
                    showStatus(zh, en, "secondary");
                    QApplication::processEvents();
                }
            }
            deployment::ensureIl2CppUnityLibs(gameDir, unityVer, [](const QString &msg) {
                LogManager::instance().addLog(QStringLiteral("⚠ ") + msg);
            });
        }
    }
    if (m_launchXuat) {
        stepLabel("XUAT 翻译插件", "XUAT translation");
        if (injector == deployment::Injector::Mono) {
            if (!deployment::ensureXUAT(gameDir, m_launchConfig, &err)) goto fail;
        } else if (!deployment::ensureXUATIl2Cpp(gameDir, m_launchConfig, &err)) goto fail;
    }
    // 去马赛克每次都执行：总开关关 = 全不选（清掉上次装的模块 DLL/cfg）；不兼容的 BepInEx 原样启动时不碰
    if (m_chkDemosaic->isChecked()) stepLabel("去马赛克插件", "demosaic plugin");
    if (!bepinexBlocked && !(injector == deployment::Injector::Mono
            ? deployment::ensureDemosaic(gameDir, m_chkDemosaic->isChecked() ? selectedDemosaicModules() : QStringList{}, &err)
            : deployment::ensureDemosaicIl2Cpp(gameDir, m_chkDemosaic->isChecked() ? selectedDemosaicModules() : QStringList{}, &err))) goto fail;
    if (m_chkCheat->isChecked()) {
        stepLabel("作弊支持", "cheat support");
        const bool includeRue = m_chkRue && m_chkRue->isChecked();
        if (injector == deployment::Injector::Mono) {
            if (!deployment::ensureCheatSupport(gameDir, &err, includeRue)) goto fail;
        } else if (!deployment::ensureCheatSupportIl2Cpp(gameDir, &err, includeRue)) goto fail;
    }

    if ((m_chkXUAT->isChecked() || m_chkCheat->isChecked()) && !deployment::ensureBridge(gameDir, injector == deployment::Injector::Il2Cpp, &err)) goto fail;
    finishRestorePoint();
    updateDeployStatus(); // 部署完成：各项 ✓/✗ 按磁盘重读（含总开关关闭时移除的去马赛克）

    showStatus("启动游戏...", "Starting the game...");
    QApplication::processEvents();
    // 非 ASCII 路径或超长路径（> 160 字符）→ junction 解析成短纯 ASCII 启动路径（原目录不动）
    if (!deployment::isPureAscii(m_exePath) || gameDir.size() > 160) {
        showStatus("启动路径含非 ASCII 字符或路径过长，正在解析短 ASCII 启动路径...",
                   "The path has non-ASCII characters or is very long; finding a short ASCII path to launch from...");
        QApplication::processEvents();
        QString aerr;
        launchPath = deployment::asciiLaunchPath(m_exePath, &aerr);
        if (launchPath.isEmpty()) { err = aerr; goto fail; }
        LogManager::instance().addLog(t("ASCII 启动路径: %1", "ASCII launch path: %1").arg(launchPath));
    }
    // 两阶段启动：Mono / interop 已生成的 IL2CPP 一次启动即玩；
    // interop 未生成的 IL2CPP 先跑一次生成组件（BepInEx 6 Cpp2IL），完成后自动重启
    needInteropRun = (injector == deployment::Injector::Il2Cpp)
                      && !deployment::interopGenerated(gameDir);
    m_phase = needInteropRun ? Phase::InteropFirstRun : Phase::Playing;
    m_ticks = 0;
    if (needInteropRun)
        showStatus("第一次启动：正在生成注入组件（可能需要数分钟，完成后将自动重启游戏）",
                   "First launch: building the injection files (may take a few minutes; the game restarts by itself afterwards)");

    // startDetached：工具退出不影响游戏；PID 轮询维持状态机（审查 B1/M1）
    // 工作目录必须用 QFileInfo 解析：此前用 left(lastIndexOf('/'))，纯 ASCII 路径经
    // toNativeSeparators 变反斜杠后取不到目录（返回整个文件路径），工作目录非法导致启动失败
    workDir = QFileInfo(launchPath).absolutePath();
    m_launchPath = launchPath;
    m_launchTranslationEnabled = m_launchXuat && m_launchConfig.translation_enabled;
    newControlIdentity(injector == deployment::Injector::Il2Cpp);
    m_launchStartedUtc = QDateTime::currentDateTimeUtc();
    m_injectionFailureReported = false;
    m_chainloaderConfirmed = false;
    if (!startGameProcess(launchPath, workDir, &m_pid)) {
        m_busy = false;
        m_startBtn->setEnabled(true);
        reportFailure(QString("游戏启动失败（无法执行 %1）").arg(m_exePath), QString("The game did not start (could not run %1)").arg(m_exePath));
        return;
    }
    LogManager::instance().addLog(t("游戏已启动: %1 (pid %2)", "Game started: %1 (pid %2)").arg(m_exePath).arg(m_pid));
    showStatus(QString("游戏运行中（pid %1）——关闭游戏后此处自动复位；可直接拖入新游戏切换").arg(m_pid),
               QString("Game running (pid %1). This page resets when it closes; drop another game to switch").arg(m_pid));
    m_session.pid = m_pid;
    m_handshakeTimer.start();
    emit gameLaunched();
    if (m_phase == Phase::Playing) trackPlayingSession();

    ensurePollConnected();
    m_pollTimer.start(2000);
    return;

fail:
    finishRestorePoint(); // 部分步骤可能已完成：已做的改动照样留还原点
    m_busy = false;
    m_startBtn->setEnabled(true);
    updateDeployStatus(); // 部分步骤可能已完成
    reportFailure(QString("部署失败: %1").arg(err), QString("Install failed: %1").arg(err));
    showToast(this, m_statusText[m_lang], true); // 含备份失败（拒绝覆盖无法备份的文件）
}

void GameLauncherWidget::ensurePollConnected()
{
    if (m_pollConnected) return; // 仅连接一次：launchGame 可能被多次调用（重复连接会导致重复拉起）
    m_pollConnected = true;
    connect(&m_pollTimer, &QTimer::timeout, this, [this](){
        const bool alive = isProcessAlive(m_pid);
        const QString gameDir = QFileInfo(m_exePath).absolutePath();
        const bool isUnity = (m_engineProfile.family == engine::RuntimeFamily::Unity);

        if (isUnity && m_phase == Phase::InteropFirstRun) {
            ++m_ticks;
            if (deployment::interopGenerated(gameDir)) {
                // 组件生成完成：结束第一次进程，自动二次启动（注入完整生效）
                showStatus("注入组件生成完成，正在重启游戏...", "Injection files ready; restarting the game...");
                QApplication::processEvents();
                if (alive) {
                    HANDLE k = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(m_pid));
                    if (k) { TerminateProcess(k, 0); CloseHandle(k); }
                    Sleep(2000);
                }
                QFile::remove(m_handshakePath);
                newControlIdentity(true);
                qint64 newPid = 0;
                const QString dir2 = QFileInfo(m_launchPath).absolutePath();
                m_launchStartedUtc = QDateTime::currentDateTimeUtc();
                m_injectionFailureReported = false;
                m_chainloaderConfirmed = false;
                if (!startGameProcess(m_launchPath, dir2, &newPid)) {
                    m_pollTimer.stop();
                    m_busy = false;
                    m_startBtn->setEnabled(true);
                    reportFailure(QString("注入完成但二次启动失败（无法执行 %1）").arg(m_exePath),
                                  QString("Injection finished but the restart failed (could not run %1)").arg(m_exePath));
                    return;
                }
                m_pid = newPid;
                m_session.pid = m_pid;
                m_phase = Phase::Playing;
                m_handshakeTimer.start();
                trackPlayingSession();
                m_ticks = 0;
                showStatus("注入完成，进入游戏", "Injection done; entering the game");
                LogManager::instance().addLog(t("IL2CPP 注入完成，游戏已重启进入正常游玩", "IL2CPP injection done; the game restarted for normal play"));
            } else if (const deployment::InjectionFailure failure = deployment::inspectInjectionFailure(gameDir, m_launchStartedUtc);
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
            if (!isUnity && m_engineProfile.kind == engine::EngineKind::Unreal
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
                                                                 : deployment::inspectInjectionFailure(gameDir, m_launchStartedUtc);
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
