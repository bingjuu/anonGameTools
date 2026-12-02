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
    public static partial class FontFallback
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
    }
}
