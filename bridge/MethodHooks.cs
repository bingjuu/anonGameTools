using System;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using HarmonyLib;
using SimpleJSON;

namespace UnityTools
{
    // 支持跳过模式（prefix 返回 false，返回值保持类型默认值，void 同样适用）与常量返回值模式（bool/int/float/double/string）。
    // 目标只来自 inspect 或世界诊断登记的游戏方法 methodId（同 invoke）；会话关闭/游戏退出时 ClearAll（Ruling 27）。
    public static class MethodHooks
    {
        private enum ReturnKind { None, Bool, Int, Float, Double, String }

        private sealed class HookEntry
        {
            public MethodInfo Method;
            public ReturnKind Kind;
            public object ReturnValue;
            public string ReturnText;
        }

        private sealed class ReturnSnapshot
        {
            public static readonly ReturnSnapshot Empty = new ReturnSnapshot(
                new Dictionary<RuntimeMethodHandle, bool>(),
                new Dictionary<RuntimeMethodHandle, int>(),
                new Dictionary<RuntimeMethodHandle, float>(),
                new Dictionary<RuntimeMethodHandle, double>(),
                new Dictionary<RuntimeMethodHandle, string>());

            public readonly Dictionary<RuntimeMethodHandle, bool> Bools;
            public readonly Dictionary<RuntimeMethodHandle, int> Ints;
            public readonly Dictionary<RuntimeMethodHandle, float> Floats;
            public readonly Dictionary<RuntimeMethodHandle, double> Doubles;
            public readonly Dictionary<RuntimeMethodHandle, string> Strings;

            public ReturnSnapshot(
                Dictionary<RuntimeMethodHandle, bool> bools,
                Dictionary<RuntimeMethodHandle, int> ints,
                Dictionary<RuntimeMethodHandle, float> floats,
                Dictionary<RuntimeMethodHandle, double> doubles,
                Dictionary<RuntimeMethodHandle, string> strings)
            {
                Bools = bools;
                Ints = ints;
                Floats = floats;
                Doubles = doubles;
                Strings = strings;
            }
        }

        private static readonly object gate = new object();
        private static readonly Harmony harmony = new Harmony("UnityTools.Hooks");
        private static readonly HarmonyMethod skip = new HarmonyMethod(typeof(MethodHooks).GetMethod("Skip", BindingFlags.Static | BindingFlags.NonPublic));
        private static readonly HarmonyMethod retBool = new HarmonyMethod(typeof(MethodHooks).GetMethod("ReturnBool", BindingFlags.Static | BindingFlags.NonPublic));
        private static readonly HarmonyMethod retInt = new HarmonyMethod(typeof(MethodHooks).GetMethod("ReturnInt", BindingFlags.Static | BindingFlags.NonPublic));
        private static readonly HarmonyMethod retFloat = new HarmonyMethod(typeof(MethodHooks).GetMethod("ReturnFloat", BindingFlags.Static | BindingFlags.NonPublic));
        private static readonly HarmonyMethod retDouble = new HarmonyMethod(typeof(MethodHooks).GetMethod("ReturnDouble", BindingFlags.Static | BindingFlags.NonPublic));
        private static readonly HarmonyMethod retString = new HarmonyMethod(typeof(MethodHooks).GetMethod("ReturnString", BindingFlags.Static | BindingFlags.NonPublic));

        private static readonly Dictionary<string, HookEntry> active = new Dictionary<string, HookEntry>(StringComparer.Ordinal);
        private static volatile ReturnSnapshot _snapshot = ReturnSnapshot.Empty;

        // POST /hooks/set {objectId, methodId, enabled, returnValue?}；resolve 按登记取 MethodInfo，未登记抛 method-inspection-required
        public static JSONNode Set(JSONNode args, Func<string, string, MethodInfo> resolve)
        {
            var methodId = args["methodId"].Value ?? "";
            var objectId = args["objectId"].Value;
            var enabled = args["enabled"].AsBool;
            var retNode = args["returnValue"];

            lock (gate)
            {
                if (!enabled)
                {
                    try
                    {
                        var key = methodId;
                        if (!active.ContainsKey(key))
                        {
                            MethodInfo target = null;
                            try { target = resolve(objectId, methodId); } catch (Exception) { }
                            if (target != null)
                            {
                                foreach (var pair in active)
                                    if (pair.Value.Method.MethodHandle == target.MethodHandle) { key = pair.Key; break; }
                            }
                        }
                        HookEntry entry;
                        if (active.TryGetValue(key, out entry))
                        {
                            // 先撤补丁再改登记：撤销失败时 /hooks 仍如实列出仍生效的补丁
                            harmony.Unpatch(entry.Method, HarmonyPatchType.Prefix, harmony.Id);
                            active.Remove(key);
                            RebuildSnapshotLocked();
                        }
                        return ListLocked();
                    }
                    catch (Exception error)
                    {
                        return new JSONObject { ["state"] = "not-executed", ["error"] = (error.InnerException ?? error).Message };
                    }
                }

                MethodInfo method;
                ReturnKind desiredKind = ReturnKind.None;
                object parsedReturn = null;
                string returnText = null;
                try
                {
                    method = resolve(objectId, methodId);
                    if (retNode != null && !retNode.IsNull)
                    {
                        ParseReturnValue(method.ReturnType, retNode, out desiredKind, out parsedReturn, out returnText);
                    }
                }
                catch (Exception error)
                {
                    return new JSONObject { ["state"] = "not-executed", ["error"] = (error.InnerException ?? error).Message };
                }

                string existingKey = null;
                HookEntry existingEntry = null;
                // 同一方法换个 inspect（另一对象、另一 methodId）再开：按 MethodHandle 查找已有登记
                foreach (var pair in active)
                {
                    if (pair.Key == methodId || pair.Value.Method.MethodHandle == method.MethodHandle)
                    {
                        existingKey = pair.Key;
                        existingEntry = pair.Value;
                        break;
                    }
                }

                // 已有同模式钩子：原地更新常量值或保持幂等，无需重打补丁
                if (existingEntry != null && existingEntry.Kind == desiredKind)
                {
                    if (desiredKind != ReturnKind.None)
                    {
                        existingEntry.ReturnValue = parsedReturn;
                        existingEntry.ReturnText = returnText;
                        RebuildSnapshotLocked();
                    }
                    return ListLocked();
                }

                var prefix = PrefixFor(desiredKind);
                var targetMethod = existingEntry != null ? existingEntry.Method : method;
                var regKey = existingKey ?? methodId;

                if (existingEntry != null)
                {
                    try
                    {
                        harmony.Unpatch(existingEntry.Method, HarmonyPatchType.Prefix, harmony.Id);
                        active.Remove(existingKey);
                        RebuildSnapshotLocked();
                    }
                    catch (Exception error)
                    {
                        return new JSONObject { ["state"] = "not-executed", ["error"] = "hook-failed", ["reason"] = (error.InnerException ?? error).Message };
                    }
                }

                var nextEntry = new HookEntry
                {
                    Method = targetMethod,
                    Kind = desiredKind,
                    ReturnValue = parsedReturn,
                    ReturnText = returnText
                };
                active[regKey] = nextEntry;
                if (desiredKind != ReturnKind.None)
                    RebuildSnapshotLocked();

                try
                {
                    harmony.Patch(targetMethod, prefix: prefix);
                }
                catch (Exception error)
                {
                    active.Remove(regKey);
                    RebuildSnapshotLocked();
                    return new JSONObject { ["state"] = "not-executed", ["error"] = "hook-failed", ["reason"] = (error.InnerException ?? error).Message };
                }

                return ListLocked();
            }
        }

        public static bool SupportsConstantReturn(Type returnType)
        {
            return returnType == typeof(bool) || returnType == typeof(int) || returnType == typeof(float)
                || returnType == typeof(double) || returnType == typeof(string);
        }

        public static JSONNode List()
        {
            lock (gate)
            {
                return ListLocked();
            }
        }

        private static JSONNode ListLocked()
        {
            var hooks = new JSONArray();
            foreach (var pair in active)
            {
                var row = new JSONObject
                {
                    ["methodId"] = pair.Key,
                    ["name"] = pair.Value.Method.Name,
                    ["declaringType"] = pair.Value.Method.DeclaringType.FullName
                };
                if (pair.Value.Kind != ReturnKind.None)
                    row["returnValue"] = pair.Value.ReturnText ?? "";
                hooks.Add(row);
            }
            return new JSONObject { ["hooks"] = hooks };
        }

        public static JSONNode Clear()
        {
            lock (gate)
            {
                ClearLocked();
                return ListLocked();
            }
        }

        public static void ClearAll()
        {
            lock (gate)
            {
                ClearLocked();
            }
        }

        private static void ClearLocked()
        {
            harmony.UnpatchSelf();
            active.Clear();
            _snapshot = ReturnSnapshot.Empty;
        }

        private static void RebuildSnapshotLocked()
        {
            var bools = new Dictionary<RuntimeMethodHandle, bool>();
            var ints = new Dictionary<RuntimeMethodHandle, int>();
            var floats = new Dictionary<RuntimeMethodHandle, float>();
            var doubles = new Dictionary<RuntimeMethodHandle, double>();
            var strings = new Dictionary<RuntimeMethodHandle, string>();
            foreach (var pair in active)
            {
                var entry = pair.Value;
                if (entry == null || entry.Method == null || entry.Kind == ReturnKind.None) continue;
                var handle = entry.Method.MethodHandle;
                switch (entry.Kind)
                {
                    case ReturnKind.Bool: bools[handle] = (bool)entry.ReturnValue; break;
                    case ReturnKind.Int: ints[handle] = (int)entry.ReturnValue; break;
                    case ReturnKind.Float: floats[handle] = (float)entry.ReturnValue; break;
                    case ReturnKind.Double: doubles[handle] = (double)entry.ReturnValue; break;
                    case ReturnKind.String: strings[handle] = (string)entry.ReturnValue; break;
                }
            }
            _snapshot = new ReturnSnapshot(bools, ints, floats, doubles, strings);
        }

        private static HarmonyMethod PrefixFor(ReturnKind kind)
        {
            switch (kind)
            {
                case ReturnKind.Bool: return retBool;
                case ReturnKind.Int: return retInt;
                case ReturnKind.Float: return retFloat;
                case ReturnKind.Double: return retDouble;
                case ReturnKind.String: return retString;
                default: return skip;
            }
        }

        private static void ParseReturnValue(Type returnType, JSONNode node, out ReturnKind kind, out object value, out string text)
        {
            string raw = node.IsObject && node["text"] != null ? node["text"].Value : node.Value;
            if (returnType == typeof(bool))
            {
                bool parsed;
                if (node.IsBoolean) parsed = node.AsBool;
                else if (raw == "1") parsed = true;
                else if (raw == "0") parsed = false;
                else if (!Boolean.TryParse(raw, out parsed)) throw new FormatException("invalid-return-value");
                kind = ReturnKind.Bool;
                value = parsed;
                text = parsed ? "True" : "False";
                return;
            }
            if (returnType == typeof(int))
            {
                int parsed;
                if (!Int32.TryParse(raw, NumberStyles.Integer, CultureInfo.InvariantCulture, out parsed))
                    throw new FormatException("invalid-return-value");
                kind = ReturnKind.Int;
                value = parsed;
                text = parsed.ToString(CultureInfo.InvariantCulture);
                return;
            }
            if (returnType == typeof(float))
            {
                float parsed;
                if (!Single.TryParse(raw, NumberStyles.Float, CultureInfo.InvariantCulture, out parsed) || Single.IsNaN(parsed) || Single.IsInfinity(parsed))
                    throw new FormatException("invalid-return-value");
                kind = ReturnKind.Float;
                value = parsed;
                text = parsed.ToString(CultureInfo.InvariantCulture);
                return;
            }
            if (returnType == typeof(double))
            {
                double parsed;
                if (!Double.TryParse(raw, NumberStyles.Float, CultureInfo.InvariantCulture, out parsed) || Double.IsNaN(parsed) || Double.IsInfinity(parsed))
                    throw new FormatException("invalid-return-value");
                kind = ReturnKind.Double;
                value = parsed;
                text = parsed.ToString(CultureInfo.InvariantCulture);
                return;
            }
            if (returnType == typeof(string))
            {
                kind = ReturnKind.String;
                value = raw ?? "";
                text = raw ?? "";
                return;
            }
            throw new InvalidOperationException("unsupported-return-type");
        }

        private static bool Skip() { return false; }

        private static bool ReturnBool(MethodBase __originalMethod, ref bool __result)
        {
            bool val;
            var snap = _snapshot;
            if (__originalMethod == null || !snap.Bools.TryGetValue(__originalMethod.MethodHandle, out val))
                return true;
            __result = val;
            return false;
        }

        private static bool ReturnInt(MethodBase __originalMethod, ref int __result)
        {
            int val;
            var snap = _snapshot;
            if (__originalMethod == null || !snap.Ints.TryGetValue(__originalMethod.MethodHandle, out val))
                return true;
            __result = val;
            return false;
        }

        private static bool ReturnFloat(MethodBase __originalMethod, ref float __result)
        {
            float val;
            var snap = _snapshot;
            if (__originalMethod == null || !snap.Floats.TryGetValue(__originalMethod.MethodHandle, out val))
                return true;
            __result = val;
            return false;
        }

        private static bool ReturnDouble(MethodBase __originalMethod, ref double __result)
        {
            double val;
            var snap = _snapshot;
            if (__originalMethod == null || !snap.Doubles.TryGetValue(__originalMethod.MethodHandle, out val))
                return true;
            __result = val;
            return false;
        }

        private static bool ReturnString(MethodBase __originalMethod, ref string __result)
        {
            string val;
            var snap = _snapshot;
            if (__originalMethod == null || !snap.Strings.TryGetValue(__originalMethod.MethodHandle, out val))
                return true;
            __result = val;
            return false;
        }
    }
}
