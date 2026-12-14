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
        private static CommonRouteDeps commonRoutes;
        private static Material transparentMaterial;
        private static readonly Func<float> GetTimeScale = () => Time.timeScale;
        private static readonly Func<float> GetFixedDelta = () => UnityCoreReflect.GetFixedDeltaTime(0.02f);
        private static readonly Action<float, float> WriteTime = (ts, fd) => { Time.timeScale = ts; UnityCoreReflect.TrySetFixedDeltaTime(fd); };
        internal static readonly Action ApplySpeedAction = ApplySpeed;
        internal static readonly Action TickDemosaicAction = () => SafeRendererDemosaic.Tick(Time.realtimeSinceStartup);

        internal static void ApplySpeed()
        {
            BridgeFramePump.ApplySpeed(Speed, GetTimeScale, WriteTime);
        }

        private static JSONNode SpeedNode(JSONNode args)
        {
            return BridgeRouter.SpeedNode(Speed, args, GetTimeScale, GetFixedDelta, WriteTime);
        }

        internal static bool SessionActive { get { return host != null; } }
        internal static BridgeProtocol Protocol { get { return protocol; } }

        public override void Load()
        {
            NullableValue.NativeBoxedUnwrapper = Il2CppNativeRuntime.TryUnwrapBoxedNullable;
            SceneLoadedShim.InstallSceneLoadedUnstripShim(typeof(SceneManager), Log.LogInfo, Log.LogWarning);
            if (TranslationState.HasXuat())
            {
                FontFallback.ShouldAttach = () => TranslationState.HasXuat() && (TranslationGate.IsOpen || TranslationSuppressor.AllowCachedApply);
                FontFallback.Install(Log.LogInfo);
            }
            SafeRendererDemosaic.Install(Log.LogInfo);
            var session = Environment.GetEnvironmentVariable("UNITYTOOLS_SESSION_ID");
            var token = Environment.GetEnvironmentVariable("UNITYTOOLS_TOKEN");
            if (String.IsNullOrEmpty(session) || String.IsNullOrEmpty(token))
            {
                TranslationState.ApplyStandaloneSuppressionIfConfigured(Paths.GameRootPath, Log.LogInfo, Log.LogWarning);
                if (SafeRendererDemosaic.IsActive) AddComponent<BridgeDispatcher>();
                Log.LogInfo("anonGameTools control inactive: game not launched by anonGameTools");
                return;
            }
            AddComponent<BridgeDispatcher>();
            // 失焦时 Unity 按 runInBackground=false 暂停 player loop，排队的桥接请求会一直等到超时
            UnityCoreReflect.TrySetRunInBackground(true);
            access = new Il2CppObjectAccess();
            entries = new GameEntries { IsAlive = Il2CppObjectAccess.Alive, ResolveObject = access.ResolveForBridge, SameObject = Il2CppObjectAccess.Same, RegisterObject = access.RegisterForBridge, CaptureOutput = BepInExLogCapture.CaptureOutput };
            access.ObjectObserved = entries.RegisterProvider;
            commonRoutes = new CommonRouteDeps
            {
                Entries = entries,
                SpeedNode = SpeedNode,
                ResolveHookTarget = access.HookTarget
            };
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
            BridgeRouter.WriteHandshakeFile(handshake, session, System.Diagnostics.Process.GetCurrentProcess().Id,
                "il2cpp", host.Port, "1", msg => Log.LogWarning(msg));
            FocusGuard.PatchGameHandlers(AppDomain.CurrentDomain.GetAssemblies(), typeof(MonoBehaviour), Log.LogWarning, Log.LogInfo);
            Log.LogInfo("anonGameTools session bridge listening on loopback port " + host.Port);
            TranslationSuppressor.Log = Log.LogWarning;
            TranslationSuppressor.EnsurePatched(); // 启动即装开关补丁：默认关闭启动时首个翻译任务前就挡住
            Log.LogInfo("translation.control: " + TranslationSuppressor.ControlReason);
            DemosaicBridge.Log = Log.LogWarning;
            DemosaicBridge.CaptureOutput = BepInExLogCapture.CaptureOutput;
            DemosaicBridge.FindConfig = guid => { // be.788：已加载插件按 GUID 在 IL2CPPChainloader.Instance.Plugins，实例是 BasePlugin
                if (String.Equals(guid, SafeRendererDemosaic.PluginGuid, StringComparison.OrdinalIgnoreCase))
                    return SafeRendererDemosaic.Config;
                PluginInfo info;
                return IL2CPPChainloader.Instance.Plugins.TryGetValue(guid, out info) ? (info.Instance as BasePlugin)?.Config : null;
            };
            mosaicHost = BuildMosaicHost();
            commonRoutes.MosaicHost = mosaicHost;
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
            commonRoutes.WorldHost = worldHost;
            progressionHost = BuildProgressionHost();
        }

        private static IEnumerable<JSONNode> FrameRoute(string path, JSONNode args)
        {
            if (path == "/objects/find") return access.FindFrames(args);
            if (path == "/objects/inspect") return access.InspectFrames(args);
            if (path == "/mosaic/candidates") return access.MosaicFrames();
            if (path == "/values/search") return access.SearchValues(args);
            return BridgeRouter.DispatchCommonFrameRoute(path, args, mosaicHost, statFinder, statHost, worldHost, progressionHost)
                ?? BridgeRouter.SingleFrame(Route(path, args));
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

        private static IEnumerable<UiTextEntry> FindActiveUiTextsIl2Cpp()
        {
            return UiTextCollector.CollectUiTexts(FindIl2CppUiObjects, ReadIl2CppUiMetadata, ReadIl2CppUiText);
        }

        private static IEnumerable<object> FindIl2CppUiObjects(Type textType)
        {
            var nativeType = Il2CppType.From(textType, false);
            if (object.ReferenceEquals(nativeType, null)) yield break;
            var items = Resources.FindObjectsOfTypeAll(nativeType);
            if (items == null) yield break;
            for (int i = 0; i < items.Length; ++i)
                yield return items[i];
        }

        private static bool ReadIl2CppUiMetadata(object rawItem, out object component, out string objectName, out string parentName, out object parentKey)
        {
            component = null;
            objectName = "";
            parentName = "";
            parentKey = null;
            var item = rawItem as UnityEngine.Object;
            if (!Il2CppObjectAccess.Alive(item)) return false;
            var comp = item.TryCast<Component>();
            if (comp == null || !Il2CppObjectAccess.Alive(comp)) return false;
            var go = comp.gameObject;
            if (go == null || !Il2CppObjectAccess.Alive(go)) return false;
            if (!go.activeInHierarchy || !go.scene.isLoaded) return false;
            component = comp;
            objectName = go.name ?? "";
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
            return true;
        }

        private static string ReadIl2CppUiText(object compObj, Type textType, string nativeFieldName, PropertyInfo fallbackProp)
        {
            var comp = compObj as Component;
            if (comp == null) return null;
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
            return text;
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
                if (s.isLoaded)
                {
                    var path = s.path;
                    scenes.Add(String.IsNullOrEmpty(path) ? UnityCoreReflect.GetSceneName(s, path) : path);
                }
            }
            return new JSONObject { ["activeScene"] = UnityCoreReflect.GetSceneName(active, active.path), ["loadedScenes"] = scenes };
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
                    node[name] = BridgeRouter.Capability("available", "Il2CppInterop generated projections; unsupported members reported individually");
                node["types.search"] = BridgeRouter.Capability("available", "loaded interop assembly metadata only; no getters executed");
                var providers = entries.ProviderRows();
                var consoles = entries.DiscoverConsoles(AppDomain.CurrentDomain.GetAssemblies());
                node["playDataProviders"] = providers;
                node["gameConsoles"] = consoles;
                node["playData"] = BridgeRouter.Capability(providers.Count > 0 ? "available" : "unavailable", "explicit observed provider; snapshot only");
                node["gameConsole"] = BridgeRouter.Capability(consoles.Count > 0 ? "available" : "unavailable", "identified IngameDebugConsole / Quantum Console API only; output is logs captured during the call");
                node["translation.control"] = BridgeRouter.Capability(TranslationSuppressor.EnsurePatched() ? "available" : "unavailable", TranslationSuppressor.ControlReason);
                node["mosaic"] = BridgeRouter.Capability("available", "read-only name match on renderer/UI graphic materials and camera effects");
                node["demosaic.actions"] = BridgeRouter.Capability(DemosaicBridge.ActionsAvailable ? "available" : "unavailable", DemosaicBridge.ActionsReason);
                node["timeScale"] = BridgeRouter.Capability("available", "game speed multiplier re-applied every frame; game pause preserved");
                node["values.search"] = BridgeRouter.Capability("available", "read-only scan of field-backed interop properties of live MonoBehaviours, ScriptableObjects and game statics, up to two levels deep; no getters");
                node["methods.hook"] = BridgeRouter.Capability("available", "Harmony skip prefix and constant return value via Il2CppInterop detour; inlined or native callers may bypass it; cleared on session close");
                node["cheats"] = BridgeRouter.Capability("available", "player/world inspection, value freeze, noclip, safe teleport, and constant-return-value method hooks; cleared on session close");
                node["progression"] = BridgeRouter.Capability("available", "read-only progression/story/achievement/condition state, ScriptableObject and TextAsset inspection");
                return node;
            }
            if (path == "/objects/release" && args["all"].AsBool) { entries.Clear(); statFinder.Clear(); }
            if (path.StartsWith("/objects/", StringComparison.Ordinal)) return access.Execute(path.Substring(9), args);
            return BridgeRouter.DispatchCommonRoute(path, args, commonRoutes)
                ?? BridgeRouter.Unavailable("capability-unavailable");
        }

        internal static void Stop()
        {
            BridgeRouter.RemoveHandshakeFile(handshake);
            try { protocol?.Close(); } catch { }
            try { host?.Stop(); } catch { }
            access?.Clear();
            entries?.Clear();
            statFinder.Clear();
        }
    }

    // 独立静态 helper（零 BasePlugin / UnityEngine 编译期强绑定），便于 Il2CppNativeRuntimeTests 直接单测 Harmony Finalizer 垫片
    public static class SceneLoadedShim
    {
        private static readonly HashSet<MethodInfo> _shimmedMethods = new HashSet<MethodInfo>();
        private static Action<string> _warnLog;

        public static bool InstallSceneLoadedUnstripShim(Action<string> infoLog, Action<string> warnLog)
        {
            return InstallSceneLoadedUnstripShim(null, infoLog, warnLog);
        }

        public static bool InstallSceneLoadedUnstripShim(Type sceneManagerTypeOverride, Action<string> infoLog, Action<string> warnLog)
        {
            try
            {
                var smType = sceneManagerTypeOverride
                    ?? FontFallback.FindType("UnityEngine.SceneManagement.SceneManager", "UnityEngine.CoreModule", "UnityEngine");
                if (smType == null) return false;

                const BindingFlags staticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
                var addMethod = smType.GetMethod("add_sceneLoaded", staticFlags);
                var prop = smType.GetProperty("sceneLoaded", staticFlags);
                var getMethod = smType.GetMethod("get_sceneLoaded", staticFlags) ?? (prop != null ? prop.GetGetMethod(true) : null);
                var setMethod = smType.GetMethod("set_sceneLoaded", staticFlags) ?? (prop != null ? prop.GetSetMethod(true) : null);
                if (addMethod == null || getMethod == null || setMethod == null)
                    return false;
                if (addMethod.GetParameters().Length != 1 || setMethod.GetParameters().Length != 1)
                    return false;

                if (warnLog != null) _warnLog = warnLog;
                lock (_shimmedMethods)
                {
                    if (_shimmedMethods.Contains(addMethod)) return true;
                    var finalizer = new HarmonyLib.HarmonyMethod(
                        typeof(SceneLoadedShim).GetMethod("SceneLoadedAddFinalizer", BindingFlags.Static | BindingFlags.NonPublic));
                    var harmony = new HarmonyLib.Harmony("UnityTools.SceneLoadedUnstripShim");
                    harmony.Patch(addMethod, finalizer: finalizer);
                    _shimmedMethods.Add(addMethod);
                }
                if (infoLog != null) infoLog("sceneLoaded unstrip shim installed on " + smType.FullName);
                return true;
            }
            catch (Exception error)
            {
                if (warnLog != null) warnLog("sceneLoaded unstrip shim install failed: " + (error.InnerException ?? error).Message);
                return false;
            }
        }

        private static Exception SceneLoadedAddFinalizer(Exception __exception, object __0, MethodBase __originalMethod)
        {
            if (!(__exception is NotSupportedException))
                return __exception;
            var smType = __originalMethod != null ? __originalMethod.DeclaringType : null;
            if (TryFallbackSetSceneLoaded(smType, __0, _warnLog))
                return null;
            return __exception;
        }

        public static bool TryFallbackSetSceneLoaded(Type sceneManagerType, object addedHandler, Action<string> warnLog)
        {
            if (sceneManagerType == null || FontFallback.IsUnityNull(addedHandler)) return false;
            try
            {
                const BindingFlags staticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
                var prop = sceneManagerType.GetProperty("sceneLoaded", staticFlags);
                var getMethod = sceneManagerType.GetMethod("get_sceneLoaded", staticFlags) ?? (prop != null ? prop.GetGetMethod(true) : null);
                var setMethod = sceneManagerType.GetMethod("set_sceneLoaded", staticFlags) ?? (prop != null ? prop.GetSetMethod(true) : null);
                if (getMethod == null || setMethod == null) return false;
                var setParams = setMethod.GetParameters();
                if (setParams.Length != 1) return false;
                var handlerType = setParams[0].ParameterType;
                if (!handlerType.IsInstanceOfType(addedHandler)) return false;

                var current = getMethod.Invoke(null, null);
                var combined = FontFallback.CombineSceneLoadedHandler(current, addedHandler, handlerType, warnLog);
                if (combined == null) return false;
                setMethod.Invoke(null, new[] { combined });
                return true;
            }
            catch (Exception error)
            {
                if (warnLog != null) warnLog("sceneLoaded fallback combine failed: " + (error.InnerException ?? error).Message);
                return false;
            }
        }
    }

    public sealed class BridgeDispatcher : MonoBehaviour
    {
        private static int _tickCount;

        public BridgeDispatcher(IntPtr handle) : base(handle) { }
        private void Update()
        {
            bool runInBg;
            if ((_tickCount++ & 63) == 0 && UnityToolsBridgeIl2Cpp.SessionActive && UnityCoreReflect.TryGetRunInBackground(out runInBg) && !runInBg)
                UnityCoreReflect.TrySetRunInBackground(true); // 游戏自己改回 false 时写回：失焦不暂停主线程（每 64 帧查一次）
            BridgeFramePump.PumpFrame(
                UnityToolsBridgeIl2Cpp.Queue,
                UnityToolsBridgeIl2Cpp.Protocol,
                UnityToolsBridgeIl2Cpp.Speed,
                UnityToolsBridgeIl2Cpp.Freeze,
                UnityToolsBridgeIl2Cpp.ApplySpeedAction,
                UnityToolsBridgeIl2Cpp.TickDemosaicAction);
        }
        private void OnApplicationQuit() { UnityToolsBridgeIl2Cpp.Stop(); }
    }
}
