#include "MainWindow.h"
#include "MainWindowInternal.h"
#include "AgentPage.h"
#include "CheatBridgeClient.h"
#include "CheatCenterWindow.h"
#include "GameLauncherWidget.h"
#include "GameSessionCoordinator.h"
#include "MemoryCheatEngine.h"
#include "NativeSpeedhack.h"
#include "NativeTextBridge.h"
#include "RenPyBridge.h"
#include "RgssLiveBridge.h"
#include "WebCdpBridge.h"
#include <cmath>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QPointer>
#include <QTimer>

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
    const bool webConnected = m_webCdpBridge && m_webCdpBridge->isConnected();
    const bool renPyConnected = m_renPyBridge && m_renPyBridge->isConnected();
    const bool connected = unityConnected || webConnected || renPyConnected;
    const QString bridgeKind = unityConnected ? QStringLiteral("unity")
        : webConnected ? QStringLiteral("web-cdp")
        : renPyConnected ? QStringLiteral("renpy")
        : QStringLiteral("none");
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
                           {"running", m_launcher->isBusy()}, {"bridgeConnected", connected}, {"bridgeKind", bridgeKind}};
    QJsonArray saveFolders;
    for (const auto &[path, items] : m_launcher->saveDirs()) saveFolders.append(QJsonObject{{"path", path}, {"items", items}});
    const bool ue4ssLive = !unityConnected && !webConnected && !renPyConnected
        && m_activeEngineProfile.kind == engine::EngineKind::Unreal
        && m_ue4ssSession.has_value() && m_ue4ssSession->isMounted()
        && !m_activeEngineProfile.hasAntiCheat;
    const bool rgssLive = !unityConnected && !webConnected && !renPyConnected && !ue4ssLive
        && m_activeEngineProfile.kind == engine::EngineKind::RpgMakerRuby
        && m_activeNonUnityPid > 0
        && !m_activeEngineProfile.hasAntiCheat;
    const bool nativeTextLive = !unityConnected && !webConnected && !renPyConnected && !ue4ssLive && !rgssLive
        && m_activeEngineProfile.family == engine::RuntimeFamily::NativeMemory
        && m_activeNonUnityPid > 0
        && !m_activeEngineProfile.hasAntiCheat;
    const QJsonValue currentGame = unityConnected
        ? QJsonValue(m_cheatCenter->translationState().value("actual").toString("unknown"))
        : (webConnected
            ? QJsonValue(m_webCdpBridge->capabilities().value("translationEnabled").toBool() ? QStringLiteral("on") : QStringLiteral("off"))
            : (renPyConnected
                ? QJsonValue(m_renPyBridge->capabilities().value("translationEnabled").toBool() ? QStringLiteral("on") : QStringLiteral("off"))
                : (ue4ssLive
                    ? QJsonValue(m_ue4ssEnabled ? QStringLiteral("on") : QStringLiteral("off"))
                    : (rgssLive
                        ? QJsonValue((m_rgssBridge && m_rgssBridge->isAttached(m_activeNonUnityPid) && m_rgssBridge->isEnabled())
                                         ? QStringLiteral("on") : QStringLiteral("off"))
                        : (nativeTextLive
                            ? QJsonValue((m_nativeTextBridge && m_nativeTextBridge->isAttached(m_activeNonUnityPid) && m_nativeTextBridge->isEnabled())
                                             ? QStringLiteral("on") : QStringLiteral("off"))
                            : QJsonValue())))));
    const QString liveBackend = unityConnected ? QStringLiteral("unity")
        : webConnected ? QStringLiteral("web")
        : renPyConnected ? QStringLiteral("renpy")
        : ue4ssLive ? QStringLiteral("ue4ss")
        : rgssLive ? QStringLiteral("rgss")
        : nativeTextLive ? QStringLiteral("native-text")
        : QStringLiteral("none");
    const bool memAttached = m_memCheat && m_memCheat->isAttached();
    QJsonObject memState{{"attached", memAttached}, {"activeFreezes", memAttached ? m_memCheat->listFreezes().size() : 0}};
    if (memAttached) memState["process"] = m_memCheat->attachedProcess().toJson();
    return {{"game", game}, {"deploy", deploy}, {"saveFolders", saveFolders}, {"settings", settings},
            {"translation", QJsonObject{{"defaultOn", config.translation_enabled}, {"currentGame", currentGame},
                                        {"liveBackend", liveBackend},
                                        {"serverRunning", m_isServerRunning}, {"port", config.port}}},
            {"localModel", localModelStateJson(config)},
            {"memoryCheat", memState}};
}

QJsonObject MainWindow::applyAgentAppTool(const QString &tool, const QJsonObject &args)
{
    if (tool == "set_game_speed") {
        const double raw = args.value("multiplier").toDouble(-1.0);
        if (!std::isfinite(raw) || raw <= 0.0) {
            return {{"ok", false}, {"error", "invalid-multiplier"}};
        }
        const double scale = qBound(0.1, raw, 10.0);
        QString err;
        if (!applyUniversalSpeed(scale, &err, false)) {
            return {{"ok", false}, {"error", err.isEmpty() ? QStringLiteral("speed-change-failed") : err}};
        }
        if (m_cheatCenter) {
            m_cheatCenter->syncSpeedDisplay(scale);
        }
        QString mode = QStringLiteral("native-speedhack");
        if (m_activeEngineProfile.family == engine::RuntimeFamily::Unity) mode = QStringLiteral("unity-timescale");
        else if (m_activeEngineProfile.family == engine::RuntimeFamily::WebCdp) {
            mode = m_webCdpSpeedFallbackNative ? QStringLiteral("native-speedhack-fallback") : QStringLiteral("web-cdp");
        } else if (m_activeEngineProfile.family == engine::RuntimeFamily::RenPy) mode = QStringLiteral("renpy");
        const qint64 pid = m_activeNonUnityPid > 0 ? m_activeNonUnityPid : (m_launcher ? m_launcher->processId() : 0);
        const bool usedNative = (m_activeEngineProfile.family == engine::RuntimeFamily::NativeMemory)
            || (m_activeEngineProfile.family == engine::RuntimeFamily::WebCdp && m_webCdpSpeedFallbackNative);
        return {
            {"ok", true},
            {"multiplier", scale},
            {"timeScale", scale},
            {"mode", mode},
            {"injected", usedNative && m_nativeSpeedhack && m_nativeSpeedhack->isInjected(pid)},
            {"state", "verified"}
        };
    }
    if (tool == "set_deploy_options") {
        for (auto it = args.begin(); it != args.end(); ++it) m_launcher->setDeployOption(it.key(), it.value().toVariant().toBool()); // true 或 "true"
        return {{"applied", m_launcher->deployState().value("options")}};
    }
    if (tool == "launch_game") { // 同「启动游戏」按钮：按钮禁用（启动器忙）时什么都不启动，如实说明原因；同步阶段的失败原因也交给模型
        const QString exe = m_launcher->gameExePath();
        if (exe.isEmpty()) return {{"error", "no-game-selected"}, {"hint", "Ask the user to pick the game file (.exe / .html) in the 启动 tab; you cannot browse for it."}};
        if (m_launcher->isPlaying())
            return {{"error", "game-running"}, {"hint", "A game is already running; nothing new was started. Ask the user to close the game first if they want to launch again."}};
        if (m_launcher->isBusy())
            return {{"error", "launch-in-progress"},
                    {"hint", "A launch is still deploying or starting (IL2CPP first runs also build files); nothing new was started. Tell the user to wait, then check get_app_state."}};
        QString failure;
        const auto failed = connect(m_launcher, &GameLauncherWidget::launchFailed, this, [&failure](const QString &reason) { failure = reason; });
        m_launcher->launchGame(exe);
        disconnect(failed);
        if (!failure.isEmpty()) return {{"error", "launch-failed"}, {"hint", failure}};
        return {{"started", true}, {"note", "game tools become available in a later request once the control connection is ready"}};
    }
    if (tool == "set_translation") { // 连着游戏 = 控制台开关（当前游戏即时生效），否则 = 设置页「默认启动翻译」
        const bool enabled = args.value("enabled").toVariant().toBool(); // true 或 "true"
        const bool unityLive = m_cheatCenter && m_cheatCenter->isSessionConnected();
        const bool webLive = !unityLive && m_webCdpBridge && m_webCdpBridge->isConnected();
        const bool renPyLive = !unityLive && !webLive && m_renPyBridge && m_renPyBridge->isConnected();
        const bool ue4ssLive = !unityLive && !webLive && !renPyLive
            && m_activeEngineProfile.kind == engine::EngineKind::Unreal
            && m_ue4ssSession.has_value() && m_ue4ssSession->isMounted()
            && !m_activeEngineProfile.hasAntiCheat;
        const bool rgssLive = !unityLive && !webLive && !renPyLive && !ue4ssLive
            && m_activeEngineProfile.kind == engine::EngineKind::RpgMakerRuby
            && m_activeNonUnityPid > 0
            && !m_activeEngineProfile.hasAntiCheat;
        const bool nativeTextLive = !unityLive && !webLive && !renPyLive && !ue4ssLive && !rgssLive
            && m_activeEngineProfile.family == engine::RuntimeFamily::NativeMemory
            && m_activeNonUnityPid > 0
            && !m_activeEngineProfile.hasAntiCheat;
        const bool live = unityLive || webLive || renPyLive || ue4ssLive || rgssLive || nativeTextLive;
        if (unityLive && m_cheatCenter->translationState().value("actual") == "not-deployed") // 控制台开关停用：当前游戏没有翻译插件
            return {{"error", "translation-not-deployed"},
                    {"hint", "This game runs without the translation plugin (XUAT was unticked or did not load), so live translation can't be switched. "
                             "Tick XUAT in the launch tab (set_deploy_options) and relaunch to translate this game."}};
        if (unityLive) m_cheatCenter->setTranslationLive(enabled);
        else if (webLive || renPyLive) {
            applyUniversalTranslation(enabled);
            if (m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                m_cheatCenter->setUniversalTranslationState(enabled, true);
            }
        } else if (ue4ssLive) {
            applyUniversalTranslation(enabled);
            if (m_ue4ssEnabled != enabled) {
                return {{"ok", false}, {"error", "ue4ss-config-update-failed"}, {"enabled", m_ue4ssEnabled},
                        {"scope", "current-game"},
                        {"persisted", "no: only this game; the default for later launches is unchanged"}};
            }
            return {{"ok", true}, {"enabled", m_ue4ssEnabled}, {"scope", "current-game"},
                    {"persisted", "no: only this game; the default for later launches is unchanged"}};
        } else if (rgssLive) {
            applyUniversalTranslation(enabled);
            if (enabled && m_rgssBridge && m_rgssBridge->isAttaching()) {
                QPointer<MainWindow> self(this);
                QEventLoop waitAttach;
                QTimer::singleShot(10000, &waitAttach, &QEventLoop::quit);
                auto *poll = new QTimer(&waitAttach);
                poll->setInterval(20);
                connect(poll, &QTimer::timeout, &waitAttach, [self, &waitAttach]() {
                    if (!self || self->m_isClosing) {
                        waitAttach.quit();
                        return;
                    }
                    if (!self->m_rgssBridge || !self->m_rgssBridge->isAttaching()) waitAttach.quit();
                });
                poll->start();
                waitAttach.exec(QEventLoop::ExcludeUserInputEvents);
                if (!self || self->m_isClosing) {
                    return {{"ok", false}, {"error", "window-closing"}, {"enabled", false}};
                }
            }
            if (!enabled && m_cheatCenter && m_cheatCenter->isUniversalSession()) {
                m_cheatCenter->setUniversalTranslationState(false, false);
            }
            const bool actualEnabled = m_rgssBridge
                && m_rgssBridge->isAttached(m_activeNonUnityPid)
                && m_rgssBridge->isEnabled();
            if (enabled && !actualEnabled) {
                return {{"ok", false}, {"error", "rgss-attach-failed"}, {"enabled", false},
                        {"scope", "current-game"},
                        {"persisted", "no: only this game; the default for later launches is unchanged"}};
            }
            return {{"ok", true}, {"enabled", actualEnabled}, {"scope", "current-game"},
                    {"persisted", "no: only this game; the default for later launches is unchanged"}};
        } else if (nativeTextLive) {
            applyUniversalTranslation(enabled);
            if (enabled && m_nativeTextBridge && m_nativeTextBridge->isAttaching()) {
                QPointer<MainWindow> self(this);
                QEventLoop waitAttach;
                QTimer::singleShot(10000, &waitAttach, &QEventLoop::quit);
                auto *poll = new QTimer(&waitAttach);
                poll->setInterval(20);
                connect(poll, &QTimer::timeout, &waitAttach, [self, &waitAttach]() {
                    if (!self || self->m_isClosing) {
                        waitAttach.quit();
                        return;
                    }
                    if (!self->m_nativeTextBridge || !self->m_nativeTextBridge->isAttaching()) waitAttach.quit();
                });
                poll->start();
                waitAttach.exec(QEventLoop::ExcludeUserInputEvents);
                if (!self || self->m_isClosing) {
                    return {{"ok", false}, {"error", "window-closing"}, {"enabled", false}};
                }
            }
            const qint64 effectivePid = m_activeNonUnityPid;
            const bool actualEnabled = m_nativeTextBridge
                && m_nativeTextBridge->isAttached(effectivePid)
                && m_nativeTextBridge->isEnabled();
            if (enabled && !actualEnabled) {
                return {{"ok", false}, {"error", "native-text-attach-failed"}, {"enabled", false},
                        {"scope", "current-game"},
                        {"persisted", "no: only this game; the default for later launches is unchanged"}};
            }
            return {{"ok", true}, {"enabled", actualEnabled}, {"scope", "current-game"},
                    {"persisted", "no: only this game; the default for later launches is unchanged"}};
        } else m_translationEnabled->setChecked(enabled);
        return {{"enabled", enabled}, {"scope", live ? "current-game" : "next-launch"},   // 默认开关拨动即落盘；控制台开关只管当前游戏
                {"persisted", live ? "no: only this game; the default for later launches is unchanged" : "saved to config.ini now, like flipping the switch"}};
    }
    if (tool == "store_key") {
        // 只来自密钥输入卡：显示到对应字段；落盘只写这把密钥（其它未保存的改动不顺带写入）。
        // 翻译密钥记到输入时界面上的地址下；config.ini 的密钥键只在其地址就是界面地址时才改，不把新密钥配给别的地址
        const bool agent = args.value("target").toString() == "agent";
        const QString key = args.value("key").toString();
        (agent ? m_agentKey : apiKeyEdit)->setText(key);
        const QString address = agent ? m_agentAddress->text() : apiAddressCombo->currentText();
        AppConfig disk = ConfigManager::loadConfig();
        const bool sameAddress = addressKey(agent ? disk.agent_api_address : disk.api_address) == addressKey(address);
        if (!agent) ConfigManager::saveApiKeyForBaseUrl(address, key);
        if (sameAddress) {
            (agent ? disk.agent_api_key : disk.api_key) = key;
            ConfigManager::saveConfig(disk);
        }
        if (sameAddress || !agent) server->injectLog(t("💾 设置已写入 config.ini", "💾 Settings written to config.ini"));
        // Agent 界面地址与 config.ini 不同：只进了设置字段，保存 / 启动游戏 / 关窗时才落盘
        if (agent && !sameAddress) return {{"saved", true}, {"onDisk", false}, {"persisted", "with Save, game launch or app close"}};
        return {{"saved", true}, {"onDisk", true}};
    }
    if (tool == "set_settings") { // 同在设置页改：改界面字段 → 即时推送；保存 / 启动游戏 / 关窗时落盘
        AppConfig config = getUiConfig();
        const QJsonObject changes = args.value("changes").toObject();
        QStringList known;
        QJsonArray ignored;
        for (auto it = changes.begin(); it != changes.end(); ++it) {
            if (ConfigManager::applySetting(config, it.key(), it.value().toVariant())) known << it.key();
            else ignored.append(it.key());
        }
        if (changes.contains("Settings/api_address")) {
            // 换地址同手动改：旧地址的密钥 / 模型记回旧地址，取出新地址记住的；同一次调用明确给的密钥（只能是删除）/ 模型叠在上面
            apiAddressCombo->setCurrentText(config.api_address);
            switchAddressMemory();
            config.api_key = apiKeyEdit->text();
            config.model_name = modelCombo->currentText();
            for (const char *key : {"Settings/api_key", "Settings/model_name"})
                if (changes.contains(key)) ConfigManager::applySetting(config, key, changes.value(key).toVariant());
        }
        const QVariantMap requested = ConfigManager::settingValues(config);
        m_addressMemoryOn = false; // 同「导入…」：显示的密钥不被按地址记忆换掉
        showConfig(config);
        chkLockSysPrompt->setChecked(config.lock_system_prompt);
        if (config.system_prompt != systemPromptEdit->toPlainText()) systemPromptEdit->setText(config.system_prompt);
        for (auto [combo, value] : {std::pair{m_srcLangCombo, config.hijack_from_lang}, std::pair{m_dstLangCombo, config.hijack_to_lang}})
            if (const int row = combo->findData(value); row >= 0) combo->setCurrentIndex(row);
        glossaryCombo->setCurrentText(config.glossary_path);
        m_memoryAddress = addressKey(apiAddressCombo->currentText());
        m_addressMemoryOn = true;
        if (config.is_dark != m_isDarkTheme) switchTheme();
        if (config.language != m_currentLang) switchLanguage();
        // 读回界面上实际生效的值：控件钳制、换算、下拉回退或界面没有的键都如实报告（密钥只给有没有）
        const QVariantMap actual = ConfigManager::settingValues(getUiConfig());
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
    }
    return {{"error", "unknown-app-tool"}};
}
