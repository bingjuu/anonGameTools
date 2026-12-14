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
            if (path == "/demosaic/action")
                return DemosaicBridge.Action(args);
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
    }
}
