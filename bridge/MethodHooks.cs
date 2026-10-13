using System;
using System.Collections.Generic;
using System.Reflection;
using HarmonyLib;
using SimpleJSON;

namespace UnityTools
{
    // Ruling 28：只有跳过模式。prefix 返回 false 跳过原方法，返回值保持类型默认值（void 方法同样适用，故不注入 __result）。
    // 目标只来自 inspect 登记的 methodId（同 invoke）；会话关闭/游戏退出时 ClearAll（Ruling 27）。
    public static class MethodHooks
    {
        private static readonly Harmony harmony = new Harmony("UnityTools.Hooks");
        private static readonly HarmonyMethod skip = new HarmonyMethod(typeof(MethodHooks).GetMethod("Skip", BindingFlags.Static | BindingFlags.NonPublic));
        private static readonly Dictionary<string, MethodInfo> active = new Dictionary<string, MethodInfo>();

        // POST /hooks/set {objectId, methodId, enabled}；resolve 按 inspect 绑定取 MethodInfo，未 inspect 的抛 method-inspection-required
        public static JSONNode Set(JSONNode args, Func<string, string, MethodInfo> resolve)
        {
            var methodId = args["methodId"].Value ?? "";
            MethodInfo method;
            try
            {
                if (!args["enabled"].AsBool)
                {
                    // 开启时被去重的 methodId 没有登记：按 MethodHandle 找到登记着同一方法的那一项
                    var key = methodId;
                    if (!active.ContainsKey(key))
                    {
                        MethodInfo target = null;
                        try { target = resolve(args["objectId"].Value, methodId); } catch (Exception) { } // 解析不了照旧当作无事可撤
                        if (target != null) foreach (var pair in active) if (pair.Value.MethodHandle == target.MethodHandle) key = pair.Key;
                    }
                    // 先撤补丁再改登记：撤销失败时 /hooks 仍如实列出仍生效的补丁
                    if (active.TryGetValue(key, out method)) { harmony.Unpatch(method, HarmonyPatchType.Prefix, harmony.Id); active.Remove(key); }
                    return List();
                }
                if (active.ContainsKey(methodId)) return List();
                method = resolve(args["objectId"].Value, methodId);
                // 同一方法换个 inspect（另一对象、另一 methodId）再开：补丁本就作用于所有对象，视为已拦截
                // 按 MethodHandle 比较：经子类 inspect 的基类方法 ReflectedType 不同，Equals 不相等
                foreach (var hooked in active.Values) if (hooked.MethodHandle == method.MethodHandle) return List();
            }
            catch (Exception error) { return new JSONObject { ["state"] = "not-executed", ["error"] = (error.InnerException ?? error).Message }; }
            try { harmony.Patch(method, prefix: skip); }
            catch (Exception error) { return new JSONObject { ["state"] = "not-executed", ["error"] = "hook-failed", ["reason"] = (error.InnerException ?? error).Message }; }
            active[methodId] = method;
            return List();
        }

        public static JSONNode List()
        {
            var hooks = new JSONArray();
            foreach (var pair in active)
                hooks.Add(new JSONObject { ["methodId"] = pair.Key, ["name"] = pair.Value.Name, ["declaringType"] = pair.Value.DeclaringType.FullName });
            return new JSONObject { ["hooks"] = hooks };
        }

        public static JSONNode Clear() { ClearAll(); return List(); }

        public static void ClearAll()
        {
            harmony.UnpatchSelf();
            active.Clear();
        }

        private static bool Skip() { return false; }
    }
}
