// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/ToolSpecRegistration.h"
#include "detail/UnityAgentControllerInternal.h"

#include <QRegularExpression>
#include <cmath>

namespace agt::agent::detail {

void registerBridgeActionToolSpecs(ToolRegistry &reg)
{
    const auto routed = [](ToolContext &ctx) {
        const QString route = ToolRegistry::instance().routeFor(ctx.toolName);
        ControllerAccess::execBridgeRoutedTool(ctx.controller, ctx.toolName, route);
    };

    // 1. apply_game_cheats (order 50)
    {
        ToolSpec s;
        s.name = QStringLiteral("apply_game_cheats");
        s.schemaOrder = 50;
        s.displayLabelEn = QStringLiteral("Apply game cheats");
        s.displayLabelZh = QStringLiteral("应用游戏修改");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/cheats/apply");
        s.bridgeStage = QStringLiteral("cheats-apply");
        s.requiredCapabilities = {QStringLiteral("cheats"), QStringLiteral("cheats.apply"), QStringLiteral("methods.hook")};
        s.capabilityMatchMode = CapabilityMatchMode::Any;
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm game cheats"), QStringLiteral("确认应用游戏修改")};
        };
        s.confirmSummaryFn = [](const ToolContext &ctx) -> QJsonObject {
            const auto actions = ctx.args.value(QStringLiteral("actions")).toArray();
            return QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("apply_game_cheats")},
                {QStringLiteral("actions"), actions},
                {QStringLiteral("count"), actions.size()}
            };
        };
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("cheat-actions-required")) {
                return QStringLiteral("apply_game_cheats needs a non-empty actions array.");
            }
            if (error == QLatin1String("unsupported-cheat-action")) {
                return QStringLiteral("This apply_game_cheats action type is not supported by the active game backend. Use batch-write, freeze, unfreeze, or clear-all (plus noclip on RPG Maker Web CDP, or hook/teleport on Unity).");
            }
            if (error == QLatin1String("no-teleport-history")) {
                return QStringLiteral("There is no previous teleport position in this session to return to.");
            }
            if (error == QLatin1String("unsupported-return-type")) {
                return QStringLiteral("Constant return-value hooks only support bool, int, float, double, and string return types; omit returnValue to skip with default return.");
            }
            if (error == QLatin1String("freeze-mode-requires-numeric")) {
                return QStringLiteral("Freeze modes min and max require a numeric field; use mode exact for non-numeric values.");
            }
            if (error == QLatin1String("hook-failed")) {
                return QStringLiteral("This method cannot be intercepted (Harmony patching failed). Do not retry the same method; use another way, such as changing the related value with write_member.");
            }
            if (error == QLatin1String("game-method-required")) {
                return QStringLiteral("Only the game's own methods can be intercepted, not engine methods such as SetActive. Pick a method with a clear purpose on a game type, or use write_member instead.");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Apply one or more live cheat actions in a single batch under one confirmation card: batch-write (set/add member or path with readback), freeze (keep value at exact/min/max every frame), unfreeze, hook (skip or force constant bool/int/float/double/string returnValue on a registered game method, or enabled:false to unhook), noclip (disable/restore 2D and 3D colliders and gravity with exact original restoration), teleport (safe teleport with CharacterController toggle, NavMeshAgent.Warp, and Rigidbody velocity zeroing to coordinates or targetObjectId + offset), teleport-back (undo last teleport), and clear-all (remove all freezes, hooks, teleport history and restore noclip). "
                "All dynamic cheats (freezes, noclip, hooks) are automatically cleaned up when the session closes.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            const QJsonObject vec3{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("description"), QStringLiteral("3D vector with numeric x, y, z coordinates.")},
                {QStringLiteral("properties"), QJsonObject{
                    {QStringLiteral("x"), described("number", QStringLiteral("X coordinate."))},
                    {QStringLiteral("y"), described("number", QStringLiteral("Y coordinate."))},
                    {QStringLiteral("z"), described("number", QStringLiteral("Z coordinate."))}
                }}
            };
            const QJsonObject cheatAction{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("properties"), QJsonObject{
                    {QStringLiteral("type"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("enum"), QJsonArray{QStringLiteral("batch-write"), QStringLiteral("freeze"), QStringLiteral("unfreeze"), QStringLiteral("hook"), QStringLiteral("noclip"), QStringLiteral("teleport"), QStringLiteral("teleport-back"), QStringLiteral("clear-all")}},
                        {QStringLiteral("description"), QStringLiteral("Which cheat operation to run.")}
                    }},
                    {QStringLiteral("objectId"), described("string", QStringLiteral("Target objectId observed in this session; optional for unfreeze, teleport-back, clear-all, or disabling noclip/hook."))},
                    {QStringLiteral("member"), described("string", QStringLiteral("Single member name for batch-write, freeze, or unfreeze."))},
                    {QStringLiteral("path"), pathProp()},
                    {QStringLiteral("operation"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("enum"), QJsonArray{QStringLiteral("set"), QStringLiteral("add")}},
                        {QStringLiteral("description"), QStringLiteral("Write operation for batch-write: set or add (default set).")}
                    }},
                    {QStringLiteral("mode"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("enum"), QJsonArray{QStringLiteral("exact"), QStringLiteral("min"), QStringLiteral("max")}},
                        {QStringLiteral("description"), QStringLiteral("Freeze mode for freeze: exact (lock value), min (floor), or max (ceiling); default exact.")}
                    }},
                    {QStringLiteral("value"), described("object", QStringLiteral("Target value for batch-write or freeze, e.g. {\"text\":\"9999\"}."))},
                    {QStringLiteral("freezeId"), described("string", QStringLiteral("Optional freezeId returned by freeze or inspect_player_and_world for unfreeze."))},
                    {QStringLiteral("all"), described("boolean", QStringLiteral("Optional: true to remove all freezes in unfreeze."))},
                    {QStringLiteral("methodId"), described("string", QStringLiteral("Registered methodId from inspect_player_and_world or inspect_object for hook."))},
                    {QStringLiteral("enabled"), described("boolean", QStringLiteral("Enable or disable flag for hook or noclip (default true)."))},
                    {QStringLiteral("returnValue"), described("string", QStringLiteral("Optional constant return value for hook on bool/int/float/double/string methods; omit to skip with default return."))},
                    {QStringLiteral("position"), vec3},
                    {QStringLiteral("targetObjectId"), described("string", QStringLiteral("Optional landmark or target objectId to teleport to instead of explicit position."))},
                    {QStringLiteral("offset"), vec3}
                }},
                {QStringLiteral("required"), QJsonArray{QStringLiteral("type")}}
            };
            return makeParameters({
                {QStringLiteral("actions"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("array")},
                    {QStringLiteral("items"), cheatAction},
                    {QStringLiteral("description"), QStringLiteral("Non-empty batch of cheat actions executed together under a single confirmation card.")}
                }}
            }, QJsonArray{QStringLiteral("actions")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execApplyGameCheats(ctx.controller); };
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmApplyGameCheats(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 2. apply_demosaic_live (order 70)
    {
        ToolSpec s;
        s.name = QStringLiteral("apply_demosaic_live");
        s.schemaOrder = 70;
        s.displayLabelEn = QStringLiteral("Apply live demosaic");
        s.displayLabelZh = QStringLiteral("实时去马赛克");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/mosaic/apply");
        s.bridgeStage = QStringLiteral("mosaic-apply");
        s.requiredCapabilities = {QStringLiteral("mosaic"), QStringLiteral("mosaic.basic")};
        s.capabilityMatchMode = CapabilityMatchMode::Any;
        s.confirmTitleBuilder = [](const QJsonObject &summary) -> BilingualTitle {
            if (summary.value(QStringLiteral("revert")).toBool()) {
                return {QStringLiteral("Confirm demosaic revert"), QStringLiteral("确认撤销去马赛克")};
            }
            return {QStringLiteral("Confirm live demosaic"), QStringLiteral("确认实时去马赛克")};
        };
        s.confirmSummaryFn = [](const ToolContext &ctx) -> QJsonObject {
            QJsonObject summary{{QStringLiteral("tool"), QStringLiteral("apply_demosaic_live")}};
            if (ctx.args.value(QStringLiteral("revert")).toBool()) {
                summary[QStringLiteral("revert")] = true;
                if (!ctx.args.value(QStringLiteral("batchId")).toString().isEmpty()) summary[QStringLiteral("batchId")] = ctx.args.value(QStringLiteral("batchId"));
                if (ctx.args.value(QStringLiteral("all")).toBool()) summary[QStringLiteral("all")] = true;
            } else {
                const auto actions = ctx.args.value(QStringLiteral("actions")).toArray();
                summary[QStringLiteral("actions")] = actions;
                summary[QStringLiteral("count")] = actions.size();
            }
            return summary;
        };
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("actions-required")) {
                return QStringLiteral("apply_demosaic_live needs a non-empty actions array or {\"revert\":true}.");
            }
            if (error == QLatin1String("nothing-to-revert") || error == QLatin1String("batch-not-found")) {
                return QStringLiteral("There is no matching live demosaic batch in the current session undo stack.");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Apply a batch of live demosaic actions in the running game under a single confirmation card, with readback verification and session undo, or revert a previous live batch. "
                "Modes: disable-renderer (set Renderer/Graphic enabled=false), disable-object (GameObject.SetActive(false)), transparent-slot (replace one material slot via materialIndex with a transparent material), "
                "zero-shader-prop (set a numeric shader property to value, default 0), disable-keyword (disable a material shader keyword), set-switch (set a component switch field/property, an RPG Maker switchId, or a Ren'Py store/persistent variable via value, default false/0), "
                "hide-picture (hide an RPG Maker picture overlay by pictureId or objectId), disable-camera-effect (set a camera post-process Behaviour enabled=false). Set revert:true (optionally with batchId or all:true) to undo previous live demosaic changes.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            const QJsonObject actionItem{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("properties"), QJsonObject{
                    {QStringLiteral("mode"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("enum"), QJsonArray{QStringLiteral("disable-renderer"), QStringLiteral("disable-object"), QStringLiteral("transparent-slot"), QStringLiteral("zero-shader-prop"), QStringLiteral("disable-keyword"), QStringLiteral("set-switch"), QStringLiteral("hide-picture"), QStringLiteral("disable-camera-effect")}},
                        {QStringLiteral("description"), QStringLiteral("Which live demosaic operation to perform.")}
                    }},
                    {QStringLiteral("objectId"), objectIdProp()},
                    {QStringLiteral("switchId"), described("integer", QStringLiteral("Optional: numeric RPG Maker switch ID for set-switch (e.g. from query_game_database or inspect_demosaic_scene)."))},
                    {QStringLiteral("pictureId"), described("integer", QStringLiteral("Optional: numeric RPG Maker picture ID for hide-picture (e.g. from inspect_demosaic_scene)."))},
                    {QStringLiteral("materialIndex"), described("integer", QStringLiteral("Optional: 0-based material slot index for transparent-slot, zero-shader-prop or disable-keyword."))},
                    {QStringLiteral("property"), described("string", QStringLiteral("Shader property name for zero-shader-prop, e.g. \"_MosaicSize\"."))},
                    {QStringLiteral("keyword"), described("string", QStringLiteral("Shader keyword for disable-keyword, e.g. \"_MOSAIC_ON\"."))},
                    {QStringLiteral("member"), described("string", QStringLiteral("Field or property name for set-switch, e.g. \"enableMosaic\"."))},
                    {QStringLiteral("value"), described("string", QStringLiteral("Optional target value for zero-shader-prop (default 0) or set-switch (default false/0)."))}
                }},
                {QStringLiteral("required"), QJsonArray{QStringLiteral("mode")}}
            };
            return makeParameters({
                {QStringLiteral("actions"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("array")},
                    {QStringLiteral("items"), actionItem},
                    {QStringLiteral("description"), QStringLiteral("Batch of live demosaic actions to execute under one confirmation card.")}
                }},
                {QStringLiteral("revert"), described("boolean", QStringLiteral("Optional: true to undo a previous live demosaic batch instead of applying new actions."))},
                {QStringLiteral("batchId"), described("string", QStringLiteral("Optional: with revert:true, specific batchId to undo; omit to revert the latest batch."))},
                {QStringLiteral("all"), described("boolean", QStringLiteral("Optional: with revert:true, true to undo every live demosaic batch in this session."))}
            });
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execApplyDemosaicLive(ctx.controller); };
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmApplyDemosaicLive(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 3. write_member (order 100)
    {
        ToolSpec s;
        s.name = QStringLiteral("write_member");
        s.schemaOrder = 100;
        s.displayLabelEn = QStringLiteral("Change value");
        s.displayLabelZh = QStringLiteral("修改数值");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/objects/write");
        s.bridgeStage = QStringLiteral("write");
        s.requiredCapabilities = {QStringLiteral("members.write")};
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("member-not-observed-or-readonly")) {
                return QStringLiteral("The target member was not confirmed writable in the inspect result, so it cannot be written. Call inspect_object first to confirm the member and whether it is writable.");
            }
            if (error == QLatin1String("invalid-write-contract")) {
                return QStringLiteral("write_member needs operation set or add, and value must be one of {\"text\":…} / {\"null\":true} / {\"objectId\":…}.");
            }
            if (error == QLatin1String("collection-entry-not-observed")) {
                return QStringLiteral("The first step of a collection path must be a key or index that appeared in the inspect result.");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Change a member or collection entry whose writable is true on an inspected object (member/path as in read_member). value is {\"text\":\"9999\"} (integers and decimals both as text to keep precision), {\"null\":true} or {\"objectId\":\"...\"}; operation is set (set to) or add (add to). For a multi-step path only the first step needs to appear in members (it may be read-only) and the last step must be writable, e.g. [\"transform\",\"position\",\"x\"] to change a position (teleport). anonGameTools first shows the user a confirmation card; after confirmation it reads before writing, writes, and reads back independently. If the member is read-only, stale or the type does not match, do not guess a workaround; when the result is unknown, never replay.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("objectId"), objectIdProp()},
                {QStringLiteral("path"), pathProp()},
                {QStringLiteral("member"), described("string", QStringLiteral("A single member name taken from inspect_object's members, e.g. \"gold\"; give either this or path."))},
                {QStringLiteral("value"), valueProp()},
                {QStringLiteral("operation"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("set"), QStringLiteral("add")}},
                    {QStringLiteral("description"), QStringLiteral("set = set the member to value, add = add value to the current value, e.g. \"set\".")}
                }}
            }, QJsonArray{QStringLiteral("objectId"), QStringLiteral("value"), QStringLiteral("operation")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execWriteMember(ctx.controller); };
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmWriteMember(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 4. invoke_method (order 160)
    {
        ToolSpec s;
        s.name = QStringLiteral("invoke_method");
        s.schemaOrder = 160;
        s.displayLabelEn = QStringLiteral("Call method");
        s.displayLabelZh = QStringLiteral("调用方法");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/objects/invoke");
        s.bridgeStage = QStringLiteral("invoke");
        s.requiredCapabilities = {QStringLiteral("methods.invoke")};
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm call"), QStringLiteral("确认调用")};
        };
        s.confirmSummaryFn = [](const ToolContext &ctx) -> QJsonObject {
            const QString objectId = ctx.args.value(QStringLiteral("objectId")).toString();
            const QString methodId = ctx.args.value(QStringLiteral("methodId")).toString();
            const QJsonObject insp = ctx.lookupInspection ? ctx.lookupInspection(objectId) : QJsonObject{};
            QString methodName = methodId;
            for (const auto &item : insp.value(QStringLiteral("methods")).toArray()) {
                if (item.toObject().value(QStringLiteral("methodId")).toString() == methodId) {
                    methodName = item.toObject().value(QStringLiteral("name")).toString(methodId);
                }
            }
            return QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("invoke_method")},
                {QStringLiteral("targetType"), unity_agent_detail::shortTypeName(insp.value(QStringLiteral("type")).toString())},
                {QStringLiteral("methodName"), methodName},
                {QStringLiteral("arguments"), ctx.args.value(QStringLiteral("arguments"))}
            };
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Call an existing method returned by inspect_object: pass methodId unchanged, parameterTypes as that method's parameters array unchanged, and arguments as values in order (same format as write_member's value). Call static methods through the static-type entry returned by find_objects; non-game types and ref/out parameters are not supported. anonGameTools first shows the user a confirmation card; returns {value,state}; running the method does not mean the game effect happened. Do not call save, quit or other unrelated methods to change a value.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("objectId"), objectIdProp()},
                {QStringLiteral("methodId"), described("string", QStringLiteral("The methodId returned by inspect_object, copied exactly, e.g. \"m1\"."))},
                {QStringLiteral("parameterTypes"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("array")},
                    {QStringLiteral("items"), stringType()},
                    {QStringLiteral("description"), QStringLiteral("That method's parameters array unchanged, e.g. [\"System.Int32\"]; [] for no parameters.")}
                }},
                {QStringLiteral("arguments"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("array")},
                    {QStringLiteral("items"), valueProp()},
                    {QStringLiteral("description"), QStringLiteral("Values in parameter order, same format as write_member's value, e.g. [{\"text\":\"100\"}]; [] for no parameters.")}
                }}
            }, QJsonArray{QStringLiteral("objectId"), QStringLiteral("methodId"), QStringLiteral("parameterTypes"), QStringLiteral("arguments")});
        };
        s.handler = routed;
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmBridgeRoute(ctx.controller, QStringLiteral("/objects/invoke"), QStringLiteral("invoke")); };
        reg.registerTool(std::move(s));
    }

    // 5. set_game_speed (order 170)
    {
        ToolSpec s;
        s.name = QStringLiteral("set_game_speed");
        s.schemaOrder = 170;
        s.displayLabelEn = QStringLiteral("Set game speed");
        s.displayLabelZh = QStringLiteral("设置游戏速度");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/time/scale");
        s.bridgeStage = QStringLiteral("command");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            const auto *desc = agt::detect::findEngineDescriptorForProfile(ctx.activeEngineProfile);
            return ctx.hasCap("timeScale")
                || (ctx.caps.isEmpty() && desc && desc->usesNativeMemoryConsoleMode && ctx.activeEnginePid > 0);
        };
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm speed change"), QStringLiteral("确认调整速度")};
        };
        s.confirmSummaryFn = [](const ToolContext &ctx) -> QJsonObject {
            return QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("set_game_speed")},
                {QStringLiteral("multiplier"), ctx.args.value(QStringLiteral("multiplier"))}
            };
        };
        s.argMapper = [](const QJsonObject &args, QString *errOut, QJsonObject *extraOut) -> QJsonObject {
            const QJsonValue multVal = args.value(QStringLiteral("multiplier"));
            const double rawMult = multVal.toDouble(-1.0);
            if (!multVal.isDouble() || !std::isfinite(rawMult) || rawMult <= 0.0) {
                if (errOut) *errOut = QStringLiteral("invalid-multiplier");
                if (extraOut) {
                    (*extraOut)[QStringLiteral("hint")] = QStringLiteral("set_game_speed requires a positive finite numeric multiplier, e.g. {\"multiplier\":2.0}.");
                }
                return {};
            }
            return args;
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Set the game speed multiplier (1 is normal; the UI slider range is 0.1–8). A confirmation card appears first. "
                "Use it when the user clearly wants to speed up, slow down or return to normal speed; do not use it for queries, changing values, demosaic or other tasks, and do not call it on your own guess (e.g. \"to speed up loading\"). "
                "1 restores normal speed; the game's own pause is kept (it stays paused while paused and runs at the new multiplier after resuming). Returns {multiplier,gameBase,timeScale}; timeScale is the game's current actual value.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("multiplier"), described("number", QStringLiteral("Speed multiplier, 1 is normal speed, e.g. 2 for double speed, 0.5 for half speed; pass 1 to restore normal speed."))}
            }, QJsonArray{QStringLiteral("multiplier")});
        };
        s.handler = routed;
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmSetGameSpeed(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 6. send_game_command (order 210)
    {
        ToolSpec s;
        s.name = QStringLiteral("send_game_command");
        s.schemaOrder = 210;
        s.displayLabelEn = QStringLiteral("Send game command");
        s.displayLabelZh = QStringLiteral("发送游戏命令");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/cmd");
        s.bridgeStage = QStringLiteral("command");
        s.requiredCapabilities = {QStringLiteral("gameConsole")};
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm command"), QStringLiteral("确认发送命令")};
        };
        s.confirmSummaryFn = [](const ToolContext &ctx) -> QJsonObject {
            return QJsonObject{
                {QStringLiteral("tool"), QStringLiteral("send_game_command")},
                {QStringLiteral("cmd"), ctx.args.value(QStringLiteral("cmd"))}
            };
        };
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("entry-not-observed")) {
                return QStringLiteral("This consoleId is not in this session's capability list. Use an id from the capability list.");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Submit the game's own command text to one in-game command console (consoleId) listed in the current capabilities. Pick command names from that console's commands in the capabilities (a {name,description?} list; the system prompt also lists the names; when there are many they are grouped by prefix — call get_capabilities with query for exact names and descriptions); never invent generic commands; if unsure how to use it, send \"help\" first. anonGameTools first shows the user a confirmation card; returns {state:\"submitted\",output:[...]}, where output is the game log lines captured while the command ran (Quantum Console also appends the return value) and may be empty (async commands print later); "
                "when output is too long only the beginning and end are kept, with one line in the middle stating how many lines and characters were omitted (the full output is in the run log); if you need the middle, use a more specific command. Submitted does not mean the command took effect; after changing a value, verify it with read_member or similar tools. When not to use: to change a specific value prefer write_member (it reads back to verify); do not send commands that are not in the list.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &ctx) {
            QJsonArray ids;
            for (const auto &entry : ctx.requestCaps.value(QStringLiteral("gameConsoles")).toArray()) {
                ids.append(entry.toObject().value(QStringLiteral("consoleId")));
            }
            const QString exampleId = ids.isEmpty() ? QStringLiteral("console") : ids.at(0).toString();
            return makeParameters({
                {QStringLiteral("consoleId"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), ids},
                    {QStringLiteral("description"), QStringLiteral("A consoleId listed in the current capabilities; choose only from the allowed values, e.g. \"%1\".").arg(exampleId)}
                }},
                {QStringLiteral("cmd"), described("string", QStringLiteral("The game's own command text, e.g. \"help\"; do not invent commands."))}
            }, QJsonArray{QStringLiteral("consoleId"), QStringLiteral("cmd")});
        };
        s.handler = routed;
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmBridgeRoute(ctx.controller, QStringLiteral("/cmd"), QStringLiteral("command")); };
        reg.registerTool(std::move(s));
    }

    // 7. run_demosaic_action (order 230) — narrowed to Eikanya T3 diagnostics only (ZERO scan-candidates)
    {
        ToolSpec s;
        s.name = QStringLiteral("run_demosaic_action");
        s.schemaOrder = 230;
        s.displayLabelEn = QStringLiteral("Run demosaic scan");
        s.displayLabelZh = QStringLiteral("运行去马赛克诊断");
        s.safetyTier = SafetyTier::T3;
        s.progressKind = ProgressKind::Neutral;
        s.bridgeRoute = QStringLiteral("/demosaic/action");
        s.requiredCapabilities = {QStringLiteral("demosaic.actions")};
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("eikanya-not-running") || error == QLatin1String("eikanya-not-loaded")) {
                return QStringLiteral("Eikanya Demosaic is not running in this game. Use inspect_demosaic_scene and get_demosaic_config's log instead.");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Run Eikanya Demosaic's own diagnostics in the connected game (what its hotkeys do), so the user never presses keys: "
                "dump-switches (F9: mosaic switch components such as LIDPenetrator with their field values and target materials), rescan (F10: forget what was processed and scan the whole scene again, e.g. after set_demosaic_config), "
                "export-scene (F11: every renderer as GO | Material | Shader | Mesh, written to the log over the next frames; read it with get_demosaic_config), status (counts only). "
                "Returns {action,output:[log lines written during the call],processed:{renderers,cameraEffects,decals},scanning}; processed counts what Eikanya handled since its last reset (rescan resets it and scans over the next frames, so check status again after a moment). "
                "Use inspect_demosaic_scene for general candidate inspection; use run_demosaic_action only for Eikanya-specific diagnostics.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("action"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("dump-switches"), QStringLiteral("rescan"), QStringLiteral("export-scene"), QStringLiteral("status")}},
                    {QStringLiteral("description"), QStringLiteral("Which Eikanya diagnostic to run, e.g. \"rescan\" or \"dump-switches\".")}
                }}
            }, QJsonArray{QStringLiteral("action")});
        };
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, const QString &) {
            const QJsonArray output = result.value(QStringLiteral("output")).toArray();
            if (output.isEmpty()) return true;
            static const QRegularExpression kZeroResultLine(
                QStringLiteral(R"(\b0\s+(?:candidates|switches)\b)"), QRegularExpression::CaseInsensitiveOption);
            for (const QJsonValue &v : output) {
                const QString line = v.toString().trimmed();
                if (line.isEmpty()) continue;
                if (line.contains(kZeroResultLine)
                    || line.contains(QStringLiteral("no candidates"), Qt::CaseInsensitive)
                    || line.contains(QStringLiteral("no mosaic switches"), Qt::CaseInsensitive)
                    || line.contains(QStringLiteral("nothing found"), Qt::CaseInsensitive)) {
                    continue;
                }
                return false;
            }
            return true;
        };
        reg.registerTool(std::move(s));
    }
}

} // namespace agt::agent::detail
