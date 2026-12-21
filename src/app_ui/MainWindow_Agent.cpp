#include "app_ui/MainWindow.h"
#include "app_ui/SettingsPage.h"
#include "detail/MainWindowInternal.h"
#include "app_ui/AgentPage.h"
#include "app_ui/CheatCenterWindow.h"
#include "app_ui/GameLauncherWidget.h"
#include "session/GameSessionCoordinator.h"
#include "session/SessionOrchestrator.h"
#include "memory/MemoryCheatEngine.h"
#include <cmath>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QLineEdit>
#include <QPointer>
#include <QTextEdit>
#include <QTimer>
#include <memory>

using namespace mainwindow_detail;

void MainWindow::applyAgentConfig(const AppConfig &config)
{
    m_agentPage->setAgentConfiguration(config.agent_api_address, config.agent_api_key, config.agent_model,
        config.agent_context_window, config.agent_temperature, config.agent_timeout_ms, config.agent_send_temperature,
        llm::formatFromKey(config.agent_api_format), config.stream_enabled, config.agent_vision,
        config.agent_reasoning_effort);
}

// —— Agent 应用工具的宿主：状态与执行都走界面上已有的同一条路径 ——
QJsonObject MainWindow::agentAppState() const
{
    const AppConfig config = getUiConfig();
    QJsonObject settings = QJsonObject::fromVariantMap(ConfigManager::settingValues(config));
    for (const char *key : {"Settings/api_key", "Agent/api_key"}) settings[key] = keyPresence(settings.value(key).toString());
    const QString exe = m_launcher->gameExePath();
    QJsonObject deploy = m_launcher->deployState();
    const bool unityConnected = m_cheatCenter && m_cheatCenter->isSessionConnected();
    const QString unityActual = unityConnected ? m_cheatCenter->translationState().value("actual").toString("unknown") : QString();
    const auto snap = m_orchestrator
        ? m_orchestrator->translationSnapshot(unityConnected, unityActual)
        : agt::session::TranslationStateSnapshot{};
    const bool activeProfileMatchesExe = !exe.isEmpty()
        && m_activeEngineProfile.isValid()
        && !m_activeEngineProfile.gameDir.isEmpty()
        && !m_activeEngineProfile.targetPath.isEmpty()
        && QDir::cleanPath(m_activeEngineProfile.targetPath)
               .compare(QDir::cleanPath(QFileInfo(exe).absoluteFilePath()), Qt::CaseInsensitive) == 0;
    const QString gameDir = exe.isEmpty()
        ? QString()
        : (activeProfileMatchesExe ? m_activeEngineProfile.gameDir : QFileInfo(exe).absolutePath());
    const QJsonObject game{{"selected", !exe.isEmpty()}, {"name", QFileInfo(exe).completeBaseName()}, {"exe", exe},
                           {"dir", gameDir}, {"engine", deploy.take("engine")},
                           {"runtime", deploy.take("runtime")}, {"engineKind", deploy.take("engineKind")},
                           {"runtimeFamily", deploy.take("runtimeFamily")}, {"engineVersion", deploy.take("engineVersion")},
                           {"il2cppMetadataVersion", deploy.take("il2cppMetadataVersion")},
                           {"encryptedIl2CppMetadata", deploy.take("encryptedIl2CppMetadata")},
                           {"hasAntiCheat", deploy.take("hasAntiCheat")}, {"warning", deploy.take("warning")},
                           {"running", m_launcher->isBusy()}, {"bridgeConnected", snap.bridgeConnected}, {"bridgeKind", snap.bridgeKind}};
    QJsonArray saveFolders;
    for (const auto &[path, items] : m_launcher->saveDirs()) saveFolders.append(QJsonObject{{"path", path}, {"items", items}});
    const bool memAttached = m_memCheat && m_memCheat->isAttached();
    QJsonObject memState{{"attached", memAttached}, {"activeFreezes", memAttached ? m_memCheat->listFreezes().size() : 0}};
    if (memAttached) memState["process"] = m_memCheat->attachedProcess().toJson();
    return {{"game", game}, {"deploy", deploy}, {"saveFolders", saveFolders}, {"settings", settings},
            {"translation", QJsonObject{{"defaultOn", config.translation_enabled}, {"currentGame", snap.currentGame},
                                        {"liveBackend", snap.liveBackend},
                                        {"serverRunning", m_isServerRunning}, {"port", config.port}}},
            {"localModel", localModelStateJson(config)},
            {"memoryCheat", memState}};
}

namespace {

using AppHostToolHandler = std::function<QJsonObject(MainWindow &, const QJsonObject &)>;
using AppHostAsyncToolHandler = std::function<bool(MainWindow &, const QJsonObject &, std::function<void(const QJsonObject &)>)>;

} // namespace

QJsonObject MainWindow::applyAgentAppTool(const QString &tool, const QJsonObject &args)
{
    static const QHash<QString, AppHostToolHandler> kHandlers = {
        {QStringLiteral("set_game_speed"), [](MainWindow &self, const QJsonObject &a) -> QJsonObject {
            if (!self.m_orchestrator) return {{"ok", false}, {"error", "orchestrator-unavailable"}};
            return self.m_orchestrator->applyAgentSpeedTool(a.value("multiplier").toDouble(-1.0));
        }},
        {QStringLiteral("set_deploy_options"), [](MainWindow &self, const QJsonObject &a) -> QJsonObject {
            for (auto it = a.begin(); it != a.end(); ++it) self.m_launcher->setDeployOption(it.key(), it.value().toVariant().toBool());
            return {{"applied", self.m_launcher->deployState().value("options")}};
        }},
        {QStringLiteral("launch_game"), [](MainWindow &self, const QJsonObject &) -> QJsonObject {
            const QString exe = self.m_launcher->gameExePath();
            if (exe.isEmpty()) return {{"error", "no-game-selected"}, {"hint", "Ask the user to pick the game file (.exe / .html) in the 启动 tab; you cannot browse for it."}};
            if (self.m_launcher->isPlaying())
                return {{"error", "game-running"}, {"hint", "A game is already running; nothing new was started. Ask the user to close the game first if they want to launch again."}};
            if (self.m_launcher->isBusy())
                return {{"error", "launch-in-progress"},
                        {"hint", "A launch is still deploying or starting (IL2CPP first runs also build files); nothing new was started. Tell the user to wait, then check get_app_state."}};
            QString failure;
            const auto failed = QObject::connect(self.m_launcher, &GameLauncherWidget::launchFailed, &self, [&failure](const QString &reason) { failure = reason; });
            self.m_launcher->launchGame(exe);
            QObject::disconnect(failed);
            if (!failure.isEmpty()) return {{"error", "launch-failed"}, {"hint", failure}};
            return {{"started", true}, {"note", "game tools become available in a later request once the control connection is ready"}};
        }},
        {QStringLiteral("set_translation"), [](MainWindow &self, const QJsonObject &a) -> QJsonObject {
            const bool enabled = a.value("enabled").toVariant().toBool();
            const bool unityLive = self.m_cheatCenter && self.m_cheatCenter->isSessionConnected();
            const auto snap = self.m_orchestrator
                ? self.m_orchestrator->translationSnapshot(unityLive, unityLive ? self.m_cheatCenter->translationState().value("actual").toString("unknown") : QString())
                : agt::session::TranslationStateSnapshot{};
            const bool live = unityLive || snap.hasLiveTranslation;
            if (unityLive && self.m_cheatCenter->translationState().value("actual") == "not-deployed")
                return {{"error", "translation-not-deployed"},
                        {"hint", "This game runs without the translation plugin (XUAT was unticked or did not load), so live translation can't be switched. "
                                 "Tick XUAT in the launch tab (set_deploy_options) and relaunch to translate this game."}};
            if (unityLive) {
                self.m_cheatCenter->setTranslationLive(enabled);
            } else if (snap.usesAgentRpcLiveToggle) {
                self.applyUniversalTranslation(enabled);
                if (self.m_cheatCenter && self.m_cheatCenter->isUniversalSession()) {
                    self.m_cheatCenter->setUniversalTranslationState(enabled, true);
                }
            } else if (snap.reportsConfigFailure) {
                self.applyUniversalTranslation(enabled);
                const auto *effectiveTx = self.m_orchestrator ? self.m_orchestrator->translationBridge() : nullptr;
                const bool actualOn = effectiveTx && effectiveTx->isTranslationEnabled();
                if (actualOn != enabled) {
                    return {{"ok", false}, {"error", snap.liveBackend + QStringLiteral("-config-update-failed")},
                            {"enabled", actualOn}, {"scope", "current-game"},
                            {"persisted", "no: only this game; the default for later launches is unchanged"}};
                }
                return {{"ok", true}, {"enabled", actualOn}, {"scope", "current-game"},
                        {"persisted", "no: only this game; the default for later launches is unchanged"}};
            } else if (snap.usesLazyAttach) {
                self.applyUniversalTranslation(enabled);
                if (!enabled && self.m_cheatCenter && self.m_cheatCenter->isUniversalSession()) {
                    self.m_cheatCenter->setUniversalTranslationState(false, false);
                }
                const bool actualEnabled = self.m_orchestrator && self.m_orchestrator->isLiveTranslationAttachedAndEnabled();
                if (enabled && !actualEnabled) {
                    return {{"ok", false},
                            {"error", snap.liveBackend + QStringLiteral("-attach-failed")},
                            {"enabled", false},
                            {"scope", "current-game"},
                            {"persisted", "no: only this game; the default for later launches is unchanged"}};
                }
                return {{"ok", true}, {"enabled", actualEnabled}, {"scope", "current-game"},
                        {"persisted", "no: only this game; the default for later launches is unchanged"}};
            } else if (snap.hasLiveTranslation) {
                self.applyUniversalTranslation(enabled);
            } else {
                self.m_settingsPage->translationEnabledSwitch()->setChecked(enabled);
            }
            return {{"enabled", enabled}, {"scope", live ? "current-game" : "next-launch"},
                    {"persisted", live ? "no: only this game; the default for later launches is unchanged" : "saved to config.ini now, like flipping the switch"}};
        }},
        {QStringLiteral("store_key"), [](MainWindow &self, const QJsonObject &a) -> QJsonObject {
            const bool agent = a.value("target").toString() == "agent";
            const QString key = a.value("key").toString();
            (agent ? self.m_settingsPage->agentKeyEdit() : self.m_settingsPage->apiKeyEdit())->setText(key);
            self.syncLogRedactionSecrets();
            const QString address = agent ? self.m_settingsPage->agentAddressEdit()->text() : self.m_settingsPage->apiAddressCombo()->currentText();
            AppConfig disk = ConfigManager::loadConfig();
            const bool sameAddress = addressKey(agent ? disk.agent_api_address : disk.api_address) == addressKey(address);
            if (!agent) ConfigManager::saveApiKeyForBaseUrl(address, key);
            if (sameAddress) {
                (agent ? disk.agent_api_key : disk.api_key) = key;
                ConfigManager::saveConfig(disk);
            }
            if (sameAddress || !agent) self.server->injectLog(self.t("💾 设置已写入 config.ini", "💾 Settings written to config.ini"));
            if (agent && !sameAddress) return {{"saved", true}, {"onDisk", false}, {"persisted", "with Save, game launch or app close"}};
            return {{"saved", true}, {"onDisk", true}};
        }},
        {QStringLiteral("set_settings"), [](MainWindow &self, const QJsonObject &a) -> QJsonObject {
            AppConfig config = self.getUiConfig();
            const QJsonObject changes = a.value("changes").toObject();
            QStringList known;
            QJsonArray ignored;
            for (auto it = changes.begin(); it != changes.end(); ++it) {
                if (ConfigManager::applySetting(config, it.key(), it.value().toVariant())) known << it.key();
                else ignored.append(it.key());
            }
            if (changes.contains("Settings/api_address")) {
                self.m_settingsPage->apiAddressCombo()->setCurrentText(config.api_address);
                self.switchAddressMemory();
                config.api_key = self.m_settingsPage->apiKeyEdit()->text();
                config.model_name = self.m_settingsPage->modelCombo()->currentText();
                for (const char *key : {"Settings/api_key", "Settings/model_name"})
                    if (changes.contains(key)) ConfigManager::applySetting(config, key, changes.value(key).toVariant());
            }
            const QVariantMap requested = ConfigManager::settingValues(config);
            self.m_addressMemoryOn = false;
            self.showConfig(config);
            self.m_settingsPage->lockSystemPromptSwitch()->setChecked(config.lock_system_prompt);
            if (config.system_prompt != self.m_settingsPage->systemPromptEdit()->toPlainText()) {
                self.m_settingsPage->systemPromptEdit()->setText(config.system_prompt);
            }
            for (auto [combo, value] : {std::pair{self.m_settingsPage->srcLangCombo(), config.hijack_from_lang},
                                        std::pair{self.m_settingsPage->dstLangCombo(), config.hijack_to_lang}})
                if (const int row = combo->findData(value); row >= 0) combo->setCurrentIndex(row);
            self.m_settingsPage->glossaryCombo()->setCurrentText(config.glossary_path);
            self.m_memoryAddress = addressKey(self.m_settingsPage->apiAddressCombo()->currentText());
            self.m_addressMemoryOn = true;
            if (config.is_dark != self.m_isDarkTheme) self.switchTheme();
            if (config.language != self.m_currentLang) self.switchLanguage();
            const QVariantMap actual = ConfigManager::settingValues(self.getUiConfig());
            QJsonObject applied, notApplied;
            for (const QString &key : std::as_const(known)) {
                const QVariant value = actual.value(key);
                const QJsonValue shown = key.endsWith("api_key") && !value.toString().isEmpty() ? QJsonValue(keyPresence(value.toString()))
                                                                                               : QJsonValue::fromVariant(value);
                (value == requested.value(key) ? applied : notApplied)[key] = shown;
            }
            QJsonObject result{{"applied", applied}, {"persisted", "with Save, game launch or app close"}};
            if (!notApplied.isEmpty()) result["notApplied"] = notApplied;
            if (!ignored.isEmpty()) {
                result["ignored"] = ignored;
                result["hint"] = "valid keys: " + ConfigManager::settingValues(config).keys().join(", ");
            }
            return result;
        }}
    };

    const auto it = kHandlers.constFind(tool);
    if (it != kHandlers.constEnd()) return (*it)(*this, args);
    return {{"error", "unknown-app-tool"}};
}

void MainWindow::applyAgentAppToolAsync(const QString &tool,
                                        const QJsonObject &args,
                                        std::function<void(const QJsonObject &result)> done)
{
    if (!done) return;
    static const QHash<QString, AppHostAsyncToolHandler> kAsyncHandlers = {
        {QStringLiteral("set_translation"), [](MainWindow &self, const QJsonObject &a, std::function<void(const QJsonObject &)> cb) -> bool {
            const bool enabled = a.value("enabled").toVariant().toBool();
            const bool unityLive = self.m_cheatCenter && self.m_cheatCenter->isSessionConnected();
            const auto snap = self.m_orchestrator
                ? self.m_orchestrator->translationSnapshot(unityLive, unityLive ? self.m_cheatCenter->translationState().value("actual").toString("unknown") : QString())
                : agt::session::TranslationStateSnapshot{};
            if (unityLive || !snap.usesLazyAttach || !enabled) return false;

            self.applyUniversalTranslation(true);
            const QString errCode = snap.liveBackend + QStringLiteral("-attach-failed");
            auto buildResult = [selfPtr = QPointer<MainWindow>(&self), errCode]() -> QJsonObject {
                if (!selfPtr || selfPtr->m_isClosing) {
                    return {{"ok", false}, {"error", "window-closing"}, {"enabled", false}};
                }
                const bool actualEnabled = selfPtr->m_orchestrator && selfPtr->m_orchestrator->isLiveTranslationAttachedAndEnabled();
                if (!actualEnabled) {
                    return {{"ok", false},
                            {"error", errCode},
                            {"enabled", false},
                            {"scope", "current-game"},
                            {"persisted", "no: only this game; the default for later launches is unchanged"}};
                }
                return {{"ok", true}, {"enabled", actualEnabled}, {"scope", "current-game"},
                        {"persisted", "no: only this game; the default for later launches is unchanged"}};
            };
            if (self.m_orchestrator && self.m_orchestrator->isActiveBridgeAttaching()) {
                auto settled = std::make_shared<bool>(false);
                auto doneShared = std::make_shared<std::function<void(const QJsonObject &)>>(std::move(cb));
                auto conn = std::make_shared<QMetaObject::Connection>();
                auto *timer = new QTimer(&self);
                timer->setSingleShot(true);
                auto finish = [selfPtr = QPointer<MainWindow>(&self), settled, doneShared, conn, timerPtr = QPointer<QTimer>(timer), buildResult]() {
                    if (*settled) return;
                    if (selfPtr && !selfPtr->m_isClosing && selfPtr->m_orchestrator && selfPtr->m_orchestrator->isActiveBridgeAttaching()) {
                        return;
                    }
                    *settled = true;
                    if (conn && *conn) {
                        QObject::disconnect(*conn);
                        *conn = {};
                    }
                    if (timerPtr) {
                        timerPtr->stop();
                        timerPtr->deleteLater();
                    }
                    (*doneShared)(buildResult());
                };
                *conn = QObject::connect(self.m_orchestrator, &agt::session::SessionOrchestrator::activeBridgeAttachFinished,
                                         &self, finish);
                QObject::connect(timer, &QTimer::timeout, &self,
                                 [settled, doneShared, conn, timerPtr = QPointer<QTimer>(timer), buildResult]() {
                                     if (*settled) return;
                                     *settled = true;
                                     if (conn && *conn) {
                                         QObject::disconnect(*conn);
                                         *conn = {};
                                     }
                                     if (timerPtr) timerPtr->deleteLater();
                                     (*doneShared)(buildResult());
                                 });
                timer->start(10000);
                return true;
            }
            cb(buildResult());
            return true;
        }}
    };

    const auto it = kAsyncHandlers.constFind(tool);
    if (it != kAsyncHandlers.constEnd() && (*it)(*this, args, done)) return;
    done(applyAgentAppTool(tool, args));
}
