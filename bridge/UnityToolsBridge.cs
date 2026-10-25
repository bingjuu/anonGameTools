// UnityToolsBridge — BepInEx 5 Mono runtime bridge for the anonGameTools Game Console.
// The network transport only authenticates and schedules requests. Every Unity
// object access is performed by the SynchronizationContext captured on Unity's
// main thread and returned as a JSON snapshot.
using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Reflection;
using System.Text;
using System.Threading;
using UnityEngine;
using BepInEx;
using BepInEx.Logging;
using SimpleJSON;

namespace UnityTools
{
    [BepInPlugin("unitytools.bridge", "UnityToolsBridge", "1.0.0")]
    [BepInDependency("gravydevsupreme.xunity.autotranslator", BepInDependency.DependencyFlags.SoftDependency)] // XUAT 先加载：开关补丁在首个翻译任务前就位
    public class UnityToolsBridge : BaseUnityPlugin
    {
        private static HttpListenerHost _host;
        private static SynchronizationContext _mainCtx;
        private static ManualLogSource _log;
        private static ObjectAccess _objectAccess;
        private static GameEntries _entries;
        private static BridgeProtocol _protocol;
        private static string _sessionId;
        private static string _token;
        private static string _handshakePath;
        private static bool _quittingHooked;
        private static readonly GameSpeed _speed = new GameSpeed();

        // Ruling 25：每帧重新套用变速（游戏自己改 timeScale 时以它为新基准）
        private void Update()
        {
            if (_speed.Active) ApplySpeed();
            if (_host != null && !Application.runInBackground) Application.runInBackground = true; // 游戏自己改回 false 时写回：失焦不暂停主线程
        }

        private static void ApplySpeed()
        {
            var frame = _speed.Tick(Time.timeScale);
            if (frame == null) return;
            Time.timeScale = frame.Value.timeScale;
            Time.fixedDeltaTime = frame.Value.fixedDelta;
        }

        private static JSONNode SpeedNode(JSONNode args)
        {
            if (args["multiplier"] != null)
            {
                _speed.Set(args["multiplier"].AsFloat, Time.timeScale, Time.fixedDeltaTime);
                ApplySpeed();
            }
            return _speed.ToJson(Time.timeScale);
        }

        private void Awake()
        {
            _log = Logger;
            _mainCtx = SynchronizationContext.Current;
            if (_objectAccess == null)
            {
                _objectAccess = new ObjectAccess();
                _objectAccess.IsAlive = IsAlive;
                _objectAccess.SceneGraph = SceneGraph;
                _objectAccess.NameOf = value => value is UnityEngine.Object ? ((UnityEngine.Object)value).name : null;
            }
            if (_entries == null)
            {
                _entries = new GameEntries();
                _entries.IsAlive = value => IsAlive(value) && (!(value is Component) || ((Component)value).gameObject != null && ((Component)value).gameObject.scene.isLoaded);
                _entries.ResolveObject = id => _objectAccess.ResolveForBridge(id);
                _entries.RegisterObject = _objectAccess.Register;
                _entries.CaptureOutput = CaptureOutput;
                _objectAccess.ObjectObserved = _entries.RegisterProvider;
            }
            if (_host == null)
            {
                _sessionId = Environment.GetEnvironmentVariable("UNITYTOOLS_SESSION_ID");
                _token = Environment.GetEnvironmentVariable("UNITYTOOLS_TOKEN");
                _handshakePath = Environment.GetEnvironmentVariable("UNITYTOOLS_HANDSHAKE");
                if (String.IsNullOrEmpty(_sessionId) || String.IsNullOrEmpty(_token) || String.IsNullOrEmpty(_handshakePath))
                {
                    _log.LogInfo("anonGameTools control inactive: game was not launched by anonGameTools");
                    return;
                }
                int requestedPort;
                if (!Int32.TryParse(Environment.GetEnvironmentVariable("UNITYTOOLS_PORT"), out requestedPort)) requestedPort = 0;
                var host = new HttpListenerHost(HandleRequest, requestedPort);
                host.Start();
                _host = host;
                _objectAccess.Clear();
                _entries.Clear();
                _protocol = new BridgeProtocol(_sessionId, _token, ProcessId(), "mono",
                    action => {
                        var context = _mainCtx;
                        if (context == null) throw new InvalidOperationException("no-main-context");
                        context.Post(_ => action(), null);
                    }, Route);
                _protocol.FrameRoute = FrameRoute;
                _protocol.OnSessionClosed = () => SpeedNode(new JSONObject { ["multiplier"] = 1f });
                WriteHandshake();
                // 失焦时 Unity 按 runInBackground=false 暂停 player loop，排队的桥接请求会一直等到超时
                Application.runInBackground = true;
                FocusGuard.PatchGameHandlers(AppDomain.CurrentDomain.GetAssemblies(), typeof(MonoBehaviour), _log.LogWarning);
                if (!_quittingHooked)
                {
                    _quittingHooked = true;
                    Application.quitting += OnQuitting;
                }
                _log.LogWarning("[diag] session bridge started on loopback port " + _host.Port);
                TranslationSuppressor.Log = _log.LogWarning;
                TranslationSuppressor.EnsurePatched(); // 启动即装开关补丁：默认关闭启动时首个翻译任务前就挡住
                _log.LogInfo("translation.control: " + TranslationSuppressor.ControlReason);
                DemosaicBridge.Log = _log.LogWarning;
                DemosaicBridge.CaptureOutput = CaptureOutput;
                DemosaicBridge.FindConfig = guid => { // BepInEx 5：已加载插件按 GUID 在 Chainloader.PluginInfos
                    PluginInfo info;
                    return BepInEx.Bootstrap.Chainloader.PluginInfos.TryGetValue(guid, out info) && info.Instance != null ? info.Instance.Config : null;
                };
            }
            else
            {
                _log.LogWarning("[diag] bridge component re-instantiated; static session host retained");
            }
        }

        // Ruling 31：命令调用期间临时挂 BepInEx 日志监听（Unity Debug.Log 也经 BepInEx 转发），返回期间的日志行
        private sealed class CaptureListener : ILogListener
        {
            public readonly List<string> Lines = new List<string>();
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

        private static int ProcessId()
        {
            return System.Diagnostics.Process.GetCurrentProcess().Id;
        }

        private static void OnQuitting()
        {
            try { _protocol?.Close(); } catch { }
            try { _host?.Stop(); } catch { }
            _objectAccess?.Clear();
            _entries?.Clear();
            RemoveHandshake();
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
            if (path == "/playdata") return _entries.ReadPlayData(args);
            if (path == "/cmd") return _entries.SendCommand(args);
            if (path == "/objects/find") return FindObjectsNode(args);
            if (path == "/objects/release") {
                if (args["all"].AsBool) _entries.Clear();
                return _objectAccess.ExecuteNode("release", args);
            }
            if (path == "/objects/inspect" || path == "/objects/read"
                || path == "/objects/write" || path == "/objects/invoke")
                return _objectAccess.ExecuteNode(path.Substring("/objects/".Length), args);
            if (path == "/types/search") return TypeSearch.Search(args);
            if (path == "/translation/state") return TranslationState.Read();
            if (path == "/translation/set") return TranslationState.Set(args);
            if (path == "/time/scale") return SpeedNode(args);
            if (path == "/hooks/set") return MethodHooks.Set(args, _objectAccess.HookTarget);
            if (path == "/hooks") return MethodHooks.List();
            if (path == "/hooks/clear") return MethodHooks.Clear();
            if (path == "/demosaic/config") return DemosaicBridge.Config(args);
            if (path == "/demosaic/action") return DemosaicBridge.Action(args);
            return Unavailable("not-found");
        }

        private static JSONNode CapabilitiesNode()
        {
            foreach (var component in Resources.FindObjectsOfTypeAll<MonoBehaviour>())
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
            result["objects"] = Capability("available", "UnityEngine reflection/object bridge");
            result["types.search"] = Capability("available", "loaded game assembly metadata only; no getters executed");
            result["members.read"] = Capability("available", "Mono reflection");
            result["members.write"] = Capability("available", "Mono reflection with read-back");
            result["methods.invoke"] = Capability("available", "inspected non-generic non-ref/out methods");
            result["playDataProviders"] = providers;
            result["gameConsoles"] = consoles;
            result["playData"] = Capability(providers.Count > 0 ? "available" : "unavailable", "explicit GetCurrentPlayData provider selection; snapshot only");
            result["gameConsole"] = Capability(consoles.Count > 0 ? "available" : "unavailable", "identified IngameDebugConsole / Quantum Console API only; output is logs captured during the call; submission is not verification");
            result["translation.control"] = Capability(TranslationSuppressor.EnsurePatched() ? "available" : "unavailable", TranslationSuppressor.ControlReason);
            result["mosaic"] = Capability("available", "read-only name match on renderer/UI graphic materials and camera effects");
            result["demosaic.actions"] = Capability(DemosaicBridge.ActionsAvailable ? "available" : "unavailable", DemosaicBridge.ActionsReason);
            result["timeScale"] = Capability("available", "game speed multiplier re-applied every frame; game pause preserved");
            result["values.search"] = Capability("available", "read-only field scan of live MonoBehaviours, ScriptableObjects and game statics, one level deep; no getters");
            result["methods.hook"] = Capability("available", "Harmony skip prefix on inspected game methods; inlined callers may bypass it; cleared on session close");
            return result;
        }

        private static JSONObject Capability(string status, string reason)
        {
            var value = new JSONObject();
            value["status"] = status;
            value["reason"] = reason;
            return value;
        }

        private static JSONNode FindObjectsNode(JSONNode args)
        {
            JSONNode last = null;
            foreach (var frame in FindObjectsFrames(args)) last = frame;
            return last ?? Unavailable("no-runtime-target-found");
        }

        private static IEnumerable<JSONNode> FrameRoute(string path, JSONNode args)
        {
            if (path == "/objects/find") return FindObjectsFrames(args);
            if (path == "/objects/inspect") return _objectAccess.ExecuteFrames("inspect", args);
            if (path == "/mosaic/candidates") return MosaicFrames();
            if (path == "/values/search") return _objectAccess.SearchValues(args, ValueRoots());
            return SingleFrame(Unavailable("not-frame-capable"));
        }

        // 数值搜索的根：场景中的 MonoBehaviour、已加载的 ScriptableObject、游戏类型的静态字段（惰性枚举，扫描按帧切片）
        private static IEnumerable<object> ValueRoots()
        {
            foreach (var item in Resources.FindObjectsOfTypeAll<MonoBehaviour>())
                if (item != null && item.gameObject.scene.isLoaded) yield return item;
            foreach (var item in Resources.FindObjectsOfTypeAll<ScriptableObject>())
                if (item != null) yield return item;
            foreach (var type in ValueSearch.StaticRoots()) yield return type;
        }

        // 只读列出疑似马赛克：渲染器/UI 图形按物体、材质、着色器名匹配，相机上的脚本按类型名匹配；每 32 个对象让出一帧
        private static IEnumerable<JSONNode> MosaicFrames()
        {
            var candidates = new JSONArray();
            var unsupported = new JSONArray();
            var graphic = Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI");
            var items = new List<UnityEngine.Object>(Resources.FindObjectsOfTypeAll<Renderer>());
            if (graphic != null) items.AddRange(Resources.FindObjectsOfTypeAll(graphic));
            items.AddRange(Resources.FindObjectsOfTypeAll<Camera>());
            var graphicMaterial = graphic == null ? null : graphic.GetProperty("material");
            for (var i = 0; i < items.Count; ++i)
            {
                if (i > 0 && i % 32 == 0) yield return MosaicResult(candidates, unsupported);
                try { ScanMosaic(items[i] as Component, graphicMaterial, candidates); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = items[i] == null ? "" : items[i].GetType().FullName, ["reason"] = error.Message }); }
            }
            yield return MosaicResult(candidates, unsupported);
        }

        private static void ScanMosaic(Component component, PropertyInfo graphicMaterial, JSONArray candidates)
        {
            if (component == null || component.gameObject == null || !component.gameObject.scene.isLoaded) return;
            if (component is Camera)
            {
                foreach (var effect in component.GetComponents<MonoBehaviour>())
                    if (effect != null && MosaicNames.Matches(effect.GetType().Name)) candidates.Add(MosaicRow(effect, "camera-effect", null, 0));
                return;
            }
            var renderer = component as Renderer;
            var materials = renderer != null ? renderer.sharedMaterials : new[] { graphicMaterial.GetValue(component, null) as Material };
            Material first = null, matched = null;
            foreach (var material in materials)
            {
                if (material == null) continue;
                if (first == null) first = material;
                if (matched == null && (MosaicNames.Matches(material.name) || material.shader != null && MosaicNames.Matches(material.shader.name))) matched = material;
            }
            if (matched == null && !MosaicNames.Matches(component.gameObject.name)) return;
            candidates.Add(MosaicRow(component, renderer != null ? "renderer" : "graphic", matched ?? first, materials.Length));
        }

        private static JSONObject MosaicRow(Component component, string kind, Material material, int materialCount)
        {
            var row = new JSONObject();
            row["objectId"] = _objectAccess.Register(component);
            row["type"] = component.GetType().AssemblyQualifiedName;
            row["name"] = component.gameObject.name;
            row["path"] = Hierarchy(component.gameObject);
            row["scene"] = component.gameObject.scene.path;
            row["material"] = material == null ? "" : material.name;
            row["shader"] = material == null || material.shader == null ? "" : material.shader.name;
            row["materialCount"] = materialCount;
            row["kind"] = kind;
            return row;
        }

        private static JSONNode MosaicResult(JSONArray candidates, JSONArray unsupported)
        {
            var result = new JSONObject();
            result["candidates"] = candidates;
            result["total"] = candidates.Count;
            result["unsupported"] = unsupported;
            return result;
        }

        private static IEnumerable<JSONNode> SingleFrame(JSONNode value)
        {
            yield return value;
        }

        private static IEnumerable<JSONNode> FindObjectsFrames(JSONNode args)
        {
            var query = args["type"].Value;
            var name = args["name"].Value;
            var candidates = new JSONArray();
            var unsupported = new JSONArray();
            var scanned = 0;

            if (String.IsNullOrEmpty(query))
            {
                var gameObjects = new List<GameObject>();
                try { gameObjects.AddRange(Resources.FindObjectsOfTypeAll<GameObject>()); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = "UnityEngine.GameObject", ["reason"] = error.Message }); }
                foreach (var gameObject in gameObjects)
                {
                    if (++scanned % 32 == 0) yield return FindResult(candidates, unsupported);
                    if (gameObject == null || !gameObject.scene.isLoaded || (!String.IsNullOrEmpty(name) && gameObject.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                    try
                    {
                        var row = new JSONObject();
                        row["objectId"] = _objectAccess.Register(gameObject);
                        row["type"] = typeof(GameObject).AssemblyQualifiedName;
                        row["name"] = gameObject.name;
                        row["scene"] = gameObject.scene.path;
                        row["path"] = Hierarchy(gameObject);
                        candidates.Add(row);
                    }
                    catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = "UnityEngine.GameObject", ["reason"] = error.Message }); }
                }
                yield return FindResult(candidates, unsupported);
                yield break;
            }

            foreach (var asm in AppDomain.CurrentDomain.GetAssemblies())
            {
                Type[] types;
                try { types = asm.GetTypes(); } catch { continue; }
                foreach (var type in types)
                {
                    var exact = String.Equals(type.FullName, query, StringComparison.Ordinal)
                        || String.Equals(type.Name, query, StringComparison.Ordinal)
                        || String.Equals(type.AssemblyQualifiedName, query, StringComparison.Ordinal);
                    if (!exact) continue;
                    // 组件按场景物体返回；GameObject 以外的其他 UnityEngine.Object（ScriptableObject 等资源）按 source:"asset" 返回
                    if (typeof(UnityEngine.Object).IsAssignableFrom(type) && !typeof(GameObject).IsAssignableFrom(type))
                    {
                        var items = new List<UnityEngine.Object>();
                        try
                        {
                            foreach (var item in Resources.FindObjectsOfTypeAll(type)) items.Add(item);
                        }
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = error.Message }); }
                        foreach (var item in items)
                        {
                            if (++scanned % 32 == 0) yield return FindResult(candidates, unsupported);
                            try
                            {
                                var component = item as Component;
                                if (component == null)
                                {
                                    if (item == null || item is GameObject || (!String.IsNullOrEmpty(name) && item.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                                    candidates.Add(new JSONObject { ["objectId"] = _objectAccess.Register(item), ["type"] = item.GetType().AssemblyQualifiedName,
                                        ["name"] = item.name, ["source"] = "asset" });
                                    continue;
                                }
                                if (component.gameObject == null || !component.gameObject.scene.isLoaded
                                    || (!String.IsNullOrEmpty(name) && component.gameObject.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                                var row = new JSONObject();
                                row["objectId"] = _objectAccess.Register(item);
                                row["type"] = type.AssemblyQualifiedName;
                                row["name"] = component.gameObject.name;
                                row["scene"] = component.gameObject.scene.path;
                                row["path"] = Hierarchy(component.gameObject);
                                candidates.Add(row);
                            }
                            catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = error.Message }); }
                        }
                    }
                    // 非 UnityEngine.Object 的游戏类型给静态入口；ScriptableObject 等非组件资源类型有静态成员时也附带静态入口（无实例加载时仍可达）
                    if (IsGameType(type) && (!typeof(UnityEngine.Object).IsAssignableFrom(type)
                        || !typeof(Component).IsAssignableFrom(type) && TypeSearch.Hints(type).Count > 0))
                    {
                        try
                        {
                            var row = new JSONObject();
                            row["objectId"] = _objectAccess.RegisterType(type);
                            row["type"] = type.AssemblyQualifiedName;
                            row["name"] = type.Name;
                            row["path"] = type.FullName;
                            row["source"] = "static-type";
                            candidates.Add(row);
                        }
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = error.Message }); }
                        yield return FindResult(candidates, unsupported);
                    }
                }
            }
            yield return FindResult(candidates, unsupported);
        }

        private static JSONNode FindResult(JSONArray candidates, JSONArray unsupported)
        {
            var result = new JSONObject();
            result["candidates"] = candidates;
            result["unsupported"] = unsupported;
            result["ambiguous"] = candidates.Count > 1;
            return result;
        }

        // inspect GameObject 时列出挂载组件与子物体（子物体从 offset 起每页 20 个，childCount 为总数），各自登记 objectId（Ruling 30）
        private static void SceneGraph(object target, JSONObject result, int offset)
        {
            var gameObject = target as GameObject;
            if (gameObject == null) return;
            var components = new JSONArray();
            foreach (var component in gameObject.GetComponents<Component>())
                if (component != null) components.Add(new JSONObject { ["objectId"] = _objectAccess.Register(component), ["type"] = component.GetType().AssemblyQualifiedName, ["name"] = component.name });
            var children = new JSONArray();
            var transform = gameObject.transform;
            for (var i = offset; i < transform.childCount && i < offset + TypeSearch.PageSize; ++i)
            {
                var child = transform.GetChild(i).gameObject;
                children.Add(new JSONObject { ["objectId"] = _objectAccess.Register(child), ["name"] = child.name });
            }
            result["components"] = components;
            result["children"] = children;
            result["childCount"] = transform.childCount;
        }

        private static string Hierarchy(GameObject gameObject)
        {
            var path = gameObject.name;
            for (var parent = gameObject.transform.parent; parent != null; parent = parent.parent) path = parent.name + "/" + path;
            return path;
        }

        private static bool IsGameType(Type type)
        {
            var fullName = type == null ? "" : type.FullName ?? "";
            return !fullName.StartsWith("System.", StringComparison.Ordinal)
                && !fullName.StartsWith("Microsoft.", StringComparison.Ordinal)
                && !fullName.StartsWith("UnityEngine.", StringComparison.Ordinal)
                && !fullName.StartsWith("BepInEx.", StringComparison.Ordinal)
                && !fullName.StartsWith("Il2Cpp", StringComparison.Ordinal)
                && !typeof(MemberInfo).IsAssignableFrom(type)
                && !typeof(Assembly).IsAssignableFrom(type);
        }

        private static bool IsAlive(object value)
        {
            if (value is UnityEngine.Object) return (UnityEngine.Object)value != null;
            return value != null;
        }

        private static JSONNode Unavailable(string reason)
        {
            var result = new JSONObject();
            result["state"] = "not-executed";
            result["error"] = reason;
            return result;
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

        private static void WriteHandshake()
        {
            if (String.IsNullOrEmpty(_handshakePath) || _host == null) return;
            try
            {
                var directory = Path.GetDirectoryName(_handshakePath);
                if (!String.IsNullOrEmpty(directory)) Directory.CreateDirectory(directory);
                var temporary = _handshakePath + "." + Guid.NewGuid().ToString("N") + ".tmp";
                var handshake = new JSONObject();
                handshake["sessionId"] = _sessionId;
                handshake["pid"] = ProcessId();
                handshake["runtime"] = "mono";
                handshake["port"] = _host.Port;
                handshake["protocolVersion"] = "1";
                File.WriteAllText(temporary, handshake.ToString(), Encoding.UTF8);
                if (File.Exists(_handshakePath)) File.Replace(temporary, _handshakePath, null);
                else File.Move(temporary, _handshakePath);
            }
            catch (Exception error) { _log?.LogWarning("[diag] handshake write failed: " + error.Message); }
        }

        private static void RemoveHandshake()
        {
            if (String.IsNullOrEmpty(_handshakePath)) return;
            try { if (File.Exists(_handshakePath)) File.Delete(_handshakePath); } catch { }
        }
    }

    internal sealed class HttpListenerHost
    {
        private readonly Func<string, string, string, IDictionary<string, string>, string> _handler;
        private readonly int _requestedPort;
        private TcpListener _listener;
        private Thread _thread;
        private volatile bool _running;
        public int Port { get; private set; }

        public HttpListenerHost(Func<string, string, string, IDictionary<string, string>, string> handler, int requestedPort)
        {
            _handler = handler;
            _requestedPort = requestedPort;
        }

        public void Start()
        {
            _listener = new TcpListener(IPAddress.Loopback, _requestedPort);
            _listener.Start();
            Port = ((IPEndPoint)_listener.LocalEndpoint).Port;
            _running = true;
            _thread = new Thread(Loop) { IsBackground = true };
            _thread.Start();
        }

        public void Stop()
        {
            _running = false;
            try { _listener?.Stop(); } catch { }
        }

        private void Loop()
        {
            while (_running)
            {
                TcpClient client;
                try { client = _listener.AcceptTcpClient(); }
                catch { if (!_running) break; continue; }
                ThreadPool.QueueUserWorkItem(_ => Handle(client));
            }
        }

        private void Handle(TcpClient client)
        {
            try
            {
                using (client)
                using (var stream = client.GetStream())
                {
                    stream.ReadTimeout = 15000;
                    var headerText = new StringBuilder();
                    var headers = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                    int contentLength = 0;
                    while (true)
                    {
                        var line = ReadLine(stream);
                        if (line == null) return;
                        if (line.Length == 0) break;
                        if (headerText.Length > 64 * 1024) return;
                        headerText.Append(line).Append('\n');
                        var colon = line.IndexOf(':');
                        if (colon > 0) headers[line.Substring(0, colon).Trim()] = line.Substring(colon + 1).Trim();
                        if (line.StartsWith("Content-Length:", StringComparison.OrdinalIgnoreCase))
                            Int32.TryParse(line.Substring(15).Trim(), out contentLength);
                    }
                    if (contentLength < 0 || contentLength > 1024 * 1024) return;
                    var bodyBytes = new byte[contentLength];
                    var received = 0;
                    while (received < contentLength)
                    {
                        var count = stream.Read(bodyBytes, received, contentLength - received);
                        if (count <= 0) break;
                        received += count;
                    }
                    var requestLine = headerText.ToString().Split('\n')[0].Split(' ');
                    var method = requestLine.Length > 0 ? requestLine[0] : "";
                    var path = requestLine.Length > 1 ? requestLine[1].Split('?')[0] : "";
                    var responseBody = _handler(method, path, Encoding.UTF8.GetString(bodyBytes, 0, received), headers);
                    var response = "HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\n"
                        + "Content-Length: " + Encoding.UTF8.GetByteCount(responseBody)
                        + "\r\nConnection: close\r\n\r\n" + responseBody;
                    var bytes = Encoding.UTF8.GetBytes(response);
                    stream.Write(bytes, 0, bytes.Length);
                    stream.Flush();
                }
            }
            catch { }
        }

        private static string ReadLine(NetworkStream stream)
        {
            var result = new StringBuilder();
            while (true)
            {
                var value = stream.ReadByte();
                if (value < 0) return result.Length == 0 ? null : result.ToString();
                if (value == '\n') return result.ToString().TrimEnd('\r');
                result.Append((char)value);
            }
        }
    }
}
