#include "app_ui/MainWindow.h"
#include "app_ui/SettingsPage.h"
#include "detail/MainWindowInternal.h"
#include "app_ui/AgentPage.h"
#include "app_ui/CheatCenterWindow.h"
#include "deployment/Deployment.h"
#include "gamedata/GameDataIndex.h"
#include "app_ui/GameLauncherWidget.h"
#include "session/GameSessionCoordinator.h"
#include "session/SessionOrchestrator.h"
#include "llm/GlossaryStore.h"
#include "foundation/LogManager.h"
#include "mtool/MToolTranslationStore.h"
#include "foundation/ShutdownDiagnostics.h"
#include "ui_kit/ThemeOverlays.h"
#include "app_ui/OfflineWorkshopDialog.h"
#include <memory>
#include <utility>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QPointer>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>

using namespace mainwindow_detail;

void MainWindow::wireDataStoreSignals()
{
    connect(m_gameDataIndex, &gamedata::GameDataIndex::indexReady, this,
            [this](const QString &, std::shared_ptr<const gamedata::GameDatabase> db) {
                if (m_isClosing || m_gameDataTargetKey.isEmpty() || !db) return;
                const QString readyKey = gameDataKeyForDb(*db);
                if (readyKey.compare(m_gameDataTargetKey, Qt::CaseInsensitive) != 0) return;
                m_gameDataInFlightKey.clear();
                m_activeGameDatabase = db;
                if (m_agentPage) m_agentPage->controller().setGameDatabase(db);
                syncGameDataStatusUi();
                if (db->hasData()) {
                    LogManager::instance().addLog(QStringLiteral("📚 ") + db->compactSummaryText(m_currentLang).toHtmlEscaped());
                } else if (!db->warnings.isEmpty()) {
                    LogManager::instance().addLog(QStringLiteral("⚠ ") + db->warnings.first().toHtmlEscaped());
                }
            });
    server->setTranslationRecorder([store = m_mtoolStore](const std::string &src, const std::string &dst) {
        if (store) store->recordTranslationUtf8(src, dst);
    });
    connect(m_mtoolStore, &MToolTranslationStore::recordedCountChanged, this, [this](quint64) {
        syncMToolStatusUi();
    });
    connect(m_mtoolStore, &MToolTranslationStore::dictionaryReady, this,
            [this](const QString &gameDir, std::shared_ptr<MToolDictionary> dict, quint64 entryCount, const QString &error) {
                if (m_mtoolGameDir.isEmpty()) return;
                const QString normReady = MToolTranslationStore::normalizeGameDir(gameDir);
                const QString normCur = MToolTranslationStore::normalizeGameDir(m_mtoolGameDir);
                if (normReady.compare(normCur, Qt::CaseInsensitive) != 0) return;
                m_mtoolGameDir = gameDir;
                m_activeMToolDict = dict;
                m_mtoolEntryCount = entryCount;
                if (server) server->setMToolDictionary(dict);
                if (m_mtoolStore) {
                    m_mtoolStore->setActiveGame(gameDir, dict, m_mtoolStore->isRecordingEnabled(gameDir));
                }
                syncMToolStatusUi();
                if (!error.isEmpty()) {
                    LogManager::instance().addLog(t("⚠ MTool JSON 加载提示：%1", "⚠ MTool JSON notice: %1").arg(error.toHtmlEscaped()));
                } else if (entryCount > 0) {
                    LogManager::instance().addLog(t("✅ MTool JSON 已就绪：%1 条词条（0ms 拦截已激活）",
                                                    "✅ MTool JSON ready: %1 entries (0ms interception active)")
                                                      .arg(entryCount));
                }
            });
}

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
            auto *seedCombo = m_settingsPage ? m_settingsPage->glossarySeedCombo() : nullptr;
            const QString seedKey = seedCombo ? seedCombo->currentData().toString() : QString();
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

    // 开游戏前内置本地模型兜底自动拉起（非阻塞异步等待；仅在 xuat && translation_enabled 时由 GameLauncherWidget 调用）
    m_launcher->setBeforeLaunchHook(
        [self = QPointer<MainWindow>(this)](const AppConfig &launchConfig,
                                            const GameLauncherWidget::BeforeLaunchProgress &progress,
                                            GameLauncherWidget::BeforeLaunchDone done) {
            auto finish = [done = std::move(done), settled = std::make_shared<bool>(false)](
                              bool ok, const QString &zh = {}, const QString &en = {}) mutable {
                if (*settled) return;
                *settled = true;
                if (done) done(ok, zh, en);
            };
            if (!self || self->m_isClosing) {
                finish(false);
                return;
            }
            if (launchConfig.translation_source.trimmed().compare(QStringLiteral("local"), Qt::CaseInsensitive) != 0
                || !launchConfig.local_model_auto_start) {
                finish(true);
                return;
            }
            if (!self->m_localModel) {
                finish(false);
                return;
            }
            if (self->m_localModel->isRunning()) {
                finish(true);
                return;
            }
            if (self->m_localModel->state() == LocalModelServer::State::Downloading) {
                finish(false,
                       QStringLiteral("本地模型正在下载中，请等待完成或取消后再启动游戏"),
                       QStringLiteral("Local model is currently downloading; wait for it to finish or cancel before launching."));
                return;
            }
            if (self->m_localModel->state() == LocalModelServer::State::Stopping) {
                finish(false,
                       QStringLiteral("本地模型正在停止中，请稍候再试"),
                       QStringLiteral("Local model is stopping; please try again in a moment."));
                return;
            }
            if (!self->m_localModel->isReadyToStart(launchConfig)) {
                finish(false,
                       QStringLiteral("本地模型尚未下载或未就绪，请先到「设置 → 翻译」下载模型或将 .gguf 放入 models 目录"),
                       QStringLiteral("Local model is not downloaded or ready yet; download a preset in Settings -> Translation or place a .gguf into models/ first."));
                return;
            }
            if (progress) {
                progress(QStringLiteral("正在启动本地翻译模型…"), QStringLiteral("Starting local translation model…"));
            }
            if (!self || self->m_isClosing || !self->m_localModel) {
                finish(false);
                return;
            }

            // Connect stateChanged + 125s non-blocking QTimer BEFORE startOnly() so synchronous Running/Error transitions are never missed.
            auto *timer = new QTimer(self.data());
            timer->setSingleShot(true);
            auto stateConn = std::make_shared<QMetaObject::Connection>();
            auto finishShared = std::make_shared<decltype(finish)>(std::move(finish));
            auto cleanup = [timerPtr = QPointer<QTimer>(timer), stateConn]() {
                if (stateConn && *stateConn) {
                    QObject::disconnect(*stateConn);
                    *stateConn = {};
                }
                if (timerPtr) {
                    timerPtr->stop();
                    timerPtr->deleteLater();
                }
            };

            *stateConn = connect(
                self->m_localModel, &LocalModelServer::stateChanged, self.data(),
                [self, cleanup, finishShared](LocalModelServer::State nextState,
                                              const QString &detailZh,
                                              const QString &detailEn) {
                    if (!self || self->m_isClosing) {
                        cleanup();
                        (*finishShared)(false, {}, {});
                        return;
                    }
                    if (nextState == LocalModelServer::State::Running) {
                        cleanup();
                        (*finishShared)(true, {}, {});
                        return;
                    }
                    if (nextState == LocalModelServer::State::Error || nextState == LocalModelServer::State::Stopped) {
                        const QString zh = !detailZh.isEmpty()
                                               ? detailZh
                                               : (self->m_localModel ? self->m_localModel->lastErrorZh() : QString());
                        const QString en = !detailEn.isEmpty()
                                               ? detailEn
                                               : (self->m_localModel ? self->m_localModel->lastErrorEn() : QString());
                        cleanup();
                        (*finishShared)(false,
                                        zh.isEmpty() ? QStringLiteral("本地模型启动失败") : zh,
                                        en.isEmpty() ? QStringLiteral("Local model failed to start.") : en);
                    }
                });

            connect(timer, &QTimer::timeout, self.data(), [self, cleanup, finishShared]() {
                cleanup();
                if (!self || self->m_isClosing) {
                    (*finishShared)(false, {}, {});
                    return;
                }
                (*finishShared)(false,
                                QStringLiteral("本地模型启动超时（125 秒）"),
                                QStringLiteral("Local model startup timed out (125s)."));
            });

            if (self->m_localModel->state() != LocalModelServer::State::Starting) {
                self->m_localModel->startOnly(launchConfig);
            }
            if (!self || self->m_isClosing || !self->m_localModel) {
                cleanup();
                (*finishShared)(false, {}, {});
                return;
            }
            if (self->m_localModel->isRunning()) {
                cleanup();
                (*finishShared)(true, {}, {});
                return;
            }
            if (self->m_localModel->state() == LocalModelServer::State::Starting) {
                if (timer) timer->start(125000);
                return;
            }
            // Entered Error/Stopped synchronously without stateChanged already settling
            const QString zh = self->m_localModel->lastErrorZh();
            const QString en = self->m_localModel->lastErrorEn();
            cleanup();
            (*finishShared)(false,
                            zh.isEmpty() ? QStringLiteral("本地模型启动失败") : zh,
                            en.isEmpty() ? QStringLiteral("Local model failed to start.") : en);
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
        if (m_orchestrator) m_orchestrator->onControlSessionDetached();
        if (m_mtoolStore) m_mtoolStore->flushRecordingSync();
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
        if (m_orchestrator) m_orchestrator->setActiveSessionIdentity(id, m_launcher->translationToken());
        m_sessions->translationSessionStarted(id, m_launcher->translationToken(), enabled);
    });
    connect(m_launcher, &GameLauncherWidget::gameSessionEnded, this, [this](const QString &id, qint64 pid) {
        if (m_orchestrator) m_orchestrator->onGameSessionEnded(id, pid);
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
            if (m_orchestrator) m_orchestrator->probeDetectedProfile(profile);
        } else {
            if (m_orchestrator) m_orchestrator->setActiveProfile(profile, 0);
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
        if (m_orchestrator) {
            m_orchestrator->cancelPendingLocalModelEnable();
            m_orchestrator->setActiveProfile(profile, pid);
        }
        m_activeEngineProfile = profile;
        if (m_agentPage) {
            m_agentPage->controller().setActiveEngineProfile(profile, pid);
        }
        CheatCenterWindow *cc = ensureCheatCenter();
        cc->setGameDirectory(profile.gameDir);
        cc->updateLanguage(m_currentLang);
        const bool ue4ssReady = (profile.kind == engine::EngineKind::Unreal
                                 && m_orchestrator && m_orchestrator->isUe4ssMounted());
        const bool rgssReady = (profile.kind == engine::EngineKind::RpgMakerRuby
                                && m_orchestrator && m_orchestrator->isRgssHooksReady());
        const bool nativeTextReady = (profile.family == engine::RuntimeFamily::NativeMemory
                                      && profile.kind != engine::EngineKind::RpgMakerRuby
                                      && !ue4ssReady
                                      && m_orchestrator && m_orchestrator->isNativeTextHooksReady());
        const bool bridgeAlreadyConnected =
            (profile.family == engine::RuntimeFamily::WebCdp && m_orchestrator && m_orchestrator->isBridgeConnected(QStringLiteral("web-cdp")))
            || (profile.family == engine::RuntimeFamily::RenPy && m_orchestrator && m_orchestrator->isBridgeConnected(QStringLiteral("renpy")))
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
                const bool nativeDesired = m_orchestrator && m_orchestrator->isNativeTranslationDesired();
                if (profile.hasAntiCheat) {
                    translationOn = false;
                } else if (ue4ssReady) {
                    translationOn = m_orchestrator->activeBridge()->isTranslationEnabled();
                } else if (profile.kind == engine::EngineKind::RpgMakerRuby) {
                    translationOn = m_launchTranslation && rgssReady;
                } else {
                    const bool pendingUnrealBootstrap =
                        (profile.kind == engine::EngineKind::Unreal
                         && !GameLauncherWidget::isUnrealShippingExePath(profile.targetPath)
                         && nativeDesired);
                    translationOn = m_launchTranslation && nativeDesired
                                    && (nativeTextReady || pendingUnrealBootstrap);
                }
                if (m_launchTranslation && !translationOn) {
                    const QString sid = (m_orchestrator && !m_orchestrator->activeSessionId().isEmpty())
                                            ? m_orchestrator->activeSessionId()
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
            if (m_orchestrator) m_orchestrator->cancelPendingLocalModelEnable();
            setSpeedHotkeys(false);
            m_agentPage->unbindGame();
            if (m_cheatCenter) m_cheatCenter->closeSession("waiting-for-bridge-handshake");
            m_launchStack->setCurrentWidget(m_launcherScroll);
            LogManager::instance().addLog(t("游戏运行中，控制连接后启动页切换为游戏控制台", "Game running; the launch tab switches to the game console after the control handshake"));
        }
    });
    connect(m_launcher, &GameLauncherWidget::gameFinished, this, [this](int){
        if (m_orchestrator) m_orchestrator->onGameFinished();
        if (m_mtoolStore) m_mtoolStore->flushRecordingSync();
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
        LogManager::instance().addLog(t("游戏已退出，正在停止翻译服务", "Game exited, translation service stopping"));
        shutdownDiagnostic("gameFinished UI callback exit");
    });
}

CheatCenterWindow *MainWindow::ensureCheatCenter()
{
    if (m_cheatCenter) return m_cheatCenter;
    m_cheatCenter = new CheatCenterWindow(m_launchStack);
    if (m_orchestrator) m_orchestrator->setUnityBridge(m_cheatCenter->bridge());
    m_launchStack->addWidget(m_cheatCenter);
    // 能力到达 = 控制已连接：Agent 绑定本会话的桥接实例（Agent 页本身不随会话重建）
    connect(m_cheatCenter, &CheatCenterWindow::capabilitiesChanged, this, [this](const QJsonObject &capabilities) {
        m_agentPage->bindGame(m_cheatCenter->bridge(), capabilities);
    });
    connect(m_cheatCenter, &CheatCenterWindow::speedControlChanged, this, &MainWindow::setSpeedHotkeys);
    connect(m_sessions, &GameSessionCoordinator::translationSetReady, m_cheatCenter, [this](const QString &sessionId, bool enabled) {
        if (m_cheatCenter->bridge() && m_cheatCenter->bridge()->session().sessionId == sessionId) {
            m_cheatCenter->sendTranslationSet(enabled);
        }
    });
    connect(m_sessions, &GameSessionCoordinator::translationStartFailed, m_cheatCenter, [this](const QString &sessionId) {
        if (!m_cheatCenter) return;
        if (m_cheatCenter->bridge() && m_cheatCenter->bridge()->session().sessionId == sessionId) {
            m_cheatCenter->rejectTranslationOn();
            return;
        }
        if (!m_cheatCenter->isUniversalSession()) return;
        if (m_orchestrator) m_orchestrator->handleTranslationStartFailed(sessionId);
    });
    connect(m_cheatCenter, &CheatCenterWindow::translationOffConfirmed, m_sessions, &GameSessionCoordinator::translationOffConfirmed);
    connect(m_cheatCenter, &CheatCenterWindow::translationPreferenceChanged, this, [this](bool enabled, const QString &sessionId) {
        if (sessionId.isEmpty()) return;
        if (!enabled) {
            if (m_orchestrator) m_orchestrator->cancelPendingLocalModelEnable();
            m_sessions->translationPreferenceChanged(false, sessionId);
            QTimer::singleShot(400, this, [this, sessionId] {
                if (const int draining = server->translationSessionState(sessionId).value("draining").toInt(); draining > 0)
                    LogManager::instance().addLog(t("翻译：%1 个旧请求收尾中", "Translation: %1 old request(s) draining").arg(draining));
            });
            return;
        }
        if (!m_orchestrator) return;
        m_orchestrator->ensureLocalModelReadyForTranslation(
            [self = QPointer<MainWindow>(this), sessionId]() {
                if (!self || self->m_isClosing) return;
                if (!self->m_cheatCenter || !self->m_cheatCenter->isSessionConnected()
                    || !self->m_cheatCenter->bridge()
                    || self->m_cheatCenter->bridge()->session().sessionId != sessionId) {
                    return;
                }
                self->m_sessions->translationPreferenceChanged(true, sessionId);
            },
            [self = QPointer<MainWindow>(this), sessionId](const QString &reason) {
                if (!self || self->m_isClosing) return;
                if (!self->m_cheatCenter || !self->m_cheatCenter->isSessionConnected()
                    || !self->m_cheatCenter->bridge()
                    || self->m_cheatCenter->bridge()->session().sessionId != sessionId) {
                    return;
                }
                self->m_cheatCenter->rejectTranslationOn(reason);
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
        if (m_orchestrator) m_orchestrator->applyRpgGold(gold);
    });
    connect(m_cheatCenter, &CheatCenterWindow::rpgNoclipToggled, this, [this](bool enabled) {
        if (m_orchestrator) m_orchestrator->applyRpgNoclip(enabled);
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
