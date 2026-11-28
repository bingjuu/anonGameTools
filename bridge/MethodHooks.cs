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
            public string ReturnText;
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
        private static readonly Dictionary<RuntimeMethodHandle, bool> returnBools = new Dictionary<RuntimeMethodHandle, bool>();
        private static readonly Dictionary<RuntimeMethodHandle, int> returnInts = new Dictionary<RuntimeMethodHandle, int>();
        private static readonly Dictionary<RuntimeMethodHandle, float> returnFloats = new Dictionary<RuntimeMethodHandle, float>();
        private static readonly Dictionary<RuntimeMethodHandle, double> returnDoubles = new Dictionary<RuntimeMethodHandle, double>();
        private static readonly Dictionary<RuntimeMethodHandle, string> returnStrings = new Dictionary<RuntimeMethodHandle, string>();

        // POST /hooks/set {objectId, methodId, enabled, returnValue?}；resolve 按登记取 MethodInfo，未登记抛 method-inspection-required
        public static JSONNode Set(JSONNode args, Func<string, string, MethodInfo> resolve)
        {
            var methodId = args["methodId"].Value ?? "";
            MethodInfo method;
            ReturnKind desiredKind = ReturnKind.None;
            object parsedReturn = null;
            string returnText = null;
            string existingKey = null;
            HookEntry existingEntry = null;

            try
            {
                if (!args["enabled"].AsBool)
                {
                    lock (gate)
                    {
                        var key = methodId;
                        if (!active.ContainsKey(key))
                        {
                            MethodInfo target = null;
                            try { target = resolve(args["objectId"].Value, methodId); } catch (Exception) { }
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
                            RemoveReturnValue(entry.Method.MethodHandle);
                            active.Remove(key);
                        }
                    }
                    return List();
                }

                method = resolve(args["objectId"].Value, methodId);
                var retNode = args["returnValue"];
                if (retNode != null && !retNode.IsNull)
                {
                    ParseReturnValue(method.ReturnType, retNode, out desiredKind, out parsedReturn, out returnText);
                }

                lock (gate)
                {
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
                            StoreReturnValue(existingEntry.Method.MethodHandle, desiredKind, parsedReturn);
                            existingEntry.ReturnText = returnText;
                        }
                        return List();
                    }
                }
            }
            catch (Exception error)
            {
                return new JSONObject { ["state"] = "not-executed", ["error"] = (error.InnerException ?? error).Message };
            }

            var prefix = PrefixFor(desiredKind);
            var targetMethod = existingEntry != null ? existingEntry.Method : method;
            var regKey = existingKey ?? methodId;

            lock (gate)
            {
                if (existingEntry != null)
                {
                    try
                    {
                        harmony.Unpatch(existingEntry.Method, HarmonyPatchType.Prefix, harmony.Id);
                        RemoveReturnValue(existingEntry.Method.MethodHandle);
                        active.Remove(existingKey);
                    }
                    catch (Exception error)
                    {
                        return new JSONObject { ["state"] = "not-executed", ["error"] = "hook-failed", ["reason"] = (error.InnerException ?? error).Message };
                    }
                }

                if (desiredKind != ReturnKind.None)
                    StoreReturnValue(targetMethod.MethodHandle, desiredKind, parsedReturn);

                try
                {
                    harmony.Patch(targetMethod, prefix: prefix);
                }
                catch (Exception error)
                {
                    RemoveReturnValue(targetMethod.MethodHandle);
                    return new JSONObject { ["state"] = "not-executed", ["error"] = "hook-failed", ["reason"] = (error.InnerException ?? error).Message };
                }

                active[regKey] = new HookEntry { Method = targetMethod, Kind = desiredKind, ReturnText = returnText };
            }
            return List();
        }

        public static bool SupportsConstantReturn(Type returnType)
        {
            return returnType == typeof(bool) || returnType == typeof(int) || returnType == typeof(float)
                || returnType == typeof(double) || returnType == typeof(string);
        }

        public static JSONNode List()
        {
            var hooks = new JSONArray();
            lock (gate)
            {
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
            }
            return new JSONObject { ["hooks"] = hooks };
        }

        public static JSONNode Clear() { ClearAll(); return List(); }

        public static void ClearAll()
        {
            lock (gate)
            {
                harmony.UnpatchSelf();
                active.Clear();
                returnBools.Clear();
                returnInts.Clear();
                returnFloats.Clear();
                returnDoubles.Clear();
                returnStrings.Clear();
            }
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

        private static void StoreReturnValue(RuntimeMethodHandle handle, ReturnKind kind, object value)
        {
            RemoveReturnValue(handle);
            switch (kind)
            {
                case ReturnKind.Bool: returnBools[handle] = (bool)value; break;
                case ReturnKind.Int: returnInts[handle] = (int)value; break;
                case ReturnKind.Float: returnFloats[handle] = (float)value; break;
                case ReturnKind.Double: returnDoubles[handle] = (double)value; break;
                case ReturnKind.String: returnStrings[handle] = (string)value; break;
            }
        }

        private static void RemoveReturnValue(RuntimeMethodHandle handle)
        {
            returnBools.Remove(handle);
            returnInts.Remove(handle);
            returnFloats.Remove(handle);
            returnDoubles.Remove(handle);
            returnStrings.Remove(handle);
        }

        private static bool Skip() { return false; }

        private static bool ReturnBool(MethodBase __originalMethod, ref bool __result)
        {
            bool val;
            lock (gate)
            {
                if (__originalMethod == null || !returnBools.TryGetValue(__originalMethod.MethodHandle, out val))
                    return true;
            }
            __result = val;
            return false;
        }

        private static bool ReturnInt(MethodBase __originalMethod, ref int __result)
        {
            int val;
            lock (gate)
            {
                if (__originalMethod == null || !returnInts.TryGetValue(__originalMethod.MethodHandle, out val))
                    return true;
            }
            __result = val;
            return false;
        }

        private static bool ReturnFloat(MethodBase __originalMethod, ref float __result)
        {
            float val;
            lock (gate)
            {
                if (__originalMethod == null || !returnFloats.TryGetValue(__originalMethod.MethodHandle, out val))
                    return true;
            }
            __result = val;
            return false;
        }

        private static bool ReturnDouble(MethodBase __originalMethod, ref double __result)
        {
            double val;
            lock (gate)
            {
                if (__originalMethod == null || !returnDoubles.TryGetValue(__originalMethod.MethodHandle, out val))
                    return true;
            }
            __result = val;
            return false;
        }

        private static bool ReturnString(MethodBase __originalMethod, ref string __result)
        {
            string val;
            lock (gate)
            {
                if (__originalMethod == null || !returnStrings.TryGetValue(__originalMethod.MethodHandle, out val))
                    return true;
            }
            __result = val;
            return false;
        }
    }
}
