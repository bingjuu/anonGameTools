// Copyright 2026 anonGameTools contributors
// Licensed under the Apache License, Version 2.0 (Apache-2.0).
//
// Safe read-only renderer demosaic (Mono & IL2CPP shared, zero UnityEngine compile-time references).
// TEMPORARY_UPSTREAM_WORKAROUND: Upstream UniversalUnityDemosaics v1.7 DumbRendererDemosaic
// invokes the cloning getter on every Renderer inside an infinite coroutine, detaching
// runtime-updated materials in Naninovel, Spine, Live2D, and VideoPlayer games (causing
// black screens and unbounded material leaks).
// This original implementation inspects ONLY sharedMaterials (falling back to sharedMaterial)
// on a low-frequency timer + SceneManager.sceneLoaded, and disables matching renderers via
// enabled = false without ever mutating or cloning materials.

using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;
using BepInEx.Configuration;

namespace UnityTools
{
    public static class SafeRendererDemosaic
    {
        public const string PluginGuid = "UnityTools.SafeRendererDemosaic";
        public const string ConfigFileName = "UnityTools.SafeRendererDemosaic.cfg";
        public const string DefaultKeywords = "mozaic/mosaic/mozaik/mosaik/pixelate/censor/cenzor/masaco";
        public const float DefaultScanIntervalSeconds = 15.0f;

        private const BindingFlags StaticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
        private const BindingFlags InstanceFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance;

        private struct TypePair : IEquatable<TypePair>
        {
            public readonly Type Source;
            public readonly Type Target;
            public TypePair(Type source, Type target) { Source = source; Target = target; }
            public bool Equals(TypePair other) { return Source == other.Source && Target == other.Target; }
            public override bool Equals(object obj) { return obj is TypePair && Equals((TypePair)obj); }
            public override int GetHashCode() { return ((Source != null ? Source.GetHashCode() : 0) * 397) ^ (Target != null ? Target.GetHashCode() : 0); }
        }

        public sealed class RuntimeEnv
        {
            public Type RendererType;
            public Type ResourcesType;
            public Type SceneManagerType;
            public Type Il2CppTypeHelper;
            public Type DelegateSupportType;
            public Func<IEnumerable<object>> FindRenderersOverride;
            internal bool _findResolved;
            internal MethodInfo _findMethod;
            internal object _findArg;
            internal bool _findTakesArg;
        }

        private static bool _installed;
        private static bool _sceneSubscribed;
        private static bool _enabled;
        private static bool _sceneDirty;
        private static float _nextScanTime;
        private static float _lastTickTime = -1f;
        private static int _disabledCount;
        private static ConfigFile _config;
        private static ConfigEntry<bool> _enabledEntry;
        private static ConfigEntry<string> _keywordsEntry;
        private static string[] _keywords = new string[0];
        private static RuntimeEnv _activeEnv;
        private static Action<string> _activeLog;
        private static readonly object CleanMarker = new object();
        private const int MaxCleanRendererCache = 16384;
        private static readonly HashSet<long> _cleanRendererPtrs = new HashSet<long>();
        private static ConditionalWeakTable<object, object> _cleanManagedRenderers = new ConditionalWeakTable<object, object>();
        private static int _cleanManagedCount;
        private static readonly Dictionary<TypePair, MethodInfo> _castMethodCache = new Dictionary<TypePair, MethodInfo>();
        private const long FrameBudgetMs = 4;
        private static IList _pendingScanRenderers;
        private static int _scanCursor;
        public static long FrameBudgetMsOverride = -1;

        public static float ScanIntervalSeconds = DefaultScanIntervalSeconds;
        public static ConfigFile Config { get { return _config; } }
        public static bool IsActive { get { return _installed && _enabled; } }
        public static int DisabledCount { get { return _disabledCount; } }
        public static int CleanRendererCacheCount { get { return _cleanRendererPtrs.Count + _cleanManagedCount; } }
        public static string[] ActiveKeywords { get { return _keywords; } }
        public static bool HasPendingSlicedScan { get { return _pendingScanRenderers != null && _scanCursor < _pendingScanRenderers.Count; } }

        private static void ClearCleanRenderers()
        {
            _cleanRendererPtrs.Clear();
            _cleanManagedRenderers = new ConditionalWeakTable<object, object>();
            _cleanManagedCount = 0;
            _pendingScanRenderers = null;
            _scanCursor = 0;
        }

        private static bool IsCleanRenderer(object renderer, long nativePtr)
        {
            if (nativePtr != 0) return _cleanRendererPtrs.Contains(nativePtr);
            object marker;
            return renderer != null && _cleanManagedRenderers.TryGetValue(renderer, out marker);
        }

        private static void MarkCleanRenderer(object renderer, long nativePtr)
        {
            if (nativePtr != 0)
            {
                if (_cleanRendererPtrs.Count >= MaxCleanRendererCache && !_cleanRendererPtrs.Contains(nativePtr))
                    _cleanRendererPtrs.Clear();
                _cleanRendererPtrs.Add(nativePtr);
                return;
            }
            if (renderer == null) return;
            object existing;
            if (!_cleanManagedRenderers.TryGetValue(renderer, out existing))
            {
                if (_cleanManagedCount >= MaxCleanRendererCache)
                {
                    _cleanManagedRenderers = new ConditionalWeakTable<object, object>();
                    _cleanManagedCount = 0;
                }
                _cleanManagedRenderers.Add(renderer, CleanMarker);
                ++_cleanManagedCount;
            }
        }

        public static void ResetForTests()
        {
            if (_config != null)
            {
                try { _config.SettingChanged -= OnSettingChanged; } catch { }
            }
            _installed = false;
            _sceneSubscribed = false;
            _enabled = false;
            _sceneDirty = false;
            _nextScanTime = 0f;
            _lastTickTime = -1f;
            _disabledCount = 0;
            _config = null;
            _enabledEntry = null;
            _keywordsEntry = null;
            _keywords = new string[0];
            _activeEnv = null;
            _activeLog = null;
            ClearCleanRenderers();
            _castMethodCache.Clear();
            ScanIntervalSeconds = DefaultScanIntervalSeconds;
            FrameBudgetMsOverride = -1;
        }

        public static void Install(Action<string> log, string configPathOverride = null, RuntimeEnv envOverride = null)
        {
            try
            {
                if (_installed) return;
                _activeLog = log;

                var cfgPath = ResolveConfigPath(configPathOverride);
                if (String.IsNullOrEmpty(cfgPath) || !File.Exists(cfgPath))
                    return;

                _config = new ConfigFile(cfgPath, false);
                _enabledEntry = _config.Bind(
                    "General",
                    "Enabled",
                    false,
                    "Enable safe read-only renderer demosaic (reads sharedMaterials only; avoids cloning materials).");
                _keywordsEntry = _config.Bind(
                    "General",
                    "Mozaic search strings",
                    DefaultKeywords,
                    "Slash-separated case-insensitive keywords matched against renderer name, sharedMaterial name, and shader name.");
                _config.SettingChanged += OnSettingChanged;

                ApplyConfigValues();

                _activeEnv = envOverride ?? DiscoverRuntimeEnv();
                _installed = true;
                _nextScanTime = 0f;
                _lastTickTime = -1f;

                SubscribeSceneLoaded(_activeEnv, log);

                if (_enabled)
                {
                    SafeLog(log, "[SafeRendererDemosaic] Enabled (sharedMaterials-only, keywords=" + (_keywordsEntry.Value ?? "") + ")");
                    ScanNow(true);
                }
            }
            catch (Exception error)
            {
                SafeLog(log, "[SafeRendererDemosaic] Install failed: " + Unwrap(error).Message);
            }
        }

        public static void ReloadConfig()
        {
            if (_config == null) return;
            try
            {
                _config.Reload();
                ApplyConfigValues();
                ClearCleanRenderers();
                _sceneDirty = false;
                _nextScanTime = 0f;
                if (_enabled) ScanNow(true);
            }
            catch (Exception error)
            {
                SafeLog(_activeLog, "[SafeRendererDemosaic] Config reload failed: " + Unwrap(error).Message);
            }
        }

        public static void Tick(float realtimeSinceStartup)
        {
            if (!_installed || !_enabled || _keywords == null || _keywords.Length == 0) return;
            if (_lastTickTime >= 0f && realtimeSinceStartup < _lastTickTime)
                _nextScanTime = realtimeSinceStartup;
            _lastTickTime = realtimeSinceStartup;

            if (HasPendingSlicedScan)
            {
                ScanNow(true);
                return;
            }

            if (!_sceneDirty && realtimeSinceStartup < _nextScanTime) return;
            _sceneDirty = false;
            var interval = ScanIntervalSeconds > 0.05f ? ScanIntervalSeconds : DefaultScanIntervalSeconds;
            _nextScanTime = realtimeSinceStartup + interval;
            ScanNow(true);
        }

        public static int ScanNow()
        {
            return ScanNow(false);
        }

        public static int ScanNow(bool budgetSliced)
        {
            if (!_enabled || _keywords == null || _keywords.Length == 0 || _activeEnv == null)
            {
                _pendingScanRenderers = null;
                _scanCursor = 0;
                return 0;
            }

            int disabled = 0;
            try
            {
                if (!budgetSliced || !HasPendingSlicedScan)
                {
                    var renderers = EnumerateRenderers(_activeEnv);
                    if (renderers == null)
                    {
                        _pendingScanRenderers = null;
                        _scanCursor = 0;
                        return 0;
                    }
                    _pendingScanRenderers = renderers;
                    _scanCursor = 0;
                }

                var clock = budgetSliced ? Stopwatch.StartNew() : null;
                long budgetMs = FrameBudgetMsOverride >= 0 ? FrameBudgetMsOverride : FrameBudgetMs;
                int processedInSlice = 0;
                int total = _pendingScanRenderers.Count;
                var rendererType = _activeEnv.RendererType;

                while (_scanCursor < total)
                {
                    if (budgetSliced && processedInSlice > 0 && clock.ElapsedMilliseconds >= budgetMs)
                        return disabled;

                    var raw = _pendingScanRenderers[_scanCursor++];
                    ++processedInSlice;
                    try
                    {
                        if (raw == null) continue;
                        var nativePtr = FontFallback.TryGetIl2CppPointer(raw).ToInt64();
                        if (IsCleanRenderer(raw, nativePtr)) continue;

                        var renderer = rendererType != null ? CastToType(raw, rendererType) : raw;
                        if (FontFallback.IsUnityNull(renderer)) continue;
                        if (rendererType != null && !rendererType.IsInstanceOfType(renderer)) continue;
                        if (!MosaicReflect.GetBool(renderer, "enabled", false)) continue;

                        var gameObject = MosaicReflect.GetMember(renderer, "gameObject");
                        if (FontFallback.IsUnityNull(gameObject)) continue;
                        if (!IsSceneLoaded(gameObject))
                        {
                            MarkCleanRenderer(raw, nativePtr);
                            continue;
                        }

                        var reason = MatchRenderer(renderer, gameObject, _keywords);
                        if (reason == null)
                        {
                            MarkCleanRenderer(raw, nativePtr);
                            continue;
                        }

                        var path = MosaicReflect.HierarchyPath(gameObject);
                        if (String.IsNullOrEmpty(path)) path = MosaicReflect.GetString(renderer, "name");
                        if (MosaicReflect.SetMember(renderer, "enabled", false))
                        {
                            ++disabled;
                            ++_disabledCount;
                            SafeLog(_activeLog, "[SafeRendererDemosaic] Disabling mosaic renderer " + path + " (matched: " + reason + ")");
                        }
                    }
                    catch
                    {
                        // Isolate single stripped/broken renderer from aborting the rest of the scan.
                    }
                }

                _pendingScanRenderers = null;
                _scanCursor = 0;
            }
            catch (Exception error)
            {
                _pendingScanRenderers = null;
                _scanCursor = 0;
                SafeLog(_activeLog, "[SafeRendererDemosaic] Scan failed: " + Unwrap(error).Message);
            }
            return disabled;
        }

        public static string[] ParseKeywords(string raw)
        {
            if (String.IsNullOrEmpty(raw)) return new string[0];
            var parts = raw.Split('/');
            var result = new List<string>(parts.Length);
            for (int i = 0; i < parts.Length; ++i)
            {
                var item = parts[i] == null ? "" : parts[i].Trim();
                if (item.Length == 0) continue;
                bool duplicate = false;
                for (int j = 0; j < result.Count; ++j)
                {
                    if (String.Equals(result[j], item, StringComparison.OrdinalIgnoreCase))
                    {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) result.Add(item);
            }
            return result.ToArray();
        }

        public static string MatchRenderer(object renderer, object gameObject, string[] keywords)
        {
            if (renderer == null || keywords == null || keywords.Length == 0) return null;

            var rendererName = MosaicReflect.GetString(renderer, "name");
            var hit = FindMatchingKeyword(rendererName, keywords);
            if (hit != null) return "name:" + hit;

            var goName = gameObject == null ? "" : MosaicReflect.GetString(gameObject, "name");
            if (!String.IsNullOrEmpty(goName) && !String.Equals(goName, rendererName, StringComparison.Ordinal))
            {
                hit = FindMatchingKeyword(goName, keywords);
                if (hit != null) return "object:" + hit;
            }

            foreach (var mat in ReadSharedMaterialsOnly(renderer))
            {
                var matName = MosaicReflect.GetString(mat, "name");
                hit = FindMatchingKeyword(matName, keywords);
                if (hit != null) return "sharedMaterial:" + matName + " (" + hit + ")";

                var shader = MosaicReflect.GetMember(mat, "shader");
                if (!FontFallback.IsUnityNull(shader))
                {
                    var shaderName = MosaicReflect.GetString(shader, "name");
                    hit = FindMatchingKeyword(shaderName, keywords);
                    if (hit != null) return "shader:" + shaderName + " (" + hit + ")";
                }
            }
            return null;
        }

        // Strictly read-only inspection: ONLY reads sharedMaterials (falling back to sharedMaterial).
        private static IEnumerable<object> ReadSharedMaterialsOnly(object renderer)
        {
            object raw;
            bool gotSharedArray = false;
            try
            {
                gotSharedArray = MosaicReflect.TryGetMember(renderer, "sharedMaterials", out raw) && raw != null;
            }
            catch
            {
                raw = null;
            }

            if (gotSharedArray)
            {
                foreach (var item in EnumerateAny(raw))
                {
                    if (!FontFallback.IsUnityNull(item)) yield return item;
                }
                yield break;
            }

            object single = null;
            try
            {
                MosaicReflect.TryGetMember(renderer, "sharedMaterial", out single);
            }
            catch
            {
                single = null;
            }
            if (!FontFallback.IsUnityNull(single)) yield return single;
        }

        private static string FindMatchingKeyword(string candidate, string[] keywords)
        {
            if (String.IsNullOrEmpty(candidate)) return null;
            for (int i = 0; i < keywords.Length; ++i)
            {
                var kw = keywords[i];
                if (!String.IsNullOrEmpty(kw) && candidate.IndexOf(kw, StringComparison.OrdinalIgnoreCase) >= 0)
                    return kw;
            }
            return null;
        }

        private static void OnSettingChanged(object sender, SettingChangedEventArgs args)
        {
            try
            {
                ApplyConfigValues();
                ClearCleanRenderers();
                _sceneDirty = false;
                _nextScanTime = 0f;
                SafeLog(_activeLog, "[SafeRendererDemosaic] Config updated (enabled=" + (_enabled ? "true" : "false")
                    + ", keywords=" + (_keywordsEntry != null ? (_keywordsEntry.Value ?? "") : "") + ")");
                if (_enabled) ScanNow(true);
            }
            catch (Exception error)
            {
                SafeLog(_activeLog, "[SafeRendererDemosaic] SettingChanged failed: " + Unwrap(error).Message);
            }
        }

        private static void ApplyConfigValues()
        {
            _enabled = _enabledEntry != null && _enabledEntry.Value;
            _keywords = ParseKeywords(_keywordsEntry == null ? "" : _keywordsEntry.Value);
        }

        private static bool IsSceneLoaded(object gameObject)
        {
            try
            {
                var scene = MosaicReflect.GetMember(gameObject, "scene");
                if (scene == null) return false;
                return MosaicReflect.GetBool(scene, "isLoaded", false);
            }
            catch
            {
                return false;
            }
        }

        private static RuntimeEnv DiscoverRuntimeEnv()
        {
            return new RuntimeEnv
            {
                RendererType = FontFallback.FindType("UnityEngine.Renderer", "UnityEngine.CoreModule", "UnityEngine"),
                ResourcesType = FontFallback.FindType("UnityEngine.Resources", "UnityEngine.CoreModule", "UnityEngine"),
                SceneManagerType = FontFallback.FindType("UnityEngine.SceneManagement.SceneManager", "UnityEngine.CoreModule", "UnityEngine"),
                Il2CppTypeHelper = FontFallback.FindType("Il2CppInterop.Runtime.Il2CppType", "Il2CppInterop.Runtime"),
                DelegateSupportType = FontFallback.FindType("Il2CppInterop.Runtime.DelegateSupport", "Il2CppInterop.Runtime")
            };
        }

        private static IList EnumerateRenderers(RuntimeEnv env)
        {
            if (env == null) return null;
            if (env.FindRenderersOverride != null) return ToRawList(env.FindRenderersOverride());
            if (env.ResourcesType == null || env.RendererType == null) return null;

            if (!env._findResolved)
            {
                env._findResolved = true;
                var monoMethod = env.ResourcesType.GetMethod("FindObjectsOfTypeAll", StaticFlags, null, new[] { typeof(Type) }, null);
                if (monoMethod != null)
                {
                    env._findMethod = monoMethod;
                    env._findArg = env.RendererType;
                    env._findTakesArg = true;
                }
                else if (env.Il2CppTypeHelper != null)
                {
                    var fromMethod = env.Il2CppTypeHelper.GetMethod("From", StaticFlags, null, new[] { typeof(Type) }, null);
                    if (fromMethod != null)
                    {
                        var il2cppType = fromMethod.Invoke(null, new object[] { env.RendererType });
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
                            if (il2cppMethod != null)
                            {
                                env._findMethod = il2cppMethod;
                                env._findArg = il2cppType;
                                env._findTakesArg = true;
                            }
                        }
                    }
                }
                if (env._findMethod == null)
                {
                    foreach (var m in env.ResourcesType.GetMethods(StaticFlags))
                    {
                        if (m.Name == "FindObjectsOfTypeAll" && m.IsGenericMethodDefinition && m.GetParameters().Length == 0)
                        {
                            env._findMethod = m.MakeGenericMethod(env.RendererType);
                            env._findArg = null;
                            env._findTakesArg = false;
                            break;
                        }
                    }
                }
            }

            if (env._findMethod == null) return null;
            var raw = env._findMethod.Invoke(null, env._findTakesArg ? new[] { env._findArg } : null);
            return ToRawList(raw);
        }

        private static IList ToRawList(object raw)
        {
            if (raw == null) return null;
            var ilist = raw as IList;
            if (ilist != null && (ilist.IsFixedSize || raw is Array)) return ilist;
            var list = new List<object>();
            foreach (var item in EnumerateAny(raw)) list.Add(item);
            return list;
        }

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

                var openHandler = typeof(SafeRendererDemosaic).GetMethod("OnSceneLoaded", StaticFlags);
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
                            SafeLog(log, "[SafeRendererDemosaic] sceneLoaded subscribe failed: " + Unwrap(addErr).Message);
                            return;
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
                        _sceneSubscribed = true;
                    }
                }
            }
            catch (Exception error)
            {
                SafeLog(log, "[SafeRendererDemosaic] sceneLoaded subscribe failed: " + Unwrap(error).Message);
            }
        }

        private static object CombineSceneLoadedHandler(object current, object added, Type handlerType, Action<string> log)
        {
            if (FontFallback.IsUnityNull(current)) return added;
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
            var il2cppDelegateType = FontFallback.FindType("Il2CppSystem.Delegate", "Il2Cppmscorlib", "Il2CppSystem.Private.CoreLib");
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
            SafeLog(log, "[SafeRendererDemosaic] could not combine with existing sceneLoaded handler; preserving existing listeners");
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

        private static void OnSceneLoaded<TScene, TMode>(TScene scene, TMode mode)
        {
            if (!_installed || !_enabled) return;
            ClearCleanRenderers();
            _sceneDirty = false;
            if (_lastTickTime >= 0f)
            {
                var interval = ScanIntervalSeconds > 0.05f ? ScanIntervalSeconds : DefaultScanIntervalSeconds;
                _nextScanTime = _lastTickTime + interval;
            }
            else
            {
                _nextScanTime = 0f;
            }
            ScanNow(true);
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

        private static string ResolveConfigPath(string configPathOverride)
        {
            if (!String.IsNullOrEmpty(configPathOverride)) return configPathOverride;
            try
            {
                var pathsType = FontFallback.FindType("BepInEx.Paths");
                if (pathsType != null)
                {
                    var prop = pathsType.GetProperty("ConfigPath", StaticFlags);
                    var dir = prop != null ? prop.GetValue(null, null) as string : null;
                    if (!String.IsNullOrEmpty(dir)) return Path.Combine(dir, ConfigFileName);
                }
            }
            catch { }
            try
            {
                var loc = typeof(SafeRendererDemosaic).Assembly.Location;
                if (!String.IsNullOrEmpty(loc))
                {
                    var dir = Path.GetDirectoryName(loc);
                    var bep = dir != null ? Directory.GetParent(dir) : null;
                    if (bep != null && String.Equals(bep.Name, "BepInEx", StringComparison.OrdinalIgnoreCase))
                        return Path.Combine(Path.Combine(bep.FullName, "config"), ConfigFileName);
                }
            }
            catch { }
            return null;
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
