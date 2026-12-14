using System;
using System.Collections;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;

namespace UnityTools
{
    // XUAT 实时翻译开关（round6c，双运行时同一份）。依赖的 XUAT 内部成员见 tests/XuatHookProbe.cs（升级检查单）。
    // 关闭 = 两道 Harmony prefix：EnqueueTranslation 不建新任务（返回 null = 未加入），SetTranslatedText 不应用迟到译文；
    //        再 ClearAllJobs 丢弃排队/重试中的任务（不计失败）。端点从不因开关 Fail，在飞请求照常完成并进缓存。
    // 开启 = 清各端点逐文本失败表 → RebootAllEndpoints 清连续错误 → XUAT 自己的 ManualHook 重挂可见文本。
    // 每个成员只解析一次；缺失只记一行并跳过对应步骤，两道 prefix 缺一则如实上报不支持（下次启动生效）。绝不向 XUAT 抛异常。
    public static class TranslationSuppressor
    {
        private const BindingFlags All = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        public static Action<string> Log; // 桥插件接到 BepInEx 日志
        public static bool AllowCachedApply; // 玩家直启游戏时仅抑制新增离线请求，允许本地缓存译文正常应用
        private static bool? _patched;
        private static string _patchError = "";
        private static string _version = "";
        private static FieldInfo _current, _translationManager, _failedTranslations;
        private static PropertyInfo _configuredEndpoints;
        private static MethodInfo _clearAllJobs, _rebootAllEndpoints, _manualHook, _queue, _registered;

        public static bool EnsurePatched()
        {
            if (_patched != null) return _patched.Value;
            _patched = false;
            try
            {
                var core = FindAssembly("XUnity.AutoTranslator.Plugin.Core");
                if (core == null) { _patchError = "xuat-not-loaded"; return false; }
                _version = core.GetName().Version.ToString(3);
                var plugin = core.GetType("XUnity.AutoTranslator.Plugin.Core.AutoTranslationPlugin", false);
                var manager = core.GetType("XUnity.AutoTranslator.Plugin.Core.TranslationManager", false);
                var endpoint = core.GetType("XUnity.AutoTranslator.Plugin.Core.Endpoints.TranslationEndpointManager", false);
                var enqueue = Resolve(endpoint, "TranslationEndpointManager.EnqueueTranslation", t => t.GetMethod("EnqueueTranslation", All));
                var apply = Resolve(plugin, "AutoTranslationPlugin.SetTranslatedText", t => t.GetMethod("SetTranslatedText", All));
                _current = Resolve(plugin, "AutoTranslationPlugin.Current", t => t.GetField("Current", All));
                _translationManager = Resolve(plugin, "AutoTranslationPlugin.TranslationManager", t => t.GetField("TranslationManager", All));
                _clearAllJobs = Resolve(manager, "TranslationManager.ClearAllJobs", t => t.GetMethod("ClearAllJobs", All, null, Type.EmptyTypes, null));
                _configuredEndpoints = Resolve(manager, "TranslationManager.ConfiguredEndpoints", t => t.GetProperty("ConfiguredEndpoints", All));
                _failedTranslations = Resolve(endpoint, "TranslationEndpointManager._failedTranslations", t => t.GetField("_failedTranslations", All));
                _rebootAllEndpoints = Resolve(manager, "TranslationManager.RebootAllEndpoints", t => t.GetMethod("RebootAllEndpoints", All, null, Type.EmptyTypes, null));
                _manualHook = Resolve(plugin, "AutoTranslationPlugin.ManualHook", t => t.GetMethod("ManualHook", All, null, Type.EmptyTypes, null));
                if (_manualHook == null) // 回退：逐个已注册文本走 Hook_TextChanged 同款调用
                {
                    _queue = Resolve(plugin, "AutoTranslationPlugin.TranslateOrQueueWebJob",
                        t => t.GetMethods(All).FirstOrDefault(m => m.Name == "TranslateOrQueueWebJob" && m.GetParameters().Length == 4));
                    var common = FindAssembly("XUnity.Common");
                    _registered = Resolve(common == null ? null : common.GetType("XUnity.Common.Utilities.ExtensionDataHelper", false),
                        "ExtensionDataHelper.GetAllRegisteredObjects", t => t.GetMethod("GetAllRegisteredObjects", All, null, Type.EmptyTypes, null));
                }
                if (enqueue == null || apply == null) { _patchError = "live-toggle-unsupported"; return false; }
                var enqueuePrefix = new HarmonyLib.HarmonyMethod(typeof(TranslationSuppressor).GetMethod("RunWhenOpen", BindingFlags.Static | BindingFlags.NonPublic));
                var applyPrefix = new HarmonyLib.HarmonyMethod(typeof(TranslationSuppressor).GetMethod("RunApplyWhenAllowed", BindingFlags.Static | BindingFlags.NonPublic));
                var harmony = new HarmonyLib.Harmony("UnityTools.TranslationSuppressor");
                harmony.Patch(enqueue, prefix: enqueuePrefix);
                harmony.Patch(apply, prefix: applyPrefix);
                _patched = true;
            }
            catch (Exception error)
            {
                _patchError = error.GetType().Name + ": " + error.Message;
                if (Log != null) Log("anonGameTools translation toggle: patching XUAT " + _version + " failed: " + _patchError);
            }
            return _patched.Value;
        }

        public static bool Patched { get { return _patched == true; } }
        // XUAT 程序集在但插件没跑起来（Awake 里 Initialize 失败等）：Current 为空。成员解析不到时无从判断，按在跑处理
        public static bool Running { get { EnsurePatched(); return _current == null || _current.GetValue(null) != null; } }
        public static string PatchError { get { return _patchError; } }
        public static string ControlReason
        {
            get
            {
                if (_patched == true) return "XUAT " + _version + " live switch: off holds new translation jobs and keeps shown text; on re-translates visible text";
                return _patchError == "xuat-not-loaded" ? "XUAT not loaded" : "XUAT " + _version + " not supported for live toggle; takes effect next launch";
            }
        }

        // EnqueueTranslation prefix：false = 跳过原方法（返回 null 即未加入翻译队列）
        private static bool RunWhenOpen()
        {
            return TranslationGate.IsOpen;
        }

        // SetTranslatedText prefix：工具会话关闭时跳过迟到译文；直启离线抑制时放行本地缓存译文
        private static bool RunApplyWhenAllowed()
        {
            return TranslationGate.IsOpen || AllowCachedApply;
        }

        // 关闭：丢弃排队/重试中的任务（不登记失败、不计错误）
        public static void DropQueuedJobs()
        {
            object plugin;
            var manager = Manager(out plugin);
            Step("ClearAllJobs", manager == null ? null : _clearAllJobs, () => _clearAllJobs.Invoke(manager, null));
        }

        // 开启：逐文本失败清零（已被旧行为毒化的会话也恢复）→ 连续错误清零 → 重挂可见文本
        public static void Reopen()
        {
            object plugin;
            var manager = Manager(out plugin);
            if (manager == null) return;
            Step("clear _failedTranslations", _failedTranslations == null ? null : _configuredEndpoints, () => {
                foreach (var endpoint in (IEnumerable)_configuredEndpoints.GetValue(manager, null))
                {
                    var failed = _failedTranslations.GetValue(endpoint) as IDictionary;
                    if (failed != null) failed.Clear();
                }
            });
            Step("RebootAllEndpoints", _rebootAllEndpoints, () => _rebootAllEndpoints.Invoke(manager, null));
            if (_manualHook != null) { Step("ManualHook", _manualHook, () => _manualHook.Invoke(plugin, null)); return; }
            Step("reprocess registered text", _queue == null ? null : _registered, () => {
                foreach (KeyValuePair<object, object> entry in (IEnumerable)_registered.Invoke(null, null))
                {
                    try { if (entry.Key != null && entry.Value != null) _queue.Invoke(plugin, new[] { entry.Key, null, false, entry.Value }); }
                    catch { } // 单个对象失败不影响其余
                }
            });
        }

        private static object Manager(out object plugin)
        {
            plugin = _current == null ? null : _current.GetValue(null);
            return plugin == null || _translationManager == null ? null : _translationManager.GetValue(plugin);
        }

        private static T Resolve<T>(Type type, string member, Func<Type, T> find) where T : class
        {
            T found = null;
            try { if (type != null) found = find(type); } catch { }
            if (found == null && Log != null) Log("anonGameTools translation toggle: XUAT " + _version + " has no " + member + "; that step is skipped (see translation.control capability)");
            return found;
        }

        private static void Step(string name, object member, Action action)
        {
            if (member == null) return; // 缺失的成员解析时已记过一行
            try { action(); }
            catch (Exception error) { if (Log != null) Log("anonGameTools translation toggle: " + name + " failed: " + (error.InnerException ?? error).Message); }
        }

        private static Assembly FindAssembly(string name)
        {
            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
                if (assembly.GetName().Name == name) return assembly;
            return null;
        }
    }
}
