#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

namespace consoleui {
inline QString text(int language, const char *chinese, const char *english)
{
    return QString::fromUtf8(language == 1 ? chinese : english);
}
inline QString state(const QString &value, int language = 1)
{
    if (value == "queued") return text(language, "等待执行", "Queued");
    if (value == "executing") return text(language, "正在执行", "Executing");
    if (value == "read") return text(language, "已读取数据", "Data read");
    if (value == "no-modification") return text(language, "未执行修改", "No modification performed");
    if (value == "verified") return text(language, "重新读取一致，确认生效", "Readback matches");
    if (value == "completed") return text(language, "已完成", "Completed");
    if (value == "submitted") return text(language, "已提交给游戏，尚未确认结果", "Submitted; outcome unverified");
    if (value == "executed") return text(language, "游戏方法已返回，业务结果尚未确认", "Method returned; outcome unverified");
    if (value == "cancelled") return text(language, "已停止后续操作", "Cancelled");
    if (value == "not-executed") return text(language, "未执行修改", "Not executed");
    if (value == "executed-unverified") return text(language, "修改已执行，但未能确认结果", "Executed but unverified");
    if (value == "unknown") return text(language, "结果暂时无法确认，不会重复修改", "Unknown; mutation will not be replayed");
    if (value == "failed") return text(language, "操作未完成", "Failed");
    return text(language, "等待任务", "Ready");
}
inline QString error(const QString &value, int language = 1)
{
    if (value == "agent-not-configured")   // 首次使用最先看到的错误：直接指到要填的地方（两种语言）
        return text(language, "AnonAgent 还没配置：请先在「设置 → AnonAgent 设置」填写接口地址、模型和密钥。",
                    "AnonAgent is not set up yet: fill in the endpoint URL, model and API key under Settings → AnonAgent settings.");
    if (language != 1) return value;
    // 已展开的详情（"错误码（工具 名，模型参数 …）"）原样透出：笼统文案会抹掉"错在哪、模型发了什么"
    if (value.contains(QChar(0xFF08))) return value;
    if (value.contains("stale-reference") || value.contains("stale-parent") || value.contains("stale-collection")) return QStringLiteral("目标或集合已变化，请重新查找并读取。");
    if (value.contains("readonly") || value.contains("member-not-observed")) return QStringLiteral("该成员尚未确认可写，请重新查看目标。");
    if (value.contains("no-runtime-target")) return QStringLiteral("没找到对应的游戏数据。");
    if (value.contains("session") || value.contains("bridge-closed")) return QStringLiteral("游戏控制连接已变化，请重新连接。");
    if (value.contains("no-identified") || value.contains("identified-console")) return QStringLiteral("没找到游戏内命令入口，不影响数值读取和修改。");
    if (value.contains("deadline") || value.contains("write-result-unknown")) return QStringLiteral("结果暂时无法确认，不会重复修改。");
    if (value.contains("read-back-mismatch")) return QStringLiteral("重新读取与目标值不同，不能确认修改成功。");
    if (value.contains("overflow") || value.contains("precision") || value.contains("value-type") || value.contains("type-mismatch")) return QStringLiteral("这个值不符合目标类型，未执行修改。");
    if (value.contains("tool-not-allowed") || value.contains("inspection-required") || value.contains("not-observed")) return QStringLiteral("目标或操作尚未确认，不会猜测执行。");
    if (value.contains("invalid-model") || value.contains("invalid-tool")) return QStringLiteral("模型返回的工具调用格式不正确。");
    if (value.contains("Error transferring") || value.contains("Connection") || value.contains("Host")) return QStringLiteral("模型服务请求失败，详细原因可在运行日志中查看。");
    return QStringLiteral("操作未完成，详细原因可在运行日志中查看。");
}
inline QString capabilitySummary(const QJsonObject &capabilities, int language = 1)
{
    QStringList lines;
    const auto available = [&](const char *name) { return capabilities.value(name).toObject().value("status") == "available"; };
    if (available("members.read") && available("members.write")) lines << text(language, "可以读取和修改游戏数据", "Game data can be read and changed");
    else if (available("members.read")) lines << text(language, "可以读取游戏数据", "Game data can be read");
    else lines << text(language, "正在确认可用的数据操作", "Checking data access");
    lines << (available("gameConsole") ? text(language, "游戏内命令入口可用", "game command entry available") : text(language, "没找到游戏内命令入口，不影响数值操作", "no game command entry; data access remains available"));
    return lines.join(text(language, "；", "; "));
}
inline QString valueText(const QJsonObject &value, int language = 1)
{
    if (value.value("null").toBool()) return text(language, "空值", "null");
    if (value.contains("objectId")) return text(language, "对象引用", "Object reference");
    return value.value("text").toString(text(language, "尚未读取", "Not read"));
}
inline QString evidenceSummary(const QJsonObject &evidence, int language = 1)
{
    if (evidence.contains("target")) return text(language, "原值：%1 · 目标：%2 · 重新读取：%3。%4", "Before: %1 · target: %2 · readback: %3. %4")
        .arg(valueText(evidence.value("before").toObject(), language), valueText(evidence.value("target").toObject(), language),
             valueText(evidence.value("after").toObject(), language), state(evidence.value("state").toString(), language));
    if (evidence.contains("error")) return error(evidence.value("error").toString(), language);
    if (evidence.contains("value")) return text(language, "读取到的值：%1", "Read value: %1").arg(valueText(evidence.value("value").toObject(), language));
    if (evidence.contains("before")) return text(language, "读取到的值：%1", "Read value: %1").arg(valueText(evidence.value("before").toObject(), language));
    return state(evidence.value("state").toString(), language);
}
inline QString toolDisplayName(const QString &tool, int language = 1)
{
    static const QHash<QString, QStringList> names{ // [English, 中文]
        {"get_capabilities", {"Check capabilities", QStringLiteral("检查能力")}}, {"query_game_database", {"Query game database", QStringLiteral("查询预解析数据库")}}, {"search_types", {"Search types", QStringLiteral("查找类型")}},
        {"find_objects", {"Find objects", QStringLiteral("查找对象")}}, {"inspect_object", {"Inspect members", QStringLiteral("查看成员")}},
        {"read_member", {"Read value", QStringLiteral("读取数值")}}, {"write_member", {"Change value", QStringLiteral("修改数值")}},
        {"invoke_method", {"Call method", QStringLiteral("调用方法")}}, {"read_playdata", {"Read game data", QStringLiteral("读取游戏数据")}},
        {"send_game_command", {"Send game command", QStringLiteral("发送游戏命令")}}, {"find_mosaic_candidates", {"Find mosaics", QStringLiteral("查找马赛克")}},
        {"inspect_demosaic_scene", {"Inspect mosaic scene", QStringLiteral("诊断马赛克场景")}}, {"apply_demosaic_live", {"Apply live demosaic", QStringLiteral("实时去马赛克")}},
        {"set_demosaic_modules", {"Set demosaic modules", QStringLiteral("设置去马赛克模块")}}, {"set_game_speed", {"Set game speed", QStringLiteral("设置游戏速度")}},
        {"search_values", {"Search by value", QStringLiteral("按数值搜索")}}, {"find_game_stat", {"Find game stats", QStringLiteral("定位游戏数值")}},
        {"set_method_hook", {"Hook method", QStringLiteral("拦截方法")}}, {"list_hooks", {"List hooks", QStringLiteral("查看拦截")}},
        {"inspect_player_and_world", {"Inspect player & world", QStringLiteral("查看玩家与世界")}}, {"apply_game_cheats", {"Apply game cheats", QStringLiteral("应用游戏修改")}},
        {"inspect_game_progression", {"Inspect game progression", QStringLiteral("读取游戏进度与条件")}}, {"inspect_game_code", {"Inspect game code", QStringLiteral("分析游戏逻辑代码")}},
        {"capture_game_screenshot", {"Capture game screenshot", QStringLiteral("截取游戏画面")}},
        {"get_demosaic_config", {"Read demosaic settings", QStringLiteral("读取去马赛克设置")}}, {"set_demosaic_config", {"Change demosaic settings", QStringLiteral("修改去马赛克设置")}},
        {"run_demosaic_action", {"Run demosaic scan", QStringLiteral("运行去马赛克诊断")}},
        {"get_app_state", {"Read app state", QStringLiteral("读取应用状态")}}, {"set_deploy_options", {"Set deploy options", QStringLiteral("设置部署选项")}},
        {"launch_game", {"Launch game", QStringLiteral("启动游戏")}}, {"set_translation", {"Switch translation", QStringLiteral("开关翻译")}},
        {"set_settings", {"Change settings", QStringLiteral("修改设置")}}, {"request_key_input", {"Enter key", QStringLiteral("输入密钥")}},
        {"read_run_log", {"Read run log", QStringLiteral("读取运行日志")}}, {"ask_user", {"Ask you", QStringLiteral("询问你")}},
        {"mem_attach_game", {"Attach game process", QStringLiteral("附加游戏进程")}},
        {"mem_locate_value", {"Locate memory value", QStringLiteral("定位内存数值")}},
        {"mem_apply_value_cheat", {"Apply memory cheat", QStringLiteral("修改内存数值")}},
        {"mem_inspect_memory", {"Inspect process memory", QStringLiteral("检查进程内存")}},
        {"mem_analyze_value_writer", {"Analyze memory writer", QStringLiteral("分析内存改写指令")}},
        {"mem_apply_code_patch", {"Apply code patch", QStringLiteral("应用代码补丁")}}};
    const auto name = names.value(tool);
    return name.isEmpty() ? tool : name.at(language == 1 ? 1 : 0);
}
inline QString confirmationText(const QJsonObject &summary, int language = 1)
{
    const auto tool = summary.value("tool").toString();
    const auto target = summary.value("targetType").toString();
    const auto typed = [](const QJsonObject &value) { return value.value("null").toBool() ? QStringLiteral("null") : value.value("text").toString(); };
    const auto formatPath = [](const QJsonValue &pathVal, const QString &fallbackMember = {}) {
        if (!pathVal.isArray()) return pathVal.isString() && !pathVal.toString().isEmpty() ? pathVal.toString() : fallbackMember;
        QString out;
        for (const auto &step : pathVal.toArray()) {
            if (step.isString()) out += (out.isEmpty() ? QString() : QStringLiteral(".")) + step.toString();
            else if (step.toObject().contains("index")) out += QStringLiteral("[%1]").arg(step.toObject().value("index").toInt());
            else out += QStringLiteral("[%1]").arg(step.toObject().value("key").toString());
        }
        return out.isEmpty() ? fallbackMember : out;
    };
    const auto formatVal = [&](const QJsonValue &v) {
        if (v.isObject()) {
            const auto o = v.toObject();
            if (o.contains("objectId")) return o.value("objectId").toString();
            return typed(o);
        }
        if (v.isBool()) return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        if (v.isDouble()) return QString::number(v.toDouble());
        if (v.isString()) return v.toString();
        if (v.isNull()) return QStringLiteral("null");
        return QString();
    };
    const auto formatVec3 = [](const QJsonValue &v) {
        if (v.isObject()) {
            const auto o = v.toObject();
            return QStringLiteral("(%1, %2, %3)").arg(o.value("x").toDouble()).arg(o.value("y").toDouble()).arg(o.value("z").toDouble());
        }
        if (v.isArray() && v.toArray().size() >= 3) {
            const auto a = v.toArray();
            return QStringLiteral("(%1, %2, %3)").arg(a.at(0).toDouble()).arg(a.at(1).toDouble()).arg(a.at(2).toDouble());
        }
        return QString();
    };
    if (tool == "apply_demosaic_live") {
        if (summary.value("revert").toBool()) {
            if (summary.value("all").toBool())
                return text(language, "撤销本次会话的全部实时去马赛克修改", "Revert all live demosaic changes from this session");
            const auto batchId = summary.value("batchId").toString();
            if (!batchId.isEmpty())
                return text(language, "撤销实时去马赛克批次：%1", "Revert live demosaic batch: %1").arg(batchId);
            return text(language, "撤销最近一次实时去马赛克修改", "Revert the latest live demosaic batch");
        }
        const auto actions = summary.value("actions").toArray();
        QStringList lines{text(language, "批量执行 %1 项实时去马赛克操作：", "Apply %1 live demosaic action(s):").arg(actions.size())};
        for (const auto &item : actions) {
            const auto a = item.toObject();
            const auto mode = a.value("mode").toString().trimmed().toLower();
            const auto id = a.value("objectId").toString();
            if (mode == "disable-renderer")
                lines << text(language, "• 禁用渲染器（%1）", "• Disable renderer (%1)").arg(id);
            else if (mode == "disable-object")
                lines << text(language, "• 隐藏对象（%1）", "• Hide object (%1)").arg(id);
            else if (mode == "transparent-slot") {
                const int idx = a.contains("materialIndex") ? a.value("materialIndex").toInt() : a.value("slotIndex").toInt();
                lines << text(language, "• 透明化材质槽 #%1（%2）", "• Make material slot #%1 transparent (%2)").arg(idx).arg(id);
            } else if (mode == "zero-shader-prop") {
                const auto prop = a.value("property").toString(a.value("propertyName").toString());
                const auto val = a.contains("value") ? formatVal(a.value("value")) : QStringLiteral("0");
                lines << text(language, "• 归零 Shader 属性 %1 = %2（%3）", "• Set shader property %1 = %2 (%3)").arg(prop, val, id);
            } else if (mode == "disable-keyword")
                lines << text(language, "• 关闭 Shader 关键字 %1（%2）", "• Disable shader keyword %1 (%2)").arg(a.value("keyword").toString(), id);
            else if (mode == "set-switch") {
                const auto member = a.value("member").toString();
                const int swId = a.value("switchId").toInt(0);
                const auto val = a.contains("value") ? formatVal(a.value("value")) : QStringLiteral("false");
                const QString label = !member.isEmpty() ? member
                    : (swId > 0 ? text(language, "开关 #%1", "Switch #%1").arg(swId) : (!id.isEmpty() ? id : text(language, "开关", "switch")));
                if (!id.isEmpty() && id != label)
                    lines << text(language, "• 设置开关 %1 = %2（%3）", "• Set switch %1 = %2 (%3)").arg(label, val, id);
                else
                    lines << text(language, "• 设置开关 %1 = %2", "• Set switch %1 = %2").arg(label, val);
            } else if (mode == "hide-picture") {
                const int picId = a.value("pictureId").toInt(0);
                const QString targetLabel = picId > 0 ? QStringLiteral("#%1").arg(picId) : id;
                lines << text(language, "• 隐藏马赛克图片 %1", "• Hide mosaic picture %1").arg(targetLabel);
            } else if (mode == "disable-camera-effect")
                lines << text(language, "• 禁用相机后处理效果（%1）", "• Disable camera post-process effect (%1)").arg(id);
            else
                lines << text(language, "• %1（%2）", "• %1 (%2)").arg(mode, id);
        }
        return lines.join(QLatin1Char('\n'));
    }
    if (tool == "apply_game_cheats") {
        const auto actions = summary.value("actions").toArray();
        QStringList lines{text(language, "批量执行 %1 项游戏修改：", "Apply %1 game cheat action(s):").arg(actions.size())};
        for (const auto &item : actions) {
            const auto a = item.toObject();
            const auto type = a.value("type").toString(a.value("mode").toString()).trimmed().toLower();
            const auto id = a.value("objectId").toString();
            const auto targetPath = formatPath(a.value("path"), a.value("member").toString());
            const auto qualified = id.isEmpty() ? targetPath : targetPath.isEmpty() ? id : id + QLatin1Char('.') + targetPath;
            if (type == "batch-write") {
                const bool add = a.value("operation").toString("set") == "add";
                const auto val = formatVal(a.value("value"));
                lines << (add ? text(language, "• 数值增加：%1 += %2", "• Add value: %1 += %2")
                              : text(language, "• 数值修改：%1 = %2", "• Set value: %1 = %2")).arg(qualified, val);
            } else if (type == "freeze") {
                const auto mode = a.value("mode").toString("exact").trimmed().toLower();
                const auto modeText = mode == "min" ? text(language, "下限", "min")
                                    : mode == "max" ? text(language, "上限", "max")
                                    : text(language, "锁定", "exact");
                lines << text(language, "• 冻结数值（%1）：%2 = %3", "• Freeze (%1): %2 = %3").arg(modeText, qualified, formatVal(a.value("value")));
            } else if (type == "unfreeze") {
                if (a.value("all").toBool())
                    lines << text(language, "• 解除全部数值冻结", "• Unfreeze all values");
                else {
                    const auto fid = a.value("freezeId").toString();
                    lines << text(language, "• 解除数值冻结（%1）", "• Unfreeze (%1)").arg(fid.isEmpty() ? qualified : fid);
                }
            } else if (type == "hook") {
                const bool enabled = !a.contains("enabled") || a.value("enabled").toBool(true);
                const auto mid = a.value("methodId").toString();
                const auto ret = a.value("returnValue").toString();
                if (!enabled)
                    lines << text(language, "• 取消拦截方法 %1", "• Unhook method %1").arg(mid);
                else if (!ret.isEmpty())
                    lines << text(language, "• 拦截方法 %1（固定返回 %2）", "• Hook method %1 (return %2)").arg(mid, ret);
                else
                    lines << text(language, "• 拦截方法 %1（跳过执行）", "• Hook method %1 (skip)").arg(mid);
            } else if (type == "noclip") {
                const bool enabled = !a.contains("enabled") || a.value("enabled").toBool(true);
                const QString suffix = id.isEmpty() ? QString() : text(language, "（%1）", " (%1)").arg(id);
                lines << (enabled ? text(language, "• 开启穿墙模式", "• Enable noclip")
                                  : text(language, "• 关闭穿墙模式（恢复碰撞与重力）", "• Disable noclip (restore collisions & gravity)")) + suffix;
            } else if (type == "teleport") {
                const auto destId = a.value("targetObjectId").toString();
                const auto pos = formatVec3(a.value("position"));
                const auto offset = formatVec3(a.value("offset"));
                if (!destId.isEmpty()) {
                    const QString offSuffix = offset.isEmpty() ? QString() : text(language, "，偏移 %1", " + offset %1").arg(offset);
                    lines << text(language, "• 传送至目标 %1", "• Teleport to target %1").arg(destId) + offSuffix;
                } else if (!pos.isEmpty())
                    lines << text(language, "• 传送至坐标 %1", "• Teleport to %1").arg(pos);
                else
                    lines << text(language, "• 执行玩家传送", "• Teleport player");
            } else if (type == "teleport-back")
                lines << text(language, "• 传送回上一次原位置", "• Teleport back to previous position");
            else if (type == "clear-all")
                lines << text(language, "• 清除全部修改器状态（冻结、穿墙、拦截与传送记录）", "• Clear all active cheats (freezes, noclip, hooks, teleport history)");
            else
                lines << QStringLiteral("• ") + type;
        }
        return lines.join(QLatin1Char('\n'));
    }
    if (tool == "mem_apply_value_cheat") {
        const auto action = summary.value("action").toString().trimmed().toLower();
        const auto procName = summary.value("processName").toString();
        const auto pid = summary.value("pid").toInteger();
        QStringList lines;
        if (!procName.isEmpty() || pid > 0) {
            lines << text(language, "目标进程：%1（PID %2）", "Target process: %1 (PID %2)")
                         .arg(procName.isEmpty() ? text(language, "未知进程", "Unknown") : procName)
                         .arg(pid);
        }
        const auto targets = summary.value("targets").toArray();
        if (action == "revert") {
            lines << text(language, "撤销最近一次内存数值修改", "Revert the latest memory value change");
            return lines.join(QLatin1Char('\n'));
        }
        if (action == "clear_all") {
            lines << text(language, "停止全部内存冻结并撤销全部本次会话修改", "Stop all memory freezes and revert all changes from this session");
            return lines.join(QLatin1Char('\n'));
        }
        if (action == "freeze") {
            lines << text(language, "冻结 %1 处内存数值（每 %2 ms）：", "Freeze %1 memory value(s) (every %2 ms):")
                         .arg(targets.size()).arg(summary.value("intervalMs").toInt(50));
        } else if (action == "unfreeze") {
            lines << text(language, "解除 %1 处内存冻结：", "Unfreeze %1 memory address(es):").arg(targets.size());
        } else {
            lines << text(language, "修改 %1 处内存数值：", "Set %1 memory value(s):").arg(targets.size());
        }
        for (const auto &item : targets) {
            const auto row = item.toObject();
            const auto modOff = row.value("moduleOffset").toString();
            const auto addr = modOff.isEmpty() ? row.value("address").toString()
                                               : QStringLiteral("%1 (%2)").arg(row.value("address").toString(), modOff);
            const auto type = row.value("type").toString();
            if (action == "unfreeze") {
                lines << QStringLiteral("• %1").arg(addr);
            } else {
                const auto before = row.contains("before") ? formatVal(row.value("before")) : text(language, "?", "?");
                const auto next = formatVal(row.value("value"));
                lines << (action == "freeze"
                    ? text(language, "• %1（%2）：%3 → 锁定 %4", "• %1 (%2): %3 → freeze %4")
                    : text(language, "• %1（%2）：%3 → %4", "• %1 (%2): %3 → %4"))
                    .arg(addr, type, before, next);
            }
        }
        return lines.join(QLatin1Char('\n'));
    }
    if (tool == "mem_apply_code_patch") {
        const auto action = summary.value("action").toString().trimmed().toLower();
        const auto procName = summary.value("processName").toString();
        const auto pid = summary.value("pid").toInteger();
        QStringList lines;
        if (!procName.isEmpty() || pid > 0) {
            lines << text(language, "目标进程：%1（PID %2）", "Target process: %1 (PID %2)")
                         .arg(procName.isEmpty() ? text(language, "未知进程", "Unknown") : procName)
                         .arg(pid);
        }
        if (action == "revert_all") {
            const auto patches = summary.value("patches").toArray();
            const int cnt = summary.contains("activePatchCount") ? summary.value("activePatchCount").toInt() : int(patches.size());
            lines << text(language, "还原本次会话的全部代码补丁（共 %1 处）", "Revert all active code patches from this session (%1 total)").arg(cnt);
            for (const auto &item : patches) {
                const auto p = item.toObject();
                const auto pId = p.value("patchId").toString();
                const auto pModOff = p.value("moduleOffset").toString();
                const auto pAddr = p.value("address").toString();
                const auto pLoc = pModOff.isEmpty() ? pAddr : QStringLiteral("%1 (%2)").arg(pModOff, pAddr);
                const auto pOld = p.value("oldAsm").toString();
                const auto pNew = p.value("newAsm").toString();
                const QString prefix = pId.isEmpty() ? pLoc : QStringLiteral("%1 · %2").arg(pId, pLoc);
                if (!pOld.isEmpty() || !pNew.isEmpty()) {
                    lines << QStringLiteral("• %1: %2 → %3").arg(prefix, pOld, pNew);
                } else {
                    lines << QStringLiteral("• %1").arg(prefix);
                }
            }
            return lines.join(QLatin1Char('\n'));
        }
        const auto modOff = summary.value("moduleOffset").toString();
        const auto addr = summary.value("address").toString();
        const auto loc = modOff.isEmpty() ? addr : QStringLiteral("%1 (%2)").arg(modOff, addr);
        const auto oldAsm = summary.value("oldAsm").toString();
        const auto newAsm = summary.value("newAsm").toString();
        const auto oldHex = summary.value("oldBytesHex").toString();
        const auto newHex = summary.value("newBytesHex").toString();
        const int byteLen = summary.value("byteLength").toInt();
        if (action == "revert_patch") {
            lines << text(language, "还原代码补丁 %1（%2）：", "Revert code patch %1 (%2):")
                         .arg(summary.value("patchId").toString(), loc);
        } else if (action == "custom_asm") {
            lines << text(language, "写入自定义汇编补丁（%1）：", "Apply custom assembly patch (%1):").arg(loc);
        } else {
            lines << text(language, "NOP 屏蔽指令（%1）：", "NOP instruction (%1):").arg(loc);
        }
        if (!oldAsm.isEmpty() || !newAsm.isEmpty()) {
            lines << text(language, "• 原汇编 → 新汇编：%1 → %2", "• Original asm → New asm: %1 → %2").arg(oldAsm, newAsm);
        }
        if (!oldHex.isEmpty() || !newHex.isEmpty()) {
            lines << text(language, "• 字节变更：%1 → %2（%3 字节）", "• Bytes: %1 → %2 (%3 bytes)").arg(oldHex, newHex).arg(byteLen);
        }
        return lines.join(QLatin1Char('\n'));
    }
    if (tool == "invoke_method") {
        QStringList args;
        for (const auto &item : summary.value("arguments").toArray()) {
            const auto value = item.toObject();
            args << (value.contains("objectId") ? value.value("objectId").toString() : typed(value));
        }
        return text(language, "调用 %1 的方法 %2（%3）", "Call %1.%2(%3)").arg(target, summary.value("methodName").toString(), args.join(text(language, "，", ", ")));
    }
    if (tool == "send_game_command") return text(language, "发送游戏命令：%1", "Send game command: %1").arg(summary.value("cmd").toString());
    if (tool == "set_game_speed") return text(language, "游戏速度 → %1×", "Game speed → %1×").arg(summary.value("multiplier").toDouble());
    if (tool == "set_method_hook")
        return (summary.value("enabled").toBool()
            ? text(language, "拦截 %1 的方法 %2（跳过不执行；有返回值的方法会返回 0/false/null，可能破坏游戏逻辑甚至崩溃）",
                   "Hook %1.%2 (it will be skipped; methods with a return value give 0/false/null, which can break the game or crash it)")
            : text(language, "取消拦截 %1 的方法 %2", "Unhook %1.%2"))
            .arg(target, summary.value("methodName").toString());
    if (tool == "set_demosaic_modules") {
        QStringList modules;
        for (const auto &item : summary.value("modules").toArray()) modules << item.toString();
        return text(language, "下次启动游戏时使用去马赛克模块：%1", "Demosaic modules for the next launch: %1")
            .arg(modules.isEmpty() ? text(language, "无", "none") : modules.join(text(language, "、", ", ")));
    }
    if (tool == "set_demosaic_config") { // 旧值 → 新值；只在加载时生效的键标出「重启游戏后生效」
        QStringList changes;
        for (const auto &item : summary.value("changes").toArray()) {
            const auto row = item.toObject();
            // 没有这个键 =（未设置）；有键但值为空 =（空）；UUD 搜索词改成空 = 匹配所有对象，写明后果
            const auto shown = [&](const QJsonValue &value, bool isNew) {
                if (value.isUndefined()) return text(language, "（未设置）", "(not set)");
                if (!value.toString().isEmpty()) return value.toString();
                return isNew && row.value("key").toString() == "General/Mozaic search strings"
                    ? text(language, "（空：匹配所有对象，会隐藏整个场景）", "(empty — matches everything, hides the whole scene)") : text(language, "（空）", "(empty)");
            };
            changes << text(language, "%1：%2 → %3", "%1: %2 → %3").arg(row.value("key").toString(), shown(row.value("old"), false), shown(row.value("new"), true))
                         + (row.value("restart").toBool() ? text(language, "（重启游戏后生效）", " (after a game restart)") : QString());
        }
        return text(language, "修改去马赛克设置（%1）：%2", "Change demosaic settings (%1): %2").arg(summary.value("module").toString(), changes.join(text(language, "；", "; ")));
    }
    if (tool == "check-in")
        return text(language, "已连续查找 %1 轮，任务还没有完成。要继续吗？也可以直接输入补充信息（比如游戏里显示的名称或数值）。",
                    "Searched for %1 rounds and the task is not done yet. Keep going? You can also type more details (e.g. the name or value shown in the game).")
            .arg(summary.value("rounds").toInt());
    if (tool == "launch_game") return text(language, "启动游戏：%1（按当前部署选项）", "Launch %1 with the current components").arg(summary.value("game").toString());
    if (tool == "set_settings") {
        // 键用设置页的行名（labels，界面语言；没有行名的用原键）；值已由控制器遮蔽密钥：布尔写开 / 关，字符串原样，其余按 JSON 写（"" 显示为 ""）
        QStringList changes;
        const auto values = summary.value("changes").toObject();
        const auto labels = summary.value("labels").toObject();
        for (auto it = values.begin(); it != values.end(); ++it)
            changes << labels.value(it.key()).toString(it.key()) + QStringLiteral(" = ")
                + (it.value().isBool() ? (it.value().toBool() ? text(language, "开", "On") : text(language, "关", "Off"))
                   : it.value().isString() && !it.value().toString().isEmpty() ? it.value().toString()
                   : QString::fromUtf8(QJsonDocument(QJsonArray{it.value()}).toJson(QJsonDocument::Compact)).mid(1).chopped(1));
        return text(language, "修改设置：%1", "Change settings: %1").arg(changes.join(text(language, "；", "; ")));
    }
    if (tool == "request_key_input")
        return text(language, "输入%1接口密钥：%2", "Enter the %1 endpoint key: %2")
            .arg(summary.value("target").toString() == "agent" ? text(language, " Agent ", "Agent") : text(language, "翻译", "translation"), summary.value("reason").toString());
    const QString member = formatPath(summary.value("member"));
    const bool add = summary.value("operation").toString() == "add";
    return (add ? text(language, "把 %1 的 %2 从 %3 增加 %4", "Add %4 to %1.%2 (now %3)")
                : text(language, "把 %1 的 %2 从 %3 改为 %4", "Change %1.%2 from %3 to %4"))
        .arg(target, member, typed(summary.value("before").toObject()), typed(summary.value("value").toObject()));
}
}
