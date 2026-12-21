// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "agent/IBackendAgentHooks.h"
#include "detail/ToolSpecRegistration.h"
#include "detail/UnityAgentControllerInternal.h"

namespace agt::agent::detail {

namespace {

bool isCandidateListEmpty(const QJsonObject &, const QJsonObject &result, const QString &)
{
    return result.value(QStringLiteral("candidates")).toArray().isEmpty()
        && result.value(QStringLiteral("playerPrefs")).toObject().value(QStringLiteral("entries")).toArray().isEmpty()
        && result.value(QStringLiteral("uiMatches")).toArray().isEmpty();
}

} // namespace

void registerBridgeInspectToolSpecs(ToolRegistry &reg)
{
    const auto routed = [](ToolContext &ctx) {
        const QString route = ToolRegistry::instance().routeFor(ctx.toolName);
        ControllerAccess::execBridgeRoutedTool(ctx.controller, ctx.toolName, route);
    };

    // 1. find_game_stat (order 20) — unified stat & value locator with cursor paging + honest T1->T0 fallback
    {
        ToolSpec s;
        s.name = QStringLiteral("find_game_stat");
        s.schemaOrder = 20;
        s.displayLabelEn = QStringLiteral("Find game stats");
        s.displayLabelZh = QStringLiteral("定位游戏数值");
        s.safetyTier = SafetyTier::T1;
        s.progressKind = ProgressKind::BroadExplore;
        s.bridgeRoute = QStringLiteral("/stats/find");
        s.requiredCapabilities = {QStringLiteral("stats.find"), QStringLiteral("values.search")};
        s.capabilityMatchMode = CapabilityMatchMode::Any;
        s.fallbackPolicy = FallbackPolicy::MemoryOopOnMissingStatFinder;
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "One-shot ranked locator for game stats, resources, unlocks and hidden fields across live game objects, static classes, script stores, and live UI text labels (read-only, no getters invoked). "
                "Supports 13 built-in EN+JP romaji synonym categories (currency, hp, mp, stamina, ammo, level, exp, stats, inventory, gallery, affection, flags, time), depth-5 nested traversal, exact/float-tolerance/%-and-0..1-ratio currentValue matching, previousSearchId narrowing after in-game value changes, cursor/pageSize pagination, automatic UI label-to-value bridge, and optional host Windows Registry PlayerPrefs attachment (includePlayerPrefs:true). "
                "When no stats.find-capable bridge is active and native memory engine is attached without anti-cheat or uncertain prior writes, passing currentValue or compare:\"unknown\" / previousSearchId automatically falls back to read-only memory-oop scanning (returning backend:\"memory-oop\" and idKind:\"mem-address\" — never pass raw RAM addresses to write_member; use mem_apply_value_cheat instead). "
                "Returns {searchId,totalMatched,narrowed,candidates:[...],pageInfo?:{hasNextPage,endCursor,totalKnown},uiMatches?:[...],playerPrefs?}.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("category"), described("string", QStringLiteral("Optional: one of the 13 built-in stat categories: currency, hp, mp, stamina, ammo, level, exp, stats, inventory, gallery, affection, flags, time."))},
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: additional English, Japanese romaji, or Chinese keyword, e.g. \"gold\" or \"okane\"."))},
                {QStringLiteral("currentValue"), described("string", QStringLiteral("Optional: current value shown on screen for exact (integers/booleans), float-tolerance, or percent/0..1-ratio filtering, e.g. \"1200\", \"75.0\", or \"37.7%\"."))},
                {QStringLiteral("previousSearchId"), described("string", QStringLiteral("Optional: the searchId returned by an earlier find_game_stat call to re-read and narrow those candidates after the in-game value changes (or page cached results with cursor)."))},
                {QStringLiteral("compare"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("exact"), QStringLiteral("unknown"), QStringLiteral("changed"), QStringLiteral("unchanged"), QStringLiteral("increased"), QStringLiteral("decreased"), QStringLiteral("increased_by"), QStringLiteral("decreased_by"), QStringLiteral("range")}},
                    {QStringLiteral("description"), QStringLiteral("Optional: comparison mode for memory-oop fallback / unknown-initial-value scans (default \"exact\").")}
                }},
                {QStringLiteral("cursor"), described("string", QStringLiteral("Optional: opaque pageInfo.endCursor from a previous find_game_stat page; omit for the first page."))},
                {QStringLiteral("pageSize"), described("integer", QStringLiteral("Optional: page size (1..256, default 25)."))},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: legacy alias for pageSize when pageSize is omitted, default 25."))},
                {QStringLiteral("includePlayerPrefs"), described("boolean", QStringLiteral("Optional: true to also attach decoded Windows Registry PlayerPrefs entries matching query from the host game key, default false."))}
            });
        };
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("query-or-value-required")) {
                return QStringLiteral("find_game_stat needs at least one of category, query, currentValue, compare:\"unknown\", or previousSearchId.");
            }
            if (error == QLatin1String("search-id-not-found")) {
                return QStringLiteral("This previousSearchId was not found in the current session. Run a fresh find_game_stat search without previousSearchId.");
            }
            return {};
        };
        s.isEmptyResultPred = isCandidateListEmpty;
        s.handler = [](ToolContext &ctx) { ControllerAccess::execFindGameStat(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 2. inspect_game_progression (order 30)
    {
        ToolSpec s;
        s.name = QStringLiteral("inspect_game_progression");
        s.schemaOrder = 30;
        s.displayLabelEn = QStringLiteral("Inspect game progression");
        s.displayLabelZh = QStringLiteral("读取游戏进度与条件");
        s.safetyTier = SafetyTier::T1;
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/progression/inspect");
        s.bridgeStage = QStringLiteral("progression-inspect");
        s.requiredCapabilities = {QStringLiteral("progression")};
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
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, const QString &backendKey) {
            const auto *hooks = BackendHooksRegistry::instance().find(backendKey);
            return hooks && hooks->isEmptyProgressionResult(result);
        };
        reg.registerTool(std::move(s));
    }

    // 3. inspect_player_and_world (order 40)
    {
        ToolSpec s;
        s.name = QStringLiteral("inspect_player_and_world");
        s.schemaOrder = 40;
        s.displayLabelEn = QStringLiteral("Inspect player & world");
        s.displayLabelZh = QStringLiteral("查看玩家与世界");
        s.safetyTier = SafetyTier::T1;
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/world/inspect");
        s.bridgeStage = QStringLiteral("world-inspect");
        s.requiredCapabilities = {QStringLiteral("cheats")};
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "One-shot read-only player and world diagnostic for the running game (Mono and IL2CPP): locates the player GameObject, world position, attached 2D/3D physics and NavMesh components, combat/consume method candidates (with registered methodIds ready for hooking via apply_game_cheats), scene landmarks with positions and distances, and active cheat state (freezes, noclip, active hooks, teleport history). "
                "Use it before noclip, teleport, god-mode hooks, or checking active hooks.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: case-insensitive keyword to prioritize matching player objects, landmarks, or combat methods, e.g. \"boss\" or \"shop\"."))},
                {QStringLiteral("landmarkLimit"), described("integer", QStringLiteral("Optional: maximum number of scene landmarks to return, default 25."))},
                {QStringLiteral("methodLimit"), described("integer", QStringLiteral("Optional: maximum number of combat/consume method candidates to return, default 25."))}
            });
        };
        reg.registerTool(std::move(s));
    }

    // 4. inspect_demosaic_scene (order 60) — unified demosaic scene diagnostic across Unity, Web CDP & Ren'Py
    {
        ToolSpec s;
        s.name = QStringLiteral("inspect_demosaic_scene");
        s.schemaOrder = 60;
        s.displayLabelEn = QStringLiteral("Inspect mosaic scene");
        s.displayLabelZh = QStringLiteral("诊断马赛克场景");
        s.safetyTier = SafetyTier::T1;
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/mosaic/inspect");
        s.bridgeStage = QStringLiteral("mosaic-inspect");
        s.requiredCapabilities = {QStringLiteral("mosaic"), QStringLiteral("mosaic.basic")};
        s.capabilityMatchMode = CapabilityMatchMode::Any;
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "One-shot multi-signal mosaic diagnostic for the running game (Unity Mono/IL2CPP, Web CDP RPG Maker/PixiJS/DOM, and Ren'Py): scans renderers, UI graphics, material slots, shader properties, shader keywords, camera post-processing effects, PixiJS filters/sprites, overlay layers, and mosaic/censor switches, returns a scene overview with strongCount, assessment (\"no-runtime-mosaic-detected\" when strongCount == 0), and (on Unity) merges installed demosaic module configs and demosaic log lines. "
                "Read-only; returned objectIds are registered so you can immediately call apply_demosaic_live or write_member without extra inspect_object rounds. If strongCount == 0 and no runtime mosaic signals exist, the mosaic is likely baked into textures/CG.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: extra case-insensitive keyword to match object, material, shader or component names, e.g. \"cens\"."))},
                {QStringLiteral("includeAll"), described("boolean", QStringLiteral("Optional: true to also include low-confidence heuristic matches, default false."))},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: maximum candidates per category, default 50."))}
            });
        };
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, const QString &) {
            if (result.contains(QStringLiteral("strongCount"))) {
                return result.value(QStringLiteral("strongCount")).toInt(0) == 0;
            }
            const bool listsEmpty = result.value(QStringLiteral("renderers")).toArray().isEmpty()
                && result.value(QStringLiteral("cameraEffects")).toArray().isEmpty()
                && result.value(QStringLiteral("switches")).toArray().isEmpty()
                && result.value(QStringLiteral("candidates")).toArray().isEmpty();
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

    // 5. read_member (order 110)
    {
        ToolSpec s;
        s.name = QStringLiteral("read_member");
        s.schemaOrder = 110;
        s.displayLabelEn = QStringLiteral("Read value");
        s.displayLabelZh = QStringLiteral("读取数值");
        s.safetyTier = SafetyTier::T2;
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/objects/read");
        s.requiredCapabilities = {QStringLiteral("members.read")};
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

    // 6. inspect_object (order 120)
    {
        ToolSpec s;
        s.name = QStringLiteral("inspect_object");
        s.schemaOrder = 120;
        s.displayLabelEn = QStringLiteral("Inspect members");
        s.displayLabelZh = QStringLiteral("查看成员");
        s.safetyTier = SafetyTier::T1;
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/objects/inspect");
        s.requiredCapabilities = {QStringLiteral("objects"), QStringLiteral("object.inspect")};
        s.capabilityMatchMode = CapabilityMatchMode::Any;
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Show the structure of a returned object without calling property getters. Returns {type,members:[{name,kind,type,readable,writable,value?}],methods:[{methodId,name,parameters,static,supported}],items:[{index or key or name,value}],pageInfo?:{hasNextPage,endCursor,totalKnown,truncated?}}. Afterwards read and write only member names and collection items that appear here; to page large collections pass pageSize (1..256, default 32) and cursor=pageInfo.endCursor (if the collection mutates mid-paging, cursor-stale is returned — restart from empty cursor). To call a method, pass its parameters unchanged as invoke_method's parameterTypes. "
                "For a GameObject it also returns components:[{objectId,type,name}] (attached components), children:[{objectId,name}] (child objects, 20 per page) and childCount (total children); those objectIds can be inspected, read and written directly; "
                "when childCount is over 20, inspect the same object again with offset to see later children, e.g. {\"objectId\":\"a1b2\",\"offset\":20}; "
                "its methods include SetActive(bool): use invoke_method to show/hide the object (a confirmation card appears), and after hiding, read activeSelf with read_member to verify. To move an object, use write_member with path [\"transform\",\"position\",\"x\"]. "
                "Field-backed scalar, Nullable<T>, enum, and short string fields ALREADY include an inline \"value\" preview here (without invoking getters) — do NOT waste multiple read_member calls re-reading fields already shown in inspect_object; use read_member only for object/collection references, computed properties, or full long strings.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("objectId"), objectIdProp()},
                {QStringLiteral("offset"), offsetProp()},
                {QStringLiteral("pageSize"), described("integer", QStringLiteral("Collection page size (1..256, default 32)."))},
                {QStringLiteral("cursor"), described("string", QStringLiteral("Opaque pageInfo.endCursor from previous page; omit for first page."))}
            }, QJsonArray{QStringLiteral("objectId")});
        };
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 7. search_types (order 140)
    {
        ToolSpec s;
        s.name = QStringLiteral("search_types");
        s.schemaOrder = 140;
        s.displayLabelEn = QStringLiteral("Search types");
        s.displayLabelZh = QStringLiteral("查找类型");
        s.safetyTier = SafetyTier::T1;
        s.progressKind = ProgressKind::BroadExploreAfterFirst;
        s.bridgeRoute = QStringLiteral("/types/search");
        s.requiredCapabilities = {QStringLiteral("types.search")};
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
        s.argMapper = [](const QJsonObject &args, QString *errOut, QJsonObject *) -> QJsonObject {
            if (args.value(QStringLiteral("query")).toString().trimmed().isEmpty()) {
                if (errOut) *errOut = QStringLiteral("query-required");
                return {};
            }
            return args;
        };
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("query-required")) {
                return QStringLiteral("search_types arguments are missing query. Provide one focused keyword (English, Japanese kanji/kana, or Romaji), e.g. {\"query\":\"Gold\"} or {\"query\":\"koukando\"}.");
            }
            return {};
        };
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, const QString &) {
            return result.value(QStringLiteral("total")).toInt(-1) == 0;
        };
        reg.registerTool(std::move(s));
    }

    // 8. find_objects (order 150)
    {
        ToolSpec s;
        s.name = QStringLiteral("find_objects");
        s.schemaOrder = 150;
        s.displayLabelEn = QStringLiteral("Find objects");
        s.displayLabelZh = QStringLiteral("查找对象");
        s.safetyTier = SafetyTier::T1;
        s.progressKind = ProgressKind::BroadExplore;
        s.bridgeRoute = QStringLiteral("/objects/find");
        s.requiredCapabilities = {QStringLiteral("objects")};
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

    // 9. read_playdata (order 200)
    {
        ToolSpec s;
        s.name = QStringLiteral("read_playdata");
        s.schemaOrder = 200;
        s.displayLabelEn = QStringLiteral("Read game data");
        s.displayLabelZh = QStringLiteral("读取游戏数据");
        s.safetyTier = SafetyTier::T2;
        s.progressKind = ProgressKind::TargetedRead;
        s.bridgeRoute = QStringLiteral("/playdata");
        s.requiredCapabilities = {QStringLiteral("playData")};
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
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("entry-not-observed")) {
                return QStringLiteral("This providerId is not in this session's capability list. Use an id from the capability list.");
            }
            return {};
        };
        s.handler = routed;
        reg.registerTool(std::move(s));
    }

    // 10. get_capabilities (order 9999 - always last)
    {
        ToolSpec s;
        s.name = QStringLiteral("get_capabilities");
        s.schemaOrder = 9999;
        s.displayLabelEn = QStringLiteral("Check capabilities");
        s.displayLabelZh = QStringLiteral("检查能力");
        s.safetyTier = SafetyTier::T1;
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
