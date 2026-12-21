using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Reflection;

namespace UnityTools
{
    // Single-owner Unity runtime object discovery index (TTL + scene watermark + scene hooks + explicit refresh).
    // Consolidates all Resources.FindObjectsOfTypeAll callers under weak-handle-only snapshots (zero UnityEngine.* refs, zero partial).
    public sealed class RuntimeIndex
    {
        public const long DefaultTtlMs = 2000;

        public struct SceneWatermark : IEquatable<SceneWatermark>
        {
            public readonly int SceneCount;
            public readonly int ActiveSceneHandle;

            public SceneWatermark(int sceneCount, int activeSceneHandle)
            {
                SceneCount = sceneCount;
                ActiveSceneHandle = activeSceneHandle;
            }

            public bool Equals(SceneWatermark other)
            {
                return SceneCount == other.SceneCount && ActiveSceneHandle == other.ActiveSceneHandle;
            }

            public override bool Equals(object obj)
            {
                return obj is SceneWatermark && Equals((SceneWatermark)obj);
            }

            public override int GetHashCode()
            {
                return (SceneCount * 397) ^ ActiveSceneHandle;
            }
        }

        private struct BucketKey : IEquatable<BucketKey>
        {
            public readonly Type TargetType;
            public readonly Type ResourcesOverride;
            public readonly Type Il2CppHelperOverride;

            public BucketKey(Type targetType, Type resourcesOverride, Type il2cppHelperOverride)
            {
                TargetType = targetType;
                ResourcesOverride = resourcesOverride;
                Il2CppHelperOverride = il2cppHelperOverride;
            }

            public bool Equals(BucketKey other)
            {
                return TargetType == other.TargetType
                    && ResourcesOverride == other.ResourcesOverride
                    && Il2CppHelperOverride == other.Il2CppHelperOverride;
            }

            public override bool Equals(object obj)
            {
                return obj is BucketKey && Equals((BucketKey)obj);
            }

            public override int GetHashCode()
            {
                int h = TargetType != null ? TargetType.GetHashCode() : 0;
                h = (h * 397) ^ (ResourcesOverride != null ? ResourcesOverride.GetHashCode() : 0);
                h = (h * 397) ^ (Il2CppHelperOverride != null ? Il2CppHelperOverride.GetHashCode() : 0);
                return h;
            }
        }

        private sealed class BucketSnapshot
        {
            public long CapturedAtMs;
            public SceneWatermark Watermark;
            public List<TrackedWeakHandle> Handles;
        }

        private static readonly RuntimeIndex _shared = new RuntimeIndex(WeakHandleRegistry.Shared);
        public static RuntimeIndex Shared { get { return _shared; } }

        private readonly object _lock = new object();
        private readonly WeakHandleRegistry _registry;
        private readonly Func<long> _clockMs;
        private readonly Func<SceneWatermark> _watermarkProvider;
        private readonly Func<Type, object[]> _finder;
        private readonly Dictionary<BucketKey, BucketSnapshot> _buckets = new Dictionary<BucketKey, BucketSnapshot>();

        private long _ttlMs;
        private long _snapshotEpoch = 1;
        private bool _hasWatermark;
        private SceneWatermark _lastWatermark;

        public RuntimeIndex(
            WeakHandleRegistry registry = null,
            Func<long> clockMs = null,
            Func<SceneWatermark> watermarkProvider = null,
            Func<Type, object[]> finder = null,
            long ttlMs = DefaultTtlMs)
        {
            _registry = registry ?? WeakHandleRegistry.Shared;
            _clockMs = clockMs ?? DefaultClockMs;
            _watermarkProvider = watermarkProvider ?? DefaultWatermarkProvider;
            _finder = finder ?? UnityCoreReflect.FindObjectsOfTypeAll;
            _ttlMs = ttlMs > 0 ? ttlMs : DefaultTtlMs;
        }

        public WeakHandleRegistry Registry { get { return _registry; } }
        public long SnapshotEpoch { get { lock (_lock) { return _snapshotEpoch; } } }
        public long TtlMs
        {
            get { lock (_lock) { return _ttlMs; } }
            set { lock (_lock) { _ttlMs = value > 0 ? value : DefaultTtlMs; } }
        }

        public int ActiveSnapshotHandleCount
        {
            get
            {
                lock (_lock)
                {
                    int total = 0;
                    foreach (var pair in _buckets)
                        total += pair.Value.Handles.Count;
                    return total;
                }
            }
        }

        public void Invalidate()
        {
            List<TrackedWeakHandle> toRelease = null;
            lock (_lock)
            {
                ++_snapshotEpoch;
                if (_buckets.Count > 0)
                {
                    toRelease = new List<TrackedWeakHandle>();
                    foreach (var pair in _buckets)
                        toRelease.AddRange(pair.Value.Handles);
                    _buckets.Clear();
                }
            }
            _registry.BumpSceneEpoch();
            if (toRelease != null)
                _registry.ReleaseMany(toRelease);
        }

        public void Clear()
        {
            Invalidate();
        }

        public List<object> MonoBehaviours(bool refresh = false) { return ByType(UnityHostReflect.MonoBehaviourType, refresh); }
        public List<object> ScriptableObjects(bool refresh = false) { return ByType(UnityHostReflect.ScriptableObjectType, refresh); }
        public List<object> Renderers(bool refresh = false) { return ByType(UnityHostReflect.RendererType, refresh); }
        public List<object> Cameras(bool refresh = false) { return ByType(UnityHostReflect.CameraType, refresh); }
        public List<object> GameObjects(bool refresh = false) { return ByType(UnityHostReflect.GameObjectType, refresh); }
        public List<object> TextAssets(bool refresh = false) { return ByType(UnityHostReflect.TextAssetType, refresh); }

        public List<object> ByType(
            Type targetType,
            bool refresh = false,
            Type resourcesTypeOverride = null,
            Type il2cppTypeHelperOverride = null,
            bool checkMonoAliveOnResolve = true)
        {
            var result = new List<object>();
            if (targetType == null) return result;

            var handles = GetOrCaptureBucketHandles(targetType, refresh, resourcesTypeOverride, il2cppTypeHelperOverride);
            if (handles == null || handles.Count == 0) return result;

            for (int i = 0; i < handles.Count; ++i)
            {
                object obj;
                if (_registry.TryResolve(handles[i], out obj, requireCurrentEpoch: false, checkMonoAlive: checkMonoAliveOnResolve) && obj != null)
                    result.Add(obj);
            }
            return result;
        }

        // Acquires fresh caller-owned weak handles for cross-frame sliced consumers (e.g. SafeRendererDemosaic),
        // without triggering eager managed projection or op_Equality at capture time.
        public List<TrackedWeakHandle> CaptureWeakHandlesByType(
            Type targetType,
            WeakHandleRegistry targetRegistry,
            bool refresh = false,
            Type resourcesTypeOverride = null,
            Type il2cppTypeHelperOverride = null)
        {
            var dest = new List<TrackedWeakHandle>();
            if (targetType == null) return dest;
            var reg = targetRegistry ?? _registry;

            var rawList = ByType(targetType, refresh, resourcesTypeOverride, il2cppTypeHelperOverride, checkMonoAliveOnResolve: false);
            for (int i = 0; i < rawList.Count; ++i)
            {
                var h = reg.Track(rawList[i], checkUnityAlive: true);
                if (h != null) dest.Add(h);
            }
            return dest;
        }

        private List<TrackedWeakHandle> GetOrCaptureBucketHandles(
            Type targetType,
            bool refresh,
            Type resourcesTypeOverride,
            Type il2cppTypeHelperOverride)
        {
            long nowMs = _clockMs();
            SceneWatermark wm = SafeWatermark();
            var key = new BucketKey(targetType, resourcesTypeOverride, il2cppTypeHelperOverride);

            List<TrackedWeakHandle> staleAll = null;
            List<TrackedWeakHandle> staleBucket = null;
            long epochAtStart;
            lock (_lock)
            {
                if (_hasWatermark && !_lastWatermark.Equals(wm))
                {
                    ++_snapshotEpoch;
                    if (_buckets.Count > 0)
                    {
                        staleAll = new List<TrackedWeakHandle>();
                        foreach (var pair in _buckets)
                            staleAll.AddRange(pair.Value.Handles);
                        _buckets.Clear();
                    }
                    _lastWatermark = wm;
                }
                else if (!_hasWatermark)
                {
                    _hasWatermark = true;
                    _lastWatermark = wm;
                }

                BucketSnapshot existing;
                if (!refresh && _buckets.TryGetValue(key, out existing))
                {
                    if ((nowMs - existing.CapturedAtMs) < _ttlMs && existing.Watermark.Equals(wm))
                        return new List<TrackedWeakHandle>(existing.Handles);
                    staleBucket = existing.Handles;
                    _buckets.Remove(key);
                }
                else if (refresh && _buckets.TryGetValue(key, out existing))
                {
                    staleBucket = existing.Handles;
                    _buckets.Remove(key);
                }
                epochAtStart = _snapshotEpoch;
            }

            if (staleAll != null)
            {
                _registry.BumpSceneEpoch();
                _registry.ReleaseMany(staleAll);
            }
            if (staleBucket != null)
                _registry.ReleaseMany(staleBucket);

            object[] rawItems;
            try
            {
                rawItems = resourcesTypeOverride != null
                    ? UnityCoreReflect.FindObjectsOfTypeAll(targetType, resourcesTypeOverride, il2cppTypeHelperOverride)
                    : _finder(targetType);
            }
            catch
            {
                rawItems = null;
            }

            var captured = new List<TrackedWeakHandle>(rawItems == null ? 0 : rawItems.Length);
            if (rawItems != null)
            {
                for (int i = 0; i < rawItems.Length; ++i)
                {
                    var item = rawItems[i];
                    if (item == null) continue;
                    var handle = _registry.Track(item, checkUnityAlive: true);
                    if (handle != null) captured.Add(handle);
                }
            }

            List<TrackedWeakHandle> replaced = null;
            bool abortedByEpoch = false;
            lock (_lock)
            {
                if (_snapshotEpoch != epochAtStart)
                {
                    abortedByEpoch = true;
                }
                else
                {
                    BucketSnapshot prev;
                    if (_buckets.TryGetValue(key, out prev))
                        replaced = prev.Handles;
                    _buckets[key] = new BucketSnapshot
                    {
                        CapturedAtMs = nowMs,
                        Watermark = wm,
                        Handles = captured
                    };
                }
            }
            if (abortedByEpoch)
            {
                _registry.ReleaseMany(captured);
                return new List<TrackedWeakHandle>(0);
            }
            if (replaced != null)
                _registry.ReleaseMany(replaced);

            return new List<TrackedWeakHandle>(captured);
        }

        private SceneWatermark SafeWatermark()
        {
            try { return _watermarkProvider(); }
            catch { return new SceneWatermark(0, 0); }
        }

        private static long DefaultClockMs()
        {
            return (Stopwatch.GetTimestamp() * 1000L) / Stopwatch.Frequency;
        }

        private static SceneWatermark DefaultWatermarkProvider()
        {
            if (!UnityHostReflect.HasSceneManager) return new SceneWatermark(0, 0);
            int count = UnityHostReflect.GetSceneCount();
            object active = UnityHostReflect.GetActiveScene();
            int handle = active != null ? UnityHostReflect.GetSceneHandle(active) : 0;
            return new SceneWatermark(count, handle);
        }

        private const BindingFlags StaticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
        private static readonly object _sceneHookLock = new object();
        private static bool _sceneHooksInstalled;

        private static void OnSceneLoadedHook<TScene, TMode>(TScene _, TMode __) { _shared.Invalidate(); }
        private static void OnSceneUnloadedHook<TScene>(TScene _) { _shared.Invalidate(); }

        // Safely subscribes SceneManager.sceneLoaded and SceneManager.sceneUnloaded via reflection (degrades silently if stripped).
        public static void EnsureSceneLifecycleHooks(Type sceneManagerTypeOverride = null)
        {
            lock (_sceneHookLock)
            {
                if (_sceneHooksInstalled && sceneManagerTypeOverride == null) return;
                var smType = sceneManagerTypeOverride ?? UnityCoreReflect.FindUnityType("UnityEngine.SceneManagement.SceneManager");
                if (smType == null) return;
                TrySubscribeSceneEvent(smType, "sceneLoaded", "OnSceneLoadedHook", 2);
                TrySubscribeSceneEvent(smType, "sceneUnloaded", "OnSceneUnloadedHook", 1);
                if (sceneManagerTypeOverride == null) _sceneHooksInstalled = true;
            }
        }

        private static bool TrySubscribeSceneEvent(Type smType, string eventName, string handlerMethodName, int arity)
        {
            try
            {
                MethodInfo addMethod = null;
                var ev = smType.GetEvent(eventName, StaticFlags);
                if (ev != null) addMethod = ev.GetAddMethod(true);
                if (addMethod == null) addMethod = smType.GetMethod("add_" + eventName, StaticFlags);
                if (addMethod != null && !UnsafeInteropGuard.IsSafe(addMethod)) addMethod = null;

                var prop = smType.GetProperty(eventName, StaticFlags);
                Type handlerType = (addMethod != null && addMethod.GetParameters().Length == 1)
                    ? addMethod.GetParameters()[0].ParameterType
                    : (prop != null && prop.CanWrite ? prop.PropertyType : null);
                if (handlerType == null || !handlerType.IsGenericType) return false;

                var genArgs = handlerType.GetGenericArguments();
                if (genArgs.Length != arity) return false;

                var open = typeof(RuntimeIndex).GetMethod(handlerMethodName, StaticFlags);
                if (open == null) return false;
                var closed = open.MakeGenericMethod(genArgs);
                object handlerArg;
                if (typeof(Delegate).IsAssignableFrom(handlerType))
                {
                    handlerArg = Delegate.CreateDelegate(handlerType, closed);
                }
                else
                {
                    var clrType = arity == 2
                        ? typeof(Action<,>).MakeGenericType(genArgs[0], genArgs[1])
                        : typeof(Action<>).MakeGenericType(genArgs[0]);
                    handlerArg = UnityCoreReflect.ConvertLogDelegateForIl2Cpp(handlerType, Delegate.CreateDelegate(clrType, closed));
                }
                if (handlerArg == null) return false;

                if (addMethod != null)
                {
                    object ignored;
                    return UnsafeInteropGuard.TryInvoke(addMethod, null, new[] { handlerArg }, out ignored);
                }
                if (prop != null && UnsafeInteropGuard.IsSafeProperty(prop, false, true))
                {
                    object cur;
                    if (!UnsafeInteropGuard.TryGetPropertyValue(prop, null, null, out cur)) cur = null;
                    var combine = handlerType.GetMethod("op_Addition", StaticFlags);
                    if (combine != null && !UnsafeInteropGuard.IsSafe(combine)) combine = null;
                    object next = handlerArg;
                    if (cur != null)
                    {
                        if (cur is Delegate) next = Delegate.Combine((Delegate)cur, (Delegate)handlerArg);
                        else if (combine != null)
                        {
                            object combined;
                            if (UnsafeInteropGuard.TryInvoke(combine, null, new[] { cur, handlerArg }, out combined) && combined != null)
                                next = combined;
                        }
                    }
                    return UnsafeInteropGuard.TrySetPropertyValue(prop, null, next, null);
                }
                return false;
            }
            catch { return false; }
        }
    }
}
