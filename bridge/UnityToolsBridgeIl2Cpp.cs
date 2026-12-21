using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Reflection;
using BepInEx;
using BepInEx.Logging;
using BepInEx.Unity.IL2CPP;
using Il2CppInterop.Runtime.InteropTypes;
using SimpleJSON;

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
        private static readonly Func<float> GetTimeScale = () => UnityHostReflect.GetTimeScale(1f);
        private static readonly Func<float> GetFixedDelta = () => UnityCoreReflect.GetFixedDeltaTime(0.02f);
        private static readonly Action<float, float> WriteTime = (ts, fd) => { UnityHostReflect.TrySetTimeScale(ts); UnityCoreReflect.TrySetFixedDeltaTime(fd); };
        internal static readonly Action ApplySpeedAction = ApplySpeed;
        internal static readonly Action TickDemosaicAction = () => SafeRendererDemosaic.Tick(UnityHostReflect.GetRealtimeSinceStartup(0f));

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
            UnsafeInteropGuard.InitializeFromBepInEx(Paths.BepInExRootPath, Log.LogInfo, Log.LogWarning);
            NullableValue.NativeBoxedUnwrapper = Il2CppNativeRuntime.TryUnwrapBoxedNullable;
            SceneLoadedShim.InstallSceneLoadedUnstripShim(UnityHostReflect.SceneManagerType, Log.LogInfo, Log.LogWarning);
            FontFallback.EnqueueMainThread = action => Queue.Enqueue(action);
            FontFallback.Install(Log.LogInfo);
            SafeRendererDemosaic.Install(Log.LogInfo);
            var session = Environment.GetEnvironmentVariable("UNITYTOOLS_SESSION_ID");
            var token = Environment.GetEnvironmentVariable("UNITYTOOLS_TOKEN");
            if (String.IsNullOrEmpty(session) || String.IsNullOrEmpty(token))
            {
                TranslationState.ApplyStandaloneSuppressionIfConfigured(Paths.GameRootPath, Log.LogInfo, Log.LogWarning);
                if (SafeRendererDemosaic.IsActive || FontFallback.IsInstalled) AddComponent<BridgeDispatcher>();
                Log.LogInfo("anonGameTools control inactive: game not launched by anonGameTools");
                return;
            }
            AddComponent<BridgeDispatcher>();
            RuntimeIndex.EnsureSceneLifecycleHooks();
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
            protocol.OnFrameError = BridgeRouter.CreateRateLimitedErrorLogger(msg => Log.LogWarning(msg));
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
            FocusGuard.PatchGameHandlers(AppDomain.CurrentDomain.GetAssemblies(), UnityHostReflect.MonoBehaviourType, Log.LogWarning, Log.LogInfo);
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
                TryReadMember = access.TryNativeMemberReadForBridge,
                FindRenderers = () => FindLoadedIl2Cpp(UnityHostReflect.RendererType, project: false),
                FindGraphics = () => FindLoadedIl2Cpp(Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI"), project: false),
                FindCameras = () => FindLoadedIl2Cpp(UnityHostReflect.CameraType, project: false),
                FindMonoBehaviours = () => FindLoadedIl2Cpp(UnityHostReflect.MonoBehaviourType, gameOnly: true, project: false),
                GetCameraEffects = cam => {
                    var list = new List<object>();
                    var go = UnityHostReflect.GetGameObjectOf(cam);
                    if (go != null)
                        foreach (var mb in UnityHostReflect.GetGameObjectComponents(go, UnityHostReflect.MonoBehaviourType))
                            if (Il2CppObjectAccess.Alive(mb)) list.Add(mb);
                    return list;
                },
                SceneSummary = UnityHostReflect.BuildSceneSummary,
                CreateTransparentMaterial = UnityHostReflect.GetOrCreateTransparentMaterial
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
                NameOf = SafeNameOfIl2Cpp,
                ObjectIdentity = value => {
                    var native = value as Il2CppObjectBase;
                    return native != null && !native.WasCollected && native.Pointer != IntPtr.Zero
                        ? (object)native.Pointer.ToInt64()
                        : value;
                },
                FindMonoBehaviours = () => FindLoadedIl2Cpp(UnityHostReflect.MonoBehaviourType, gameOnly: true),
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
            var items = RuntimeIndex.Shared.ByType(textType);
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
                yield return items[i];
        }

        private static bool ReadIl2CppUiMetadata(object rawItem, out object component, out string objectName, out string parentName, out object parentKey)
        {
            component = null;
            objectName = "";
            parentName = "";
            parentKey = null;
            if (!Il2CppObjectAccess.Alive(rawItem)) return false;
            object comp;
            object go;
            try
            {
                comp = UnityHostReflect.TryAsComponent(rawItem);
                if (comp == null || !Il2CppObjectAccess.Alive(comp)) return false;
                go = UnityHostReflect.GetComponentGameObject(comp);
                if (go == null || !Il2CppObjectAccess.Alive(go)) return false;
                if (!UnityHostReflect.IsGameObjectActiveInHierarchy(go) || !UnityHostReflect.IsGameObjectInLoadedScene(go)) return false;
                objectName = UnityHostReflect.GetObjectName(go) ?? "";
            }
            catch { return false; }
            component = comp;
            try
            {
                var tr = UnityHostReflect.GetComponentTransform(comp);
                var parent = tr != null ? UnityHostReflect.GetTransformParent(tr) : null;
                if (parent != null && Il2CppObjectAccess.Alive(parent))
                {
                    parentName = UnityHostReflect.GetObjectName(parent) ?? "";
                    var parentNative = parent as Il2CppObjectBase;
                    if (parentNative != null && !parentNative.WasCollected && parentNative.Pointer != IntPtr.Zero)
                        parentKey = parentNative.Pointer.ToInt64();
                }
            }
            catch { }
            return true;
        }

        private static string ReadIl2CppUiText(object compObj, Type textType, string nativeFieldName, PropertyInfo fallbackProp)
        {
            var native = compObj as Il2CppObjectBase;
            if (native == null || native.WasCollected) return null;
            string text = null;
            bool readNative = false;
            var ptr = native.Pointer;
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
                var getter = fallbackProp.GetGetMethod(true);
                if (getter != null && UnsafeInteropGuard.IsSafe(getter))
                {
                    try
                    {
                        var projected = access.ProjectForBridge(native);
                        if (projected != null && textType.IsInstanceOfType(projected))
                            text = fallbackProp.GetValue(projected, null) as string;
                    }
                    catch { }
                }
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
                FindMonoBehaviours = () => FindLoadedIl2Cpp(UnityHostReflect.MonoBehaviourType),
                FindObjectsByTag = tag => {
                    var list = new List<object>();
                    var found = UnityHostReflect.FindGameObjectsWithTag(tag);
                    for (int i = 0; i < found.Length; ++i)
                    {
                        var go = found[i];
                        if (Il2CppObjectAccess.Alive(go) && UnityHostReflect.IsGameObjectInLoadedScene(go)) list.Add(go);
                    }
                    return list;
                },
                GetComponents = (goObj, compType, includeChildren) => {
                    var list = new List<object>();
                    if (goObj == null || compType == null || !Il2CppObjectAccess.Alive(goObj)) return list;
                    var comps = includeChildren
                        ? UnityHostReflect.GetGameObjectComponentsInChildren(goObj, compType, true)
                        : UnityHostReflect.GetGameObjectComponents(goObj, compType);
                    for (int i = 0; i < comps.Length; ++i)
                        if (Il2CppObjectAccess.Alive(comps[i])) list.Add(access.ProjectForBridge(comps[i]));
                    return list;
                },
                GetAllComponents = goObj => {
                    var list = new List<object>();
                    if (goObj == null || !Il2CppObjectAccess.Alive(goObj)) return list;
                    var comps = UnityHostReflect.GetGameObjectComponents(goObj, UnityHostReflect.ComponentType);
                    for (int i = 0; i < comps.Length; ++i)
                        if (Il2CppObjectAccess.Alive(comps[i])) list.Add(access.ProjectForBridge(comps[i]));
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
                SceneSummary = UnityHostReflect.BuildSceneSummary,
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
                TryReadMember = access.TryNativeMemberReadForBridge,
                NameOf = SafeNameOfIl2Cpp,
                FindMonoBehaviours = () => FindLoadedIl2Cpp(UnityHostReflect.MonoBehaviourType, gameOnly: true),
                FindScriptableObjects = FindLoadedScriptableObjectsIl2Cpp,
                FindTextAssets = FindLoadedTextAssetsIl2Cpp,
                FindStaticTypes = FindReadyStaticTypesIl2Cpp,
                TryReadDictionary = access.TryReadDictionaryForBridge,
                TryReadList = access.TryReadListForBridge,
                Entries = entries,
                SceneSummary = UnityHostReflect.BuildSceneSummary
            };
        }

        private static string SafeNameOfIl2Cpp(object value)
        {
            if (value == null) return null;
            try
            {
                if (UnityHostReflect.IsUnityObject(value))
                    return UnityHostReflect.GetObjectName(value);
                var t = value as Type;
                return t != null ? t.Name : null;
            }
            catch { return null; }
        }

        private static IEnumerable<object> FindLoadedTextAssetsIl2Cpp()
        {
            List<object> items;
            try { items = RuntimeIndex.Shared.TextAssets(); }
            catch { yield break; }
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
            {
                object ta = null;
                try
                {
                    var item = items[i];
                    if (!Il2CppObjectAccess.Alive(item)) continue;
                    ta = UnityHostReflect.TryAsTextAsset(item);
                }
                catch { ta = null; }
                if (ta != null) yield return ta;
            }
        }

        private static IEnumerable<object> FindLoadedGameObjectsIl2Cpp()
        {
            List<object> items;
            try { items = RuntimeIndex.Shared.GameObjects(); }
            catch { yield break; }
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
            {
                object go = null;
                try
                {
                    var item = items[i];
                    if (!Il2CppObjectAccess.Alive(item)) continue;
                    var cand = UnityHostReflect.TryAsGameObject(item);
                    if (cand != null && UnityHostReflect.IsGameObjectInLoadedScene(cand)) go = cand;
                }
                catch { go = null; }
                if (go != null) yield return go;
            }
        }

        private static IEnumerable<object> FindLoadedScriptableObjectsIl2Cpp()
        {
            List<object> items;
            try { items = RuntimeIndex.Shared.ScriptableObjects(); }
            catch { yield break; }
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
            {
                object projected = null;
                try
                {
                    var item = items[i];
                    var native = item as Il2CppObjectBase;
                    if (!Il2CppObjectAccess.Alive(item) || native == null || !Il2CppNativeRuntime.IsGameObject(native)) continue;
                    projected = access.ProjectForBridge(item);
                }
                catch { projected = null; }
                if (projected != null) yield return projected;
            }
        }

        private static IEnumerable<object> FindLoadedIl2Cpp(Type type, bool gameOnly = false, bool project = true)
        {
            if (type == null) yield break;
            List<object> items;
            try { items = RuntimeIndex.Shared.ByType(type); }
            catch { yield break; }
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
            {
                object found = null;
                try
                {
                    var item = items[i];
                    if (!Il2CppObjectAccess.Alive(item)) continue;
                    if (gameOnly)
                    {
                        var native = item as Il2CppObjectBase;
                        if (native == null || !Il2CppNativeRuntime.IsGameObject(native)) continue;
                    }
                    var comp = UnityHostReflect.TryAsComponent(item);
                    if (comp == null || !UnityHostReflect.IsObjectInLoadedScene(comp)) continue;
                    found = project ? access.ProjectForBridge(comp) : comp;
                }
                catch { found = null; }
                if (found != null) yield return found;
            }
        }

        private static JSONNode Route(string path, JSONNode args)
        {
            if (path == "/capabilities")
            {
                var providers = entries.ProviderRows();
                var consoles = entries.DiscoverConsoles(AppDomain.CurrentDomain.GetAssemblies());
                return BridgeRouter.BuildCapabilities(new CapabilitiesInput
                {
                    Runtime = "il2cpp",
                    Pid = System.Diagnostics.Process.GetCurrentProcess().Id,
                    BridgeVersion = "1.0.0",
                    ProtocolVersion = "1",
                    PlayDataProviders = providers,
                    GameConsoles = consoles,
                    TranslationControlAvailable = TranslationSuppressor.EnsurePatched(),
                    TranslationControlReason = TranslationSuppressor.ControlReason,
                    DemosaicActionsAvailable = DemosaicBridge.ActionsAvailable,
                    DemosaicActionsReason = DemosaicBridge.ActionsReason,
                    IncludeCodeInspector = false
                });
            }
            if (path == "/objects/release" && args["all"].AsBool) { entries.Clear(); statFinder.Clear(); RuntimeIndex.Shared.Clear(); }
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
            RuntimeIndex.Shared.Clear();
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
                if (getMethod == null || setMethod == null || !UnsafeInteropGuard.IsSafe(getMethod) || !UnsafeInteropGuard.IsSafe(setMethod)) return false;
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

    public sealed class BridgeDispatcher : UnityEngine.MonoBehaviour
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
