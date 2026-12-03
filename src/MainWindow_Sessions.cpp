#include "MainWindow.h"
#include "MainWindowInternal.h"
#include "AgentPage.h"
#include "CheatCenterWindow.h"
#include "Deployment.h"
#include "GameDataIndex.h"
#include "GameLauncherWidget.h"
#include "GameSessionCoordinator.h"
#include "GlossaryStore.h"
#include "LogManager.h"
#include "MToolTranslationStore.h"
#include "NativeSpeedhack.h"
#include "NativeTextBridge.h"
#include "RenPyBridge.h"
#include "RgssLiveBridge.h"
#include "ShutdownDiagnostics.h"
#include "ThemeOverlays.h"
#include "WebCdpBridge.h"
#include "offline_workshop/OfflineWorkshopDialog.h"
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QPointer>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>

using namespace mainwindow_detail;

void MainWindow::wireSessionSignals()
{
    // 部署前自动落盘当前 UI 配置（并发数/批行数/字体等部署侧键由此进入 config.ini，
    // 同一份配置经 setLaunchConfig 显式交给 ensureXUAT 写入游戏 ini——旋钮改完直接点启动即生效）
    connect(m_launcher, &GameLauncherWidget::aboutToLaunch, this, [this](const QString &, bool xuat){
        const AppConfig uiCfg = getUiConfig();
        ConfigManager::saveConfig(uiCfg);
        m_launcher->setLaunchConfig(uiCfg);
        // 语言双写 + 术语表编译：写入游戏侧 ini（XUAT 请求构造用）；本次没勾 XUAT、不兼容的 BepInEx / 其它版本的 XUAT、或内置本地模型尚未就绪将被前置钩子中止时原样不动
        const bool localModelNotReady = xuat && uiCfg.translation_enabled
            && uiCfg.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) == 0
            && uiCfg.local_model_auto_start
            && m_localModel && !m_localModel->isRunning()
            && (m_localModel->state() == LocalModelServer::State::Downloading
                || m_localModel->state() == LocalModelServer::State::Stopping
                || !m_localModel->isReadyToStart(uiCfg));
        const QString gd = QFileInfo(m_launcher->gameExePath()).absolutePath();
        if (xuat && !localModelNotReady && !m_launcher->gameExePath().isEmpty() && deployment::bepinexInstall(gd) != deployment::Install::Incompatible
            && deployment::xuatInstall(gd) != deployment::Install::Incompatible) {
            QString lerr;
            deployment::ensureSmartXuatIni(gd, uiCfg, &lerr);
            deployment::setXuatIniValue(gd, "General", "FromLanguage", xuatLanguageCode(uiCfg.hijack_from_lang, false), &lerr);
            deployment::setXuatIniValue(gd, "General", "Language", xuatLanguageCode(uiCfg.hijack_to_lang, true), &lerr);
            const QString gameKey = QFileInfo(m_launcher->gameExePath()).completeBaseName();
            // 种子表以下拉框实时值为准（未保存配置也能用最新选择）
            const QString seedKey = glossarySeedCombo ? glossarySeedCombo->currentData().toString() : QString();
            const auto seed = seedKey == "adult" ? glossarystore::SeedType::Adult
                            : seedKey == "standard" ? glossarystore::SeedType::Standard
                            : seedKey == "galgame" ? glossarystore::SeedType::Galgame
                            : glossarystore::SeedType::None;
            // 词典开关关=只留用户条目
            glossarystore::compileToXuat(seed, gd, &lerr, uiCfg.enable_dictionary, uiCfg.dictionary_path);
            // 同步 MTool 词典到 XUAT _MToolImportedTranslations.txt（无词典或清空时自动移除旧同步文件，带 backupPaths 还原点）
            if (m_mtoolStore) {
                std::shared_ptr<const MToolDictionary> dictToSync = m_activeMToolDict;
                if ((!dictToSync || dictToSync->size() == 0) && !m_mtoolStore->gameImportFiles(gd).isEmpty()) {
                    const MToolLoadResult loaded = MToolTranslationStore::loadFiles(
                        m_mtoolStore->gameImportFiles(gd), m_mtoolStore->recordingJournalPath(gd));
                    dictToSync = loaded.dictionary;
                }
                QString mtoolErr;
                if (!MToolTranslationStore::syncToXuatTranslationFile(
                        gd, xuatLanguageCode(uiCfg.hijack_to_lang, true), dictToSync, &mtoolErr)
                    && !mtoolErr.isEmpty()) {
                    LogManager::instance().addLog(t("⚠ 同步 MTool 词典到 XUAT 失败：%1",
                                                    "⚠ Failed to sync MTool dictionary to XUAT: %1")
                                                      .arg(mtoolErr.toHtmlEscaped()));
                }
            }
        }
    });

    // 开游戏前内置本地模型兜底自动拉起（仅在 xuat && translation_enabled 时由 GameLauncherWidget 调用）
    m_launcher->setBeforeLaunchHook([self = QPointer<MainWindow>(this)](const AppConfig &launchConfig, QString *errZh, QString *errEn,
                                           const GameLauncherWidget::BeforeLaunchProgress &progress) -> bool {
        if (!self || self->m_isClosing)
            return false;
        if (launchConfig.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) != 0
            || !launchConfig.local_model_auto_start) {
            return true;
        }
        if (!self->m_localModel)
            return false;
        if (self->m_localModel->isRunning())
            return true;
        if (self->m_localModel->state() == LocalModelServer::State::Downloading) {
            if (errZh)
                *errZh = QStringLiteral("本地模型正在下载中，请等待完成或取消后再启动游戏");
            if (errEn)
                *errEn = QStringLiteral("Local model is currently downloading; wait for it to finish or cancel before launching.");
            return false;
        }
        if (self->m_localModel->state() == LocalModelServer::State::Stopping) {
            if (errZh)
                *errZh = QStringLiteral("本地模型正在停止中，请稍候再试");
            if (errEn)
                *errEn = QStringLiteral("Local model is stopping; please try again in a moment.");
            return false;
        }
        if (!self->m_localModel->isReadyToStart(launchConfig)) {
            if (errZh)
                *errZh = QStringLiteral("本地模型尚未下载或未就绪，请先到「设置 → 翻译」下载模型或将 .gguf 放入 models 目录");
            if (errEn)
                *errEn = QStringLiteral("Local model is not downloaded or ready yet; download a preset in Settings -> Translation or place a .gguf into models/ first.");
            return false;
        }
        if (progress)
            progress(QStringLiteral("正在启动本地翻译模型…"), QStringLiteral("Starting local translation model…"));
        if (!self || self->m_isClosing || !self->m_localModel)
            return false;
        if (self->m_localModel->state() != LocalModelServer::State::Starting)
            self->m_localModel->startOnly(launchConfig);
        if (!self || self->m_isClosing || !self->m_localModel)
            return false;
        if (!self->m_localModel->waitForReady()) {
            if (!self || self->m_isClosing || !self->m_localModel)
                return false;
            const QString zh = self->m_localModel->lastErrorZh();
            const QString en = self->m_localModel->lastErrorEn();
            if (errZh)
                *errZh = zh.isEmpty() ? QStringLiteral("本地模型启动失败") : zh;
            if (errEn)
                *errEn = en.isEmpty() ? QStringLiteral("Local model failed to start.") : en;
            return false;
        }
        if (!self || self->m_isClosing)
            return false;
        return true;
    });

    // 启动页 MTool JSON 快捷导入 / 清空 / 离线翻译工坊
    connect(m_launcher, &GameLauncherWidget::mtoolImportRequested, this, &MainWindow::handleMToolImport);
    connect(m_launcher, &GameLauncherWidget::mtoolClearRequested, this, &MainWindow::handleMToolClear);
    connect(m_launcher, &GameLauncherWidget::offlineWorkshopRequested, this, &MainWindow::handleOpenOfflineWorkshop);

    // 服务生命周期：游戏注入成功 → 自动启动翻译服务；游戏退出 → 自动停止
    connect(m_launcher, &GameLauncherWidget::bridgeSessionReady, this, [this](const GameSession &session){
        CheatCenterWindow *cc = ensureCheatCenter();
        const QString gameDir = QFileInfo(m_launcher->gameExePath()).absolutePath();
        cc->setGameDirectory(gameDir);
        cc->updateLanguage(m_currentLang);
        cc->openSession(session);
        cc->setTranslationPreference(m_launchTranslation, m_launchXuat); // 本次启动的实际值；没启用 XUAT → 本会话开关停用
        syncMToolStatusUi();
        syncGameDataStatusUi();
        m_launchStack->setCurrentWidget(cc);
        if (m_agentPage) m_agentPage->controller().setActiveEngineProfile(m_launcher->engineProfile(), session.pid);
    });
    connect(m_launcher, &GameLauncherWidget::controlSessionDetached, this, [this] {
        if (m_nativeSpeedhack) m_nativeSpeedhack->detach(0);
        if (m_mtoolStore) m_mtoolStore->flushRecordingSync();
        m_activeNonUnityPid = 0;
        restoreNonUnitySpeedSync();
        cleanupWebCdpSession();
        cleanupRenPySession();
        cleanupRgssSession();
        cleanupUe4ssSession();
        cleanupNativeTextSession();
        setSpeedHotkeys(false);
        if (m_agentPage) {
            m_agentPage->controller().setActiveEngineProfile(engine::EngineProfile{}, 0);
            m_agentPage->unbindGame();
        }
        if (m_cheatCenter) m_cheatCenter->closeSession("game-selection-changed");
        m_launchStack->setCurrentWidget(m_launcherScroll);
    });
    connect(m_launcher, &GameLauncherWidget::translationSessionStarted, this, [this](const QString &id, qint64, bool enabled, bool xuat) {
        m_launchTranslation = enabled; m_launchXuat = xuat;
        if (m_nativeTranslationSessionId.isEmpty() && !id.isEmpty()) {
            m_nativeTranslationSessionId = id;
        }
        m_sessions->translationSessionStarted(id, m_launcher->translationToken(), enabled);
    });
    connect(m_launcher, &GameLauncherWidget::gameSessionEnded, this, [this](const QString &id, qint64 pid) {
        const bool isActiveNativeSession =
            (pid > 0 && pid == m_activeNonUnityPid)
            || (!m_nativeTranslationSessionId.isEmpty() && m_nativeTranslationSessionId == id);
        if (m_nativeSpeedhack) {
            if (pid > 0) m_nativeSpeedhack->detach(pid);
            if (isActiveNativeSession) m_nativeSpeedhack->detach(0);
        }
        if (m_rgssBridge && pid > 0) m_rgssBridge->detachAsync(pid);
        if (m_nativeTextBridge) {
            if (pid > 0) m_nativeTextBridge->detachAsync(pid);
            if (isActiveNativeSession) m_nativeTextBridge->detachAsync(0);
        }
        if (m_ue4ssSession && m_ue4ssSession->sessionId == id) cleanupUe4ssSession();
        if (!m_nativeTranslationSessionId.isEmpty() && m_nativeTranslationSessionId == id) {
            m_nativeTranslationSessionId.clear();
            m_nativeTranslationDesired = false;
        }
        m_sessions->gameSessionEnded(id);
    });
    connect(m_launcher, &GameLauncherWidget::nonUnityPidRedirected, this, [this](qint64, qint64 newPid) {
        applyResolvedUnrealPid(newPid, m_activeEngineProfile);
    });
    connect(m_launcher, &GameLauncherWidget::engineDetected, this, [this](const engine::EngineProfile &profile) {
        m_activeEngineProfile = profile;
        if (profile.isValid() && !profile.gameDir.isEmpty()) {
            const QString normNew = MToolTranslationStore::normalizeGameDir(profile.gameDir);
            const QString normOld = MToolTranslationStore::normalizeGameDir(m_mtoolGameDir);
            if (normNew.compare(normOld, Qt::CaseInsensitive) != 0) {
                m_mtoolGameDir = profile.gameDir;
                m_activeMToolDict.reset();
                m_mtoolEntryCount = 0;
                if (server) server->setMToolDictionary(nullptr);
                if (m_mtoolStore) {
                    m_mtoolStore->setActiveGame(profile.gameDir, nullptr, m_mtoolStore->isRecordingEnabled(profile.gameDir));
                    m_mtoolStore->loadForGameAsync(profile.gameDir);
                }
            }
            syncMToolStatusUi();
            const QString keyNew = gameDataKeyForProfile(profile);
            if (keyNew.compare(m_gameDataTargetKey, Qt::CaseInsensitive) != 0) {
                m_gameDataTargetKey = keyNew;
                m_activeGameDatabase.reset();
                if (m_agentPage) m_agentPage->controller().setGameDatabase(nullptr);
                if (m_gameDataIndex) {
                    if (gamedata::GameDataIndex::isEngineSupported(profile)) {
                        m_gameDataInFlightKey = keyNew;
                        m_gameDataIndex->buildAsync(profile);
                    } else {
                        m_gameDataInFlightKey.clear();
                        m_gameDataIndex->clear();
                    }
                }
                syncGameDataStatusUi();
            }
            if (profile.family == engine::RuntimeFamily::WebCdp
                && NwjsPluginBridge::detectFlavor(profile) == NwjsFlavor::SdkCandidate) {
                NwjsPluginBridge::probeBinaryAsync(profile);
            }
        } else {
            m_mtoolGameDir.clear();
            m_activeMToolDict.reset();
            m_mtoolEntryCount = 0;
            if (server) server->setMToolDictionary(nullptr);
            if (m_mtoolStore) m_mtoolStore->setActiveGame(QString(), nullptr, false);
            syncMToolStatusUi();
            m_gameDataTargetKey.clear();
            m_gameDataInFlightKey.clear();
            m_activeGameDatabase.reset();
            if (m_gameDataIndex) m_gameDataIndex->clear();
            if (m_agentPage) m_agentPage->controller().setGameDatabase(nullptr);
            syncGameDataStatusUi();
        }
    });
    m_launcher->setNonUnityLaunchHandler([this](const engine::EngineProfile &profile,
                                                bool translationEnabled,
                                                bool demosaicEnabled,
                                                qint64 *pidOut,
                                                QString *errZh,
                                                QString *errEn) {
        return launchNonUnityGame(profile, translationEnabled, demosaicEnabled, pidOut, errZh, errEn);
    });
    connect(m_launcher, &GameLauncherWidget::nonUnityGameLaunched, this, [this](const engine::EngineProfile &profile, qint64 pid) {
        m_activeEngineProfile = profile;
        m_activeNonUnityPid = pid;
        if (m_agentPage) {
            m_agentPage->controller().setActiveEngineProfile(profile, pid);
        }
        CheatCenterWindow *cc = ensureCheatCenter();
        cc->setGameDirectory(profile.gameDir);
        cc->updateLanguage(m_currentLang);
        const bool ue4ssReady = (profile.kind == engine::EngineKind::Unreal
                                 && m_ue4ssSession.has_value()
                                 && m_ue4ssSession->isMounted());
        const bool rgssReady = (profile.kind == engine::EngineKind::RpgMakerRuby
                                && m_rgssBridge && m_rgssBridge->isHooksReady());
        const bool nativeTextReady = (profile.family == engine::RuntimeFamily::NativeMemory
                                      && profile.kind != engine::EngineKind::RpgMakerRuby
                                      && !ue4ssReady
                                      && m_nativeTextBridge && m_nativeTextBridge->isHooksReady());
        const bool bridgeAlreadyConnected =
            (profile.family == engine::RuntimeFamily::WebCdp && m_webCdpBridge && m_webCdpBridge->isConnected())
            || (profile.family == engine::RuntimeFamily::RenPy && m_renPyBridge && m_renPyBridge->isConnected())
            || rgssReady || ue4ssReady || nativeTextReady;
        cc->openUniversalSession(profile, pid, profile.supportsTranslation, bridgeAlreadyConnected);
        if (rgssReady) {
            cc->setNativeLiveHookKind(CheatCenterWindow::NativeLiveHookKind::Rgss);
        } else if (ue4ssReady) {
            cc->setNativeLiveHookKind(CheatCenterWindow::NativeLiveHookKind::Ue4ss);
        } else if (nativeTextReady) {
            cc->setNativeLiveHookKind(CheatCenterWindow::NativeLiveHookKind::NativeText);
        }
        if (profile.supportsTranslation) {
            bool translationOn = false;
            if (profile.family == engine::RuntimeFamily::NativeMemory) {
                if (profile.hasAntiCheat) {
                    translationOn = false;
                } else if (ue4ssReady) {
                    translationOn = m_ue4ssEnabled;
                } else if (profile.kind == engine::EngineKind::RpgMakerRuby) {
                    translationOn = m_launchTranslation && rgssReady;
                } else {
                    const bool pendingUnrealBootstrap =
                        (profile.kind == engine::EngineKind::Unreal
                         && !GameLauncherWidget::isUnrealShippingExePath(profile.targetPath)
                         && m_nativeTranslationDesired);
                    translationOn = m_launchTranslation && m_nativeTranslationDesired
                                    && (nativeTextReady || pendingUnrealBootstrap);
                }
                if (m_launchTranslation && !translationOn) {
                    const QString sid = !m_nativeTranslationSessionId.isEmpty()
                                            ? m_nativeTranslationSessionId
                                            : (m_launcher ? m_launcher->sessionId() : QString());
                    if (m_sessions && !sid.isEmpty()) {
                        m_sessions->translationPreferenceChanged(false, sid);
                        m_sessions->translationOffConfirmed(sid);
                    }
                }
            } else {
                translationOn = m_launchTranslation;
            }
            cc->setUniversalTranslationState(translationOn, bridgeAlreadyConnected);
        }
        syncMToolStatusUi();
        const QString launchGdKey = gameDataKeyForProfile(profile);
        if (m_gameDataIndex && gamedata::GameDataIndex::isEngineSupported(profile)
            && (!m_activeGameDatabase || m_gameDataTargetKey.compare(launchGdKey, Qt::CaseInsensitive) != 0)
            && m_gameDataInFlightKey.compare(launchGdKey, Qt::CaseInsensitive) != 0) {
            m_gameDataTargetKey = launchGdKey;
            m_gameDataInFlightKey = launchGdKey;
            m_activeGameDatabase.reset();
            m_gameDataIndex->buildAsync(profile);
        }
        syncGameDataStatusUi();
        m_launchStack->setCurrentWidget(cc);
        if (profile.family == engine::RuntimeFamily::NativeMemory && pid > 0) {
            LogManager::instance().addLog(t("原生内存模式：已启动 %1 (pid %2)，已自动切换至控制面板并支持按需 Speedhack 与 AnonAgent 内存修改",
                                            "Native memory mode: launched %1 (pid %2); switched to Control Panel with on-demand Speedhack and AnonAgent memory editing")
                                              .arg(profile.displayName)
                                              .arg(pid));
        }
    });
    connect(m_launcher, &GameLauncherWidget::gameLaunched, this, [this](){
        if (m_launcher->engineProfile().family == engine::RuntimeFamily::Unity) {
            setSpeedHotkeys(false);
            m_agentPage->unbindGame();
            if (m_cheatCenter) m_cheatCenter->closeSession("waiting-for-bridge-handshake");
            m_launchStack->setCurrentWidget(m_launcherScroll);
            LogManager::instance().addLog(m_currentLang == 1 ? "游戏运行中，控制连接后启动页切换为游戏控制台" : "Game running; the launch tab switches to the game console after the control handshake");
        }
    });
    connect(m_launcher, &GameLauncherWidget::gameFinished, this, [this](int){
        if (m_nativeSpeedhack) m_nativeSpeedhack->detach(0);
        if (m_mtoolStore) m_mtoolStore->flushRecordingSync();
        m_activeNonUnityPid = 0;
        cleanupWebCdpSession();
        cleanupRenPySession();
        cleanupRgssSession();
        cleanupUe4ssSession();
        cleanupNativeTextSession();
        setSpeedHotkeys(false);
        if (m_agentPage) {
            m_agentPage->controller().setActiveEngineProfile(engine::EngineProfile{}, 0);
            m_agentPage->unbindGame();
        }
        if (m_cheatCenter) m_cheatCenter->closeSession("game-exited");
        m_launchStack->setCurrentWidget(m_launcherScroll);
        shutdownDiagnostic("gameFinished UI callback enter");
        m_sessions->gameFinished();
        shutdownDiagnostic("gameFinished stopServer returned");
        LogManager::instance().addLog(m_currentLang == 1 ? "游戏已退出，正在停止翻译服务" : "Game exited, translation service stopping");
        shutdownDiagnostic("gameFinished UI callback exit");
    });
}

CheatCenterWindow *MainWindow::ensureCheatCenter()
{
    if (m_cheatCenter) return m_cheatCenter;
    m_cheatCenter = new CheatCenterWindow(m_launchStack);
    m_launchStack->addWidget(m_cheatCenter);
    // 能力到达 = 控制已连接：Agent 绑定本会话的客户端（Agent 页本身不随会话重建）
    connect(m_cheatCenter, &CheatCenterWindow::capabilitiesChanged, this, [this](const QJsonObject &capabilities) {
        m_agentPage->bindGame(m_cheatCenter->client(), capabilities);
    });
    connect(m_cheatCenter, &CheatCenterWindow::speedControlChanged, this, &MainWindow::setSpeedHotkeys);
    connect(m_sessions, &GameSessionCoordinator::translationSetReady, m_cheatCenter, [this](const QString &sessionId, bool enabled) {
        if (m_cheatCenter->client()->session().sessionId == sessionId) m_cheatCenter->sendTranslationSet(enabled);
    });
    connect(m_sessions, &GameSessionCoordinator::translationStartFailed, m_cheatCenter, [this](const QString &sessionId) {
        if (!m_cheatCenter) return;
        if (m_cheatCenter->client()->session().sessionId == sessionId) {
            m_cheatCenter->rejectTranslationOn();
            return;
        }
        if (!m_cheatCenter->isUniversalSession()) return;
        const bool matchesUniversal = !sessionId.isEmpty() && (
            (m_launcher && m_launcher->sessionId() == sessionId)
            || m_nativeTranslationSessionId == sessionId
            || m_rgssTranslationSessionId == sessionId
            || m_renPyTranslationSessionId == sessionId
            || (m_ue4ssSession.has_value() && m_ue4ssSession->sessionId == sessionId));
        if (!matchesUniversal) return;

        m_nativeTranslationDesired = false;
        if (m_nativeTextBridge && m_nativeTextBridge->isAttached()) {
            m_nativeTextBridge->setEnabled(false);
        }
        if (m_rgssBridge && m_rgssBridge->isAttached()) {
            m_rgssBridge->setEnabled(false);
        }
        if (m_ue4ssSession.has_value() && m_ue4ssSession->isMounted()) {
            Ue4ssLiveBridge::updateRuntimeEnabled(*m_ue4ssSession, false, nullptr);
            m_ue4ssEnabled = false;
        }
        if (m_webCdpBridge && m_webCdpBridge->isConnected()) {
            m_webCdpBridge->setTranslationEnabled(false);
        }
        if (m_renPyBridge && m_renPyBridge->isConnected()) {
            m_renPyBridge->request(QStringLiteral("POST"), QStringLiteral("/config/update"),
                                   QJsonObject{{QStringLiteral("translationEnabled"), false}}, {});
        }
        m_cheatCenter->setUniversalTranslationState(false, false);
        showToast(this, t("翻译服务启动失败，请检查端口", "The translation service didn't start; check the port"), true);
    });
    connect(m_cheatCenter, &CheatCenterWindow::translationOffConfirmed, m_sessions, &GameSessionCoordinator::translationOffConfirmed);
    connect(m_cheatCenter, &CheatCenterWindow::translationPreferenceChanged, this, [this](bool enabled, const QString &sessionId) {
        if (sessionId.isEmpty()) return;
        m_sessions->translationPreferenceChanged(enabled, sessionId);
        QTimer::singleShot(400, this, [this, sessionId] {
            if (const int draining = server->translationSessionState(sessionId).value("draining").toInt(); draining > 0)
                LogManager::instance().addLog(t("翻译：%1 个旧请求收尾中", "Translation: %1 old request(s) draining").arg(draining));
        });
    });
    // 全阵营统一控制接线
    connect(m_cheatCenter, &CheatCenterWindow::universalSpeedRequested, this, [this](double multiplier) {
        applyUniversalSpeed(multiplier);
    });
    connect(m_cheatCenter, &CheatCenterWindow::universalTranslationToggled, this, &MainWindow::applyUniversalTranslation);
    connect(m_cheatCenter, &CheatCenterWindow::mtoolImportRequested, this, &MainWindow::handleMToolImport);
    connect(m_cheatCenter, &CheatCenterWindow::mtoolRecordingToggled, this, &MainWindow::handleMToolRecordingToggled);
    connect(m_cheatCenter, &CheatCenterWindow::mtoolExportRequested, this, &MainWindow::handleMToolExport);
    connect(m_cheatCenter, &CheatCenterWindow::mtoolClearRequested, this, &MainWindow::handleMToolClear);
    connect(m_cheatCenter, &CheatCenterWindow::offlineWorkshopRequested, this, &MainWindow::handleOpenOfflineWorkshop);
    connect(m_cheatCenter, &CheatCenterWindow::openAgentRequested, this, [this](const QString &prompt) {
        if (!m_tabs || !m_agentPage) return;
        m_tabs->setCurrentWidget(m_agentPage);
        if (!prompt.isEmpty()) m_agentPage->prefillPrompt(prompt);
    });
    connect(m_cheatCenter, &CheatCenterWindow::rpgGoldChangeRequested, this, [this](qint64 gold) {
        if (!m_webCdpBridge || !m_webCdpBridge->isConnected()) {
            showToast(this, t("Web CDP 桥接尚未连接", "Web CDP bridge is not connected yet"), true);
            return;
        }
        m_webCdpBridge->request(QStringLiteral("cheats.apply"),
                                QJsonObject{{QStringLiteral("gold"), gold}},
                                [this, gold](const QJsonObject &resp) {
                                    if (resp.value(QStringLiteral("ok")).toBool()) {
                                        showToast(this, t("已设置金币为 %1", "Gold set to %1").arg(gold), false);
                                    } else {
                                        showToast(this, t("设置金币失败", "Failed to set gold"), true);
                                    }
                                });
    });
    connect(m_cheatCenter, &CheatCenterWindow::rpgNoclipToggled, this, [this](bool enabled) {
        if (!m_webCdpBridge || !m_webCdpBridge->isConnected()) return;
        m_webCdpBridge->request(QStringLiteral("cheats.apply"),
                                QJsonObject{{QStringLiteral("noclip"), enabled}},
                                {});
    });
    return m_cheatCenter;
}

void MainWindow::syncMToolStatusUi()
{
    const QString gd = !m_mtoolGameDir.isEmpty()
        ? m_mtoolGameDir
        : (!m_launcher->gameExePath().isEmpty() ? QFileInfo(m_launcher->gameExePath()).absolutePath() : QString());
    const int fileCount = (m_mtoolStore && !gd.isEmpty()) ? m_mtoolStore->gameImportFiles(gd).size() : 0;
    const bool recording = (m_mtoolStore && !gd.isEmpty()) ? m_mtoolStore->isRecordingEnabled(gd) : false;
    const quint64 recorded = m_mtoolStore ? m_mtoolStore->recordedCount() : 0;
    if (m_launcher) m_launcher->setMToolStatus(fileCount, m_mtoolEntryCount);
    if (m_cheatCenter) m_cheatCenter->setMToolStatus(fileCount, m_mtoolEntryCount, recorded, recording);
}

void MainWindow::syncGameDataStatusUi()
{
    if (!m_cheatCenter) return;
    if (m_activeGameDatabase) {
        m_cheatCenter->setGameDataSummary(m_activeGameDatabase->compactSummaryText(m_currentLang));
    } else {
        m_cheatCenter->setGameDataSummary(QString());
    }
}

void MainWindow::handleMToolImport(const QString &gameDir)
{
    const QString gd = !gameDir.isEmpty()
        ? gameDir
        : (!m_mtoolGameDir.isEmpty() ? m_mtoolGameDir
           : (!m_launcher->gameExePath().isEmpty() ? QFileInfo(m_launcher->gameExePath()).absolutePath() : QString()));
    if (gd.isEmpty() || !m_mtoolStore) {
        showToast(this, t("请先选择一个游戏后再导入 MTool JSON", "Pick a game before importing MTool JSON"), true);
        return;
    }
    const QStringList files = QFileDialog::getOpenFileNames(
        this,
        t("导入 MTool 翻译 JSON（支持多选）", "Import MTool translation JSON (multi-select)"),
        gd,
        t("MTool JSON (*.json);;所有文件 (*)", "MTool JSON (*.json);;All files (*)"));
    if (files.isEmpty()) return;

    QStringList merged = m_mtoolStore->gameImportFiles(gd);
    for (const QString &f : files) {
        if (!merged.contains(f, Qt::CaseInsensitive)) merged.append(f);
    }
    QString err;
    if (!m_mtoolStore->setGameImportFiles(gd, merged, &err)) {
        showToast(this, t("保存 MTool 导入列表失败：%1", "Failed to save MTool import list: %1").arg(err), true);
        return;
    }
    m_mtoolGameDir = gd;
    syncMToolStatusUi();
    m_mtoolStore->loadForGameAsync(gd);
    LogManager::instance().addLog(t("正在后台加载 %1 个 MTool JSON 文件…", "Loading %1 MTool JSON file(s) in background…").arg(merged.size()));
}

void MainWindow::handleMToolClear(const QString &gameDir)
{
    const QString gd = !gameDir.isEmpty() ? gameDir : m_mtoolGameDir;
    if (gd.isEmpty() || !m_mtoolStore) return;
    m_mtoolStore->clearGameImportFiles(gd);
    m_activeMToolDict.reset();
    m_mtoolEntryCount = 0;
    if (server) server->setMToolDictionary(nullptr);
    syncMToolStatusUi();
    showToast(this, t("已清空当前游戏的 MTool JSON 词典", "Cleared MTool JSON dictionary for this game"), false);
}

void MainWindow::handleMToolExport(const QString &gameDir)
{
    const QString gd = !gameDir.isEmpty() ? gameDir : m_mtoolGameDir;
    if (gd.isEmpty() || !m_mtoolStore) return;
    const QString defaultDest = QDir(gd).filePath(QStringLiteral("ManualTransFile.json"));
    const QString dest = QFileDialog::getSaveFileName(
        this,
        t("导出合并后的 MTool JSON", "Export merged MTool JSON"),
        defaultDest,
        t("MTool JSON (*.json);;所有文件 (*)", "MTool JSON (*.json);;All files (*)"));
    if (dest.isEmpty()) return;

    QString err;
    int count = 0;
    if (m_mtoolStore->exportMergedJson(gd, dest, &err, &count)) {
        showToast(this, t("已导出 %1 条译文到 %2", "Exported %1 entries to %2").arg(count).arg(QFileInfo(dest).fileName()), false);
        LogManager::instance().addLog(t("✅ 已导出 MTool JSON（%1 条）：%2", "✅ Exported MTool JSON (%1 entries): %2").arg(count).arg(dest.toHtmlEscaped()));
    } else {
        showToast(this, t("导出失败：%1", "Export failed: %1").arg(err), true);
    }
}

void MainWindow::handleMToolRecordingToggled(const QString &gameDir, bool enabled)
{
    const QString gd = !gameDir.isEmpty() ? gameDir : m_mtoolGameDir;
    if (gd.isEmpty() || !m_mtoolStore) return;
    m_mtoolStore->setRecordingEnabled(gd, enabled);
    if (enabled && !m_activeMToolDict) {
        m_activeMToolDict = std::make_shared<MToolDictionary>();
        if (server) server->setMToolDictionary(m_activeMToolDict);
    }
    m_mtoolStore->setActiveGame(gd, m_activeMToolDict, enabled);
    syncMToolStatusUi();
    LogManager::instance().addLog(enabled
        ? t("已开启 MTool JSON 实时录制（O(1) 增量写入，不阻塞游戏）", "Enabled live MTool JSON recording (O(1) append-only, zero game overhead)")
        : t("已暂停 MTool JSON 实时录制", "Paused live MTool JSON recording"));
}

void MainWindow::handleOpenOfflineWorkshop(const engine::EngineProfile &profile)
{
    const bool hasGame = profile.isValid() && !profile.gameDir.isEmpty();
    const QString targetGameDir = hasGame ? profile.gameDir : QString();
    const bool running = (hasGame && m_launcher) ? m_launcher->isGameDirRunning(targetGameDir) : false;
    workshop::OfflineWorkshopDialog dlg(
        hasGame ? profile : engine::EngineProfile{},
        getUiConfig(),
        hasGame ? m_activeMToolDict : nullptr,
        running,
        m_currentLang,
        this,
        m_localVlmModel);
    if (m_localModel)
        dlg.setLocalModelApiKeyProvider(m_localModel->apiKeyProvider());
    if (hasGame && m_launcher) {
        auto syncRunning = [this, &dlg, targetGameDir]() {
            dlg.setGameRunning(m_launcher->isGameDirRunning(targetGameDir));
        };
        connect(m_launcher, &GameLauncherWidget::gameLaunched, &dlg, syncRunning);
        connect(m_launcher, &GameLauncherWidget::nonUnityGameLaunched, &dlg,
                [syncRunning](const engine::EngineProfile &, qint64) { syncRunning(); });
        connect(m_launcher, &GameLauncherWidget::gameSessionEnded, &dlg,
                [syncRunning](const QString &, qint64) { syncRunning(); });
        connect(m_launcher, &GameLauncherWidget::gameFinished, &dlg,
                [syncRunning](int) { syncRunning(); });
    }
    if (hasGame) {
        dlg.setImportToLiveCallback([this, gd = targetGameDir](const QString &jsonPath, QString *errOut) -> bool {
            if (!m_mtoolStore) {
                if (errOut) *errOut = QStringLiteral("MToolTranslationStore unavailable");
                return false;
            }
            QStringList merged = m_mtoolStore->gameImportFiles(gd);
            if (!merged.contains(jsonPath, Qt::CaseInsensitive)) merged.append(jsonPath);
            if (!m_mtoolStore->setGameImportFiles(gd, merged, errOut)) return false;
            m_mtoolGameDir = gd;
            syncMToolStatusUi();
            m_mtoolStore->loadForGameAsync(gd);
            return true;
        });
    }
    connect(&dlg, &workshop::OfflineWorkshopDialog::gameFilesModified, this, [this, hasGame](const QString &) {
        if (hasGame && m_launcher) m_launcher->updateDeployStatus();
    });
    dlg.exec();
}
