using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using Il2CppInterop.Runtime;
using Il2CppInterop.Runtime.InteropTypes;
using Il2CppInterop.Runtime.Runtime;
using SimpleJSON;
using UnityEngine;

namespace UnityTools
{
    internal sealed partial class Il2CppObjectAccess
    {
        private sealed class Reference
        {
            public object value;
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
        private readonly Dictionary<string, Reference> references = new Dictionary<string, Reference>();
        private readonly Dictionary<IntPtr, string> roots = new Dictionary<IntPtr, string>();
        private readonly Dictionary<string, Observation> observations = new Dictionary<string, Observation>();
        private readonly Dictionary<string, MethodBinding> methods = new Dictionary<string, MethodBinding>();
        private readonly Dictionary<string, Type> projections = new Dictionary<string, Type>();
        private readonly Dictionary<Type, MethodInfo> castMethods = new Dictionary<Type, MethodInfo>();
        private static readonly HashSet<Type> FailedCastTypes = new HashSet<Type>();
        private static readonly Dictionary<Type, Dictionary<string, FieldInfo>> NativeFieldPtrsByType = new Dictionary<Type, Dictionary<string, FieldInfo>>();
        private static readonly Dictionary<FieldInfo, IntPtr> NativeFieldPtrValues = new Dictionary<FieldInfo, IntPtr>();
        private int projectionAssemblyCount = -1;
        private static readonly BindingFlags Flags = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        private static readonly MethodInfo CastMethod = typeof(Il2CppObjectBase).GetMethods().Single(m => m.Name == "TryCast" && m.IsGenericMethodDefinition);

        static Il2CppObjectAccess()
        {
            NullableValue.NativeBoxedUnwrapper = Il2CppNativeRuntime.TryUnwrapBoxedNullable;
        }

        internal Action<object, string> ObjectObserved;
        internal object ResolveForBridge(string id) { try { return Target(id); } catch { return null; } }
        internal string RegisterForBridge(object value) { return Register(value); }
        internal object ProjectForBridge(object value) { return Project(value); }
        // 方法钩子目标：只认本对象 inspect 登记过的游戏方法（同 invoke）；引擎方法（SetActive 等 icall）不可钩
        internal MethodInfo HookTarget(string root, string methodId)
        {
            MethodBinding binding;
            if (!methods.TryGetValue(methodId ?? "", out binding) || binding.root != root) throw new InvalidOperationException("method-inspection-required");
            if (!GameType(binding.method.DeclaringType)) throw new InvalidOperationException("game-method-required");
            return binding.method;
        }
        // 供世界诊断登记候选游戏方法（与 HookTarget 共用同一登记表，拒绝引擎方法）
        internal string RegisterMethodForBridge(string root, MethodInfo method)
        {
            if (String.IsNullOrEmpty(root) || method == null || !GameType(method.DeclaringType)) return "";
            foreach (var pair in methods)
                if (pair.Value.root == root && pair.Value.method.MethodHandle == method.MethodHandle)
                    return pair.Key;
            var id = Guid.NewGuid().ToString("N");
            methods[id] = new MethodBinding { root = root, method = method };
            return id;
        }
        public void Clear() { references.Clear(); roots.Clear(); observations.Clear(); methods.Clear(); StaleReasons.Clear(); values.Clear(); }
        private readonly ValueSearch values = new ValueSearch { IsField = FieldBacked, IsAlive = Alive, NameOf = value => (value as UnityEngine.Object)?.name, StaticReady = Il2CppNativeRuntime.IsStaticClassReady };

        private static Dictionary<string, FieldInfo> GetNativeFieldPtrs(Type declaring)
        {
            Dictionary<string, FieldInfo> map;
            if (!NativeFieldPtrsByType.TryGetValue(declaring, out map))
            {
                map = new Dictionary<string, FieldInfo>(StringComparer.Ordinal);
                foreach (var f in declaring.GetFields(BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
                {
                    if (f.Name.StartsWith("NativeFieldInfoPtr_", StringComparison.Ordinal))
                        map[f.Name.Substring(19)] = f;
                }
                NativeFieldPtrsByType[declaring] = map;
            }
            return map;
        }

        // Il2CppInterop 把每个字段投影成直接读写原生内存的属性，并生成静态 NativeFieldInfoPtr_<名>；有它的才是字段，其余属性是真 getter，不读。
        // 值类型投影保留真实例字段；interop 类自己的静态字段只是 NativeFieldInfoPtr_ 等指针，不算。
        internal static bool FieldBacked(MemberInfo member)
        {
            var property = member as PropertyInfo;
            if (property != null)
            {
                if (property.GetIndexParameters().Length != 0) return false;
                var declaring = property.DeclaringType;
                return declaring != null && GetNativeFieldPtrs(declaring).ContainsKey(property.Name);
            }
            var field = member as FieldInfo;
            return field != null && !field.IsStatic && !field.IsLiteral && field.DeclaringType.IsValueType;
        }

        // Ruling 29：场景中的 MonoBehaviour、已加载的 ScriptableObject、游戏类型静态字段；按帧切片只读扫描
        internal IEnumerable<JSONNode> SearchValues(JSONNode args)
        {
            values.Register = value => Register(value); values.Project = Project;
            return values.Search(args, ValueRoots());
        }
        private static IEnumerable<object> ValueRoots()
        {
            foreach (var type in new[] { typeof(MonoBehaviour), typeof(ScriptableObject) })
                foreach (var item in Resources.FindObjectsOfTypeAll(Il2CppType.From(type)))
                {
                    if (!Alive(item) || !Il2CppNativeRuntime.IsGameObject(item)) continue;
                    var gameObject = GameObjectOf(item);
                    if (gameObject == null || gameObject.scene.isLoaded) yield return item;
                }
            foreach (var type in ValueSearch.StaticRoots()) yield return type;
        }
        private static readonly Dictionary<string, string> StaleReasons = new Dictionary<string, string>();
        private static Type RuntimeType(object value) { return value as Type ?? value.GetType(); }
        private static object Instance(object value) { return value is Type ? null : value; }
        internal static bool Alive(object value)
        {
            if (value == null) return false;
            var native = value as Il2CppObjectBase;
            if (native != null && native.WasCollected) return false;
            if (value is UnityEngine.Object) return (UnityEngine.Object)value != null;
            return true;
        }
        internal static bool Same(object a, object b)
        {
            var x = a as Il2CppObjectBase; var y = b as Il2CppObjectBase;
            if (x != null || y != null) return x != null && y != null && !x.WasCollected && !y.WasCollected && x.Pointer == y.Pointer;
            if (a == null || b == null) return a == b;
            return a.GetType().IsValueType || a is string ? Equals(a, b) : ReferenceEquals(a, b);
        }
        private static string NativeTypeName(Il2CppObjectBase obj, bool fullName)
        {
            return Il2CppNativeRuntime.GetObjectTypeName(obj, fullName);
        }

        internal static void ClearFailedCastTypesForTests() { FailedCastTypes.Clear(); }

        private object Project(object value)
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
                projections[nativeName] = projection; // 命中与未命中（null）统一缓存，避免反复扫全量程序集
            }
            if (projection == null || !Il2CppNativeRuntime.IsSafeProjectionType(projection)) return value;
            if (projection.IsInstanceOfType(native)) return native;
            return TryCastToType(native, projection);
        }
        private static GameObject GameObjectOf(object value)
        {
            var native = value as Il2CppObjectBase;
            if (native == null || native.WasCollected) return null;
            var component = native.TryCast<Component>();
            return component != null ? component.gameObject : native.TryCast<GameObject>();
        }
        private static readonly PropertyInfo SceneHandleProperty = typeof(UnityEngine.SceneManagement.Scene).GetProperty("handle");
        private static int SceneHandleOf(UnityEngine.SceneManagement.Scene scene)
        {
            if (SceneHandleProperty == null) return 0;
            try
            {
                var val = SceneHandleProperty.GetValue(scene);
                if (val == null) return 0;
                if (val is int i) return i;
                // Unity 6000.6+: Scene.handle returns SceneHandle struct whose GetHashCode() yields its underlying int handle.
                return val.GetHashCode();
            }
            catch { return 0; }
        }
        private static string Hierarchy(GameObject gameObject)
        {
            var path = gameObject.name;
            for (var parent = gameObject.transform.parent; parent != null; parent = parent.parent) path = parent.name + "/" + path;
            return path;
        }
        private string Register(object value, string parent = null, JSONArray path = null)
        {
            value = Project(value);
            if (!Alive(value)) throw new InvalidOperationException("stale-reference");
            var gameObject = GameObjectOf(value);
            // 顶层句柄按原生指针去重：同一对象复用 id，不再每次 find 都新增强引用
            var native = parent == null ? value as Il2CppObjectBase : null;
            string id;
            Reference existing;
            if (native == null || !roots.TryGetValue(native.Pointer, out id) || !references.TryGetValue(id, out existing) || !Same(existing.value, value))
            {
                id = Guid.NewGuid().ToString("N");
                if (native != null) roots[native.Pointer] = id;
            }
            references[id] = new Reference { value = value, parent = parent, path = path == null ? null : JSON.Parse(path.ToString()).AsArray,
                sceneHandle = gameObject == null ? 0 : SceneHandleOf(gameObject.scene), hierarchy = gameObject == null ? null : Hierarchy(gameObject),
                hasRoot = native != null, rootPtr = native != null ? native.Pointer : IntPtr.Zero };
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

        private object Target(string id)
        {
            Reference record;
            if (String.IsNullOrEmpty(id) || !references.TryGetValue(id, out record)) throw new InvalidOperationException("stale-reference");
            var value = record.value;
            if (!Alive(value)) { StaleReasons[id] = "collected-or-destroyed"; throw new InvalidOperationException("stale-reference"); }
            if (!String.IsNullOrEmpty(record.parent))
            {
                var parent = Target(record.parent);
                var current = record.path == null ? null : Resolve(parent, record.path);
                if (current == null || !Same(current, value)) { StaleReasons[id] = "parent-reference-changed"; throw new InvalidOperationException("stale-reference"); }
            }
            var gameObject = GameObjectOf(value);
            if (record.hierarchy != null && (gameObject == null || !gameObject.scene.isLoaded || SceneHandleOf(gameObject.scene) != record.sceneHandle || Hierarchy(gameObject) != record.hierarchy))
            { StaleReasons[id] = "scene-or-hierarchy-changed"; throw new InvalidOperationException("stale-reference"); }
            return Project(value);
        }
        public JSONNode Execute(string operation, JSONNode args)
        {
            bool started = false;
            try
            {
                if (args == null || !args.IsObject) throw new InvalidOperationException("arguments-must-be-object");
                if (operation == "find") return Find(args);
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
                            if (!String.IsNullOrEmpty(id.Value)) observations.Remove(id.Value);
                    }
                    return new JSONObject { ["state"] = "completed" };
                }
                var root = args["objectId"].Value;
                var target = Target(root);
                var selectionRoot = args["selectionRoot"].Value;
                if ((operation == "write" || operation == "invoke") && !String.IsNullOrEmpty(selectionRoot) && !IsUnderSelectionRoot(root, selectionRoot))
                    throw new InvalidOperationException("candidate-selection-mismatch");
                if (operation == "inspect") return Inspect(args);
                if (operation == "invoke") return Invoke(target, root, args, ref started);
                var path = Path(args); var chain = new List<object> { target }; var checks = new List<CollectionObservation>();
                object current = target;
                for (int depth = 0; depth < path.Count; ++depth)
                {
                    if (!Alive(current)) throw new InvalidOperationException("stale-reference");
                    if (!path[depth].IsString) checks.Add(new CollectionObservation { depth = depth, count = Count(current), version = Version(current), entry = Hold(Get(current, path[depth])) });
                    if (depth < path.Count - 1) { current = Project(Get(current, path[depth])); chain.Add(current); }
                }
                var leaf = path[path.Count - 1]; var before = Project(Get(current, leaf)); var declared = DeclaredType(current, leaf);
                if (operation == "read")
                {
                    var value = Describe(before, declared, root, path);
                    var observation = Guid.NewGuid().ToString("N");
                    observations[observation] = new Observation { root = root, path = path.ToString(), chain = chain.Select(Hold).ToList(), collections = checks, declaredType = declared };
                    value["snapshotId"] = observation; return value;
                }
                if (operation != "write") throw new InvalidOperationException("unknown-operation");
                ValidateObservation(args["snapshotId"].Value, root, path, chain, checks, declared);
                Writable(current, leaf);
                for (int i = chain.Count - 1; i > 0 && MustWriteBack(Unhold(chain[i])); --i) Writable(Unhold(chain[i - 1]), path[i - 1]);
                var actualType = declared == typeof(object) || (declared != null && declared.FullName == "Il2CppSystem.Object") ? before == null ? declared : before.GetType() : declared;
                bool directIl2CppNullable = leaf.IsString && NullableValue.IsIl2CppNullableType(actualType);
                object desired;
                if (directIl2CppNullable)
                {
                    if (!TryConvertInnerNullable(args["value"], actualType, out desired))
                        desired = ConvertValue(args["value"], actualType);
                }
                else
                {
                    desired = ConvertValue(args["value"], actualType);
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
                        if (!TryConvertInnerNullable(sumNode, actualType, out desired))
                            desired = ConvertValue(sumNode, actualType);
                    }
                    else
                    {
                        desired = ConvertValue(sumNode, actualType);
                    }
                }
                else if (!String.IsNullOrEmpty(mode) && mode != "set") throw new InvalidOperationException("unknown-write-operation");
                started = true;
                Set(current, leaf, desired);
                for (int i = chain.Count - 1; i > 0 && MustWriteBack(current); --i) { var parent = Unhold(chain[i - 1]); Set(parent, path[i - 1], current); current = parent; }
                var result = new JSONObject { ["before"] = Describe(before, declared), ["target"] = Describe(desired, declared) };
                var after = Project(Resolve(Target(root), path));
                result["after"] = Describe(after, declared); result["state"] = SameDescriptor(result["target"], result["after"]) ? "verified" : "executed-unverified";
                observations.Remove(args["snapshotId"].Value);
                return result;
            }
            catch (Exception error)
            {
                var result = new JSONObject { ["state"] = started ? "executed-unverified" : "not-executed", ["error"] = (error.InnerException ?? error).Message };
                string reason;
                if (args != null && StaleReasons.TryGetValue(args["objectId"].Value ?? "", out reason)) { result["reason"] = reason; StaleReasons.Remove(args["objectId"].Value); }
                return result;
            }
        }
        private static object Hold(object value) { return value; }
        private static object Unhold(object value) { return value; }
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
                for (int i = 0; i < deadMethods.Count; ++i) methods.Remove(deadMethods[i]);
            }
            if (observations.Count > 0)
            {
                var deadObs = new List<string>();
                foreach (var pair in observations)
                    if (removed.Contains(pair.Value.root)) deadObs.Add(pair.Key);
                for (int i = 0; i < deadObs.Count; ++i) observations.Remove(deadObs[i]);
            }
        }
        private void ValidateObservation(string id, string root, JSONArray path, List<object> chain, List<CollectionObservation> checks, Type declared)
        {
            Observation previous;
            if (String.IsNullOrEmpty(id) || !observations.TryGetValue(id, out previous) || previous.root != root || previous.path != path.ToString() || previous.declaredType != declared)
                throw new InvalidOperationException("read-snapshot-required");
            for (int i = 0; i < chain.Count; ++i)
            {
                var a = Unhold(previous.chain[i]); var b = Unhold(chain[i]);
                if (a == null || b == null) throw new InvalidOperationException("stale-reference");
                if (!a.GetType().IsValueType && a.GetType().Namespace != "Il2CppInterop.Runtime.InteropTypes.Arrays" && !Same(a, b)) throw new InvalidOperationException("stale-reference");
                if (a.GetType().IsValueType && !Equals(a, b)) throw new InvalidOperationException("stale-parent-value");
            }
            for (int i = 0; i < checks.Count; ++i)
            {
                var a = previous.collections[i]; var b = checks[i];
                if (a.count != b.count || !Equals(a.version, b.version) || !Same(Unhold(a.entry), Unhold(b.entry))) throw new InvalidOperationException("stale-collection");
            }
        }
    }
}
