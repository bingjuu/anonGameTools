// UnityToolsBridge — BepInEx 5 Mono runtime bridge for the anonGameTools Game Console.
// The network transport only authenticates and schedules requests. Every Unity
// object access is performed by the main-thread frame pump and returned as a JSON snapshot.
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using UnityEngine;
using BepInEx;
using BepInEx.Logging;
using SimpleJSON;

namespace UnityTools
{
    [BepInPlugin("unitytools.bridge", "UnityToolsBridge", "1.0.0")]
    [BepInDependency("gravydevsupreme.xunity.autotranslator", BepInDependency.DependencyFlags.SoftDependency)] // XUAT 先加载：开关补丁在首个翻译任务前就位
    public sealed class UnityToolsBridge : BaseUnityPlugin
    {
        private static HttpListenerHost _host;
        private static readonly ConcurrentQueue<Action> _mainQueue = new ConcurrentQueue<Action>();
        private static ManualLogSource _log;
        private static ObjectAccess _objectAccess;
        private static GameEntries _entries;
        private static BridgeProtocol _protocol;
        private static string _sessionId;
        private static string _token;
        private static string _handshakePath;
        private static bool _quittingHooked;
        private static int _quittingRan;
        private static readonly GameSpeed _speed = new GameSpeed();
        private static readonly ValueFreeze _valueFreeze = new ValueFreeze();
        private static readonly NoclipController _noclip = new NoclipController();
        private static readonly TeleportController _teleport = new TeleportController();
        private static MosaicHost _mosaicHost;
        private static readonly StatFinder _statFinder = new StatFinder();
        private static StatHost _statHost;
        private static WorldHost _worldHost;
        private static ProgressionHost _progressionHost;
        private static CommonRouteDeps _commonRoutes;
        private static readonly CodeInspector _codeInspector = new CodeInspector();
        private static readonly Func<float> _getTimeScale = () => Time.timeScale;
        private static readonly Func<float> _getFixedDelta = () => UnityCoreReflect.GetFixedDeltaTime(0.02f);
        private static readonly Action<float, float> _writeTime = (ts, fd) => { Time.timeScale = ts; UnityCoreReflect.TrySetFixedDeltaTime(fd); };
        private static readonly Action _applySpeedAction = ApplySpeed;
        private static readonly Action _tickDemosaicAction = () => SafeRendererDemosaic.Tick(Time.realtimeSinceStartup);

        private int _tickCount;

        // Ruling 25：4ms 帧预算排空主线程请求队列、每帧重新套用变速并执行激活的数值冻结
        private void Update()
        {
            bool runInBg;
            if ((_tickCount++ & 63) == 0 && _host != null && UnityCoreReflect.TryGetRunInBackground(out runInBg) && !runInBg)
                UnityCoreReflect.TrySetRunInBackground(true); // 游戏自己改回 false 时写回：失焦不暂停主线程（每 64 帧查一次）
            BridgeFramePump.PumpFrame(_mainQueue, _protocol, _speed, _valueFreeze, _applySpeedAction, _tickDemosaicAction);
        }

        private static void ApplySpeed()
        {
            BridgeFramePump.ApplySpeed(_speed, _getTimeScale, _writeTime);
        }

        private static JSONNode SpeedNode(JSONNode args)
        {
            return BridgeRouter.SpeedNode(_speed, args, _getTimeScale, _getFixedDelta, _writeTime);
        }

        private void Awake()
        {
            _log = Logger;
            if (TranslationState.HasXuat())
            {
                FontFallback.ShouldAttach = () => TranslationState.HasXuat() && (TranslationGate.IsOpen || TranslationSuppressor.AllowCachedApply);
                FontFallback.Install(_log.LogInfo);
            }
            SafeRendererDemosaic.Install(_log.LogInfo);
            if (_objectAccess == null)
            {
                _objectAccess = new ObjectAccess();
                _objectAccess.IsAlive = MonoBridgeHosts.IsAlive;
                _objectAccess.SceneGraph = (target, result, offset) => MonoBridgeHosts.SceneGraph(_objectAccess, target, result, offset);
                _objectAccess.NameOf = value => value is UnityEngine.Object ? ((UnityEngine.Object)value).name : null;
            }
            if (_entries == null)
            {
                _entries = new GameEntries();
                _entries.IsAlive = value => MonoBridgeHosts.IsAlive(value) && (!(value is Component) || ((Component)value).gameObject != null && ((Component)value).gameObject.scene.isLoaded);
                _entries.ResolveObject = id => _objectAccess.ResolveForBridge(id);
                _entries.RegisterObject = _objectAccess.Register;
                _entries.CaptureOutput = BepInExLogCapture.CaptureOutput;
                _objectAccess.ObjectObserved = _entries.RegisterProvider;
            }
            if (_host == null)
            {
                _sessionId = Environment.GetEnvironmentVariable("UNITYTOOLS_SESSION_ID");
                _token = Environment.GetEnvironmentVariable("UNITYTOOLS_TOKEN");
                _handshakePath = Environment.GetEnvironmentVariable("UNITYTOOLS_HANDSHAKE");
                if (String.IsNullOrEmpty(_sessionId) || String.IsNullOrEmpty(_token) || String.IsNullOrEmpty(_handshakePath))
                {
                    TranslationState.ApplyStandaloneSuppressionIfConfigured(Paths.GameRootPath, _log.LogInfo, _log.LogWarning);
                    _log.LogInfo("anonGameTools control inactive: game was not launched by anonGameTools");
                    return;
                }
                int requestedPort;
                if (!Int32.TryParse(Environment.GetEnvironmentVariable("UNITYTOOLS_PORT"), out requestedPort)) requestedPort = 0;
                _commonRoutes = new CommonRouteDeps
                {
                    Entries = _entries,
                    SpeedNode = SpeedNode,
                    ResolveHookTarget = _objectAccess.HookTarget
                };
                var host = new HttpListenerHost(HandleRequest, requestedPort);
                host.Start();
                _host = host;
                _objectAccess.Clear();
                _entries.Clear();
                _protocol = new BridgeProtocol(_sessionId, _token, ProcessId(), "mono",
                    action => _mainQueue.Enqueue(action), Route);
                _protocol.FrameRoute = FrameRoute;
                _protocol.OnSessionClosed = () => {
                    try { SpeedNode(new JSONObject { ["multiplier"] = 1f }); } catch { }
                    try { _valueFreeze.ClearAll(); } catch { }
                    try { _noclip.ClearAll(_worldHost); } catch { }
                    try { _teleport.ClearAll(); } catch { }
                    try { _codeInspector.Dispose(); } catch { }
                };
                BridgeRouter.WriteHandshakeFile(_handshakePath, _sessionId, ProcessId(), "mono", _host.Port, "1",
                    msg => _log?.LogWarning(msg));
                UnityCoreReflect.TrySetRunInBackground(true);
                FocusGuard.PatchGameHandlers(AppDomain.CurrentDomain.GetAssemblies(), typeof(MonoBehaviour), _log.LogWarning, _log.LogInfo);
                System.Threading.Interlocked.Exchange(ref _quittingRan, 0);
                if (!_quittingHooked)
                {
                    _quittingHooked = true;
                    UnityCoreReflect.TryHookApplicationQuitting(OnQuitting);
                }
                _log.LogInfo("[diag] session bridge started on loopback port " + _host.Port);
                TranslationSuppressor.Log = _log.LogWarning;
                TranslationSuppressor.EnsurePatched();
                _log.LogInfo("translation.control: " + TranslationSuppressor.ControlReason);
                DemosaicBridge.Log = _log.LogWarning;
                DemosaicBridge.CaptureOutput = BepInExLogCapture.CaptureOutput;
                DemosaicBridge.FindConfig = guid => {
                    if (String.Equals(guid, SafeRendererDemosaic.PluginGuid, StringComparison.OrdinalIgnoreCase))
                        return SafeRendererDemosaic.Config;
                    PluginInfo info;
                    return BepInEx.Bootstrap.Chainloader.PluginInfos.TryGetValue(guid, out info) && info.Instance != null ? info.Instance.Config : null;
                };
                _mosaicHost = MonoBridgeHosts.BuildMosaicHost(_objectAccess);
                _commonRoutes.MosaicHost = _mosaicHost;
                _statHost = MonoBridgeHosts.BuildStatHost(_objectAccess);
                _statFinder.Clear();
                _valueFreeze.IsAlive = MonoBridgeHosts.IsAlive;
                _valueFreeze.SameObject = (a, b) => ReferenceEquals(a, b);
                _valueFreeze.ClearAll();
                _noclip.ClearAll(_worldHost);
                _teleport.ClearAll();
                _worldHost = MonoBridgeHosts.BuildWorldHost(_objectAccess, _valueFreeze, _noclip, _teleport);
                _commonRoutes.WorldHost = _worldHost;
                _progressionHost = MonoBridgeHosts.BuildProgressionHost(_objectAccess, _entries);
            }
            else
            {
                _log.LogWarning("[diag] bridge component re-instantiated; static session host retained");
            }
        }

        private static int ProcessId()
        {
            return System.Diagnostics.Process.GetCurrentProcess().Id;
        }

        private void OnApplicationQuit()
        {
            OnQuitting();
        }

        private static void OnQuitting()
        {
            if (System.Threading.Interlocked.Exchange(ref _quittingRan, 1) != 0) return;
            BridgeRouter.RemoveHandshakeFile(_handshakePath);
            try { _protocol?.Close(); } catch { }
            try { _host?.Stop(); } catch { }
            try { _codeInspector.Dispose(); } catch { }
            _objectAccess?.Clear();
            _entries?.Clear();
            _statFinder.Clear();
        }

        private static string HandleRequest(string method, string path, string body, IDictionary<string, string> headers)
        {
            var protocol = _protocol;
            if (protocol == null) return ErrorEnvelope("", "not-executed", "bridge-not-ready");
            return protocol.Handle(method, path, body, headers);
        }

        private static JSONNode Route(string path, JSONNode args)
        {
            if (path == "/capabilities") return CapabilitiesNode();
            if (path == "/objects/find") return FindObjectsNode(args);
            if (path == "/objects/release")
            {
                if (args["all"].AsBool) { _entries.Clear(); _statFinder.Clear(); }
                return _objectAccess.ExecuteNode("release", args);
            }
            if (path == "/objects/inspect" || path == "/objects/read"
                || path == "/objects/write" || path == "/objects/invoke")
                return _objectAccess.ExecuteNode(path.Substring("/objects/".Length), args);
            if (path == "/code/inspect") return _codeInspector.Inspect(args);
            return BridgeRouter.DispatchCommonRoute(path, args, _commonRoutes) ?? BridgeRouter.Unavailable("not-found");
        }

        private static JSONNode CapabilitiesNode()
        {
            foreach (var component in UnityCoreReflect.FindObjectsOfTypeAll<MonoBehaviour>())
            {
                if (component != null && component.gameObject != null && component.gameObject.scene.isLoaded)
                    _entries.RegisterProvider(component, null);
            }
            var providers = _entries.ProviderRows();
            var consoles = _entries.DiscoverConsoles(AppDomain.CurrentDomain.GetAssemblies());
            var result = new JSONObject();
            result["runtime"] = "mono";
            result["pid"] = ProcessId();
            result["bridgeVersion"] = "1.0.0";
            result["protocolVersion"] = "1";
            result["port"] = _host == null ? 0 : _host.Port;
            result["objects"] = BridgeRouter.Capability("available", "UnityEngine reflection/object bridge");
            result["types.search"] = BridgeRouter.Capability("available", "loaded game assembly metadata only; no getters executed");
            result["members.read"] = BridgeRouter.Capability("available", "Mono reflection");
            result["members.write"] = BridgeRouter.Capability("available", "Mono reflection with read-back");
            result["methods.invoke"] = BridgeRouter.Capability("available", "inspected non-generic non-ref/out methods");
            result["playDataProviders"] = providers;
            result["gameConsoles"] = consoles;
            result["playData"] = BridgeRouter.Capability(providers.Count > 0 ? "available" : "unavailable", "explicit GetCurrentPlayData provider selection; snapshot only");
            result["gameConsole"] = BridgeRouter.Capability(consoles.Count > 0 ? "available" : "unavailable", "identified IngameDebugConsole / Quantum Console API only; output is logs captured during the call; submission is not verification");
            result["translation.control"] = BridgeRouter.Capability(TranslationSuppressor.EnsurePatched() ? "available" : "unavailable", TranslationSuppressor.ControlReason);
            result["mosaic"] = BridgeRouter.Capability("available", "read-only name match on renderer/UI graphic materials and camera effects");
            result["demosaic.actions"] = BridgeRouter.Capability(DemosaicBridge.ActionsAvailable ? "available" : "unavailable", DemosaicBridge.ActionsReason);
            result["timeScale"] = BridgeRouter.Capability("available", "game speed multiplier re-applied every frame; game pause preserved");
            result["values.search"] = BridgeRouter.Capability("available", "read-only field scan of live MonoBehaviours, ScriptableObjects and game statics, up to two levels deep; no getters");
            result["methods.hook"] = BridgeRouter.Capability("available", "Harmony skip prefix and constant return value on inspected game methods; inlined callers may bypass it; cleared on session close");
            result["cheats"] = BridgeRouter.Capability("available", "player/world inspection, value freeze, noclip, safe teleport, and constant-return-value method hooks; cleared on session close");
            result["progression"] = BridgeRouter.Capability("available", "read-only progression/story/achievement/condition state, ScriptableObject and TextAsset inspection");
            result["code"] = BridgeRouter.Capability("available", "Mono.Cecil in-memory cross-reference and compact pseudo-IL reader; no disk locks");
            return result;
        }

        private static JSONNode FindObjectsNode(JSONNode args)
        {
            JSONNode last = null;
            foreach (var frame in MonoBridgeHosts.FindObjectsFrames(_objectAccess, args)) last = frame;
            return last ?? BridgeRouter.Unavailable("no-runtime-target-found");
        }

        private static IEnumerable<JSONNode> FrameRoute(string path, JSONNode args)
        {
            if (path == "/objects/find") return MonoBridgeHosts.FindObjectsFrames(_objectAccess, args);
            if (path == "/objects/inspect") return _objectAccess.ExecuteFrames("inspect", args);
            if (path == "/mosaic/candidates") return MonoBridgeHosts.MosaicFrames(_objectAccess);
            if (path == "/values/search") return _objectAccess.SearchValues(args, MonoBridgeHosts.ValueRoots());
            return BridgeRouter.DispatchCommonFrameRoute(path, args, _mosaicHost, _statFinder, _statHost, _worldHost, _progressionHost)
                ?? BridgeRouter.SingleFrame(BridgeRouter.Unavailable("not-frame-capable"));
        }

        private static string ErrorEnvelope(string requestId, string state, string reason)
        {
            var result = new JSONObject();
            result["sessionId"] = _sessionId ?? "";
            result["pid"] = ProcessId();
            result["requestId"] = requestId ?? "";
            result["state"] = state;
            result["error"] = reason;
            return result.ToString();
        }
    }
}
