using System;
using System.Collections.Generic;
using System.IO;

namespace UnityTools
{
    // 通用纯反射 TMP 字体回退门面（Mono / IL2CPP 双运行时共用，零 TMPro / TextRenderingModule / Il2CppInterop 编译期引用）。
    // 组合 FontPathResolver、FontReflectionOps 与 FontAssetFactory 完成路径解析、双阶梯字体资产创建与去重挂载。
    public static class FontFallback
    {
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

        // 可选准入谓词（默认 null = 总是挂载，供桥接层按翻译是否启用延迟执行 FindObjectsOfTypeAll）
        public static Func<bool> ShouldAttach;
        public static int CastCacheCount { get { return FontReflectionOps.CastCacheCount; } }
        public static int ListCacheCount { get { return FontReflectionOps.ListCacheCount; } }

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
            FontReflectionOps.ResetCaches();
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

                var gameRoot = FontPathResolver.ResolveGameRoot(gameRootOverride);
                var configuredFont = FontPathResolver.ReadConfiguredOverrideFont(gameRoot);
                var fontPath = FontPathResolver.ResolveFontPath(gameRoot, configuredFont, null);
                if (String.IsNullOrEmpty(fontPath))
                {
                    FontReflectionOps.SafeLog(log, "font fallback: no font file found; skipped");
                    return;
                }

                var env = envOverride ?? FontAssetFactory.DiscoverRuntimeEnv();
                if (env == null)
                {
                    if (!_loggedNoTmp) { _loggedNoTmp = true; FontReflectionOps.SafeLog(log, "font fallback: runtime env unavailable; skipped"); }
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
                        FontReflectionOps.SafeLog(log, _sceneSubscribed
                            ? "font fallback: TMPro not loaded yet; will retry on sceneLoaded"
                            : "font fallback: TMPro not loaded; skipped");
                    }
                    return;
                }

                TryCreateAndAttach(env, fontPath, log, configuredFont);
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(log, "font fallback: install failed: " + FontReflectionOps.Unwrap(error).Message);
            }
        }

        public static string ResolveFontPath(string gameRoot, string configuredFontName = null, string osFontsDir = null)
        {
            return FontPathResolver.ResolveFontPath(gameRoot, configuredFontName, osFontsDir);
        }

        public static bool TryCreateAndAttach(RuntimeEnv env, string fontPath, Action<string> log, string configuredFontName = null)
        {
            try
            {
                if (env == null || env.TmpFontAssetType == null)
                {
                    if (!_loggedNoTmp) { _loggedNoTmp = true; FontReflectionOps.SafeLog(log, "font fallback: TMPro not loaded; skipped"); }
                    return false;
                }
                if (String.IsNullOrEmpty(fontPath))
                {
                    FontReflectionOps.SafeLog(log, "font fallback: empty font path; skipped");
                    return false;
                }

                var settingsInstance = FontReflectionOps.GetTmpSettingsInstance(env.TmpSettingsType);
                var liveFonts = FontReflectionOps.FindLiveFontAssets(env);

                // 纯 uGUI 游戏或首个 TMP 场景尚未加载：TMP_Settings.instance == null 且无存活 TMP_FontAsset，安全延后防 NRE
                if (FontReflectionOps.IsUnityNull(_fallbackAsset) && FontReflectionOps.IsUnityNull(settingsInstance) && liveFonts.Count == 0)
                {
                    if (!_loggedDeferred)
                    {
                        _loggedDeferred = true;
                        FontReflectionOps.SafeLog(log, "font fallback: TMP_Settings.instance is null and no live TMP_FontAsset; deferring to sceneLoaded");
                    }
                    return false;
                }

                string tierUsed = "cached";
                if (FontReflectionOps.IsUnityNull(_fallbackAsset))
                {
                    var created = FontAssetFactory.CreateFallbackAsset(env, fontPath, configuredFontName, log, out tierUsed);
                    if (FontReflectionOps.IsUnityNull(created)) return false;
                    _fallbackAsset = created;
                    FontReflectionOps.MarkPersistent(env, _fallbackAsset);
                }

                EnsureMaterialShader(_fallbackAsset, liveFonts, env.MaterialType, log);

                var settingsAdded = false;
                if (!FontReflectionOps.IsUnityNull(settingsInstance))
                    settingsAdded = FontReflectionOps.AttachToTmpSettings(env.TmpSettingsType, settingsInstance, _fallbackAsset);

                int attachedLive = 0;
                for (int i = 0; i < liveFonts.Count; ++i)
                {
                    if (AttachToFontAsset(liveFonts[i], _fallbackAsset)) ++attachedLive;
                }

                if (!_loggedAttached || settingsAdded || attachedLive > 0)
                {
                    _loggedAttached = true;
                    FontReflectionOps.SafeLog(log, "font fallback: ready (" + Path.GetFileName(fontPath) + ", " + tierUsed
                        + ", settings=" + (settingsAdded ? "added" : (FontReflectionOps.IsUnityNull(settingsInstance) ? "null" : "present"))
                        + ", live=" + liveFonts.Count + ", attached=" + attachedLive + ")");
                }
                return true;
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(log, "font fallback: attach failed: " + FontReflectionOps.Unwrap(error).Message);
                return false;
            }
        }

        public static bool EnsureMaterialShader(object fallbackAsset, IEnumerable<object> liveFonts, Type materialType, Action<string> log)
        {
            try
            {
                if (FontReflectionOps.IsUnityNull(fallbackAsset)) return false;
                var material = FontReflectionOps.GetMemberValue(fallbackAsset, "material");
                var shader = FontReflectionOps.IsUnityNull(material) ? null : FontReflectionOps.GetMemberValue(material, "shader");
                if (!FontReflectionOps.IsUnityNull(material) && !FontReflectionOps.IsUnityNull(shader)) return true;

                object donorShader = null;
                if (liveFonts != null)
                {
                    foreach (var candidate in liveFonts)
                    {
                        if (FontReflectionOps.IsUnityNull(candidate) || FontReflectionOps.SameObject(candidate, fallbackAsset)) continue;
                        var candMat = FontReflectionOps.GetMemberValue(candidate, "material");
                        if (FontReflectionOps.IsUnityNull(candMat)) continue;
                        var candShader = FontReflectionOps.GetMemberValue(candMat, "shader");
                        if (!FontReflectionOps.IsUnityNull(candShader)) { donorShader = candShader; break; }
                    }
                }
                if (FontReflectionOps.IsUnityNull(donorShader)) return false;

                if (FontReflectionOps.IsUnityNull(material))
                {
                    var matType = materialType ?? FontReflectionOps.GetMemberDeclaredType(fallbackAsset.GetType(), "material");
                    material = FontReflectionOps.ConstructMaterial(matType, donorShader);
                    if (FontReflectionOps.IsUnityNull(material)) return false;
                    FontReflectionOps.SetMemberValue(fallbackAsset, "material", material);
                    FontReflectionOps.SetDontUnloadUnusedAsset(material);
                }
                else
                {
                    FontReflectionOps.SetMemberValue(material, "shader", donorShader);
                }

                var atlasTex = FontReflectionOps.GetAtlasTexture(fallbackAsset);
                if (!FontReflectionOps.IsUnityNull(atlasTex)) FontReflectionOps.InvokeMaterialSetter(material, "SetTexture", "_MainTex", atlasTex);

                var atlasWidth = FontReflectionOps.GetIntMember(fallbackAsset, "atlasWidth", 1024);
                var atlasHeight = FontReflectionOps.GetIntMember(fallbackAsset, "atlasHeight", 1024);
                var atlasPadding = FontReflectionOps.GetIntMember(fallbackAsset, "atlasPadding", 9);
                FontReflectionOps.InvokeMaterialSetter(material, "SetFloat", "_TextureWidth", (float)atlasWidth);
                FontReflectionOps.InvokeMaterialSetter(material, "SetFloat", "_TextureHeight", (float)atlasHeight);
                FontReflectionOps.InvokeMaterialSetter(material, "SetFloat", "_GradientScale", (float)(atlasPadding + 1));
                return true;
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(log, "font fallback: shader borrow failed: " + FontReflectionOps.Unwrap(error).Message);
                return false;
            }
        }

        public static bool AttachToFontAsset(object targetFontAsset, object fallbackFontAsset)
        {
            try
            {
                if (FontReflectionOps.IsUnityNull(targetFontAsset) || FontReflectionOps.IsUnityNull(fallbackFontAsset)) return false;
                if (FontReflectionOps.SameObject(targetFontAsset, fallbackFontAsset)) return false;

                var table = FontReflectionOps.GetMemberValue(targetFontAsset, "fallbackFontAssetTable")
                    ?? FontReflectionOps.GetMemberValue(targetFontAsset, "m_FallbackFontAssetTable");
                if (table == null)
                {
                    var memberType = FontReflectionOps.GetMemberDeclaredType(targetFontAsset.GetType(), "fallbackFontAssetTable")
                        ?? FontReflectionOps.GetMemberDeclaredType(targetFontAsset.GetType(), "m_FallbackFontAssetTable");
                    if (memberType != null)
                    {
                        try { table = Activator.CreateInstance(memberType); } catch { }
                        if (table != null)
                        {
                            if (!FontReflectionOps.SetMemberValue(targetFontAsset, "fallbackFontAssetTable", table))
                                FontReflectionOps.SetMemberValue(targetFontAsset, "m_FallbackFontAssetTable", table);
                        }
                    }
                }
                if (table == null) return false;
                return FontReflectionOps.ListAddUnique(table, fallbackFontAsset);
            }
            catch
            {
                return false;
            }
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
                    else FontAssetFactory.RefreshRuntimeEnv(_activeEnv);
                }
                if (_activeEnv.TmpFontAssetType != null)
                    TryCreateAndAttach(_activeEnv, _activeFontPath, _activeLog, _activeConfiguredFont);
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(_activeLog, "font fallback: deferred attach failed: " + FontReflectionOps.Unwrap(error).Message);
            }
        }

        public static bool IsUnityNull(object obj) { return FontReflectionOps.IsUnityNull(obj); }
        public static Type FindType(string fullName, params string[] assemblyHints) { return FontReflectionOps.FindType(fullName, assemblyHints); }
        internal static IntPtr TryGetIl2CppPointer(object obj) { return FontReflectionOps.TryGetIl2CppPointer(obj); }
        internal static bool VerifyCanRenderCjk(RuntimeEnv env, object fontAsset) { return FontAssetFactory.VerifyCanRenderCjk(env, fontAsset); }
        internal static object CombineSceneLoadedHandler(object current, object added, Type handlerType, Action<string> log)
        {
            return FontAssetFactory.CombineSceneLoadedHandler(current, added, handlerType, log);
        }

        private static void SubscribeSceneLoaded(RuntimeEnv env, Action<string> log)
        {
            if (_sceneSubscribed) return;
            var openHandler = typeof(FontFallback).GetMethod("OnSceneLoaded", FontReflectionOps.StaticFlags);
            if (FontAssetFactory.SubscribeSceneLoaded(env, openHandler, log))
                _sceneSubscribed = true;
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
                    else FontAssetFactory.RefreshRuntimeEnv(_activeEnv);
                }
                catch { }
            }
            if (_activeEnv.TmpFontAssetType != null)
                TryCreateAndAttach(_activeEnv, _activeFontPath, _activeLog, _activeConfiguredFont);
        }
    }
}
