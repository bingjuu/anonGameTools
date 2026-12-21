using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Text;
using SimpleJSON;

namespace UnityTools
{
    // Mono / IL2CPP 共享路由依赖集，隔离宿主对象差异，避免双端重复维护通用路由表。
    public sealed class CommonRouteDeps
    {
        public GameEntries Entries;
        public Func<JSONNode, JSONNode> SpeedNode;
        public Func<string, string, MethodInfo> ResolveHookTarget;
        public MosaicHost MosaicHost;
        public WorldHost WorldHost;
    }

    public sealed class CapabilitiesInput
    {
        public string Runtime = "mono";
        public int Pid;
        public string BridgeVersion = "1.0.0";
        public string ProtocolVersion = "1";
        public int? Port;
        public JSONArray PlayDataProviders;
        public JSONArray GameConsoles;
        public bool TranslationControlAvailable;
        public string TranslationControlReason;
        public bool DemosaicActionsAvailable;
        public string DemosaicActionsReason;
        public bool IncludeCodeInspector;
        public Func<IEnumerable<Assembly>> AssemblyProvider;
    }

    // Mono / IL2CPP 共享路由分发、握手文件原子读写与响应构造工具（仅使用 Mono 2.0/4.x 与 .NET 6 公共 BCL）。
    public static class BridgeRouter
    {
        private static readonly UTF8Encoding Utf8NoBom = new UTF8Encoding(false);

        public static JSONNode DispatchCommonRoute(string path, JSONNode args, CommonRouteDeps deps)
        {
            if (path == "/playdata" && deps != null && deps.Entries != null)
                return deps.Entries.ReadPlayData(args);
            if (path == "/cmd" && deps != null && deps.Entries != null)
                return deps.Entries.SendCommand(args);
            if (path == "/types/search")
                return TypeSearch.Search(args);
            if (path == "/translation/state")
                return TranslationState.Read();
            if (path == "/translation/set")
                return TranslationState.Set(args);
            if (path == "/font/status")
                return FontFallback.GetStatusJson();
            if (path == "/time/scale" && deps != null && deps.SpeedNode != null)
                return deps.SpeedNode(args);
            if (path == "/hooks/set" && deps != null && deps.ResolveHookTarget != null)
                return MethodHooks.Set(args, deps.ResolveHookTarget);
            if (path == "/hooks")
                return MethodHooks.List();
            if (path == "/hooks/clear")
                return MethodHooks.Clear();
            if (path == "/demosaic/config")
                return DemosaicBridge.Config(args);
            if (path == "/mosaic/apply" && deps != null && deps.MosaicHost != null)
                return LiveDemosaic.Apply(args, deps.MosaicHost);
            if (path == "/mosaic/revert" && deps != null && deps.MosaicHost != null)
                return LiveDemosaic.RevertRequest(args, deps.MosaicHost);
            if (path == "/cheats/apply" && deps != null && deps.WorldHost != null)
                return CheatExecutor.Apply(args, deps.WorldHost);
            return null;
        }

        public static IEnumerable<JSONNode> DispatchCommonFrameRoute(
            string path,
            JSONNode args,
            MosaicHost mosaicHost,
            StatFinder statFinder,
            StatHost statHost,
            WorldHost worldHost,
            ProgressionHost progressionHost)
        {
            if (path == "/types/search")
                return TypeSearch.SearchFrames(args);
            if (path == "/mosaic/inspect" && mosaicHost != null)
                return MosaicInspector.InspectFrames(args, mosaicHost);
            if (path == "/stats/find" && statFinder != null && statHost != null)
                return statFinder.FindFrames(args, statHost);
            if (path == "/world/inspect" && worldHost != null)
                return WorldInspector.InspectFrames(args, worldHost);
            if (path == "/progression/inspect" && progressionHost != null)
                return ProgressionInspector.InspectFrames(args, progressionHost);
            if (path == "/demosaic/action")
                return DemosaicBridge.ActionFrames(args);
            return null;
        }

        public static JSONNode SpeedNode(
            GameSpeed speed,
            JSONNode args,
            Func<float> getTimeScale,
            Func<float> getFixedDelta,
            Action<float, float> writeTime)
        {
            if (speed == null || getTimeScale == null || getFixedDelta == null || writeTime == null)
                return Unavailable("speed-unavailable");
            if (args != null && args["multiplier"] != null)
            {
                speed.Set(args["multiplier"].AsFloat, getTimeScale(), getFixedDelta());
                BridgeFramePump.ApplySpeed(speed, getTimeScale, writeTime);
            }
            return speed.ToJson(getTimeScale());
        }

        public static JSONObject Capability(string status, string reason)
        {
            var value = new JSONObject();
            value["status"] = status;
            value["reason"] = reason;
            return value;
        }

        public static JSONObject BuildCapabilities(CapabilitiesInput input)
        {
            var cfg = input ?? new CapabilitiesInput();
            bool isIl2Cpp = String.Equals(cfg.Runtime, "il2cpp", StringComparison.OrdinalIgnoreCase);

            bool hasTimeScale = UnityHostReflect.HasTimeScale;
            bool hasFixedDelta = UnityCoreReflect.HasFixedDeltaTime;
            bool hasSceneQuery = UnityHostReflect.HasSceneManager;
            bool hasObjectDiscovery = UnityCoreReflect.HasFindObjectsOfTypeAll;
            bool hasRendererMaterials = UnityCoreReflect.HasRendererSharedMaterials;
            bool hasTransparentMaterial = UnityHostReflect.HasMaterialShaderFactory;
            bool hasRunInBackground = UnityCoreReflect.HasRunInBackground;
            bool hasApplicationQuitting = UnityCoreReflect.HasApplicationQuitting;
            var stores = VariableStoreRegistry.DetectAvailableStores(cfg.AssemblyProvider);
            var storesJson = new JSONArray();
            for (int i = 0; i < stores.Count; ++i)
                storesJson.Add(stores[i]);

            var providers = cfg.PlayDataProviders ?? new JSONArray();
            var consoles = cfg.GameConsoles ?? new JSONArray();
            bool hasValueScan = hasObjectDiscovery || stores.Count > 0;
            bool hasMosaic = hasObjectDiscovery && hasRendererMaterials;

            var result = new JSONObject();
            result["runtime"] = cfg.Runtime ?? "mono";
            result["pid"] = cfg.Pid;
            result["bridgeVersion"] = cfg.BridgeVersion ?? "1.0.0";
            result["protocolVersion"] = cfg.ProtocolVersion ?? "1";
            if (cfg.Port.HasValue) result["port"] = cfg.Port.Value;

            result["objects"] = Capability(
                hasObjectDiscovery ? "available" : "unavailable",
                hasObjectDiscovery
                    ? (isIl2Cpp ? "Il2CppInterop generated projections; unsupported members reported individually" : "UnityEngine reflection/object bridge")
                    : "object discovery API (Resources.FindObjectsOfTypeAll / Object.FindObjectsOfType) unavailable in host runtime");
            result["types.search"] = Capability(
                "available",
                isIl2Cpp ? "loaded interop assembly metadata only; no getters executed" : "loaded game assembly metadata only; no getters executed");
            result["members.read"] = Capability(
                "available",
                isIl2Cpp ? "Il2CppInterop generated projections; unsupported members reported individually" : "Mono reflection");
            result["members.write"] = Capability(
                "available",
                isIl2Cpp ? "Il2CppInterop generated projections; unsupported members reported individually" : "Mono reflection with read-back");
            result["methods.invoke"] = Capability(
                "available",
                isIl2Cpp ? "Il2CppInterop generated projections; unsupported members reported individually" : "inspected non-generic non-ref/out methods");
            result["playDataProviders"] = providers;
            result["gameConsoles"] = consoles;
            result["playData"] = Capability(
                providers.Count > 0 ? "available" : "unavailable",
                isIl2Cpp ? "explicit observed provider; snapshot only" : "explicit GetCurrentPlayData provider selection; snapshot only");
            result["gameConsole"] = Capability(
                consoles.Count > 0 ? "available" : "unavailable",
                isIl2Cpp
                    ? "identified IngameDebugConsole / Quantum Console API only; output is logs captured during the call"
                    : "identified IngameDebugConsole / Quantum Console API only; output is logs captured during the call; submission is not verification");
            result["translation.control"] = Capability(
                cfg.TranslationControlAvailable ? "available" : "unavailable",
                cfg.TranslationControlReason ?? "");
            result["mosaic"] = Capability(
                hasMosaic ? "available" : "unavailable",
                hasMosaic
                    ? (hasTransparentMaterial
                        ? "read-only name match on renderer/UI graphic materials and camera effects"
                        : "read-only name match on renderer/UI graphic materials and camera effects (transparent material factory unavailable)")
                    : "renderer material or object discovery API unavailable in host runtime");
            result["demosaic.actions"] = Capability(
                cfg.DemosaicActionsAvailable ? "available" : "unavailable",
                cfg.DemosaicActionsReason ?? "");
            result["timeScale"] = Capability(
                hasTimeScale ? "available" : "unavailable",
                hasTimeScale
                    ? "game speed multiplier re-applied every frame; game pause preserved"
                    : "Time.timeScale getter/setter unavailable in host runtime");
            var statScanCap = Capability(
                hasValueScan ? "available" : "unavailable",
                hasValueScan
                    ? (isIl2Cpp
                        ? "read-only scan of field-backed interop properties of live MonoBehaviours, ScriptableObjects and game statics, up to two levels deep; no getters"
                        : "read-only field scan of live MonoBehaviours, ScriptableObjects and game statics, up to two levels deep; no getters")
                    : "object discovery API and engine variable stores unavailable in host runtime");
            result["stats.find"] = statScanCap;
            result["values.search"] = statScanCap;
            result["methods.hook"] = Capability(
                "available",
                isIl2Cpp
                    ? "Harmony skip prefix and constant return value via Il2CppInterop detour; inlined or native callers may bypass it; cleared on session close"
                    : "Harmony skip prefix and constant return value on inspected game methods; inlined callers may bypass it; cleared on session close");
            result["cheats"] = Capability(
                hasObjectDiscovery ? "available" : "unavailable",
                hasObjectDiscovery
                    ? "player/world inspection, value freeze, noclip, safe teleport, and constant-return-value method hooks; cleared on session close"
                    : "object discovery API unavailable in host runtime");
            result["progression"] = Capability(
                hasValueScan ? "available" : "unavailable",
                hasValueScan
                    ? "read-only progression/story/achievement/condition state, ScriptableObject and TextAsset inspection"
                    : "object discovery API and engine variable stores unavailable in host runtime");
            if (cfg.IncludeCodeInspector)
                result["code"] = Capability("available", "Mono.Cecil in-memory cross-reference and compact pseudo-IL reader; no disk locks");

            var hostAbi = new JSONObject();
            hostAbi["timeScale"] = hasTimeScale;
            hostAbi["fixedDeltaTime"] = hasFixedDelta;
            hostAbi["sceneQuery"] = hasSceneQuery;
            hostAbi["objectDiscovery"] = hasObjectDiscovery;
            hostAbi["rendererMaterials"] = hasRendererMaterials;
            hostAbi["transparentMaterial"] = hasTransparentMaterial;
            hostAbi["runInBackground"] = hasRunInBackground;
            hostAbi["applicationQuitting"] = hasApplicationQuitting;
            hostAbi["variableStores"] = storesJson;
            hostAbi["fontEngine"] = FontFallback.HasAnyFramework;
            result["hostAbi"] = hostAbi;
            result["fontEngine"] = FontFallback.BuildCapabilitiesSummary();
            return result;
        }

        public static JSONObject Unavailable(string reason)
        {
            var result = new JSONObject();
            result["state"] = "not-executed";
            result["error"] = reason;
            return result;
        }

        public static IEnumerable<JSONNode> SingleFrame(JSONNode value)
        {
            yield return value;
        }

        public static void WriteHandshakeFile(
            string path,
            string sessionId,
            int pid,
            string runtime,
            int port,
            string protocolVersion,
            Action<string> warnLog)
        {
            if (String.IsNullOrEmpty(path)) return;
            string temporary = null;
            try
            {
                var directory = Path.GetDirectoryName(path);
                if (!String.IsNullOrEmpty(directory)) Directory.CreateDirectory(directory);
                temporary = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
                var handshake = new JSONObject();
                handshake["sessionId"] = sessionId ?? "";
                handshake["pid"] = pid;
                handshake["runtime"] = runtime ?? "";
                handshake["port"] = port;
                handshake["protocolVersion"] = protocolVersion ?? "1";
                File.WriteAllText(temporary, handshake.ToString(), Utf8NoBom);
                if (File.Exists(path)) File.Replace(temporary, path, null);
                else File.Move(temporary, path);
                temporary = null;
            }
            catch (Exception error)
            {
                if (temporary != null)
                {
                    try { if (File.Exists(temporary)) File.Delete(temporary); } catch { }
                }
                if (warnLog != null)
                {
                    try { warnLog("[diag] handshake write failed: " + error.Message); } catch { }
                }
            }
        }

        public static void RemoveHandshakeFile(string path)
        {
            if (String.IsNullOrEmpty(path)) return;
            try
            {
                if (File.Exists(path)) File.Delete(path);
            }
            catch { }
        }

        private sealed class RateLimitBucket
        {
            public long LastDetailedMs;
            public int TotalCount;
            public int SuppressedCount;
        }

        // Max 1 detailed stack trace per (route, exceptionType) every windowMs, always logging count/summary.
        public static Action<string, Exception> CreateRateLimitedErrorLogger(Action<string> warnLog, int windowMs = 5000)
        {
            if (warnLog == null) return null;
            var gate = new object();
            var buckets = new Dictionary<string, RateLimitBucket>(StringComparer.Ordinal);
            var clock = System.Diagnostics.Stopwatch.StartNew();
            return (route, error) =>
            {
                if (error == null) return;
                var inner = error.InnerException ?? error;
                var exType = inner.GetType().FullName ?? inner.GetType().Name;
                var routeName = route ?? "";
                var key = routeName + "|" + exType;
                var msg = BridgeProtocol.FormatError(error, exType);

                bool emitDetailed;
                int total;
                int suppressed;
                lock (gate)
                {
                    if (buckets.Count >= 256 && !buckets.ContainsKey(key))
                        buckets.Clear();
                    RateLimitBucket bucket;
                    if (!buckets.TryGetValue(key, out bucket))
                    {
                        bucket = new RateLimitBucket { LastDetailedMs = -windowMs - 1L };
                        buckets[key] = bucket;
                    }
                    ++bucket.TotalCount;
                    total = bucket.TotalCount;
                    var nowMs = clock.ElapsedMilliseconds;
                    if (nowMs - bucket.LastDetailedMs >= windowMs)
                    {
                        emitDetailed = true;
                        suppressed = bucket.SuppressedCount;
                        bucket.SuppressedCount = 0;
                        bucket.LastDetailedMs = nowMs;
                    }
                    else
                    {
                        emitDetailed = false;
                        ++bucket.SuppressedCount;
                        suppressed = bucket.SuppressedCount;
                    }
                }

                try
                {
                    if (emitDetailed)
                    {
                        var summary = "[bridge-fault] route=" + routeName + " type=" + exType + " msg=" + msg
                            + " count=" + total + (suppressed > 0 ? (" suppressed=" + suppressed) : "");
                        var stack = inner.StackTrace;
                        warnLog(String.IsNullOrEmpty(stack) ? summary : (summary + "\n" + stack));
                    }
                    else
                    {
                        warnLog("[bridge-fault] route=" + routeName + " type=" + exType + " msg=" + msg
                            + " count=" + total + " (stack rate-limited, suppressed=" + suppressed + ")");
                    }
                }
                catch { }
            };
        }
    }
}
