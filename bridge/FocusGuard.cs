using System;
using System.Collections.Generic;
using System.Reflection;
using HarmonyLib;

namespace UnityTools
{
    // 失焦保活（两个运行时共用）：插件把 Application.runInBackground 写成 true 并每帧写回；这里再给游戏程序集里
    // MonoBehaviour 子类自己声明的 OnApplicationFocus(bool) 打 prefix：失焦(false)跳过原方法，获焦(true)照常执行，
    // 防止游戏在失焦回调里自己暂停/改回 runInBackground。只在插件初始化时扫描一次；单个方法失败只记日志。
    public static class FocusGuard
    {
        private const BindingFlags Declared = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
        private static readonly Harmony harmony = new Harmony("UnityTools.Focus");

        public static void PatchGameHandlers(IEnumerable<Assembly> assemblies, Type behaviour, Action<string> log, Action<string> infoLog = null)
        {
            var prefix = new HarmonyMethod(typeof(FocusGuard).GetMethod("KeepFocus", BindingFlags.Static | BindingFlags.NonPublic));
            var patched = new List<string>();
            foreach (var method in Targets(assemblies, behaviour))
            {
                var name = method.DeclaringType.FullName + "." + method.Name;
                try { harmony.Patch(method, prefix: prefix); patched.Add(name); }
                catch (Exception error) { log("focus guard: patching " + name + " failed: " + (error.InnerException ?? error).Message); }
            }
            (infoLog ?? log)("focus guard: patched " + patched.Count + " OnApplicationFocus handler(s): " + String.Join(", ", patched.ToArray()));
        }

        // 游戏程序集（复用 TypeSearch 的引擎/系统/BepInEx 程序集排除表）里 behaviour 子类自己声明的 OnApplicationFocus(bool)
        public static List<MethodInfo> Targets(IEnumerable<Assembly> assemblies, Type behaviour)
        {
            var result = new List<MethodInfo>();
            if (assemblies == null || behaviour == null) return result;
            foreach (var assembly in assemblies)
            {
                if (TypeSearch.Excluded(assembly.GetName().Name ?? "")) continue;
                Type[] types;
                try { types = assembly.GetTypes(); }
                catch (ReflectionTypeLoadException error) { types = error.Types; }
                catch { continue; }
                foreach (var type in types)
                {
                    if (type == null || !behaviour.IsAssignableFrom(type)) continue;
                    var method = type.GetMethod("OnApplicationFocus", Declared, null, new[] { typeof(bool) }, null);
                    if (method != null && !method.IsAbstract) result.Add(method);
                }
            }
            return result;
        }

        // 按位置取参数：各游戏的形参名不同（focus / hasFocus / focusStatus ...）
        private static bool KeepFocus(bool __0) { return __0; }
    }
}
