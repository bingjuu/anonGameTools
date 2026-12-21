// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/ToolSpecRegistration.h"
#include "detail/UnityAgentControllerInternal.h"

namespace agt::agent::detail {

void registerGameDataToolSpecs(ToolRegistry &reg)
{
    // 1. query_game_database (strictly ASCII-English name, description, parameters, and enum values)
    {
        ToolSpec s;
        s.name = QStringLiteral("query_game_database");
        s.domain = ToolDomain::GameData;
        s.schemaOrder = 10;
        s.displayLabelEn = QStringLiteral("Query game database");
        s.displayLabelZh = QStringLiteral("查询预解析数据库");
        s.safetyTier = SafetyTier::T0;
        s.progressKind = ProgressKind::Neutral;
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return ctx.hasGameDatabase || ctx.supportsRuntimeDatabase || ctx.supportsGameDatabaseTool;
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Query the host-side pre-parsed game database index (0ms O(1) lookup for RPG Maker MV/MZ/XP/VX/VX Ace, Twine SugarCube, TyranoBuilder, WOLF RPG, and Ren'Py runtime script/store summary). "
                "Call this FIRST before scanning raw files, JS state, or process memory whenever looking up switches, variables, items, weapons, armors, skills, actors, enemies, event conditions/mutations, or built-in demosaic hints. "
                "Read-only; returns structured bounded JSON (or available:false when no database is indexed for the current engine).");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("mode"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("summary"), QStringLiteral("search"), QStringLiteral("switches"), QStringLiteral("variables"), QStringLiteral("items"), QStringLiteral("events"), QStringLiteral("conditions"), QStringLiteral("demosaic_hints")}},
                    {QStringLiteral("description"), QStringLiteral("Query mode: summary (counts and demosaic preview), search (cross-table keyword search), switches, variables, items (use category for weapons/armors/skills/actors/enemies), events, conditions (reverse lookup of events referencing switchId/variableId/query), or demosaic_hints (pre-extracted mosaic/censor switches, pictures, scripts, and plugins).")}
                }},
                {QStringLiteral("query"), described("string", QStringLiteral("Optional: case-insensitive keyword substring filter, e.g. \"affection\" or \"mosaic\"."))},
                {QStringLiteral("id"), described("integer", QStringLiteral("Optional: exact numeric ID for O(1) lookup in switches, variables, or items mode."))},
                {QStringLiteral("switchId"), described("integer", QStringLiteral("Optional: numeric switch ID for conditions cross-reference lookup."))},
                {QStringLiteral("variableId"), described("integer", QStringLiteral("Optional: numeric variable ID for conditions cross-reference lookup."))},
                {QStringLiteral("category"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("items"), QStringLiteral("weapons"), QStringLiteral("armors"), QStringLiteral("skills"), QStringLiteral("actors"), QStringLiteral("enemies"), QStringLiteral("switches"), QStringLiteral("variables"), QStringLiteral("events")}},
                    {QStringLiteral("description"), QStringLiteral("Optional: category filter for items or search mode.")}
                }},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: maximum number of results to return (default 30, capped at 100)."))}
            }, QJsonArray{QStringLiteral("mode")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execQueryGameDatabase(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 2. inspect_game_code
    {
        ToolSpec s;
        s.name = QStringLiteral("inspect_game_code");
        s.domain = ToolDomain::GameData;
        s.schemaOrder = 80;
        s.displayLabelEn = QStringLiteral("Inspect game code");
        s.displayLabelZh = QStringLiteral("分析游戏逻辑代码");
        s.safetyTier = SafetyTier::T1;
        s.progressKind = ProgressKind::BroadExplore;
        s.bridgeRoute = QStringLiteral("/code/inspect");
        s.bridgeStage = QStringLiteral("code-inspect");
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return ctx.hasCap("code") || (ctx.sessionPid > 0 && ctx.supportsIl2CppCodeFallback);
        };
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("query-required")) {
                return QStringLiteral("inspect_game_code with mode \"find_refs\" requires a non-empty query keyword, e.g. {\"mode\":\"find_refs\",\"query\":\"isKekkon\"}.");
            }
            if (error == QLatin1String("invalid-code-inspect-mode")) {
                return QStringLiteral("inspect_game_code mode must be \"find_refs\" or \"read_method\".");
            }
            if (error == QLatin1String("type-required")) {
                return QStringLiteral("inspect_game_code with mode \"read_method\" requires a non-empty type name, e.g. {\"mode\":\"read_method\",\"type\":\"InventoryManager\",\"method\":\"ItemUse\"}.");
            }
            if (error == QLatin1String("method-required")) {
                return QStringLiteral("inspect_game_code with mode \"read_method\" requires a non-empty method name, e.g. {\"mode\":\"read_method\",\"type\":\"InventoryManager\",\"method\":\"ItemUse\"}.");
            }
            if (error == QLatin1String("type-not-found")) {
                return QStringLiteral("Target type was not found in loaded game assemblies. Call search_types or inspect_game_code(mode=\"find_refs\") first to confirm the exact type name.");
            }
            if (error == QLatin1String("method-not-found")) {
                return QStringLiteral("Target method was not found on that type. Call inspect_game_code(mode=\"find_refs\") or search_types to confirm the method name.");
            }
            if (error == QLatin1String("method-has-no-il-body")) {
                return QStringLiteral("This method is abstract, extern, or has no managed IL body to inspect. Pick a concrete implementing method or use inspect_game_code with mode \"find_refs\" instead.");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Read-only game code and literal inspector (Mono and IL2CPP). "
                "On Mono games, uses in-memory Mono.Cecil analysis (no disk locks): mode \"find_refs\" finds methods referencing a string literal, field, or method call matching query; "
                "mode \"read_method\" returns compact pseudo-IL (IL_XXXX, ldstr, ldc, fields, calls, branches) for a type and method, with an optional filter that narrows large methods to a +-15 instruction window around matches. "
                "On IL2CPP games, mode \"find_refs\" combines global-metadata.dat string literal scanning (with +-3 neighboring literals) and Bridge type/method search; "
                "mode \"read_method\" returns matching type/member/method metadata because native IL2CPP builds have no managed IL body.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("mode"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("find_refs"), QStringLiteral("read_method")}},
                    {QStringLiteral("description"), QStringLiteral("Inspection mode: \"find_refs\" to locate methods/literals referencing query, or \"read_method\" to read compact pseudo-IL (Mono) or metadata (IL2CPP).")}
                }},
                {QStringLiteral("query"), described("string", QStringLiteral("Case-insensitive keyword for find_refs (string literal, field name, or method call), e.g. \"isKekkon\" or \"yubiwa\"."))},
                {QStringLiteral("type"), described("string", QStringLiteral("Target type name or fullName for read_method (or optional type filter for find_refs), e.g. \"InventoryManager\"."))},
                {QStringLiteral("method"), described("string", QStringLiteral("Target method name (or signature) for read_method, e.g. \"ItemUse\"."))},
                {QStringLiteral("assembly"), described("string", QStringLiteral("Optional: restrict Mono inspection to assemblies matching this name, e.g. \"Assembly-CSharp\"."))},
                {QStringLiteral("filter"), described("string", QStringLiteral("Optional for Mono read_method: case-insensitive keyword to return only a +-15 instruction window around matching instructions in large methods."))},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: maximum matches to return for find_refs, default 25."))},
                {QStringLiteral("offset"), offsetProp()}
            }, QJsonArray{QStringLiteral("mode")});
        };
        s.isPassiveObservationPred = [](const QJsonObject &, const QJsonObject &result) {
            return result.contains(QStringLiteral("ilAvailable")) && !result.value(QStringLiteral("ilAvailable")).toBool();
        };
        s.isEmptyResultPred = [](const QJsonObject &, const QJsonObject &result, const QString &) {
            return result.value(QStringLiteral("matches")).toArray().isEmpty()
                && result.value(QStringLiteral("instructions")).toArray().isEmpty()
                && result.value(QStringLiteral("metadataStrings")).toObject().value(QStringLiteral("matches")).toArray().isEmpty()
                && result.value(QStringLiteral("types")).toArray().isEmpty();
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execInspectGameCode(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 3. capture_game_screenshot
    {
        ToolSpec s;
        s.name = QStringLiteral("capture_game_screenshot");
        s.domain = ToolDomain::GameData;
        s.schemaOrder = 90;
        s.displayLabelEn = QStringLiteral("Capture game screenshot");
        s.displayLabelZh = QStringLiteral("截取游戏画面");
        s.safetyTier = SafetyTier::T0;
        s.progressKind = ProgressKind::PassiveObservation;
        s.availabilityPred = [](const ToolAvailabilityContext &ctx) {
            return ctx.sessionPid > 0 && ctx.visionEnabled;
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Capture a JPEG screenshot of the running game window on the host and attach it for visual inspection. "
                "Use it when seeing the screen helps (for example checking UI layout, on-screen values, or whether a mosaic is still visible). "
                "Read-only; only available when vision is enabled in settings. Fails cleanly if the game window is minimized or not found.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("maxWidth"), described("integer", QStringLiteral("Optional: maximum width in pixels to downscale the screenshot to (default 1024)."))}
            });
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execCaptureGameScreenshot(ctx.controller); };
        reg.registerTool(std::move(s));
    }
}

} // namespace agt::agent::detail
