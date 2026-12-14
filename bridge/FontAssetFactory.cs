using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;

namespace UnityTools
{
    // TMP_FontAsset 双阶梯创建（Tier 1 路径直建 + Tier 2 UnityEngine.Font / IL2CPP icall）与 SceneManager.sceneLoaded 订阅工厂。
    internal static class FontAssetFactory
    {
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void InternalCreateFontFromPathDelegate(IntPtr self, IntPtr path);

        internal static FontFallback.RuntimeEnv DiscoverRuntimeEnv()
        {
            var env = new FontFallback.RuntimeEnv();
            RefreshRuntimeEnv(env);
            return env;
        }

        internal static void RefreshRuntimeEnv(FontFallback.RuntimeEnv env)
        {
            if (env == null) return;
            if (env.TmpFontAssetType == null) env.TmpFontAssetType = FontReflectionOps.FindType("TMPro.TMP_FontAsset", "Unity.TextMeshPro", "Assembly-CSharp");
            if (env.TmpSettingsType == null) env.TmpSettingsType = FontReflectionOps.FindType("TMPro.TMP_Settings", "Unity.TextMeshPro", "Assembly-CSharp");
            if (env.UnityFontType == null) env.UnityFontType = FontReflectionOps.FindType("UnityEngine.Font", "UnityEngine.TextRenderingModule", "UnityEngine");
            if (env.UnityObjectType == null) env.UnityObjectType = FontReflectionOps.FindType("UnityEngine.Object", "UnityEngine.CoreModule", "UnityEngine");
            if (env.MaterialType == null) env.MaterialType = FontReflectionOps.FindType("UnityEngine.Material", "UnityEngine.CoreModule", "UnityEngine");
            if (env.ResourcesType == null) env.ResourcesType = FontReflectionOps.FindType("UnityEngine.Resources", "UnityEngine.CoreModule", "UnityEngine");
            if (env.SceneManagerType == null) env.SceneManagerType = FontReflectionOps.FindType("UnityEngine.SceneManagement.SceneManager", "UnityEngine.CoreModule", "UnityEngine");
            if (env.Il2CppTypeHelper == null) env.Il2CppTypeHelper = FontReflectionOps.FindType("Il2CppInterop.Runtime.Il2CppType", "Il2CppInterop.Runtime");
            if (env.Il2CppRuntimeType == null) env.Il2CppRuntimeType = FontReflectionOps.FindType("Il2CppInterop.Runtime.IL2CPP", "Il2CppInterop.Runtime");
            if (env.Il2CppClassPointerStoreGeneric == null) env.Il2CppClassPointerStoreGeneric = FontReflectionOps.FindType("Il2CppInterop.Runtime.Il2CppClassPointerStore`1", "Il2CppInterop.Runtime");
            if (env.DelegateSupportType == null) env.DelegateSupportType = FontReflectionOps.FindType("Il2CppInterop.Runtime.DelegateSupport", "Il2CppInterop.Runtime");
        }

        internal static object CreateFallbackAsset(FontFallback.RuntimeEnv env, string fontPath, string configuredFontName, Action<string> log, out string tierUsed)
        {
            var tier1 = TryCreateTier1(env.TmpFontAssetType, fontPath, log);
            if (!FontReflectionOps.IsUnityNull(tier1))
            {
                if (VerifyCanRenderCjk(env, tier1)) { tierUsed = "tier1"; return tier1; }
                FontReflectionOps.SafeLog(log, "font fallback: Tier 1 asset failed CJK TryAddCharacters check; destroying and falling back");
                DestroyUnityObject(env, tier1);
            }

            if (env.UnityFontType == null)
            {
                tierUsed = "none";
                FontReflectionOps.SafeLog(log, "font fallback: Tier 1 absent and UnityEngine.Font unavailable");
                return null;
            }

            var font = CreateUnityFont(env, fontPath, configuredFontName, log);
            if (FontReflectionOps.IsUnityNull(font))
            {
                tierUsed = "none";
                FontReflectionOps.SafeLog(log, "font fallback: failed to create UnityEngine.Font for " + Path.GetFileName(fontPath));
                return null;
            }
            FontReflectionOps.MarkPersistent(env, font);

            var tier2 = TryCreateTier2(env.TmpFontAssetType, env.UnityFontType, font, log);
            if (!FontReflectionOps.IsUnityNull(tier2) && !VerifyCanRenderCjk(env, tier2))
            {
                FontReflectionOps.SafeLog(log, "font fallback: Tier 2 asset failed CJK TryAddCharacters check; destroying");
                DestroyUnityObject(env, tier2);
                tier2 = null;
            }
            if (FontReflectionOps.IsUnityNull(tier2))
            {
                DestroyUnityObject(env, font);
                tierUsed = "none";
                return null;
            }
            tierUsed = "tier2";
            return tier2;
        }

        internal static bool VerifyCanRenderCjk(FontFallback.RuntimeEnv env, object fontAsset)
        {
            if (FontReflectionOps.IsUnityNull(fontAsset)) return false;
            var targetType = (env != null && env.TmpFontAssetType != null) ? env.TmpFontAssetType : fontAsset.GetType();
            MethodInfo twoArg = null, threeArg = null, oneArg = null;
            foreach (var m in targetType.GetMethods(FontReflectionOps.InstanceFlags))
            {
                if (m.Name != "TryAddCharacters" || m.ReturnType != typeof(bool)) continue;
                var p = m.GetParameters();
                if (p.Length == 2 && p[0].ParameterType == typeof(string) && p[1].ParameterType == typeof(string).MakeByRefType())
                {
                    twoArg = m;
                    break;
                }
                if (p.Length == 3 && p[0].ParameterType == typeof(string) && p[1].ParameterType == typeof(string).MakeByRefType() && p[2].ParameterType == typeof(bool))
                    threeArg = m;
                else if (p.Length == 1 && p[0].ParameterType == typeof(string))
                    oneArg = m;
            }

            var target = twoArg ?? threeArg ?? oneArg;
            if (target == null) return true;

            try
            {
                var p = target.GetParameters();
                object[] args = p.Length == 2
                    ? new object[] { "\u4E2D", null }
                    : (p.Length == 3 ? new object[] { "\u4E2D", null, false } : new object[] { "\u4E2D" });
                var result = target.Invoke(fontAsset, args);
                if (result is bool && !(bool)result) return false;
                return true;
            }
            catch
            {
                return true;
            }
        }

        internal static bool SubscribeSceneLoaded(FontFallback.RuntimeEnv env, MethodInfo openHandler, Action<string> log)
        {
            if (env == null || env.SceneManagerType == null || openHandler == null) return false;
            try
            {
                MethodInfo addMethod = null;
                var ev = env.SceneManagerType.GetEvent("sceneLoaded", FontReflectionOps.StaticFlags);
                if (ev != null) addMethod = ev.GetAddMethod(true);
                if (addMethod == null) addMethod = env.SceneManagerType.GetMethod("add_sceneLoaded", FontReflectionOps.StaticFlags);

                var prop = env.SceneManagerType.GetProperty("sceneLoaded", FontReflectionOps.StaticFlags);
                Type handlerType = null;
                if (addMethod != null && addMethod.GetParameters().Length == 1)
                    handlerType = addMethod.GetParameters()[0].ParameterType;
                else if (prop != null && prop.CanWrite)
                    handlerType = prop.PropertyType;
                if (handlerType == null || !handlerType.IsGenericType) return false;

                var genArgs = handlerType.GetGenericArguments();
                if (genArgs.Length != 2) return false;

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
                if (handlerArg == null) return false;

                if (addMethod != null)
                {
                    try
                    {
                        addMethod.Invoke(null, new[] { handlerArg });
                        return true;
                    }
                    catch (Exception addErr)
                    {
                        if (prop == null || !prop.CanWrite)
                        {
                            FontReflectionOps.SafeLog(log, "font fallback: sceneLoaded subscribe failed: " + FontReflectionOps.Unwrap(addErr).Message);
                            return false;
                        }
                    }
                }

                if (prop != null && prop.CanWrite)
                {
                    var current = prop.CanRead ? prop.GetValue(null, null) : null;
                    var combined = CombineSceneLoadedHandler(current, handlerArg, handlerType, log);
                    if (combined != null)
                    {
                        prop.SetValue(null, combined, null);
                        return true;
                    }
                }
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(log, "font fallback: sceneLoaded subscribe failed: " + FontReflectionOps.Unwrap(error).Message);
            }
            return false;
        }

        internal static object CombineSceneLoadedHandler(object current, object added, Type handlerType, Action<string> log)
        {
            if (FontReflectionOps.IsUnityNull(current)) return added;
            if (current is Delegate && added is Delegate)
                return Delegate.Combine((Delegate)current, (Delegate)added);
            var addOp = handlerType.GetMethod("op_Addition", FontReflectionOps.StaticFlags, null, new[] { handlerType, handlerType }, null);
            if (addOp != null)
            {
                try
                {
                    var res = addOp.Invoke(null, new[] { current, added });
                    if (res != null) return res;
                }
                catch { }
            }
            var il2cppDelegateType = FontReflectionOps.FindType("Il2CppSystem.Delegate", "Il2Cppmscorlib", "Il2CppSystem.Private.CoreLib");
            if (il2cppDelegateType != null)
            {
                var combine = il2cppDelegateType.GetMethod("Combine", FontReflectionOps.StaticFlags, null, new[] { il2cppDelegateType, il2cppDelegateType }, null);
                if (combine != null)
                {
                    try
                    {
                        var merged = combine.Invoke(null, new[] { current, added });
                        var cast = FontReflectionOps.CastToType(merged, handlerType);
                        if (cast != null) return cast;
                    }
                    catch { }
                }
            }
            FontReflectionOps.SafeLog(log, "font fallback: could not combine with existing sceneLoaded handler; preserving existing listeners");
            return null;
        }

        private static bool IsPureAscii(string text)
        {
            if (String.IsNullOrEmpty(text)) return false;
            for (int i = 0; i < text.Length; ++i)
            {
                if (text[i] > 0x7F) return false;
            }
            return true;
        }

        private static bool HasSourceFontFilePathMember(Type tmpFontAssetType)
        {
            if (tmpFontAssetType == null) return false;
            return tmpFontAssetType.GetField("m_SourceFontFilePath", FontReflectionOps.InstanceFlags) != null
                || tmpFontAssetType.GetProperty("m_SourceFontFilePath", FontReflectionOps.InstanceFlags) != null;
        }

        private static void DestroyUnityObject(FontFallback.RuntimeEnv env, object obj)
        {
            if (FontReflectionOps.IsUnityNull(obj) || env == null || env.UnityObjectType == null) return;
            try
            {
                foreach (var name in new[] { "Destroy", "DestroyImmediate" })
                {
                    foreach (var m in env.UnityObjectType.GetMethods(FontReflectionOps.StaticFlags))
                    {
                        if (m.Name != name) continue;
                        var p = m.GetParameters();
                        if (p.Length == 1 && p[0].ParameterType.IsInstanceOfType(obj))
                        {
                            m.Invoke(null, new[] { obj });
                            return;
                        }
                    }
                }
            }
            catch { }
        }

        private static object TryCreateTier1(Type tmpFontAssetType, string fontPath, Action<string> log)
        {
            if (!IsPureAscii(fontPath))
            {
                FontReflectionOps.SafeLog(log, "font fallback: skipping Tier 1 (non-ASCII path); using Tier 2");
                return null;
            }
            if (!HasSourceFontFilePathMember(tmpFontAssetType))
            {
                FontReflectionOps.SafeLog(log, "font fallback: skipping Tier 1 (m_SourceFontFilePath absent); using Tier 2");
                return null;
            }

            MethodInfo best = null;
            int bestParams = -1;
            foreach (var method in tmpFontAssetType.GetMethods(FontReflectionOps.StaticFlags))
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
                args[1] = 0;
                args[2] = 90;
                args[3] = 9;
                args[4] = FontReflectionOps.ParseEnum(p[4].ParameterType, "SDFAA", 4165);
                args[5] = 1024;
                args[6] = 1024;
                if (p.Length >= 8) args[7] = FontReflectionOps.ParseEnum(p[7].ParameterType, "Dynamic", 1);
                if (p.Length >= 9) args[8] = true;
                return best.Invoke(null, args);
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(log, "font fallback: Tier 1 CreateFontAsset(string) failed: " + FontReflectionOps.Unwrap(error).Message);
                return null;
            }
        }

        private static object TryCreateTier2(Type tmpFontAssetType, Type unityFontType, object font, Action<string> log)
        {
            MethodInfo best8 = null, best7 = null, best1 = null;
            foreach (var method in tmpFontAssetType.GetMethods(FontReflectionOps.StaticFlags))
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
                FontReflectionOps.SafeLog(log, "font fallback: no compatible TMP_FontAsset.CreateFontAsset(Font, ...) overload found");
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
                    args[1] = 90;
                    args[2] = 9;
                    args[3] = FontReflectionOps.ParseEnum(p[3].ParameterType, "SDFAA", 4165);
                    args[4] = 1024;
                    args[5] = 1024;
                    if (p.Length >= 7) args[6] = FontReflectionOps.ParseEnum(p[6].ParameterType, "Dynamic", 1);
                    if (p.Length >= 8) args[7] = true;
                }
                return target.Invoke(null, args);
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(log, "font fallback: Tier 2 CreateFontAsset(Font) failed: " + FontReflectionOps.Unwrap(error).Message);
                return null;
            }
        }

        private static object CreateUnityFont(FontFallback.RuntimeEnv env, string fontPath, string configuredFontName, Action<string> log)
        {
            var fontType = env.UnityFontType;
            var pathCtor = fontType.GetConstructor(BindingFlags.Public | BindingFlags.Instance, null, new[] { typeof(string) }, null);
            if (pathCtor != null)
            {
                try
                {
                    var font = pathCtor.Invoke(new object[] { fontPath });
                    if (!FontReflectionOps.IsUnityNull(font)) return font;
                }
                catch (Exception error)
                {
                    FontReflectionOps.SafeLog(log, "font fallback: Font(string) ctor failed: " + FontReflectionOps.Unwrap(error).Message);
                }
            }

            if (env.CreateFontFromPathFallback != null)
            {
                try
                {
                    var font = env.CreateFontFromPathFallback(fontType, fontPath);
                    if (!FontReflectionOps.IsUnityNull(font)) return font;
                }
                catch (Exception error)
                {
                    FontReflectionOps.SafeLog(log, "font fallback: Font icall seam failed: " + FontReflectionOps.Unwrap(error).Message);
                }
            }
            else
            {
                var il2cppFont = CreateIl2CppFontViaIcall(env, fontPath, log);
                if (!FontReflectionOps.IsUnityNull(il2cppFont)) return il2cppFont;
            }

            return CreateOsDynamicFont(fontType, configuredFontName, log);
        }

        private static object CreateIl2CppFontViaIcall(FontFallback.RuntimeEnv env, string fontPath, Action<string> log)
        {
            if (env.Il2CppRuntimeType == null || env.Il2CppClassPointerStoreGeneric == null) return null;
            try
            {
                var storeType = env.Il2CppClassPointerStoreGeneric.MakeGenericType(env.UnityFontType);
                var nativeClassField = storeType.GetField("NativeClassPtr", FontReflectionOps.StaticFlags);
                if (nativeClassField == null) return null;
                var classPtr = (IntPtr)nativeClassField.GetValue(null);
                if (classPtr == IntPtr.Zero) return null;

                var objNew = env.Il2CppRuntimeType.GetMethod("il2cpp_object_new", FontReflectionOps.StaticFlags, null, new[] { typeof(IntPtr) }, null);
                var resolveIcall = env.Il2CppRuntimeType.GetMethod("il2cpp_resolve_icall", FontReflectionOps.StaticFlags, null, new[] { typeof(string) }, null);
                var toIl2CppStr = env.Il2CppRuntimeType.GetMethod("ManagedStringToIl2Cpp", FontReflectionOps.StaticFlags, null, new[] { typeof(string) }, null);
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
                FontReflectionOps.SafeLog(log, "font fallback: IL2CPP Internal_CreateFontFromPath failed: " + FontReflectionOps.Unwrap(error).Message);
                return null;
            }
        }

        private static object CreateOsDynamicFont(Type fontType, string configuredFontName, Action<string> log)
        {
            var method = fontType.GetMethod("CreateDynamicFontFromOSFont", FontReflectionOps.StaticFlags, null, new[] { typeof(string), typeof(int) }, null);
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
                    if (!FontReflectionOps.IsUnityNull(font)) return font;
                }
                catch (Exception error)
                {
                    FontReflectionOps.SafeLog(log, "font fallback: CreateDynamicFontFromOSFont(" + name + ") failed: " + FontReflectionOps.Unwrap(error).Message);
                }
            }
            return null;
        }

        private static object ConvertToIl2CppDelegate(Type delegateSupportType, Type targetHandlerType, Delegate clrDelegate)
        {
            if (delegateSupportType != null)
            {
                foreach (var method in delegateSupportType.GetMethods(FontReflectionOps.StaticFlags))
                {
                    if (method.Name == "ConvertDelegate" && method.IsGenericMethodDefinition && method.GetParameters().Length == 1)
                        return method.MakeGenericMethod(targetHandlerType).Invoke(null, new object[] { clrDelegate });
                }
            }
            var implicitOp = targetHandlerType.GetMethod("op_Implicit", FontReflectionOps.StaticFlags, null, new[] { clrDelegate.GetType() }, null);
            return implicitOp != null ? implicitOp.Invoke(null, new object[] { clrDelegate }) : null;
        }
    }
}
