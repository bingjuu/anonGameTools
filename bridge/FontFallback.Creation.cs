using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;

namespace UnityTools
{
    public static partial class FontFallback
    {
        // --- Runtime discovery & creation ---

        private static RuntimeEnv DiscoverRuntimeEnv()
        {
            var env = new RuntimeEnv();
            RefreshRuntimeEnv(env);
            return env;
        }

        private static void RefreshRuntimeEnv(RuntimeEnv env)
        {
            if (env == null) return;
            if (env.TmpFontAssetType == null) env.TmpFontAssetType = FindType("TMPro.TMP_FontAsset", "Unity.TextMeshPro", "Assembly-CSharp");
            if (env.TmpSettingsType == null) env.TmpSettingsType = FindType("TMPro.TMP_Settings", "Unity.TextMeshPro", "Assembly-CSharp");
            if (env.UnityFontType == null) env.UnityFontType = FindType("UnityEngine.Font", "UnityEngine.TextRenderingModule", "UnityEngine");
            if (env.UnityObjectType == null) env.UnityObjectType = FindType("UnityEngine.Object", "UnityEngine.CoreModule", "UnityEngine");
            if (env.MaterialType == null) env.MaterialType = FindType("UnityEngine.Material", "UnityEngine.CoreModule", "UnityEngine");
            if (env.ResourcesType == null) env.ResourcesType = FindType("UnityEngine.Resources", "UnityEngine.CoreModule", "UnityEngine");
            if (env.SceneManagerType == null) env.SceneManagerType = FindType("UnityEngine.SceneManagement.SceneManager", "UnityEngine.CoreModule", "UnityEngine");
            if (env.Il2CppTypeHelper == null) env.Il2CppTypeHelper = FindType("Il2CppInterop.Runtime.Il2CppType", "Il2CppInterop.Runtime");
            if (env.Il2CppRuntimeType == null) env.Il2CppRuntimeType = FindType("Il2CppInterop.Runtime.IL2CPP", "Il2CppInterop.Runtime");
            if (env.Il2CppClassPointerStoreGeneric == null) env.Il2CppClassPointerStoreGeneric = FindType("Il2CppInterop.Runtime.Il2CppClassPointerStore`1", "Il2CppInterop.Runtime");
            if (env.DelegateSupportType == null) env.DelegateSupportType = FindType("Il2CppInterop.Runtime.DelegateSupport", "Il2CppInterop.Runtime");
        }

        private static object CreateFallbackAsset(RuntimeEnv env, string fontPath, string configuredFontName, Action<string> log, out string tierUsed)
        {
            // Tier 1: Unity 6000+ / TMP 3.2+ CreateFontAsset(string fontFilePath, int faceIndex, int samplingPointSize, ...)
            var tier1 = TryCreateTier1(env.TmpFontAssetType, fontPath, log);
            if (!IsUnityNull(tier1)) { tierUsed = "tier1"; return tier1; }

            // Tier 2: Unity 2019–2022 CreateFontAsset(Font, ...)
            if (env.UnityFontType == null)
            {
                tierUsed = "none";
                SafeLog(log, "font fallback: Tier 1 absent and UnityEngine.Font unavailable");
                return null;
            }

            var font = CreateUnityFont(env, fontPath, configuredFontName, log);
            if (IsUnityNull(font))
            {
                tierUsed = "none";
                SafeLog(log, "font fallback: failed to create UnityEngine.Font for " + Path.GetFileName(fontPath));
                return null;
            }
            MarkPersistent(env, font);

            var tier2 = TryCreateTier2(env.TmpFontAssetType, env.UnityFontType, font, log);
            tierUsed = IsUnityNull(tier2) ? "none" : "tier2";
            return tier2;
        }

        private static object TryCreateTier1(Type tmpFontAssetType, string fontPath, Action<string> log)
        {
            MethodInfo best = null;
            int bestParams = -1;
            foreach (var method in tmpFontAssetType.GetMethods(StaticFlags))
            {
                if (method.Name != "CreateFontAsset") continue;
                var p = method.GetParameters();
                if (p.Length < 7 || p.Length > 9) continue;
                if (p[0].ParameterType != typeof(string) || p[1].ParameterType != typeof(int)) continue;
                if (p.Length > bestParams) { best = method; bestParams = p.Length; }
            }
            if (best == null) return null;

            try
            {
                var p = best.GetParameters();
                var args = new object[p.Length];
                args[0] = fontPath;
                args[1] = 0;    // faceIndex
                args[2] = 90;   // samplingPointSize
                args[3] = 9;    // atlasPadding
                args[4] = ParseEnum(p[4].ParameterType, "SDFAA", 4165);
                args[5] = 1024; // atlasWidth
                args[6] = 1024; // atlasHeight
                if (p.Length >= 8) args[7] = ParseEnum(p[7].ParameterType, "Dynamic", 1);
                if (p.Length >= 9) args[8] = true; // enableMultiAtlasSupport
                return best.Invoke(null, args);
            }
            catch (Exception error)
            {
                SafeLog(log, "font fallback: Tier 1 CreateFontAsset(string) failed: " + Unwrap(error).Message);
                return null;
            }
        }

        private static object TryCreateTier2(Type tmpFontAssetType, Type unityFontType, object font, Action<string> log)
        {
            MethodInfo best8 = null, best7 = null, best1 = null;
            foreach (var method in tmpFontAssetType.GetMethods(StaticFlags))
            {
                if (method.Name != "CreateFontAsset") continue;
                var p = method.GetParameters();
                if (p.Length == 0 || !p[0].ParameterType.IsAssignableFrom(unityFontType)) continue;
                if (p.Length == 8 && p[1].ParameterType == typeof(int)) best8 = method;
                else if (p.Length == 7 && p[1].ParameterType == typeof(int)) best7 = method;
                else if (p.Length == 1) best1 = method;
            }

            var target = best8 ?? best7 ?? best1;
            if (target == null)
            {
                SafeLog(log, "font fallback: no compatible TMP_FontAsset.CreateFontAsset(Font, ...) overload found");
                return null;
            }

            try
            {
                var p = target.GetParameters();
                object[] args;
                if (p.Length == 1)
                {
                    args = new[] { font };
                }
                else
                {
                    args = new object[p.Length];
                    args[0] = font;
                    args[1] = 90;   // samplingPointSize
                    args[2] = 9;    // atlasPadding
                    args[3] = ParseEnum(p[3].ParameterType, "SDFAA", 4165);
                    args[4] = 1024; // atlasWidth
                    args[5] = 1024; // atlasHeight
                    if (p.Length >= 7) args[6] = ParseEnum(p[6].ParameterType, "Dynamic", 1);
                    if (p.Length >= 8) args[7] = true; // enableMultiAtlasSupport
                }
                return target.Invoke(null, args);
            }
            catch (Exception error)
            {
                SafeLog(log, "font fallback: Tier 2 CreateFontAsset(Font) failed: " + Unwrap(error).Message);
                return null;
            }
        }

        private static object CreateUnityFont(RuntimeEnv env, string fontPath, string configuredFontName, Action<string> log)
        {
            var fontType = env.UnityFontType;
            // 1. Public Font(string path)
            var pathCtor = fontType.GetConstructor(BindingFlags.Public | BindingFlags.Instance, null, new[] { typeof(string) }, null);
            if (pathCtor != null)
            {
                try
                {
                    var font = pathCtor.Invoke(new object[] { fontPath });
                    if (!IsUnityNull(font)) return font;
                }
                catch (Exception error)
                {
                    SafeLog(log, "font fallback: Font(string) ctor failed: " + Unwrap(error).Message);
                }
            }

            // 2. Stripped IL2CPP Font without .ctor(string): Internal_CreateFontFromPath icall (or test seam)
            if (env.CreateFontFromPathFallback != null)
            {
                try
                {
                    var font = env.CreateFontFromPathFallback(fontType, fontPath);
                    if (!IsUnityNull(font)) return font;
                }
                catch (Exception error)
                {
                    SafeLog(log, "font fallback: Font icall seam failed: " + Unwrap(error).Message);
                }
            }
            else
            {
                var il2cppFont = CreateIl2CppFontViaIcall(env, fontPath, log);
                if (!IsUnityNull(il2cppFont)) return il2cppFont;
            }

            // 3. Fallback: Font.CreateDynamicFontFromOSFont
            return CreateOsDynamicFont(fontType, configuredFontName, log);
        }

        private static object CreateIl2CppFontViaIcall(RuntimeEnv env, string fontPath, Action<string> log)
        {
            if (env.Il2CppRuntimeType == null || env.Il2CppClassPointerStoreGeneric == null) return null;
            try
            {
                var storeType = env.Il2CppClassPointerStoreGeneric.MakeGenericType(env.UnityFontType);
                var nativeClassField = storeType.GetField("NativeClassPtr", StaticFlags);
                if (nativeClassField == null) return null;
                var classPtr = (IntPtr)nativeClassField.GetValue(null);
                if (classPtr == IntPtr.Zero) return null;

                var objNew = env.Il2CppRuntimeType.GetMethod("il2cpp_object_new", StaticFlags, null, new[] { typeof(IntPtr) }, null);
                var resolveIcall = env.Il2CppRuntimeType.GetMethod("il2cpp_resolve_icall", StaticFlags, null, new[] { typeof(string) }, null);
                var toIl2CppStr = env.Il2CppRuntimeType.GetMethod("ManagedStringToIl2Cpp", StaticFlags, null, new[] { typeof(string) }, null);
                var ptrCtor = env.UnityFontType.GetConstructor(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance, null, new[] { typeof(IntPtr) }, null);
                if (objNew == null || resolveIcall == null || toIl2CppStr == null || ptrCtor == null) return null;

                var icallPtr = (IntPtr)resolveIcall.Invoke(null, new object[] { "UnityEngine.Font::Internal_CreateFontFromPath" });
                if (icallPtr == IntPtr.Zero) return null;
                var objPtr = (IntPtr)objNew.Invoke(null, new object[] { classPtr });
                if (objPtr == IntPtr.Zero) return null;
                var strPtr = (IntPtr)toIl2CppStr.Invoke(null, new object[] { fontPath });
                var icall = (InternalCreateFontFromPathDelegate)Marshal.GetDelegateForFunctionPointer(icallPtr, typeof(InternalCreateFontFromPathDelegate));
                icall(objPtr, strPtr);
                return ptrCtor.Invoke(new object[] { objPtr });
            }
            catch (Exception error)
            {
                SafeLog(log, "font fallback: IL2CPP Internal_CreateFontFromPath failed: " + Unwrap(error).Message);
                return null;
            }
        }

        private static object CreateOsDynamicFont(Type fontType, string configuredFontName, Action<string> log)
        {
            var method = fontType.GetMethod("CreateDynamicFontFromOSFont", StaticFlags, null, new[] { typeof(string), typeof(int) }, null);
            if (method == null) return null;
            var candidates = new List<string>();
            if (!String.IsNullOrEmpty(configuredFontName)) candidates.Add(configuredFontName);
            candidates.Add("Maple Mono NF CN");
            candidates.Add("Microsoft YaHei");
            candidates.Add("SimHei");
            foreach (var name in candidates)
            {
                try
                {
                    var font = method.Invoke(null, new object[] { name, 16 });
                    if (!IsUnityNull(font)) return font;
                }
                catch (Exception error)
                {
                    SafeLog(log, "font fallback: CreateDynamicFontFromOSFont(" + name + ") failed: " + Unwrap(error).Message);
                }
            }
            return null;
        }

        // --- SceneManager.sceneLoaded subscription (Mono & IL2CPP) ---

        private static void SubscribeSceneLoaded(RuntimeEnv env, Action<string> log)
        {
            if (_sceneSubscribed || env == null || env.SceneManagerType == null) return;
            try
            {
                MethodInfo addMethod = null;
                var ev = env.SceneManagerType.GetEvent("sceneLoaded", StaticFlags);
                if (ev != null) addMethod = ev.GetAddMethod(true);
                if (addMethod == null) addMethod = env.SceneManagerType.GetMethod("add_sceneLoaded", StaticFlags);

                var prop = env.SceneManagerType.GetProperty("sceneLoaded", StaticFlags);
                Type handlerType = null;
                if (addMethod != null && addMethod.GetParameters().Length == 1)
                    handlerType = addMethod.GetParameters()[0].ParameterType;
                else if (prop != null && prop.CanWrite)
                    handlerType = prop.PropertyType;
                if (handlerType == null || !handlerType.IsGenericType) return;

                var genArgs = handlerType.GetGenericArguments();
                if (genArgs.Length != 2) return;

                var openHandler = typeof(FontFallback).GetMethod("OnSceneLoaded", StaticFlags);
                if (openHandler == null) return;
                var closedHandler = openHandler.MakeGenericMethod(genArgs[0], genArgs[1]);

                object handlerArg;
                if (typeof(Delegate).IsAssignableFrom(handlerType))
                {
                    handlerArg = Delegate.CreateDelegate(handlerType, closedHandler);
                }
                else
                {
                    var clrActionType = typeof(Action<,>).MakeGenericType(genArgs[0], genArgs[1]);
                    var clrDelegate = Delegate.CreateDelegate(clrActionType, closedHandler);
                    handlerArg = ConvertToIl2CppDelegate(env.DelegateSupportType, handlerType, clrDelegate);
                }
                if (handlerArg == null) return;

                if (addMethod != null)
                {
                    try
                    {
                        addMethod.Invoke(null, new[] { handlerArg });
                        _sceneSubscribed = true;
                        return;
                    }
                    catch (Exception addErr)
                    {
                        if (prop == null || !prop.CanWrite)
                        {
                            SafeLog(log, "font fallback: sceneLoaded subscribe failed: " + Unwrap(addErr).Message);
                            return;
                        }
                    }
                }

                // IL2CPP: SceneManager.add_sceneLoaded may throw NotSupportedException("Method unstripping failed");
                // fall back to static sceneLoaded property (get + Delegate.Combine + set).
                if (prop != null && prop.CanWrite)
                {
                    var current = prop.CanRead ? prop.GetValue(null, null) : null;
                    var combined = CombineSceneLoadedHandler(current, handlerArg, handlerType, log);
                    if (combined != null)
                    {
                        prop.SetValue(null, combined, null);
                        _sceneSubscribed = true;
                    }
                }
            }
            catch (Exception error)
            {
                SafeLog(log, "font fallback: sceneLoaded subscribe failed: " + Unwrap(error).Message);
            }
        }

        private static object CombineSceneLoadedHandler(object current, object added, Type handlerType, Action<string> log)
        {
            if (IsUnityNull(current)) return added;
            if (current is Delegate && added is Delegate)
                return Delegate.Combine((Delegate)current, (Delegate)added);
            var addOp = handlerType.GetMethod("op_Addition", StaticFlags, null, new[] { handlerType, handlerType }, null);
            if (addOp != null)
            {
                try
                {
                    var res = addOp.Invoke(null, new[] { current, added });
                    if (res != null) return res;
                }
                catch { }
            }
            var il2cppDelegateType = FindType("Il2CppSystem.Delegate", "Il2Cppmscorlib", "Il2CppSystem.Private.CoreLib");
            if (il2cppDelegateType != null)
            {
                var combine = il2cppDelegateType.GetMethod("Combine", StaticFlags, null, new[] { il2cppDelegateType, il2cppDelegateType }, null);
                if (combine != null)
                {
                    try
                    {
                        var merged = combine.Invoke(null, new[] { current, added });
                        var cast = CastToType(merged, handlerType);
                        if (cast != null) return cast;
                    }
                    catch { }
                }
            }
            SafeLog(log, "font fallback: could not combine with existing sceneLoaded handler; preserving existing listeners");
            return null;
        }

        private static object ConvertToIl2CppDelegate(Type delegateSupportType, Type targetHandlerType, Delegate clrDelegate)
        {
            if (delegateSupportType != null)
            {
                foreach (var method in delegateSupportType.GetMethods(StaticFlags))
                {
                    if (method.Name == "ConvertDelegate" && method.IsGenericMethodDefinition && method.GetParameters().Length == 1)
                        return method.MakeGenericMethod(targetHandlerType).Invoke(null, new object[] { clrDelegate });
                }
            }
            var implicitOp = targetHandlerType.GetMethod("op_Implicit", StaticFlags, null, new[] { clrDelegate.GetType() }, null);
            return implicitOp != null ? implicitOp.Invoke(null, new object[] { clrDelegate }) : null;
        }

        public static void EnsureAttachedNow()
        {
            if (!_installed || _activeEnv == null || String.IsNullOrEmpty(_activeFontPath)) return;
            if (ShouldAttach != null && !ShouldAttach()) return;
            try
            {
                if (!_sceneSubscribed) SubscribeSceneLoaded(_activeEnv, _activeLog);
                if (_activeEnv.TmpFontAssetType == null || _activeEnv.TmpSettingsType == null || _activeEnv.UnityFontType == null)
                {
                    if (_activeEnv.RefreshMissingTypes != null) _activeEnv.RefreshMissingTypes(_activeEnv);
                    else RefreshRuntimeEnv(_activeEnv);
                }
                if (_activeEnv.TmpFontAssetType != null)
                    TryCreateAndAttach(_activeEnv, _activeFontPath, _activeLog, _activeConfiguredFont);
            }
            catch (Exception error)
            {
                SafeLog(_activeLog, "font fallback: deferred attach failed: " + Unwrap(error).Message);
            }
        }

        private static void OnSceneLoaded<TScene, TMode>(TScene scene, TMode mode)
        {
            if (_activeEnv == null || String.IsNullOrEmpty(_activeFontPath)) return;
            if (ShouldAttach != null && !ShouldAttach()) return;
            if (_activeEnv.TmpFontAssetType == null || _activeEnv.TmpSettingsType == null || _activeEnv.UnityFontType == null)
            {
                try
                {
                    if (_activeEnv.RefreshMissingTypes != null) _activeEnv.RefreshMissingTypes(_activeEnv);
                    else RefreshRuntimeEnv(_activeEnv);
                }
                catch { }
            }
            if (_activeEnv.TmpFontAssetType != null)
                TryCreateAndAttach(_activeEnv, _activeFontPath, _activeLog, _activeConfiguredFont);
        }
    }
}
