#include "MainWindow.h"
#include "AgentPage.h"
#include "CheatCenterWindow.h"
#include "Deployment.h"
#include "GameLauncherWidget.h"
#include "LogManager.h"
#include "RenPyBridge.h"
#include "RgssLiveBridge.h"
#include "WebCdpBridge.h"
#include <QDir>
#include <QFile>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>
#include <windows.h>

bool MainWindow::launchNonUnityGame(const engine::EngineProfile &profile,
                                    bool translationEnabled,
                                    bool demosaicEnabled,
                                    qint64 *pidOut,
                                    QString *errZh,
                                    QString *errEn)
{
    if (pidOut) *pidOut = 0;
    cleanupWebCdpSession();
    cleanupRenPySession();
    cleanupRgssSession();
    cleanupUe4ssSession();
    cleanupNativeTextSession();

    const bool muteAudio = (qEnvironmentVariable("ANONGAMETOOLS_MUTE_AUDIO") == QLatin1String("1"));

    if (profile.family == engine::RuntimeFamily::WebCdp) {
        const AppConfig uiCfg = getUiConfig();
        const bool effectiveTranslation = translationEnabled && uiCfg.translation_enabled;
        const NwjsFlavor nwFlavor = NwjsPluginBridge::detectFlavor(profile);

        // NW.js Normal (精简版): 零 CDP 等待、零重启，直走插件环回 HTTP 桥接
        if (nwFlavor == NwjsFlavor::Normal) {
            const QString sessionId = (m_launcher && !m_launcher->sessionId().isEmpty())
                                          ? m_launcher->sessionId()
                                          : QUuid::createUuid().toString(QUuid::WithoutBraces);
            const QString token = (m_launcher && !m_launcher->sessionToken().isEmpty())
                                      ? m_launcher->sessionToken()
                                      : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                         + QUuid::createUuid().toString(QUuid::WithoutBraces));
            const QString translationToken = (m_launcher && !m_launcher->translationToken().isEmpty())
                                                 ? m_launcher->translationToken()
                                                 : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                                    + QUuid::createUuid().toString(QUuid::WithoutBraces));
            const QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                                       + QStringLiteral("/runtime");
            QDir().mkpath(runtimeDir);
            const QString handshakePath = runtimeDir + QStringLiteral("/nwjs_%1.json").arg(sessionId);
            QFile::remove(handshakePath);

            NwjsMountSession mountSession;
            mountSession.handshakePath = handshakePath;
            mountSession.sessionId = sessionId;
            mountSession.token = token;
            QString mountErr;
            if (!NwjsPluginBridge::mountSession(profile, mountSession, &mountErr)) {
                if (errZh) *errZh = QStringLiteral("挂载 NW.js 免 CDP 插件桥接失败：%1").arg(mountErr);
                if (errEn) *errEn = QStringLiteral("Failed to mount NW.js zero-CDP plugin bridge: %1").arg(mountErr);
                return false;
            }
            m_nwjsMountSession = mountSession;

            if (m_webCdpBridge) {
                m_webCdpBridge->setRuntimeConfig(effectiveTranslation, demosaicEnabled, uiCfg.hijack_to_lang);
                m_webCdpBridge->setTranslationEndpoint(
                    QStringLiteral("http://127.0.0.1:%1").arg(uiCfg.port),
                    sessionId,
                    translationToken);
            }

            QProcess process;
            process.setProgram(profile.targetPath);
            QStringList args;
            if (muteAudio) args << QStringLiteral("--mute-audio");
            process.setArguments(args);
            process.setWorkingDirectory(profile.gameDir);
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            deployment::applyProxyEnvironment(env, uiCfg);
            env.insert(QStringLiteral("ANONGAMETOOLS_SESSION_ID"), sessionId);
            env.insert(QStringLiteral("ANONGAMETOOLS_TOKEN"), token);
            env.insert(QStringLiteral("ANONGAMETOOLS_HANDSHAKE"), QDir::toNativeSeparators(handshakePath));
            env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_URL"),
                       QStringLiteral("http://127.0.0.1:%1/batch").arg(uiCfg.port));
            env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_SESSION"), sessionId);
            env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_TOKEN"), translationToken);
            env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_ENABLED"), effectiveTranslation ? QStringLiteral("1") : QStringLiteral("0"));
            env.insert(QStringLiteral("ANONGAMETOOLS_TARGET_LANG"), uiCfg.hijack_to_lang);
            env.insert(QStringLiteral("ANONGAMETOOLS_DEMOSAIC_ENABLED"), demosaicEnabled ? QStringLiteral("1") : QStringLiteral("0"));
            env.insert(QStringLiteral("ANONGAMETOOLS_ENGINE_HINT"), profile.kindId);
            if (muteAudio) {
                env.insert(QStringLiteral("ANONGAMETOOLS_MUTE_AUDIO"), QStringLiteral("1"));
            }
            process.setProcessEnvironment(env);
            process.setStandardInputFile(QProcess::nullDevice());
            process.setStandardOutputFile(QProcess::nullDevice());
            process.setStandardErrorFile(QProcess::nullDevice());

            qint64 pid = 0;
            if (!process.startDetached(&pid)) {
                cleanupWebCdpSession();
                if (errZh) *errZh = QStringLiteral("NW.js 游戏启动失败（无法执行 %1）").arg(profile.targetPath);
                if (errEn) *errEn = QStringLiteral("NW.js game failed to start (could not run %1)").arg(profile.targetPath);
                return false;
            }
            if (pidOut) *pidOut = pid;

            const quint64 gen = m_webCdpLaunchGen;
            if (m_webCdpBridge) {
                m_webCdpBridge->attachNwjsPluginAsync(
                    handshakePath,
                    sessionId,
                    token,
                    pid,
                    profile.kindId,
                    15000,
                    [this, gen, profile, pid](bool ok, const QString &err) {
                        if (gen != m_webCdpLaunchGen || ok) return;
                        LogManager::instance().addLog(
                            t("⚠ NW.js 插件桥接连接失败：%1", "⚠ NW.js plugin bridge attach failed: %1").arg(err));
                        activateWebCdpNativeSpeedFallback(pid, profile);
                    });
            }
            return true;
        }

        if (nwFlavor == NwjsFlavor::SdkCandidate) {
            NwjsPluginBridge::probeBinaryAsync(profile);
        }

        const quint16 cdpPort = WebCdpBridge::allocateFreeLoopbackPort();
        if (cdpPort == 0) {
            if (errZh) *errZh = QStringLiteral("无法分配本地调试端口用于 Web CDP 桥接");
            if (errEn) *errEn = QStringLiteral("Could not allocate a free loopback port for Web CDP bridge");
            return false;
        }

        if (m_webCdpBridge) {
            m_webCdpBridge->setRuntimeConfig(translationEnabled, demosaicEnabled, uiCfg.hijack_to_lang);
            m_webCdpBridge->setTranslationEndpoint(
                QStringLiteral("http://127.0.0.1:%1").arg(uiCfg.port),
                m_launcher ? m_launcher->sessionId() : QString(),
                m_launcher ? m_launcher->translationToken() : QString());
        }

        QString program;
        QStringList args;
        QString workDir = profile.gameDir;

        if (profile.kind == engine::EngineKind::HtmlWeb) {
            program = WebCdpBridge::findInstalledBrowser();
            if (program.isEmpty()) {
                if (errZh) *errZh = QStringLiteral("未找到已安装的 Edge 或 Chrome 浏览器，无法以 CDP 模式启动 HTML 游戏");
                if (errEn) *errEn = QStringLiteral("Could not find installed Edge or Chrome browser to launch HTML game with CDP");
                return false;
            }
            const QString profileDir = WebCdpBridge::browserProfileDirForGame(profile.targetPath);
            QDir().mkpath(profileDir);
            args << QStringLiteral("--app=%1").arg(QUrl::fromLocalFile(profile.targetPath).toString())
                 << QStringLiteral("--remote-debugging-port=%1").arg(cdpPort)
                 << QStringLiteral("--user-data-dir=%1").arg(profileDir)
                 << QStringLiteral("--no-first-run")
                 << QStringLiteral("--no-default-browser-check");
            if (muteAudio) args << QStringLiteral("--mute-audio");
        } else {
            program = profile.targetPath;
            args << QStringLiteral("--remote-debugging-port=%1").arg(cdpPort);
            if (muteAudio) args << QStringLiteral("--mute-audio");
        }

        QProcess process;
        process.setProgram(program);
        process.setArguments(args);
        process.setWorkingDirectory(workDir);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        deployment::applyProxyEnvironment(env, uiCfg);
        process.setProcessEnvironment(env);
        process.setStandardInputFile(QProcess::nullDevice());
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());

        qint64 pid = 0;
        if (!process.startDetached(&pid)) {
            if (errZh) *errZh = QStringLiteral("Web 游戏启动失败（无法执行 %1）").arg(program);
            if (errEn) *errEn = QStringLiteral("Web game failed to start (could not run %1)").arg(program);
            return false;
        }
        if (pidOut) *pidOut = pid;

        const bool isNwjsCandidate = (nwFlavor == NwjsFlavor::SdkCandidate || nwFlavor == NwjsFlavor::SdkConfirmed)
                                     && QFile::exists(QDir(profile.gameDir).filePath(QStringLiteral("package.json")));
        const int initialTimeoutMs = (nwFlavor == NwjsFlavor::SdkCandidate) ? 4000 : (isNwjsCandidate ? 3000 : 15000);
        const quint64 gen = m_webCdpLaunchGen;

        if (m_webCdpBridge) {
            m_webCdpBridge->attachAsync(
                cdpPort,
                pid,
                profile.kindId,
                initialTimeoutMs,
                [this, gen, nwFlavor, isNwjsCandidate, profile, cdpPort, pid, muteAudio, uiCfg](bool ok, const QString &err) {
                    if (gen != m_webCdpLaunchGen) return;
                    if (ok) {
                        if (nwFlavor == NwjsFlavor::SdkCandidate) {
                            NwjsPluginBridge::recordProbeResult(profile, NwjsFlavor::SdkConfirmed);
                        }
                        return;
                    }
                    if (!isNwjsCandidate) {
                        LogManager::instance().addLog(
                            t("⚠ Web CDP 桥接连接失败：%1", "⚠ Web CDP bridge attach failed: %1").arg(err));
                        activateWebCdpNativeSpeedFallback(pid, profile);
                        return;
                    }
                    // If background binary probe already confirmed this is a Normal build, skip relaunch & cache Normal
                    if (nwFlavor == NwjsFlavor::SdkCandidate
                        && NwjsPluginBridge::detectFlavor(profile) == NwjsFlavor::Normal) {
                        LogManager::instance().addLog(
                            t("ℹ 后台探测确认该游戏为 NW.js Normal 精简版，已记录缓存（下次启动直走免 CDP 插件桥接）",
                              "ℹ Background probe confirmed NW.js Normal build; cached for zero-CDP plugin bridge on next launch"));
                        activateWebCdpNativeSpeedFallback(pid, profile);
                        return;
                    }
                    // Legacy NW.js SDK fallback: patch package.json chromium-args with rollback backup & relaunch
                    QString backupPath;
                    QString patchErr;
                    if (!WebCdpBridge::patchPackageJsonChromiumArgs(profile.gameDir, cdpPort, &backupPath, &patchErr, muteAudio)) {
                        LogManager::instance().addLog(
                            t("⚠ NW.js package.json 回退修补失败：%1", "⚠ Legacy NW.js package.json fallback failed: %1").arg(patchErr));
                        activateWebCdpNativeSpeedFallback(pid, profile);
                        return;
                    }
                    m_webCdpPatchedGameDir = profile.gameDir;
                    m_webCdpPatchedBackup = backupPath;

                    // Terminate the first NW.js instance and wait for exit BEFORE relaunching
                    // so Chromium's SingletonLock is released cleanly.
                    if (pid > 0) {
                        HANDLE oldProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
                        if (oldProc) {
                            TerminateProcess(oldProc, 0);
                            WaitForSingleObject(oldProc, 2000);
                            CloseHandle(oldProc);
                        }
                    }

                    QProcess relaunch;
                    relaunch.setProgram(profile.targetPath);
                    QStringList relaunchArgs;
                    if (muteAudio) relaunchArgs << QStringLiteral("--mute-audio");
                    relaunch.setArguments(relaunchArgs);
                    relaunch.setWorkingDirectory(profile.gameDir);
                    QProcessEnvironment env2 = QProcessEnvironment::systemEnvironment();
                    deployment::applyProxyEnvironment(env2, uiCfg);
                    relaunch.setProcessEnvironment(env2);
                    relaunch.setStandardInputFile(QProcess::nullDevice());
                    relaunch.setStandardOutputFile(QProcess::nullDevice());
                    relaunch.setStandardErrorFile(QProcess::nullDevice());

                    qint64 newPid = 0;
                    if (!relaunch.startDetached(&newPid)) {
                        cleanupWebCdpSession();
                        return;
                    }
                    m_activeNonUnityPid = newPid;
                    if (m_launcher) m_launcher->updateNonUnityPid(newPid);
                    if (m_agentPage) m_agentPage->controller().setActiveEngineProfile(profile, newPid);
                    if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                        m_cheatCenter->openUniversalSession(profile, newPid, profile.supportsTranslation, false);
                        syncMToolStatusUi();
                    }
                    if (m_webCdpBridge) {
                        m_webCdpBridge->attachAsync(
                            cdpPort, newPid, profile.kindId, (nwFlavor == NwjsFlavor::SdkCandidate) ? 4000 : 15000,
                            [this, gen, nwFlavor, profile, newPid](bool ok2, const QString &err2) {
                                if (gen != m_webCdpLaunchGen) return;
                                if (ok2) {
                                    if (nwFlavor == NwjsFlavor::SdkCandidate) {
                                        NwjsPluginBridge::recordProbeResult(profile, NwjsFlavor::SdkConfirmed);
                                    }
                                    return;
                                }
                                if (nwFlavor == NwjsFlavor::SdkCandidate
                                    && NwjsPluginBridge::detectFlavor(profile) != NwjsFlavor::SdkConfirmed) {
                                    NwjsPluginBridge::recordProbeResult(profile, NwjsFlavor::Normal);
                                }
                                LogManager::instance().addLog(
                                    t("⚠ NW.js 二次 CDP 桥接连接失败：%1", "⚠ NW.js fallback Web CDP attach failed: %1").arg(err2));
                                activateWebCdpNativeSpeedFallback(newPid, profile);
                            });
                    }
                });
        }
        return true;
    }

    if (profile.family == engine::RuntimeFamily::RenPy) {
        const AppConfig uiCfg = getUiConfig();
        if (m_renPyBridge) {
            RenPyBridge::cleanupBridgeScript(profile.gameDir);
            const QString rpyPath = RenPyBridge::bridgeScriptPath(profile.gameDir);
            const QString rpycPath = RenPyBridge::compiledScriptPath(profile.gameDir);
            QString backupErr;
            if (!deployment::backupPaths(profile.gameDir, {rpyPath, rpycPath}, &backupErr)) {
                if (errZh) *errZh = QStringLiteral("登记 Ren'Py 桥接还原点失败：%1").arg(backupErr);
                if (errEn) *errEn = QStringLiteral("Failed to register Ren'Py bridge restore point: %1").arg(backupErr);
                return false;
            }
            RenPyBridge::recordPendingCleanup(profile.gameDir);
            QString deployErr;
            if (!m_renPyBridge->deployBridgeScript(profile.gameDir, &deployErr)) {
                RenPyBridge::cleanupBridgeScript(profile.gameDir);
                RenPyBridge::clearPendingCleanup(profile.gameDir);
                deployment::finishRestorePoint(profile.gameDir, QStringLiteral("Ren'Py 桥接"), QStringLiteral("Ren'Py bridge"));
                if (errZh) *errZh = QStringLiteral("部署 Ren'Py 桥接脚本失败：%1").arg(deployErr);
                if (errEn) *errEn = QStringLiteral("Failed to deploy Ren'Py bridge script: %1").arg(deployErr);
                return false;
            }
        }

        const QString sessionId = (m_launcher && !m_launcher->sessionId().isEmpty())
                                      ? m_launcher->sessionId()
                                      : QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString token = (m_launcher && !m_launcher->sessionToken().isEmpty())
                                  ? m_launcher->sessionToken()
                                  : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                     + QUuid::createUuid().toString(QUuid::WithoutBraces));
        const QString translationToken = (m_launcher && !m_launcher->translationToken().isEmpty())
                                             ? m_launcher->translationToken()
                                             : (QUuid::createUuid().toString(QUuid::WithoutBraces)
                                                + QUuid::createUuid().toString(QUuid::WithoutBraces));
        const QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                                   + QStringLiteral("/runtime");
        QDir().mkpath(runtimeDir);
        const QString handshakePath = runtimeDir + QStringLiteral("/renpy_%1.json").arg(sessionId);
        QFile::remove(handshakePath);

        m_renPyGameDir = profile.gameDir;
        m_renPyHandshakePath = handshakePath;
        m_renPyTranslationSessionId = sessionId;

        // 会话注册由 GameLauncherWidget::trackPlayingSession() 统一触发（单一 owner，不重复登记）
        const bool effectiveTranslation = translationEnabled && uiCfg.translation_enabled;

        QProcess process;
        process.setProgram(profile.targetPath);
        process.setWorkingDirectory(profile.gameDir);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        deployment::applyProxyEnvironment(env, uiCfg);
        env.insert(QStringLiteral("ANONGAMETOOLS_SESSION_ID"), sessionId);
        env.insert(QStringLiteral("ANONGAMETOOLS_TOKEN"), token);
        env.insert(QStringLiteral("ANONGAMETOOLS_HANDSHAKE"), QDir::toNativeSeparators(handshakePath));
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_URL"),
                   QStringLiteral("http://127.0.0.1:%1/batch").arg(uiCfg.port));
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_SESSION"), sessionId);
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_TOKEN"), translationToken);
        env.insert(QStringLiteral("ANONGAMETOOLS_TRANSLATION_ENABLED"), effectiveTranslation ? QStringLiteral("1") : QStringLiteral("0"));
        env.insert(QStringLiteral("ANONGAMETOOLS_DEMOSAIC_ENABLED"), demosaicEnabled ? QStringLiteral("1") : QStringLiteral("0"));
        if (muteAudio) {
            env.insert(QStringLiteral("SDL_AUDIODRIVER"), QStringLiteral("dummy"));
        }
        process.setProcessEnvironment(env);
        process.setStandardInputFile(QProcess::nullDevice());
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());

        qint64 pid = 0;
        if (!process.startDetached(&pid)) {
            cleanupRenPySession();
            if (errZh) *errZh = QStringLiteral("Ren'Py 游戏启动失败（无法执行 %1）").arg(profile.targetPath);
            if (errEn) *errEn = QStringLiteral("Ren'Py game failed to start (could not run %1)").arg(profile.targetPath);
            return false;
        }
        if (pidOut) *pidOut = pid;
        if (m_renPyBridge) {
            m_renPyBridge->startHandshakePolling(handshakePath, sessionId, token, 20000);
        }
        return true;
    }

    const AppConfig uiCfg = getUiConfig();
    const bool effectiveTranslation = translationEnabled && uiCfg.translation_enabled;
    const QString sessionId = (m_launcher && !m_launcher->sessionId().isEmpty())
                                  ? m_launcher->sessionId()
                                  : QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString translationToken = m_launcher ? m_launcher->translationToken() : QString();

    // Unreal Engine pre-launch cooperative UE4SS Lua mounting (strictly non-destructive: never touches UE4SS.dll/user mods)
    if (profile.kind == engine::EngineKind::Unreal && !profile.hasAntiCheat
        && Ue4ssLiveBridge::hasExistingUe4ss(profile.gameDir)) {
        Ue4ssMountSession ueSession;
        QString ueErr;
        if (Ue4ssLiveBridge::mountSession(profile.gameDir, uiCfg.port, sessionId, translationToken,
                                          effectiveTranslation, profile.hasAntiCheat, ueSession, &ueErr)) {
            m_ue4ssSession = std::move(ueSession);
            m_ue4ssEnabled = effectiveTranslation;
            m_nativeTranslationSessionId = sessionId;
            LogManager::instance().addLog(t("✅ 已非侵入挂载 UE4SS 协作翻译 Mod（保留原有 UE4SS 与去码 Mod）",
                                            "✅ Cooperatively mounted UE4SS translation mod (existing UE4SS & user mods preserved)"));
        } else {
            LogManager::instance().addLog(t("⚠ UE4SS 协作翻译挂载失败（将回退原位文本钩子）：%1",
                                            "⚠ UE4SS cooperative mount failed (falling back to in-place text hook): %1")
                                              .arg(ueErr.toHtmlEscaped()));
        }
    }

    QProcess process;
    process.setProgram(profile.targetPath);
    process.setWorkingDirectory(profile.gameDir);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    deployment::applyProxyEnvironment(env, uiCfg);
    process.setProcessEnvironment(env);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    qint64 pid = 0;
    if (!process.startDetached(&pid)) {
        cleanupUe4ssSession();
        if (errZh) *errZh = QStringLiteral("游戏启动失败（无法执行 %1）").arg(profile.targetPath);
        if (errEn) *errEn = QStringLiteral("The game did not start (could not run %1)").arg(profile.targetPath);
        return false;
    }
    if (pidOut) *pidOut = pid;
    if (pid > 0 && profile.family == engine::RuntimeFamily::NativeMemory) {
        // Set active profile & PID before synchronous bridge attach so hooksReadyChanged logs cleanly
        m_activeEngineProfile = profile;
        m_activeNonUnityPid = pid;
    }
    if (profile.kind == engine::EngineKind::RpgMakerRuby && pid > 0) {
        m_rgssTranslationSessionId = sessionId;
        if (m_rgssBridge && !profile.hasAntiCheat && effectiveTranslation) {
            QPointer<MainWindow> self(this);
            m_rgssBridge->attachAsync(
                pid, profile.gameDir, uiCfg.port, sessionId,
                translationToken, true, profile.hasAntiCheat,
                [self](bool ok, const QString &rgssErr) {
                    if (!self || self->m_isClosing) return;
                    if (!ok) {
                        LogManager::instance().addLog(self->t("⚠ RGSS 实时翻译钩子挂载失败：%1",
                                                              "⚠ RGSS live translation hook attach failed: %1")
                                                          .arg(rgssErr.toHtmlEscaped()));
                    }
                });
        }
    } else if (profile.family == engine::RuntimeFamily::NativeMemory && pid > 0) {
        m_nativeTranslationSessionId = sessionId;
        m_nativeTranslationDesired = !profile.hasAntiCheat && effectiveTranslation;
        if (profile.kind == engine::EngineKind::Unreal) {
            const bool isShippingExe = GameLauncherWidget::isUnrealShippingExePath(profile.targetPath);
            if (!isShippingExe) {
                startUnrealShippingPidPolling(profile, pid, sessionId, translationToken,
                                              !m_ue4ssSession.has_value() && m_nativeTranslationDesired);
            } else if (!m_ue4ssSession.has_value() && m_nativeTranslationDesired) {
                attachNativeTextAndSyncUi(pid, sessionId, translationToken, true, profile.hasAntiCheat);
            }
        } else if (m_nativeTranslationDesired) {
            attachNativeTextAndSyncUi(pid, sessionId, translationToken, true, profile.hasAntiCheat);
        }
    }
    return true;
}
