using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;

namespace UnityTools
{
    public sealed class FontProbeResult
    {
        public bool Verified;
        public int MatchedCount;
        public int TotalProbes;
        public string Reason;
    }

    // 多阶梯动态字体资产工厂（TMP_FontAsset 与 TextCore.Text.FontAsset 共用）：
    // - 48pt / 5px pad / 2048x2048（按 SystemInfo.maxTextureSize 钳制，min 512）+ 多图集支持；
    // - Tier 1 路径直建（支持 .ttc faceIndex） + Tier 2 UnityEngine.Font / IL2CPP icall / OS 数组回退；
    // - 诚实多探针字形验证（缺方法或异常一律判定 Verified=false，绝不假通过）。
    internal static class FontAssetFactory
    {
        internal const int DefaultSamplingPointSize = 48;
        internal const int DefaultAtlasPadding = 5;
        internal const int DefaultAtlasSize = 2048;
        internal const int MinAtlasSize = 512;

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void InternalCreateFontFromPathDelegate(IntPtr self, IntPtr path);

        private static readonly Dictionary<Type, PropertyInfo> _maxTexSizePropCache = new Dictionary<Type, PropertyInfo>();
        private static readonly Dictionary<Type, bool> _fontEngineProbeCache = new Dictionary<Type, bool>();

        internal static void ResetCaches()
        {
            _maxTexSizePropCache.Clear();
            _fontEngineProbeCache.Clear();
        }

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
            if (env.TmpTextType == null) env.TmpTextType = FontReflectionOps.FindType("TMPro.TMP_Text", "Unity.TextMeshPro", "Assembly-CSharp");
            if (env.TmpSubMeshUiType == null) env.TmpSubMeshUiType = FontReflectionOps.FindType("TMPro.TMP_SubMeshUI", "Unity.TextMeshPro", "Assembly-CSharp");
            if (env.TmpEventManagerType == null) env.TmpEventManagerType = FontReflectionOps.FindType("TMPro.TMPro_EventManager", "Unity.TextMeshPro", "Assembly-CSharp");
            if (env.TmpFontAssetUtilitiesType == null) env.TmpFontAssetUtilitiesType = FontReflectionOps.FindType("TMPro.TMP_FontAssetUtilities", "Unity.TextMeshPro", "Assembly-CSharp");
            if (env.UguiTextType == null) env.UguiTextType = FontReflectionOps.FindType("UnityEngine.UI.Text", "UnityEngine.UI", "Assembly-CSharp");
            if (env.TextCoreFontAssetType == null) env.TextCoreFontAssetType = FontReflectionOps.FindType("UnityEngine.TextCore.Text.FontAsset", "UnityEngine.TextCoreTextEngineModule", "UnityEngine.TextCoreModule", "UnityEngine");
            if (env.PanelTextSettingsType == null) env.PanelTextSettingsType = FontReflectionOps.FindType("UnityEngine.UIElements.PanelTextSettings", "UnityEngine.UIElementsModule", "UnityEngine");
            if (env.UnityFontType == null) env.UnityFontType = FontReflectionOps.FindType("UnityEngine.Font", "UnityEngine.TextRenderingModule", "UnityEngine");
            if (env.UnityObjectType == null) env.UnityObjectType = FontReflectionOps.FindType("UnityEngine.Object", "UnityEngine.CoreModule", "UnityEngine");
            if (env.MaterialType == null) env.MaterialType = FontReflectionOps.FindType("UnityEngine.Material", "UnityEngine.CoreModule", "UnityEngine");
            if (env.ShaderType == null) env.ShaderType = FontReflectionOps.FindType("UnityEngine.Shader", "UnityEngine.CoreModule", "UnityEngine");
            if (env.ResourcesType == null) env.ResourcesType = FontReflectionOps.FindType("UnityEngine.Resources", "UnityEngine.CoreModule", "UnityEngine");
            if (env.SceneManagerType == null) env.SceneManagerType = FontReflectionOps.FindType("UnityEngine.SceneManagement.SceneManager", "UnityEngine.CoreModule", "UnityEngine");
            if (env.SystemInfoType == null) env.SystemInfoType = FontReflectionOps.FindType("UnityEngine.SystemInfo", "UnityEngine.CoreModule", "UnityEngine");
            if (env.FontEngineType == null) env.FontEngineType = FontReflectionOps.FindType("UnityEngine.TextCore.LowLevel.FontEngine", "UnityEngine.TextCoreFontEngineModule", "UnityEngine.TextCoreModule", "UnityEngine");
            if (env.Il2CppTypeHelper == null) env.Il2CppTypeHelper = FontReflectionOps.FindType("Il2CppInterop.Runtime.Il2CppType", "Il2CppInterop.Runtime");
            if (env.Il2CppRuntimeType == null) env.Il2CppRuntimeType = FontReflectionOps.FindType("Il2CppInterop.Runtime.IL2CPP", "Il2CppInterop.Runtime");
            if (env.Il2CppClassPointerStoreGeneric == null) env.Il2CppClassPointerStoreGeneric = FontReflectionOps.FindType("Il2CppInterop.Runtime.Il2CppClassPointerStore`1", "Il2CppInterop.Runtime");
            if (env.DelegateSupportType == null) env.DelegateSupportType = FontReflectionOps.FindType("Il2CppInterop.Runtime.DelegateSupport", "Il2CppInterop.Runtime");
        }

        internal static int ResolveAtlasSize(FontFallback.RuntimeEnv env)
        {
            var sysInfoType = (env != null && env.SystemInfoType != null)
                ? env.SystemInfoType
                : FontReflectionOps.FindType("UnityEngine.SystemInfo", "UnityEngine.CoreModule", "UnityEngine");
            if (sysInfoType == null) return DefaultAtlasSize;

            PropertyInfo prop;
            if (!_maxTexSizePropCache.TryGetValue(sysInfoType, out prop))
            {
                prop = sysInfoType.GetProperty("maxTextureSize", FontReflectionOps.StaticFlags);
                _maxTexSizePropCache[sysInfoType] = prop;
            }
            if (prop == null || !prop.CanRead) return DefaultAtlasSize;
            var getter = prop.GetGetMethod(true);
            if (getter == null || !UnsafeInteropGuard.IsSafe(getter)) return DefaultAtlasSize;

            try
            {
                var raw = prop.GetValue(null, null);
                if (raw == null) return DefaultAtlasSize;
                int maxTex = Convert.ToInt32(raw);
                if (maxTex <= 0 || maxTex >= DefaultAtlasSize) return DefaultAtlasSize;
                if (maxTex >= 1024) return 1024;
                return MinAtlasSize;
            }
            catch
            {
                return DefaultAtlasSize;
            }
        }

        internal static bool ProbeFontEngineLoadFontFace(FontFallback.RuntimeEnv env)
        {
            var feType = (env != null && env.FontEngineType != null)
                ? env.FontEngineType
                : FontReflectionOps.FindType("UnityEngine.TextCore.LowLevel.FontEngine", "UnityEngine.TextCoreFontEngineModule", "UnityEngine.TextCoreModule", "UnityEngine");
            if (feType == null) return false;

            bool cached;
            if (_fontEngineProbeCache.TryGetValue(feType, out cached)) return cached;

            bool found = false;
            try
            {
                foreach (var m in feType.GetMethods(FontReflectionOps.StaticFlags))
                {
                    if (m.Name != "LoadFontFace") continue;
                    var p = m.GetParameters();
                    if (p.Length == 3 && p[0].ParameterType == typeof(string) && p[1].ParameterType == typeof(int) && p[2].ParameterType == typeof(int))
                    {
                        found = true;
                        break;
                    }
                    if (p.Length == 2 && p[0].ParameterType == typeof(string) && p[1].ParameterType == typeof(int))
                    {
                        found = true;
                        break;
                    }
                }
            }
            catch
            {
                found = false;
            }
            _fontEngineProbeCache[feType] = found;
            return found;
        }

        internal static string GetProbeCharsForRole(string role)
        {
            if (String.Equals(role, "script-jp", StringComparison.OrdinalIgnoreCase))
                return "\u3042\u306E\u6F22"; // あの漢
            if (String.Equals(role, "script-kr", StringComparison.OrdinalIgnoreCase))
                return "\uD55C\uAE00"; // 한글
            if (String.Equals(role, "symbols", StringComparison.OrdinalIgnoreCase))
                return "\u2661\u2605\u2606\u266A\u266B"; // ♡★☆♪♫
            return "\u4E2D\u5BF9\u7E41\u306E\u2500\u3002"; // 中对繁の─。
        }

        internal static object CreateFallbackAsset(FontFallback.RuntimeEnv env, string fontPath, string configuredFontName, Action<string> log, out string tierUsed)
        {
            FontProbeResult probe;
            var candidate = new FontCandidate { Path = fontPath, FaceIndex = 0, Role = "primary" };
            return CreateFallbackAssetForType(env, env != null ? env.TmpFontAssetType : null, candidate, configuredFontName, log, out tierUsed, out probe);
        }

        internal static object CreateFallbackAssetForType(
            FontFallback.RuntimeEnv env,
            Type assetType,
            FontCandidate candidate,
            string configuredFontName,
            Action<string> log,
            out string tierUsed,
            out FontProbeResult probe)
        {
            tierUsed = "none";
            probe = new FontProbeResult { Verified = false, Reason = "uninitialized" };
            if (env == null || assetType == null || candidate == null || String.IsNullOrEmpty(candidate.Path))
            {
                probe.Reason = "invalid-input";
                return null;
            }

            int atlasSize = ResolveAtlasSize(env);
            int pointSize = DefaultSamplingPointSize;
            int padding = DefaultAtlasPadding;
            bool requireSourcePathMember = assetType == env.TmpFontAssetType;

            var tier1 = TryCreateTier1(assetType, candidate.Path, candidate.FaceIndex, pointSize, padding, atlasSize, requireSourcePathMember, log);
            if (!FontReflectionOps.IsUnityNull(tier1))
            {
                EnableMultiAtlasSupport(tier1);
                if (VerifyAssetGlyphs(env, tier1, candidate.Role, out probe))
                {
                    tierUsed = "tier1-path";
                    return tier1;
                }
                FontReflectionOps.SafeLog(log, "font fallback: Tier 1 asset failed glyph verification (" + probe.Reason + "); destroying and falling back");
                DestroyUnityObject(env, tier1);
            }

            if (env.UnityFontType == null)
            {
                tierUsed = "none";
                if (probe == null || probe.Reason == "uninitialized") probe = new FontProbeResult { Verified = false, Reason = "unity-font-unavailable" };
                FontReflectionOps.SafeLog(log, "font fallback: Tier 1 absent/failed and UnityEngine.Font unavailable");
                return null;
            }

            var font = CreateUnityFont(env, candidate.Path, candidate.Role, configuredFontName, log);
            if (FontReflectionOps.IsUnityNull(font))
            {
                tierUsed = "none";
                probe = new FontProbeResult { Verified = false, Reason = "unity-font-create-failed" };
                FontReflectionOps.SafeLog(log, "font fallback: failed to create UnityEngine.Font for " + Path.GetFileName(candidate.Path));
                return null;
            }
            FontReflectionOps.MarkPersistent(env, font);

            var tier2 = TryCreateTier2(assetType, env.UnityFontType, font, pointSize, padding, atlasSize, log);
            bool tier2VerifyFailed = false;
            if (!FontReflectionOps.IsUnityNull(tier2))
            {
                EnableMultiAtlasSupport(tier2);
                if (!VerifyAssetGlyphs(env, tier2, candidate.Role, out probe))
                {
                    tier2VerifyFailed = true;
                    FontReflectionOps.SafeLog(log, "font fallback: Tier 2 asset failed glyph verification (" + probe.Reason + "); destroying");
                    DestroyUnityObject(env, tier2);
                    tier2 = null;
                }
            }
            if (FontReflectionOps.IsUnityNull(tier2))
            {
                DestroyUnityObject(env, font);
                tierUsed = "none";
                if (!tier2VerifyFailed)
                    probe = new FontProbeResult { Verified = false, Reason = "tier2-create-failed" };
                return null;
            }
            tierUsed = "tier2-font";
            return tier2;
        }

        internal static bool VerifyCanRenderCjk(FontFallback.RuntimeEnv env, object fontAsset)
        {
            FontProbeResult probe;
            return VerifyAssetGlyphs(env, fontAsset, "primary", out probe);
        }

        internal static bool VerifyAssetGlyphs(FontFallback.RuntimeEnv env, object fontAsset, string role, out FontProbeResult result)
        {
            var probes = GetProbeCharsForRole(role);
            result = new FontProbeResult
            {
                Verified = false,
                MatchedCount = 0,
                TotalProbes = probes.Length,
                Reason = "null-asset"
            };
            if (FontReflectionOps.IsUnityNull(fontAsset)) return false;

            var targetType = fontAsset.GetType();
            MethodInfo twoArg = null, threeArg = null, oneArg = null;
            MethodInfo hasChar3Char = null, hasChar3Int = null, hasChar2Char = null, hasChar1Char = null;

            foreach (var m in targetType.GetMethods(FontReflectionOps.InstanceFlags))
            {
                if (m.ReturnType != typeof(bool)) continue;
                if (m.Name == "TryAddCharacters")
                {
                    var p = m.GetParameters();
                    if (p.Length == 2 && p[0].ParameterType == typeof(string) && p[1].ParameterType == typeof(string).MakeByRefType())
                        twoArg = m;
                    else if (p.Length == 3 && p[0].ParameterType == typeof(string) && p[1].ParameterType == typeof(string).MakeByRefType() && p[2].ParameterType == typeof(bool))
                        threeArg = m;
                    else if (p.Length == 1 && p[0].ParameterType == typeof(string))
                        oneArg = m;
                }
                else if (m.Name == "HasCharacter")
                {
                    var p = m.GetParameters();
                    if (p.Length == 3 && p[1].ParameterType == typeof(bool) && p[2].ParameterType == typeof(bool))
                    {
                        if (p[0].ParameterType == typeof(char)) hasChar3Char = m;
                        else if (p[0].ParameterType == typeof(int) || p[0].ParameterType == typeof(uint)) hasChar3Int = m;
                    }
                    else if (p.Length == 2 && p[0].ParameterType == typeof(char) && p[1].ParameterType == typeof(bool))
                        hasChar2Char = m;
                    else if (p.Length == 1 && p[0].ParameterType == typeof(char))
                        hasChar1Char = m;
                }
            }

            var tryAddTarget = twoArg ?? threeArg ?? oneArg;
            var hasCharTarget = hasChar3Char ?? hasChar3Int ?? hasChar2Char ?? hasChar1Char;
            if (tryAddTarget == null && hasCharTarget == null)
            {
                result.Reason = "no-verify-method";
                return false;
            }

            int matched = 0;
            bool requiresCjkIdeograph = String.IsNullOrEmpty(role)
                || String.Equals(role, "primary", StringComparison.OrdinalIgnoreCase)
                || String.Equals(role, "cjk-wide", StringComparison.OrdinalIgnoreCase);
            bool matchedCjkIdeograph = false;
            try
            {
                if (tryAddTarget != null && !UnsafeInteropGuard.IsSafe(tryAddTarget)) tryAddTarget = null;
                if (hasCharTarget != null && !UnsafeInteropGuard.IsSafe(hasCharTarget)) hasCharTarget = null;
                if (tryAddTarget == null && hasCharTarget == null)
                {
                    result.Reason = "verify-method-unsafe";
                    return false;
                }
                if (tryAddTarget != null)
                {
                    var p = tryAddTarget.GetParameters();
                    if (p.Length == 2 || p.Length == 3)
                    {
                        object[] args = p.Length == 2
                            ? new object[] { probes, null }
                            : new object[] { probes, null, false };
                        var retObj = tryAddTarget.Invoke(fontAsset, args);
                        bool ret = retObj is bool && (bool)retObj;
                        var missing = args[1] as string;
                        if (ret && String.IsNullOrEmpty(missing))
                        {
                            matched = probes.Length;
                            matchedCjkIdeograph = true;
                        }
                        else if (!String.IsNullOrEmpty(missing))
                        {
                            for (int i = 0; i < probes.Length; ++i)
                            {
                                if (missing.IndexOf(probes[i]) < 0)
                                {
                                    ++matched;
                                    if (IsCjkIdeograph(probes[i])) matchedCjkIdeograph = true;
                                }
                            }
                        }
                        else
                        {
                            matched = ret ? probes.Length : 0;
                            matchedCjkIdeograph = ret;
                        }
                    }
                    else
                    {
                        var allOkObj = tryAddTarget.Invoke(fontAsset, new object[] { probes });
                        if (allOkObj is bool && (bool)allOkObj)
                        {
                            matched = probes.Length;
                            matchedCjkIdeograph = true;
                        }
                        else
                        {
                            for (int i = 0; i < probes.Length; ++i)
                            {
                                var singleOk = tryAddTarget.Invoke(fontAsset, new object[] { probes[i].ToString() });
                                if (singleOk is bool && (bool)singleOk)
                                {
                                    ++matched;
                                    if (IsCjkIdeograph(probes[i])) matchedCjkIdeograph = true;
                                }
                            }
                        }
                    }
                }
                else
                {
                    var p = hasCharTarget.GetParameters();
                    for (int i = 0; i < probes.Length; ++i)
                    {
                        object chArg = p[0].ParameterType == typeof(char)
                            ? (object)probes[i]
                            : (p[0].ParameterType == typeof(uint) ? (object)(uint)probes[i] : (object)(int)probes[i]);
                        object[] args = p.Length == 3
                            ? new[] { chArg, false, true }
                            : (p.Length == 2 ? new[] { chArg, false } : new[] { chArg });
                        var okObj = hasCharTarget.Invoke(fontAsset, args);
                        if (okObj is bool && (bool)okObj)
                        {
                            ++matched;
                            if (IsCjkIdeograph(probes[i])) matchedCjkIdeograph = true;
                        }
                    }
                }
            }
            catch (Exception error)
            {
                result.Reason = "verify-exception:" + FontReflectionOps.Unwrap(error).GetType().Name;
                return false;
            }

            result.MatchedCount = matched;
            if (matched <= 0)
            {
                result.Reason = "all-probes-missing";
                return false;
            }
            if (requiresCjkIdeograph && !matchedCjkIdeograph)
            {
                result.Reason = "no-cjk-ideograph-matched";
                return false;
            }

            // If characterLookupTable exists on the runtime type, require it to be non-null and non-empty!
            if (FontReflectionOps.GetMemberDeclaredType(targetType, "characterLookupTable") != null)
            {
                var lookupTable = FontReflectionOps.GetMemberValue(fontAsset, "characterLookupTable");
                if (lookupTable == null || FontReflectionOps.GetCollectionCount(lookupTable) == 0)
                {
                    result.Reason = "empty-character-lookup-table";
                    return false;
                }
            }

            // If atlasTexture / atlasTextures member exists on the runtime type, verify at least one live atlas texture!
            if (FontReflectionOps.GetMemberDeclaredType(targetType, "atlasTexture") != null
                || FontReflectionOps.GetMemberDeclaredType(targetType, "atlasTextures") != null)
            {
                var atlasTex = FontReflectionOps.GetAtlasTexture(fontAsset);
                if (FontReflectionOps.IsUnityNull(atlasTex))
                {
                    result.Reason = "null-atlas-texture";
                    return false;
                }
            }

            result.Verified = true;
            result.Reason = "ok";
            return true;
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

                if (addMethod != null && UnsafeInteropGuard.IsSafe(addMethod))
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

                if (prop != null && prop.CanWrite && UnsafeInteropGuard.IsSafe(prop.GetSetMethod(true)))
                {
                    var current = (prop.CanRead && UnsafeInteropGuard.IsSafe(prop.GetGetMethod(true))) ? prop.GetValue(null, null) : null;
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
            if (addOp != null && UnsafeInteropGuard.IsSafe(addOp))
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
                if (combine != null && UnsafeInteropGuard.IsSafe(combine))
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

        internal static object CreateUnityFont(FontFallback.RuntimeEnv env, string fontPath, string role, string configuredFontName, Action<string> log)
        {
            if (env == null || env.UnityFontType == null) return null;
            var fontType = env.UnityFontType;
            var pathCtor = fontType.GetConstructor(BindingFlags.Public | BindingFlags.Instance, null, new[] { typeof(string) }, null);
            if (pathCtor != null && UnsafeInteropGuard.IsSafe(pathCtor) && !String.IsNullOrEmpty(fontPath))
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

            if (!String.IsNullOrEmpty(fontPath))
            {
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
            }

            return CreateOsDynamicFont(fontType, fontPath, role, configuredFontName, log);
        }

        private static bool IsCjkIdeograph(char ch)
        {
            return ch >= '\u4E00' && ch <= '\u9FFF';
        }

        private static void EnableMultiAtlasSupport(object fontAsset)
        {
            if (FontReflectionOps.IsUnityNull(fontAsset)) return;
            try { FontReflectionOps.SetMemberValue(fontAsset, "isMultiAtlasTexturesEnabled", true); }
            catch { }
        }

        private static bool HasSourceFontFilePathMember(Type fontAssetType)
        {
            if (fontAssetType == null) return false;
            return fontAssetType.GetField("m_SourceFontFilePath", FontReflectionOps.InstanceFlags) != null
                || fontAssetType.GetProperty("m_SourceFontFilePath", FontReflectionOps.InstanceFlags) != null;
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
                        if (p.Length == 1 && p[0].ParameterType.IsInstanceOfType(obj) && UnsafeInteropGuard.IsSafe(m))
                        {
                            m.Invoke(null, new[] { obj });
                            return;
                        }
                    }
                }
            }
            catch { }
        }

        private static object TryCreateTier1(
            Type assetType,
            string fontPath,
            int faceIndex,
            int pointSize,
            int padding,
            int atlasSize,
            bool requireSourcePathMember,
            Action<string> log)
        {
            if (!FontReflectionOps.IsPureAscii(fontPath))
            {
                FontReflectionOps.SafeLog(log, "font fallback: skipping Tier 1 (non-ASCII path); using Tier 2");
                return null;
            }
            if (requireSourcePathMember && !HasSourceFontFilePathMember(assetType))
            {
                FontReflectionOps.SafeLog(log, "font fallback: skipping Tier 1 (m_SourceFontFilePath absent); using Tier 2");
                return null;
            }

            MethodInfo best = null;
            int bestParams = -1;
            foreach (var method in assetType.GetMethods(FontReflectionOps.StaticFlags))
            {
                if (method.Name != "CreateFontAsset" || !UnsafeInteropGuard.IsSafe(method)) continue;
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
                args[1] = faceIndex;
                args[2] = pointSize;
                args[3] = padding;
                args[4] = FontReflectionOps.ParseEnum(p[4].ParameterType, "SDFAA", 4165);
                args[5] = atlasSize;
                args[6] = atlasSize;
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

        private static object TryCreateTier2(
            Type assetType,
            Type unityFontType,
            object font,
            int pointSize,
            int padding,
            int atlasSize,
            Action<string> log)
        {
            MethodInfo best8 = null, best7 = null, best1 = null;
            foreach (var method in assetType.GetMethods(FontReflectionOps.StaticFlags))
            {
                if (method.Name != "CreateFontAsset" || !UnsafeInteropGuard.IsSafe(method)) continue;
                var p = method.GetParameters();
                if (p.Length == 0 || !p[0].ParameterType.IsAssignableFrom(unityFontType)) continue;
                if (p.Length == 8 && p[1].ParameterType == typeof(int)) best8 = method;
                else if (p.Length == 7 && p[1].ParameterType == typeof(int)) best7 = method;
                else if (p.Length == 1) best1 = method;
            }

            var target = best8 ?? best7 ?? best1;
            if (target == null)
            {
                FontReflectionOps.SafeLog(log, "font fallback: no compatible CreateFontAsset(Font, ...) overload found on " + assetType.Name);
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
                    args[1] = pointSize;
                    args[2] = padding;
                    args[3] = FontReflectionOps.ParseEnum(p[3].ParameterType, "SDFAA", 4165);
                    args[4] = atlasSize;
                    args[5] = atlasSize;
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
                if (!UnsafeInteropGuard.IsSafe(objNew) || !UnsafeInteropGuard.IsSafe(resolveIcall)
                    || !UnsafeInteropGuard.IsSafe(toIl2CppStr) || !UnsafeInteropGuard.IsSafe(ptrCtor))
                    return null;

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

        private static object CreateOsDynamicFont(Type fontType, string fontPath, string role, string configuredFontName, Action<string> log)
        {
            var candidates = new List<string>();
            var mapped = FontPathResolver.MapFileNameToOsFontName(fontPath);
            bool isPrimary = String.IsNullOrEmpty(role) || String.Equals(role, "primary", StringComparison.OrdinalIgnoreCase);

            if (isPrimary && !String.IsNullOrEmpty(configuredFontName)) AddUniqueName(candidates, configuredFontName);
            if (!String.IsNullOrEmpty(mapped)) AddUniqueName(candidates, mapped);
            if (isPrimary)
            {
                AddUniqueName(candidates, "Maple Mono NF CN");
                AddUniqueName(candidates, "Microsoft YaHei");
                AddUniqueName(candidates, "SimHei");
            }
            if (candidates.Count == 0) return null;

            // Array overload FIRST: CreateDynamicFontFromOSFont(string[], int)
            var arrayMethod = fontType.GetMethod("CreateDynamicFontFromOSFont", FontReflectionOps.StaticFlags, null, new[] { typeof(string[]), typeof(int) }, null);
            if (arrayMethod != null && UnsafeInteropGuard.IsSafe(arrayMethod))
            {
                try
                {
                    var font = arrayMethod.Invoke(null, new object[] { candidates.ToArray(), 16 });
                    if (!FontReflectionOps.IsUnityNull(font)) return font;
                }
                catch (Exception error)
                {
                    FontReflectionOps.SafeLog(log, "font fallback: CreateDynamicFontFromOSFont(string[]) failed: " + FontReflectionOps.Unwrap(error).Message);
                }
            }

            // Single-string fallback: CreateDynamicFontFromOSFont(string, int)
            var singleMethod = fontType.GetMethod("CreateDynamicFontFromOSFont", FontReflectionOps.StaticFlags, null, new[] { typeof(string), typeof(int) }, null);
            if (singleMethod == null || !UnsafeInteropGuard.IsSafe(singleMethod)) return null;
            foreach (var name in candidates)
            {
                try
                {
                    var font = singleMethod.Invoke(null, new object[] { name, 16 });
                    if (!FontReflectionOps.IsUnityNull(font)) return font;
                }
                catch (Exception error)
                {
                    FontReflectionOps.SafeLog(log, "font fallback: CreateDynamicFontFromOSFont(" + name + ") failed: " + FontReflectionOps.Unwrap(error).Message);
                }
            }
            return null;
        }

        private static void AddUniqueName(List<string> list, string name)
        {
            var trimmed = name == null ? "" : name.Trim();
            if (trimmed.Length == 0) return;
            for (int i = 0; i < list.Count; ++i)
                if (String.Equals(list[i], trimmed, StringComparison.OrdinalIgnoreCase)) return;
            list.Add(trimmed);
        }

        private static object ConvertToIl2CppDelegate(Type delegateSupportType, Type targetHandlerType, Delegate clrDelegate)
        {
            if (delegateSupportType != null)
            {
                foreach (var method in delegateSupportType.GetMethods(FontReflectionOps.StaticFlags))
                {
                    if (method.Name == "ConvertDelegate" && method.IsGenericMethodDefinition && method.GetParameters().Length == 1)
                    {
                        var closed = method.MakeGenericMethod(targetHandlerType);
                        if (UnsafeInteropGuard.IsSafe(closed))
                            return closed.Invoke(null, new object[] { clrDelegate });
                    }
                }
            }
            var implicitOp = targetHandlerType.GetMethod("op_Implicit", FontReflectionOps.StaticFlags, null, new[] { clrDelegate.GetType() }, null);
            return implicitOp != null && UnsafeInteropGuard.IsSafe(implicitOp) ? implicitOp.Invoke(null, new object[] { clrDelegate }) : null;
        }
    }
}
