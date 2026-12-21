using System;
using System.Collections.Generic;
using System.Reflection;
using HarmonyLib;

namespace UnityTools
{
    // Harmony 事件驱动生命周期钩子（独立模块，零 UnityEngine.* / TMPro.* / UIElements.* 编译期引用，零 partial 类）。
    // 所有补丁均按 MethodBase 去重幂等安装（支持延迟加载的 TMPro / UGUI 程序集后续补挂），
    // 采用跨 Mono / IL2CPP 安全的参数签名（无结构体装箱、无 object __0 强转），并在每个钩子体内置重入保护与异常隔离。
    internal static class FontHooks
    {
        private sealed class SubMeshMembers
        {
            public Func<object, object> GetTextComponent;
            public Func<object, object> GetSelfMaterial;
            public bool HasSelfMaterial;
        }

        private sealed class TextComponentMembers
        {
            public Func<object, object> GetFontSharedMaterial;
            public bool HasFontSharedMaterial;
        }

        private static readonly object _hookLock = new object();
        private static readonly Harmony _harmony = new Harmony("anongametools.fontfallback");
        private static readonly List<KeyValuePair<MethodBase, HarmonyPatchType>> _patchedList = new List<KeyValuePair<MethodBase, HarmonyPatchType>>();
        private static readonly HashSet<MethodBase> _patchedSet = new HashSet<MethodBase>();
        private static readonly Dictionary<Type, SubMeshMembers> _subMeshMemberCache = new Dictionary<Type, SubMeshMembers>();
        private static readonly Dictionary<Type, TextComponentMembers> _textCompMemberCache = new Dictionary<Type, TextComponentMembers>();
        private static int _subMeshNrePreventedCount;

        [ThreadStatic]
        private static int _hookDepth;

        internal static int PatchedCount
        {
            get { lock (_hookLock) return _patchedList.Count; }
        }

        internal static int SubMeshNrePreventedCount { get { return _subMeshNrePreventedCount; } }

        internal static void InstallLifecycleHooks(FontFallback.RuntimeEnv env, Action<string> log)
        {
            if (env == null) return;
            lock (_hookLock)
            {
                // 1. SceneManager.Internal_SceneLoaded / Internal_SceneUnloaded（零参数 postfix 避免 IL2CPP 结构体装箱）
                if (env.SceneManagerType != null)
                {
                    foreach (var m in env.SceneManagerType.GetMethods(FontReflectionOps.StaticFlags))
                    {
                        if (m.Name == "Internal_SceneLoaded" && !m.IsAbstract)
                            TryPatchLocked(m, HarmonyPatchType.Postfix, "OnInternalSceneLoadedPostfix", log);
                        else if (m.Name == "Internal_SceneUnloaded" && !m.IsAbstract)
                            TryPatchLocked(m, HarmonyPatchType.Postfix, "OnInternalSceneUnloadedPostfix", log);
                    }
                }

                // 2. TMPro.TMP_Text.set_font（捕获 Naninovel FontChanger 与动态字体切换）
                if (env.TmpTextType != null)
                {
                    var prop = env.TmpTextType.GetProperty("font", FontReflectionOps.InstanceFlags);
                    var setter = (prop != null ? prop.GetSetMethod(true) : null)
                        ?? env.TmpTextType.GetMethod("set_font", FontReflectionOps.InstanceFlags);
                    if (setter != null && !setter.IsAbstract && setter.GetParameters().Length == 1)
                        TryPatchLocked(setter, HarmonyPatchType.Postfix, "OnTmpTextSetFontPostfix", log);
                }

                // 3. TMPro.TMP_FontAsset.ReadFontAssetDefinition（捕获 Addressables / AssetBundle 新加载字体）
                if (env.TmpFontAssetType != null)
                {
                    var readDef = env.TmpFontAssetType.GetMethod("ReadFontAssetDefinition", FontReflectionOps.InstanceFlags, null, Type.EmptyTypes, null);
                    if (readDef != null && !readDef.IsAbstract)
                        TryPatchLocked(readDef, HarmonyPatchType.Postfix, "OnReadFontAssetDefinitionPostfix", log);
                }

                // 4. 防御性 TMPro.TMP_SubMeshUI.UpdateMaterial prefix（阻断 SummerClover Player.log NRE 风暴）
                if (env.TmpSubMeshUiType != null)
                {
                    var updateMat = env.TmpSubMeshUiType.GetMethod("UpdateMaterial", FontReflectionOps.InstanceFlags, null, Type.EmptyTypes, null);
                    if (updateMat != null && !updateMat.IsAbstract)
                        TryPatchLocked(updateMat, HarmonyPatchType.Prefix, "OnSubMeshUiUpdateMaterialPrefix", log);
                }

                // 5. UGUI UnityEngine.UI.Text.set_text 与 OnEnable（按需回退，纯 ASCII 快速 O(1) 退出）
                if (env.UguiTextType != null)
                {
                    var textProp = env.UguiTextType.GetProperty("text", FontReflectionOps.InstanceFlags);
                    var setText = (textProp != null ? textProp.GetSetMethod(true) : null)
                        ?? env.UguiTextType.GetMethod("set_text", FontReflectionOps.InstanceFlags, null, new[] { typeof(string) }, null);
                    if (setText != null && !setText.IsAbstract && setText.GetParameters().Length == 1)
                    {
                        if (TryPatchLocked(setText, HarmonyPatchType.Postfix, "OnUguiTextSetTextPostfix", log))
                            FontProviders.MarkUguiActive();
                    }

                    var onEnable = env.UguiTextType.GetMethod("OnEnable", FontReflectionOps.InstanceFlags, null, Type.EmptyTypes, null);
                    if (onEnable != null && !onEnable.IsAbstract)
                    {
                        if (TryPatchLocked(onEnable, HarmonyPatchType.Postfix, "OnUguiTextOnEnablePostfix", log))
                            FontProviders.MarkUguiActive();
                    }
                }
            }
        }

        internal static void ResetForTests()
        {
            lock (_hookLock)
            {
                for (int i = _patchedList.Count - 1; i >= 0; --i)
                {
                    var entry = _patchedList[i];
                    try { _harmony.Unpatch(entry.Key, entry.Value, _harmony.Id); } catch { }
                }
                _patchedList.Clear();
                _patchedSet.Clear();
                _subMeshMemberCache.Clear();
                _textCompMemberCache.Clear();
                _subMeshNrePreventedCount = 0;
            }
        }

        private static bool TryPatchLocked(MethodBase target, HarmonyPatchType patchType, string hookMethodName, Action<string> log)
        {
            if (target == null || _patchedSet.Contains(target)) return false;
            try
            {
                var hookInfo = typeof(FontHooks).GetMethod(hookMethodName, FontReflectionOps.StaticFlags);
                if (hookInfo == null) return false;
                var hm = new HarmonyMethod(hookInfo);
                if (patchType == HarmonyPatchType.Prefix)
                    _harmony.Patch(target, prefix: hm);
                else
                    _harmony.Patch(target, postfix: hm);
                _patchedSet.Add(target);
                _patchedList.Add(new KeyValuePair<MethodBase, HarmonyPatchType>(target, patchType));
                return true;
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(log, "font fallback: hook " + target.DeclaringType.Name + "." + target.Name + " skipped: " + FontReflectionOps.Unwrap(error).Message);
                return false;
            }
        }

        // Zero-parameter postfix: avoids boxing UnityEngine.Scene / LoadSceneMode value types on IL2CPP!
        private static void OnInternalSceneLoadedPostfix()
        {
            if (_hookDepth > 0) return;
            ++_hookDepth;
            try
            {
                RuntimeIndex.Shared.Invalidate();
                FontFallback.OnSceneEvent();
            }
            catch { }
            finally { --_hookDepth; }
        }

        private static void OnInternalSceneUnloadedPostfix()
        {
            if (_hookDepth > 0) return;
            ++_hookDepth;
            try { RuntimeIndex.Shared.Invalidate(); }
            catch { }
            finally { --_hookDepth; }
        }

        // Reads font safely from __instance via cached reflection (avoids IL2CPP object __0 trampoline issues).
        private static void OnTmpTextSetFontPostfix(object __instance)
        {
            if (_hookDepth > 0 || __instance == null) return;
            ++_hookDepth;
            try
            {
                var font = FontProviders.GetTmpTextFont(__instance);
                if (font == null || FontProviders.IsFontAttached(font)) return;
                FontFallback.AttachDynamicTmpFont(font, fromReadFontAssetDefinition: false);
            }
            catch { }
            finally { --_hookDepth; }
        }

        // Never clears TMP_FontAssetUtilities.k_SearchedFontAssetLookup (active TMP cycle-detection table!).
        private static void OnReadFontAssetDefinitionPostfix(object __instance)
        {
            if (_hookDepth > 0 || __instance == null || FontProviders.IsFontAttached(__instance)) return;
            ++_hookDepth;
            try { FontFallback.AttachDynamicTmpFont(__instance, fromReadFontAssetDefinition: true); }
            catch { }
            finally { --_hookDepth; }
        }

        private static bool OnSubMeshUiUpdateMaterialPrefix(object __instance)
        {
            if (FontReflectionOps.IsUnityNull(__instance))
            {
                ++_subMeshNrePreventedCount;
                return false;
            }
            try
            {
                return ShouldAllowSubMeshUpdateMaterial(__instance);
            }
            catch
            {
                return true;
            }
        }

        private static bool ShouldAllowSubMeshUpdateMaterial(object subMesh)
        {
            var sm = GetSubMeshMembers(subMesh.GetType());
            if (sm == null || sm.GetTextComponent == null) return true;
            var textComp = sm.GetTextComponent(subMesh);
            if (FontReflectionOps.IsUnityNull(textComp))
            {
                ++_subMeshNrePreventedCount;
                return false;
            }
            var tm = GetTextComponentMembers(textComp.GetType());
            if (tm != null && tm.HasFontSharedMaterial && tm.GetFontSharedMaterial != null)
            {
                if (FontReflectionOps.IsUnityNull(tm.GetFontSharedMaterial(textComp)))
                {
                    ++_subMeshNrePreventedCount;
                    return false;
                }
            }
            else if (sm.HasSelfMaterial && sm.GetSelfMaterial != null)
            {
                if (FontReflectionOps.IsUnityNull(sm.GetSelfMaterial(subMesh)))
                {
                    ++_subMeshNrePreventedCount;
                    return false;
                }
            }
            return true;
        }

        private static SubMeshMembers GetSubMeshMembers(Type type)
        {
            lock (_hookLock)
            {
                SubMeshMembers cached;
                if (_subMeshMemberCache.TryGetValue(type, out cached)) return cached;
                var getTextComp = FontProviders.BuildGetter(type, "textComponent", "m_TextComponent");
                var getSelfMat = FontProviders.BuildGetter(type, "fontSharedMaterial", "m_fontSharedMaterial");
                cached = new SubMeshMembers
                {
                    GetTextComponent = getTextComp,
                    GetSelfMaterial = getSelfMat,
                    HasSelfMaterial = getSelfMat != null
                };
                _subMeshMemberCache[type] = cached;
                return cached;
            }
        }

        private static TextComponentMembers GetTextComponentMembers(Type type)
        {
            lock (_hookLock)
            {
                TextComponentMembers cached;
                if (_textCompMemberCache.TryGetValue(type, out cached)) return cached;
                var getter = FontProviders.BuildGetter(type, "fontSharedMaterial", "m_fontSharedMaterial");
                cached = new TextComponentMembers { GetFontSharedMaterial = getter, HasFontSharedMaterial = getter != null };
                _textCompMemberCache[type] = cached;
                return cached;
            }
        }

        // Reads text safely from __instance via cached getter; O(1) pure-ASCII exit before any font work.
        private static void OnUguiTextSetTextPostfix(object __instance)
        {
            HandleUguiTextHook(__instance);
        }

        private static void OnUguiTextOnEnablePostfix(object __instance)
        {
            HandleUguiTextHook(__instance);
        }

        private static void HandleUguiTextHook(object instance)
        {
            if (_hookDepth > 0 || FontReflectionOps.IsUnityNull(instance)) return;
            string txt = FontProviders.GetUguiTextValue(instance);
            if (String.IsNullOrEmpty(txt) || FontReflectionOps.IsPureAscii(txt)) return;
            ++_hookDepth;
            try { FontFallback.HandleUguiText(instance, txt); }
            catch { }
            finally { --_hookDepth; }
        }
    }
}
