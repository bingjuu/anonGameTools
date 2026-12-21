using System;
using System.Collections.Generic;
using System.Threading;
#if IL2CPP
using Il2CppInterop.Runtime;
using Il2CppInterop.Runtime.InteropTypes;
#endif

namespace UnityTools
{
    // O(1) bounded LRU cache shared across bridge subsystems (zero UnityEngine.* refs, zero partial).
    public sealed class BoundedLruCache<TKey, TValue>
    {
        private sealed class NodeEntry
        {
            public TKey Key;
            public TValue Value;
        }

        private readonly int _capacity;
        private readonly Dictionary<TKey, LinkedListNode<NodeEntry>> _map;
        private readonly LinkedList<NodeEntry> _order = new LinkedList<NodeEntry>();
        private readonly Action<TKey, TValue> _onEvict;

        public BoundedLruCache(int capacity, IEqualityComparer<TKey> comparer = null, Action<TKey, TValue> onEvict = null)
        {
            if (capacity <= 0) throw new ArgumentOutOfRangeException("capacity");
            _capacity = capacity;
            _map = comparer != null
                ? new Dictionary<TKey, LinkedListNode<NodeEntry>>(comparer)
                : new Dictionary<TKey, LinkedListNode<NodeEntry>>();
            _onEvict = onEvict;
        }

        public int Count { get { return _map.Count; } }
        public int Capacity { get { return _capacity; } }

        public bool ContainsKey(TKey key)
        {
            return _map.ContainsKey(key);
        }

        public bool TryGet(TKey key, out TValue value)
        {
            LinkedListNode<NodeEntry> node;
            if (!_map.TryGetValue(key, out node))
            {
                value = default(TValue);
                return false;
            }
            if (node != _order.First)
            {
                _order.Remove(node);
                _order.AddFirst(node);
            }
            value = node.Value.Value;
            return true;
        }

        public void Set(TKey key, TValue value)
        {
            LinkedListNode<NodeEntry> node;
            if (_map.TryGetValue(key, out node))
            {
                TValue oldVal = node.Value.Value;
                node.Value.Value = value;
                if (node != _order.First)
                {
                    _order.Remove(node);
                    _order.AddFirst(node);
                }
                if (_onEvict != null && !EqualityComparer<TValue>.Default.Equals(oldVal, value))
                    SafeEvict(key, oldVal);
                return;
            }

            if (_map.Count >= _capacity && _order.Last != null)
            {
                var victim = _order.Last;
                _order.RemoveLast();
                _map.Remove(victim.Value.Key);
                SafeEvict(victim.Value.Key, victim.Value.Value);
            }

            var fresh = new LinkedListNode<NodeEntry>(new NodeEntry { Key = key, Value = value });
            _order.AddFirst(fresh);
            _map[key] = fresh;
        }

        public bool Remove(TKey key)
        {
            LinkedListNode<NodeEntry> node;
            if (!_map.TryGetValue(key, out node)) return false;
            _map.Remove(key);
            _order.Remove(node);
            SafeEvict(node.Value.Key, node.Value.Value);
            return true;
        }

        public void Clear()
        {
            if (_order.Count == 0) return;
            if (_onEvict != null)
            {
                var snapshot = new List<NodeEntry>(_order.Count);
                for (var cur = _order.First; cur != null; cur = cur.Next)
                    snapshot.Add(cur.Value);
                _map.Clear();
                _order.Clear();
                for (int i = 0; i < snapshot.Count; ++i)
                    SafeEvict(snapshot[i].Key, snapshot[i].Value);
                return;
            }
            _map.Clear();
            _order.Clear();
        }

        public List<KeyValuePair<TKey, TValue>> SnapshotPairs()
        {
            var list = new List<KeyValuePair<TKey, TValue>>(_order.Count);
            for (var cur = _order.First; cur != null; cur = cur.Next)
                list.Add(new KeyValuePair<TKey, TValue>(cur.Value.Key, cur.Value.Value));
            return list;
        }

        private void SafeEvict(TKey key, TValue value)
        {
            if (_onEvict == null) return;
            try { _onEvict(key, value); } catch { }
        }
    }

    // Injectable native weak-reference operations so IL2CPP GCHandle lifecycle, ABA rejection,
    // dynamic m_CachedPtr destruction detection, and 1:1 Free counts are testable on Mono & CoreCLR 6.
    public sealed class NativeWeakRefOps
    {
        public delegate bool CachedPtrReader(IntPtr objPtr, out IntPtr cachedPtr);

        public Func<IntPtr, IntPtr> AllocWeakRef;
        public Func<IntPtr, IntPtr> GetTarget;
        public Action<IntPtr> Free;
        public CachedPtrReader TryReadCachedPtr;
        public Func<object, IntPtr> TryGetNativePointer;
        public Func<IntPtr, object> RewrapNativePointer;

        public static NativeWeakRefOps CreateRuntimeDefault()
        {
#if IL2CPP
            return new NativeWeakRefOps
            {
                AllocWeakRef = ptr => ptr == IntPtr.Zero ? IntPtr.Zero : IL2CPP.il2cpp_gchandle_new_weakref(ptr, false),
                GetTarget = handle => handle == IntPtr.Zero ? IntPtr.Zero : IL2CPP.il2cpp_gchandle_get_target(handle),
                Free = handle => { if (handle != IntPtr.Zero) IL2CPP.il2cpp_gchandle_free(handle); },
                TryReadCachedPtr = Il2CppMetadataReader.TryReadUnityObjectCachedPtr,
                TryGetNativePointer = obj =>
                {
                    var native = obj as Il2CppObjectBase;
                    return (native != null && !native.WasCollected) ? native.Pointer : IntPtr.Zero;
                },
                RewrapNativePointer = ptr => ptr == IntPtr.Zero ? null : new Il2CppObjectBase(ptr)
            };
#else
            return null;
#endif
        }
    }

    public sealed class TrackedWeakHandle
    {
        public long Id { get; internal set; }
        public long SceneEpoch { get; internal set; }
        public bool IsNative { get; internal set; }
        public IntPtr NativeHandle { get; internal set; }
        public IntPtr OriginalNativePtr { get; internal set; }
        public IntPtr OriginalCachedPtr { get; internal set; }
        internal bool CheckCachedPtr;
        internal bool CheckUnityAlive;
        internal WeakReference WeakManaged;
        internal volatile bool Released;

        public bool IsReleased { get { return Released; } }
    }

    // ABA-safe weak handle registry for Mono (WeakReference + sceneEpoch + IsUnityAlive) and
    // IL2CPP (il2cpp_gchandle_new_weakref + dynamic m_CachedPtr check + deterministic il2cpp_gchandle_free).
    public sealed class WeakHandleRegistry
    {
        private static readonly WeakHandleRegistry _shared =
            new WeakHandleRegistry(NativeWeakRefOps.CreateRuntimeDefault(), UnityHostReflect.IsUnityAlive);

        public static WeakHandleRegistry Shared { get { return _shared; } }

        private readonly object _lock = new object();
        private readonly NativeWeakRefOps _nativeOps;
        private readonly Func<object, bool> _monoAliveCheck;
        private readonly HashSet<TrackedWeakHandle> _activeNativeHandles = new HashSet<TrackedWeakHandle>();

        private long _nextId;
        private long _sceneEpoch = 1;
        private long _allocatedNativeHandles;
        private long _freedNativeHandles;

        public WeakHandleRegistry(NativeWeakRefOps nativeOps = null, Func<object, bool> monoAliveCheck = null)
        {
            _nativeOps = nativeOps;
            _monoAliveCheck = monoAliveCheck;
        }

        public long SceneEpoch { get { return Interlocked.Read(ref _sceneEpoch); } }
        public long AllocatedNativeHandles { get { return Interlocked.Read(ref _allocatedNativeHandles); } }
        public long FreedNativeHandles { get { return Interlocked.Read(ref _freedNativeHandles); } }
        public int ActiveNativeHandleCount
        {
            get { lock (_lock) { return _activeNativeHandles.Count; } }
        }

        public long BumpSceneEpoch()
        {
            return Interlocked.Increment(ref _sceneEpoch);
        }

        public TrackedWeakHandle Track(object target, bool checkUnityAlive = true)
        {
            if (target == null) return null;
            if (_nativeOps != null && _nativeOps.TryGetNativePointer != null)
            {
                IntPtr ptr = IntPtr.Zero;
                try { ptr = _nativeOps.TryGetNativePointer(target); }
                catch { ptr = IntPtr.Zero; }
                if (ptr != IntPtr.Zero)
                    return TrackNativePointer(ptr, checkUnityAlive, target);
            }

            return new TrackedWeakHandle
            {
                Id = Interlocked.Increment(ref _nextId),
                SceneEpoch = SceneEpoch,
                IsNative = false,
                CheckUnityAlive = checkUnityAlive,
                WeakManaged = new WeakReference(target)
            };
        }

        public TrackedWeakHandle TrackNativePointer(IntPtr nativePtr, bool isUnityObject = true, object managedWrapperHint = null)
        {
            if (nativePtr == IntPtr.Zero || _nativeOps == null || _nativeOps.AllocWeakRef == null)
                return null;

            IntPtr gcHandle = IntPtr.Zero;
            try { gcHandle = _nativeOps.AllocWeakRef(nativePtr); }
            catch { gcHandle = IntPtr.Zero; }
            if (gcHandle == IntPtr.Zero) return null;

            bool checkCachedPtr = false;
            IntPtr origCachedPtr = IntPtr.Zero;
            if (isUnityObject && _nativeOps.TryReadCachedPtr != null)
            {
                try
                {
                    if (_nativeOps.TryReadCachedPtr(nativePtr, out origCachedPtr))
                        checkCachedPtr = true;
                }
                catch { checkCachedPtr = false; origCachedPtr = IntPtr.Zero; }
            }

            var handle = new TrackedWeakHandle
            {
                Id = Interlocked.Increment(ref _nextId),
                SceneEpoch = SceneEpoch,
                IsNative = true,
                NativeHandle = gcHandle,
                OriginalNativePtr = nativePtr,
                OriginalCachedPtr = origCachedPtr,
                CheckCachedPtr = checkCachedPtr,
                CheckUnityAlive = isUnityObject,
                WeakManaged = managedWrapperHint != null ? new WeakReference(managedWrapperHint) : null
            };

            lock (_lock)
            {
                _activeNativeHandles.Add(handle);
            }
            Interlocked.Increment(ref _allocatedNativeHandles);
            return handle;
        }

        public bool TryResolveNative(TrackedWeakHandle handle, out IntPtr livePtr, bool requireCurrentEpoch = false)
        {
            livePtr = IntPtr.Zero;
            if (handle == null || !handle.IsNative || _nativeOps == null || _nativeOps.GetTarget == null)
                return false;

            IntPtr targetPtr;
            IntPtr originalNativePtr;
            IntPtr originalCachedPtr;
            bool checkCachedPtr;
            bool checkUnityAlive;
            lock (_lock)
            {
                if (handle.Released || handle.NativeHandle == IntPtr.Zero) return false;
                if (requireCurrentEpoch && handle.SceneEpoch != SceneEpoch) return false;
                try { targetPtr = _nativeOps.GetTarget(handle.NativeHandle); }
                catch { return false; }
                originalNativePtr = handle.OriginalNativePtr;
                originalCachedPtr = handle.OriginalCachedPtr;
                checkCachedPtr = handle.CheckCachedPtr;
                checkUnityAlive = handle.CheckUnityAlive;
            }

            if (targetPtr == IntPtr.Zero || targetPtr != originalNativePtr) return false;

            if (_nativeOps.TryReadCachedPtr != null && (checkCachedPtr || checkUnityAlive))
            {
                IntPtr curCached;
                bool readOk;
                try { readOk = _nativeOps.TryReadCachedPtr(targetPtr, out curCached); }
                catch { readOk = false; curCached = IntPtr.Zero; }
                if (readOk)
                {
                    if (curCached == IntPtr.Zero) return false;
                    if (checkCachedPtr)
                    {
                        if (originalCachedPtr != IntPtr.Zero && curCached != originalCachedPtr) return false;
                    }
                    else
                    {
                        lock (_lock)
                        {
                            if (handle.Released) return false;
                            if (!handle.CheckCachedPtr)
                            {
                                handle.OriginalCachedPtr = curCached;
                                handle.CheckCachedPtr = true;
                            }
                            else if (handle.OriginalCachedPtr != IntPtr.Zero && curCached != handle.OriginalCachedPtr)
                            {
                                return false;
                            }
                        }
                    }
                }
                else if (checkCachedPtr)
                {
                    return false;
                }
            }

            livePtr = targetPtr;
            return true;
        }

        // Zero-allocation liveness check (never calls RewrapNativePointer for native handles).
        public bool IsHandleAlive(TrackedWeakHandle handle, bool requireCurrentEpoch = false, bool checkMonoAlive = true)
        {
            if (handle == null || handle.Released) return false;
            if (requireCurrentEpoch && handle.SceneEpoch != SceneEpoch) return false;
            if (handle.IsNative)
            {
                IntPtr livePtr;
                return TryResolveNative(handle, out livePtr, requireCurrentEpoch);
            }
            var weak = handle.WeakManaged;
            var managed = weak != null ? weak.Target : null;
            if (managed == null) return false;
            if (checkMonoAlive && handle.CheckUnityAlive && _monoAliveCheck != null)
            {
                try { return _monoAliveCheck(managed); }
                catch { return false; }
            }
            return true;
        }

        public bool TryResolve(TrackedWeakHandle handle, out object target, bool requireCurrentEpoch = false, bool checkMonoAlive = true)
        {
            target = null;
            if (handle == null || handle.Released) return false;
            if (requireCurrentEpoch && handle.SceneEpoch != SceneEpoch) return false;

            if (handle.IsNative)
            {
                IntPtr livePtr;
                if (!TryResolveNative(handle, out livePtr, requireCurrentEpoch)) return false;

                var weak = handle.WeakManaged;
                if (weak != null)
                {
                    var cached = weak.Target;
                    if (cached != null)
                    {
                        bool samePtr = true;
                        if (_nativeOps.TryGetNativePointer != null)
                        {
                            try { samePtr = _nativeOps.TryGetNativePointer(cached) == livePtr; }
                            catch { samePtr = false; }
                        }
                        if (samePtr)
                        {
                            target = cached;
                            return true;
                        }
                    }
                }

                if (_nativeOps.RewrapNativePointer == null) return false;
                try { target = _nativeOps.RewrapNativePointer(livePtr); }
                catch { target = null; }
                if (target == null) return false;
                lock (_lock)
                {
                    if (handle.Released)
                    {
                        target = null;
                        return false;
                    }
                    handle.WeakManaged = new WeakReference(target);
                }
                return true;
            }

            var managed = handle.WeakManaged != null ? handle.WeakManaged.Target : null;
            if (managed == null) return false;
            if (checkMonoAlive && handle.CheckUnityAlive && _monoAliveCheck != null)
            {
                try { if (!_monoAliveCheck(managed)) return false; }
                catch { return false; }
            }
            target = managed;
            return true;
        }

        public bool Release(TrackedWeakHandle handle)
        {
            if (handle == null) return false;
            bool shouldFreeNative = false;
            IntPtr nativeHandle = IntPtr.Zero;
            lock (_lock)
            {
                if (handle.Released) return false;
                handle.Released = true;
                handle.WeakManaged = null;
                if (handle.IsNative && _activeNativeHandles.Remove(handle))
                {
                    shouldFreeNative = true;
                    nativeHandle = handle.NativeHandle;
                    handle.NativeHandle = IntPtr.Zero;
                }
            }
            if (shouldFreeNative)
            {
                FreeNativeSafe(nativeHandle);
                return true;
            }
            return !handle.IsNative;
        }

        public int ReleaseMany(IEnumerable<TrackedWeakHandle> handles)
        {
            if (handles == null) return 0;
            int released = 0;
            foreach (var h in handles)
            {
                if (h != null && Release(h)) ++released;
            }
            return released;
        }

        public int Clear()
        {
            List<IntPtr> toFree;
            lock (_lock)
            {
                if (_activeNativeHandles.Count == 0) return 0;
                toFree = new List<IntPtr>(_activeNativeHandles.Count);
                foreach (var h in _activeNativeHandles)
                {
                    h.Released = true;
                    h.WeakManaged = null;
                    toFree.Add(h.NativeHandle);
                    h.NativeHandle = IntPtr.Zero;
                }
                _activeNativeHandles.Clear();
            }
            for (int i = 0; i < toFree.Count; ++i)
                FreeNativeSafe(toFree[i]);
            return toFree.Count;
        }

        private void FreeNativeSafe(IntPtr nativeHandle)
        {
            if (nativeHandle != IntPtr.Zero && _nativeOps != null && _nativeOps.Free != null)
            {
                try { _nativeOps.Free(nativeHandle); } catch { }
            }
            Interlocked.Increment(ref _freedNativeHandles);
        }
    }
}
