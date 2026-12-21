using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Reflection;
using Il2CppInterop.Runtime.InteropTypes;
using SimpleJSON;

namespace UnityTools
{
    // IL2CPP 对象引用注册表与读写事务门面（组合 Il2CppMemberAccessor 与 Il2CppObjectDiscovery，纯原生运行时与 Il2CppObjectBase 路径）。
    internal sealed class Il2CppObjectAccess
    {
        private const int MaxFailedCastTypes = 512;
        private const int MaxStaleReasons = 256;
        private const int MaxObservations = 256;
        private const int MaxMethods = 2048;
        private const int InitialPruneThreshold = 2048;

        private sealed class Reference
        {
            public TrackedWeakHandle handle;
            public long sceneEpoch;
            public string parent;
            public JSONArray path;
            public int sceneHandle;
            public string hierarchy;
            public bool hasRoot;
            public IntPtr rootPtr;
        }
        private sealed class Observation
        {
            public string root;
            public string path;
            public List<object> chain;
            public List<CollectionObservation> collections;
            public Type declaredType;
        }
        private sealed class CollectionObservation
        {
            public int depth;
            public int count;
            public object version;
            public object entry;
        }
        private sealed class MethodBinding { public string root; public MethodInfo method; }

        private readonly WeakHandleRegistry _handles;
        private readonly Dictionary<string, Reference> references = new Dictionary<string, Reference>();
        private readonly Dictionary<IntPtr, string> roots = new Dictionary<IntPtr, string>();
        private int _nextPruneThreshold = InitialPruneThreshold;
        private long _lastPrunedEpoch;
        private long _lastPrunedSnapshotEpoch;
        private readonly Dictionary<string, Observation> observations = new Dictionary<string, Observation>();
        private readonly LinkedList<string> observationOrder = new LinkedList<string>();
        private readonly Dictionary<string, LinkedListNode<string>> observationNodes = new Dictionary<string, LinkedListNode<string>>(StringComparer.Ordinal);
        private readonly Dictionary<string, MethodBinding> methods = new Dictionary<string, MethodBinding>();
        private readonly LinkedList<string> methodOrder = new LinkedList<string>();
        private readonly Dictionary<string, LinkedListNode<string>> methodNodes = new Dictionary<string, LinkedListNode<string>>(StringComparer.Ordinal);
        private readonly Dictionary<string, Type> projections = new Dictionary<string, Type>();
        internal static readonly HashSet<Type> FailedCastTypes = new HashSet<Type>();
        private static readonly Queue<Type> FailedCastOrder = new Queue<Type>();
        private static readonly BoundedLruCache<string, string> StaleReasons = new BoundedLruCache<string, string>(MaxStaleReasons, StringComparer.Ordinal);
        private int projectionAssemblyCount = -1;

        private readonly Il2CppMemberAccessor _members;
        private readonly Il2CppObjectDiscovery _discovery;
        private readonly ValueSearch values = new ValueSearch { IsField = FieldBacked, IsAlive = Alive, NameOf = value => UnityHostReflect.GetObjectName(value), StaticReady = Il2CppNativeRuntime.IsStaticClassReady };

        static Il2CppObjectAccess()
        {
            NullableValue.NativeBoxedUnwrapper = Il2CppNativeRuntime.TryUnwrapBoxedNullable;
        }

        internal Il2CppObjectAccess() : this(null) { }

        internal Il2CppObjectAccess(WeakHandleRegistry handles)
        {
            _handles = handles ?? new WeakHandleRegistry(NativeWeakRefOps.CreateRuntimeDefault(), Alive);
            _lastPrunedEpoch = _handles.SceneEpoch;
            _lastPrunedSnapshotEpoch = RuntimeIndex.Shared.SnapshotEpoch;
            _members = new Il2CppMemberAccessor(this);
            _discovery = new Il2CppObjectDiscovery(this, _members);
            values.TryReadMember = _members.TryNativeMemberRead;
        }

        internal Action<object, string> ObjectObserved;
        internal object ResolveForBridge(string id) { try { return Target(id); } catch { return null; } }
        internal string RegisterForBridge(object value) { return Register(value); }
        internal object ProjectForBridge(object value) { return Project(value); }

        internal static bool FieldBacked(MemberInfo member) { return Il2CppMemberAccessor.FieldBacked(member); }
        internal static string TryGetNativeFieldName(object parent, MemberInfo member) { return Il2CppMemberAccessor.TryGetNativeFieldName(parent, member); }
        internal static void ClearFailedCastTypesForTests() { FailedCastTypes.Clear(); FailedCastOrder.Clear(); }
        internal static void AddFailedCastType(Type targetType)
        {
            if (targetType == null || FailedCastTypes.Contains(targetType)) return;
            while (FailedCastTypes.Count >= MaxFailedCastTypes && FailedCastOrder.Count > 0)
                FailedCastTypes.Remove(FailedCastOrder.Dequeue());
            FailedCastTypes.Add(targetType);
            FailedCastOrder.Enqueue(targetType);
        }

        internal object TryCastToType(Il2CppObjectBase native, Type targetType) { return _members.TryCastToType(native, targetType); }
        internal List<object> TryReadListForBridge(object target, int maxItems) { return _members.TryReadList(target, maxItems); }
        internal List<KeyValuePair<object, object>> TryReadDictionaryForBridge(object target, int maxEntries) { return _members.TryReadDictionary(target, maxEntries); }
        internal bool TryNativeMemberReadForBridge(object parent, MemberInfo member, out object value) { return _members.TryNativeMemberRead(parent, member, out value); }
        internal bool TryNativeMemberWriteForBridge(object parent, MemberInfo member, object value) { return _members.TryNativeMemberWrite(parent, member, value); }

        internal IEnumerable<JSONNode> FindFrames(JSONNode args) { return _discovery.FindFrames(args); }
        internal IEnumerable<JSONNode> MosaicFrames() { return _discovery.MosaicFrames(); }
        internal IEnumerable<JSONNode> InspectFrames(JSONNode args) { return _discovery.InspectFrames(args); }

        internal string AddMethodBinding(string root, MethodInfo method)
        {
            var id = Guid.NewGuid().ToString("N");
            while (methods.Count >= MaxMethods && methodOrder.Last != null)
                RemoveMethodEntry(methodOrder.Last.Value);
            methods[id] = new MethodBinding { root = root, method = method };
            var node = methodOrder.AddFirst(id);
            methodNodes[id] = node;
            return id;
        }

        private void RemoveMethodEntry(string id)
        {
            if (String.IsNullOrEmpty(id)) return;
            methods.Remove(id);
            LinkedListNode<string> node;
            if (methodNodes.TryGetValue(id, out node))
            {
                methodOrder.Remove(node);
                methodNodes.Remove(id);
            }
        }

        private void PutObservation(string id, Observation obs)
        {
            RemoveObservationEntry(id);
            while (observations.Count >= MaxObservations && observationOrder.Last != null)
                RemoveObservationEntry(observationOrder.Last.Value);
            observations[id] = obs;
            var node = observationOrder.AddFirst(id);
            observationNodes[id] = node;
        }

        private void RemoveObservationEntry(string id)
        {
            if (String.IsNullOrEmpty(id)) return;
            Observation existing;
            if (observations.TryGetValue(id, out existing))
            {
                ReleaseObservationHandles(existing);
                observations.Remove(id);
            }
            LinkedListNode<string> node;
            if (observationNodes.TryGetValue(id, out node))
            {
                observationOrder.Remove(node);
                observationNodes.Remove(id);
            }
        }

        private void ReleaseObservationHandles(Observation obs)
        {
            if (obs == null) return;
            if (obs.chain != null)
            {
                for (int i = 0; i < obs.chain.Count; ++i)
                {
                    var h = obs.chain[i] as TrackedWeakHandle;
                    if (h != null) _handles.Release(h);
                }
            }
            if (obs.collections != null)
            {
                for (int i = 0; i < obs.collections.Count; ++i)
                {
                    var h = obs.collections[i] != null ? obs.collections[i].entry as TrackedWeakHandle : null;
                    if (h != null) _handles.Release(h);
                }
            }
        }

        internal MethodInfo ResolveBoundMethod(string root, string methodId)
        {
            MethodBinding binding;
            if (!methods.TryGetValue(methodId ?? "", out binding) || binding.root != root)
                throw new InvalidOperationException("method-inspection-required");
            LinkedListNode<string> node;
            if (methodNodes.TryGetValue(methodId, out node) && node != methodOrder.First)
            {
                methodOrder.Remove(node);
                methodOrder.AddFirst(node);
            }
            return binding.method;
        }

        internal MethodInfo HookTarget(string root, string methodId)
        {
            var method = ResolveBoundMethod(root, methodId);
            if (!Il2CppMemberAccessor.GameType(method.DeclaringType)) throw new InvalidOperationException("game-method-required");
            return method;
        }

        internal string RegisterMethodForBridge(string root, MethodInfo method)
        {
            if (String.IsNullOrEmpty(root) || method == null || !Il2CppMemberAccessor.GameType(method.DeclaringType)) return "";
            foreach (var pair in methods)
                if (pair.Value.root == root && pair.Value.method.MethodHandle == method.MethodHandle)
                    return pair.Key;
            return AddMethodBinding(root, method);
        }

        public void Clear()
        {
            foreach (var pair in references)
                if (pair.Value != null && pair.Value.handle != null) _handles.Release(pair.Value.handle);
            foreach (var pair in observations)
                ReleaseObservationHandles(pair.Value);
            references.Clear();
            roots.Clear();
            observations.Clear();
            observationOrder.Clear();
            observationNodes.Clear();
            methods.Clear();
            methodOrder.Clear();
            methodNodes.Clear();
            StaleReasons.Clear();
            _handles.Clear();
            _nextPruneThreshold = InitialPruneThreshold;
            _lastPrunedEpoch = _handles.SceneEpoch;
            _lastPrunedSnapshotEpoch = RuntimeIndex.Shared.SnapshotEpoch;
            values.Clear();
        }

        internal IEnumerable<JSONNode> SearchValues(JSONNode args)
        {
            values.Register = value => Register(value);
            values.Project = Project;
            return values.Search(args, ValueRoots());
        }

        private static IEnumerable<object> ValueRoots()
        {
            foreach (var bucket in new[] { RuntimeIndex.Shared.MonoBehaviours(), RuntimeIndex.Shared.ScriptableObjects() })
                for (int i = 0; i < bucket.Count; ++i)
                {
                    var item = bucket[i];
                    var native = item as Il2CppObjectBase;
                    if (!Alive(item) || native == null || !Il2CppNativeRuntime.IsGameObject(native)) continue;
                    var gameObject = GameObjectOf(item);
                    if (gameObject == null || UnityHostReflect.IsGameObjectInLoadedScene(gameObject)) yield return item;
                }
            foreach (var type in ValueSearch.StaticRoots()) yield return type;
        }

        internal static bool Alive(object value)
        {
            return UnityHostReflect.IsUnityAlive(value);
        }

        internal static bool Same(object a, object b)
        {
            var x = a as Il2CppObjectBase;
            var y = b as Il2CppObjectBase;
            if (x != null || y != null) return x != null && y != null && !x.WasCollected && !y.WasCollected && x.Pointer == y.Pointer;
            if (a == null || b == null) return a == b;
            return a.GetType().IsValueType || a is string ? Equals(a, b) : ReferenceEquals(a, b);
        }

        internal static string NativeTypeName(Il2CppObjectBase obj, bool fullName)
        {
            return Il2CppNativeRuntime.GetObjectTypeName(obj, fullName);
        }

        internal object Project(object value)
        {
            var native = value as Il2CppObjectBase;
            if (native == null) return value;
            if (!Alive(native)) throw new InvalidOperationException("stale-reference");
            var nativeName = NativeTypeName(native, true);
            if (String.IsNullOrEmpty(nativeName)) return value;
            Type projection;
            if (!projections.TryGetValue(nativeName, out projection))
            {
                var assemblies = AppDomain.CurrentDomain.GetAssemblies();
                if (assemblies.Length != projectionAssemblyCount)
                {
                    if (projectionAssemblyCount >= 0)
                    {
                        var stale = new List<string>();
                        foreach (var pair in projections)
                            if (pair.Value == null) stale.Add(pair.Key);
                        foreach (var key in stale) projections.Remove(key);
                    }
                    projectionAssemblyCount = assemblies.Length;
                }
                var il2cppDotPrefixed = nativeName.IndexOf('.') < 0 ? "Il2Cpp." + nativeName : null;
                var il2cppSysPrefixed = nativeName.StartsWith("System.", StringComparison.Ordinal) ? "Il2Cpp" + nativeName : null;
                projection = null;
                foreach (var assembly in assemblies)
                {
                    var candidate = assembly.GetType(nativeName, false);
                    if (Il2CppNativeRuntime.IsSafeProjectionType(candidate)) { projection = candidate; break; }
                    if (il2cppDotPrefixed != null)
                    {
                        candidate = assembly.GetType(il2cppDotPrefixed, false);
                        if (Il2CppNativeRuntime.IsSafeProjectionType(candidate)) { projection = candidate; break; }
                    }
                    if (il2cppSysPrefixed != null)
                    {
                        candidate = assembly.GetType(il2cppSysPrefixed, false);
                        if (Il2CppNativeRuntime.IsSafeProjectionType(candidate)) { projection = candidate; break; }
                    }
                }
                projections[nativeName] = projection;
            }
            if (projection == null || !Il2CppNativeRuntime.IsSafeProjectionType(projection)) return value;
            if (projection.IsInstanceOfType(native)) return native;
            return _members.TryCastToType(native, projection);
        }

        internal static object GameObjectOf(object value)
        {
            var native = value as Il2CppObjectBase;
            if (native == null || native.WasCollected) return null;
            var component = UnityHostReflect.TryAsComponent(native);
            return component != null ? UnityHostReflect.GetComponentGameObject(component) : UnityHostReflect.TryAsGameObject(native);
        }

        internal static string Hierarchy(object gameObject)
        {
            return UnityHostReflect.GetHierarchyPath(gameObject);
        }

        internal string Register(object value, string parent = null, JSONArray path = null)
        {
            value = Project(value);
            if (!Alive(value)) throw new InvalidOperationException("stale-reference");
            PruneDeadReferencesIfNeeded();
            var gameObject = GameObjectOf(value);
            var native = parent == null ? value as Il2CppObjectBase : null;
            string id = null;
            Reference existing = null;
            bool reusedExisting = false;
            if (native != null && roots.TryGetValue(native.Pointer, out id) && references.TryGetValue(id, out existing))
            {
                object existingObj;
                if (existing != null && _handles.TryResolve(existing.handle, out existingObj) && Same(existingObj, value))
                    reusedExisting = true;
                else
                {
                    if (existing != null && existing.handle != null) _handles.Release(existing.handle);
                    references.Remove(id);
                    roots.Remove(native.Pointer);
                }
            }
            if (!reusedExisting)
            {
                id = Guid.NewGuid().ToString("N");
                if (native != null) roots[native.Pointer] = id;
            }
            else if (existing != null && existing.handle != null)
            {
                _handles.Release(existing.handle);
            }
            var tracked = _handles.Track(value, checkUnityAlive: !(value is Type));
            references[id] = new Reference
            {
                handle = tracked,
                sceneEpoch = RuntimeIndex.Shared.SnapshotEpoch,
                parent = parent,
                path = path == null ? null : JSON.Parse(path.ToString()).AsArray,
                sceneHandle = gameObject == null ? 0 : UnityHostReflect.GetSceneHandle(UnityHostReflect.GetGameObjectScene(gameObject)),
                hierarchy = gameObject == null ? null : Hierarchy(gameObject),
                hasRoot = native != null,
                rootPtr = native != null ? native.Pointer : IntPtr.Zero
            };
            var observed = ObjectObserved;
            if (observed != null) { try { observed(value, id); } catch { } }
            return id;
        }

        private bool IsUnderSelectionRoot(string objectId, string selectionRoot)
        {
            var current = objectId;
            for (var hop = 0; hop < 32 && !String.IsNullOrEmpty(current); ++hop)
            {
                if (StringComparer.Ordinal.Equals(current, selectionRoot)) return true;
                Reference record;
                if (!references.TryGetValue(current, out record)) return false;
                current = record.parent;
            }
            return false;
        }

        private void EvictReference(string id, Reference record)
        {
            if (record != null && record.handle != null)
            {
                _handles.Release(record.handle);
                record.handle = null;
            }
            if (!String.IsNullOrEmpty(id))
                references.Remove(id);
            if (record != null && record.hasRoot)
            {
                string mappedId;
                if (roots.TryGetValue(record.rootPtr, out mappedId) && StringComparer.Ordinal.Equals(mappedId, id))
                    roots.Remove(record.rootPtr);
            }
        }

        private void PruneDeadReferencesIfNeeded()
        {
            long handleEpoch = _handles.SceneEpoch;
            long snapEpoch = RuntimeIndex.Shared.SnapshotEpoch;
            bool epochChanged = handleEpoch != _lastPrunedEpoch || snapEpoch != _lastPrunedSnapshotEpoch;
            if (!epochChanged && references.Count < _nextPruneThreshold) return;
            _lastPrunedEpoch = handleEpoch;
            _lastPrunedSnapshotEpoch = snapEpoch;
            if (references.Count == 0)
            {
                _nextPruneThreshold = InitialPruneThreshold;
                return;
            }
            List<KeyValuePair<string, Reference>> dead = null;
            foreach (var pair in references)
            {
                var rec = pair.Value;
                if (rec == null || !_handles.IsHandleAlive(rec.handle))
                {
                    if (dead == null) dead = new List<KeyValuePair<string, Reference>>();
                    dead.Add(pair);
                }
            }
            if (dead != null)
            {
                for (int i = 0; i < dead.Count; ++i)
                    EvictReference(dead[i].Key, dead[i].Value);
            }
            int doubled = references.Count > (int.MaxValue / 2) ? int.MaxValue : references.Count * 2;
            _nextPruneThreshold = Math.Max(InitialPruneThreshold, doubled);
        }

        internal object Target(string id)
        {
            Reference record;
            if (String.IsNullOrEmpty(id) || !references.TryGetValue(id, out record)) throw new InvalidOperationException("stale-reference");
            object value;
            if (record == null || !_handles.TryResolve(record.handle, out value) || !Alive(value))
            {
                EvictReference(id, record);
                StaleReasons.Set(id, "collected-or-destroyed");
                throw new InvalidOperationException("stale-reference");
            }
            if (!String.IsNullOrEmpty(record.parent))
            {
                var parent = Target(record.parent);
                var current = record.path == null ? null : _members.Resolve(parent, record.path);
                if (current == null || !Same(current, value)) { StaleReasons.Set(id, "parent-reference-changed"); throw new InvalidOperationException("stale-reference"); }
            }
            var gameObject = GameObjectOf(value);
            if (record.hierarchy != null)
            {
                var goScene = gameObject == null ? null : UnityHostReflect.GetGameObjectScene(gameObject);
                if (gameObject == null || !UnityHostReflect.IsSceneLoaded(goScene) || UnityHostReflect.GetSceneHandle(goScene) != record.sceneHandle || Hierarchy(gameObject) != record.hierarchy)
                {
                    if (gameObject == null || !UnityHostReflect.IsSceneLoaded(goScene))
                        EvictReference(id, record);
                    StaleReasons.Set(id, "scene-or-hierarchy-changed");
                    throw new InvalidOperationException("stale-reference");
                }
            }
            return Project(value);
        }

        public JSONNode Execute(string operation, JSONNode args)
        {
            bool started = false;
            try
            {
                if (args == null || !args.IsObject) throw new InvalidOperationException("arguments-must-be-object");
                if (operation == "find") return _discovery.Find(args);
                if (operation == "release")
                {
                    if (args["all"].AsBool) Clear();
                    else
                    {
                        var rootsToRemove = new HashSet<string>(StringComparer.Ordinal);
                        if (!String.IsNullOrEmpty(args["objectId"].Value)) rootsToRemove.Add(args["objectId"].Value);
                        foreach (var id in args["objectIds"].Children)
                            if (!String.IsNullOrEmpty(id.Value)) rootsToRemove.Add(id.Value);
                        if (rootsToRemove.Count > 0) ReleaseBatch(rootsToRemove);
                        foreach (var id in args["snapshotIds"].Children)
                            if (!String.IsNullOrEmpty(id.Value)) RemoveObservationEntry(id.Value);
                    }
                    return new JSONObject { ["state"] = "completed" };
                }
                var root = args["objectId"].Value;
                var target = Target(root);
                var selectionRoot = args["selectionRoot"].Value;
                if ((operation == "write" || operation == "invoke") && !String.IsNullOrEmpty(selectionRoot) && !IsUnderSelectionRoot(root, selectionRoot))
                    throw new InvalidOperationException("candidate-selection-mismatch");
                if (operation == "inspect") return _discovery.Inspect(args);
                if (operation == "invoke") return _discovery.Invoke(target, root, args, ref started);
                var path = Il2CppMemberAccessor.Path(args);
                var chain = new List<object> { target };
                var checks = new List<CollectionObservation>();
                bool checksOwned = true;
                object current = target;
                JSONNode leaf;
                object before;
                Type declared;
                try
                {
                    for (int depth = 0; depth < path.Count; ++depth)
                    {
                        if (!Alive(current)) throw new InvalidOperationException("stale-reference");
                        if (!path[depth].IsString) checks.Add(new CollectionObservation { depth = depth, count = Il2CppMemberAccessor.Count(current), version = Il2CppMemberAccessor.Version(current), entry = Hold(_members.Get(current, path[depth])) });
                        if (depth < path.Count - 1) { current = Project(_members.Get(current, path[depth])); chain.Add(current); }
                    }
                    leaf = path[path.Count - 1];
                    before = Project(_members.Get(current, leaf));
                    declared = Il2CppMemberAccessor.DeclaredType(current, leaf);
                    if (operation == "read")
                    {
                        var value = _members.Describe(before, declared, root, path);
                        var observation = Guid.NewGuid().ToString("N");
                        var heldChain = new List<object>(chain.Count);
                        try
                        {
                            for (int i = 0; i < chain.Count; ++i) heldChain.Add(Hold(chain[i]));
                            PutObservation(observation, new Observation { root = root, path = path.ToString(), chain = heldChain, collections = checks, declaredType = declared });
                            checksOwned = false;
                        }
                        catch
                        {
                            for (int i = 0; i < heldChain.Count; ++i)
                            {
                                var h = heldChain[i] as TrackedWeakHandle;
                                if (h != null) _handles.Release(h);
                            }
                            throw;
                        }
                        value["snapshotId"] = observation;
                        return value;
                    }
                    if (operation != "write") throw new InvalidOperationException("unknown-operation");
                    ValidateObservation(args["snapshotId"].Value, root, path, chain, checks, declared);
                }
                finally
                {
                    if (checksOwned) ReleaseChecks(checks);
                }
                Il2CppMemberAccessor.Writable(current, leaf);
                for (int i = chain.Count - 1; i > 0 && MustWriteBack(Unhold(chain[i])); --i) Il2CppMemberAccessor.Writable(Unhold(chain[i - 1]), path[i - 1]);
                var actualType = declared == typeof(object) || (declared != null && declared.FullName == "Il2CppSystem.Object") ? before == null ? declared : before.GetType() : declared;
                bool directIl2CppNullable = leaf.IsString && NullableValue.IsIl2CppNullableType(actualType);
                object desired;
                if (directIl2CppNullable)
                {
                    if (!_members.TryConvertInnerNullable(args["value"], actualType, out desired))
                        desired = _members.ConvertValue(args["value"], actualType);
                }
                else
                {
                    desired = _members.ConvertValue(args["value"], actualType);
                }
                var mode = args["operation"].Value;
                if (mode == "add")
                {
                    object beforeNum = before, desiredNum = desired, uVal;
                    Type uType;
                    bool uHas;
                    if (NullableValue.TryUnwrap(before, actualType, out uVal, out uType, out uHas)) beforeNum = uHas ? uVal : 0m;
                    else if (beforeNum == null && NullableValue.IsNullableType(actualType)) beforeNum = 0m;
                    if (NullableValue.TryUnwrap(desired, actualType, out uVal, out uType, out uHas)) desiredNum = uHas ? uVal : 0m;
                    else if (desiredNum == null && NullableValue.IsNullableType(actualType)) desiredNum = 0m;
                    var sumNode = new JSONObject { ["text"] = (Convert.ToDecimal(beforeNum, CultureInfo.InvariantCulture) + Convert.ToDecimal(desiredNum, CultureInfo.InvariantCulture)).ToString(CultureInfo.InvariantCulture) };
                    if (directIl2CppNullable)
                    {
                        if (!_members.TryConvertInnerNullable(sumNode, actualType, out desired))
                            desired = _members.ConvertValue(sumNode, actualType);
                    }
                    else
                    {
                        desired = _members.ConvertValue(sumNode, actualType);
                    }
                }
                else if (!String.IsNullOrEmpty(mode) && mode != "set") throw new InvalidOperationException("unknown-write-operation");
                started = true;
                bool handledByStore = false;
                if (path.Count == 2 && path[0].IsString && path[1]["key"] != null)
                {
                    var keyNode = path[1]["key"];
                    var keyText = keyNode.IsObject ? keyNode["text"].Value : keyNode.Value;
                    handledByStore = VariableStoreRegistry.TryWrite(target, path[0].Value, keyText, desired);
                }
                if (!handledByStore)
                {
                    _members.Set(current, leaf, desired);
                    for (int i = chain.Count - 1; i > 0 && MustWriteBack(current); --i)
                    {
                        var parent = Unhold(chain[i - 1]);
                        _members.Set(parent, path[i - 1], current);
                        current = parent;
                    }
                }
                var result = new JSONObject { ["before"] = _members.Describe(before, declared), ["target"] = _members.Describe(desired, declared) };
                var after = Project(_members.Resolve(Target(root), path));
                result["after"] = _members.Describe(after, declared);
                result["state"] = Il2CppMemberAccessor.SameDescriptor(result["target"], result["after"]) ? "verified" : "executed-unverified";
                RemoveObservationEntry(args["snapshotId"].Value);
                return result;
            }
            catch (Exception error)
            {
                var result = new JSONObject { ["state"] = started ? "executed-unverified" : "not-executed", ["error"] = (error.InnerException ?? error).Message };
                string reason;
                if (args != null && StaleReasons.TryGet(args["objectId"].Value ?? "", out reason))
                {
                    result["reason"] = reason;
                    StaleReasons.Remove(args["objectId"].Value);
                }
                return result;
            }
        }

        private void ReleaseChecks(List<CollectionObservation> checks)
        {
            if (checks == null) return;
            for (int i = 0; i < checks.Count; ++i)
            {
                if (checks[i] == null) continue;
                var h = checks[i].entry as TrackedWeakHandle;
                if (h != null)
                {
                    _handles.Release(h);
                    checks[i].entry = null;
                }
            }
        }

        private object Hold(object value)
        {
            if (value == null || value is string) return value;
            var t = value.GetType();
            if (t.IsValueType) return value;
            return _handles.Track(value, checkUnityAlive: !(value is Type));
        }

        private object Unhold(object value)
        {
            var handle = value as TrackedWeakHandle;
            if (handle == null) return value;
            object resolved;
            return _handles.TryResolve(handle, out resolved) ? resolved : null;
        }

        private static bool MustWriteBack(object value) { return value != null && (value.GetType().IsValueType || value.GetType().Namespace == "Il2CppInterop.Runtime.InteropTypes.Arrays"); }

        private void ReleaseBatch(HashSet<string> removed)
        {
            if (removed == null || removed.Count == 0) return;
            Dictionary<string, List<string>> childrenByParent = null;
            foreach (var pair in references)
            {
                var parentId = pair.Value.parent;
                if (String.IsNullOrEmpty(parentId)) continue;
                if (childrenByParent == null) childrenByParent = new Dictionary<string, List<string>>(StringComparer.Ordinal);
                List<string> children;
                if (!childrenByParent.TryGetValue(parentId, out children))
                    childrenByParent[parentId] = children = new List<string>();
                children.Add(pair.Key);
            }
            if (childrenByParent != null)
            {
                var queue = new Queue<string>(removed);
                while (queue.Count > 0)
                {
                    List<string> children;
                    if (!childrenByParent.TryGetValue(queue.Dequeue(), out children)) continue;
                    for (int i = 0; i < children.Count; ++i)
                    {
                        if (removed.Add(children[i]))
                            queue.Enqueue(children[i]);
                    }
                }
            }
            foreach (var id in removed)
            {
                Reference rec;
                if (references.TryGetValue(id, out rec))
                {
                    if (rec.handle != null) _handles.Release(rec.handle);
                    if (rec.hasRoot)
                    {
                        string mappedId;
                        if (roots.TryGetValue(rec.rootPtr, out mappedId) && StringComparer.Ordinal.Equals(mappedId, id))
                            roots.Remove(rec.rootPtr);
                    }
                    references.Remove(id);
                }
                StaleReasons.Remove(id);
            }
            if (methods.Count > 0)
            {
                var deadMethods = new List<string>();
                foreach (var pair in methods)
                    if (removed.Contains(pair.Value.root)) deadMethods.Add(pair.Key);
                for (int i = 0; i < deadMethods.Count; ++i) RemoveMethodEntry(deadMethods[i]);
            }
            if (observations.Count > 0)
            {
                var deadObs = new List<string>();
                foreach (var pair in observations)
                    if (removed.Contains(pair.Value.root)) deadObs.Add(pair.Key);
                for (int i = 0; i < deadObs.Count; ++i) RemoveObservationEntry(deadObs[i]);
            }
            int doubled = references.Count > (int.MaxValue / 2) ? int.MaxValue : references.Count * 2;
            if (doubled < _nextPruneThreshold)
                _nextPruneThreshold = Math.Max(InitialPruneThreshold, doubled);
        }

        private void ValidateObservation(string id, string root, JSONArray path, List<object> chain, List<CollectionObservation> checks, Type declared)
        {
            Observation previous;
            if (String.IsNullOrEmpty(id) || !observations.TryGetValue(id, out previous) || previous.root != root || previous.path != path.ToString() || previous.declaredType != declared)
                throw new InvalidOperationException("read-snapshot-required");
            for (int i = 0; i < chain.Count; ++i)
            {
                var a = Unhold(previous.chain[i]);
                var b = Unhold(chain[i]);
                if (a == null || b == null) throw new InvalidOperationException("stale-reference");
                if (!a.GetType().IsValueType && a.GetType().Namespace != "Il2CppInterop.Runtime.InteropTypes.Arrays" && !Same(a, b)) throw new InvalidOperationException("stale-reference");
                if (a.GetType().IsValueType && !Equals(a, b)) throw new InvalidOperationException("stale-parent-value");
            }
            for (int i = 0; i < checks.Count; ++i)
            {
                var a = previous.collections[i];
                var b = checks[i];
                if (a.count != b.count || !Equals(a.version, b.version) || !Same(Unhold(a.entry), Unhold(b.entry))) throw new InvalidOperationException("stale-collection");
            }
        }
    }
}
