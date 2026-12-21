using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using SimpleJSON;

namespace UnityTools
{
    // 数值搜索（Ruling 29）：只读根对象的基元/字符串/枚举/decimal/Nullable 字段，以及字段所指游戏对象的同类字段（最深两层，带环保护），不调用 getter。
    // 带已知 searchId 只复查那次的命中；每满 4 ms 让出一帧（Task 25 帧预算）。两个运行时共用：IL2CPP 用 IsField 只认字段投影属性。
    public sealed class ValueSearch
    {
        private sealed class Hit
        {
            public TrackedWeakHandle rootHandle;
            public long snapshotEpoch;
            public MemberInfo[] path;
        }
        private sealed class ReferenceEqualityComparer : IEqualityComparer<object>
        {
            public static readonly ReferenceEqualityComparer Instance = new ReferenceEqualityComparer();
            public new bool Equals(object x, object y) { return ReferenceEquals(x, y); }
            public int GetHashCode(object obj) { return obj == null ? 0 : RuntimeHelpers.GetHashCode(obj); }
        }

        private const BindingFlags Declared = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
        private readonly Dictionary<string, List<Hit>> searches = new Dictionary<string, List<Hit>>();
        private readonly WeakHandleRegistry _hitHandles;
        private readonly Dictionary<Type, List<MemberInfo>> instanceMembers = new Dictionary<Type, List<MemberInfo>>();

        public ValueSearch(WeakHandleRegistry hitHandles = null)
        {
            _hitHandles = hitHandles ?? new WeakHandleRegistry(NativeWeakRefOps.CreateRuntimeDefault(), null);
        }
        private readonly Dictionary<Type, List<MemberInfo>> staticMembers = new Dictionary<Type, List<MemberInfo>>();
        public Func<MemberInfo, bool> IsField = member => member is FieldInfo && !((FieldInfo)member).IsLiteral;
        public StatHost.TryReadMemberFunc TryReadMember;
        public Func<object, object> Project = value => value;
        public Func<object, bool> IsAlive = value => value != null;
        public Func<object, string> NameOf = value => null;
        public Func<object, string> Register;
        public Func<Type, bool> StaticReady;

        private string lastFresh;
        public void Clear()
        {
            foreach (var pair in searches)
                ReleaseHits(pair.Value);
            searches.Clear();
            _hitHandles.Clear();
            lastFresh = null;
        }

        private void ReleaseHits(List<Hit> list)
        {
            if (list == null) return;
            for (int i = 0; i < list.Count; ++i)
                if (list[i] != null && list[i].rootHandle != null) _hitHandles.Release(list[i].rootHandle);
        }

        // 静态根：已加载的游戏程序集里的非泛型、非枚举定义类型（排除系统/引擎/纯第三方库程序集）。
        // 跳过编译器生成的 <PrivateImplementationDetails>：其静态字段是 RVA 常量块，IL2CPP 投影读取会使游戏崩溃（be.788 实测）
        public static IEnumerable<object> StaticRoots()
        {
            foreach (var entry in TypeSearch.GetGameAssemblies())
            {
                if (TypeSearch.IsThirdPartyLibraryAssembly(entry.Name)) continue;
                foreach (var type in entry.Types)
                {
                    if (type == null) continue;
                    bool include = false;
                    try
                    {
                        include = !type.IsInterface && !type.IsEnum && !type.ContainsGenericParameters
                            && !(type.Name ?? "").Contains("PrivateImplementationDetails");
                    }
                    catch { include = false; }
                    if (include) yield return type;
                }
            }
        }

        public IEnumerable<JSONNode> Search(JSONNode args, IEnumerable<object> roots)
        {
            return Search(args, roots, null);
        }

        public IEnumerable<JSONNode> Search(JSONNode args, IEnumerable<object> roots, Func<bool> nearDeadline)
        {
            var text = args["text"].Value ?? "";
            var searchId = args["searchId"].Value;
            long currentEpoch = RuntimeIndex.Shared.SnapshotEpoch;
            List<Hit> previous = null;
            var narrowing = !String.IsNullOrEmpty(searchId) && searches.TryGetValue(searchId, out previous);
            if (!narrowing)
            {
                // 新的首次搜索释放上一次首次搜索（及其缩小链）保存的命中与原生弱句柄，只占一份内存
                if (lastFresh != null)
                {
                    List<Hit> oldHits;
                    if (searches.TryGetValue(lastFresh, out oldHits)) ReleaseHits(oldHits);
                    searches.Remove(lastFresh);
                }
                lastFresh = searchId = Guid.NewGuid().ToString("N");
            }
            var hits = new List<Hit>();
            bool committed = false;
            try
            {
                var rows = new JSONArray();
                var checkDeadline = nearDeadline ?? (() => BridgeProtocol.IsNearActiveDeadline(1000));
                var truncated = false;
                var clock = Stopwatch.StartNew();
                var source = narrowing
                    ? (IEnumerable<object>)previous
                    : SafeRuntimeReader.SafeEnumerate(() => roots, null, "root");
                foreach (var item in source)
                {
                    if (!narrowing && checkDeadline()) { truncated = true; break; }
                    if (narrowing) Recheck((Hit)item, currentEpoch, text, hits, rows); else Scan(item, currentEpoch, text, hits, rows);
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                }
                if (narrowing && previous != null) ReleaseHits(previous);
                searches[searchId] = hits;
                committed = true;
                var result = new JSONObject { ["searchId"] = searchId, ["candidates"] = rows, ["total"] = rows.Count, ["narrowed"] = narrowing };
                if (truncated) result["truncated"] = true;
                yield return result;
            }
            finally
            {
                if (!committed) ReleaseHits(hits);
            }
        }

        private void Scan(object root, long snapshotEpoch, string text, List<Hit> hits, JSONArray rows)
        {
            List<MemberInfo> members;
            var staticRoot = root as Type;
            try
            {
                if (staticRoot != null)
                {
                    if (staticRoot.IsEnum || staticRoot.IsInterface || staticRoot.ContainsGenericParameters) return;
                    if (StaticReady != null && !StaticReady(staticRoot)) return;
                    members = StaticMembers(staticRoot);
                }
                else
                {
                    root = Project(root);
                    if (!IsAlive(root)) return;
                    members = Members(root.GetType());
                }
            }
            catch { return; }
            var visited = new HashSet<object>(ReferenceEqualityComparer.Instance);
            if (staticRoot == null && !root.GetType().IsValueType) visited.Add(root);
            ScanMembers(root, staticRoot != null ? null : root, members, new List<MemberInfo>(3), 0, visited, snapshotEpoch, text, hits, rows);
        }

        private void ScanMembers(object root, object owner, List<MemberInfo> members, List<MemberInfo> path, int depth, HashSet<object> visited, long snapshotEpoch, string text, List<Hit> hits, JSONArray rows)
        {
            for (int i = 0; i < members.Count; ++i)
            {
                var member = members[i];
                path.Add(member);
                try
                {
                    var declared = MemberType(member);
                    if (declared == null) continue;
                    if (Plain(declared)) { Match(root, path, Read(member, owner), declared, snapshotEpoch, text, hits, rows); continue; }
                    if (depth >= 2 || !Nested(declared)) continue;
                    var child = Project(Read(member, owner));
                    if (!IsAlive(child) || !Nested(child.GetType())) continue;
                    if (!child.GetType().IsValueType && !visited.Add(child)) continue;
                    ScanMembers(root, child, Members(child.GetType()), path, depth + 1, visited, snapshotEpoch, text, hits, rows);
                }
                catch { }
                finally { path.RemoveAt(path.Count - 1); }
            }
        }

        private void Recheck(Hit hit, long currentEpoch, string text, List<Hit> hits, JSONArray rows)
        {
            try
            {
                if (hit == null || hit.snapshotEpoch != currentEpoch) return;
                object root;
                if (!_hitHandles.TryResolve(hit.rootHandle, out root, requireCurrentEpoch: false, checkMonoAlive: false) || root == null) return;
                if (!IsAlive(root)) return;
                var current = root is Type ? null : root;
                object value = null;
                for (int i = 0; i < hit.path.Length; ++i)
                {
                    value = Read(hit.path[i], current);
                    if (i < hit.path.Length - 1)
                    {
                        value = Project(value);
                        if (!IsAlive(value)) return;
                        current = value;
                    }
                }
                var leafType = MemberType(hit.path[hit.path.Length - 1]);
                if (leafType == null) return;
                Match(root, hit.path, value, leafType, currentEpoch, text, hits, rows);
            }
            catch { }
        }

        private void Match(object root, IList<MemberInfo> path, object value, Type declaredType, long snapshotEpoch, string text, List<Hit> hits, JSONArray rows)
        {
            if (value == null) return;
            object unwrapped;
            Type unwrappedType;
            bool hasNullable;
            if (NullableValue.TryUnwrap(value, declaredType, out unwrapped, out unwrappedType, out hasNullable))
            {
                if (!hasNullable || unwrapped == null) return;
                value = unwrapped;
            }
            if (Convert.ToString(value, CultureInfo.InvariantCulture) != text) return;
            var type = root as Type ?? root.GetType();
            var pathArray = new MemberInfo[path.Count];
            var member = new JSONArray();
            for (int i = 0; i < path.Count; ++i) { pathArray[i] = path[i]; member.Add(path[i].Name); }
            var row = new JSONObject { ["objectId"] = Register(root), ["type"] = type.AssemblyQualifiedName,
                ["name"] = NameOf(root) ?? type.Name, ["member"] = member, ["value"] = text };
            if (root is Type) row["source"] = "static-type";
            hits.Add(new Hit
            {
                rootHandle = _hitHandles.Track(root, checkUnityAlive: !(root is Type)),
                snapshotEpoch = snapshotEpoch,
                path = pathArray
            });
            rows.Add(row);
        }

        // 实例字段：沿基类链收集，遇到引擎/系统基类（MonoBehaviour 等）即停；按类型缓存
        private List<MemberInfo> Members(Type type)
        {
            List<MemberInfo> members;
            if (instanceMembers.TryGetValue(type, out members)) return members;
            members = new List<MemberInfo>();
            for (var current = type; current != null && GameType(current); )
            {
                var declaredRes = SafeRuntimeReader.TryGetMembers(current, BindingFlags.Instance | Declared, null);
                if (declaredRes.Ok)
                {
                    foreach (var m in declaredRes.Value)
                    {
                        try
                        {
                            if (TryReadMember == null && !(m is FieldInfo)) continue;
                            if (IsField(m)) members.Add(m);
                        }
                        catch { }
                    }
                }
                var baseRes = SafeRuntimeReader.TryGetBaseType(current, null);
                if (!baseRes.Ok) break;
                current = baseRes.Value;
            }
            return instanceMembers[type] = members;
        }

        // 静态字段：按类型缓存，避免每次扫描重复反射 4,000+ 类型与数万 NativeFieldInfoPtr_*
        private List<MemberInfo> StaticMembers(Type type)
        {
            List<MemberInfo> members;
            if (staticMembers.TryGetValue(type, out members)) return members;
            members = new List<MemberInfo>();
            var declaredRes = SafeRuntimeReader.TryGetMembers(type, BindingFlags.Static | Declared, null);
            if (declaredRes.Ok)
            {
                foreach (var m in declaredRes.Value)
                {
                    try { if (IsField(m)) members.Add(m); }
                    catch { }
                }
            }
            return staticMembers[type] = members;
        }

        private static Type MemberType(MemberInfo member)
        {
            var res = SafeRuntimeReader.TryGetMemberType(member, null);
            return res.Ok ? res.Value : null;
        }

        // T1 Fields-Only: reads FieldInfo.GetValue directly; IL2CPP FieldBacked properties go strictly via TryReadMember -> SafeNativeMemory.
        private object Read(MemberInfo member, object owner)
        {
            var field = member as FieldInfo;
            if (field != null) return field.GetValue(owner);
            object nativeVal;
            if (TryReadMember != null && TryReadMember(owner ?? member.DeclaringType, member, out nativeVal))
                return nativeVal;
            return null;
        }

        private static bool Plain(Type type)
        {
            if (type == null) return false;
            var underlying = NullableValue.UnderlyingType(type);
            if (underlying != null) type = underlying;
            return NullableValue.IsPlainScalar(type);
        }

        // 只下钻到普通游戏对象/结构体：不进集合、不进 UnityEngine.Object（它们本身就是根）、不进系统/引擎/第三方库类型
        private static bool Nested(Type type)
        {
            if (Plain(type) || !GameType(type)) return false;
            var isEnumRes = SafeRuntimeReader.TryIsAssignableFrom(typeof(IEnumerable), type, null);
            if (!isEnumRes.Ok || isEnumRes.Value) return false;
            for (var current = type; current != null; )
            {
                try { if (current.FullName == "UnityEngine.Object") return false; }
                catch { return false; }
                var baseRes = SafeRuntimeReader.TryGetBaseType(current, null);
                if (!baseRes.Ok) return false;
                current = baseRes.Value;
            }
            return true;
        }

        private static bool GameType(Type type)
        {
            if (type == null) return false;
            string name;
            try { name = type.FullName ?? ""; }
            catch { return false; }
            if (name.Length == 0) return false;
            if (name.StartsWith("System.", StringComparison.Ordinal)
                || name.StartsWith("Microsoft.", StringComparison.Ordinal)
                || name.StartsWith("Il2CppSystem.", StringComparison.Ordinal)
                || name.StartsWith("UnityEngine.", StringComparison.Ordinal)
                || name.StartsWith("Unity.", StringComparison.Ordinal)
                || name.StartsWith("TMPro.", StringComparison.Ordinal)
                || name.StartsWith("Il2CppInterop.", StringComparison.Ordinal)
                || name.StartsWith("BepInEx.", StringComparison.Ordinal)
                || name.StartsWith("SimpleJSON.", StringComparison.Ordinal)
                || name.StartsWith("UnityTools.", StringComparison.Ordinal)
                || name.StartsWith("Live2D.Cubism.", StringComparison.Ordinal)
                || name.StartsWith("UniRx.", StringComparison.Ordinal)
                || name.StartsWith("Sirenix.", StringComparison.Ordinal)
                || name.StartsWith("Cysharp.", StringComparison.Ordinal))
                return false;
            var asmRes = SafeRuntimeReader.TryGetAssemblyName(type, null);
            return asmRes.Ok && !TypeSearch.ExcludedFromValueScan(asmRes.Value);
        }
    }
}
