using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;

namespace UnityTools
{
    // 通用纯反射 TMP 字体回退（Mono / IL2CPP 双运行时共用，零 TMPro / TextRenderingModule / Il2CppInterop 编译期引用）。
    // Tier 1（Unity 6000+）：TMP_FontAsset.CreateFontAsset(string, ...) 直接从 TTF 建动态 SDF 字体；
    // Tier 2（Unity 2019–2022）：new Font(path) 或 IL2CPP Internal_CreateFontFromPath icall / CreateDynamicFontFromOSFont → CreateFontAsset(Font, ...)；
    // 双层去重挂载到 TMP_Settings.fallbackFontAssets + 全部存活 TMP_FontAsset.fallbackFontAssetTable，并在 SceneManager.sceneLoaded 持续补挂。
    // 绝不向游戏抛出未捕获异常。
    public static class FontFallback
    {
        private const BindingFlags StaticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
        private const BindingFlags InstanceFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance;
        private const int HideFlagsDontUnloadUnusedAsset = 32;

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void InternalCreateFontFromPathDelegate(IntPtr self, IntPtr path);

        private struct TypePair : IEquatable<TypePair>
        {
            public readonly Type Source;
            public readonly Type Target;
            public TypePair(Type source, Type target) { Source = source; Target = target; }
            public bool Equals(TypePair other) { return Source == other.Source && Target == other.Target; }
            public override bool Equals(object obj) { return obj is TypePair && Equals((TypePair)obj); }
            public override int GetHashCode() { return ((Source != null ? Source.GetHashCode() : 0) * 397) ^ (Target != null ? Target.GetHashCode() : 0); }
        }

        private sealed class ListAccessors
        {
            public PropertyInfo CountProp;
            public MethodInfo GetItem;
            public MethodInfo AddMethod;
        }

        public sealed class RuntimeEnv
        {
            public Type TmpFontAssetType;
            public Type TmpSettingsType;
            public Type UnityFontType;
            public Type UnityObjectType;
            public Type MaterialType;
            public Type ResourcesType;
            public Type SceneManagerType;
            public Type Il2CppTypeHelper;
            public Type Il2CppRuntimeType;
            public Type Il2CppClassPointerStoreGeneric;
            public Type DelegateSupportType;
            public Func<Type, string, object> CreateFontFromPathFallback;
            public Action<RuntimeEnv> RefreshMissingTypes;
        }

        private static bool _installed;
        private static bool _sceneSubscribed;
        private static object _fallbackAsset;
        private static RuntimeEnv _activeEnv;
        private static string _activeFontPath;
        private static string _activeConfiguredFont;
        private static Action<string> _activeLog;
        private static bool _loggedNoTmp;
        private static bool _loggedDeferred;
        private static bool _loggedAttached;
        private static readonly Dictionary<TypePair, MethodInfo> _castMethodCache = new Dictionary<TypePair, MethodInfo>();
        private static readonly Dictionary<TypePair, ListAccessors> _listAccessCache = new Dictionary<TypePair, ListAccessors>();

        // 可选准入谓词（默认 null = 总是挂载，供桥接层按翻译是否启用延迟执行 FindObjectsOfTypeAll）
        public static Func<bool> ShouldAttach;
        public static int CastCacheCount { get { return _castMethodCache.Count; } }
        public static int ListCacheCount { get { return _listAccessCache.Count; } }

        public static void ResetForTests()
        {
            _installed = false;
            _sceneSubscribed = false;
            _fallbackAsset = null;
            _activeEnv = null;
            _activeFontPath = null;
            _activeConfiguredFont = null;
            _activeLog = null;
            _loggedNoTmp = false;
            _loggedDeferred = false;
            _loggedAttached = false;
            _castMethodCache.Clear();
            _listAccessCache.Clear();
            ShouldAttach = null;
        }

        public static void Install(Action<string> log, string gameRootOverride = null)
        {
            Install(log, gameRootOverride, null);
        }

        public static void Install(Action<string> log, string gameRootOverride, RuntimeEnv envOverride)
        {
            try
            {
                if (_installed) return;
                _installed = true;
                _activeLog = log;

                var gameRoot = ResolveGameRoot(gameRootOverride);
                var configuredFont = ReadConfiguredOverrideFont(gameRoot);
                var fontPath = ResolveFontPath(gameRoot, configuredFont, null);
                if (String.IsNullOrEmpty(fontPath))
                {
                    SafeLog(log, "font fallback: no font file found; skipped");
                    return;
                }

                var env = envOverride ?? DiscoverRuntimeEnv();
                if (env == null)
                {
                    if (!_loggedNoTmp) { _loggedNoTmp = true; SafeLog(log, "font fallback: runtime env unavailable; skipped"); }
                    return;
                }

                _activeEnv = env;
                _activeFontPath = fontPath;
                _activeConfiguredFont = configuredFont;

                SubscribeSceneLoaded(env, log);

                if (ShouldAttach != null && !ShouldAttach())
                {
                    return;
                }

                if (env.TmpFontAssetType == null)
                {
                    if (!_loggedNoTmp)
                    {
                        _loggedNoTmp = true;
                        SafeLog(log, _sceneSubscribed
                            ? "font fallback: TMPro not loaded yet; will retry on sceneLoaded"
                            : "font fallback: TMPro not loaded; skipped");
                    }
                    return;
                }

                TryCreateAndAttach(env, fontPath, log, configuredFont);
            }
            catch (Exception error)
            {
                SafeLog(log, "font fallback: install failed: " + Unwrap(error).Message);
            }
        }

        public static string ResolveFontPath(string gameRoot, string configuredFontName = null, string osFontsDir = null)
        {
            try
            {
                if (!String.IsNullOrEmpty(gameRoot))
                {
                    var bundled = Path.Combine(Path.Combine(gameRoot, "fonts"), "MapleMono-NF-CN-Regular.ttf");
                    if (File.Exists(bundled)) return bundled;
                }

                var fontsDir = osFontsDir;
                if (String.IsNullOrEmpty(fontsDir))
                {
                    try { fontsDir = Environment.GetFolderPath(Environment.SpecialFolder.Fonts); } catch { }
                    if (String.IsNullOrEmpty(fontsDir)) fontsDir = @"C:\Windows\Fonts";
                }

                var custom = configuredFontName == null ? "" : configuredFontName.Trim();
                if (custom.Length > 0)
                {
                    if (File.Exists(custom)) return custom;
                    var matched = MatchFontInDirectory(fontsDir, custom);
                    if (!String.IsNullOrEmpty(matched)) return matched;
                }

                return PickFallbackOsFont(fontsDir);
            }
            catch
            {
                return null;
            }
        }

        public static bool TryCreateAndAttach(RuntimeEnv env, string fontPath, Action<string> log, string configuredFontName = null)
        {
            try
            {
                if (env == null || env.TmpFontAssetType == null)
                {
                    if (!_loggedNoTmp) { _loggedNoTmp = true; SafeLog(log, "font fallback: TMPro not loaded; skipped"); }
                    return false;
                }
                if (String.IsNullOrEmpty(fontPath))
                {
                    SafeLog(log, "font fallback: empty font path; skipped");
                    return false;
                }

                var settingsInstance = GetTmpSettingsInstance(env.TmpSettingsType);
                var liveFonts = FindLiveFontAssets(env);

                // 纯 uGUI 游戏或首个 TMP 场景尚未加载：TMP_Settings.instance == null 且无存活 TMP_FontAsset，安全延后防 NRE
                if (IsUnityNull(_fallbackAsset) && IsUnityNull(settingsInstance) && liveFonts.Count == 0)
                {
                    if (!_loggedDeferred)
                    {
                        _loggedDeferred = true;
                        SafeLog(log, "font fallback: TMP_Settings.instance is null and no live TMP_FontAsset; deferring to sceneLoaded");
                    }
                    return false;
                }

                string tierUsed = "cached";
                if (IsUnityNull(_fallbackAsset))
                {
                    var created = CreateFallbackAsset(env, fontPath, configuredFontName, log, out tierUsed);
                    if (IsUnityNull(created)) return false;
                    _fallbackAsset = created;
                    MarkPersistent(env, _fallbackAsset);
                }

                EnsureMaterialShader(_fallbackAsset, liveFonts, env.MaterialType, log);

                var settingsAdded = false;
                if (!IsUnityNull(settingsInstance))
                    settingsAdded = AttachToTmpSettings(env.TmpSettingsType, settingsInstance, _fallbackAsset);

                int attachedLive = 0;
                for (int i = 0; i < liveFonts.Count; ++i)
                {
                    if (AttachToFontAsset(liveFonts[i], _fallbackAsset)) ++attachedLive;
                }

                if (!_loggedAttached || settingsAdded || attachedLive > 0)
                {
                    _loggedAttached = true;
                    SafeLog(log, "font fallback: ready (" + Path.GetFileName(fontPath) + ", " + tierUsed
                        + ", settings=" + (settingsAdded ? "added" : (IsUnityNull(settingsInstance) ? "null" : "present"))
                        + ", live=" + liveFonts.Count + ", attached=" + attachedLive + ")");
                }
                return true;
            }
            catch (Exception error)
            {
                SafeLog(log, "font fallback: attach failed: " + Unwrap(error).Message);
                return false;
            }
        }

        public static bool EnsureMaterialShader(object fallbackAsset, IEnumerable<object> liveFonts, Type materialType, Action<string> log)
        {
            try
            {
                if (IsUnityNull(fallbackAsset)) return false;
                var material = GetMemberValue(fallbackAsset, "material");
                var shader = IsUnityNull(material) ? null : GetMemberValue(material, "shader");
                if (!IsUnityNull(material) && !IsUnityNull(shader)) return true;

                object donorShader = null;
                if (liveFonts != null)
                {
                    foreach (var candidate in liveFonts)
                    {
                        if (IsUnityNull(candidate) || SameObject(candidate, fallbackAsset)) continue;
                        var candMat = GetMemberValue(candidate, "material");
                        if (IsUnityNull(candMat)) continue;
                        var candShader = GetMemberValue(candMat, "shader");
                        if (!IsUnityNull(candShader)) { donorShader = candShader; break; }
                    }
                }
                if (IsUnityNull(donorShader)) return false;

                if (IsUnityNull(material))
                {
                    var matType = materialType ?? GetMemberDeclaredType(fallbackAsset.GetType(), "material");
                    material = ConstructMaterial(matType, donorShader);
                    if (IsUnityNull(material)) return false;
                    SetMemberValue(fallbackAsset, "material", material);
                    SetDontUnloadUnusedAsset(material);
                }
                else
                {
                    SetMemberValue(material, "shader", donorShader);
                }

                var atlasTex = GetAtlasTexture(fallbackAsset);
                if (!IsUnityNull(atlasTex)) InvokeMaterialSetter(material, "SetTexture", "_MainTex", atlasTex);

                var atlasWidth = GetIntMember(fallbackAsset, "atlasWidth", 1024);
                var atlasHeight = GetIntMember(fallbackAsset, "atlasHeight", 1024);
                var atlasPadding = GetIntMember(fallbackAsset, "atlasPadding", 9);
                InvokeMaterialSetter(material, "SetFloat", "_TextureWidth", (float)atlasWidth);
                InvokeMaterialSetter(material, "SetFloat", "_TextureHeight", (float)atlasHeight);
                InvokeMaterialSetter(material, "SetFloat", "_GradientScale", (float)(atlasPadding + 1));
                return true;
            }
            catch (Exception error)
            {
                SafeLog(log, "font fallback: shader borrow failed: " + Unwrap(error).Message);
                return false;
            }
        }

        public static bool AttachToFontAsset(object targetFontAsset, object fallbackFontAsset)
        {
            try
            {
                if (IsUnityNull(targetFontAsset) || IsUnityNull(fallbackFontAsset)) return false;
                if (SameObject(targetFontAsset, fallbackFontAsset)) return false;

                var table = GetMemberValue(targetFontAsset, "fallbackFontAssetTable")
                    ?? GetMemberValue(targetFontAsset, "m_FallbackFontAssetTable");
                if (table == null)
                {
                    var memberType = GetMemberDeclaredType(targetFontAsset.GetType(), "fallbackFontAssetTable")
                        ?? GetMemberDeclaredType(targetFontAsset.GetType(), "m_FallbackFontAssetTable");
                    if (memberType != null)
                    {
                        try { table = Activator.CreateInstance(memberType); } catch { }
                        if (table != null)
                        {
                            if (!SetMemberValue(targetFontAsset, "fallbackFontAssetTable", table))
                                SetMemberValue(targetFontAsset, "m_FallbackFontAssetTable", table);
                        }
                    }
                }
                if (table == null) return false;
                return ListAddUnique(table, fallbackFontAsset);
            }
            catch
            {
                return false;
            }
        }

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

        // --- Live object discovery & list manipulation (Mono & IL2CPP) ---

        private static List<object> FindLiveFontAssets(RuntimeEnv env)
        {
            var result = new List<object>();
            if (env == null || env.ResourcesType == null || env.TmpFontAssetType == null) return result;

            object raw = null;
            // Mono: Resources.FindObjectsOfTypeAll(System.Type)
            var monoMethod = env.ResourcesType.GetMethod("FindObjectsOfTypeAll", StaticFlags, null, new[] { typeof(Type) }, null);
            if (monoMethod != null)
            {
                raw = monoMethod.Invoke(null, new object[] { env.TmpFontAssetType });
            }
            else if (env.Il2CppTypeHelper != null)
            {
                // IL2CPP: Resources.FindObjectsOfTypeAll(Il2CppSystem.Type) via Il2CppType.From(clrType)
                var fromMethod = env.Il2CppTypeHelper.GetMethod("From", StaticFlags, null, new[] { typeof(Type) }, null);
                if (fromMethod != null)
                {
                    var il2cppType = fromMethod.Invoke(null, new object[] { env.TmpFontAssetType });
                    if (il2cppType != null)
                    {
                        var il2cppMethod = env.ResourcesType.GetMethod("FindObjectsOfTypeAll", StaticFlags, null, new[] { il2cppType.GetType() }, null);
                        if (il2cppMethod == null)
                        {
                            foreach (var m in env.ResourcesType.GetMethods(StaticFlags))
                            {
                                if (m.Name != "FindObjectsOfTypeAll" || m.IsGenericMethodDefinition) continue;
                                var mp = m.GetParameters();
                                if (mp.Length == 1 && mp[0].ParameterType.IsInstanceOfType(il2cppType)) { il2cppMethod = m; break; }
                            }
                        }
                        if (il2cppMethod != null) raw = il2cppMethod.Invoke(null, new[] { il2cppType });
                    }
                }
            }

            if (raw == null)
            {
                foreach (var m in env.ResourcesType.GetMethods(StaticFlags))
                {
                    if (m.Name == "FindObjectsOfTypeAll" && m.IsGenericMethodDefinition && m.GetParameters().Length == 0)
                    {
                        raw = m.MakeGenericMethod(env.TmpFontAssetType).Invoke(null, null);
                        break;
                    }
                }
            }

            if (raw == null) return result;
            foreach (var item in EnumerateAny(raw))
            {
                var projected = CastToType(item, env.TmpFontAssetType);
                if (!IsUnityNull(projected) && env.TmpFontAssetType.IsInstanceOfType(projected))
                    result.Add(projected);
            }
            return result;
        }

        private static bool AttachToTmpSettings(Type tmpSettingsType, object settingsInstance, object fallbackAsset)
        {
            if (tmpSettingsType == null || IsUnityNull(settingsInstance) || IsUnityNull(fallbackAsset)) return false;
            object list = null;
            var staticProp = tmpSettingsType.GetProperty("fallbackFontAssets", StaticFlags);
            if (staticProp != null && staticProp.CanRead) list = staticProp.GetValue(null, null);
            if (list == null) list = GetMemberValue(settingsInstance, "m_fallbackFontAssets") ?? GetMemberValue(settingsInstance, "fallbackFontAssets");
            if (list == null)
            {
                var listType = GetMemberDeclaredType(settingsInstance.GetType(), "m_fallbackFontAssets")
                    ?? GetMemberDeclaredType(settingsInstance.GetType(), "fallbackFontAssets")
                    ?? (staticProp != null ? staticProp.PropertyType : null);
                if (listType != null)
                {
                    try { list = Activator.CreateInstance(listType); } catch { }
                    if (list != null)
                    {
                        if (!SetMemberValue(settingsInstance, "m_fallbackFontAssets", list))
                        {
                            if (!SetMemberValue(settingsInstance, "fallbackFontAssets", list)
                                && staticProp != null && staticProp.CanWrite)
                            {
                                try { staticProp.SetValue(null, list, null); } catch { }
                            }
                        }
                    }
                }
            }
            if (list == null) return false;
            return ListAddUnique(list, fallbackAsset);
        }

        private static bool ListAddUnique(object list, object item)
        {
            if (list == null || IsUnityNull(item)) return false;
            var listType = list.GetType();
            var itemType = item.GetType();
            var key = new TypePair(listType, itemType);
            ListAccessors acc;
            if (!_listAccessCache.TryGetValue(key, out acc))
            {
                var countProp = listType.GetProperty("Count", InstanceFlags);
                var getItem = listType.GetMethod("get_Item", InstanceFlags, null, new[] { typeof(int) }, null);
                MethodInfo addMethod = null;
                foreach (var m in listType.GetMethods(InstanceFlags))
                {
                    if (m.Name != "Add") continue;
                    var p = m.GetParameters();
                    if (p.Length == 1 && p[0].ParameterType.IsAssignableFrom(itemType)) { addMethod = m; break; }
                }
                acc = (countProp != null && getItem != null && addMethod != null)
                    ? new ListAccessors { CountProp = countProp, GetItem = getItem, AddMethod = addMethod }
                    : null;
                _listAccessCache[key] = acc;
            }
            if (acc == null) return false;

            var count = (int)acc.CountProp.GetValue(list, null);
            for (int i = 0; i < count; ++i)
            {
                var existing = acc.GetItem.Invoke(list, new object[] { i });
                if (SameObject(existing, item)) return false;
            }
            acc.AddMethod.Invoke(list, new[] { item });
            return true;
        }

        // --- Persistence, shader & reflection helpers ---

        private static void MarkPersistent(RuntimeEnv env, object obj)
        {
            if (IsUnityNull(obj)) return;
            SetDontUnloadUnusedAsset(obj);
            if (env != null && env.UnityObjectType != null)
            {
                try
                {
                    MethodInfo dontDestroy = null;
                    foreach (var m in env.UnityObjectType.GetMethods(StaticFlags))
                    {
                        if (m.Name != "DontDestroyOnLoad") continue;
                        var p = m.GetParameters();
                        if (p.Length == 1 && p[0].ParameterType.IsInstanceOfType(obj)) { dontDestroy = m; break; }
                    }
                    if (dontDestroy != null) dontDestroy.Invoke(null, new[] { obj });
                }
                catch { }
            }
        }

        private static void SetDontUnloadUnusedAsset(object obj)
        {
            if (IsUnityNull(obj)) return;
            try
            {
                var prop = obj.GetType().GetProperty("hideFlags", InstanceFlags);
                if (prop == null || !prop.CanRead || !prop.CanWrite) return;
                var current = Convert.ToInt32(prop.GetValue(obj, null));
                var updated = current | HideFlagsDontUnloadUnusedAsset;
                prop.SetValue(obj, prop.PropertyType.IsEnum ? Enum.ToObject(prop.PropertyType, updated) : (object)updated, null);
            }
            catch { }
        }

        private static object GetTmpSettingsInstance(Type tmpSettingsType)
        {
            if (tmpSettingsType == null) return null;
            try
            {
                var prop = tmpSettingsType.GetProperty("instance", StaticFlags);
                if (prop != null && prop.CanRead) return prop.GetValue(null, null);
                var field = tmpSettingsType.GetField("s_Instance", StaticFlags) ?? tmpSettingsType.GetField("instance", StaticFlags);
                if (field != null) return field.GetValue(null);
            }
            catch { }
            return null;
        }

        private static object ConstructMaterial(Type materialType, object shader)
        {
            if (materialType == null || shader == null) return null;
            foreach (var ctor in materialType.GetConstructors(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance))
            {
                var p = ctor.GetParameters();
                if (p.Length == 1 && p[0].ParameterType.IsInstanceOfType(shader))
                    return ctor.Invoke(new[] { shader });
            }
            return null;
        }

        private static object GetAtlasTexture(object fontAsset)
        {
            var tex = GetMemberValue(fontAsset, "atlasTexture");
            if (!IsUnityNull(tex)) return tex;
            var textures = GetMemberValue(fontAsset, "atlasTextures");
            if (textures != null)
            {
                foreach (var item in EnumerateAny(textures))
                    if (!IsUnityNull(item)) return item;
            }
            return GetMemberValue(fontAsset, "atlas");
        }

        private static void InvokeMaterialSetter(object material, string methodName, string propName, object value)
        {
            if (IsUnityNull(material) || value == null) return;
            foreach (var m in material.GetType().GetMethods(InstanceFlags))
            {
                if (m.Name != methodName) continue;
                var p = m.GetParameters();
                if (p.Length == 2 && p[0].ParameterType == typeof(string) && p[1].ParameterType.IsInstanceOfType(value))
                {
                    try { m.Invoke(material, new[] { propName, value }); } catch { }
                    return;
                }
            }
        }

        private static int GetIntMember(object target, string name, int defaultValue)
        {
            var val = GetMemberValue(target, name);
            if (val == null) return defaultValue;
            try { return Convert.ToInt32(val); } catch { return defaultValue; }
        }

        private static object GetMemberValue(object target, string name)
        {
            if (target == null) return null;
            var type = target.GetType();
            var prop = type.GetProperty(name, InstanceFlags);
            if (prop != null && prop.CanRead && prop.GetIndexParameters().Length == 0)
            {
                try { return prop.GetValue(target, null); } catch { return null; }
            }
            var field = type.GetField(name, InstanceFlags);
            if (field != null)
            {
                try { return field.GetValue(target); } catch { return null; }
            }
            return null;
        }

        private static bool SetMemberValue(object target, string name, object value)
        {
            if (target == null) return false;
            var type = target.GetType();
            var prop = type.GetProperty(name, InstanceFlags);
            if (prop != null && prop.CanWrite && prop.GetIndexParameters().Length == 0)
            {
                prop.SetValue(target, value, null);
                return true;
            }
            var field = type.GetField(name, InstanceFlags);
            if (field != null)
            {
                field.SetValue(target, value);
                return true;
            }
            return false;
        }

        private static Type GetMemberDeclaredType(Type type, string name)
        {
            if (type == null) return null;
            var prop = type.GetProperty(name, InstanceFlags);
            if (prop != null) return prop.PropertyType;
            var field = type.GetField(name, InstanceFlags);
            return field != null ? field.FieldType : null;
        }

        private static object CastToType(object obj, Type targetType)
        {
            if (obj == null || targetType == null || targetType.IsInstanceOfType(obj)) return obj;
            var srcType = obj.GetType();
            var key = new TypePair(srcType, targetType);
            MethodInfo closed;
            if (!_castMethodCache.TryGetValue(key, out closed))
            {
                closed = null;
                foreach (var m in srcType.GetMethods(InstanceFlags))
                {
                    if (m.Name == "TryCast" && m.IsGenericMethodDefinition && m.GetParameters().Length == 0)
                    {
                        try { closed = m.MakeGenericMethod(targetType); } catch { closed = null; }
                        break;
                    }
                }
                _castMethodCache[key] = closed;
            }
            if (closed == null) return obj;
            try { return closed.Invoke(obj, null); } catch { return obj; }
        }

        private static IEnumerable<object> EnumerateAny(object collection)
        {
            if (collection == null) yield break;
            var enumerable = collection as IEnumerable;
            if (enumerable != null)
            {
                foreach (var item in enumerable) yield return item;
                yield break;
            }
            var type = collection.GetType();
            var countProp = type.GetProperty("Count", InstanceFlags) ?? type.GetProperty("Length", InstanceFlags);
            var getItem = type.GetMethod("get_Item", InstanceFlags, null, new[] { typeof(int) }, null);
            if (countProp == null || getItem == null) yield break;
            var count = Convert.ToInt32(countProp.GetValue(collection, null));
            for (int i = 0; i < count; ++i) yield return getItem.Invoke(collection, new object[] { i });
        }

        private static readonly Dictionary<Type, PropertyInfo> _pointerPropCache = new Dictionary<Type, PropertyInfo>();
        private static readonly Dictionary<Type, MethodInfo> _unityEqCache = new Dictionary<Type, MethodInfo>();

        public static bool IsUnityNull(object obj)
        {
            if (obj == null) return true;
            var type = obj.GetType();
            var ptrProp = GetPointerProperty(type);
            if (ptrProp != null)
            {
                try
                {
                    if ((IntPtr)ptrProp.GetValue(obj, null) == IntPtr.Zero) return true;
                }
                catch { }
            }
            MethodInfo eq;
            if (!_unityEqCache.TryGetValue(type, out eq))
            {
                eq = FindUnityEqualityOperator(type);
                _unityEqCache[type] = eq;
            }
            if (eq != null)
            {
                try { return (bool)eq.Invoke(null, new object[] { obj, null }); } catch { }
            }
            return false;
        }

        private static PropertyInfo GetPointerProperty(Type type)
        {
            PropertyInfo prop;
            if (!_pointerPropCache.TryGetValue(type, out prop))
            {
                var candidate = type.GetProperty("Pointer", InstanceFlags);
                prop = (candidate != null && candidate.PropertyType == typeof(IntPtr)) ? candidate : null;
                _pointerPropCache[type] = prop;
            }
            return prop;
        }

        private static MethodInfo FindUnityEqualityOperator(Type type)
        {
            for (var t = type; t != null; t = t.BaseType)
            {
                foreach (var eq in t.GetMethods(StaticFlags | BindingFlags.DeclaredOnly))
                {
                    if (eq.Name != "op_Equality") continue;
                    var p = eq.GetParameters();
                    if (p.Length == 2 && p[0].ParameterType.IsAssignableFrom(type) && p[1].ParameterType.IsAssignableFrom(type))
                        return eq;
                }
            }
            return null;
        }

        private static bool SameObject(object a, object b)
        {
            if (ReferenceEquals(a, b)) return true;
            if (a == null || b == null) return false;
            var ptrA = TryGetIl2CppPointer(a);
            var ptrB = TryGetIl2CppPointer(b);
            if (ptrA != IntPtr.Zero && ptrB != IntPtr.Zero) return ptrA == ptrB;
            return Equals(a, b);
        }

        internal static IntPtr TryGetIl2CppPointer(object obj)
        {
            if (obj == null) return IntPtr.Zero;
            var prop = GetPointerProperty(obj.GetType());
            if (prop != null)
            {
                try { return (IntPtr)prop.GetValue(obj, null); } catch { }
            }
            return IntPtr.Zero;
        }

        private static object ParseEnum(Type enumType, string name, int fallbackValue)
        {
            if (enumType == null) return fallbackValue;
            if (enumType.IsEnum)
            {
                try { return Enum.Parse(enumType, name, true); } catch { }
                return Enum.ToObject(enumType, fallbackValue);
            }
            return fallbackValue;
        }

        public static Type FindType(string fullName, params string[] assemblyHints)
        {
            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
            {
                try
                {
                    var found = assembly.GetType(fullName, false);
                    if (found != null) return found;
                }
                catch { }
            }
            if (assemblyHints != null)
            {
                for (int i = 0; i < assemblyHints.Length; ++i)
                {
                    if (String.IsNullOrEmpty(assemblyHints[i])) continue;
                    try
                    {
                        var found = Type.GetType(fullName + ", " + assemblyHints[i], false);
                        if (found != null) return found;
                    }
                    catch { }
                }
            }
            return null;
        }

        // --- Game root, INI & OS font resolution ---

        private static string ResolveGameRoot(string gameRootOverride)
        {
            if (!String.IsNullOrEmpty(gameRootOverride)) return gameRootOverride;
            try
            {
                var pathsType = FindType("BepInEx.Paths");
                if (pathsType != null)
                {
                    var prop = pathsType.GetProperty("GameRootPath", StaticFlags);
                    var val = prop != null ? prop.GetValue(null, null) as string : null;
                    if (!String.IsNullOrEmpty(val)) return val;
                }
            }
            catch { }
            try
            {
                var loc = typeof(FontFallback).Assembly.Location;
                if (!String.IsNullOrEmpty(loc))
                {
                    var dir = Path.GetDirectoryName(loc);
                    if (!String.IsNullOrEmpty(dir))
                    {
                        var parent = Directory.GetParent(dir);
                        var grand = parent != null ? parent.Parent : null;
                        if (grand != null && String.Equals(parent.Name, "BepInEx", StringComparison.OrdinalIgnoreCase))
                            return grand.FullName;
                    }
                }
            }
            catch { }
            return Environment.CurrentDirectory;
        }

        private static string ReadConfiguredOverrideFont(string gameRoot)
        {
            if (String.IsNullOrEmpty(gameRoot)) return null;
            var ini = Path.Combine(Path.Combine(Path.Combine(gameRoot, "BepInEx"), "config"), "AutoTranslatorConfig.ini");
            if (!File.Exists(ini)) return null;
            try
            {
                var inBehaviour = false;
                foreach (var raw in File.ReadAllLines(ini))
                {
                    var line = raw.Trim();
                    if (line.Length == 0 || line[0] == ';' || line[0] == '#') continue;
                    if (line[0] == '[' && line[line.Length - 1] == ']')
                    {
                        inBehaviour = String.Equals(line, "[Behaviour]", StringComparison.OrdinalIgnoreCase);
                        continue;
                    }
                    if (!inBehaviour) continue;
                    var eq = line.IndexOf('=');
                    if (eq <= 0) continue;
                    if (String.Equals(line.Substring(0, eq).Trim(), "OverrideFont", StringComparison.OrdinalIgnoreCase))
                        return line.Substring(eq + 1).Trim();
                }
            }
            catch { }
            return null;
        }

        private static string MatchFontInDirectory(string fontsDir, string fontName)
        {
            if (String.IsNullOrEmpty(fontsDir) || !Directory.Exists(fontsDir)) return null;

            string[] mappedFiles = KnownFontFiles(fontName);
            if (mappedFiles != null)
            {
                foreach (var file in mappedFiles)
                {
                    var full = Path.Combine(fontsDir, file);
                    if (File.Exists(full)) return full;
                }
            }

            foreach (var candidate in new[] { fontName, fontName + ".ttf", fontName + ".ttc", fontName + ".otf" })
            {
                var full = Path.Combine(fontsDir, candidate);
                if (File.Exists(full)) return full;
            }

            var targetNorm = NormalizeFontKey(fontName);
            if (targetNorm.Length == 0) return null;

            string prefixHit = null;
            string containsHit = null;
            foreach (var file in Directory.GetFiles(fontsDir))
            {
                var ext = Path.GetExtension(file);
                if (!String.Equals(ext, ".ttf", StringComparison.OrdinalIgnoreCase)
                    && !String.Equals(ext, ".ttc", StringComparison.OrdinalIgnoreCase)
                    && !String.Equals(ext, ".otf", StringComparison.OrdinalIgnoreCase))
                    continue;
                var stemNorm = NormalizeFontKey(Path.GetFileNameWithoutExtension(file));
                if (stemNorm == targetNorm) return file;
                if (prefixHit == null && stemNorm.StartsWith(targetNorm, StringComparison.Ordinal)) prefixHit = file;
                else if (containsHit == null && stemNorm.IndexOf(targetNorm, StringComparison.Ordinal) >= 0) containsHit = file;
            }
            return prefixHit ?? containsHit;
        }

        private static string PickFallbackOsFont(string fontsDir)
        {
            if (String.IsNullOrEmpty(fontsDir) || !Directory.Exists(fontsDir)) return null;
            foreach (var file in new[] { "MapleMono-NF-CN-Regular.ttf", "msyh.ttc", "msyh.ttf", "msyhbd.ttc", "simhei.ttf", "Deng.ttf", "Deng.ttc", "simsun.ttc" })
            {
                var full = Path.Combine(fontsDir, file);
                if (File.Exists(full)) return full;
            }
            return MatchFontInDirectory(fontsDir, "NotoSansSC");
        }

        private static string[] KnownFontFiles(string fontName)
        {
            var key = NormalizeFontKey(fontName);
            if (key == "maplemononfcn" || key == "maplemono" || key == "maplemononfcnregular")
                return new[] { "MapleMono-NF-CN-Regular.ttf" };
            if (key == "microsoftyahei" || key == "微软雅黑" || key == "msyh")
                return new[] { "msyh.ttc", "msyh.ttf", "msyhbd.ttc" };
            if (key == "simhei" || key == "黑体")
                return new[] { "simhei.ttf" };
            if (key == "simsun" || key == "宋体")
                return new[] { "simsun.ttc", "simsun.ttf" };
            if (key == "dengxian" || key == "等线")
                return new[] { "Deng.ttf", "Deng.ttc", "Dengb.ttf" };
            if (key == "meiryo")
                return new[] { "meiryo.ttc" };
            if (key == "yugothic")
                return new[] { "YuGothR.ttc", "YuGothM.ttc" };
            return null;
        }

        private static string NormalizeFontKey(string text)
        {
            if (String.IsNullOrEmpty(text)) return "";
            var chars = new char[text.Length];
            int n = 0;
            for (int i = 0; i < text.Length; ++i)
            {
                var c = text[i];
                if (c == ' ' || c == '-' || c == '_' || c == '\t') continue;
                chars[n++] = Char.ToLowerInvariant(c);
            }
            return new string(chars, 0, n);
        }

        private static Exception Unwrap(Exception error)
        {
            while (error is TargetInvocationException && error.InnerException != null)
                error = error.InnerException;
            return error;
        }

        private static void SafeLog(Action<string> log, string message)
        {
            if (log == null) return;
            try { log(message); } catch { }
        }
    }
}
