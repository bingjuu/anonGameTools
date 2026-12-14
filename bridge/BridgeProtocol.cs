using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Threading;
using SimpleJSON;

namespace UnityTools
{
    // 只读类型/成员元数据检索：不加载程序集、不实例化、不执行 getter，只扫描已加载程序集。
    public static class TypeSearch
    {
        internal sealed class CachedAssembly
        {
            public string Name;
            public Type[] Types;
        }

        private const BindingFlags Flags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.Static | BindingFlags.DeclaredOnly;
        public const int PageSize = 20;   // 与 find 分页一致；inspect 的 children 也按此分页
        internal static long FrameBudgetMsOverride = -1;
        private static readonly object AssemblyCacheGate = new object();
        private static int CachedAssemblyCount = -1;
        private static List<CachedAssembly> CachedGameAssemblies;

        private static readonly string[] CoreExcludedPrefixes =
        {
            "System", "mscorlib", "netstandard", "Mono", "Unity", "UnityEditor",
            "BepInEx", "XUnity", "Harmony", "0Harmony", "Il2CppInterop", "Il2Cpp",
            "SimpleJson", "UnityTools"
        };

        // 纯渲染/序列化/补间/音频/异步第三方库程序集：不含玩家游戏状态（保留 Naninovel/Utage/Fungus/Yarn/PlayMaker/TkCommon 等游戏框架）
        private static readonly string[] ThirdPartyLibraryPrefixes =
        {
            "MessagePack", "UniTask", "DOTween", "DG.Tweening", "Live2D", "ShapesRuntime", "ChocDino",
            "Newtonsoft", "Cysharp", "Spine", "MemoryPack", "ZString", "VContainer", "FMOD",
            "CriWare", "LitJson", "Google.Protobuf", "FlatBuffers", "Sirenix", "OdinSerializer"
        };

        internal static List<CachedAssembly> GetGameAssemblies()
        {
            var assemblies = AppDomain.CurrentDomain.GetAssemblies();
            lock (AssemblyCacheGate)
            {
                if (CachedGameAssemblies != null && CachedAssemblyCount == assemblies.Length)
                    return CachedGameAssemblies;
                var list = new List<CachedAssembly>();
                foreach (var assembly in assemblies)
                {
                    var assemblyName = assembly.GetName().Name ?? "";
                    if (Excluded(assemblyName)) continue;
                    Type[] types;
                    try { types = assembly.GetTypes(); }
                    catch (ReflectionTypeLoadException error)
                    {
                        types = error.Types != null ? error.Types.Where(t => t != null).ToArray() : new Type[0];
                    }
                    catch { continue; }
                    list.Add(new CachedAssembly { Name = assemblyName, Types = types });
                }
                CachedAssemblyCount = assemblies.Length;
                CachedGameAssemblies = list;
                return list;
            }
        }

        public static JSONNode Search(JSONNode args)
        {
            JSONNode last = null;
            foreach (var frame in SearchFrames(args, -1))
                if (frame != null) last = frame;
            return last;
        }

        public static IEnumerable<JSONNode> SearchFrames(JSONNode args)
        {
            return SearchFrames(args, FrameBudgetMsOverride >= 0 ? FrameBudgetMsOverride : 4);
        }

        internal static IEnumerable<JSONNode> SearchFrames(JSONNode args, long frameBudgetMs)
        {
            if (args == null || !args.IsObject) throw new InvalidOperationException("arguments-must-be-object");
            var query = (args["query"].Value ?? "").Trim();
            if (query.Length == 0) throw new InvalidOperationException("query-required");
            var offset = Math.Max(0, args["offset"].AsInt);
            var needle = query.ToLowerInvariant();
            var types = new JSONArray();
            var total = 0;
            var included = 0;
            var clock = frameBudgetMs >= 0 ? Stopwatch.StartNew() : null;
            int checkedInSlice = 0;
            foreach (var entry in GetGameAssemblies())
            {
                var assemblyName = entry.Name;
                foreach (var type in entry.Types)
                {
                    if (frameBudgetMs >= 0 && checkedInSlice > 0 && clock.ElapsedMilliseconds >= frameBudgetMs)
                    {
                        yield return null;
                        clock = Stopwatch.StartNew();
                        checkedInSlice = 0;
                    }
                    ++checkedInSlice;
                    if (type == null || type.IsInterface || type.IsPointer || type.IsByRef) continue;
                    var fullName = type.FullName ?? "";
                    if (fullName.Length == 0) continue;
                    JSONArray members, methods;
                    MatchingMembersAndMethods(type, needle, out members, out methods);
                    if (members.Count == 0 && methods.Count == 0 && !fullName.ToLowerInvariant().Contains(needle)) continue;
                    ++total;
                    if (total <= offset || included >= PageSize) continue;
                    ++included;
                    var row = new JSONObject();
                    row["fullName"] = fullName;
                    row["assembly"] = assemblyName;
                    row["members"] = members;
                    row["methods"] = methods;
                    row["hints"] = Hints(type);
                    types.Add(row);
                }
            }
            var result = new JSONObject();
            result["types"] = types;
            result["total"] = total;
            result["offset"] = offset;
            result["pageSize"] = PageSize;
            yield return result;
        }

        internal static bool IsHierarchyStop(Type type)
        {
            if (type == null || type == typeof(object)) return true;
            var fullName = type.FullName ?? "";
            return fullName == "UnityEngine.Object"
                || fullName == "Il2CppSystem.Object"
                || fullName == "Il2CppInterop.Runtime.InteropTypes.Il2CppObjectBase";
        }

        // 沿基类链收集成员（DeclaredOnly，包含基类 private），字段/属性按名以派生类优先去重，方法按基定义去重；
        // 遇到 System.Object / UnityEngine.Object / Il2Cpp 基类即停。供 inspect_object 及后续扫描器复用。
        public static List<MemberInfo> CollectHierarchyMembers(Type type, bool staticOnly = false)
        {
            var result = new List<MemberInfo>();
            if (type == null) return result;
            var seenMembers = new HashSet<string>(StringComparer.Ordinal);
            var seenMethods = new HashSet<MethodInfo>();
            var flags = (staticOnly ? BindingFlags.Static : BindingFlags.Instance | BindingFlags.Static)
                | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
            for (var current = type; current != null && !IsHierarchyStop(current); current = current.BaseType)
            {
                MemberInfo[] declared;
                try { declared = current.GetMembers(flags); }
                catch { break; }
                foreach (var member in declared)
                {
                    var field = member as FieldInfo;
                    var property = member as PropertyInfo;
                    if (field != null)
                    {
                        if (seenMembers.Add(field.Name)) result.Add(field);
                    }
                    else if (property != null)
                    {
                        if (property.GetIndexParameters().Length == 0 && seenMembers.Add(property.Name)) result.Add(property);
                    }
                    else
                    {
                        var method = member as MethodInfo;
                        if (method != null)
                        {
                            MethodInfo baseDef;
                            try { baseDef = method.GetBaseDefinition(); } catch { baseDef = method; }
                            if (seenMethods.Add(baseDef)) result.Add(method);
                        }
                    }
                }
            }
            return result;
        }

        // 静态入口提示：沿 BaseType (DeclaredOnly) 扫描静态字段/属性（含基类 private static 单例，如 Singleton<T>._instance）类型等于本类型 → "singleton:<名>"；
        // 本类型自己声明了非 const 静态字段或静态属性（IL2CPP 投影把静态字段变成属性）→ "static-members"。只看元数据，不调用 getter。
        public static JSONArray Hints(Type type)
        {
            var hints = new JSONArray();
            var staticMembers = false;
            var seenSingletons = new HashSet<string>(StringComparer.Ordinal);
            const BindingFlags staticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static | BindingFlags.DeclaredOnly;
            for (var current = type; current != null && !IsHierarchyStop(current); current = current.BaseType)
            {
                MemberInfo[] members;
                try { members = current.GetMembers(staticFlags); }
                catch { break; }
                foreach (var member in members)
                {
                    var field = member as FieldInfo;
                    var property = member as PropertyInfo;
                    var name = member.Name ?? "";
                    if (field == null && property == null || name.IndexOf('<') >= 0 || name.StartsWith("Native", StringComparison.Ordinal) && name.Contains("Ptr")) continue;
                    if (property != null && property.GetIndexParameters().Length > 0) continue;
                    var memberType = field != null ? field.FieldType : property.PropertyType;
                    if (memberType == type && (field == null || !field.IsLiteral) && seenSingletons.Add(name)) hints.Add("singleton:" + name);
                    if (current == type && (field == null || !field.IsLiteral)) staticMembers = true;
                }
            }
            if (staticMembers) hints.Add("static-members");
            return hints;
        }

        internal static bool Excluded(string name)
        {
            if (String.IsNullOrEmpty(name)) return true;
            for (int i = 0; i < CoreExcludedPrefixes.Length; ++i)
                if (name.StartsWith(CoreExcludedPrefixes[i], StringComparison.Ordinal)) return true;
            return false;
        }

        internal static bool IsThirdPartyLibraryAssembly(string name)
        {
            if (String.IsNullOrEmpty(name)) return false;
            if (String.Equals(name, "R3", StringComparison.OrdinalIgnoreCase)
                || name.StartsWith("R3.", StringComparison.OrdinalIgnoreCase))
                return true;
            for (int i = 0; i < ThirdPartyLibraryPrefixes.Length; ++i)
                if (name.StartsWith(ThirdPartyLibraryPrefixes[i], StringComparison.OrdinalIgnoreCase)) return true;
            return false;
        }

        internal static bool ExcludedFromValueScan(string name)
        {
            return Excluded(name) || IsThirdPartyLibraryAssembly(name);
        }

        private static void MatchingMembersAndMethods(Type type, string needle, out JSONArray members, out JSONArray methods)
        {
            members = new JSONArray();
            methods = new JSONArray();
            MemberInfo[] declared;
            try { declared = type.GetMembers(Flags); } catch { return; }
            HashSet<string> seenMethods = null;
            foreach (var member in declared)
            {
                var name = member.Name ?? "";
                var field = member as FieldInfo;
                var property = member as PropertyInfo;
                if (field != null || (property != null && property.GetIndexParameters().Length == 0))
                {
                    if (members.Count < 12 && name.ToLowerInvariant().Contains(needle))
                        members.Add(name);
                }
                else
                {
                    var method = member as MethodInfo;
                    if (method != null && !method.IsSpecialName && methods.Count < 8
                        && name.IndexOf('<') < 0 && name.ToLowerInvariant().Contains(needle))
                    {
                        if (seenMethods == null) seenMethods = new HashSet<string>(StringComparer.Ordinal);
                        if (seenMethods.Add(name)) methods.Add(name);
                    }
                }
                if (members.Count >= 12 && methods.Count >= 8) return;
            }
        }
    }

    // 数值搜索（Ruling 29）：只读根对象的基元/字符串/枚举/decimal/Nullable 字段，以及字段所指游戏对象的同类字段（最深两层，带环保护），不调用 getter。
    // 带已知 searchId 只复查那次的命中；每满 4 ms 让出一帧（Task 25 帧预算）。两个运行时共用：IL2CPP 用 IsField 只认字段投影属性。
    public sealed class ValueSearch
    {
        private sealed class Hit { public object root; public MemberInfo[] path; }
        private sealed class ReferenceEqualityComparer : IEqualityComparer<object>
        {
            public static readonly ReferenceEqualityComparer Instance = new ReferenceEqualityComparer();
            public new bool Equals(object x, object y) { return ReferenceEquals(x, y); }
            public int GetHashCode(object obj) { return obj == null ? 0 : RuntimeHelpers.GetHashCode(obj); }
        }
        private const BindingFlags Declared = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
        private readonly Dictionary<string, List<Hit>> searches = new Dictionary<string, List<Hit>>();
        private readonly Dictionary<Type, List<MemberInfo>> instanceMembers = new Dictionary<Type, List<MemberInfo>>();
        private readonly Dictionary<Type, List<MemberInfo>> staticMembers = new Dictionary<Type, List<MemberInfo>>();
        public Func<MemberInfo, bool> IsField = member => member is FieldInfo && !((FieldInfo)member).IsLiteral;
        public Func<object, object> Project = value => value;
        public Func<object, bool> IsAlive = value => value != null;
        public Func<object, string> NameOf = value => null;
        public Func<object, string> Register;
        public Func<Type, bool> StaticReady;

        private string lastFresh;
        public void Clear() { searches.Clear(); lastFresh = null; }

        // 静态根：已加载的游戏程序集里的非泛型、非枚举定义类型（排除系统/引擎/纯第三方库程序集）。
        // 跳过编译器生成的 <PrivateImplementationDetails>：其静态字段是 RVA 常量块，IL2CPP 投影读取会使游戏崩溃（be.788 实测）
        public static IEnumerable<object> StaticRoots()
        {
            foreach (var entry in TypeSearch.GetGameAssemblies())
            {
                if (TypeSearch.IsThirdPartyLibraryAssembly(entry.Name)) continue;
                foreach (var type in entry.Types)
                    if (type != null && !type.IsInterface && !type.IsEnum && !type.ContainsGenericParameters && !type.Name.Contains("PrivateImplementationDetails"))
                        yield return type;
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
            List<Hit> previous = null;
            var narrowing = !String.IsNullOrEmpty(searchId) && searches.TryGetValue(searchId, out previous);
            if (!narrowing)
            {
                // 新的首次搜索释放上一次首次搜索（及其缩小链）保存的命中，只占一份内存
                if (lastFresh != null) searches.Remove(lastFresh);
                lastFresh = searchId = Guid.NewGuid().ToString("N");
            }
            var hits = new List<Hit>();
            var rows = new JSONArray();
            var checkDeadline = nearDeadline ?? (() => BridgeProtocol.IsNearActiveDeadline(1000));
            var truncated = false;
            var clock = Stopwatch.StartNew();
            foreach (var item in narrowing ? (IEnumerable<object>)previous : roots)
            {
                if (!narrowing && checkDeadline()) { truncated = true; break; }
                if (narrowing) Recheck((Hit)item, text, hits, rows); else Scan(item, text, hits, rows);
                if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
            }
            searches[searchId] = hits;
            var result = new JSONObject { ["searchId"] = searchId, ["candidates"] = rows, ["total"] = rows.Count, ["narrowed"] = narrowing };
            if (truncated) result["truncated"] = true;
            yield return result;
        }

        private void Scan(object root, string text, List<Hit> hits, JSONArray rows)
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
            ScanMembers(root, staticRoot != null ? null : root, members, new List<MemberInfo>(3), 0, visited, text, hits, rows);
        }

        private void ScanMembers(object root, object owner, List<MemberInfo> members, List<MemberInfo> path, int depth, HashSet<object> visited, string text, List<Hit> hits, JSONArray rows)
        {
            for (int i = 0; i < members.Count; ++i)
            {
                var member = members[i];
                path.Add(member);
                try
                {
                    var declared = MemberType(member);
                    if (Plain(declared)) { Match(root, path, Read(member, owner), declared, text, hits, rows); continue; }
                    if (depth >= 2 || !Nested(declared)) continue;
                    var child = Project(Read(member, owner));
                    if (!IsAlive(child) || !Nested(child.GetType())) continue;
                    if (!child.GetType().IsValueType && !visited.Add(child)) continue;
                    ScanMembers(root, child, Members(child.GetType()), path, depth + 1, visited, text, hits, rows);
                }
                catch { }
                finally { path.RemoveAt(path.Count - 1); }
            }
        }

        private void Recheck(Hit hit, string text, List<Hit> hits, JSONArray rows)
        {
            try
            {
                if (!IsAlive(hit.root)) return;
                var current = hit.root is Type ? null : hit.root;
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
                Match(hit.root, hit.path, value, MemberType(hit.path[hit.path.Length - 1]), text, hits, rows);
            }
            catch { }
        }

        private void Match(object root, IList<MemberInfo> path, object value, Type declaredType, string text, List<Hit> hits, JSONArray rows)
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
            hits.Add(new Hit { root = root, path = pathArray });
            rows.Add(row);
        }

        // 实例字段：沿基类链收集，遇到引擎/系统基类（MonoBehaviour 等）即停；按类型缓存
        private List<MemberInfo> Members(Type type)
        {
            List<MemberInfo> members;
            if (instanceMembers.TryGetValue(type, out members)) return members;
            members = new List<MemberInfo>();
            for (var current = type; current != null && GameType(current); current = current.BaseType)
                members.AddRange(current.GetMembers(BindingFlags.Instance | Declared).Where(IsField));
            return instanceMembers[type] = members;
        }

        // 静态字段：按类型缓存，避免每次扫描重复反射 4,000+ 类型与数万 NativeFieldInfoPtr_*
        private List<MemberInfo> StaticMembers(Type type)
        {
            List<MemberInfo> members;
            if (staticMembers.TryGetValue(type, out members)) return members;
            members = type.GetMembers(BindingFlags.Static | Declared).Where(IsField).ToList();
            return staticMembers[type] = members;
        }

        private static Type MemberType(MemberInfo member) { return member is FieldInfo ? ((FieldInfo)member).FieldType : ((PropertyInfo)member).PropertyType; }
        private static object Read(MemberInfo member, object owner) { return member is FieldInfo ? ((FieldInfo)member).GetValue(owner) : ((PropertyInfo)member).GetValue(owner, null); }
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
            if (Plain(type) || !GameType(type) || typeof(IEnumerable).IsAssignableFrom(type)) return false;
            for (var current = type; current != null; current = current.BaseType)
                if (current.FullName == "UnityEngine.Object") return false;
            return true;
        }

        private static bool GameType(Type type)
        {
            if (type == null) return false;
            var name = type.FullName ?? "";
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
                || name.StartsWith("UnityTools.", StringComparison.Ordinal))
                return false;
            var asmName = type.Assembly != null ? (type.Assembly.GetName().Name ?? "") : "";
            return !TypeSearch.ExcludedFromValueScan(asmName);
        }
    }

    public sealed class BridgeProtocol
    {
        private sealed class RequestRecord
        {
            public string fingerprint;
            public long deadline;
            public string state = "queued";
            public string response;
            public string outcome;
            public bool executing;
        }

        private readonly object gate = new object();
        private readonly string sessionId;
        private readonly string token;
        private readonly int pid;
        private readonly string runtime;
        private readonly Action<Action> enqueue;
        private readonly Func<string, JSONNode, JSONNode> route;
        private const int MaxAcknowledgedFingerprints = 4096;
        private readonly Dictionary<string, RequestRecord> requests = new Dictionary<string, RequestRecord>();
        private readonly Dictionary<string, string> acknowledgedFingerprints = new Dictionary<string, string>();
        private readonly Queue<string> acknowledgedOrder = new Queue<string>();
        private readonly HashSet<string> cancelledBeforeArrival = new HashSet<string>();
        private bool closed;
        private int _pendingFrames;
        public bool HasPendingFrames { get { return Thread.VolatileRead(ref _pendingFrames) > 0; } }
        public Func<string, JSONNode, IEnumerable<JSONNode>> FrameRoute;
        public Action OnSessionClosed;

        public BridgeProtocol(string sessionId, string token, int pid, string runtime,
                              Action<Action> enqueue, Func<string, JSONNode, JSONNode> route)
        {
            this.sessionId = sessionId ?? "";
            this.token = token ?? "";
            this.pid = pid;
            this.runtime = runtime ?? "";
            this.enqueue = enqueue ?? throw new ArgumentNullException("enqueue");
            this.route = route ?? throw new ArgumentNullException("route");
        }

        private static long Now { get { return (long)(DateTime.UtcNow - new DateTime(1970, 1, 1)).TotalMilliseconds; } }

        [ThreadStatic]
        internal static long ActiveDeadlineMs;

        internal static bool IsNearActiveDeadline(long marginMs = 1000)
        {
            var deadline = ActiveDeadlineMs;
            return deadline > 0 && Now >= deadline - marginMs;
        }

        public static bool ConstantTimeEquals(string a, string b)
        {
            if (a == null || b == null) return a == null && b == null;
            var lenA = a.Length;
            var lenB = b.Length;
            var maxLen = lenA > lenB ? lenA : lenB;
            int diff = lenA ^ lenB;
            for (var i = 0; i < maxLen; ++i)
            {
                var ca = i < lenA ? (int)a[i] : 0;
                var cb = i < lenB ? (int)b[i] : 0;
                diff |= ca ^ cb;
            }
            return diff == 0;
        }

        public string Handle(string method, string path, string body, IDictionary<string, string> headers)
        {
            var requestId = Header(headers, "X-UnityTools-Request");
            if (String.IsNullOrEmpty(sessionId) || String.IsNullOrEmpty(token) || String.IsNullOrEmpty(requestId)
                || !ConstantTimeEquals(Header(headers, "X-UnityTools-Session"), sessionId)
                || !ConstantTimeEquals(Header(headers, "X-UnityTools-Token"), token))
                return Envelope(requestId, "not-executed", null, "unauthorized");

            var control = path == "/requests/cancel" || path == "/requests/status" || path == "/requests/ack";
            var readOnly = path == "/capabilities" || path == "/playdata" || path == "/translation/state" || path == "/types/search" || path == "/mosaic/candidates" || path == "/mosaic/inspect" || path == "/world/inspect" || path == "/progression/inspect" || path == "/time/scale" || path == "/hooks";
            if ((control && method != "POST") || (!control && method != "POST" && !(readOnly && method == "GET")))
                return Envelope(requestId, "not-executed", null, "method-not-allowed");
            long deadline;
            if (!Int64.TryParse(Header(headers, "X-UnityTools-Deadline"), out deadline)) deadline = Now + 15000;
            var fingerprint = method + "\n" + path + "\n" + body;
            RequestRecord record;
            bool dispatch = false;
            lock (gate)
            {
                if (closed) return Envelope(requestId, "not-executed", null, "bridge-closed");
                if (path == "/requests/status") return Status(body, requestId);
                if (path == "/requests/ack") return Acknowledge(body, requestId);
                if (requests.TryGetValue(requestId, out record))
                {
                    if (record.fingerprint != fingerprint) return Envelope(requestId, "not-executed", null, "request-id-conflict");
                }
                else if (acknowledgedFingerprints.TryGetValue(requestId, out var acknowledged))
                {
                    if (acknowledged != fingerprint) return Envelope(requestId, "not-executed", null, "request-id-conflict");
                    return Envelope(requestId, "completed", null, "result-acknowledged");
                }
                else
                {
                    record = new RequestRecord { fingerprint = fingerprint, deadline = deadline };
                    requests.Add(requestId, record);
                    if (path == "/requests/cancel")
                        record.response = Cancel(body, requestId);
                    else if (cancelledBeforeArrival.Remove(requestId))
                        Finish(record, Envelope(requestId, "cancelled", null, "cancelled"), "cancelled");
                    else if (deadline <= Now)
                        Finish(record, Envelope(requestId, "not-executed", null, "deadline-expired"), "not-executed");
                    else dispatch = true;
                }
            }
            if (dispatch)
            {
                try { enqueue(() => Execute(requestId, path, body)); }
                catch (Exception error)
                {
                    lock (gate)
                    {
                        if (!record.executing && record.response == null)
                            Finish(record, Envelope(requestId, "not-executed", null, error.Message), "not-executed");
                    }
                }
            }
            lock (gate)
            {
                while (record.response == null)
                {
                    var remaining = record.deadline - Now;
                    if (remaining <= 0)
                    {
                        var state = record.executing ? "unknown" : "not-executed";
                        Finish(record, Envelope(requestId, state, null, "deadline-expired"), state);
                        break;
                    }
                    Monitor.Wait(gate, (int)Math.Min(remaining, Int32.MaxValue));
                }
                return record.response;
            }
        }

        private void Execute(string requestId, string path, string body)
        {
            RequestRecord record;
            lock (gate)
            {
                if (!requests.TryGetValue(requestId, out record) || record.response != null) return;
                if (closed || Now >= record.deadline)
                {
                    var earlyState = closed ? "cancelled" : "not-executed";
                    Finish(record, Envelope(requestId, earlyState, null, closed ? "bridge-closed" : "deadline-expired"), earlyState);
                    return;
                }
                record.executing = true;
                record.state = "executing";
            }
            string response;
            string state;
            JSONNode args;
            try
            {
                args = String.IsNullOrEmpty(body) ? new JSONObject() : JSON.Parse(body);
                if (args == null || !args.IsObject) throw new FormatException("arguments-must-be-object");
            }
            catch (Exception error)
            {
                response = Envelope(requestId, "not-executed", null, error.Message);
                lock (gate) { record.executing = false; record.outcome = response; if (record.response == null) Finish(record, response, "not-executed"); }
                return;
            }
            if (FrameRoute != null && (path == "/objects/find" || path == "/objects/inspect" || path == "/types/search" || path == "/mosaic/candidates" || path == "/mosaic/inspect" || path == "/values/search" || path == "/stats/find" || path == "/world/inspect" || path == "/progression/inspect"))
            {
                Interlocked.Increment(ref _pendingFrames);
                try { ContinueFrames(requestId, record, FrameRoute(path, args).GetEnumerator(), null); }
                catch (Exception error) { Interlocked.Decrement(ref _pendingFrames); CompleteFrames(requestId, record, null, error); }
                return;
            }
            try
            {
                var result = route(path, args);
                state = result == null || String.IsNullOrEmpty(result["state"].Value) ? "completed" : result["state"].Value;
                response = Envelope(requestId, state, result, null);
            }
            catch (Exception error)
            {
                // A route may already have entered a game setter/method. Only the
                // object accessor can prove a failure occurred before its side effect.
                state = "executed-unverified";
                response = Envelope(requestId, state, null, (error.InnerException ?? error).Message);
            }
            lock (gate)
            {
                record.executing = false;
                record.outcome = response;
                if (record.response == null) Finish(record, response, state);
                Monitor.PulseAll(gate);
            }
        }

        private void ContinueFrames(string id, RequestRecord record, IEnumerator<JSONNode> iterator, JSONNode snapshot)
        {
            bool cancelled = false;
            lock (gate)
            {
                if (record.response != null || closed || Now >= record.deadline)
                {
                    record.executing = false;
                    if (record.response == null) Finish(record, Envelope(id, "cancelled", null, "discovery-cancelled"), "cancelled");
                    cancelled = true;
                }
            }
            if (cancelled)
            {
                Interlocked.Decrement(ref _pendingFrames);
                DisposeQuietly(iterator);
                return;
            }
            bool done = false;
            Exception failure = null;
            var previousDeadline = ActiveDeadlineMs;
            ActiveDeadlineMs = record.deadline;
            try
            {
                if (!iterator.MoveNext())
                {
                    done = true;
                }
                else
                {
                    if (iterator.Current != null) snapshot = iterator.Current;
                    var nextSnapshot = snapshot;
                    enqueue(() => ContinueFrames(id, record, iterator, nextSnapshot));
                }
            }
            catch (Exception error)
            {
                failure = error;
                done = true;
            }
            finally { ActiveDeadlineMs = previousDeadline; }
            if (done)
            {
                Interlocked.Decrement(ref _pendingFrames);
                DisposeQuietly(iterator);
                CompleteFrames(id, record, failure == null ? (snapshot ?? new JSONObject()) : null, failure);
            }
        }

        private static void DisposeQuietly(IEnumerator<JSONNode> iterator)
        {
            if (iterator == null) return;
            try { iterator.Dispose(); } catch { }
        }

        private void CompleteFrames(string id, RequestRecord record, JSONNode snapshot, Exception error)
        {
            lock (gate)
            {
                record.executing = false;
                var state = error == null ? "completed" : "not-executed";
                var response = Envelope(id, state, snapshot, error == null ? null : (error.InnerException ?? error).Message);
                record.outcome = response;
                if (record.response == null) Finish(record, response, state);
                Monitor.PulseAll(gate);
            }
        }

        private string Cancel(string body, string requestId)
        {
            var id = TargetId(body);
            if (String.IsNullOrEmpty(id)) return Envelope(requestId, "not-executed", null, "request-id-required");
            RequestRecord target;
            if (!requests.TryGetValue(id, out target))
            {
                cancelledBeforeArrival.Add(id);
                return Envelope(requestId, "cancelled", null, "cancelled-before-arrival");
            }
            if (target.response != null) return Envelope(requestId, "completed", JSON.Parse(target.response), null);
            var state = target.executing ? "unknown" : "cancelled";
            Finish(target, Envelope(id, state, null, target.executing ? "cancelled-after-start" : "cancelled"), state);
            return Envelope(requestId, state, null, target.executing ? "cancelled-after-start" : "cancelled");
        }

        private string Status(string body, string requestId)
        {
            RequestRecord target;
            var id = TargetId(body);
            if (String.IsNullOrEmpty(id) || !requests.TryGetValue(id, out target))
                return Envelope(requestId, "not-executed", null, "request-not-found");
            var snapshot = new JSONObject();
            snapshot["requestId"] = id;
            snapshot["state"] = target.state;
            snapshot["executing"] = target.executing;
            if (target.outcome != null) snapshot["outcome"] = JSON.Parse(target.outcome);
            else if (target.response != null) snapshot["outcome"] = JSON.Parse(target.response);
            return Envelope(requestId, "completed", snapshot, null);
        }

        private string Acknowledge(string body, string requestId)
        {
            RequestRecord target;
            var id = TargetId(body);
            if (String.IsNullOrEmpty(id) || !requests.TryGetValue(id, out target))
                return Envelope(requestId, "not-executed", null, "request-not-found");
            if (target.executing || target.response == null) return Envelope(requestId, "not-executed", null, "request-not-finished");
            target.outcome = null;
            if (!acknowledgedFingerprints.ContainsKey(id))
            {
                while (acknowledgedOrder.Count >= MaxAcknowledgedFingerprints)
                {
                    var oldest = acknowledgedOrder.Dequeue();
                    acknowledgedFingerprints.Remove(oldest);
                }
                acknowledgedOrder.Enqueue(id);
            }
            acknowledgedFingerprints[id] = target.fingerprint;
            requests.Remove(id);
            return Envelope(requestId, "completed", new JSONObject(), null);
        }

        public void Close()
        {
            lock (gate)
            {
                closed = true;
                acknowledgedFingerprints.Clear();
                acknowledgedOrder.Clear();
                foreach (var pair in requests)
                {
                    if (pair.Value.response != null) continue;
                    var state = pair.Value.executing ? "unknown" : "cancelled";
                    Finish(pair.Value, Envelope(pair.Key, state, null, "bridge-closed"), state);
                }
                Monitor.PulseAll(gate);
            }
            try { OnSessionClosed?.Invoke(); } catch { }
            try { MethodHooks.ClearAll(); } catch { }   // Ruling 27：会话关闭/游戏退出即撤销全部钩子
            try { LiveDemosaic.ClearUndoHistory(); } catch { }   // 释放会话 Undo 栈，不复原用户已生效的实时去码
        }

        private void Finish(RequestRecord record, string response, string state)
        {
            record.response = response;
            record.state = state;
            Monitor.PulseAll(gate);
        }

        private string Envelope(string requestId, string state, JSONNode result, string error)
        {
            var envelope = new JSONObject();
            envelope["protocolVersion"] = "2";
            envelope["ok"] = String.IsNullOrEmpty(error);
            envelope["sessionId"] = sessionId;
            envelope["pid"] = pid;
            envelope["runtime"] = runtime;
            envelope["requestId"] = requestId ?? "";
            envelope["state"] = state;
            if (!String.IsNullOrEmpty(error)) envelope["error"] = error;
            else envelope["result"] = result ?? new JSONObject();
            return envelope.ToString();
        }

        private static string TargetId(string body)
        {
            try { return JSON.Parse(body ?? "{}")["requestId"].Value; } catch { return null; }
        }

        private static string Header(IDictionary<string, string> headers, string name)
        {
            if (headers == null) return "";
            foreach (var item in headers) if (String.Equals(item.Key, name, StringComparison.OrdinalIgnoreCase)) return item.Value;
            return "";
        }
    }
}
