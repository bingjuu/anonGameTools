// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "agent/IBackendAgentHooks.h"
#include "detect/EngineDescriptor.h"
#include "detail/ToolSpecRegistration.h"
#include "detail/UnityAgentControllerInternal.h"

namespace agt::agent::detail {

void registerAppToolSpecs(ToolRegistry &reg)
{
    // 1. get_app_state
    {
        ToolSpec s;
        s.name = QStringLiteral("get_app_state");
        s.domain = ToolDomain::App;
        s.schemaOrder = 240;
        s.displayLabelEn = QStringLiteral("Read app state");
        s.displayLabelZh = QStringLiteral("读取应用状态");
        s.safetyTier = SafetyTier::T0;
        s.progressKind = ProgressKind::TargetedRead;
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Read the current anonGameTools app state: the selected game and whether it runs or is connected, deploy options and what is deployed, demosaic modules, save folders, translation state and every setting (API keys only as {set,count}). "
                "deploy.incompatible (an incompatible BepInEx/XUAT is installed) deploy.backup (the game can be restored) and deploy.restorePoints (how many points in time it can be restored to) are read-only:"
                "cleaning up and restoring are buttons only the user can press in the launch tab, so tell the user to press them. "
                "The system prompt already holds a snapshot from the start of this request; call it again after you changed something or when the snapshot may be stale. Do not use it for in-game values. No parameters.");
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execGetAppState(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 2. set_deploy_options (non-confirmation-gated)
    {
        ToolSpec s;
        s.name = QStringLiteral("set_deploy_options");
        s.domain = ToolDomain::App;
        s.schemaOrder = 250;
        s.displayLabelEn = QStringLiteral("Set deploy options");
        s.displayLabelZh = QStringLiteral("设置部署选项");
        s.safetyTier = SafetyTier::T3;
        s.progressKind = ProgressKind::Mutation;
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Turn the launch page's deploy switches on or off for the next launch, exactly like clicking them: bepinex (plugin loader), xuat (translation plugin), demosaic, cheat (game control support). "
                "Give only the switches to change, e.g. {\"cheat\":false}. Use it when the user wants a component on or off; it does not deploy or launch by itself and does not affect a running game.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("bepinex"), described("boolean", QStringLiteral("Optional: the BepInEx plugin loader switch, e.g. true."))},
                {QStringLiteral("xuat"), described("boolean", QStringLiteral("Optional: the XUnity.AutoTranslator translation plugin switch, e.g. true."))},
                {QStringLiteral("demosaic"), described("boolean", QStringLiteral("Optional: the demosaic switch, e.g. false."))},
                {QStringLiteral("cheat"), described("boolean", QStringLiteral("Optional: the game control (cheat) support switch, e.g. false."))}
            });
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execAppToolWithOptionalConfirm(ctx.controller, ctx.toolName, false); };
        reg.registerTool(std::move(s));
    }

    // 3. set_demosaic_modules
    {
        ToolSpec s;
        s.name = QStringLiteral("set_demosaic_modules");
        s.domain = ToolDomain::App;
        s.schemaOrder = 260;
        s.displayLabelEn = QStringLiteral("Set demosaic modules");
        s.displayLabelZh = QStringLiteral("设置去马赛克模块");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return !ctx.gameDir.isEmpty() && ctx.supportsDemosaicConfigTools;
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Set the demosaic modules deployed on the next launch of this game (replaces the current selection as a whole; the Modules row on the launch page refreshes too). Takes effect only on the next launch and does not affect the running game; to remove it right now, use inspect_demosaic_scene + apply_demosaic_live or write_member. "
                "anonGameTools first shows the user a confirmation card; names not in this runtime's list are ignored. Use it when the user wants to switch demosaic approach, or removing it on the spot did not work well; do not use it just to look things up. "
                "How to recommend (look at inspect_demosaic_scene first): renderer names match → DumbRenderer; merged meshes with materialCount over 1 → CombinedMesh (usually together with DumbRenderer); Cubism types present → CubismModel; "
                "graphic, camera-effect or shader-property mosaics on an IL2CPP runtime → Eikanya; body meshes using a custom mosaic shader → ShaderReplace. "
                "Mono options: DumbRenderer, CombinedMesh, MaterialReplace, ShaderReplace, DumbType, CubismModel; IL2CPP options: DumbRenderer, Eikanya.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &ctx) {
            const QJsonObject game = ctx.appState.value(QStringLiteral("game")).toObject();
            auto &hooksReg = BackendHooksRegistry::instance();
            const IBackendAgentHooks *hooks = nullptr;
            const QString bridgeKind = game.value(QStringLiteral("bridgeKind")).toString();
            if (!bridgeKind.isEmpty()) {
                hooks = hooksReg.find(bridgeKind);
            }
            if (!hooks) {
                const QString engineKind = game.value(QStringLiteral("engineKind")).toString();
                if (!engineKind.isEmpty()) {
                    if (const auto *desc = agt::detect::findEngineDescriptorById(engineKind)) {
                        hooks = hooksReg.find(QString::fromUtf8(desc->bridgeKey));
                    } else {
                        hooks = hooksReg.defaultPreLaunchHooks();
                    }
                } else {
                    hooks = hooksReg.defaultPreLaunchHooks();
                }
            }
            const QStringList modules = hooks ? hooks->availableDemosaicModules(ctx.appState) : QStringList{};
            return makeParameters({
                {QStringLiteral("modules"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("array")},
                    {QStringLiteral("items"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("enum"), QJsonArray::fromStringList(modules)}
                    }},
                    {QStringLiteral("description"), QStringLiteral("The full module list for the next launch (replaces the current selection), e.g. [\"DumbRenderer\",\"CombinedMesh\"]; an empty array [] enables no module.")}
                }}
            }, QJsonArray{QStringLiteral("modules")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execSetDemosaicModules(ctx.controller); };
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmSetDemosaicModules(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 4. get_demosaic_config
    {
        ToolSpec s;
        s.name = QStringLiteral("get_demosaic_config");
        s.domain = ToolDomain::App;
        s.schemaOrder = 270;
        s.displayLabelEn = QStringLiteral("Read demosaic settings");
        s.displayLabelZh = QStringLiteral("读取去马赛克设置");
        s.safetyTier = SafetyTier::T0;
        s.progressKind = ProgressKind::Neutral;
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return !ctx.gameDir.isEmpty() && ctx.supportsDemosaicConfigTools;
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Read the BepInEx config of the demosaic modules anonGameTools installed in the selected game (each setting's value, type, default, acceptable values, description and applies \"live\" or \"restart\") "
                "plus the demosaic lines of the game's BepInEx/LogOutput.log (did the plugin load, what it processed, scan output). With a connected game each module also reports loaded and, where the running plugin differs from the file, live. "
                "Returns {modules:[{module,guid,cfgExists,build?,loaded?,entries:[{key,value,default,type,acceptable,description,applies,live?}]}],log:[...]}; cfgExists false means the game has not run since the module was installed (set_demosaic_config can still write it). "
                "Use it before changing demosaic settings and to read the log after run_demosaic_action; only anonGameTools' demosaic modules are listed, other plugins' configs are not readable here.\n"
                "Eikanya Demosaic (IL2CPP, guid demosaic) finds mosaics with comma-separated, case-insensitive substring keyword lists: Detection/ObjectNameKeywords (object and parent names), MaterialNameKeywords, ShaderNameKeywords, MeshNameKeywords, ComponentNameKeywords, "
                "ShaderPropertyKeywords (a numeric property counts only above ShaderPropertyValueThreshold). Detection/ExclusionKeywords is a whitelist checked against object and parent names only, and it wins over everything. "
                "General/RemoveMode: Smart (default, safest) replaces only the mosaic material slots with a transparent material; Transparent replaces every slot of a hit renderer; Disable deactivates the GameObject; never use Destroy. "
                "Advanced/EnableMosaicSwitchOff, EnableMaterialMosaicOff and EnableMosaicKeywordOff turn off mosaics made of component fields, material properties or shader keywords (e.g. PaconeSoft LightID LIDPenetrator.enableMosaic, shaders named Hidden/LIDPatched/...) without hiding the mesh; "
                "for those games never add the shader or a body-part name to the keyword lists, because that makes the body disappear. Advanced/MosaicMaterialShaderKeywords limits that property zeroing to matching shaders; empty (the v1.6.0 default) means every shader. "
                "To fix a remaining mosaic: get the exact names (inspect_demosaic_scene or run_demosaic_action dump-switches / export-scene), then add the most specific token to MaterialNameKeywords, else ShaderNameKeywords; use ObjectNameKeywords only for dedicated mosaic quads. "
                "When a character or the UI vanished: add its object or parent name to ExclusionKeywords, remove broad tokens (never short generic ones such as pixel, body, skin, ui, mask or single letters: matching is by substring), keep RemoveMode Smart; for a property false positive set ShaderPropertyValueThreshold to 1. "
                "Changes apply live and rescan, except Advanced/DisableMethods, MethodDisableKeywords, MethodExcludeKeywords, MethodPatchTargetAssemblies and EnableMaterialSetterHook (restart). DisableMethods blocks every matching game method, so use it only as a last resort; EnableTextureDetection can crash IL2CPP games. "
                "Its hotkeys F8/F9/F10/F11 are what run_demosaic_action runs for you; never ask the user to press them.\n"
                "UniversalUnityDemosaics modules each have General/Mozaic search strings: slash-separated, case-insensitive substrings, e.g. mozaic/mosaic/censor; an empty item matches everything and hides the whole scene; anonGameTools drops empty items, but an empty value (\"\" or only slashes) is still written as asked and hides the whole scene too, so never set it empty. "
                "DumbRenderer disables renderers whose material or shader name (on IL2CPP also the object name) matches; CombinedMesh makes matching slots invisible on renderers with 2 or more materials; MaterialReplace swaps matching MeshRenderer materials for an Unlit one found in the scene; "
                "ShaderReplace swaps matching SkinnedMeshRenderer shaders for the one named in Shader replace/Replacement shader name (default Body, case-sensitive); DumbType disables Behaviour classes whose type name matches and needs a restart after a change; CubismModel strips matching Live2D materials when models are enabled.\n"
                "No plugin restores an object it already hid: after loosening a setting the scene must reload or the game restart.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("module"), described("string", QStringLiteral("Optional: one installed module name, e.g. \"Eikanya\"; omit for every installed demosaic module."))}
            });
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execDemosaicConfig(ctx.controller, false); };
        reg.registerTool(std::move(s));
    }

    // 5. set_demosaic_config
    {
        ToolSpec s;
        s.name = QStringLiteral("set_demosaic_config");
        s.domain = ToolDomain::App;
        s.schemaOrder = 280;
        s.displayLabelEn = QStringLiteral("Change demosaic settings");
        s.displayLabelZh = QStringLiteral("修改去马赛克设置");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return !ctx.gameDir.isEmpty() && ctx.supportsDemosaicConfigTools;
        };
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("demosaic-module-not-installed")) {
                return QStringLiteral("Pass one module name from get_demosaic_config's modules (listed in installed). Only demosaic modules anonGameTools installed in this game can be changed; other plugins' configs cannot.");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Change settings in the BepInEx config of one demosaic module anonGameTools installed in the selected game, e.g. {\"module\":\"Eikanya\",\"changes\":{\"Detection/MaterialNameKeywords\":\"mosaic,censored,pixel,mozic,mazic,moza,mzk\"}}. "
                "Keys are the Section/Key names from get_demosaic_config; give the full new value as text (for a keyword list, the whole list as one string, or an array of strings that anonGameTools joins with the list's separator; numbers and true/false also work). anonGameTools first shows the user a confirmation card with old → new values; then it records a restore point (\"Demosaic settings\", the user can restore to before it in the launch tab), "
                "writes the cfg keeping its comments (empty items in Mozaic search strings are dropped) and, with a connected game, makes the running plugin reload its config and reads every value back. "
                "Returns {changes:[{key,old,new,restart,outcome,kept?}],ignored?,reloadError?,hint?,warning?}: outcome applied-live (the running plugin uses it now and rescans), next-launch (restart-only key, no connected game, or the plugin is not loaded), "
                "rejected (the plugin refused the value and kept kept), reload-failed (the plugin could not reload its config; reloadError says why) or unknown (the game did not confirm the reload; check with get_demosaic_config). "
                "ignored lists keys that are not in this module's config and were not written; warning says when the module is not selected for the next launch (its config would then be removed). Report the outcome truthfully; already hidden objects are not restored. "
                "Use it only for demosaic module settings; it cannot change other plugins' configs, anonGameTools settings (set_settings) or which modules are installed (set_demosaic_modules).");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("module"), described("string", QStringLiteral("One installed module name from get_demosaic_config, e.g. \"Eikanya\" or \"DumbRenderer\"."))},
                {QStringLiteral("changes"), described("object", QStringLiteral("Map of Section/Key to the full new value, e.g. {\"General/RemoveMode\":\"Smart\",\"Scan/PeriodicScanInterval\":5}."))}
            }, QJsonArray{QStringLiteral("module"), QStringLiteral("changes")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execDemosaicConfig(ctx.controller, true); };
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmSetDemosaicConfig(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 6. launch_game
    {
        ToolSpec s;
        s.name = QStringLiteral("launch_game");
        s.domain = ToolDomain::App;
        s.schemaOrder = 290;
        s.displayLabelEn = QStringLiteral("Launch game");
        s.displayLabelZh = QStringLiteral("启动游戏");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm launch"), QStringLiteral("确认启动")};
        };
        s.confirmSummaryFn = [](const ToolContext &ctx) -> QJsonObject {
            const QJsonObject game = ctx.appState ? ctx.appState->value(QStringLiteral("game")).toObject() : QJsonObject{};
            return QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("launch_game")},
                {QStringLiteral("game"), game.value(QStringLiteral("name"))}
            };
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Launch the selected game with the current deploy options, the same as the Launch Game button on the launch tab. anonGameTools first shows the user a confirmation card. "
                "Use it only when the user wants to start the game and the app state shows a selected game; you cannot pick or browse for a game file. Game tools become available in a later request once the control connection is ready. No parameters.");
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execAppToolWithOptionalConfirm(ctx.controller, ctx.toolName, true); };
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmAppTool(ctx.controller, QStringLiteral("launch_game")); };
        reg.registerTool(std::move(s));
    }

    // 7. set_translation
    {
        ToolSpec s;
        s.name = QStringLiteral("set_translation");
        s.domain = ToolDomain::App;
        s.schemaOrder = 300;
        s.displayLabelEn = QStringLiteral("Switch translation");
        s.displayLabelZh = QStringLiteral("开关翻译");
        s.safetyTier = SafetyTier::T3;
        s.progressKind = ProgressKind::Mutation;
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Turn live translation on or off. With a connected game it switches translation for the current game right away; without one it sets the default for the next launch. "
                "If the app state shows translation.currentGame \"not-deployed\" the current game has no translation plugin and this cannot switch it. "
                "Use it when the user wants translation on or off, e.g. {\"enabled\":false}; do not use it to change translation settings such as the model (use set_settings).");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("enabled"), described("boolean", QStringLiteral("true = translation on, false = off, e.g. false."))}
            }, QJsonArray{QStringLiteral("enabled")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execAppToolWithOptionalConfirm(ctx.controller, ctx.toolName, false); };
        reg.registerTool(std::move(s));
    }

    // 8. set_settings
    {
        ToolSpec s;
        s.name = QStringLiteral("set_settings");
        s.domain = ToolDomain::App;
        s.schemaOrder = 310;
        s.displayLabelEn = QStringLiteral("Change settings");
        s.displayLabelZh = QStringLiteral("修改设置");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.secretArgKeys = {QStringLiteral("changes.Settings/api_key"), QStringLiteral("changes.Agent/api_key")};
        s.confirmSummaryFn = [](const ToolContext &ctx) -> QJsonObject {
            return QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("set_settings")},
                {QStringLiteral("changes"), SecretMaskingMiddleware::maskSecrets(ctx.args.value(QStringLiteral("changes")),
                    {QStringLiteral("Settings/api_key"), QStringLiteral("Agent/api_key")})}
            };
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Change app settings, the same as editing them on the settings page; keys are the Section/key names shown in the app state settings, e.g. {\"changes\":{\"Agent/model\":\"gpt-5\",\"Settings/port\":6801}}. "
                "anonGameTools first shows the user a confirmation card; changes are saved like any settings edit (Save button, game launch or app close). Unknown keys are reported back and not applied. "
                "Never put an API key value here: to set Settings/api_key or Agent/api_key call request_key_input; an empty string \"\" deletes a key. Do not use it for deploy switches (set_deploy_options) or live translation (set_translation).");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("changes"), described("object", QStringLiteral("Map of Section/key to the new value, e.g. {\"Agent/model\":\"gpt-5\",\"Settings/stream\":true}."))}
            }, QJsonArray{QStringLiteral("changes")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execAppToolWithOptionalConfirm(ctx.controller, ctx.toolName, true); };
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmAppTool(ctx.controller, QStringLiteral("set_settings")); };
        reg.registerTool(std::move(s));
    }

    // 9. request_key_input
    {
        ToolSpec s;
        s.name = QStringLiteral("request_key_input");
        s.domain = ToolDomain::Interaction;
        s.schemaOrder = 320;
        s.displayLabelEn = QStringLiteral("Enter key");
        s.displayLabelZh = QStringLiteral("输入密钥");
        s.safetyTier = SafetyTier::T0;
        s.confirmPolicy = ConfirmPolicy::KeyInputCard;
        s.emitWorkEvents = false;
        s.progressKind = ProgressKind::Interaction;
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Enter key"), QStringLiteral("输入密钥")};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Show the user a key input card where they type an API key themselves; anonGameTools saves it and you only get {\"state\":\"saved\",\"onDisk\":true} (onDisk false = in the settings field only, written to config.ini with Save, game launch or app close), {\"state\":\"failed\"} or {\"state\":\"cancelled\"}, never the key. "
                "Use it whenever an API key must be set or replaced; never ask the user to paste a key into the chat. target \"translation\" is the translation endpoint key (Settings/api_key), \"agent\" is this assistant's key (Agent/api_key).");
        };
        s.parametersBuilder = [](const ToolSchemaContext &ctx) {
            return makeParameters({
                {QStringLiteral("target"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("translation"), QStringLiteral("agent")}},
                    {QStringLiteral("description"), QStringLiteral("Which key the user types: \"translation\" (Settings/api_key) or \"agent\" (Agent/api_key), e.g. \"agent\".")}
                }},
                {QStringLiteral("reason"), described("string", QStringLiteral("One short sentence in %1 shown on the card, saying why the key is needed, e.g. (in English) \"The agent has no API key yet.\"").arg(ctx.replyLanguage()))}
            }, QJsonArray{QStringLiteral("target"), QStringLiteral("reason")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execRequestKeyInput(ctx.controller, ctx.args); };
        reg.registerTool(std::move(s));
    }

    // 10. read_run_log
    {
        ToolSpec s;
        s.name = QStringLiteral("read_run_log");
        s.domain = ToolDomain::App;
        s.schemaOrder = 330;
        s.displayLabelEn = QStringLiteral("Read run log");
        s.displayLabelZh = QStringLiteral("读取运行日志");
        s.safetyTier = SafetyTier::T0;
        s.progressKind = ProgressKind::Neutral;
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Read the app's run log as plain text (deploy, launch, translation and agent messages), optionally only the lines containing query (case-insensitive), e.g. {\"query\":\"error\"}. "
                "Long output keeps only the beginning and end. Use it to find out why something failed; do not use it for in-game values.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: keep only lines containing this text, case-insensitive, e.g. \"error\"."))}
            });
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execReadRunLog(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 11. ask_user
    {
        ToolSpec s;
        s.name = QStringLiteral("ask_user");
        s.domain = ToolDomain::Interaction;
        s.schemaOrder = 340;
        s.displayLabelEn = QStringLiteral("Ask you");
        s.displayLabelZh = QStringLiteral("询问你");
        s.safetyTier = SafetyTier::T0;
        s.emitWorkEvents = false;
        s.progressKind = ProgressKind::Interaction;
        s.errorHintFn = [](const QString &error, int lang) -> QString {
            if (error == QLatin1String("question-required")) {
                return QStringLiteral("ask_user needs a non-empty string argument question, written in the reply language, e.g. {\"question\":\"%1\"}.").arg(unity_agent_detail::questionExample(lang));
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &ctx) {
            return QStringLiteral(
                "Ask the user one short question in %1 and wait for the answer. Use it when you still cannot tell the target or intent after reading and comparing yourself, "
                "or when the search is not making progress (about 3 keywords or approaches came back empty or irrelevant, or no evidence-based lead is left): then summarise in 1–2 sentences what you tried "
                "and offer options such as keep searching, give more detail (e.g. the name or value shown on screen) or stop. "
                "Offer readable options with current values, without full type names or object ids.").arg(ctx.replyLanguage());
        };
        s.parametersBuilder = [](const ToolSchemaContext &ctx) {
            return makeParameters({
                {QStringLiteral("question"), described("string", QStringLiteral("A short question for the user in %1, e.g. \"%2\"")
                    .arg(ctx.replyLanguage(), unity_agent_detail::questionExample(ctx.lang)))}
            }, QJsonArray{QStringLiteral("question")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execAskUser(ctx.controller, ctx.args); };
        reg.registerTool(std::move(s));
    }
}

} // namespace agt::agent::detail
