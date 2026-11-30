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
    internal sealed class Il2CppObjectAccess
    {
        private sealed class Reference
        {
            public object value;
            public string parent;
            public JSONArray path;
            public int sceneHandle;
            public string hierarchy;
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

        internal object TryCastToType(Il2CppObjectBase native, Type targetType)
        {
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero || !Il2CppNativeRuntime.IsSafeProjectionType(targetType)) return native;
            if (targetType.IsInstanceOfType(native)) return native;
            if (FailedCastTypes.Contains(targetType)) return native;
            try
            {
                MethodInfo cast;
                if (!castMethods.TryGetValue(targetType, out cast))
                    castMethods[targetType] = cast = CastMethod.MakeGenericMethod(targetType);
                return cast.Invoke(native, null) ?? native;
            }
            catch (Exception error)
            {
                var inner = error;
                while (inner is TargetInvocationException && inner.InnerException != null)
                    inner = inner.InnerException;
                if (inner is TypeInitializationException || inner is MissingMethodException || inner is NotSupportedException)
                    FailedCastTypes.Add(targetType);
                return native;
            }
        }

        private object WrapNativeValue(object raw, Type expectedType)
        {
            if (raw == null) return null;
            if (raw is IntPtr)
            {
                var ptr = (IntPtr)raw;
                if (ptr == IntPtr.Zero) return null;
                raw = Project(new Il2CppObjectBase(ptr));
            }
            var native = raw as Il2CppObjectBase;
            if (native != null)
            {
                if (Il2CppNativeRuntime.IsSafeProjectionType(expectedType)
                    && expectedType.FullName != "Il2CppSystem.Object"
                    && !expectedType.IsInstanceOfType(native))
                {
                    return TryCastToType(native, expectedType);
                }
                return native;
            }
            return Il2CppNativeRuntime.CoerceNativeScalarForExpectedType(raw, expectedType);
        }

        private static Type InferCollectionValueType(Type collectionType, bool isDictionary)
        {
            if (collectionType == null) return null;
            if (collectionType.IsArray) return collectionType.GetElementType();
            if (collectionType.IsGenericType && !collectionType.ContainsGenericParameters)
            {
                var args = collectionType.GetGenericArguments();
                if (isDictionary && args.Length == 2) return args[1];
                if (!isDictionary && args.Length == 1) return args[0];
            }
            var indexer = Indexer(collectionType);
            return indexer != null ? indexer.PropertyType : null;
        }

        private static Type InferDictionaryKeyType(Type dictType)
        {
            if (dictType == null) return null;
            if (dictType.IsGenericType && !dictType.ContainsGenericParameters)
            {
                var args = dictType.GetGenericArguments();
                if (args.Length == 2) return args[0];
            }
            var indexer = Indexer(dictType);
            if (indexer != null)
            {
                var parms = indexer.GetIndexParameters();
                if (parms.Length == 1) return parms[0].ParameterType;
            }
            return null;
        }

        internal List<object> TryReadListForBridge(object target, int maxItems)
        {
            var native = target as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return null;
            List<object> raw;
            if (!Il2CppNativeRuntime.TryReadNativeList(native.Pointer, out raw, maxItems))
            {
                // Also handle native IL2CPP arrays via TryReadNativeArray
                var full = NativeTypeName(native, true);
                if (String.IsNullOrEmpty(full) || !full.EndsWith("[]", StringComparison.Ordinal)) return null;
                if (!Il2CppNativeRuntime.TryReadNativeArray(native.Pointer, out raw, maxItems)) return null;
            }
            var elemType = InferCollectionValueType(target.GetType(), false);
            var wrapped = new List<object>(raw.Count);
            for (int i = 0; i < raw.Count; ++i) wrapped.Add(WrapNativeValue(raw[i], elemType));
            return wrapped;
        }

        internal List<KeyValuePair<object, object>> TryReadDictionaryForBridge(object target, int maxEntries)
        {
            var native = target as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return null;
            List<KeyValuePair<object, object>> raw;
            if (!Il2CppNativeRuntime.TryReadNativeDictionary(native.Pointer, out raw, maxEntries)) return null;
            var keyType = InferDictionaryKeyType(target.GetType());
            var valType = InferCollectionValueType(target.GetType(), true);
            var wrapped = new List<KeyValuePair<object, object>>(raw.Count);
            for (int i = 0; i < raw.Count; ++i)
                wrapped.Add(new KeyValuePair<object, object>(WrapNativeValue(raw[i].Key, keyType), WrapNativeValue(raw[i].Value, valType)));
            return wrapped;
        }

        private object Project(object value)
        {
            var native = value as Il2CppObjectBase;
            if (native == null) return value;
            if (!Alive(native)) throw new InvalidOperationException("stale-reference");
            var nativeName = NativeTypeName(native, true);
            if (String.IsNullOrEmpty(nativeName)) return value;
            Type projection;
            var cached = projections.TryGetValue(nativeName, out projection);
            if (!cached || projection == null)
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
                    cached = false;
                }
                if (!cached)
                {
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
            }
            if (!Il2CppNativeRuntime.IsSafeProjectionType(projection)) return value;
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
                sceneHandle = gameObject == null ? 0 : SceneHandleOf(gameObject.scene), hierarchy = gameObject == null ? null : Hierarchy(gameObject) };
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
                        if (!String.IsNullOrEmpty(args["objectId"].Value)) ReleaseTree(args["objectId"].Value);
                        foreach (var id in args["objectIds"].Children) ReleaseTree(id.Value);
                        foreach (var id in args["snapshotIds"].Children) observations.Remove(id.Value);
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
        private void ReleaseTree(string root)
        {
            var removed = new HashSet<string>(StringComparer.Ordinal) { root };
            bool changed;
            do
            {
                changed = false;
                foreach (var pair in references)
                    if (!String.IsNullOrEmpty(pair.Value.parent) && removed.Contains(pair.Value.parent) && removed.Add(pair.Key)) changed = true;
            } while (changed);
            foreach (var id in removed) references.Remove(id);
            foreach (var id in methods.Where(pair => removed.Contains(pair.Value.root)).Select(pair => pair.Key).ToList()) methods.Remove(id);
            foreach (var id in observations.Where(pair => removed.Contains(pair.Value.root)).Select(pair => pair.Key).ToList()) observations.Remove(id);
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
        private static Type[] Types(Assembly assembly, string query)
        {
            if (!String.IsNullOrEmpty(query)) { var exact = assembly.GetType(query.Split(',')[0].Trim(), false); if (exact != null) return new[] { exact }; }
            try { return assembly.GetTypes(); }
            catch (ReflectionTypeLoadException error) { return error.Types.Where(type => type != null).ToArray(); }
            catch { return new Type[0]; }
        }
        private static bool GameType(Type type)
        {
            var name = type.FullName ?? ""; var assembly = type.Assembly.GetName().Name;
            return !name.StartsWith("System.") && !name.StartsWith("Il2CppSystem.") && !name.StartsWith("UnityEngine.")
                && !name.StartsWith("Il2CppInterop.") && !name.StartsWith("BepInEx.") && !name.StartsWith("SimpleJSON.") && assembly != "UnityToolsBridge-il2cpp";
        }
        private static JSONNode FindResult(JSONArray rows, JSONArray unsupported)
        {
            return new JSONObject { ["candidates"] = rows, ["unsupported"] = unsupported, ["ambiguous"] = rows.Count > 1 };
        }

        internal IEnumerable<JSONNode> FindFrames(JSONNode args)
        {
            var query = args["type"].Value;
            var name = args["name"].Value;
            var rows = new JSONArray();
            var unsupported = new JSONArray();
            var seen = new HashSet<IntPtr>();
            var clock = Stopwatch.StartNew();
            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
            {
                foreach (var type in Types(assembly, query))
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(rows, unsupported); clock.Reset(); clock.Start(); }
                    if (!typeof(UnityEngine.Object).IsAssignableFrom(type))
                    {
                        if (GameType(type) && !String.IsNullOrEmpty(query)
                            && (type.FullName == query || type.Name == query || type.AssemblyQualifiedName == query))
                        {
                            AddStaticType(type, rows, unsupported);
                            if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(rows, unsupported); clock.Reset(); clock.Start(); }
                        }
                        continue;
                    }
                    if (type == typeof(UnityEngine.Object)) continue;
                    if (!String.IsNullOrEmpty(query) && type.FullName != query && type.Name != query && type.AssemblyQualifiedName != query) continue;
                    if (String.IsNullOrEmpty(query) && type != typeof(Component) && type != typeof(GameObject)) continue;
                    var found = new List<object>();
                    try
                    {
                        var nativeType = Il2CppType.From(type, false);
                        if (!ReferenceEquals(nativeType, null)) foreach (var item in Resources.FindObjectsOfTypeAll(nativeType)) found.Add(item);
                    }
                    catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
                    foreach (var item in found)
                    {
                        if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(rows, unsupported); clock.Reset(); clock.Start(); }
                        try
                        {
                            if (!Alive(item)) continue;
                            var actual = Project(item);
                            var gameObject = GameObjectOf(actual);
                            var native = item as Il2CppObjectBase;
                            // 非组件、非 GameObject 的 UnityEngine.Object（ScriptableObject 等资源）按 source:"asset" 返回，无场景/路径
                            if (gameObject == null)
                            {
                                var asset = (UnityEngine.Object)item;
                                if (!String.IsNullOrEmpty(name) && asset.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0) continue;
                                if (!seen.Add(((Il2CppObjectBase)actual).Pointer)) continue;
                                rows.Add(new JSONObject { ["objectId"] = Register(actual), ["type"] = actual.GetType().AssemblyQualifiedName,
                                    ["nativeType"] = NativeTypeName(native, true), ["name"] = asset.name, ["source"] = "asset" });
                                continue;
                            }
                            if (!gameObject.scene.isLoaded || (!String.IsNullOrEmpty(name) && gameObject.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                            if (!seen.Add(((Il2CppObjectBase)actual).Pointer)) continue;
                            rows.Add(new JSONObject { ["objectId"] = Register(actual), ["type"] = actual.GetType().AssemblyQualifiedName,
                                ["nativeType"] = NativeTypeName(native, true), ["name"] = gameObject.name,
                                ["scene"] = gameObject.scene.path, ["path"] = Hierarchy(gameObject) });
                        }
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
                    }
                    // 非组件资源类型（ScriptableObject 等）有静态成员时也附带静态入口，无实例加载时仍可达（同 Mono）
                    if (GameType(type) && !typeof(Component).IsAssignableFrom(type) && TypeSearch.Hints(type).Count > 0) AddStaticType(type, rows, unsupported);
                }
            }
            yield return FindResult(rows, unsupported);
        }
        private void AddStaticType(Type type, JSONArray rows, JSONArray unsupported)
        {
            try { rows.Add(new JSONObject { ["objectId"] = Register(type), ["type"] = type.AssemblyQualifiedName, ["source"] = "static-type", ["path"] = type.FullName }); }
            catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
        }

        // 只读列出疑似马赛克（同 Mono 桥）：渲染器/UI 图形按物体、材质、着色器名匹配，相机上的脚本按类型名匹配；每满 4 ms 让出一帧
        internal IEnumerable<JSONNode> MosaicFrames()
        {
            var rows = new JSONArray();
            var unsupported = new JSONArray();
            var items = new List<UnityEngine.Object>();
            var graphic = Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI");
            var graphicMaterial = graphic == null ? null : graphic.GetProperty("material");   // 同 Mono：按基类 Graphic 取，派生类覆盖/隐藏同名属性也不歧义
            foreach (var type in new[] { typeof(Renderer), graphic, typeof(Camera) })
            {
                if (type == null) continue;
                try { foreach (var item in Resources.FindObjectsOfTypeAll(Il2CppType.From(type))) items.Add(item); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
            }
            var clock = Stopwatch.StartNew();
            for (var i = 0; i < items.Count; ++i)
            {
                if (clock.ElapsedMilliseconds >= 4) { yield return MosaicResult(rows, unsupported); clock.Reset(); clock.Start(); }
                try { ScanMosaic(items[i], graphicMaterial, rows); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = "", ["reason"] = (error.InnerException ?? error).Message }); }
            }
            yield return MosaicResult(rows, unsupported);
        }
        private void ScanMosaic(UnityEngine.Object item, PropertyInfo graphicMaterial, JSONArray rows)
        {
            if (!Alive(item)) return;
            var component = item.TryCast<Component>();
            if (component == null || component.gameObject == null || !component.gameObject.scene.isLoaded) return;
            var gameObject = component.gameObject;
            if (item.TryCast<Camera>() != null)
            {
                foreach (var effect in gameObject.GetComponents<MonoBehaviour>())
                    if (effect != null && MosaicNames.Matches(NativeTypeName(effect, false))) rows.Add(MosaicRow(effect, "camera-effect", null, 0));
                return;
            }
            var renderer = item.TryCast<Renderer>();
            IList<Material> materials;
            if (renderer != null) materials = renderer.sharedMaterials;
            else materials = new[] { graphicMaterial.GetValue(Project(item)) as Material };
            Material first = null, matched = null;
            foreach (var material in materials)
            {
                if (material == null) continue;
                if (first == null) first = material;
                if (matched == null && (MosaicNames.Matches(material.name) || material.shader != null && MosaicNames.Matches(material.shader.name))) matched = material;
            }
            if (matched == null && !MosaicNames.Matches(gameObject.name)) return;
            rows.Add(MosaicRow(component, renderer != null ? "renderer" : "graphic", matched ?? first, materials.Count));
        }
        private JSONObject MosaicRow(Component component, string kind, Material material, int materialCount)
        {
            var gameObject = component.gameObject;
            return new JSONObject { ["objectId"] = Register(component), ["type"] = NativeTypeName(component, true), ["name"] = gameObject.name,
                ["path"] = Hierarchy(gameObject), ["scene"] = gameObject.scene.path,
                ["material"] = material == null ? "" : material.name, ["shader"] = material == null || material.shader == null ? "" : material.shader.name,
                ["materialCount"] = materialCount, ["kind"] = kind };
        }
        private static JSONNode MosaicResult(JSONArray rows, JSONArray unsupported)
        {
            return new JSONObject { ["candidates"] = rows, ["total"] = rows.Count, ["unsupported"] = unsupported };
        }

        private JSONNode Find(JSONNode args)
        {
            JSONNode result = null;
            foreach (var frame in FindFrames(args)) result = frame;
            return result ?? new JSONObject { ["candidates"] = new JSONArray(), ["unsupported"] = new JSONArray(), ["ambiguous"] = false };
        }

        private static bool SafeMember(MemberInfo member)
        {
            var field = member as FieldInfo; var property = member as PropertyInfo;
            var type = field != null ? field.FieldType : property != null ? property.PropertyType : null;
            if (member.Name.StartsWith("Native") || member.Name == "Pointer" || member.Name == "ObjectClass" || member.Name == "WasCollected") return false;
            return type == null || SafeType(type);
        }
        internal IEnumerable<JSONNode> InspectFrames(JSONNode args)
        {
            if (args == null || !args.IsObject) throw new InvalidOperationException("arguments-must-be-object");
            var root = args["objectId"].Value;
            var target = Target(root);
            var type = RuntimeType(target);
            var rows = new JSONArray(); var calls = new JSONArray();
            var result = new JSONObject { ["objectId"] = root, ["type"] = type.AssemblyQualifiedName, ["members"] = rows, ["methods"] = calls };
            var work = 0;
            // 沿基类链收集成员（含继承来的 private 字段/属性及静态单例，同名子类覆盖去重）
            foreach (var member in TypeSearch.CollectHierarchyMembers(type, target is Type))
            {
                if (++work >= 32) { work = 0; Target(root); yield return null; }
                if (!SafeMember(member)) continue;
                var field = member as FieldInfo; var property = member as PropertyInfo;
                if (target is Type && (field != null ? !field.IsStatic : property != null ? !((property.GetGetMethod(true) ?? property.GetSetMethod(true)).IsStatic) : member is MethodInfo && !((MethodInfo)member).IsStatic)) continue;
                if ((field != null && (GameType(field.DeclaringType) || type.IsValueType))
                    || (property != null && property.GetIndexParameters().Length == 0 && (GameType(property.DeclaringType) || typeof(Il2CppObjectBase).IsAssignableFrom(property.DeclaringType))))
                {
                    var declared = field != null ? field.FieldType : property.PropertyType;
                    var row = new JSONObject { ["name"] = member.Name, ["kind"] = field != null ? "field" : "property", ["type"] = declared.AssemblyQualifiedName,
                        ["projection"] = typeof(Il2CppObjectBase).IsAssignableFrom(type) ? "Il2CppInterop" : "managed-data", ["readable"] = field != null || property.CanRead,
                        ["writable"] = field != null ? !field.IsInitOnly && !field.IsLiteral : property.CanWrite };
                    if (member.DeclaringType != type) row["declaringType"] = member.DeclaringType.FullName ?? member.DeclaringType.Name;
                    var nativeName = TryGetNativeFieldName(target, member);
                    if (nativeName != null) row["nativeName"] = nativeName;
                    if (NullableValue.IsInlinePreviewType(declared))
                    {
                        object previewVal;
                        if (FieldBacked(member) && TryNativeMemberRead(target, member, out previewVal))
                        {
                            row["value"] = NullableValue.FormatInlinePreview(previewVal, declared);
                        }
                        else if (field != null && !typeof(Il2CppObjectBase).IsAssignableFrom(type)
                            && ((!(target is Type) && !field.IsStatic) || Il2CppNativeRuntime.IsStaticClassReady(field.DeclaringType ?? type)))
                        {
                            try { row["value"] = NullableValue.FormatInlinePreview(field.GetValue(Instance(target)), declared); }
                            catch { }
                        }
                    }
                    rows.Add(row);
                }
                var method = member as MethodInfo;
                // UnityEngine 方法里只放行 GameObject.SetActive(bool)（Ruling 30）
                if (method == null || !(GameType(method.DeclaringType) || method.Name == "SetActive" && method.DeclaringType == typeof(GameObject)) || method.IsSpecialName || method.ContainsGenericParameters || !SafeType(method.ReturnType) || method.GetParameters().Any(p => p.IsOut || !SafeType(p.ParameterType))) continue;
                var id = Guid.NewGuid().ToString("N"); methods[id] = new MethodBinding { root = root, method = method };
                var parameters = new JSONArray(); foreach (var parameter in method.GetParameters()) parameters.Add(parameter.ParameterType.AssemblyQualifiedName);
                calls.Add(new JSONObject { ["name"] = method.Name, ["methodId"] = id, ["declaringType"] = method.DeclaringType.AssemblyQualifiedName,
                    ["static"] = method.IsStatic, ["parameters"] = parameters, ["supported"] = true });
            }
            // GameObject 列出挂载组件与子物体（子物体从 offset 起每页 20 个，childCount 为总数），各自登记 objectId（Ruling 30）
            var sceneObject = target as GameObject;
            if (sceneObject != null)
            {
                var components = new JSONArray(); var children = new JSONArray();
                foreach (var component in sceneObject.GetComponents<Component>())
                    if (component != null) { var actual = Project(component); components.Add(new JSONObject { ["objectId"] = Register(actual), ["type"] = actual.GetType().AssemblyQualifiedName, ["name"] = component.name }); }
                var transform = sceneObject.transform;
                var offset = Math.Max(0, args["offset"].AsInt);
                for (int i = offset; i < transform.childCount && i < offset + TypeSearch.PageSize; ++i)
                {
                    if (++work >= 32) { work = 0; Target(root); yield return null; }
                    var child = transform.GetChild(i).gameObject;
                    children.Add(new JSONObject { ["objectId"] = Register(child), ["name"] = child.name });
                }
                result["components"] = components; result["children"] = children; result["childCount"] = transform.childCount;
            }
            var nativeDict = TryReadDictionaryForBridge(target, 512);
            if (nativeDict != null)
            {
                var entries = new JSONArray(); result["entries"] = entries;
                var valType = Indexer(type)?.PropertyType ?? typeof(object);
                for (int i = 0; i < nativeDict.Count; ++i)
                {
                    var kv = nativeDict[i];
                    var keyDeclared = kv.Key != null ? kv.Key.GetType() : typeof(object);
                    entries.Add(new JSONObject { ["key"] = Describe(kv.Key, keyDeclared), ["value"] = Describe(kv.Value, valType) });
                    if (++work >= 32) { work = 0; Target(root); yield return null; }
                }
                yield return result;
                yield break;
            }
            var nativeList = TryReadListForBridge(target, 512);
            if (nativeList != null)
            {
                var entries = new JSONArray(); result["entries"] = entries;
                var valType = Indexer(type)?.PropertyType ?? typeof(object);
                for (int i = 0; i < nativeList.Count; ++i)
                {
                    entries.Add(new JSONObject { ["index"] = i, ["value"] = Describe(nativeList[i], valType) });
                    if (++work >= 32) { work = 0; Target(root); yield return null; }
                }
                yield return result;
                yield break;
            }
            var indexer = Indexer(type);
            if (indexer != null)
            {
                var count = Count(target); var version = Version(target);
                var entries = new JSONArray(); result["entries"] = entries;
                var dictionary = type.GetProperty("Keys") != null && type.GetMethods().Any(m => m.Name == "ContainsKey");
                if (dictionary)
                {
                    foreach (var key in Enumerate(type.GetProperty("Keys").GetValue(target)))
                    {
                        entries.Add(new JSONObject { ["key"] = Describe(key, key.GetType()), ["value"] = Describe(indexer.GetValue(target, new[] { key }), indexer.PropertyType) });
                        if (++work >= 32) { work = 0; ValidateInspection(root, target, count, version); yield return null; }
                    }
                }
                else for (int i = 0; i < count; ++i)
                {
                    entries.Add(new JSONObject { ["index"] = i, ["value"] = Describe(indexer.GetValue(target, new object[] { i }), indexer.PropertyType) });
                    if (++work >= 32) { work = 0; ValidateInspection(root, target, count, version); yield return null; }
                }
                ValidateInspection(root, target, count, version);
            }
            yield return result;
        }
        private void ValidateInspection(string root, object target, int count, object version)
        {
            if (!Same(Target(root), target) || Count(target) != count || !Equals(Version(target), version)) throw new InvalidOperationException("stale-collection");
        }
        private JSONObject Inspect(JSONNode args)
        {
            JSONNode final = null;
            foreach (var frame in InspectFrames(args)) if (frame != null) final = frame;
            return (JSONObject)final;
        }
        private static bool SafeType(Type type)
        {
            if (type == null || type.IsPointer || type.IsByRef || type == typeof(IntPtr) || type == typeof(UIntPtr)) return false;
            if (typeof(MemberInfo).IsAssignableFrom(type) || typeof(Assembly).IsAssignableFrom(type) || typeof(Delegate).IsAssignableFrom(type)) return false;
            if (type.IsArray) return SafeType(type.GetElementType());
            return !type.IsGenericType || type.GetGenericArguments().All(SafeType);
        }
        private static IEnumerable<object> Enumerate(object sequence)
        {
            var get = sequence.GetType().GetMethod("GetEnumerator", Type.EmptyTypes);
            var enumerator = get.Invoke(sequence, null); var move = enumerator.GetType().GetMethod("MoveNext"); var current = enumerator.GetType().GetProperty("Current");
            while ((bool)move.Invoke(enumerator, null)) yield return current.GetValue(enumerator);
        }
        private JSONNode Invoke(object target, string root, JSONNode args, ref bool started)
        {
            MethodBinding binding;
            if (!methods.TryGetValue(args["methodId"].Value ?? "", out binding) || binding.root != root) throw new InvalidOperationException("method-inspection-required");
            var parameters = binding.method.GetParameters(); var types = args["parameterTypes"].AsArray; var values = args["arguments"].AsArray;
            if (types == null || values == null || parameters.Length != types.Count || types.Count != values.Count) throw new InvalidOperationException("method-signature-required");
            var converted = new object[parameters.Length];
            for (int i = 0; i < converted.Length; ++i) { if (types[i].Value != parameters[i].ParameterType.AssemblyQualifiedName) throw new InvalidOperationException("method-signature-mismatch"); converted[i] = ConvertValue(values[i], parameters[i].ParameterType); }
            started = true;
            var value = binding.method.Invoke(binding.method.IsStatic ? null : target, converted);
            return new JSONObject { ["state"] = "executed", ["value"] = Describe(value, binding.method.ReturnType) };
        }
        private static JSONArray Path(JSONNode args)
        {
            JSONArray path;
            if (args["path"] != null) path = args["path"].AsArray;
            else { path = new JSONArray(); if (!String.IsNullOrEmpty(args["member"].Value)) path.Add(args["member"].Value); }
            if (path == null || path.Count == 0) throw new InvalidOperationException("member-path-required"); return path;
        }
        private object Resolve(object root, JSONArray path) { var current = root; foreach (var step in path.Children) current = Project(Get(current, step)); return current; }
        private static PropertyInfo Indexer(Type type) { return type.GetProperties(Flags).FirstOrDefault(p => p.Name == "Item" && p.GetIndexParameters().Length == 1); }
        private static int Count(object value)
        {
            var native = value as Il2CppObjectBase;
            if (native != null && !native.WasCollected && native.Pointer != IntPtr.Zero)
            {
                int nativeCount;
                if (Il2CppNativeRuntime.TryGetNativeCollectionCount(native.Pointer, out nativeCount))
                    return nativeCount;
            }
            var count = value.GetType().GetProperty("Count") ?? value.GetType().GetProperty("Length");
            if (count == null) throw new InvalidOperationException("unsupported-collection"); return Convert.ToInt32(count.GetValue(value), CultureInfo.InvariantCulture);
        }
        private static object Version(object value)
        {
            var native = value as Il2CppObjectBase;
            if (native != null && !native.WasCollected && native.Pointer != IntPtr.Zero)
            {
                var klass = Il2CppNativeRuntime.GetObjectClass(native.Pointer);
                Il2CppNativeRuntime.NativeFieldDesc verField;
                object verObj;
                if (klass != IntPtr.Zero
                    && (Il2CppNativeRuntime.TryFindField(klass, "_version", false, out verField) || Il2CppNativeRuntime.TryFindField(klass, "version", false, out verField))
                    && Il2CppNativeRuntime.TryReadField(native.Pointer, verField, out verObj))
                    return verObj;
            }
            var property = value.GetType().GetProperty("_version", Flags) ?? value.GetType().GetProperty("version", Flags);
            var field = value.GetType().GetField("_version", Flags);
            return property != null ? property.GetValue(value) : field == null ? null : field.GetValue(value);
        }
        internal bool TryNativeMemberReadForBridge(object parent, MemberInfo member, out object value)
        {
            return TryNativeMemberRead(parent, member, out value);
        }

        internal bool TryNativeMemberWriteForBridge(object parent, MemberInfo member, object value)
        {
            return TryNativeMemberWrite(parent, member, value);
        }

        // 返回 GameAssembly.dll 中的原始字段名（如日文 "paraコイン" / "para好感度"），仅在类已初始化或活体实例上解析，绝不触发休眠 .cctor。
        public static string TryGetNativeFieldName(object parent, MemberInfo member)
        {
            if (parent == null || member == null || !FieldBacked(member)) return null;
            Il2CppNativeRuntime.NativeFieldDesc nf = null;
            var staticType = parent as Type;
            if (staticType != null)
            {
                var klass = Il2CppNativeRuntime.FindNativeClass(staticType);
                if (klass == IntPtr.Zero || !Il2CppNativeRuntime.IsClassInitialized(klass)) return null;
                if (!TryResolveNativeField(klass, member, true, out nf)) return null;
            }
            else
            {
                var native = parent as Il2CppObjectBase;
                if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return null;
                var objKlass = Il2CppNativeRuntime.GetObjectClass(native.Pointer);
                if (objKlass == IntPtr.Zero) return null;
                bool staticMember = IsStaticMember(member);
                if (staticMember && !Il2CppNativeRuntime.IsClassInitialized(objKlass)) return null;
                if (!TryResolveNativeField(objKlass, member, staticMember, out nf)) return null;
            }
            if (nf == null || String.IsNullOrEmpty(nf.Name) || String.Equals(nf.Name, member.Name, StringComparison.Ordinal))
                return null;
            return nf.Name;
        }

        private static bool IsStaticMember(MemberInfo member)
        {
            var field = member as FieldInfo;
            if (field != null) return field.IsStatic;
            var property = member as PropertyInfo;
            if (property != null)
            {
                var accessor = property.GetGetMethod(true) ?? property.GetSetMethod(true);
                return accessor != null && accessor.IsStatic;
            }
            return false;
        }

        private static bool TryResolveNativeField(IntPtr klass, MemberInfo member, bool staticOnly, out Il2CppNativeRuntime.NativeFieldDesc field)
        {
            field = null;
            if (klass == IntPtr.Zero || member == null) return false;
            if (Il2CppNativeRuntime.TryFindField(klass, member.Name, staticOnly, out field))
                return true;
            var property = member as PropertyInfo;
            if (property == null) return false;
            var declaring = property.DeclaringType;
            if (declaring == null) return false;
            if (staticOnly)
            {
                if (!Il2CppNativeRuntime.IsClassInitialized(klass)) return false;
                var declKlass = Il2CppNativeRuntime.FindNativeClass(declaring);
                if (declKlass != IntPtr.Zero && !Il2CppNativeRuntime.IsClassInitialized(declKlass)) return false;
            }
            FieldInfo ptrField;
            if (!GetNativeFieldPtrs(declaring).TryGetValue(property.Name, out ptrField) || ptrField == null)
                return false;
            IntPtr fieldPtr;
            if (!NativeFieldPtrValues.TryGetValue(ptrField, out fieldPtr))
            {
                try
                {
                    var raw = ptrField.GetValue(null);
                    fieldPtr = raw is IntPtr ? (IntPtr)raw : IntPtr.Zero;
                }
                catch
                {
                    fieldPtr = IntPtr.Zero;
                }
                NativeFieldPtrValues[ptrField] = fieldPtr;
            }
            if (fieldPtr == IntPtr.Zero) return false;
            return Il2CppNativeRuntime.TryFindFieldByPtr(klass, fieldPtr, staticOnly, out field);
        }

        private bool TryNativeMemberRead(object parent, MemberInfo member, out object value)
        {
            value = null;
            if (parent == null || member == null || !FieldBacked(member)) return false;
            var expectedType = member is FieldInfo ? ((FieldInfo)member).FieldType : ((PropertyInfo)member).PropertyType;
            var staticType = parent as Type;
            if (staticType != null)
            {
                var klass = Il2CppNativeRuntime.FindNativeClass(staticType);
                Il2CppNativeRuntime.NativeFieldDesc nf;
                object raw;
                if (klass != IntPtr.Zero && TryResolveNativeField(klass, member, true, out nf)
                    && Il2CppNativeRuntime.TryReadField(IntPtr.Zero, nf, out raw))
                {
                    value = WrapNativeValue(raw, expectedType);
                    return true;
                }
                return false;
            }
            var native = parent as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return false;
            var objKlass = Il2CppNativeRuntime.GetObjectClass(native.Pointer);
            bool staticMember = IsStaticMember(member);
            Il2CppNativeRuntime.NativeFieldDesc instField;
            object instRaw;
            if (objKlass != IntPtr.Zero && TryResolveNativeField(objKlass, member, staticMember, out instField)
                && Il2CppNativeRuntime.TryReadField(staticMember ? IntPtr.Zero : native.Pointer, instField, out instRaw))
            {
                value = WrapNativeValue(instRaw, expectedType);
                return true;
            }
            return false;
        }
        private bool TryNativeMemberWrite(object parent, MemberInfo member, object value)
        {
            if (parent == null || member == null || !FieldBacked(member)) return false;
            var staticType = parent as Type;
            if (staticType != null)
            {
                var klass = Il2CppNativeRuntime.FindNativeClass(staticType);
                Il2CppNativeRuntime.NativeFieldDesc nf;
                if (klass != IntPtr.Zero && TryResolveNativeField(klass, member, true, out nf)
                    && Il2CppNativeRuntime.TryWriteField(IntPtr.Zero, nf, value))
                    return true;
                return false;
            }
            var native = parent as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return false;
            var objKlass = Il2CppNativeRuntime.GetObjectClass(native.Pointer);
            bool staticMember = IsStaticMember(member);
            Il2CppNativeRuntime.NativeFieldDesc instField;
            if (objKlass != IntPtr.Zero && TryResolveNativeField(objKlass, member, staticMember, out instField)
                && Il2CppNativeRuntime.TryWriteField(staticMember ? IntPtr.Zero : native.Pointer, instField, value))
                return true;
            return false;
        }
        private object Key(object parent, JSONNode step, PropertyInfo indexer)
        {
            var type = indexer.GetIndexParameters()[0].ParameterType;
            if (step["key"] != null) return ConvertValue(step["key"].IsObject ? step["key"] : new JSONObject { ["text"] = step["key"].Value }, type);
            if (step["index"] == null || !Int32.TryParse(step["index"].Value, out var index) || index < 0 || index >= Count(parent)) throw new InvalidOperationException("index-out-of-range");
            return index;
        }
        private object Get(object parent, JSONNode step)
        {
            if (!Alive(parent)) throw new InvalidOperationException("stale-reference");
            if (step.IsString)
            {
                var member = Member(RuntimeType(parent), step.Value);
                object nativeVal;
                if (TryNativeMemberRead(parent, member, out nativeVal)) return nativeVal;
                var field = member as FieldInfo;
                return field != null ? field.GetValue(Instance(parent)) : ((PropertyInfo)member).GetValue(Instance(parent));
            }
            if (step["index"] != null && Int32.TryParse(step["index"].Value, out var nativeIndex))
            {
                if (nativeIndex < 0) throw new InvalidOperationException("index-out-of-range");
                var listItems = TryReadListForBridge(parent, nativeIndex + 1);
                if (listItems != null)
                {
                    if (nativeIndex >= listItems.Count) throw new InvalidOperationException("index-out-of-range");
                    return listItems[nativeIndex];
                }
            }
            var indexer = Indexer(parent.GetType());
            if (step["key"] != null)
            {
                var dictEntries = TryReadDictionaryForBridge(parent, 2048);
                if (dictEntries != null)
                {
                    object lookupKey = indexer != null
                        ? Key(parent, step, indexer)
                        : (step["key"].IsObject ? step["key"]["text"].Value : step["key"].Value);
                    for (int i = 0; i < dictEntries.Count; ++i)
                    {
                        if (Il2CppNativeRuntime.NativeKeyEquals(dictEntries[i].Key, lookupKey))
                            return dictEntries[i].Value;
                        if (indexer == null && dictEntries[i].Key != null && lookupKey is string
                            && String.Equals(Convert.ToString(dictEntries[i].Key, CultureInfo.InvariantCulture), (string)lookupKey, StringComparison.Ordinal))
                            return dictEntries[i].Value;
                    }
                    if (dictEntries.Count < 2048 || indexer == null) throw new InvalidOperationException("missing-key");
                }
                if (indexer == null) throw new InvalidOperationException("unsupported-collection");
                var key = Key(parent, step, indexer);
                var contains = parent.GetType().GetMethod("ContainsKey", new[] { key.GetType() }); if (contains == null || !(bool)contains.Invoke(parent, new[] { key })) throw new InvalidOperationException("missing-key");
                return indexer.GetValue(parent, new[] { key });
            }
            if (indexer == null) throw new InvalidOperationException("unsupported-collection");
            return indexer.GetValue(parent, new[] { Key(parent, step, indexer) });
        }
        private void Set(object parent, JSONNode step, object value)
        {
            Writable(parent, step);
            if (step.IsString)
            {
                var member = Member(RuntimeType(parent), step.Value);
                if (TryNativeMemberWrite(parent, member, value)) return;
                var field = member as FieldInfo;
                var declared = field != null ? field.FieldType : ((PropertyInfo)member).PropertyType;
                var managedVal = value;
                if (NullableValue.IsIl2CppNullableType(declared) && (managedVal == null || !declared.IsInstanceOfType(managedVal)))
                    managedVal = BoxIl2CppNullable(declared, managedVal);
                if (field != null) field.SetValue(Instance(parent), managedVal);
                else ((PropertyInfo)member).SetValue(Instance(parent), managedVal);
                return;
            }
            var indexer = Indexer(parent.GetType());
            if (indexer == null) throw new InvalidOperationException("unsupported-collection");
            Get(parent, step);
            indexer.SetValue(parent, value, new[] { Key(parent, step, indexer) });
        }
        private static void Writable(object parent, JSONNode step)
        {
            var member = step.IsString ? Member(RuntimeType(parent), step.Value) : Indexer(parent.GetType());
            var field = member as FieldInfo; var property = member as PropertyInfo;
            if (field != null ? field.IsInitOnly || field.IsLiteral : property == null || !property.CanWrite) throw new InvalidOperationException("readonly-member");
        }
        private static Type DeclaredType(object parent, JSONNode step)
        {
            if (step.IsString)
            {
                var member = Member(RuntimeType(parent), step.Value);
                var field = member as FieldInfo;
                return field != null ? field.FieldType : ((PropertyInfo)member).PropertyType;
            }
            var parentType = parent.GetType();
            var indexer = Indexer(parentType);
            if (indexer != null) return indexer.PropertyType;
            return InferCollectionValueType(parentType, step["key"] != null) ?? typeof(object);
        }
        private static MemberInfo Member(Type type, string name)
        {
            for (var current = type; current != null; current = current.BaseType)
            {
                var property = current.GetProperty(name, Flags | BindingFlags.DeclaredOnly);
                if (property != null && property.GetIndexParameters().Length == 0 && SafeMember(property) && !current.FullName.StartsWith("Il2CppInterop.")) return property;
                var field = current.GetField(name, Flags | BindingFlags.DeclaredOnly);
                if (field != null && SafeMember(field) && (current.IsValueType || GameType(current))) return field;
            }
            throw new MissingMemberException(type.FullName, name);
        }
        private bool TryConvertInnerNullable(JSONNode value, Type nullableType, out object plainInner)
        {
            plainInner = null;
            if (!NullableValue.IsIl2CppNullableType(nullableType)) return false;
            if (value["objectId"] != null) return false;
            if (value["null"].AsBool)
            {
                plainInner = null;
                return true;
            }
            var innerType = NullableValue.UnderlyingType(nullableType);
            if (innerType == null) return false;
            plainInner = ConvertValue(value, innerType);
            return true;
        }

        private static object BoxIl2CppNullable(Type type, object plainInner)
        {
            if (plainInner == null) return Activator.CreateInstance(type);
            if (type.IsInstanceOfType(plainInner)) return plainInner;
            const BindingFlags instFlags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            var hasProp = type.GetProperty("hasValue", instFlags) ?? type.GetProperty("has_value", instFlags);
            var valProp = type.GetProperty("value", instFlags);
            if (hasProp != null && hasProp.CanWrite && hasProp.GetIndexParameters().Length == 0
                && valProp != null && valProp.CanWrite && valProp.GetIndexParameters().Length == 0)
            {
                var boxed = Activator.CreateInstance(type);
                valProp.SetValue(boxed, plainInner, null);
                hasProp.SetValue(boxed, true, null);
                return boxed;
            }
            return Activator.CreateInstance(type, plainInner);
        }

        private object ConvertValue(JSONNode value, Type type)
        {
            if (value["objectId"] != null) { var target = Target(value["objectId"].Value); if (!type.IsInstanceOfType(target)) throw new InvalidCastException("object-type-mismatch"); return target; }
            if (NullableValue.IsIl2CppNullableType(type))
            {
                object plainInner;
                if (TryConvertInnerNullable(value, type, out plainInner))
                    return BoxIl2CppNullable(type, plainInner);
            }
            if (value["null"].AsBool) { if (type.IsValueType && Nullable.GetUnderlyingType(type) == null) throw new InvalidCastException("null-for-value-type"); return null; }
            type = Nullable.GetUnderlyingType(type) ?? type;
            var text = value["text"].Value;
            if (type == typeof(string)) return text;
            if (type.IsEnum) return Enum.Parse(type, text, false);
            if (type == typeof(decimal)) return NumericValue.ParseDecimalExact(text);
            if (type.IsPrimitive) return Convert.ChangeType(text, type, CultureInfo.InvariantCulture);
            throw new InvalidCastException("unsupported-interop-value-type");
        }
        private static void AddNumericMetadata(JSONObject result, Type type)
        {
            var actual = type.IsEnum ? Enum.GetUnderlyingType(type) : type;
            if (actual == typeof(byte) || actual == typeof(sbyte) || actual == typeof(short) || actual == typeof(ushort)
                || actual == typeof(int) || actual == typeof(uint) || actual == typeof(long) || actual == typeof(ulong))
            {
                result["bits"] = actual == typeof(byte) || actual == typeof(sbyte) ? 8 : actual == typeof(short) || actual == typeof(ushort) ? 16 : actual == typeof(int) || actual == typeof(uint) ? 32 : 64;
                result["signed"] = actual == typeof(sbyte) || actual == typeof(short) || actual == typeof(int) || actual == typeof(long);
            }
            else if (actual == typeof(decimal)) { result["bits"] = 128; result["signed"] = true; }
            if (type.IsEnum) result["enum"] = true;
        }
        private static bool SameDescriptor(JSONNode expected, JSONNode actual)
        {
            foreach (var field in new[] { "type", "projectionType", "bits", "signed", "enum", "null", "text", "objectId" })
                if (expected[field].ToString() != actual[field].ToString()) return false;
            return true;
        }
        private JSONObject Describe(object value, Type declared, string root = null, JSONArray path = null)
        {
            value = Project(value);
            if (value == null) return new JSONObject { ["type"] = declared.AssemblyQualifiedName, ["null"] = true };
            object unwrapped;
            Type unwrappedType;
            bool hasNullable;
            if (NullableValue.TryUnwrap(value, declared, out unwrapped, out unwrappedType, out hasNullable))
            {
                if (!hasNullable || unwrapped == null) return new JSONObject { ["type"] = declared.AssemblyQualifiedName, ["null"] = true };
                value = unwrapped;
            }
            var type = value.GetType();
            var result = new JSONObject { ["type"] = declared.AssemblyQualifiedName, ["projectionType"] = type.AssemblyQualifiedName, ["null"] = false };
            if (type.IsPrimitive || type.IsEnum || value is string || value is decimal)
            {
                var nativeObj = value as Il2CppObjectBase;
                result["text"] = nativeObj != null ? NativeTypeName(nativeObj, false) : Convert.ToString(value, CultureInfo.InvariantCulture);
                AddNumericMetadata(result, type);
            }
            else if (!type.IsValueType) { var id = Register(value, root, path); result["objectId"] = id; if (!String.IsNullOrEmpty(root)) result["parentId"] = root; }
            return result;
        }
    }
}
