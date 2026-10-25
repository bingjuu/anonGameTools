using System;
using System.Collections.Concurrent;
using System.IO;
using System.Collections.Generic;
using System.Diagnostics;
using System.Text;
using BepInEx;
using BepInEx.Logging;
using BepInEx.Unity.IL2CPP;
using SimpleJSON;
using UnityEngine;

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
            protocol.OnSessionClosed = () => SpeedNode(new JSONObject { ["multiplier"] = 1f });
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
            if (path == "/values/search") return access.SearchValues(args);
            return SingleFrame(Route(path, args));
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
                node["methods.hook"] = Capability("available", "Harmony skip prefix via Il2CppInterop detour; inlined or native callers may bypass it; cleared on session close");
                return node;
            }
            if (path == "/playdata") return entries.ReadPlayData(args);
            if (path == "/cmd") return entries.SendCommand(args);
            if (path == "/objects/release" && args["all"].AsBool) entries.Clear();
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
            if (!Application.runInBackground) Application.runInBackground = true; // 游戏自己改回 false 时写回：失焦不暂停主线程
        }
        private void OnApplicationQuit() { UnityToolsBridgeIl2Cpp.Stop(); }
    }
}
