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
using Il2CppInterop.Runtime.InteropTypes;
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
        private const int MaxUiTexts = 500;
        private static bool _uiTextTypesResolved;
        private static Type _tmpTextType;
        private static Type _uiTextType;
        private static PropertyInfo _tmpTextProp;
        private static PropertyInfo _uiTextProp;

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

        internal static bool SessionActive { get { return host != null; } }
        internal static bool HasPendingFrames { get { return protocol != null && protocol.HasPendingFrames; } }

        public override void Load()
        {
            NullableValue.NativeBoxedUnwrapper = Il2CppNativeRuntime.TryUnwrapBoxedNullable;
            if (TranslationState.HasXuat())
            {
                FontFallback.ShouldAttach = () => TranslationState.HasXuat() && TranslationGate.IsOpen;
                FontFallback.Install(Log.LogInfo);
            }
            SafeRendererDemosaic.Install(Log.LogInfo);
            var session = Environment.GetEnvironmentVariable("UNITYTOOLS_SESSION_ID");
            var token = Environment.GetEnvironmentVariable("UNITYTOOLS_TOKEN");
            if (String.IsNullOrEmpty(session) || String.IsNullOrEmpty(token))
            {
                if (SafeRendererDemosaic.IsActive) AddComponent<BridgeDispatcher>();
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
                if (String.Equals(guid, SafeRendererDemosaic.PluginGuid, StringComparison.OrdinalIgnoreCase))
                    return SafeRendererDemosaic.Config;
                PluginInfo info;
                return IL2CPPChainloader.Instance.Plugins.TryGetValue(guid, out info) ? (info.Instance as BasePlugin)?.Config : null;
            };
            mosaicHost = BuildMosaicHost();
            statHost = BuildStatHost();
            statFinder.Clear();
            Freeze.IsAlive = Il2CppObjectAccess.Alive;
            Freeze.Project = access.ProjectForBridge;
            Freeze.SameObject = Il2CppObjectAccess.Same;
            Freeze.TryReadMember = access.TryNativeMemberReadForBridge;
            Freeze.TryWriteMember = access.TryNativeMemberWriteForBridge;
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
            if (path == "/types/search") return TypeSearch.SearchFrames(args);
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
                IsField = Il2CppObjectAccess.FieldBacked,
                FindRenderers = () => FindLoadedIl2Cpp(typeof(Renderer), project: false),
                FindGraphics = () => FindLoadedIl2Cpp(Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI"), project: false),
                FindCameras = () => FindLoadedIl2Cpp(typeof(Camera), project: false),
                FindMonoBehaviours = () => FindLoadedIl2Cpp(typeof(MonoBehaviour), gameOnly: true, project: false),
                GetCameraEffects = cam => {
                    var list = new List<object>();
                    var component = cam as Component;
                    if (component != null && component.gameObject != null)
                        foreach (var mb in component.gameObject.GetComponents<MonoBehaviour>())
                            if (Il2CppObjectAccess.Alive(mb)) list.Add(mb);
                    return list;
                },
                SceneSummary = BuildSceneSummary,
                CreateTransparentMaterial = GetOrCreateTransparentMaterial
            };
        }

        private static IEnumerable<Type> FindReadyStaticTypesIl2Cpp()
        {
            foreach (var obj in ValueSearch.StaticRoots())
            {
                var t = obj as Type;
                if (t != null && Il2CppNativeRuntime.IsStaticClassReady(t)) yield return t;
            }
        }

        private static StatHost BuildStatHost()
        {
            return new StatHost
            {
                Register = access.RegisterForBridge,
                RegisterType = type => access.RegisterForBridge(type),
                Project = access.ProjectForBridge,
                IsAlive = Il2CppObjectAccess.Alive,
                IsField = Il2CppObjectAccess.FieldBacked,
                NameOf = value => (value as UnityEngine.Object)?.name ?? (value is Type ? ((Type)value).Name : null),
                ObjectIdentity = value => {
                    var native = value as Il2CppObjectBase;
                    return native != null && !native.WasCollected && native.Pointer != IntPtr.Zero
                        ? (object)native.Pointer.ToInt64()
                        : value;
                },
                FindMonoBehaviours = () => FindLoadedIl2Cpp(typeof(MonoBehaviour), gameOnly: true),
                FindScriptableObjects = FindLoadedScriptableObjectsIl2Cpp,
                FindStaticTypes = FindReadyStaticTypesIl2Cpp,
                FindUiTexts = FindActiveUiTextsIl2Cpp,
                IsStaticClassReady = Il2CppNativeRuntime.IsStaticClassReady,
                TryReadMember = access.TryNativeMemberReadForBridge,
                TryReadDictionary = access.TryReadDictionaryForBridge,
                TryReadList = access.TryReadListForBridge,
                NativeMemberName = Il2CppObjectAccess.TryGetNativeFieldName
            };
        }

        private static void EnsureUiTextTypes()
        {
            if (_uiTextTypesResolved) return;
            _uiTextTypesResolved = true;
            try { _tmpTextType = Type.GetType("TMPro.TMP_Text, Unity.TextMeshPro"); } catch { }
            try { _uiTextType = Type.GetType("UnityEngine.UI.Text, UnityEngine.UI"); } catch { }
            if (_tmpTextType == null || _uiTextType == null)
            {
                foreach (var asm in AppDomain.CurrentDomain.GetAssemblies())
                {
                    if (_tmpTextType != null && _uiTextType != null) break;
                    try
                    {
                        if (_tmpTextType == null) _tmpTextType = asm.GetType("TMPro.TMP_Text", false);
                        if (_uiTextType == null) _uiTextType = asm.GetType("UnityEngine.UI.Text", false);
                    }
                    catch { }
                }
            }
            if (_tmpTextType != null)
            {
                try { _tmpTextProp = _tmpTextType.GetProperty("text", BindingFlags.Instance | BindingFlags.Public); } catch { }
            }
            if (_uiTextType != null)
            {
                try { _uiTextProp = _uiTextType.GetProperty("text", BindingFlags.Instance | BindingFlags.Public); } catch { }
            }
        }

        private static IEnumerable<UiTextEntry> FindActiveUiTextsIl2Cpp()
        {
            EnsureUiTextTypes();
            var list = new List<UiTextEntry>();
            CollectUiTextsIl2Cpp(_tmpTextType, "m_text", _tmpTextProp, list, MaxUiTexts);
            CollectUiTextsIl2Cpp(_uiTextType, "m_Text", _uiTextProp, list, MaxUiTexts);
            return list;
        }

        private static void CollectUiTextsIl2Cpp(Type textType, string nativeFieldName, PropertyInfo fallbackProp, List<UiTextEntry> list, int maxCount)
        {
            if (textType == null || list.Count >= maxCount) return;
            try
            {
                var nativeType = Il2CppType.From(textType, false);
                if (object.ReferenceEquals(nativeType, null)) return;
                var items = Resources.FindObjectsOfTypeAll(nativeType);
                if (items == null) return;
                for (int i = 0; i < items.Length && list.Count < maxCount; ++i)
                {
                    try
                    {
                        var item = items[i];
                        if (!Il2CppObjectAccess.Alive(item)) continue;
                        var comp = item.TryCast<Component>();
                        if (comp == null || !Il2CppObjectAccess.Alive(comp)) continue;
                        var go = comp.gameObject;
                        if (go == null || !Il2CppObjectAccess.Alive(go)) continue;
                        if (!go.activeInHierarchy || !go.scene.isLoaded) continue;

                        string text = null;
                        bool readNative = false;
                        var ptr = comp.Pointer;
                        if (ptr != IntPtr.Zero)
                        {
                            var klass = Il2CppNativeRuntime.GetObjectClass(ptr);
                            Il2CppNativeRuntime.NativeFieldDesc field;
                            object raw;
                            if (klass != IntPtr.Zero
                                && Il2CppNativeRuntime.TryFindField(klass, nativeFieldName, false, out field)
                                && Il2CppNativeRuntime.TryReadField(ptr, field, out raw))
                            {
                                readNative = true;
                                text = raw as string;
                            }
                        }
                        if (!readNative && fallbackProp != null)
                        {
                            try
                            {
                                var projected = access.ProjectForBridge(comp);
                                if (projected != null && textType.IsInstanceOfType(projected))
                                    text = fallbackProp.GetValue(projected, null) as string;
                            }
                            catch { }
                        }
                        if (String.IsNullOrWhiteSpace(text)) continue;

                        string parentName = "";
                        object parentKey = null;
                        try
                        {
                            var tr = comp.transform;
                            var parent = tr != null ? tr.parent : null;
                            if (parent != null && Il2CppObjectAccess.Alive(parent))
                            {
                                parentName = parent.name ?? "";
                                if (!parent.WasCollected && parent.Pointer != IntPtr.Zero)
                                    parentKey = parent.Pointer.ToInt64();
                            }
                        }
                        catch { }

                        list.Add(new UiTextEntry
                        {
                            Component = comp,
                            ObjectName = go.name ?? "",
                            ParentName = parentName,
                            ParentKey = parentKey,
                            Text = text
                        });
                    }
                    catch { }
                }
            }
            catch { }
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
                    if (object.ReferenceEquals(nativeType, null)) return list;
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
                IsField = Il2CppObjectAccess.FieldBacked,
                NameOf = value => (value as UnityEngine.Object)?.name ?? (value is Type ? ((Type)value).Name : null),
                FindMonoBehaviours = () => FindLoadedIl2Cpp(typeof(MonoBehaviour), gameOnly: true),
                FindScriptableObjects = FindLoadedScriptableObjectsIl2Cpp,
                FindTextAssets = FindLoadedTextAssetsIl2Cpp,
                FindStaticTypes = FindReadyStaticTypesIl2Cpp,
                TryReadDictionary = access.TryReadDictionaryForBridge,
                TryReadList = access.TryReadListForBridge,
                Entries = entries,
                SceneSummary = BuildSceneSummary
            };
        }

        private static IEnumerable<object> FindLoadedTextAssetsIl2Cpp()
        {
            var nativeType = Il2CppType.From(typeof(TextAsset), false);
            if (object.ReferenceEquals(nativeType, null)) yield break;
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
            if (object.ReferenceEquals(nativeType, null)) yield break;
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
            if (object.ReferenceEquals(nativeType, null)) yield break;
            foreach (var item in Resources.FindObjectsOfTypeAll(nativeType))
            {
                if (!Il2CppObjectAccess.Alive(item) || !Il2CppNativeRuntime.IsGameObject(item)) continue;
                yield return access.ProjectForBridge(item);
            }
        }

        private static IEnumerable<object> FindLoadedIl2Cpp(Type type, bool gameOnly = false, bool project = true)
        {
            if (type == null) yield break;
            var nativeType = Il2CppType.From(type, false);
            if (object.ReferenceEquals(nativeType, null)) yield break;
            foreach (var item in Resources.FindObjectsOfTypeAll(nativeType))
            {
                if (!Il2CppObjectAccess.Alive(item)) continue;
                if (gameOnly && !Il2CppNativeRuntime.IsGameObject(item)) continue;
                var comp = item.TryCast<Component>();
                if (comp == null || comp.gameObject == null || !comp.gameObject.scene.isLoaded) continue;
                yield return project ? access.ProjectForBridge(comp) : (object)comp;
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
                node["values.search"] = Capability("available", "read-only scan of field-backed interop properties of live MonoBehaviours, ScriptableObjects and game statics, up to two levels deep; no getters");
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
        private static readonly Stopwatch FrameWatch = new Stopwatch();
        private static int _tickCount;

        public BridgeDispatcher(IntPtr handle) : base(handle) { }
        private void Update()
        {
            if ((_tickCount++ & 63) == 0 && UnityToolsBridgeIl2Cpp.SessionActive && !Application.runInBackground)
                Application.runInBackground = true; // 游戏自己改回 false 时写回：失焦不暂停主线程（每 64 帧查一次）

            bool hasQueue = !UnityToolsBridgeIl2Cpp.Queue.IsEmpty;
            bool hasPending = UnityToolsBridgeIl2Cpp.HasPendingFrames;
            bool speedActive = UnityToolsBridgeIl2Cpp.Speed.Active;
            bool freezeActive = UnityToolsBridgeIl2Cpp.Freeze.Active;
            bool demosaicActive = SafeRendererDemosaic.IsActive;
            if (!hasQueue && !hasPending && !speedActive && !freezeActive && !demosaicActive) return;

            if (hasQueue || hasPending)
            {
                FrameWatch.Restart();
                Action action;
                while (FrameWatch.ElapsedMilliseconds < 4 && UnityToolsBridgeIl2Cpp.Queue.TryDequeue(out action))
                    action();
            }
            if (speedActive) UnityToolsBridgeIl2Cpp.ApplySpeed();
            if (freezeActive) UnityToolsBridgeIl2Cpp.Freeze.Tick();
            if (demosaicActive) SafeRendererDemosaic.Tick(Time.realtimeSinceStartup);
        }
        private void OnApplicationQuit() { UnityToolsBridgeIl2Cpp.Stop(); }
    }
}
