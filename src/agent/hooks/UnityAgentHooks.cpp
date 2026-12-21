// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "agent/IBackendAgentHooks.h"
#include "agent/IToolMiddleware.h"
#include "deployment/Deployment.h"
#include "foundation/ConfigManager.h"
#include "gamedata/GameHostInspector.h"

#include <QDir>
#include <QJsonDocument>
#include <QMutexLocker>
#include <mutex>

namespace agt::agent {
namespace {

QString envelopeError(const QJsonObject &envelope)
{
    const QString top = envelope.value(QStringLiteral("error")).toString();
    if (!top.isEmpty()) return top;
    return envelope.value(QStringLiteral("result")).toObject().value(QStringLiteral("error")).toString();
}

bool isFailureEnvelopeState(const QString &s)
{
    return s == QLatin1String("not-executed")
        || s == QLatin1String("faulted")
        || s == QLatin1String("error")
        || s == QLatin1String("failed")
        || s == QLatin1String("cancelled");
}

class UnityAgentHooks final : public IBackendAgentHooks
{
public:
    QString hookKey() const override { return QStringLiteral("unity"); }
    bool requiresExplicitSessionStart() const override { return true; }
    bool supportsDemosaicConfigTools() const override { return true; }
    bool supportsIl2CppCodeFallback() const override { return true; }
    bool supportsRequestStatusReconcile() const override { return true; }
    bool releasesBridgeResourcesOnTaskEnd() const override { return true; }

    QStringList availableDemosaicModules(const QJsonObject &appState) const override
    {
        const bool il2cpp = appState.value(QStringLiteral("game")).toObject().value(QStringLiteral("runtime"))
            == QLatin1String("il2cpp");
        return deployment::demosaicModules(il2cpp);
    }

    bool isEmptyProgressionResult(const QJsonObject &result) const override
    {
        return result.value(QStringLiteral("playData")).toArray().isEmpty()
            && result.value(QStringLiteral("progressionStates")).toArray().isEmpty()
            && result.value(QStringLiteral("conditionAssets")).toArray().isEmpty()
            && result.value(QStringLiteral("textAssets")).toArray().isEmpty()
            && result.value(QStringLiteral("playerPrefs")).toObject().value(QStringLiteral("entries")).toArray().isEmpty()
            && result.value(QStringLiteral("saveFiles")).toObject().value(QStringLiteral("files")).toArray().isEmpty();
    }

    void enrichPrompt(const QJsonObject &appState,
                      const QJsonObject &,
                      const QString &gameDir,
                      const QStringList &allowedNow,
                      const GameSession &session,
                      QString &demosaicSectionOut,
                      QString &routingSectionOut) const override
    {
        if (!gameDir.isEmpty()) {
            const bool il2cpp = appState.value(QStringLiteral("game")).toObject().value(QStringLiteral("runtime")) == QLatin1String("il2cpp");
            const auto selected = ConfigManager::loadDemosaicModulesForGame(gameDir, deployment::defaultDemosaicModules(gameDir, il2cpp));
            demosaicSectionOut = QStringLiteral("Demosaic modules (take effect on the next launch): current %1; available for this runtime %2.\n"
                "When the user says a mosaic is still there or something vanished, troubleshoot it yourself without asking the user to press hotkeys: "
                "1) call inspect_demosaic_scene FIRST to inspect renderers, material slots, shader properties/keywords, camera effects, switches, demosaic configs and logs in one shot (do NOT call capture_game_screenshot in parallel in step 1; capture a screenshot only after inspection/removal if visual verification is actually needed) (additional diagnostics: get_demosaic_config, run_demosaic_action); "
                "2) remove mosaics live in one batch with apply_demosaic_live (use revert:true if something vanished), or change the narrowest persistent module setting with set_demosaic_config (both show one confirmation card); "
                "3) verify the mosaic is gone and nothing else (characters, UI) vanished (inspect_demosaic_scene / run_demosaic_action rescan / capture_game_screenshot); "
                "4) report plainly what you changed and whether it applied live or needs a scene reload or game restart.\n")
                .arg(selected.isEmpty() ? QStringLiteral("none") : selected.join(QStringLiteral(", ")),
                     deployment::demosaicModules(il2cpp).join(QStringLiteral(", ")));
        }

        if (!session.sessionId.isEmpty()) {
            routingSectionOut = QStringLiteral(
                "Task routing (prefer these compound tools first; fall back to fine-grained tools below only if needed):\n"
                "- Stats, currency, HP, MP, stamina, ammo, inventory, affection, level, flags, or hidden fields: ALWAYS try find_game_stat first (set includePlayerPrefs:true when needed) → write_member or apply_game_cheats (batch-write / freeze). "
                "find_game_stat automatically checks backing fields up to depth 5 (including Nullable<T>, ACTk Obscured*, ReactiveProperty, and native collections), PlayerPrefs, AND live UI text labels (e.g. \"好感度 37.7%\" with automatic % and 0..1 ratio matching) even on obfuscated IL2CPP games (field_Public_*).\n"
                "- Obfuscated / UI-only results: if find_game_stat returns uiMatches with the exact displayed value and the user only asked for the current value (not a modification), answer directly without wasted probing; if the user wants to modify it and candidates has no direct writable field, try find_game_stat(currentValue=\"37.7\") (or \"37.7%\") without query/category or jump straight to mem_attach_game + mem_locate_value with the extracted number. "
                "inspect_object already returns inline \"value\" previews for scalar, Nullable<T>, enum, and short-string fields — never call read_member repeatedly on fields already previewed in inspect_object.\n"
                "- Demosaic: call inspect_demosaic_scene FIRST (do NOT call capture_game_screenshot in step 1; only capture a screenshot after inspection/removal if visual verification is actually needed) → apply_demosaic_live (or set_demosaic_config for persistent module settings) → verify or revert.\n"
                "- Unremovable / Baked-In Mosaic Rule: distinguish runtime-removable mosaics (dedicated overlay renderer/UI graphic, mosaic shader/material/property/keyword, camera post-effect, or code switch) from baked-in / unremovable mosaics (pixelation drawn directly into CG textures, Live2D texture atlases, sprites, or pre-rendered video). "
                "When inspect_demosaic_scene reports strongCount == 0 / assessment == \"no-runtime-mosaic-detected\" (and installed demosaic plugins also report 0 real mosaic hits), do at most 1 confirming search_types or inspect_game_code check for mosaic|censor|syusei|bokashi (if code tools are available). "
                "If that also returns 0 real matches and active character/CG renderers use standard shaders (such as Live2D Cubism/Unlit, Sprites/Default, or URP/Lit), STOP immediately and tell the user clearly and directly that no runtime mosaic mechanism exists in this game — the mosaic is baked into the textures/CG and cannot be removed by runtime demosaic (requires an external uncensored texture patch). NEVER loop trying random keywords or inspecting unrelated UI components.\n"
                "- God mode, infinite ammo/stamina, noclip, teleport, or combat hooks: inspect_player_and_world → apply_game_cheats (hook / freeze / noclip / teleport / teleport-back / clear-all).\n"
                "- Walkthrough, story conditions, achievements, or next-stage triggers: inspect_game_progression + inspect_game_code (find_refs then read_method with filter) in parallel.\n")
                + (allowedNow.contains(QStringLiteral("search_types"))
                    ? QStringLiteral("Where to start (fine-grained fallback): for non-stat custom types or methods, use search_types with one focused keyword (English, Japanese kanji/kana, or Romaji such as \"Gold\", \"koukando\", \"好感度\", \"okane\", \"save\", \"data\") → find_objects (type = returned fullName) ")
                    : QStringLiteral("Where to start (fine-grained fallback): call find_objects first, e.g. {\"type\":\"PlayerData\"} (short class name or object name filter) "))
                + QStringLiteral(
                    "→ inspect_object (read inline \"value\" previews first; call read_member only when needed). For a plain question, answer as soon as you have the value; answer small talk directly without tools. "
                    "find_objects returns 20 per page; when total is large, narrow down with another keyword instead of paging through; when hasMore is true you cannot conclude the target does not exist.\n");
        }
    }

    bool handleDemosaicConfig(AgentHooksContext &ctx, bool isSet) const override
    {
        const auto wanted = ctx.arguments.value(QStringLiteral("module")).toString();
        QJsonArray modules, installed;
        for (const auto &item : deployment::demosaicConfigs(ctx.gameDir)) {
            installed.append(item.toObject().value(QStringLiteral("module")));
            if (wanted.isEmpty() || item.toObject().value(QStringLiteral("module")).toString() == wanted) {
                modules.append(item);
            }
        }
        const bool connected = !ctx.session.sessionId.isEmpty();
        if (!isSet) {
            ctx.demosaicState = {
                {QStringLiteral("modules"), modules},
                {QStringLiteral("log"), QJsonArray::fromStringList(BoundedOutputMiddleware::boundOutput(deployment::demosaicLogLines(ctx.gameDir)))}
            };
            QJsonArray guids;
            for (const auto &item : modules) guids.append(item.toObject().value(QStringLiteral("guid")));
            if (connected && !guids.isEmpty()) ctx.sendBridge(QStringLiteral("/demosaic/config"), {{QStringLiteral("guids"), guids}}, QStringLiteral("demosaic-get"));
            else ctx.completeTool(ctx.demosaicState);
            return true;
        }
        if (wanted.isEmpty() || modules.size() != 1) {
            ctx.toolError(QStringLiteral("demosaic-module-not-installed"), QStringLiteral("not-executed"), {{QStringLiteral("installed"), installed}});
            return true;
        }
        const auto module = modules.first().toObject();
        QHash<QString, QJsonObject> entries;
        for (const auto &entry : module.value(QStringLiteral("entries")).toArray()) {
            entries.insert(entry.toObject().value(QStringLiteral("key")).toString(), entry.toObject());
        }
        const auto changes = ctx.arguments.value(QStringLiteral("changes")).toObject();
        QJsonArray rows, ignored;
        for (auto it = changes.begin(); it != changes.end(); ++it) {
            const bool uud = it.key() == QLatin1String("General/Mozaic search strings");
            QString value;
            if (it.value().isArray()) {
                QStringList items;
                for (const auto &item : it.value().toArray()) items << item.toVariant().toString();
                value = items.join(uud ? QStringLiteral("/") : QStringLiteral(","));
            } else if (it.value().isBool() || it.value().isDouble()) {
                value = QString::fromUtf8(QJsonDocument(QJsonArray{it.value()}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
            } else if (it.value().isString()) {
                value = it.value().toString();
            } else {
                ctx.toolError(QStringLiteral("value-must-be-text"), QStringLiteral("not-executed"), {
                    {QStringLiteral("key"), it.key()},
                    {QStringLiteral("hint"), QStringLiteral("Give each setting's full new value as text (a number or true/false also works; a keyword list may be an array of strings), e.g. {\"%1\":\"%2\"}.")
                        .arg(it.key(), uud ? QStringLiteral("mozaic/mosaic/censor") : QStringLiteral("mosaic,censored"))}
                });
                return true;
            }
            if (!entries.isEmpty() && !entries.contains(it.key())) { ignored.append(it.key()); continue; }
            const auto entry = entries.value(it.key());
            rows.append(QJsonObject{
                {QStringLiteral("key"), it.key()}, {QStringLiteral("old"), entry.value(QStringLiteral("value"))},
                {QStringLiteral("new"), deployment::normalizeDemosaicValue(it.key(), value)},
                {QStringLiteral("restart"), entry.value(QStringLiteral("applies")) == QLatin1String("restart")
                    || (entry.isEmpty() && module.value(QStringLiteral("module")) == QLatin1String("DumbType"))}
            });
        }
        if (rows.isEmpty()) {
            ctx.completeTool({
                {QStringLiteral("executed"), false}, {QStringLiteral("state"), QStringLiteral("not-executed")},
                {QStringLiteral("module"), module.value(QStringLiteral("module"))}, {QStringLiteral("ignored"), ignored},
                {QStringLiteral("hint"), QStringLiteral("None of these keys is in this module's config; use the Section/Key names from get_demosaic_config.")}
            });
            return true;
        }
        ctx.demosaicState = {
            {QStringLiteral("module"), module.value(QStringLiteral("module"))},
            {QStringLiteral("guid"), module.value(QStringLiteral("guid"))},
            {QStringLiteral("cfg"), module.value(QStringLiteral("cfg"))},
            {QStringLiteral("changes"), rows},
            {QStringLiteral("ignored"), ignored}
        };
        if (!ctx.isRepliedAuthorized(QStringLiteral("set_demosaic_config"), ctx.arguments)) {
            ctx.requestConfirmation({
                {QStringLiteral("tool"), QStringLiteral("set_demosaic_config")},
                {QStringLiteral("module"), module.value(QStringLiteral("module"))},
                {QStringLiteral("changes"), rows}
            });
            return true;
        }
        ctx.clearRepliedKey();
        return applyDemosaicConfig(ctx);
    }

    bool applyDemosaicConfig(AgentHooksContext &ctx) const override
    {
        QList<std::pair<QString, QString>> changes;
        for (const auto &row : ctx.demosaicState.value(QStringLiteral("changes")).toArray()) {
            changes.append({row.toObject().value(QStringLiteral("key")).toString(),
                            row.toObject().value(QStringLiteral("new")).toString()});
        }
        QString err;
        if (!deployment::writeDemosaicConfig(ctx.gameDir, QDir::fromNativeSeparators(ctx.demosaicState.value(QStringLiteral("cfg")).toString()), changes, &err)) {
            ctx.toolError(QStringLiteral("demosaic-config-write-failed"), QStringLiteral("not-executed"), {{QStringLiteral("hint"), err}});
            return true;
        }
        if (!ctx.session.sessionId.isEmpty()) {
            ctx.sendBridge(QStringLiteral("/demosaic/config"),
                           {{QStringLiteral("guids"), QJsonArray{ctx.demosaicState.value(QStringLiteral("guid"))}},
                            {QStringLiteral("reload"), true}},
                           QStringLiteral("demosaic-set"));
        } else {
            completeDemosaicConfig(ctx, {}, QStringLiteral("not-loaded"), {});
        }
        return true;
    }

    bool completeDemosaicConfig(AgentHooksContext &ctx,
                                const QJsonObject &live,
                                const QString &status,
                                const QString &detail) const override
    {
        const auto same = [](const QString &a, const QString &b) {
            bool okA = false, okB = false;
            const double x = a.toDouble(&okA), y = b.toDouble(&okB);
            return a.compare(b, Qt::CaseInsensitive) == 0 || (okA && okB && qFuzzyCompare(x + 1, y + 1));
        };
        QJsonArray rows;
        for (const auto &item : ctx.demosaicState.value(QStringLiteral("changes")).toArray()) {
            auto row = item.toObject();
            const auto key = row.value(QStringLiteral("key")).toString();
            if (status == QLatin1String("not-loaded")) row[QStringLiteral("outcome")] = QStringLiteral("next-launch");
            else if (status != QLatin1String("read-back")) row[QStringLiteral("outcome")] = status;
            else if (!live.contains(key)) {
                row[QStringLiteral("outcome")] = QStringLiteral("rejected");
                row[QStringLiteral("reason")] = QStringLiteral("the running plugin has no such setting");
            } else if (!same(live.value(key).toString(), row.value(QStringLiteral("new")).toString())) {
                row[QStringLiteral("outcome")] = QStringLiteral("rejected");
                row[QStringLiteral("kept")] = live.value(key);
            } else {
                row[QStringLiteral("outcome")] = row.value(QStringLiteral("restart")).toBool()
                    ? QStringLiteral("next-launch") : QStringLiteral("applied-live");
            }
            rows.append(row);
        }
        QJsonObject result{
            {QStringLiteral("executed"), true}, {QStringLiteral("state"), QStringLiteral("completed")},
            {QStringLiteral("module"), ctx.demosaicState.value(QStringLiteral("module"))},
            {QStringLiteral("changes"), rows},
            {QStringLiteral("restorePoint"), QStringLiteral("recorded as \"Demosaic settings\"; the user can restore to before it with Restore in the launch tab")},
            {QStringLiteral("note"), QStringLiteral("Objects a demosaic plugin already hid stay hidden until the scene reloads or the game restarts.")}
        };
        if (!ctx.demosaicState.value(QStringLiteral("ignored")).toArray().isEmpty()) {
            result[QStringLiteral("ignored")] = ctx.demosaicState.value(QStringLiteral("ignored"));
        }
        if (status == QLatin1String("reload-failed")) result[QStringLiteral("reloadError")] = detail;
        if (status == QLatin1String("unknown")) {
            result[QStringLiteral("hint")] = QStringLiteral("The cfg file was written, but the game did not confirm the reload (%1). Check what the running plugin uses with get_demosaic_config.").arg(detail);
        }
        const bool il2cpp = ctx.appState.value(QStringLiteral("game")).toObject().value(QStringLiteral("runtime")) == QLatin1String("il2cpp");
        const bool demosaicOn = ctx.appState.value(QStringLiteral("deploy")).toObject().value(QStringLiteral("options")).toObject().value(QStringLiteral("demosaic")).toBool(true);
        if (!demosaicOn || !ConfigManager::loadDemosaicModulesForGame(ctx.gameDir, deployment::defaultDemosaicModules(ctx.gameDir, il2cpp)).contains(ctx.demosaicState.value(QStringLiteral("module")).toString())) {
            result[QStringLiteral("warning")] = QStringLiteral("This module is not selected for the next launch, so anonGameTools' fresh install will remove it and this config then. Select it with set_demosaic_modules (and keep the demosaic switch on) to keep the change.");
        }
        ctx.completeTool(result);
        return true;
    }

    bool handleSetDemosaicModules(AgentHooksContext &ctx, QJsonObject &mutableArgs) const override
    {
        const QString appRuntime = ctx.appState.value(QStringLiteral("game")).toObject().value(QStringLiteral("runtime")).toString();
        const auto known = !appRuntime.isEmpty()
            ? availableDemosaicModules(ctx.appState)
            : deployment::demosaicModules(ctx.session.runtime == QLatin1String("il2cpp"));
        QJsonArray modules, dropped;
        for (const auto &item : mutableArgs.value(QStringLiteral("modules")).toArray()) {
            (known.contains(item.toString()) ? modules : dropped).append(item);
        }
        mutableArgs[QStringLiteral("modules")] = modules;
        mutableArgs[QStringLiteral("dropped")] = dropped;
        if (!ctx.isRepliedAuthorized(QStringLiteral("set_demosaic_modules"), mutableArgs)) {
            ctx.requestConfirmation({{QStringLiteral("tool"), QStringLiteral("set_demosaic_modules")}, {QStringLiteral("modules"), modules}});
            return true;
        }
        ctx.clearRepliedKey();
        return saveDemosaicModules(ctx);
    }

    bool saveDemosaicModules(AgentHooksContext &ctx) const override
    {
        QStringList modules;
        for (const auto &item : ctx.arguments.value(QStringLiteral("modules")).toArray()) modules << item.toString();
        ConfigManager::saveDemosaicModulesForGame(ctx.gameDir, modules);
        if (ctx.emitDemosaicModulesChanged) ctx.emitDemosaicModulesChanged(ctx.gameDir);
        ctx.completeTool({
            {QStringLiteral("confirmed"), true}, {QStringLiteral("executed"), true},
            {QStringLiteral("state"), QStringLiteral("completed")},
            {QStringLiteral("modules"), ctx.arguments.value(QStringLiteral("modules"))},
            {QStringLiteral("dropped"), ctx.arguments.value(QStringLiteral("dropped"))},
            {QStringLiteral("takesEffect"), QStringLiteral("next-launch")}
        });
        return true;
    }

    bool handleInspectDemosaicScene(AgentHooksContext &ctx) const override
    {
        auto args = ctx.arguments;
        QJsonArray modules, guids;
        if (!ctx.gameDir.isEmpty()) {
            modules = deployment::demosaicConfigs(ctx.gameDir);
            for (const auto &item : modules) {
                const auto guid = item.toObject().value(QStringLiteral("guid")).toString();
                if (!guid.isEmpty()) guids.append(guid);
            }
        }
        ctx.demosaicState = {{QStringLiteral("modules"), modules}};
        if (!guids.isEmpty()) args[QStringLiteral("configGuids")] = guids;
        ctx.sendBridge(QStringLiteral("/mosaic/inspect"), args, QStringLiteral("mosaic-inspect"));
        return true;
    }

    bool handleInspectGameCode(AgentHooksContext &ctx) const override
    {
        const auto mode = ctx.arguments.value(QStringLiteral("mode")).toString().trimmed().toLower();
        if (mode != QLatin1String("find_refs") && mode != QLatin1String("read_method")) {
            ctx.toolError(QStringLiteral("invalid-code-inspect-mode"), QStringLiteral("not-executed"), {});
            return true;
        }
        const bool hasMonoCodeCap = ctx.requestCaps.value(QStringLiteral("code")).toObject().value(QStringLiteral("status")).toString() == QLatin1String("available");
        const bool isIl2Cpp = !hasMonoCodeCap && (
            ctx.session.runtime.compare(QStringLiteral("il2cpp"), Qt::CaseInsensitive) == 0
            || ctx.requestCaps.value(QStringLiteral("runtime")).toString().compare(QStringLiteral("il2cpp"), Qt::CaseInsensitive) == 0
            || (!ctx.gameDir.isEmpty() && deployment::isIl2CppGame(ctx.gameDir)));
        if (mode == QLatin1String("find_refs")) {
            const auto q = ctx.arguments.value(QStringLiteral("query")).toString().trimmed();
            if (q.isEmpty()) { ctx.toolError(QStringLiteral("query-required"), QStringLiteral("not-executed"), {}); return true; }
            if (!isIl2Cpp) { ctx.sendBridge(QStringLiteral("/code/inspect"), ctx.arguments, QStringLiteral("code-inspect")); return true; }
            const int limit = ctx.arguments.value(QStringLiteral("limit")).toInt() > 0 ? ctx.arguments.value(QStringLiteral("limit")).toInt() : 25;
            const int offset = qMax(0, ctx.arguments.value(QStringLiteral("offset")).toInt());
            if (ctx.requestCaps.value(QStringLiteral("types.search")).toObject().value(QStringLiteral("status")).toString() == QLatin1String("available")) {
                ctx.sendBridge(QStringLiteral("/types/search"), {{QStringLiteral("query"), q}, {QStringLiteral("offset"), offset}}, QStringLiteral("code-inspect-il2cpp-refs"));
                return true;
            }
            const QString gameDir = ctx.gameDir;
            auto &evidence = ctx.evidence;
            auto complete = ctx.completeTool;
            ctx.runAsyncTool(
                [gameDir, q, limit, offset]() -> QJsonObject {
                    const auto meta = hostinspect::searchIl2CppMetadataStrings(gameDir, q, limit, offset);
                    return QJsonObject{{QStringLiteral("mode"), QStringLiteral("find_refs")}, {QStringLiteral("runtime"), QStringLiteral("il2cpp")},
                                       {QStringLiteral("query"), q}, {QStringLiteral("metadataStrings"), meta}, {QStringLiteral("types"), QJsonArray{}}};
                },
                [&evidence, complete](const QJsonObject &out) {
                    if (!evidence.contains(QStringLiteral("target"))) evidence[QStringLiteral("state")] = QStringLiteral("read");
                    complete(out);
                });
            return true;
        }
        const auto typeName = ctx.arguments.value(QStringLiteral("type")).toString().trimmed();
        if (typeName.isEmpty()) { ctx.toolError(QStringLiteral("type-required"), QStringLiteral("not-executed"), {}); return true; }
        if (!isIl2Cpp) {
            if (ctx.arguments.value(QStringLiteral("method")).toString().trimmed().isEmpty()) {
                ctx.toolError(QStringLiteral("method-required"), QStringLiteral("not-executed"), {});
                return true;
            }
            ctx.sendBridge(QStringLiteral("/code/inspect"), ctx.arguments, QStringLiteral("code-inspect"));
            return true;
        }
        if (ctx.requestCaps.value(QStringLiteral("types.search")).toObject().value(QStringLiteral("status")).toString() == QLatin1String("available")) {
            ctx.sendBridge(QStringLiteral("/types/search"), {{QStringLiteral("query"), typeName}, {QStringLiteral("offset"), 0}}, QStringLiteral("code-inspect-il2cpp-method"));
            return true;
        }
        if (!ctx.evidence.contains(QStringLiteral("target"))) ctx.evidence[QStringLiteral("state")] = QStringLiteral("read");
        ctx.completeTool(QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("read_method")}, {QStringLiteral("runtime"), QStringLiteral("il2cpp")},
            {QStringLiteral("ilAvailable"), false}, {QStringLiteral("type"), typeName},
            {QStringLiteral("method"), ctx.arguments.value(QStringLiteral("method")).toString().trimmed()},
            {QStringLiteral("types"), QJsonArray{}},
            {QStringLiteral("note"), QStringLiteral("Native IL2CPP builds compile C# to native code and do not contain managed IL bodies. Use inspect_game_code with mode \"find_refs\" (global-metadata.dat string literals) or inspect_game_progression to trace conditions and state.")}
        });
        return true;
    }

    bool onBridgeResult(AgentHooksContext &ctx,
                        const QString &path,
                        const QString &stage,
                        const QString &state,
                        const QJsonObject &envelope,
                        const QJsonObject &result) const override
    {
        if (stage == QLatin1String("demosaic-get") || stage == QLatin1String("demosaic-set")) {
            const QString err = envelopeError(envelope);
            const bool failed = !err.isEmpty() || isFailureEnvelopeState(state) || state == QLatin1String("unknown") || state == QLatin1String("executed-unverified");
            const auto configs = failed ? QJsonObject{} : result.value(QStringLiteral("configs")).toObject();
            if (stage == QLatin1String("demosaic-set")) {
                const auto guid = ctx.demosaicState.value(QStringLiteral("guid")).toString();
                const auto reloadError = result.value(QStringLiteral("reloadErrors")).toObject().value(guid).toString();
                if (state == QLatin1String("unknown") || state == QLatin1String("executed-unverified")) {
                    completeDemosaicConfig(ctx, {}, QStringLiteral("unknown"), err.isEmpty() ? state : err);
                } else if (!reloadError.isEmpty()) {
                    completeDemosaicConfig(ctx, {}, QStringLiteral("reload-failed"), reloadError);
                } else if (isFailureEnvelopeState(state) || !err.isEmpty()) {
                    completeDemosaicConfig(ctx, {}, QStringLiteral("reload-failed"), err.isEmpty() ? state : err);
                } else {
                    completeDemosaicConfig(ctx, configs.value(guid).toObject(), configs.contains(guid) ? QStringLiteral("read-back") : QStringLiteral("not-loaded"), {});
                }
                return true;
            }
            QJsonArray modules;
            for (const auto &item : ctx.demosaicState.value(QStringLiteral("modules")).toArray()) {
                auto module = item.toObject();
                const auto live = configs.value(module.value(QStringLiteral("guid")).toString()).toObject();
                if (!failed) module[QStringLiteral("loaded")] = configs.contains(module.value(QStringLiteral("guid")).toString());
                QJsonArray entries;
                for (const auto &value : module.value(QStringLiteral("entries")).toArray()) {
                    auto entry = value.toObject();
                    const auto key = entry.value(QStringLiteral("key")).toString();
                    if (live.contains(key) && live.value(key) != entry.value(QStringLiteral("value"))) entry[QStringLiteral("live")] = live.value(key);
                    entries.append(entry);
                }
                module[QStringLiteral("entries")] = entries;
                modules.append(module);
            }
            ctx.demosaicState[QStringLiteral("modules")] = modules;
            ctx.completeTool(ctx.demosaicState);
            return true;
        }

        if (stage == QLatin1String("mosaic-inspect")) {
            const auto cacheMember = [&ctx](const QString &objId, const QString &type, const QString &memberName, bool writable) {
                if (objId.isEmpty() || memberName.isEmpty()) return;
                ctx.observedObjects.insert(objId);
                auto insp = ctx.inspections.value(objId);
                if (!insp.contains(QStringLiteral("type")) && !type.isEmpty()) insp[QStringLiteral("type")] = type;
                auto members = insp.value(QStringLiteral("members")).toArray();
                bool exists = false;
                for (const auto &m : members) {
                    if (m.toObject().value(QStringLiteral("name")).toString() == memberName) { exists = true; break; }
                }
                if (!exists) members.append(QJsonObject{{QStringLiteral("name"), memberName}, {QStringLiteral("readable"), true}, {QStringLiteral("writable"), writable}});
                insp[QStringLiteral("members")] = members;
                ctx.inspections[objId] = insp;
            };
            for (const auto &item : result.value(QStringLiteral("renderers")).toArray()) {
                const auto obj = item.toObject();
                cacheMember(obj.value(QStringLiteral("objectId")).toString(), obj.value(QStringLiteral("type")).toString(), QStringLiteral("enabled"), true);
                const auto goId = obj.value(QStringLiteral("gameObjectId")).toString();
                if (!goId.isEmpty()) cacheMember(goId, QStringLiteral("UnityEngine.GameObject"), QStringLiteral("activeSelf"), false);
            }
            for (const auto &item : result.value(QStringLiteral("cameraEffects")).toArray()) {
                const auto obj = item.toObject();
                cacheMember(obj.value(QStringLiteral("objectId")).toString(), obj.value(QStringLiteral("type")).toString(), QStringLiteral("enabled"), true);
                const auto goId = obj.value(QStringLiteral("gameObjectId")).toString();
                if (!goId.isEmpty()) ctx.observedObjects.insert(goId);
            }
            for (const auto &item : result.value(QStringLiteral("switches")).toArray()) {
                const auto obj = item.toObject();
                cacheMember(obj.value(QStringLiteral("objectId")).toString(), obj.value(QStringLiteral("type")).toString(),
                            obj.value(QStringLiteral("member")).toString(), obj.value(QStringLiteral("writable")).toBool(true));
                const auto goId = obj.value(QStringLiteral("gameObjectId")).toString();
                if (!goId.isEmpty()) ctx.observedObjects.insert(goId);
            }
            auto merged = result;
            const auto liveConfigs = result.value(QStringLiteral("configs")).toObject();
            if (!ctx.gameDir.isEmpty()) {
                QJsonArray modules;
                for (const auto &item : ctx.demosaicState.value(QStringLiteral("modules")).toArray()) {
                    auto module = item.toObject();
                    const auto guid = module.value(QStringLiteral("guid")).toString();
                    if (result.contains(QStringLiteral("configs"))) {
                        module[QStringLiteral("loaded")] = liveConfigs.contains(guid);
                        const auto live = liveConfigs.value(guid).toObject();
                        QJsonArray entries;
                        for (const auto &v : module.value(QStringLiteral("entries")).toArray()) {
                            auto entry = v.toObject();
                            const auto key = entry.value(QStringLiteral("key")).toString();
                            if (live.contains(key) && live.value(key) != entry.value(QStringLiteral("value"))) entry[QStringLiteral("live")] = live.value(key);
                            entries.append(entry);
                        }
                        module[QStringLiteral("entries")] = entries;
                    }
                    modules.append(module);
                }
                merged[QStringLiteral("modules")] = modules;
                merged[QStringLiteral("log")] = QJsonArray::fromStringList(BoundedOutputMiddleware::boundOutput(deployment::demosaicLogLines(ctx.gameDir)));
            }
            merged.remove(QStringLiteral("configs"));
            if (!ctx.evidence.contains(QStringLiteral("target"))) ctx.evidence[QStringLiteral("state")] = QStringLiteral("read");
            ctx.completeTool(merged);
            return true;
        }

        if (stage == QLatin1String("world-inspect")) {
            if (result.value(QStringLiteral("activeCheats")).toObject().value(QStringLiteral("hooks")).isArray()) {
                ctx.hooks = result.value(QStringLiteral("activeCheats")).toObject().value(QStringLiteral("hooks")).toArray();
            }
            for (const auto &item : result.value(QStringLiteral("combatMethods")).toArray()) {
                const auto m = item.toObject();
                const auto objId = m.value(QStringLiteral("objectId")).toString();
                const auto methodId = m.value(QStringLiteral("methodId")).toString();
                if (objId.isEmpty() || methodId.isEmpty()) continue;
                ctx.observedObjects.insert(objId);
                auto insp = ctx.inspections.value(objId);
                if (!insp.contains(QStringLiteral("type")) && !m.value(QStringLiteral("type")).toString().isEmpty()) {
                    insp[QStringLiteral("type")] = m.value(QStringLiteral("type")).toString();
                }
                auto methods = insp.value(QStringLiteral("methods")).toArray();
                bool exists = false;
                for (const auto &existing : methods) {
                    if (existing.toObject().value(QStringLiteral("methodId")).toString() == methodId) { exists = true; break; }
                }
                if (!exists) {
                    methods.append(QJsonObject{
                        {QStringLiteral("methodId"), methodId}, {QStringLiteral("name"), m.value(QStringLiteral("name"))},
                        {QStringLiteral("declaringType"), m.value(QStringLiteral("declaringType"))},
                        {QStringLiteral("parameters"), m.value(QStringLiteral("parameters"))},
                        {QStringLiteral("static"), m.value(QStringLiteral("static"))}, {QStringLiteral("supported"), true}
                    });
                }
                insp[QStringLiteral("methods")] = methods;
                ctx.inspections[objId] = insp;
            }
            if (!ctx.evidence.contains(QStringLiteral("target"))) ctx.evidence[QStringLiteral("state")] = QStringLiteral("read");
            ctx.completeTool(result);
            return true;
        }

        if (stage == QLatin1String("progression-inspect")) {
            const auto query = ctx.arguments.value(QStringLiteral("query")).toString().trimmed();
            const int explicitLimit = ctx.arguments.value(QStringLiteral("limit")).toInt();
            const int limit = explicitLimit > 0 ? explicitLimit : 25;
            const int prefLimit = explicitLimit > 0 ? explicitLimit : 50;
            const bool includePrefs = !ctx.arguments.contains(QStringLiteral("includePlayerPrefs")) || ctx.arguments.value(QStringLiteral("includePlayerPrefs")).toBool(true);
            const bool includeFiles = !ctx.arguments.contains(QStringLiteral("includeSaveFiles")) || ctx.arguments.value(QStringLiteral("includeSaveFiles")).toBool(true);
            const QString gameDir = ctx.gameDir;
            const QString prefsRoot = ctx.playerPrefsRootOverride;
            auto &evidence = ctx.evidence;
            auto complete = ctx.completeTool;
            ctx.runAsyncTool(
                [merged = result, gameDir, query, limit, prefLimit, includePrefs, includeFiles, prefsRoot]() mutable -> QJsonObject {
                    const auto appInfo = hostinspect::readUnityAppInfo(gameDir);
                    merged[QStringLiteral("appInfo")] = QJsonObject{{QStringLiteral("company"), appInfo.company}, {QStringLiteral("product"), appInfo.product}, {QStringLiteral("valid"), appInfo.valid()}};
                    if (includePrefs) merged[QStringLiteral("playerPrefs")] = hostinspect::readPlayerPrefs(appInfo.company, appInfo.product, query, prefLimit, prefsRoot);
                    if (includeFiles) merged[QStringLiteral("saveFiles")] = hostinspect::listReadableSaveFiles(gameDir, appInfo.company, appInfo.product, query, qMin(limit, 25));
                    return merged;
                },
                [&evidence, complete](const QJsonObject &merged) {
                    if (!evidence.contains(QStringLiteral("target"))) evidence[QStringLiteral("state")] = QStringLiteral("read");
                    complete(merged);
                });
            return true;
        }

        if (stage == QLatin1String("code-inspect-il2cpp-refs")) {
            const auto q = ctx.arguments.value(QStringLiteral("query")).toString().trimmed();
            const int limit = ctx.arguments.value(QStringLiteral("limit")).toInt() > 0 ? ctx.arguments.value(QStringLiteral("limit")).toInt() : 25;
            const int offset = qMax(0, ctx.arguments.value(QStringLiteral("offset")).toInt());
            const QString gameDir = ctx.gameDir;
            const QJsonArray types = result.value(QStringLiteral("types")).toArray();
            const int typesTotal = result.value(QStringLiteral("total")).toInt();
            auto &evidence = ctx.evidence;
            auto complete = ctx.completeTool;
            ctx.runAsyncTool(
                [gameDir, q, limit, offset, types, typesTotal]() -> QJsonObject {
                    const auto meta = hostinspect::searchIl2CppMetadataStrings(gameDir, q, limit, offset);
                    return QJsonObject{
                        {QStringLiteral("mode"), QStringLiteral("find_refs")}, {QStringLiteral("runtime"), QStringLiteral("il2cpp")},
                        {QStringLiteral("query"), q}, {QStringLiteral("metadataStrings"), meta},
                        {QStringLiteral("types"), types}, {QStringLiteral("typesTotal"), typesTotal}, {QStringLiteral("offset"), offset}
                    };
                },
                [&evidence, complete](const QJsonObject &merged) {
                    if (!evidence.contains(QStringLiteral("target"))) evidence[QStringLiteral("state")] = QStringLiteral("read");
                    complete(merged);
                });
            return true;
        }

        if (stage == QLatin1String("code-inspect-il2cpp-method")) {
            QJsonObject merged{
                {QStringLiteral("mode"), QStringLiteral("read_method")}, {QStringLiteral("runtime"), QStringLiteral("il2cpp")},
                {QStringLiteral("ilAvailable"), false},
                {QStringLiteral("type"), ctx.arguments.value(QStringLiteral("type")).toString().trimmed()},
                {QStringLiteral("method"), ctx.arguments.value(QStringLiteral("method")).toString().trimmed()},
                {QStringLiteral("types"), result.value(QStringLiteral("types")).toArray()},
                {QStringLiteral("typesTotal"), result.value(QStringLiteral("total")).toInt()},
                {QStringLiteral("note"), QStringLiteral("Native IL2CPP builds compile C# to native code and do not contain managed IL bodies. Showing matching type, member, and method metadata instead; use inspect_game_code with mode \"find_refs\" (global-metadata.dat string literals) or inspect_game_progression to trace conditions and state.")}
            };
            if (!ctx.evidence.contains(QStringLiteral("target"))) ctx.evidence[QStringLiteral("state")] = QStringLiteral("read");
            ctx.completeTool(merged);
            return true;
        }

        if (path == QLatin1String("/stats/find") && ctx.arguments.value(QStringLiteral("includePlayerPrefs")).toBool() && !ctx.gameDir.isEmpty()) {
            const QString gameDir = ctx.gameDir;
            const auto q = ctx.arguments.value(QStringLiteral("query")).toString().trimmed();
            const int prefLimit = ctx.arguments.value(QStringLiteral("limit")).toInt() > 0 ? ctx.arguments.value(QStringLiteral("limit")).toInt() : 50;
            const QString prefsRoot = ctx.playerPrefsRootOverride;
            auto complete = ctx.completeTool;
            ctx.runAsyncTool(
                [merged = result, gameDir, q, prefLimit, prefsRoot]() mutable -> QJsonObject {
                    const auto appInfo = hostinspect::readUnityAppInfo(gameDir);
                    merged[QStringLiteral("appInfo")] = QJsonObject{{QStringLiteral("company"), appInfo.company}, {QStringLiteral("product"), appInfo.product}, {QStringLiteral("valid"), appInfo.valid()}};
                    merged[QStringLiteral("playerPrefs")] = hostinspect::readPlayerPrefs(appInfo.company, appInfo.product, q, prefLimit, prefsRoot);
                    return merged;
                },
                [complete](const QJsonObject &merged) { complete(merged); });
            return true;
        }
        return false;
    }

    bool onBridgeFailure(AgentHooksContext &ctx,
                         const QString &stage,
                         const QString &error) const override
    {
        if (stage == QLatin1String("demosaic-set")) {
            completeDemosaicConfig(ctx, {}, QStringLiteral("unknown"), error);
            return true;
        }
        if (stage == QLatin1String("demosaic-get")) {
            ctx.completeTool(ctx.demosaicState);
            return true;
        }
        return false;
    }
};

} // namespace

BackendHooksRegistry &BackendHooksRegistry::instance()
{
    static BackendHooksRegistry reg;
    return reg;
}

namespace {
std::once_flag s_builtinHooksOnce;
} // namespace

void BackendHooksRegistry::ensureBuiltinRegistered() const
{
    registerBuiltinAgentHooks();
}

void BackendHooksRegistry::registerHooks(const QString &bridgeKey, std::shared_ptr<IBackendAgentHooks> hooks)
{
    if (bridgeKey.trimmed().isEmpty() || !hooks) return;
    QMutexLocker locker(&m_mutex);
    m_hooks.insert(bridgeKey.trimmed().toLower(), std::move(hooks));
}

void BackendHooksRegistry::registerDefaultPreLaunchHooks(std::shared_ptr<IBackendAgentHooks> hooks)
{
    QMutexLocker locker(&m_mutex);
    m_defaultPreLaunch = std::move(hooks);
}

const IBackendAgentHooks *BackendHooksRegistry::find(const QString &bridgeKey) const
{
    ensureBuiltinRegistered();
    const QString key = bridgeKey.trimmed().toLower();
    if (key.isEmpty()) return nullptr;
    QMutexLocker locker(&m_mutex);
    const auto it = m_hooks.constFind(key);
    return (it != m_hooks.constEnd() && it.value()) ? it.value().get() : nullptr;
}

const IBackendAgentHooks *BackendHooksRegistry::defaultPreLaunchHooks() const
{
    ensureBuiltinRegistered();
    QMutexLocker locker(&m_mutex);
    return m_defaultPreLaunch.get();
}

void registerBuiltinAgentHooks()
{
    std::call_once(s_builtinHooksOnce, []() {
        auto &reg = BackendHooksRegistry::instance();
        auto unity = std::make_shared<UnityAgentHooks>();
        reg.registerHooks(QStringLiteral("unity"), unity);
        reg.registerDefaultPreLaunchHooks(unity);
    });
}

} // namespace agt::agent
