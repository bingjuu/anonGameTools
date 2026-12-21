// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/ToolSpecRegistration.h"
#include "detail/UnityAgentControllerInternal.h"

namespace agt::agent::detail {

void registerMemoryToolSpecs(ToolRegistry &reg)
{
    const auto hasMemory = [](const ToolAvailabilityContext &ctx) { return ctx.hasMemoryEngine; };
    const QJsonArray fullValueTypes{
        QStringLiteral("i8"), QStringLiteral("i16"), QStringLiteral("i32"), QStringLiteral("i64"),
        QStringLiteral("u8"), QStringLiteral("u16"), QStringLiteral("u32"), QStringLiteral("u64"),
        QStringLiteral("f32"), QStringLiteral("f64"), QStringLiteral("v8_smi"), QStringLiteral("ruby_fixnum"),
        QStringLiteral("utf8"), QStringLiteral("utf16")
    };

    // 1. mem_attach_game
    {
        ToolSpec s;
        s.name = QStringLiteral("mem_attach_game");
        s.domain = ToolDomain::Memory;
        s.schemaOrder = 350;
        s.displayLabelEn = QStringLiteral("Attach game process");
        s.displayLabelZh = QStringLiteral("附加游戏进程");
        s.safetyTier = SafetyTier::T0;
        s.progressKind = ProgressKind::Neutral;
        s.availabilityPred = hasMemory;
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("pid-or-filter-required")) {
                return QStringLiteral("mem_attach_game with action \"attach\" requires either pid or name_filter.");
            }
            if (error == QLatin1String("invalid-mem-action")) {
                return QStringLiteral("Provide a valid action for this memory tool and retry.");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Discover or attach to any running single-player Windows game process for native memory editing (works directly for non-Unity games such as RPG Maker MZ/MV/VX Ace, NW.js/Electron, Unreal, Godot, Ren'Py, native C++, or Unity games without Bridge — NO injection or Launch tab needed). "
                "action \"list\" filters out OS/browser/IDE noise and Chromium gpu/utility/crashpad helpers, detects engineHint (rpgmaker-mz/mv/ruby, nwjs-electron, unity, unreal, renpy, godot, native) and process roles, and ranks visible windowed games and high-RAM JS renderers first; "
                "\"attach\" attaches by pid or name_filter and by default (auto_select_renderer=true) automatically redirects NW.js/Electron/RPG Maker MV/MZ browser processes to their highest-RAM V8 --type=renderer child process; \"status\" checks attached process, engineHint, encodingHint and active freeze/patch counts; \"detach\" stops freezes, reverts code patches, clears scan state and closes the handle.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("action"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("list"), QStringLiteral("attach"), QStringLiteral("detach"), QStringLiteral("status")}},
                    {QStringLiteral("description"), QStringLiteral("Operation: \"list\" game processes, \"attach\" by pid or name_filter, \"status\", or \"detach\".")}
                }},
                {QStringLiteral("pid"), described("integer", QStringLiteral("Optional: target process ID to attach to when action is \"attach\"."))},
                {QStringLiteral("name_filter"), described("string", QStringLiteral("Optional: case-insensitive substring matching process exe name or window title for \"list\" or \"attach\"."))},
                {QStringLiteral("auto_select_renderer"), described("boolean", QStringLiteral("Optional: when true (default), automatically redirects NW.js/Electron/RPG Maker MV/MZ browser processes to their highest-RAM --type=renderer child process."))}
            }, QJsonArray{QStringLiteral("action")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execMemAttachGame(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 2. mem_locate_value
    {
        ToolSpec s;
        s.name = QStringLiteral("mem_locate_value");
        s.domain = ToolDomain::Memory;
        s.schemaOrder = 360;
        s.displayLabelEn = QStringLiteral("Locate memory value");
        s.displayLabelZh = QStringLiteral("定位内存数值");
        s.safetyTier = SafetyTier::T0;
        s.progressKind = ProgressKind::Neutral;
        s.availabilityPred = hasMemory;
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("mem-not-attached")) {
                return QStringLiteral("No target process is attached yet. Call mem_attach_game with action \"list\" or \"attach\" first.");
            }
            if (error == QLatin1String("invalid-mem-action")) {
                return QStringLiteral("Provide a valid action for this memory tool and retry.");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Goal-oriented bounded-memory scanner for finding gold, HP, ammo, stats, or items in the attached process (action: start | narrow | status | reset). "
                "Defaults to engine-aware type \"auto\": scans v8_smi (2*n) + f64 + i32 + f32 for RPG Maker MV/MZ / NW.js / Electron, ruby_fixnum (2*n+1) + i32 + f64 for RPG Maker XP/VX/VX Ace, and i32 + f32 + f64 + i64 for standard native games, transparently decoding/encoding values and detecting nearby +-0x200 mirror/display-copy addresses once hits converge (<=24). "
                "Always follow the returned next_action: \"ask_user_to_change\" -> ask the user to change the value once in-game then call narrow; \"ready_to_apply\" -> review candidates/nearbyMirrors and call mem_apply_value_cheat; \"escalate_unknown_scan\" -> switch to compare:\"unknown\" then narrow with increased/decreased/changed.");
        };
        s.parametersBuilder = [fullValueTypes](const ToolSchemaContext &) {
            QJsonArray locateTypes{QStringLiteral("auto")};
            for (const auto &v : fullValueTypes) locateTypes.append(v);
            return makeParameters({
                {QStringLiteral("action"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("start"), QStringLiteral("narrow"), QStringLiteral("status"), QStringLiteral("reset")}},
                    {QStringLiteral("description"), QStringLiteral("Scanner step: \"start\" a new scan, \"narrow\" existing candidates, check \"status\", or \"reset\" the scan session.")}
                }},
                {QStringLiteral("value"), described("string", QStringLiteral("Target value as text (e.g. \"1200\" or \"75.5\"), lower bound for \"range\", or delta for \"increased_by\"/\"decreased_by\"."))},
                {QStringLiteral("value_max"), described("string", QStringLiteral("Optional: upper bound as text when compare is \"range\"."))},
                {QStringLiteral("type"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), locateTypes},
                    {QStringLiteral("description"), QStringLiteral("Optional: value type to scan; defaults to engine-aware \"auto\" (automatically includes v8_smi/f64 for RPG Maker MV/MZ & NW.js/Electron, ruby_fixnum for RPG Maker XP/VX/VX Ace, or i32/f32/f64/i64 for native games).")}
                }},
                {QStringLiteral("compare"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("exact"), QStringLiteral("range"), QStringLiteral("unknown"), QStringLiteral("changed"), QStringLiteral("unchanged"), QStringLiteral("increased"), QStringLiteral("decreased"), QStringLiteral("increased_by"), QStringLiteral("decreased_by")}},
                    {QStringLiteral("description"), QStringLiteral("Optional: comparison mode; defaults to \"exact\". Use \"unknown\" on start when the exact number is not shown on screen.")}
                }},
                {QStringLiteral("fast_scan"), described("boolean", QStringLiteral("Optional: true (default) for natural alignment, false for 1-byte stepping."))},
                {QStringLiteral("float_tolerance"), described("number", QStringLiteral("Optional: float/double match tolerance (defaults to 0.5 for integer-looking values, 0.01 for fractional values)."))},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: maximum candidates to return, default 24."))}
            }, QJsonArray{QStringLiteral("action")});
        };
        s.isEmptyResultPred = [](const QJsonObject &args, const QJsonObject &result, const QString &) {
            return args.value(QStringLiteral("action")).toString() != QLatin1String("reset")
                && result.value(QStringLiteral("totalHits")).toInteger(-1) == 0;
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execMemLocateValue(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 3. mem_apply_value_cheat
    {
        ToolSpec s;
        s.name = QStringLiteral("mem_apply_value_cheat");
        s.domain = ToolDomain::Memory;
        s.schemaOrder = 370;
        s.displayLabelEn = QStringLiteral("Apply memory cheat");
        s.displayLabelZh = QStringLiteral("修改内存数值");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.availabilityPred = hasMemory;
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("mem-not-attached")) {
                return QStringLiteral("No target process is attached yet. Call mem_attach_game with action \"list\" or \"attach\" first.");
            }
            if (error == QLatin1String("invalid-mem-action")) {
                return QStringLiteral("Provide a valid action for this memory tool and retry.");
            }
            if (error == QLatin1String("mem-targets-required")) {
                return QStringLiteral("mem_apply_value_cheat with set/freeze/unfreeze requires a non-empty targets array with valid hex addresses.");
            }
            if (error == QLatin1String("stale-memory-target") || error == QLatin1String("stale-tagged-slot")) {
                return QStringLiteral("One or more target addresses failed live pre-read or no longer hold a valid V8 Smi / Ruby Fixnum (likely relocated by GC into a pointer). Run mem_locate_value(action=\"narrow\") or start a fresh scan and only pass verified live addresses.");
            }
            if (error == QLatin1String("invalid-address")) {
                return QStringLiteral("Pass a valid memory address as a hex string copied from mem_locate_value, mem_inspect_memory, or mem_analyze_value_writer, e.g. \"0x7FF612340000\".");
            }
            return {};
        };
        s.confirmTitleBuilder = [](const QJsonObject &summary) -> BilingualTitle {
            const QString act = summary.value(QStringLiteral("action")).toString();
            if (act == QLatin1String("revert") || act == QLatin1String("clear_all")) {
                return {QStringLiteral("Confirm memory revert"), QStringLiteral("确认撤销内存修改")};
            }
            return {QStringLiteral("Confirm memory cheat"), QStringLiteral("确认内存修改")};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Apply native memory value cheats under a single confirmation card (action: set | freeze | unfreeze | revert | clear_all). "
                "Supports updating or freezing multiple addresses at once (e.g. a real value plus its nearby display-copy mirror). Reads original values before writing, verifies with independent readback, and records undo entries; freezes run in the background and auto-stop when the game exits.");
        };
        s.parametersBuilder = [fullValueTypes](const ToolSchemaContext &) {
            const QJsonObject memTarget{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("properties"), QJsonObject{
                    {QStringLiteral("address"), described("string", QStringLiteral("Target memory address in hex, copied from mem_locate_value or mem_inspect_memory, e.g. \"0x7FF612340000\"."))},
                    {QStringLiteral("type"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("string")},
                        {QStringLiteral("enum"), fullValueTypes},
                        {QStringLiteral("description"), QStringLiteral("Value type for set or freeze, e.g. \"i32\", \"f32\", \"v8_smi\", or \"ruby_fixnum\".")}
                    }},
                    {QStringLiteral("value"), described("string", QStringLiteral("New logical value as text for set or freeze, e.g. \"9999\" or \"100.0\" (v8_smi and ruby_fixnum are encoded automatically)."))}
                }},
                {QStringLiteral("required"), QJsonArray{QStringLiteral("address")}}
            };
            return makeParameters({
                {QStringLiteral("action"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("set"), QStringLiteral("freeze"), QStringLiteral("unfreeze"), QStringLiteral("revert"), QStringLiteral("clear_all")}},
                    {QStringLiteral("description"), QStringLiteral("Cheat operation: \"set\" write once, \"freeze\" lock periodically, \"unfreeze\" stop locking targets, \"revert\" undo last write, or \"clear_all\" stop all freezes and revert all writes.")}
                }},
                {QStringLiteral("targets"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("array")},
                    {QStringLiteral("items"), memTarget},
                    {QStringLiteral("description"), QStringLiteral("Target addresses for set, freeze, or unfreeze (include nearby mirror pairs together when present).")}
                }},
                {QStringLiteral("interval_ms"), described("integer", QStringLiteral("Optional: freeze refresh interval in milliseconds (default 50, range 10-5000)."))}
            }, QJsonArray{QStringLiteral("action")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execMemApplyValueCheat(ctx.controller); };
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmMemApplyValueCheat(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 4. mem_inspect_memory
    {
        ToolSpec s;
        s.name = QStringLiteral("mem_inspect_memory");
        s.domain = ToolDomain::Memory;
        s.schemaOrder = 380;
        s.displayLabelEn = QStringLiteral("Inspect process memory");
        s.displayLabelZh = QStringLiteral("检查进程内存");
        s.safetyTier = SafetyTier::T0;
        s.progressKind = ProgressKind::TargetedRead;
        s.availabilityPred = hasMemory;
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("mem-not-attached")) {
                return QStringLiteral("No target process is attached yet. Call mem_attach_game with action \"list\" or \"attach\" first.");
            }
            if (error == QLatin1String("invalid-mem-action")) {
                return QStringLiteral("Provide a valid action for this memory tool and retry.");
            }
            if (error == QLatin1String("invalid-address")) {
                return QStringLiteral("Pass a valid memory address as a hex string copied from mem_locate_value, mem_inspect_memory, or mem_analyze_value_writer, e.g. \"0x7FF612340000\".");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Read-only escape hatch for native process memory when mem_locate_value is not enough: read a single address (action \"read\"), scan for an AOB hex byte pattern with ?? wildcards (\"aob_scan\"), resolve a multi-level pointer chain (\"pointer_chain\"), or list active freezes (\"list_freezes\").");
        };
        s.parametersBuilder = [fullValueTypes](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("action"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("read"), QStringLiteral("aob_scan"), QStringLiteral("pointer_chain"), QStringLiteral("list_freezes")}},
                    {QStringLiteral("description"), QStringLiteral("Inspection operation: \"read\" a single address, \"aob_scan\" for hex pattern, \"pointer_chain\" dereference, or \"list_freezes\".")}
                }},
                {QStringLiteral("address"), described("string", QStringLiteral("Memory address in hex for action \"read\", e.g. \"0x7FF612340000\"."))},
                {QStringLiteral("type"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), fullValueTypes},
                    {QStringLiteral("description"), QStringLiteral("Value type for \"read\", or optional final read type for \"pointer_chain\".")}
                }},
                {QStringLiteral("pattern"), described("string", QStringLiteral("Space-separated hex pattern with ?? wildcards for \"aob_scan\", e.g. \"48 8B ?? ?? 89 43 10\"."))},
                {QStringLiteral("module"), described("string", QStringLiteral("Optional module name (e.g. \"game.exe\") to scope \"aob_scan\" or anchor \"pointer_chain\"."))},
                {QStringLiteral("base_offset"), described("string", QStringLiteral("Hex or decimal offset from module base (or absolute address when module is omitted) for \"pointer_chain\", e.g. \"0x1A2B30\"."))},
                {QStringLiteral("offsets"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("array")},
                    {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                    {QStringLiteral("description"), QStringLiteral("Ordered byte offsets (may be negative) to dereference along the pointer chain, e.g. [24, 32].")}
                }},
                {QStringLiteral("limit"), described("integer", QStringLiteral("Optional: maximum matches for \"aob_scan\", default 20."))}
            }, QJsonArray{QStringLiteral("action")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execMemInspectMemory(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 5. mem_analyze_value_writer
    {
        ToolSpec s;
        s.name = QStringLiteral("mem_analyze_value_writer");
        s.domain = ToolDomain::Memory;
        s.schemaOrder = 390;
        s.displayLabelEn = QStringLiteral("Analyze memory writer");
        s.displayLabelZh = QStringLiteral("分析内存改写指令");
        s.safetyTier = SafetyTier::T0;
        s.progressKind = ProgressKind::TargetedRead;
        s.availabilityPred = hasMemory;
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("mem-not-attached")) {
                return QStringLiteral("No target process is attached yet. Call mem_attach_game with action \"list\" or \"attach\" first.");
            }
            if (error == QLatin1String("invalid-address")) {
                return QStringLiteral("Pass a valid memory address as a hex string copied from mem_locate_value, mem_inspect_memory, or mem_analyze_value_writer, e.g. \"0x7FF612340000\".");
            }
            if (error == QLatin1String("debug-attach-failed")) {
                return QStringLiteral("Could not attach hardware breakpoint debugger to this process (another debugger may be attached or target requires administrator privileges).");
            }
            return {};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Read-only goal-oriented hardware write breakpoint (DR0) debugger + automatic Zydis disassembler for finding which game instruction writes to a located address (for god mode, infinite ammo, no spend, or stopping a value from decreasing). "
                "Temporarily arms a DR0 write watchpoint up to timeout_ms (default 8000ms), immediately detaches and restores all threads cleanly, disassembles ~15 instructions around each writer, classifies decrease/write/increase, and returns actionable patch recommendations.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("address"), described("string", QStringLiteral("Target data address in hex copied from mem_locate_value or mem_inspect_memory, e.g. \"0x7FF612340000\"."))},
                {QStringLiteral("type"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("i8"), QStringLiteral("i16"), QStringLiteral("i32"), QStringLiteral("i64"), QStringLiteral("u8"), QStringLiteral("u16"), QStringLiteral("u32"), QStringLiteral("u64"), QStringLiteral("f32"), QStringLiteral("f64"), QStringLiteral("v8_smi"), QStringLiteral("ruby_fixnum")}},
                    {QStringLiteral("description"), QStringLiteral("Optional: data type at this address (determines hardware watchpoint byte width 1/2/4/8; defaults to \"i32\").")}
                }},
                {QStringLiteral("intent"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("god_mode"), QStringLiteral("no_spend"), QStringLiteral("infinite_ammo"), QStringLiteral("inspect_writer")}},
                    {QStringLiteral("description"), QStringLiteral("Optional: user goal used to tailor safe patch recommendations (defaults to \"inspect_writer\").")}
                }},
                {QStringLiteral("timeout_ms"), described("integer", QStringLiteral("Optional: watch window in milliseconds (default 8000, range 500-30000)."))}
            }, QJsonArray{QStringLiteral("address")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execMemAnalyzeValueWriter(ctx.controller); };
        reg.registerTool(std::move(s));
    }

    // 6. mem_apply_code_patch
    {
        ToolSpec s;
        s.name = QStringLiteral("mem_apply_code_patch");
        s.domain = ToolDomain::Memory;
        s.schemaOrder = 400;
        s.displayLabelEn = QStringLiteral("Apply code patch");
        s.displayLabelZh = QStringLiteral("应用代码补丁");
        s.safetyTier = SafetyTier::T3;
        s.mutating = true;
        s.confirmPolicy = ConfirmPolicy::ConfirmationCard;
        s.listInConfirmationPrompt = true;
        s.progressKind = ProgressKind::Mutation;
        s.availabilityPred = hasMemory;
        s.errorHintFn = [](const QString &error, int) -> QString {
            if (error == QLatin1String("mem-not-attached")) {
                return QStringLiteral("No target process is attached yet. Call mem_attach_game with action \"list\" or \"attach\" first.");
            }
            if (error == QLatin1String("invalid-patch-action")) {
                return QStringLiteral("mem_apply_code_patch requires action: nop_instruction, custom_asm, revert_patch, revert_all, or list_patches.");
            }
            if (error == QLatin1String("patch-not-found")) {
                return QStringLiteral("That patch_id is not active; call mem_apply_code_patch with action \"list_patches\" to see active patch IDs.");
            }
            if (error == QLatin1String("patch-bytes-changed")) {
                return QStringLiteral("Live code bytes at that patch address changed externally or the page was remapped; revert was skipped to avoid corrupting unrelated code.");
            }
            if (error == QLatin1String("address-already-patched")) {
                return QStringLiteral("An active code patch already overlaps this address; revert that patch_id first before patching here again.");
            }
            if (error == QLatin1String("asm-assemble-failed")) {
                return QStringLiteral("Check the Intel x86/x64 assembly syntax in asm_code (separate multiple instructions with ';' or newline) and match the target architecture.");
            }
            if (error == QLatin1String("invalid-address")) {
                return QStringLiteral("Pass a valid memory address as a hex string copied from mem_locate_value, mem_inspect_memory, or mem_analyze_value_writer, e.g. \"0x7FF612340000\".");
            }
            return {};
        };
        s.confirmTitleBuilder = [](const QJsonObject &summary) -> BilingualTitle {
            const QString act = summary.value(QStringLiteral("action")).toString();
            if (act == QLatin1String("revert_patch") || act == QLatin1String("revert_all")) {
                return {QStringLiteral("Confirm code patch revert"), QStringLiteral("确认还原代码补丁")};
            }
            return {QStringLiteral("Confirm code patch"), QStringLiteral("确认代码补丁")};
        };
        s.descriptionBuilder = [](const ToolSchemaContext &) {
            return QStringLiteral(
                "Apply or revert reversible x86/x64 code patches under a single confirmation card showing module+offset, old asm -> new asm, and byte diff (action: nop_instruction | custom_asm | revert_patch | revert_all | list_patches). "
                "nop_instruction replaces the exact Zydis-decoded instruction with 0x90 NOPs; custom_asm assembles Intel syntax via AsmJit/AsmTK and pads cleanly to exact instruction boundaries. All active patches auto-revert on detach or app exit.");
        };
        s.parametersBuilder = [](const ToolSchemaContext &) {
            return makeParameters({
                {QStringLiteral("action"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("string")},
                    {QStringLiteral("enum"), QJsonArray{QStringLiteral("nop_instruction"), QStringLiteral("custom_asm"), QStringLiteral("revert_patch"), QStringLiteral("revert_all"), QStringLiteral("list_patches")}},
                    {QStringLiteral("description"), QStringLiteral("Code patch action: \"nop_instruction\", \"custom_asm\", \"revert_patch\", \"revert_all\", or read-only \"list_patches\".")}
                }},
                {QStringLiteral("address"), described("string", QStringLiteral("Target instruction address in hex returned by mem_analyze_value_writer (required for nop_instruction and custom_asm)."))},
                {QStringLiteral("asm_code"), described("string", QStringLiteral("Intel-syntax x86/x64 assembly for \"custom_asm\", separating multiple instructions with ';' or newline, e.g. \"nop; nop\" or \"xor eax, eax\"."))},
                {QStringLiteral("patch_id"), described("string", QStringLiteral("Active patch ID to revert for \"revert_patch\", e.g. \"patch_1\"."))}
            }, QJsonArray{QStringLiteral("action")});
        };
        s.handler = [](ToolContext &ctx) { ControllerAccess::execMemApplyCodePatch(ctx.controller); };
        s.confirmHandler = [](ToolContext &ctx) { ControllerAccess::confirmMemApplyCodePatch(ctx.controller); };
        reg.registerTool(std::move(s));
    }
}

} // namespace agt::agent::detail
