using System;
using System.Collections.Concurrent;
using System.IO;
using System.Collections.Generic;
using System.Diagnostics;
using System.Reflection;
using System.Text;
using BepInEx;
using BepInEx.Logging;
using BepInEx.Unity.IL2CPP;
using Il2CppInterop.Runtime;
using SimpleJSON;
using UnityEngine;
using UnityEngine.SceneManagement;

namespace UnityTools
{
    [BepInPlugin("unitytools.bridge", "UnityToolsBridge", "1.0.0")]
    [BepInDependency("gravydevsupreme.xunity.autotranslator", BepInDependency.DependencyFlags.SoftDependency)] // XUAT 先加载：开关补丁在首个翻译任务前就位
    public sealed class UnityToolsBridgeIl2Cpp : BasePlugin
    {
        internal static readonly ConcurrentQueue<Action> Queue = new ConcurrentQueue<Action>();
        private static HttpListenerHost host;
        private static BridgeProtocol protocol;
        private static Il2CppObjectAccess access;
        private static GameEntries entries;
        private static string handshake;
        internal static readonly GameSpeed Speed = new GameSpeed();
        internal static readonly ValueFreeze Freeze = new ValueFreeze();
        private static readonly NoclipController noclip = new NoclipController();
        private static readonly TeleportController teleport = new TeleportController();
        private static MosaicHost mosaicHost;
        private static readonly StatFinder statFinder = new StatFinder();
        private static StatHost statHost;
        private static WorldHost worldHost;
        private static ProgressionHost progressionHost;
        private static Material transparentMaterial;

        internal static void ApplySpeed()
        {
            var frame = Speed.Tick(Time.timeScale);
            if (frame == null) return;
            Time.timeScale = frame.Value.timeScale;
            Time.fixedDeltaTime = frame.Value.fixedDelta;
        }

        private static JSONNode SpeedNode(JSONNode args)
        {
            if (args["multiplier"] != null)
            {
                Speed.Set(args["multiplier"].AsFloat, Time.timeScale, Time.fixedDeltaTime);
                ApplySpeed();
            }
            return Speed.ToJson(Time.timeScale);
        }

        public override void Load()
        {
            FontFallback.Install(Log.LogInfo);
            var session = Environment.GetEnvironmentVariable("UNITYTOOLS_SESSION_ID");
            var token = Environment.GetEnvironmentVariable("UNITYTOOLS_TOKEN");
            if (String.IsNullOrEmpty(session) || String.IsNullOrEmpty(token))
            {
                Log.LogInfo("anonGameTools control inactive: game not launched by anonGameTools");
                return;
            }
            AddComponent<BridgeDispatcher>();
            // 失焦时 Unity 按 runInBackground=false 暂停 player loop，排队的桥接请求会一直等到超时
            Application.runInBackground = true;
            access = new Il2CppObjectAccess();
            entries = new GameEntries { IsAlive = Il2CppObjectAccess.Alive, ResolveObject = access.ResolveForBridge, SameObject = Il2CppObjectAccess.Same, RegisterObject = access.RegisterForBridge, CaptureOutput = CaptureOutput };
            access.ObjectObserved = entries.RegisterProvider;
            protocol = new BridgeProtocol(session, token, System.Diagnostics.Process.GetCurrentProcess().Id,
                "il2cpp", action => Queue.Enqueue(action), Route);
            protocol.FrameRoute = FrameRoute;
            protocol.OnSessionClosed = () => {
                try { SpeedNode(new JSONObject { ["multiplier"] = 1f }); } catch { }
                try { Freeze.ClearAll(); } catch { }
                try { noclip.ClearAll(worldHost); } catch { }
                try { teleport.ClearAll(); } catch { }
            };
            host = new HttpListenerHost(protocol.Handle, 0);
            host.Start();
            handshake = Environment.GetEnvironmentVariable("UNITYTOOLS_HANDSHAKE");
            if (!String.IsNullOrEmpty(handshake))
            {
                var directory = Path.GetDirectoryName(handshake);
                if (!String.IsNullOrEmpty(directory)) Directory.CreateDirectory(directory);
                var node = new JSONObject();
                node["sessionId"] = session;
                node["pid"] = System.Diagnostics.Process.GetCurrentProcess().Id;
                node["runtime"] = "il2cpp";
                node["port"] = host.Port;
                node["protocolVersion"] = "1";
                var temporary = handshake + ".tmp";
                File.WriteAllText(temporary, node.ToString(), new UTF8Encoding(false));
                File.Move(temporary, handshake, true);
            }
            FocusGuard.PatchGameHandlers(AppDomain.CurrentDomain.GetAssemblies(), typeof(MonoBehaviour), Log.LogWarning);
            Log.LogInfo("anonGameTools session bridge listening on loopback port " + host.Port);
            TranslationSuppressor.Log = Log.LogWarning;
            TranslationSuppressor.EnsurePatched(); // 启动即装开关补丁：默认关闭启动时首个翻译任务前就挡住
            Log.LogInfo("translation.control: " + TranslationSuppressor.ControlReason);
            DemosaicBridge.Log = Log.LogWarning;
            DemosaicBridge.CaptureOutput = CaptureOutput;
            DemosaicBridge.FindConfig = guid => { // be.788：已加载插件按 GUID 在 IL2CPPChainloader.Instance.Plugins，实例是 BasePlugin
                PluginInfo info;
                return IL2CPPChainloader.Instance.Plugins.TryGetValue(guid, out info) ? (info.Instance as BasePlugin)?.Config : null;
            };
            mosaicHost = BuildMosaicHost();
            statHost = BuildStatHost();
            statFinder.Clear();
            Freeze.IsAlive = Il2CppObjectAccess.Alive;
            Freeze.Project = access.ProjectForBridge;
            Freeze.SameObject = Il2CppObjectAccess.Same;
            Freeze.ClearAll();
            noclip.ClearAll(worldHost);
            teleport.ClearAll();
            worldHost = BuildWorldHost();
            progressionHost = BuildProgressionHost();
        }

        // Ruling 31：命令调用期间临时挂 BepInEx 日志监听（Unity 日志也经 BepInEx 转发），返回期间的日志行
        private sealed class CaptureListener : ILogListener
        {
            public readonly List<string> Lines = new List<string>();
            public LogLevel LogLevelFilter => LogLevel.All;
            public void LogEvent(object sender, LogEventArgs eventArgs) { lock (Lines) Lines.Add(Convert.ToString(eventArgs.Data)); }
            public void Dispose() { }
        }

        private static string[] CaptureOutput(Action run)
        {
            var listener = new CaptureListener();
            BepInEx.Logging.Logger.Listeners.Add(listener);
            try { run(); }
            finally { BepInEx.Logging.Logger.Listeners.Remove(listener); }
            lock (listener.Lines) return listener.Lines.ToArray();
        }

        private static IEnumerable<JSONNode> FrameRoute(string path, JSONNode args)
        {
            if (path == "/objects/find") return access.FindFrames(args);
            if (path == "/objects/inspect") return access.InspectFrames(args);
            if (path == "/mosaic/candidates") return access.MosaicFrames();
            if (path == "/mosaic/inspect") return MosaicInspector.InspectFrames(args, mosaicHost);
            if (path == "/values/search") return access.SearchValues(args);
            if (path == "/stats/find") return statFinder.FindFrames(args, statHost);
            if (path == "/world/inspect") return WorldInspector.InspectFrames(args, worldHost);
            if (path == "/progression/inspect") return ProgressionInspector.InspectFrames(args, progressionHost);
            return SingleFrame(Route(path, args));
        }

        private static MosaicHost BuildMosaicHost()
        {
            return new MosaicHost
            {
                Runtime = "il2cpp",
                Resolve = access.ResolveForBridge,
                Register = access.RegisterForBridge,
                Project = access.ProjectForBridge,
                IsAlive = Il2CppObjectAccess.Alive,
                SameObject = Il2CppObjectAccess.Same,
                IsField = member => {
                    var prop = member as PropertyInfo;
                    if (prop != null) return prop.GetIndexParameters().Length == 0
                        && prop.DeclaringType.GetField("NativeFieldInfoPtr_" + prop.Name, BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic) != null;
                    var field = member as FieldInfo;
                    return field != null && !field.IsStatic && !field.IsLiteral && field.DeclaringType.IsValueType;
                },
                FindRenderers = () => FindLoadedIl2Cpp(typeof(Renderer)),
                FindGraphics = () => FindLoadedIl2Cpp(Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI")),
                FindCameras = () => FindLoadedIl2Cpp(typeof(Camera)),
                FindMonoBehaviours = () => FindLoadedIl2Cpp(typeof(MonoBehaviour)),
                GetCameraEffects = cam => {
                    var list = new List<object>();
                    var component = cam as Component;
                    if (component != null && component.gameObject != null)
                        foreach (var mb in component.gameObject.GetComponents<MonoBehaviour>())
                            if (Il2CppObjectAccess.Alive(mb)) list.Add(access.ProjectForBridge(mb));
                    return list;
                },
                SceneSummary = BuildSceneSummary,
                CreateTransparentMaterial = GetOrCreateTransparentMaterial
            };
        }

        private static StatHost BuildStatHost()
        {
            return new StatHost
            {
                Register = access.RegisterForBridge,
                RegisterType = type => access.RegisterForBridge(type),
                Project = access.ProjectForBridge,
                IsAlive = Il2CppObjectAccess.Alive,
                IsField = member => {
                    var prop = member as PropertyInfo;
                    if (prop != null) return prop.GetIndexParameters().Length == 0
                        && prop.DeclaringType.GetField("NativeFieldInfoPtr_" + prop.Name, BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic) != null;
                    var field = member as FieldInfo;
                    return field != null && !field.IsStatic && !field.IsLiteral && field.DeclaringType.IsValueType;
                },
                NameOf = value => (value as UnityEngine.Object)?.name ?? (value is Type ? ((Type)value).Name : null),
                FindMonoBehaviours = () => FindLoadedIl2Cpp(typeof(MonoBehaviour)),
                FindScriptableObjects = FindLoadedScriptableObjectsIl2Cpp
            };
        }

        private static WorldHost BuildWorldHost()
        {
            return new WorldHost
            {
                Runtime = "il2cpp",
                Resolve = access.ResolveForBridge,
                Register = access.RegisterForBridge,
                RegisterMethod = (objId, method) => access.RegisterMethodForBridge(objId, method),
                ResolveHookTarget = access.HookTarget,
                Project = access.ProjectForBridge,
                IsAlive = Il2CppObjectAccess.Alive,
                SameObject = Il2CppObjectAccess.Same,
                FindGameObjects = FindLoadedGameObjectsIl2Cpp,
                FindMonoBehaviours = () => FindLoadedIl2Cpp(typeof(MonoBehaviour)),
                FindObjectsByTag = tag => {
                    var list = new List<object>();
                    try
                    {
                        var found = GameObject.FindGameObjectsWithTag(tag);
                        if (found != null)
                            foreach (var go in found)
                                if (Il2CppObjectAccess.Alive(go) && go.scene.isLoaded) list.Add(go);
                    }
                    catch { }
                    return list;
                },
                GetComponents = (goObj, compType, includeChildren) => {
                    var list = new List<object>();
                    var go = goObj as GameObject;
                    if (go == null || compType == null || !Il2CppObjectAccess.Alive(go)) return list;
                    var nativeType = Il2CppType.From(compType, false);
                    if (nativeType == null) return list;
                    var comps = includeChildren ? go.GetComponentsInChildren(nativeType, true) : go.GetComponents(nativeType);
                    if (comps != null)
                        foreach (var c in comps)
                            if (Il2CppObjectAccess.Alive(c)) list.Add(access.ProjectForBridge(c));
                    return list;
                },
                GetAllComponents = goObj => {
                    var list = new List<object>();
                    var go = goObj as GameObject;
                    if (go == null || !Il2CppObjectAccess.Alive(go)) return list;
                    foreach (var c in go.GetComponents<Component>())
                        if (Il2CppObjectAccess.Alive(c)) list.Add(access.ProjectForBridge(c));
                    return list;
                },
                ExecuteWrite = writeArgs => {
                    var readArgs = new JSONObject { ["objectId"] = writeArgs["objectId"] };
                    if (writeArgs["path"] != null) readArgs["path"] = writeArgs["path"];
                    else readArgs["member"] = writeArgs["member"];
                    var readRes = access.Execute("read", readArgs);
                    if (readRes["state"].Value == "not-executed" || !String.IsNullOrEmpty(readRes["error"].Value))
                        return readRes;
                    writeArgs["snapshotId"] = readRes["snapshotId"].Value ?? "";
                    return access.Execute("write", writeArgs);
                },
                SceneSummary = BuildSceneSummary,
                Freezer = Freeze,
                Noclip = noclip,
                Teleport = teleport
            };
        }

        private static ProgressionHost BuildProgressionHost()
        {
            return new ProgressionHost
            {
                Runtime = "il2cpp",
                Register = access.RegisterForBridge,
                RegisterType = type => access.RegisterForBridge(type),
                Project = access.ProjectForBridge,
                IsAlive = Il2CppObjectAccess.Alive,
                SameObject = Il2CppObjectAccess.Same,
                IsField = member => {
                    var prop = member as PropertyInfo;
                    if (prop != null) return prop.GetIndexParameters().Length == 0
                        && prop.DeclaringType.GetField("NativeFieldInfoPtr_" + prop.Name, BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic) != null;
                    var field = member as FieldInfo;
                    return field != null && !field.IsStatic && !field.IsLiteral && field.DeclaringType.IsValueType;
                },
                NameOf = value => (value as UnityEngine.Object)?.name ?? (value is Type ? ((Type)value).Name : null),
                FindMonoBehaviours = () => FindLoadedIl2Cpp(typeof(MonoBehaviour)),
                FindScriptableObjects = FindLoadedScriptableObjectsIl2Cpp,
                FindTextAssets = FindLoadedTextAssetsIl2Cpp,
                Entries = entries,
                SceneSummary = BuildSceneSummary
            };
        }

        private static IEnumerable<object> FindLoadedTextAssetsIl2Cpp()
        {
            var nativeType = Il2CppType.From(typeof(TextAsset), false);
            if (nativeType == null) yield break;
            foreach (var item in Resources.FindObjectsOfTypeAll(nativeType))
            {
                if (!Il2CppObjectAccess.Alive(item)) continue;
                var ta = item.TryCast<TextAsset>();
                if (ta != null) yield return ta;
            }
        }

        private static IEnumerable<object> FindLoadedGameObjectsIl2Cpp()
        {
            var nativeType = Il2CppType.From(typeof(GameObject), false);
            if (nativeType == null) yield break;
            foreach (var item in Resources.FindObjectsOfTypeAll(nativeType))
            {
                if (!Il2CppObjectAccess.Alive(item)) continue;
                var go = item.TryCast<GameObject>();
                if (go == null || !go.scene.isLoaded) continue;
                yield return go;
            }
        }

        private static IEnumerable<object> FindLoadedScriptableObjectsIl2Cpp()
        {
            var nativeType = Il2CppType.From(typeof(ScriptableObject), false);
            if (nativeType == null) yield break;
            foreach (var item in Resources.FindObjectsOfTypeAll(nativeType))
            {
                if (!Il2CppObjectAccess.Alive(item)) continue;
                yield return access.ProjectForBridge(item);
            }
        }

        private static IEnumerable<object> FindLoadedIl2Cpp(Type type)
        {
            if (type == null) yield break;
            var nativeType = Il2CppType.From(type, false);
            if (nativeType == null) yield break;
            foreach (var item in Resources.FindObjectsOfTypeAll(nativeType))
            {
                if (!Il2CppObjectAccess.Alive(item)) continue;
                var comp = item.TryCast<Component>();
                if (comp == null || comp.gameObject == null || !comp.gameObject.scene.isLoaded) continue;
                yield return access.ProjectForBridge(comp);
            }
        }

        private static JSONObject BuildSceneSummary()
        {
            var scenes = new JSONArray();
            var active = SceneManager.GetActiveScene();
            for (int i = 0; i < SceneManager.sceneCount; ++i)
            {
                var s = SceneManager.GetSceneAt(i);
                if (s.isLoaded) scenes.Add(String.IsNullOrEmpty(s.path) ? s.name : s.path);
            }
            return new JSONObject { ["activeScene"] = active.name ?? "", ["loadedScenes"] = scenes };
        }

        private static object GetOrCreateTransparentMaterial(object originalObj)
        {
            if (transparentMaterial != null && Il2CppObjectAccess.Alive(transparentMaterial)) return transparentMaterial;
            var shader = Shader.Find("Hidden/Internal-Colored")
                ?? Shader.Find("Sprites/Default")
                ?? Shader.Find("UI/Default")
                ?? Shader.Find("Unlit/Transparent")
                ?? Shader.Find("Standard");
            if (shader == null)
            {
                var orig = originalObj as Material;
                if (orig != null) shader = orig.shader;
            }
            if (shader == null) return null;
            var mat = new Material(shader);
            mat.name = "UnityTools_Transparent";
            mat.hideFlags = HideFlags.HideAndDontSave;
            if (mat.HasProperty("_Color")) mat.SetColor("_Color", new Color(0f, 0f, 0f, 0f));
            if (mat.HasProperty("_BaseColor")) mat.SetColor("_BaseColor", new Color(0f, 0f, 0f, 0f));
            mat.renderQueue = 3000;
            transparentMaterial = mat;
            return mat;
        }

        private static IEnumerable<JSONNode> SingleFrame(JSONNode value)
        {
            yield return value;
        }

        private static JSONNode Route(string path, JSONNode args)
        {
            if (path == "/capabilities")
            {
                var node = new JSONObject();
                node["runtime"] = "il2cpp";
                node["pid"] = System.Diagnostics.Process.GetCurrentProcess().Id;
                node["bridgeVersion"] = "1.0.0";
                node["protocolVersion"] = "1";
                foreach (var name in new[] {"objects", "members.read", "members.write", "methods.invoke"})
                    node[name] = Capability("available", "Il2CppInterop generated projections; unsupported members reported individually");
                node["types.search"] = Capability("available", "loaded interop assembly metadata only; no getters executed");
                var providers = entries.ProviderRows();
                var consoles = entries.DiscoverConsoles(AppDomain.CurrentDomain.GetAssemblies());
                node["playDataProviders"] = providers;
                node["gameConsoles"] = consoles;
                node["playData"] = Capability(providers.Count > 0 ? "available" : "unavailable", "explicit observed provider; snapshot only");
                node["gameConsole"] = Capability(consoles.Count > 0 ? "available" : "unavailable", "identified IngameDebugConsole / Quantum Console API only; output is logs captured during the call");
                node["translation.control"] = Capability(TranslationSuppressor.EnsurePatched() ? "available" : "unavailable", TranslationSuppressor.ControlReason);
                node["mosaic"] = Capability("available", "read-only name match on renderer/UI graphic materials and camera effects");
                node["demosaic.actions"] = Capability(DemosaicBridge.ActionsAvailable ? "available" : "unavailable", DemosaicBridge.ActionsReason);
                node["timeScale"] = Capability("available", "game speed multiplier re-applied every frame; game pause preserved");
                node["values.search"] = Capability("available", "read-only scan of field-backed interop properties of live MonoBehaviours, ScriptableObjects and game statics, one level deep; no getters");
                node["methods.hook"] = Capability("available", "Harmony skip prefix and constant return value via Il2CppInterop detour; inlined or native callers may bypass it; cleared on session close");
                node["cheats"] = Capability("available", "player/world inspection, value freeze, noclip, safe teleport, and constant-return-value method hooks; cleared on session close");
                node["progression"] = Capability("available", "read-only progression/story/achievement/condition state, ScriptableObject and TextAsset inspection");
                return node;
            }
            if (path == "/playdata") return entries.ReadPlayData(args);
            if (path == "/cmd") return entries.SendCommand(args);
            if (path == "/objects/release" && args["all"].AsBool) { entries.Clear(); statFinder.Clear(); }
            if (path.StartsWith("/objects/", StringComparison.Ordinal)) return access.Execute(path.Substring(9), args);
            if (path == "/types/search") return TypeSearch.Search(args);
            if (path == "/translation/state") return TranslationState.Read();
            if (path == "/translation/set") return TranslationState.Set(args);
            if (path == "/time/scale") return SpeedNode(args);
            if (path == "/hooks/set") return MethodHooks.Set(args, access.HookTarget);
            if (path == "/hooks") return MethodHooks.List();
            if (path == "/hooks/clear") return MethodHooks.Clear();
            if (path == "/demosaic/config") return DemosaicBridge.Config(args);
            if (path == "/demosaic/action") return DemosaicBridge.Action(args);
            if (path == "/mosaic/apply") return LiveDemosaic.Apply(args, mosaicHost);
            if (path == "/mosaic/revert") return LiveDemosaic.RevertRequest(args, mosaicHost);
            if (path == "/cheats/apply") return CheatExecutor.Apply(args, worldHost);
            return new JSONObject { ["state"] = "not-executed", ["error"] = "capability-unavailable" };
        }

        private static JSONNode Capability(string status, string reason)
        {
            return new JSONObject { ["status"] = status, ["reason"] = reason };
        }

        internal static void Stop()
        {
            protocol?.Close();
            host?.Stop();
            access?.Clear();
            entries?.Clear();
            statFinder.Clear();
            try { if (!String.IsNullOrEmpty(handshake)) File.Delete(handshake); } catch { }
        }
    }

    public sealed class BridgeDispatcher : MonoBehaviour
    {
        public BridgeDispatcher(IntPtr handle) : base(handle) { }
        private void Update()
        {
            Action action;
            var sw = Stopwatch.StartNew();
            while (sw.ElapsedMilliseconds < 4 && UnityToolsBridgeIl2Cpp.Queue.TryDequeue(out action)) action();
            if (UnityToolsBridgeIl2Cpp.Speed.Active) UnityToolsBridgeIl2Cpp.ApplySpeed();
            if (UnityToolsBridgeIl2Cpp.Freeze.Active) UnityToolsBridgeIl2Cpp.Freeze.Tick();
            if (!Application.runInBackground) Application.runInBackground = true; // 游戏自己改回 false 时写回：失焦不暂停主线程
        }
        private void OnApplicationQuit() { UnityToolsBridgeIl2Cpp.Stop(); }
    }
}
