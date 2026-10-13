using System;
using System.Reflection;
using BepInEx.Configuration;
using SimpleJSON;

namespace UnityTools
{
    // 去马赛克插件的配置与诊断（round7 Task E，双运行时同一份；请求都在 Unity 主线程上处理）。
    // /demosaic/config {guids, reload}：按 GUID 取插件自己的 ConfigFile（入口插件注入 FindConfig：BepInEx 5 = Chainloader.PluginInfos，
    //   be.788 = IL2CPPChainloader.Instance.Plugins → BasePlugin.Config）；reload 时先 Config.Reload()（重读 cfg，值真变了才触发插件的
    //   SettingChanged；解析不了的值 BepInEx 只记警告并保留旧值），再逐项读回序列化值，由 anonGameTools 对照请求如实报告。
    // /demosaic/action {action}：调 Eikanya 自己绑在热键上的方法（F8 扫描候选 / F9 导出开关组件 / F10 全量重扫 / F11 导出场景），
    //   返回调用期间的日志行与已处理计数。依赖的 Eikanya 内部成员见 tests/XuatHookProbe.cs（升级检查单）；
    //   每个成员只解析一次，缺失记一行日志并跳过（能力 demosaic.actions = unavailable，Agent 退回 find_mosaic_candidates）。
    public static class DemosaicBridge
    {
        private const BindingFlags All = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        public static Func<string, ConfigFile> FindConfig;
        public static Func<Action, string[]> CaptureOutput;
        public static Action<string> Log;
        private static bool _resolved;
        private static Type _engine;
        private static PropertyInfo _instance;
        private static MethodInfo _rescan, _candidates, _switches, _export;
        private static FieldInfo _renderers, _cameraEffects, _decals, _scanning;

        public static JSONNode Config(JSONNode args)
        {
            var configs = new JSONObject();
            var notLoaded = new JSONArray();
            var errors = new JSONObject();
            var guids = args["guids"].AsArray; // 缺参数 = 没有要读的插件
            if (guids != null) foreach (JSONNode item in guids)
            {
                var guid = item.Value;
                var config = FindConfig == null ? null : FindConfig(guid);
                if (config == null) { notLoaded.Add(guid); continue; }
                if (args["reload"].AsBool)
                {
                    try { config.Reload(); }
                    catch (Exception error) { errors[guid] = (error.InnerException ?? error).Message; } // 读回的仍是插件里的实际值
                }
                var values = new JSONObject();
                foreach (var entry in config) values[entry.Key.Section + "/" + entry.Key.Key] = entry.Value.GetSerializedValue();
                configs[guid] = values;
            }
            return new JSONObject { ["configs"] = configs, ["notLoaded"] = notLoaded, ["reloadErrors"] = errors };
        }

        public static bool ActionsAvailable { get { Resolve(); return _instance != null && _rescan != null && _candidates != null && _switches != null && _export != null; } }
        public static string ActionsReason
        {
            get
            {
                if (Resolve() == null) return "Eikanya Demosaic is not loaded in this game";
                return ActionsAvailable ? "Eikanya Demosaic's own scan/dump/rescan/export (F8/F9/F10/F11) via reflection; output is the log lines written during the call"
                                        : "this Eikanya Demosaic build lacks members anonGameTools needs (see BepInEx log); use find_mosaic_candidates";
            }
        }

        public static JSONNode Action(JSONNode args)
        {
            Resolve();
            var action = args["action"].Value;
            var method = action == "rescan" ? _rescan : action == "scan-candidates" ? _candidates : action == "dump-switches" ? _switches : action == "export-scene" ? _export : null;
            if (action != "status" && method == null)
                return new JSONObject { ["state"] = "not-executed", ["error"] = _engine == null ? "eikanya-not-loaded" : "eikanya-action-unavailable" };
            var engine = _instance == null ? null : _instance.GetValue(null, null);
            if (engine == null) return new JSONObject { ["state"] = "not-executed", ["error"] = "eikanya-not-running" };
            var result = new JSONObject { ["action"] = action };
            var output = new JSONArray();
            try
            {
                if (method != null)
                    foreach (var line in CaptureOutput(() => method.Invoke(engine, null))) output.Add(line);
            }
            catch (Exception error) { result["error"] = "eikanya-action-threw"; result["detail"] = (error.InnerException ?? error).Message; }
            result["output"] = output;
            result["processed"] = new JSONObject { ["renderers"] = Count(_renderers, engine), ["cameraEffects"] = Count(_cameraEffects, engine), ["decals"] = Count(_decals, engine) };
            if (_scanning != null) result["scanning"] = (bool)_scanning.GetValue(engine);
            return result;
        }

        private static int Count(FieldInfo field, object engine)
        {
            var set = field == null ? null : field.GetValue(engine);
            return set == null ? 0 : (int)set.GetType().GetProperty("Count").GetValue(set, null);
        }

        // Eikanya 在场才逐项解析（不在场 = 没装，不记缺失）；返回引擎类型
        private static Type Resolve()
        {
            if (_resolved) return _engine;
            _resolved = true;
            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
            {
                try { _engine = assembly.GetType("DemosaicPlugin.DemosaicEngine", false); } catch { }
                if (_engine != null) break;
            }
            if (_engine == null) return null;
            _instance = Member("DemosaicEngine.Instance", t => t.GetProperty("Instance", All));
            _rescan = Member("DemosaicEngine.RequestFullScan()", t => t.GetMethod("RequestFullScan", All, null, Type.EmptyTypes, null));
            _candidates = Member("DemosaicEngine.ScanMosaicCandidates()", t => t.GetMethod("ScanMosaicCandidates", All, null, Type.EmptyTypes, null));
            _switches = Member("DemosaicEngine.DumpMosaicSwitches()", t => t.GetMethod("DumpMosaicSwitches", All, null, Type.EmptyTypes, null));
            _export = Member("DemosaicEngine.StartExport()", t => t.GetMethod("StartExport", All, null, Type.EmptyTypes, null));
            _renderers = Member("DemosaicEngine._processedRendererIds", t => t.GetField("_processedRendererIds", All));
            _cameraEffects = Member("DemosaicEngine._processedCameraEffectIds", t => t.GetField("_processedCameraEffectIds", All));
            _decals = Member("DemosaicEngine._processedDecalIds", t => t.GetField("_processedDecalIds", All));
            _scanning = Member("DemosaicEngine._scanning", t => t.GetField("_scanning", All));
            return _engine;
        }

        private static T Member<T>(string name, Func<Type, T> find) where T : class
        {
            T found = null;
            try { found = find(_engine); } catch { }
            if (found == null && Log != null) Log("anonGameTools demosaic: Eikanya has no " + name + "; that part is skipped (see demosaic.actions capability)");
            return found;
        }
    }
}
