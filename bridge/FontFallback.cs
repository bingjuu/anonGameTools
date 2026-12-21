using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using SimpleJSON;

namespace UnityTools
{
    // 通用闭环多引擎字体注入门面（Mono / IL2CPP 双运行时共用，零 UnityEngine.* / TMPro.* / UIElements.* 编译期引用）。
    // 组合 FontPathResolver、FontAssetFactory、FontProviders（TMP/UGUI/UI Toolkit + Harmony 生命周期钩子）与 FontSelfHealer。
    public static class FontFallback
    {
        public sealed class RuntimeEnv
        {
            public Type TmpFontAssetType;
            public Type TmpSettingsType;
            public Type TmpTextType;
            public Type TmpSubMeshUiType;
            public Type TmpEventManagerType;
            public Type TmpFontAssetUtilitiesType;
            public Type UguiTextType;
            public Type TextCoreFontAssetType;
            public Type PanelTextSettingsType;
            public Type UnityFontType;
            public Type UnityObjectType;
            public Type MaterialType;
            public Type ShaderType;
            public Type ResourcesType;
            public Type SceneManagerType;
            public Type SystemInfoType;
            public Type FontEngineType;
            public Type Il2CppTypeHelper;
            public Type Il2CppRuntimeType;
            public Type Il2CppClassPointerStoreGeneric;
            public Type DelegateSupportType;
            public string OsFontsDirOverride;
            public Func<Type, string, object> CreateFontFromPathFallback;
            public Action<RuntimeEnv> RefreshMissingTypes;
        }

        private static bool _installed;
        private static bool _sceneSubscribed;
        private static bool _logSubscribed;
        private static int _drainScheduled;
        private static RuntimeEnv _activeEnv;
        private static List<FontCandidate> _activeCandidates;
        private static string _activeFontPath;
        private static string _activeConfiguredFont;
        private static Action<string> _activeLog;
        private static readonly Action _drainSelfHealsAction = () => { try { DrainPendingSelfHeals(); } catch { } };

        private static readonly List<FontChainNode> _tmpChain = new List<FontChainNode>();
        private static readonly List<FontChainRecord> _chainRecords = new List<FontChainRecord>();
        private static readonly FontSelfHealer _selfHealer = new FontSelfHealer();

        private static bool _tmpChainBuilt;
        private static bool _tmpActive;
        private static int _attachedTmpFonts;
        private static int _activeAtlasSize = FontAssetFactory.DefaultAtlasSize;
        private static bool _fontEngineLoadFaceAvailable;
        private static bool _loggedNoTmp;
        private static bool _loggedDeferred;
        private static bool _loggedAttached;

        // 仅供单元测试控制延迟挂载；生产启动保持 null（始终启用，与翻译开关彻底解耦）
        public static Func<bool> ShouldAttach;
        // 主线程帧泵投递委托（由 UnityToolsBridge / UnityToolsBridgeIl2Cpp 注入）：
        // Application.logMessageReceived 回调仅入队，绝不在此回调内同步调 Unity API。
        public static Action<Action> EnqueueMainThread;
        public static int CastCacheCount { get { return FontReflectionOps.CastCacheCount; } }
        public static int ListCacheCount { get { return FontReflectionOps.ListCacheCount; } }
        public static bool IsInstalled { get { return _installed; } }
        public static bool HasAnyFramework { get { return _tmpActive || FontProviders.UguiActive || FontProviders.UiToolkitActive; } }
        public static FontSelfHealer SelfHealer { get { return _selfHealer; } }

        public static void ResetForTests()
        {
            _installed = false;
            _sceneSubscribed = false;
            _logSubscribed = false;
            Interlocked.Exchange(ref _drainScheduled, 0);
            _activeEnv = null;
            _activeCandidates = null;
            _activeFontPath = null;
            _activeConfiguredFont = null;
            _activeLog = null;
            _tmpChain.Clear();
            _chainRecords.Clear();
            _selfHealer.Reset();
            _tmpChainBuilt = false;
            _tmpActive = false;
            _attachedTmpFonts = 0;
            _activeAtlasSize = FontAssetFactory.DefaultAtlasSize;
            _fontEngineLoadFaceAvailable = false;
            _loggedNoTmp = false;
            _loggedDeferred = false;
            _loggedAttached = false;
            FontProviders.ResetForTests();
            FontAssetFactory.ResetCaches();
            FontReflectionOps.ResetCaches();
            RuntimeIndex.Shared.Clear();
            UnityCoreReflect.ClearOverrideFindCacheForTests();
            ShouldAttach = null;
            EnqueueMainThread = null;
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
                var configuredFont = FontPathResolver.ResolvePreferredFontName(gameRoot, null);
                var env = envOverride ?? FontAssetFactory.DiscoverRuntimeEnv();
                if (env == null)
                {
                    if (!_loggedNoTmp) { _loggedNoTmp = true; FontReflectionOps.SafeLog(log, "font fallback: runtime env unavailable; skipped"); }
                    return;
                }

                var candidates = FontPathResolver.ResolveFontChain(gameRoot, configuredFont, env.OsFontsDirOverride);
                if (candidates.Count == 0)
                {
                    FontReflectionOps.SafeLog(log, "font fallback: no font file found; skipped");
                    return;
                }

                _activeEnv = env;
                _activeCandidates = candidates;
                _activeFontPath = candidates[0].Path;
                _activeConfiguredFont = configuredFont;
                _activeAtlasSize = FontAssetFactory.ResolveAtlasSize(env);
                _fontEngineLoadFaceAvailable = FontAssetFactory.ProbeFontEngineLoadFontFace(env);

                SubscribeSceneLoaded(env, log);
                SubscribeLogSelfHealer();

                if (ShouldAttach != null && !ShouldAttach())
                    return;

                EnsureHooksInstalled(env, log);
                AttachAllFrameworks(env, candidates, configuredFont, log);
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(log, "font fallback: install failed: " + FontReflectionOps.Unwrap(error).Message);
            }
        }

        public static List<FontCandidate> ResolveFontChain(string gameRoot, string configuredFontName = null, string osFontsDir = null)
        {
            return FontPathResolver.ResolveFontChain(gameRoot, configuredFontName, osFontsDir);
        }

        public static string ResolveFontPath(string gameRoot, string configuredFontName = null, string osFontsDir = null)
        {
            return FontPathResolver.ResolveFontPath(gameRoot, configuredFontName, osFontsDir);
        }

        public static bool TryCreateAndAttach(RuntimeEnv env, string fontPath, Action<string> log, string configuredFontName = null)
        {
            if (String.IsNullOrEmpty(fontPath))
            {
                FontReflectionOps.SafeLog(log, "font fallback: empty font path; skipped");
                return false;
            }
            var single = new List<FontCandidate>
            {
                new FontCandidate { Path = fontPath, FaceIndex = 0, Role = "primary" }
            };
            return TryCreateAndAttachChain(env, single, log, configuredFontName);
        }

        public static bool TryCreateAndAttachChain(RuntimeEnv env, List<FontCandidate> candidates, Action<string> log, string configuredFontName = null)
        {
            try
            {
                if (env == null || env.TmpFontAssetType == null)
                {
                    if (!_loggedNoTmp) { _loggedNoTmp = true; FontReflectionOps.SafeLog(log, "font fallback: TMPro not loaded; skipped"); }
                    return false;
                }
                if (candidates == null || candidates.Count == 0)
                {
                    FontReflectionOps.SafeLog(log, "font fallback: empty font chain; skipped");
                    return false;
                }

                _activeAtlasSize = FontAssetFactory.ResolveAtlasSize(env);
                _fontEngineLoadFaceAvailable = FontAssetFactory.ProbeFontEngineLoadFontFace(env);

                var settingsInstance = FontReflectionOps.GetTmpSettingsInstance(env.TmpSettingsType);
                var liveFonts = FontReflectionOps.FindLiveFontAssets(env);

                // 纯 uGUI 游戏或首个 TMP 场景尚未加载：TMP_Settings.instance == null 且无存活 TMP_FontAsset，安全延后防 NRE
                if (!_tmpChainBuilt && FontReflectionOps.IsUnityNull(settingsInstance) && liveFonts.Count == 0)
                {
                    if (!_loggedDeferred)
                    {
                        _loggedDeferred = true;
                        FontReflectionOps.SafeLog(log, "font fallback: TMP_Settings.instance is null and no live TMP_FontAsset; deferring to sceneLoaded");
                    }
                    return false;
                }

                if (!_tmpChainBuilt || !HasAnyAliveNode(_tmpChain))
                {
                    BuildTmpChain(env, candidates, configuredFontName, log);
                }

                if (_tmpChain.Count == 0) return false;
                _tmpActive = true;

                for (int i = 0; i < _tmpChain.Count; ++i)
                    FontProviders.EnsureMaterialShader(_tmpChain[i].Asset, liveFonts, env.MaterialType, env.ShaderType, log);

                var newlyUpdated = new List<object>();
                var completedDefault = new List<object>();
                bool settingsAdded = false;
                if (!FontReflectionOps.IsUnityNull(settingsInstance))
                {
                    settingsAdded = FontProviders.AttachChainToTmpSettings(env, settingsInstance, _tmpChain, newlyUpdated, completedDefault);
                    for (int i = 0; i < completedDefault.Count; ++i)
                    {
                        if (FontProviders.MarkFontAttached(completedDefault[i])) ++_attachedTmpFonts;
                    }
                }

                int attachedLive = 0;
                for (int i = 0; i < liveFonts.Count; ++i)
                {
                    var live = liveFonts[i];
                    if (FontProviders.IsChainAsset(_tmpChain, live)) continue;
                    bool chainComplete;
                    if (FontProviders.AttachChainToFont(live, _tmpChain, out chainComplete))
                    {
                        ++attachedLive;
                        if (chainComplete && FontProviders.MarkFontAttached(live)) ++_attachedTmpFonts;
                        if (!ContainsSame(newlyUpdated, live)) newlyUpdated.Add(live);
                    }
                    else if (chainComplete)
                    {
                        FontProviders.MarkFontAttached(live);
                    }
                }

                if (newlyUpdated.Count > 0)
                {
                    for (int i = 0; i < newlyUpdated.Count; ++i)
                        FontProviders.InvalidateFontNegativeCache(env, newlyUpdated[i], clearStaticLookup: true);
                    FontProviders.RefreshActiveTmpTexts(env, newlyUpdated);
                }

                if (!_loggedAttached || settingsAdded || attachedLive > 0)
                {
                    _loggedAttached = true;
                    FontReflectionOps.SafeLog(log, "font fallback: ready (chain=" + _tmpChain.Count
                        + ", primary=" + Path.GetFileName(_tmpChain[0].Candidate.Path)
                        + ", tier=" + _tmpChain[0].Tier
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
            return FontProviders.EnsureMaterialShader(fallbackAsset, liveFonts, materialType, _activeEnv != null ? _activeEnv.ShaderType : null, log);
        }

        public static bool AttachToFontAsset(object targetFontAsset, object fallbackFontAsset)
        {
            bool present;
            return FontProviders.AttachSingleFallbackToFont(targetFontAsset, fallbackFontAsset, out present);
        }

        public static void EnsureAttachedNow()
        {
            if (!_installed || _activeEnv == null || _activeCandidates == null || _activeCandidates.Count == 0) return;
            if (ShouldAttach != null && !ShouldAttach()) return;
            try
            {
                if (!_sceneSubscribed) SubscribeSceneLoaded(_activeEnv, _activeLog);
                if (!_logSubscribed) SubscribeLogSelfHealer();
                RefreshEnvIfIncomplete(_activeEnv);
                EnsureHooksInstalled(_activeEnv, _activeLog);
                AttachAllFrameworks(_activeEnv, _activeCandidates, _activeConfiguredFont, _activeLog);
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(_activeLog, "font fallback: deferred attach failed: " + FontReflectionOps.Unwrap(error).Message);
            }
        }

        public static bool HealMissingGlyph(string fontName, uint codepoint)
        {
            if (_activeEnv == null || _activeEnv.TmpFontAssetType == null || String.IsNullOrEmpty(fontName))
                return false;
            try
            {
                if (_tmpChain.Count == 0 && _activeCandidates != null && _activeCandidates.Count > 0)
                    TryCreateAndAttachChain(_activeEnv, _activeCandidates, _activeLog, _activeConfiguredFont);
                if (_tmpChain.Count == 0) return false;

                var liveFonts = FontReflectionOps.FindLiveFontAssets(_activeEnv);
                var matched = new List<object>();
                for (int i = 0; i < liveFonts.Count; ++i)
                {
                    var font = liveFonts[i];
                    if (FontProviders.IsChainAsset(_tmpChain, font)) continue;
                    var name = FontReflectionOps.GetStringMember(font, "name");
                    if (String.Equals(name, fontName, StringComparison.OrdinalIgnoreCase))
                        matched.Add(font);
                }
                if (matched.Count == 0) return false;

                for (int i = 0; i < matched.Count; ++i)
                {
                    bool chainComplete;
                    if (FontProviders.AttachChainToFont(matched[i], _tmpChain, out chainComplete))
                    {
                        if (chainComplete && FontProviders.MarkFontAttached(matched[i])) ++_attachedTmpFonts;
                    }
                    else if (chainComplete)
                    {
                        FontProviders.MarkFontAttached(matched[i]);
                    }
                    FontProviders.InvalidateFontMissingGlyph(_activeEnv, matched[i], codepoint);
                }
                FontProviders.RefreshActiveTmpTexts(_activeEnv, matched);
                return true;
            }
            catch
            {
                return false;
            }
        }

        public static int DrainPendingSelfHeals(int maxPerTick = 8)
        {
            Interlocked.Exchange(ref _drainScheduled, 0);
            if (!_installed || _activeEnv == null) return 0;
            if (ShouldAttach != null && !ShouldAttach()) return 0;
            int healed = _selfHealer.DrainPendingHeals(HealMissingGlyph, maxPerTick);
            if (_selfHealer.HasPendingHeals)
                SchedulePendingHealDrain();
            return healed;
        }

        public static JSONObject GetStatusJson()
        {
            var frameworks = new JSONObject();
            frameworks["tmp"] = _tmpActive;
            frameworks["ugui"] = FontProviders.UguiActive;
            frameworks["uiToolkit"] = FontProviders.UiToolkitActive;

            var atlas = new JSONObject();
            atlas["pointSize"] = FontAssetFactory.DefaultSamplingPointSize;
            atlas["padding"] = FontAssetFactory.DefaultAtlasPadding;
            atlas["width"] = _activeAtlasSize;
            atlas["height"] = _activeAtlasSize;

            var chainArr = new JSONArray();
            for (int i = 0; i < _chainRecords.Count; ++i)
            {
                var r = _chainRecords[i];
                var item = new JSONObject();
                item["role"] = r.Role ?? "";
                item["file"] = r.File ?? "";
                item["faceIndex"] = r.FaceIndex;
                item["tier"] = r.Tier ?? "none";
                item["verified"] = r.Verified;
                item["reason"] = r.Reason ?? "";
                chainArr.Add(item);
            }

            var unresolvable = new JSONArray();
            var samples = _selfHealer.SnapshotUnresolvableSamples();
            for (int i = 0; i < samples.Length; ++i)
                unresolvable.Add(samples[i]);

            var status = new JSONObject();
            status["installed"] = _installed;
            status["frameworks"] = frameworks;
            status["atlas"] = atlas;
            status["fontEngineLoadFace"] = _fontEngineLoadFaceAvailable;
            status["chain"] = chainArr;
            status["attachedTmpFonts"] = _attachedTmpFonts;
            status["attachedUiToolkitPanels"] = FontProviders.AttachedUiToolkitPanels;
            status["uguiSwaps"] = FontProviders.UguiSwapCount;
            status["healedGlyphCount"] = _selfHealer.HealedGlyphCount;
            status["unresolvableSamples"] = unresolvable;
            return status;
        }

        public static JSONObject BuildCapabilitiesSummary()
        {
            var summary = new JSONObject();
            summary["installed"] = _installed;
            summary["tmp"] = _tmpActive;
            summary["ugui"] = FontProviders.UguiActive;
            summary["uiToolkit"] = FontProviders.UiToolkitActive;
            summary["chainCount"] = _tmpChain.Count;
            summary["attachedTmpFonts"] = _attachedTmpFonts;
            summary["attachedUiToolkitPanels"] = FontProviders.AttachedUiToolkitPanels;
            summary["uguiSwaps"] = FontProviders.UguiSwapCount;
            summary["healedGlyphCount"] = _selfHealer.HealedGlyphCount;
            return summary;
        }

        internal static void OnSceneEvent()
        {
            if (_activeEnv == null || _activeCandidates == null || _activeCandidates.Count == 0) return;
            if (ShouldAttach != null && !ShouldAttach()) return;
            try
            {
                RefreshEnvIfIncomplete(_activeEnv);
                EnsureHooksInstalled(_activeEnv, _activeLog);
                AttachAllFrameworks(_activeEnv, _activeCandidates, _activeConfiguredFont, _activeLog);
            }
            catch { }
        }

        internal static void AttachDynamicTmpFont(object targetFont, bool fromReadFontAssetDefinition = false)
        {
            if (_activeEnv == null || FontReflectionOps.IsUnityNull(targetFont)) return;
            if (ShouldAttach != null && !ShouldAttach()) return;
            try
            {
                if (_tmpChain.Count == 0 && _activeCandidates != null && _activeCandidates.Count > 0 && _activeEnv.TmpFontAssetType != null)
                {
                    BuildTmpChain(_activeEnv, _activeCandidates, _activeConfiguredFont, _activeLog);
                    if (_tmpChain.Count > 0)
                    {
                        _tmpActive = true;
                        var live = FontReflectionOps.FindLiveFontAssets(_activeEnv);
                        if (!ContainsSame(live, targetFont)) live.Add(targetFont);
                        for (int i = 0; i < _tmpChain.Count; ++i)
                            FontProviders.EnsureMaterialShader(_tmpChain[i].Asset, live, _activeEnv.MaterialType, _activeEnv.ShaderType, _activeLog);
                    }
                }
                if (_tmpChain.Count == 0 || FontProviders.IsChainAsset(_tmpChain, targetFont)) return;

                bool chainComplete;
                bool added = FontProviders.AttachChainToFont(targetFont, _tmpChain, out chainComplete);
                if (chainComplete && FontProviders.MarkFontAttached(targetFont) && added)
                    ++_attachedTmpFonts;
                if (added)
                    FontProviders.InvalidateFontNegativeCache(_activeEnv, targetFont, clearStaticLookup: !fromReadFontAssetDefinition);
            }
            catch { }
        }

        internal static bool HandleUguiText(object textComponent, string text)
        {
            if (_activeEnv == null || _activeCandidates == null) return false;
            if (ShouldAttach != null && !ShouldAttach()) return false;
            return FontProviders.EnsureUguiTextFont(_activeEnv, _activeCandidates, _activeConfiguredFont, _activeLog, textComponent, text);
        }

        public static bool IsUnityNull(object obj) { return FontReflectionOps.IsUnityNull(obj); }
        public static Type FindType(string fullName, params string[] assemblyHints) { return FontReflectionOps.FindType(fullName, assemblyHints); }
        internal static IntPtr TryGetIl2CppPointer(object obj) { return FontReflectionOps.TryGetIl2CppPointer(obj); }
        internal static bool VerifyCanRenderCjk(RuntimeEnv env, object fontAsset) { return FontAssetFactory.VerifyCanRenderCjk(env, fontAsset); }
        public static bool VerifyAssetGlyphs(RuntimeEnv env, object fontAsset, string role, out FontProbeResult result)
        {
            return FontAssetFactory.VerifyAssetGlyphs(env, fontAsset, role, out result);
        }
        internal static object CombineSceneLoadedHandler(object current, object added, Type handlerType, Action<string> log)
        {
            return FontAssetFactory.CombineSceneLoadedHandler(current, added, handlerType, log);
        }

        private static void BuildTmpChain(RuntimeEnv env, List<FontCandidate> candidates, string configuredFontName, Action<string> log)
        {
            _tmpChain.Clear();
            _chainRecords.Clear();
            _tmpChainBuilt = true;

            for (int i = 0; i < candidates.Count; ++i)
            {
                var cand = candidates[i];
                string tierUsed;
                FontProbeResult probe;
                var created = FontAssetFactory.CreateFallbackAssetForType(
                    env, env.TmpFontAssetType, cand, configuredFontName, log, out tierUsed, out probe);
                var fileName = Path.GetFileName(cand.Path);
                if (!FontReflectionOps.IsUnityNull(created))
                {
                    FontReflectionOps.MarkPersistent(env, created);
                    _tmpChain.Add(new FontChainNode
                    {
                        Candidate = cand,
                        Asset = created,
                        Tier = tierUsed,
                        Probe = probe
                    });
                    _chainRecords.Add(new FontChainRecord
                    {
                        Role = cand.Role,
                        File = fileName,
                        FaceIndex = cand.FaceIndex,
                        Tier = tierUsed,
                        Verified = probe != null && probe.Verified,
                        Reason = probe != null ? probe.Reason : "ok"
                    });
                }
                else
                {
                    _chainRecords.Add(new FontChainRecord
                    {
                        Role = cand.Role,
                        File = fileName,
                        FaceIndex = cand.FaceIndex,
                        Tier = tierUsed,
                        Verified = false,
                        Reason = probe != null ? probe.Reason : "create-failed"
                    });
                    FontReflectionOps.SafeLog(log, "font fallback: skipping " + cand.Role + " (" + fileName + "): " + (probe != null ? probe.Reason : "create-failed"));
                }
            }
        }

        private static bool HasAnyAliveNode(List<FontChainNode> chain)
        {
            for (int i = 0; i < chain.Count; ++i)
                if (!FontReflectionOps.IsUnityNull(chain[i].Asset)) return true;
            return false;
        }

        private static bool ContainsSame(List<object> list, object item)
        {
            for (int i = 0; i < list.Count; ++i)
                if (FontReflectionOps.SameObject(list[i], item)) return true;
            return false;
        }

        private static void AttachAllFrameworks(RuntimeEnv env, List<FontCandidate> candidates, string configuredFont, Action<string> log)
        {
            if (env.TmpFontAssetType != null)
            {
                TryCreateAndAttachChain(env, candidates, log, configuredFont);
            }
            else if (!_loggedNoTmp)
            {
                _loggedNoTmp = true;
                FontReflectionOps.SafeLog(log, _sceneSubscribed
                    ? "font fallback: TMPro not loaded yet; will retry on sceneLoaded"
                    : "font fallback: TMPro not loaded; skipped");
            }

            if (env.TextCoreFontAssetType != null && env.PanelTextSettingsType != null)
            {
                FontProviders.TryAttachUiToolkit(env, candidates, configuredFont, log);
            }
        }

        private static void RefreshEnvIfIncomplete(RuntimeEnv env)
        {
            if (env.TmpFontAssetType == null || env.TmpSettingsType == null || env.UnityFontType == null
                || env.TextCoreFontAssetType == null || env.PanelTextSettingsType == null || env.UguiTextType == null)
            {
                try
                {
                    if (env.RefreshMissingTypes != null) env.RefreshMissingTypes(env);
                    else FontAssetFactory.RefreshRuntimeEnv(env);
                }
                catch { }
            }
        }

        private static void EnsureHooksInstalled(RuntimeEnv env, Action<string> log)
        {
            FontHooks.InstallLifecycleHooks(env, log);
        }

        private static void SubscribeSceneLoaded(RuntimeEnv env, Action<string> log)
        {
            if (_sceneSubscribed) return;
            var openHandler = typeof(FontFallback).GetMethod("OnSceneLoaded", FontReflectionOps.StaticFlags);
            if (FontAssetFactory.SubscribeSceneLoaded(env, openHandler, log))
                _sceneSubscribed = true;
        }

        private static void SubscribeLogSelfHealer()
        {
            if (_logSubscribed) return;
            if (UnityCoreReflect.TryHookApplicationLogMessageReceived(OnUnityLogMessage))
                _logSubscribed = true;
        }

        // Strict O(1) log listener: ONLY parses & enqueues onto bounded queue; NEVER calls Unity APIs synchronously!
        private static void OnUnityLogMessage(string condition, string stackTrace, int logType)
        {
            if (!_installed || _activeEnv == null) return;
            if (ShouldAttach != null && !ShouldAttach()) return;
            if (_selfHealer.EnqueuePendingHeal(condition))
                SchedulePendingHealDrain();
        }

        private static void SchedulePendingHealDrain()
        {
            var enqueue = EnqueueMainThread;
            if (enqueue == null) return;
            if (Interlocked.CompareExchange(ref _drainScheduled, 1, 0) == 0)
            {
                try { enqueue(_drainSelfHealsAction); }
                catch { Interlocked.Exchange(ref _drainScheduled, 0); }
            }
        }

        private static void OnSceneLoaded<TScene, TMode>(TScene scene, TMode mode)
        {
            RuntimeIndex.Shared.Invalidate();
            OnSceneEvent();
        }
    }
}
