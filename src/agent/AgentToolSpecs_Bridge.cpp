// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/ToolSpecRegistration.h"
#include "detail/UnityAgentControllerInternal.h"

namespace agt::agent::detail {

namespace {

bool isCandidateListEmpty(const QJsonObject &, const QJsonObject &result, GameBackendKind)
{
    return result.value(QStringLiteral("candidates")).toArray().isEmpty()
        && result.value(QStringLiteral("playerPrefs")).toObject().value(QStringLiteral("entries")).toArray().isEmpty()
        && result.value(QStringLiteral("uiMatches")).toArray().isEmpty();
}

} // namespace

void registerBridgeToolSpecs(ToolRegistry &reg)
{
    const auto routed = [](ToolContext &ctx) {
        const QString route = ToolRegistry::instance().routeFor(ctx.toolName);
        ControllerAccess::execBridgeRoutedTool(ctx.controller, ctx.toolName, route);
    };

    // 1. find_game_stat (order 20)
    {
        ToolSpec s;
        s.name = QStringLiteral("find_game_stat");
        s.schemaOrder = 20;
        s.displayLabelEn = QStringLiteral("Find game stats");
        s.displayLabelZh = QStringLiteral("定位游戏数值");
        s.progressKind = ProgressKind::BroadExplore;
        s.bridgeRoute = QStringLiteral("/stats/find");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("values.search"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "One-shot ranked locator for game stats, resources, unlocks and hidden fields across live MonoBehaviours, loaded ScriptableObjects, initialized static classes, and live UI text labels (read-only, no getters invoked). "
                "Supports 13 built-in EN+JP romaji synonym categories (currency, hp, mp, stamina, ammo, level, exp, stats, inventory, gallery, affection, flags, time), depth-5 nested traversal, Nullable<T> and ReactiveProperty/wrapper unwrapping, inherited private fields, auto-property backing fields, nested dictionaries, read-only ACTk Obscured* XOR decoding, currentValue exact/float-tolerance/%-and-0..1-ratio filtering, previousSearchId narrowing, automatic UI label-to-value bridge for obfuscated games, and optional host Windows Registry PlayerPrefs attachment (includePlayerPrefs:true). "
                "Returns {searchId,totalMatched,narrowed,candidates:[{objectId,type,name,source,path,value,valueType,writable,score,reason,matchedVia?,siblings}],uiMatches?:[{text,objectName,parentName,extractedValue,isPercent}],playerPrefs?}. "
                "Verified writable paths are pre-registered so you can call write_member directly on the returned objectId and path without an intermediate inspect_object round (confirmation card and read-back verification still apply).");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("category"), described("string", QStringLiteral("Optional: one of the 13 built-in stat categories: currency, hp, mp, stamina, ammo, level, exp, stats, inventory, gallery, affection, flags, time."))},
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: additional English, Japanese romaji, or Chinese keyword, e.g. \"gold\" or \"okane\"."))},
                {QStringLiteral("currentValue"), described("string", QStringLiteral("Optional: current value shown on screen for exact (integers/booleans), float-tolerance, or percent/0..1-ratio filtering, e.g. \"1200\", \"75.0\", or \"37.7%\"."))},
                {QStringLiteral("previousSearchId"), described("string", QStringLiteral("Optional: the searchId returned by an earlier find_game_stat call to re-read and narrow those candidates after the in-game value changes."))},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: maximum ranked candidates to return, default 25."))},
                {QStringLiteral("includePlayerPrefs"), described("boolean", QStringLiteral("Optional: true to also attach decoded Windows Registry PlayerPrefs entries matching query from the host game key, default false."))}
            });
        };
        s.isEmptyResultPred = isCandidateListEmpty;
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 2. inspect_game_progression (order 30)
    {
        ToolSpec s;
        s.name = QStringLiteral("inspect_game_progression");
        s.schemaOrder = 30;
        s.displayLabelEn = QStringLiteral("Inspect game progression");
        s.displayLabelZh = QStringLiteral("读取游戏进度与条件");
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/progression/inspect");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("progression"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "One-shot read-only data-layer progression, story, ending, achievement, and condition inspector combining in-game Bridge scans and host-side storage: "
                "expands nested Dictionary/List progression state and GetCurrentPlayData providers up to maxDepth, scans loaded ScriptableObject condition/achievement/quest tables and TextAsset dialogue/script texts matching query, "
                "and merges host-side Windows Registry PlayerPrefs (decoding Unity _h<digits> hash suffixes and REG_DWORD/REG_QWORD/REG_SZ/UTF-8 REG_BINARY values) plus small readable plain-text save/config/script files in LocalLow and StreamingAssets (skipping UnityFS and binary files).");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: case-insensitive keyword to filter progression state, condition assets, text assets, PlayerPrefs, and readable save/config files, e.g. \"ending\" or \"achievement\"."))},
                {QStringLiteral("maxDepth"), described("integer", QStringLiteral("Optional: maximum nesting depth when expanding dictionaries/lists/objects, default 3 (1-5)."))},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: maximum entries per section, default 25."))},
                {QStringLiteral("includeAssets"), described("boolean", QStringLiteral("Optional: include ScriptableObject condition tables and TextAsset scripts, default true."))},
                {QStringLiteral("includePlayData"), described("boolean", QStringLiteral("Optional: include GetCurrentPlayData providers, default true."))},
                {QStringLiteral("includePlayerPrefs"), described("boolean", QStringLiteral("Optional: include host Windows Registry PlayerPrefs decoded from HKCU\\Software\\<company>\\<product>, default true."))},
                {QStringLiteral("includeSaveFiles"), described("boolean", QStringLiteral("Optional: include small readable plain-text save/config files from LocalLow and StreamingAssets, default true."))}
            });
        };
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, GameBackendKind backendKind) {
            return backendKind == GameBackendKind::Unity
                && result.value(QStringLiteral("playData")).toArray().isEmpty()
                && result.value(QStringLiteral("progressionStates")).toArray().isEmpty()
                && result.value(QStringLiteral("conditionAssets")).toArray().isEmpty()
                && result.value(QStringLiteral("textAssets")).toArray().isEmpty()
                && result.value(QStringLiteral("playerPrefs")).toObject().value(QStringLiteral("entries")).toArray().isEmpty()
                && result.value(QStringLiteral("saveFiles")).toObject().value(QStringLiteral("files")).toArray().isEmpty();
        };
        s.handler = [](ToolContext &ctx) { ctx.sendBridge(QStringLiteral("/progression/inspect"), ctx.args, QStringLiteral("progression-inspect")); };
        reg.registerTool(std::move(s));
    }

    // 3. inspect_player_and_world (order 40)
    {
        ToolSpec s;
        s.name = QStringLiteral("inspect_player_and_world");
        s.schemaOrder = 40;
        s.displayLabelEn = QStringLiteral("Inspect player & world");
        s.displayLabelZh = QStringLiteral("查看玩家与世界");
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/world/inspect");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("cheats"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "One-shot read-only player and world diagnostic for the running game (Mono and IL2CPP): locates the player GameObject, world position, attached 2D/3D physics and NavMesh components, combat/consume method candidates (with registered methodIds ready for hooking), scene landmarks with positions and distances, and active cheat state (freezes, noclip, hooks, teleport history). "
                "Use it before noclip, teleport, god-mode hooks, or combat cheats.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: case-insensitive keyword to prioritize matching player objects, landmarks, or combat methods, e.g. \"boss\" or \"shop\"."))},
                {QStringLiteral("landmarkLimit"), described("integer", QStringLiteral("Optional: maximum number of scene landmarks to return, default 25."))},
                {QStringLiteral("methodLimit"), described("integer", QStringLiteral("Optional: maximum number of combat/consume method candidates to return, default 25."))}
            });
        };
        s.handler = [](ToolContext &ctx) { ctx.sendBridge(QStringLiteral("/world/inspect"), ctx.args, QStringLiteral("world-inspect")); };
        reg.registerTool(std::move(s));
    }

    // 4. apply_game_cheats (order 50)
    {
        ToolSpec s;
        s.name = QStringLiteral("apply_game_cheats");
        s.schemaOrder = 50;
        s.displayLabelEn = QStringLiteral("Apply game cheats");
        s.displayLabelZh = QStringLiteral("应用游戏修改");
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/cheats/apply");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return ctx.hasCap("cheats") || ctx.hasCap("cheats.apply");
        };
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm game cheats"), QStringLiteral("确认应用游戏修改")};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Apply one or more live cheat actions in a single batch under one confirmation card: batch-write (set/add member or path with readback), freeze (keep value at exact/min/max every frame), unfreeze, hook (skip or force constant bool/int/float/double/string returnValue on a registered game method), noclip (disable/restore 2D and 3D colliders and gravity with exact original restoration), teleport (safe teleport with CharacterController toggle, NavMeshAgent.Warp, and Rigidbody velocity zeroing to coordinates or targetObjectId + offset), teleport-back (undo last teleport), and clear-all (remove all freezes, hooks, teleport history and restore noclip). "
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

    // 5. inspect_demosaic_scene (order 60)
    {
        ToolSpec s;
        s.name = QStringLiteral("inspect_demosaic_scene");
        s.schemaOrder = 60;
        s.displayLabelEn = QStringLiteral("Inspect mosaic scene");
        s.displayLabelZh = QStringLiteral("诊断马赛克场景");
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/mosaic/inspect");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("mosaic"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "One-shot multi-signal mosaic diagnostic for the running game (Mono and IL2CPP): scans renderers, UI graphics, material slots, shader properties, shader keywords, camera post-processing effects and game switch components (such as enableMosaic), returns a scene overview with Eikanya status, strongCount, weakIgnoredCount, uniqueShadersScanned, topShaders, and assessment (\"no-runtime-mosaic-detected\" when strongCount == 0), and merges the installed demosaic module configs and demosaic log lines. "
                "Read-only; returned objectIds are registered and renderer/switch descriptors are pre-cached so you can immediately call apply_demosaic_live or write_member without extra inspect_object rounds.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: extra case-insensitive keyword to match object, material, shader or component names, e.g. \"cens\"."))},
                {QStringLiteral("includeAll"), described("boolean", QStringLiteral("Optional: true to also include low-confidence heuristic matches, default false."))},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: maximum candidates per category, default 50."))}
            });
        };
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, GameBackendKind) {
            if (result.contains(QStringLiteral("strongCount"))) {
                return result.value(QStringLiteral("strongCount")).toInt(0) == 0;
            }
            const bool listsEmpty = result.value(QStringLiteral("renderers")).toArray().isEmpty()
                && result.value(QStringLiteral("cameraEffects")).toArray().isEmpty()
                && result.value(QStringLiteral("switches")).toArray().isEmpty();
            if (!listsEmpty) return false;
            for (const QJsonValue &v : result.value(QStringLiteral("log")).toArray()) {
                const QString line = v.toString();
                if (line.contains(QStringLiteral("Removing mozaic"), Qt::CaseInsensitive)
                    || line.contains(QStringLiteral("Disabling"), Qt::CaseInsensitive)
                    || line.contains(QStringLiteral("Replacing shared material"), Qt::CaseInsensitive)) {
                    return false;
                }
            }
            return true;
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execInspectDemosaicScene(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 6. apply_demosaic_live (order 70)
    {
        ToolSpec s;
        s.name = QStringLiteral("apply_demosaic_live");
        s.schemaOrder = 70;
        s.displayLabelEn = QStringLiteral("Apply live demosaic");
        s.displayLabelZh = QStringLiteral("实时去马赛克");
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/mosaic/apply");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return ctx.hasCap("mosaic") || ctx.hasCap("mosaic.basic");
        };
        s.confirmTitleBuilder = [](const QJsonObject &summary) -> BilingualTitle {
            if (summary.value(QStringLiteral("revert")).toBool()) {
                return {QStringLiteral("Confirm demosaic revert"), QStringLiteral("确认撤销去马赛克")};
            }
            return {QStringLiteral("Confirm live demosaic"), QStringLiteral("确认实时去马赛克")};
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
                    {QStringLiteral("switchId"), described("integer", QStringLiteral("Optional: numeric RPG Maker switch ID for set-switch (e.g. from query_game_database or find_mosaic_candidates)."))},
                    {QStringLiteral("pictureId"), described("integer", QStringLiteral("Optional: numeric RPG Maker picture ID for hide-picture (e.g. from find_mosaic_candidates)."))},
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

    // 7. write_member (order 100)
    {
        ToolSpec s;
        s.name = QStringLiteral("write_member");
        s.schemaOrder = 100;
        s.displayLabelEn = QStringLiteral("Change value");
        s.displayLabelZh = QStringLiteral("修改数值");
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/objects/write");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("members.write"); };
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

    // 8. read_member (order 110)
    {
        ToolSpec s;
        s.name = QStringLiteral("read_member");
        s.schemaOrder = 110;
        s.displayLabelEn = QStringLiteral("Read value");
        s.displayLabelZh = QStringLiteral("读取数值");
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/objects/read");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("members.read"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Read a member or collection entry of an inspected object. member takes a single member name; path takes a path array with member names as strings and collection steps as {\"index\":0} or {\"key\":\"coins\"}, e.g. [\"data\",{\"index\":0},\"cash\"]; give one of the two. Returns {type, text or null or objectId, snapshotId}; an object value comes with a child objectId you can keep inspecting.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("objectId"), objectIdProp()},
                {QStringLiteral("path"), pathProp()},
                {QStringLiteral("member"), described("string", QStringLiteral("A single member name taken from inspect_object's members, e.g. \"gold\"; give either this or path."))}
            }, QJsonArray{QStringLiteral("objectId")});
        };
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 9. inspect_object (order 120)
    {
        ToolSpec s;
        s.name = QStringLiteral("inspect_object");
        s.schemaOrder = 120;
        s.displayLabelEn = QStringLiteral("Inspect members");
        s.displayLabelZh = QStringLiteral("查看成员");
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/objects/inspect");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return ctx.hasCap("objects") || ctx.hasCap("object.inspect");
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Show the structure of a returned object without calling property getters. Returns {type,members:[{name,kind,type,readable,writable,value?}],methods:[{methodId,name,parameters,static,supported}],entries:[{index or key,value}]}. Afterwards read and write only member names and collection entries that appear here; to call a method, pass its parameters unchanged as invoke_method's parameterTypes. "
                "For a GameObject it also returns components:[{objectId,type,name}] (attached components), children:[{objectId,name}] (child objects, 20 per page) and childCount (total children); those objectIds can be inspected, read and written directly; "
                "when childCount is over 20, inspect the same object again with offset to see later children, e.g. {\"objectId\":\"a1b2\",\"offset\":20}; "
                "its methods include SetActive(bool): use invoke_method to show/hide the object (a confirmation card appears), and after hiding, read activeSelf with read_member to verify. To move an object, use write_member with path [\"transform\",\"position\",\"x\"]. "
                "Field-backed scalar, Nullable<T>, enum, and short string fields ALREADY include an inline \"value\" preview here (without invoking getters) — do NOT waste multiple read_member calls re-reading fields already shown in inspect_object; use read_member only for object/collection references, computed properties, or full long strings.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("objectId"), objectIdProp()},
                {QStringLiteral("offset"), offsetProp()}
            }, QJsonArray{QStringLiteral("objectId")});
        };
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 10. search_values (order 130)
    {
        ToolSpec s;
        s.name = QStringLiteral("search_values");
        s.schemaOrder = 130;
        s.displayLabelEn = QStringLiteral("Search by value");
        s.displayLabelZh = QStringLiteral("按数值搜索");
        s.progressKind = ProgressKind::BroadExplore;
        s.bridgeRoute = QStringLiteral("/values/search");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("values.search"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Find the field that holds a value: a read-only scan of the fields (and two levels below) of scene scripts, resources and the game's static classes (no getters called, no memory scan). "
                "How to use: first search with the current value shown in the game, e.g. {\"text\":\"1200\"}; ask the user to make the value change in the game (spend money, take damage, etc.), then search again with the new value plus the returned searchId, "
                "e.g. {\"text\":\"1150\",\"searchId\":\"…\"}; this rechecks only the fields that matched last time, so candidates keep shrinking; repeat until a few remain, then inspect_object and change the value. "
                "Returns {searchId,candidates:[{objectId,type,name,member,value,source?}],total,offset,pageSize,hasMore}; member is an array usable directly as the path of read_member/write_member, e.g. [\"data\",\"gold\"]; "
                "objectId can be inspected with inspect_object and then read/written; source \"static-type\" marks a static field. 20 per page, page with offset. Values are compared as exact text (write integers as 1200, not 1,200; booleans as True). "
                "Use it when you know the number on screen but search_types cannot find the type; when you know the type name use search_types/find_objects; when there are many candidates, do not change them one by one — have the value change first and narrow down. "
                "Only fields and up to two levels below are searched; deeper nesting, collection elements and computed display values may not be found.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("text"), described("string", QStringLiteral("The current value to find, compared as exact text, e.g. \"1200\"."))},
                {QStringLiteral("searchId"), described("string", QStringLiteral("Optional: the searchId returned by the previous search_values, copied exactly, e.g. \"9f2c…\"; when given, only the fields that matched last time are rechecked (narrowing down)."))},
                {QStringLiteral("offset"), offsetProp()}
            }, QJsonArray{QStringLiteral("text")});
        };
        s.isEmptyResultPred = isCandidateListEmpty;
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 11. search_types (order 140)
    {
        ToolSpec s;
        s.name = QStringLiteral("search_types");
        s.schemaOrder = 140;
        s.displayLabelEn = QStringLiteral("Search types");
        s.displayLabelZh = QStringLiteral("查找类型");
        s.progressKind = ProgressKind::BroadExploreAfterFirst;
        s.bridgeRoute = QStringLiteral("/types/search");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("types.search"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Find game types by one focused keyword (English, Japanese kanji/kana, or Romaji matching class/member names, such as Gold, Money, koukando, okane, save); do not pass a long sentence. Returns {types:[{fullName,assembly,members,hints}],total,offset,pageSize}; fullName is the real full type name and members are the matching member names; 20 per page, page with offset. If nothing is found, try the singular, an abbreviation or a synonym. "
                "hints mark static entry points: \"singleton:Instance\" means the static field/property Instance points to an instance of this type itself (a singleton); \"static-members\" means the type declares static fields or properties; "
                "for such types, when find_objects returns an entry with source \"static-type\", you can read_member directly, e.g. path [\"Instance\",\"gold\"], or inspect_object the static entry to see its static fields and methods. "
                "Use it when you do not know the type name; when you already know the full type name, do not use it — call find_objects directly.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("query"), described("string", QStringLiteral("One focused keyword (English, Japanese kanji/kana, or Romaji class/field name), e.g. \"Gold\", \"koukando\", \"save\"; not a long sentence."))},
                {QStringLiteral("offset"), offsetProp()}
            }, QJsonArray{QStringLiteral("query")});
        };
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, GameBackendKind) {
            return result.value(QStringLiteral("total")).toInt(-1) == 0;
        };
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 12. find_objects (order 150)
    {
        ToolSpec s;
        s.name = QStringLiteral("find_objects");
        s.schemaOrder = 150;
        s.displayLabelEn = QStringLiteral("Find objects");
        s.displayLabelZh = QStringLiteral("查找对象");
        s.progressKind = ProgressKind::BroadExplore;
        s.bridgeRoute = QStringLiteral("/objects/find");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("objects"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Find loaded objects or static types. type takes the fullName returned by search_types and must match it exactly (short class names and assembly-qualified names are also accepted); it is not a field name. name is a case-insensitive partial match on the object name. "
                "Returns {candidates:[{objectId,type,name,scene,path,source?}],total,offset,pageSize,hasMore}; source \"static-type\" marks a static type entry; source \"asset\" marks a resource instance such as a ScriptableObject (no scene/path), whose objectId can be inspected, read and written the same way; "
                "if a resource type has static members, a static-type entry is returned as well (so its static data can be read and written even with no loaded instance); to find resources, set type to the game class name returned by search_types; with the base class UnityEngine.ScriptableObject you must also give name, otherwise hundreds of unrelated resources come back; 20 per page, page with offset. "
                "Give at least one of type and name; leaving both empty browses the scene and is a last resort (Mono games return only GameObjects). hasMore true means more results follow, so you cannot conclude the target was not found; page on, or narrow down with search_types or name.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("type"), described("string", QStringLiteral("The fullName returned by search_types, e.g. \"Game.PlayerData\"; not a field name."))},
                {QStringLiteral("name"), described("string", QStringLiteral("Case-insensitive partial match on the object name, e.g. \"Player\"."))},
                {QStringLiteral("offset"), offsetProp()}
            });
        };
        s.isEmptyResultPred = isCandidateListEmpty;
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 13. invoke_method (order 160)
    {
        ToolSpec s;
        s.name = QStringLiteral("invoke_method");
        s.schemaOrder = 160;
        s.displayLabelEn = QStringLiteral("Call method");
        s.displayLabelZh = QStringLiteral("调用方法");
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/objects/invoke");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("methods.invoke"); };
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm call"), QStringLiteral("确认调用")};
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

    // 14. set_game_speed (order 170)
    {
        ToolSpec s;
        s.name = QStringLiteral("set_game_speed");
        s.schemaOrder = 170;
        s.displayLabelEn = QStringLiteral("Set game speed");
        s.displayLabelZh = QStringLiteral("设置游戏速度");
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/time/scale");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return ctx.hasCap("timeScale")
                || (ctx.caps.isEmpty() && ctx.activeEngineProfile.family == engine::RuntimeFamily::NativeMemory && ctx.activeEnginePid > 0);
        };
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm speed change"), QStringLiteral("确认调整速度")};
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

    // 15. set_method_hook (order 180)
    {
        ToolSpec s;
        s.name = QStringLiteral("set_method_hook");
        s.schemaOrder = 180;
        s.displayLabelEn = QStringLiteral("Hook method");
        s.displayLabelZh = QStringLiteral("拦截方法");
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/hooks/set");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("methods.hook"); };
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm hook"), QStringLiteral("确认拦截方法")};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Intercept a game method returned by inspect_object. With enabled true the method is skipped: e.g. skip TakeDamage for invincibility, skip SpendGold for free purchases; "
                "a skipped method does not run at all, and one with a return value returns the default (0, false, null). The hook applies to all objects of the method's declaring type (including enemies). Only the game's own methods can be intercepted, not engine methods (such as SetActive). enabled false removes the hook; methodId comes from list_hooks or an earlier result. anonGameTools first shows the user a confirmation card. "
                "Risk: skipping a method can break game logic or even crash the game (stuck progress, out-of-sync values, broken saves), so skip only a single method with a clear purpose; not every call can be intercepted (inlined calls, and in IL2CPP games calls from native engine code, bypass it), so after setting it ask the user to check the effect in the game. "
                "All hooks are removed automatically when the session closes or the game exits. Returns {hooks:[{methodId,name,declaringType}]}, the full set of active hooks. "
                "When not to use: to just change a value use write_member (it reads back to verify); to run a method once use invoke_method; do not skip generic methods such as Update, Awake, Save, Load or initialization.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("objectId"), described("string", QStringLiteral("The objectId of the object the method belongs to, copied exactly, e.g. \"a1b2\"; may be an empty string \"\" when removing a hook."))},
                {QStringLiteral("methodId"), described("string", QStringLiteral("The methodId returned by inspect_object (when removing, the one returned by list_hooks), copied exactly, e.g. \"m1\"."))},
                {QStringLiteral("enabled"), described("boolean", QStringLiteral("true = start skipping the method, false = remove the hook, e.g. true."))}
            }, QJsonArray{QStringLiteral("objectId"), QStringLiteral("methodId"), QStringLiteral("enabled")});
        };
        s.handler = routed;
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmBridgeRoute(ctx.controller, QStringLiteral("/hooks/set"), QStringLiteral("invoke")); };
        reg.registerTool(std::move(s));
    }

    // 16. list_hooks (order 190)
    {
        ToolSpec s;
        s.name = QStringLiteral("list_hooks");
        s.schemaOrder = 190;
        s.displayLabelEn = QStringLiteral("List hooks");
        s.displayLabelZh = QStringLiteral("查看拦截");
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/hooks");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("methods.hook"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral("List the active method hooks; returns {hooks:[{methodId,name,declaringType}]}. Use it to see which methods are being skipped, or to find a methodId before removing a hook; do not use it for other tasks. No parameters.");
        };
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 17. read_playdata (order 200)
    {
        ToolSpec s;
        s.name = QStringLiteral("read_playdata");
        s.schemaOrder = 200;
        s.displayLabelEn = QStringLiteral("Read game data");
        s.displayLabelZh = QStringLiteral("读取游戏数据");
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/playdata");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("playData"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral("Read the playData returned by one data provider (providerId) listed in the current capabilities. It may be only a snapshot: use it for viewing, never as the basis for changing values. With several providers, pick the most relevant one by name.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &ctx) {
            QJsonArray ids;
            for (const auto &entry : ctx.requestCaps.value(QStringLiteral("playDataProviders")).toArray()) {
                ids.append(entry.toObject().value(QStringLiteral("providerId")));
            }
            const QString exampleId = ids.isEmpty() ? QStringLiteral("provider") : ids.at(0).toString();
            return makeParameters({
                {QStringLiteral("providerId"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), ids},
                    {QStringLiteral("description"), QStringLiteral("A providerId listed in the current capabilities; choose only from the allowed values, e.g. \"%1\".").arg(exampleId)}
                }}
            }, QJsonArray{QStringLiteral("providerId")});
        };
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 18. send_game_command (order 210)
    {
        ToolSpec s;
        s.name = QStringLiteral("send_game_command");
        s.schemaOrder = 210;
        s.displayLabelEn = QStringLiteral("Send game command");
        s.displayLabelZh = QStringLiteral("发送游戏命令");
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.bridgeRoute = QStringLiteral("/cmd");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("gameConsole"); };
        s.confirmTitleBuilder = [](const QJsonObject &) -> BilingualTitle {
            return {QStringLiteral("Confirm command"), QStringLiteral("确认发送命令")};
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

    // 19. find_mosaic_candidates (order 220)
    {
        ToolSpec s;
        s.name = QStringLiteral("find_mosaic_candidates");
        s.schemaOrder = 220;
        s.displayLabelEn = QStringLiteral("Find mosaics");
        s.displayLabelZh = QStringLiteral("查找马赛克");
        s.progressKind = ProgressKind::Neutral;
        s.bridgeRoute = QStringLiteral("/mosaic/candidates");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return ctx.hasCap("mosaic") || ctx.hasCap("mosaic.basic");
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "List renderers and UI graphics whose material/shader/object name looks like a mosaic (name matching, works on Mono and IL2CPP). Returned objectIds can be inspected and then have enabled set to false (a confirmation card appears). "
                "It also lists post-processing scripts on cameras whose type name looks like a mosaic. Returns {candidates:[{objectId,type,name,path,scene,material,shader,materialCount,kind}],total}; kind is renderer, graphic or camera-effect, and materialCount is the object's material count. "
                "Use it when the user mentions mosaic/censoring, wants it removed right now, or wants to choose a demosaic module; it is read-only and does not change the game; do not use it for other tasks such as changing values. "
                "To remove it right now: inspect_object a candidate, then set enabled to false with write_member (anonGameTools shows the confirmation card); no other tool is needed. If both find_mosaic_candidates and inspect_demosaic_scene report 0 runtime mosaic signals (strongCount == 0), the mosaic is likely baked directly into textures/CG rather than applied at runtime — do not guess unrelated objects or UI layers.");
        };
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, GameBackendKind) {
            return result.value(QStringLiteral("total")).toInt(-1) == 0
                || result.value(QStringLiteral("candidates")).toArray().isEmpty();
        };
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 20. run_demosaic_action (order 230)
    {
        ToolSpec s;
        s.name = QStringLiteral("run_demosaic_action");
        s.schemaOrder = 230;
        s.displayLabelEn = QStringLiteral("Run demosaic scan");
        s.displayLabelZh = QStringLiteral("运行去马赛克诊断");
        s.progressKind = ProgressKind::Neutral;
        s.bridgeRoute = QStringLiteral("/demosaic/action");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) { return ctx.hasCap("demosaic.actions"); };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Run Eikanya Demosaic's own diagnostics in the connected game (what its hotkeys do), so the user never presses keys: scan-candidates (F8: suspicious renderers with object/material/shader names, mosaic properties that are on, shader keywords, gate components), "
                "dump-switches (F9: mosaic switch components such as LIDPenetrator with their field values and target materials), rescan (F10: forget what was processed and scan the whole scene again, e.g. after set_demosaic_config), "
                "export-scene (F11: every renderer as GO | Material | Shader | Mesh, written to the log over the next frames; read it with get_demosaic_config), status (counts only). "
                "Returns {action,output:[log lines written during the call],processed:{renderers,cameraEffects,decals},scanning}; processed counts what Eikanya handled since its last reset (rescan resets it and scans over the next frames, so check status again after a moment). "
                "Use it when a mosaic remains or something vanished; it does not touch other plugins.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("action"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("scan-candidates"), QStringLiteral("dump-switches"), QStringLiteral("rescan"), QStringLiteral("export-scene"), QStringLiteral("status")}},
                    {QStringLiteral("description"), QStringLiteral("Which diagnostic to run, e.g. \"scan-candidates\".")}
                }}
            }, QJsonArray{QStringLiteral("action")});
        };
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, GameBackendKind) {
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
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 21. get_capabilities (order 9999 - always last)
    {
        ToolSpec s;
        s.name = QStringLiteral("get_capabilities");
        s.schemaOrder = 9999;
        s.displayLabelEn = QStringLiteral("Check capabilities");
        s.displayLabelZh = QStringLiteral("检查能力");
        s.progressKind = ProgressKind::BroadExplore;
        s.bridgeRoute = QStringLiteral("/capabilities");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return !ctx.caps.isEmpty() || !ctx.sessionId.isEmpty();
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Two uses. With query: look up in-game commands by name or prefix (case-insensitive partial match); returns {query,total,commands:[\"consoleId: command — description\"]}, at most 8 by default. "
                "Use it when the system prompt shows commands grouped by prefix (such as player (40)) or you need a command's parameter description, e.g. {\"query\":\"player\"}. "
                "Without query: re-query what the current game session can do; the current capabilities are already in the system prompt, so use it only when a tool error says capabilities changed or they look clearly wrong.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: a command name or prefix, case-insensitive partial match, e.g. \"player\"; omit to re-query all capabilities."))},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: with query, the maximum number of commands to return, default 8, e.g. 20."))}
            });
        };
        s.isPassiveObservationPred = [](const QJsonObject &args, const QJsonObject &) {
            return args.value(QStringLiteral("query")).toString().trimmed().isEmpty();
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execGetCapabilities(ctx.controller); };
        reg.registerTool(std::move(s));
    }
}

} // namespace agt::agent::detail
