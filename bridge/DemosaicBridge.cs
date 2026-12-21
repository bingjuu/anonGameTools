using System;
using System.Collections.Generic;
using System.Reflection;
using BepInEx.Configuration;
using SimpleJSON;

namespace UnityTools
{
    // 去马赛克插件的配置与诊断（双运行时同一份；请求经由 BridgeFramePump 协作帧泵在 Unity 主线程处理）。
    // /demosaic/config {guids, reload}：按 GUID 取插件自己的 ConfigFile（入口插件注入 FindConfig：BepInEx 5 = Chainloader.PluginInfos，
    //   be.788 = IL2CPPChainloader.Instance.Plugins → BasePlugin.Config）；reload 时先 Config.Reload() 再逐项读回序列化值。
    // /demosaic/action {action}：仅保留 rescan / dump-switches / export-scene / status（永久移除 scan-candidates；
    //   Unity 6 IL2CPP URP 环境整条拒绝，改由 inspect_demosaic_scene 与内置 SafeRendererDemosaic 接管）。
    public static class DemosaicBridge
    {
        private const BindingFlags All = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        public static Func<string, ConfigFile> FindConfig;
        public static Func<Action, string[]> CaptureOutput;
        public static Action<string> Log;
        public static bool? Unity6Il2CppUrpOverrideForTests;
        private static int _unity6UrpState; // 0=unknown, 1=false, 2=true
        private static bool _resolved;
        private static Type _engine;
        private static PropertyInfo _instance;
        private static MethodInfo _rescan, _switches, _export;
        private static FieldInfo _renderers, _cameraEffects, _decals, _scanning;

        public static JSONNode Config(JSONNode args)
        {
            var configs = new JSONObject();
            var notLoaded = new JSONArray();
            var errors = new JSONObject();
            var guids = args["guids"].AsArray;
            if (guids != null) foreach (JSONNode item in guids)
            {
                var guid = item.Value;
                var config = FindConfig == null ? null : FindConfig(guid);
                if (config == null) { notLoaded.Add(guid); continue; }
                if (args["reload"].AsBool)
                {
                    try { config.Reload(); }
                    catch (Exception error) { errors[guid] = (error.InnerException ?? error).Message; }
                }
                var values = new JSONObject();
                foreach (var entry in config) values[entry.Key.Section + "/" + entry.Key.Key] = entry.Value.GetSerializedValue();
                configs[guid] = values;
            }
            return new JSONObject { ["configs"] = configs, ["notLoaded"] = notLoaded, ["reloadErrors"] = errors };
        }

        public static bool IsLoaded { get { return Resolve() != null; } }

        public static bool IsUnity6Il2CppUrp()
        {
            if (Unity6Il2CppUrpOverrideForTests.HasValue) return Unity6Il2CppUrpOverrideForTests.Value;
            if (_unity6UrpState != 0) return _unity6UrpState == 2;
            bool detected = DetectUnity6Il2CppUrp();
            _unity6UrpState = detected ? 2 : 1;
            return detected;
        }

        private static bool DetectUnity6Il2CppUrp()
        {
#if !IL2CPP
            return false;
#else
            try
            {
                int major = ReadUnityMajorVersion();
                if (major < 6000) return false;
                return IsUrpRuntimeActive();
            }
            catch { return false; }
#endif
        }

#if IL2CPP
        private static int ReadUnityMajorVersion()
        {
            var appType = UnityCoreReflect.FindUnityType("UnityEngine.Application");
            if (appType == null) return 0;
            const BindingFlags sflags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
            var getter = appType.GetMethod("get_unityVersion", sflags, null, Type.EmptyTypes, null);
            if (getter == null)
            {
                var prop = appType.GetProperty("unityVersion", sflags);
                getter = prop != null ? prop.GetGetMethod(true) : null;
            }
            if (getter == null || !UnsafeInteropGuard.IsSafe(getter)) return 0;
            string ver = null;
            try { ver = getter.Invoke(null, null) as string; } catch { return 0; }
            if (String.IsNullOrEmpty(ver)) return 0;
            int dot = ver.IndexOf('.');
            int major;
            return dot > 0 && Int32.TryParse(ver.Substring(0, dot), out major) ? major : 0;
        }

        private static bool IsUrpRuntimeActive()
        {
            var rpmType = UnityCoreReflect.FindUnityType("UnityEngine.Rendering.RenderPipelineManager");
            if (rpmType != null)
            {
                const BindingFlags sflags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
                var getter = rpmType.GetMethod("get_currentPipeline", sflags, null, Type.EmptyTypes, null);
                if (getter == null)
                {
                    var prop = rpmType.GetProperty("currentPipeline", sflags);
                    getter = prop != null ? prop.GetGetMethod(true) : null;
                }
                if (getter != null && UnsafeInteropGuard.IsSafe(getter))
                {
                    try
                    {
                        var pipe = getter.Invoke(null, null);
                        if (pipe != null && !FontFallback.IsUnityNull(pipe)) return true;
                    }
                    catch { }
                }
            }
            try
            {
                var assemblies = AppDomain.CurrentDomain.GetAssemblies();
                for (int i = 0; i < assemblies.Length; ++i)
                {
                    var name = assemblies[i].GetName().Name;
                    if (String.Equals(name, "Unity.RenderPipelines.Universal.Runtime", StringComparison.OrdinalIgnoreCase))
                        return true;
                }
            }
            catch { }
            return false;
        }
#endif

        public static bool ActionsAvailable
        {
            get
            {
                if (IsUnity6Il2CppUrp()) return false;
                Resolve();
                return _instance != null && _rescan != null && _switches != null && _export != null;
            }
        }

        public static string ActionsReason
        {
            get
            {
                if (IsUnity6Il2CppUrp())
                    return "Demosaic.IL2CPP actions are blocked on Unity 6 IL2CPP URP (known SRP Camera.GetCommandBuffers crash); use inspect_demosaic_scene / SafeRendererDemosaic";
                if (Resolve() == null) return "Eikanya Demosaic is not loaded in this game";
                return ActionsAvailable
                    ? "Eikanya Demosaic's rescan/dump-switches/export-scene via reflection (FrameRoute); output is the log lines written during the call"
                    : "this Eikanya Demosaic build lacks members anonGameTools needs (see BepInEx log); use inspect_demosaic_scene";
            }
        }

        public static IEnumerable<JSONNode> ActionFrames(JSONNode args)
        {
            yield return null;
            yield return Action(args);
        }

        public static JSONNode Action(JSONNode args)
        {
            var action = args != null ? args["action"].Value : "";
            if (action == "scan-candidates")
            {
                return new JSONObject
                {
                    ["state"] = "not-executed",
                    ["error"] = "scan-candidates-removed",
                    ["hint"] = "scan-candidates was permanently removed (unsafe Demosaic.IL2CPP scan path); use inspect_demosaic_scene"
                };
            }
            if (IsUnity6Il2CppUrp())
            {
                return new JSONObject
                {
                    ["state"] = "not-executed",
                    ["error"] = "eikanya-blocked-unity6-urp",
                    ["hint"] = "Demosaic.IL2CPP is disabled on Unity 6 IL2CPP URP; use inspect_demosaic_scene and built-in SafeRendererDemosaic"
                };
            }

            Resolve();
            var method = action == "rescan" ? _rescan : action == "dump-switches" ? _switches : action == "export-scene" ? _export : null;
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
