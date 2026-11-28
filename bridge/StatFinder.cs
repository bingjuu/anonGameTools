using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text;
using SimpleJSON;

namespace UnityTools
{
    // Mono / IL2CPP 双运行时共享适配器：零 UnityEngine / Il2CppInterop 编译期引用，便于双运行时复用与无引擎单元测试。
    public sealed class StatHost
    {
        public Func<object, string> Register;
        public Func<Type, string> RegisterType;
        public Func<object, object> Project = value => value;
        public Func<object, bool> IsAlive = value => value != null;
        public Func<MemberInfo, bool> IsField = member => member is FieldInfo && !((FieldInfo)member).IsLiteral;
        public Func<object, string> NameOf = value => null;
        public Func<IEnumerable<object>> FindMonoBehaviours;
        public Func<IEnumerable<object>> FindScriptableObjects;
        public Func<IEnumerable<Type>> FindStaticTypes;
    }

    // 一步式游戏数值/资源/解锁/隐藏字段定位器（POST /stats/find，4 ms 帧预算协作让出）
    public sealed class StatFinder
    {
        private sealed class ReferenceEqualityComparer : IEqualityComparer<object>
        {
            public static readonly ReferenceEqualityComparer Instance = new ReferenceEqualityComparer();
            public new bool Equals(object x, object y) { return ReferenceEquals(x, y); }
            public int GetHashCode(object obj) { return obj == null ? 0 : RuntimeHelpers.GetHashCode(obj); }
        }

        private enum CategoryKind { Any, Numeric, FlagOrGallery, Inventory }

        private sealed class CategoryPack
        {
            public string Name;
            public CategoryKind Kind;
            public HashSet<string> Strong;
            public HashSet<string> Secondary;
        }

        private sealed class QuerySpec
        {
            public CategoryPack Category;
            public HashSet<string> QueryTokens;
            public string RawQuery;
            public bool HasKeywords;
            public bool HasCurrentValue;
            public string CurrentValueText;
            public bool HasCurrentNumber;
            public double CurrentNumber;
            public decimal CurrentDecimal;
            public bool HasCurrentDecimal;
            public bool CurrentValueHasFraction;
            public bool HasCurrentBool;
            public bool CurrentBool;
            public bool ExplicitlyMentionsNoiseWord;
            public int Limit;
            public int MaxDepth;
        }

        private sealed class PathStep
        {
            public MemberInfo Member;
            public bool IsKey;
            public bool IsIndex;
            public object DictKey;
            public string KeyText;
            public int Index;

            public static PathStep ForMember(MemberInfo m) { return new PathStep { Member = m }; }
            public static PathStep ForKey(object key, string text) { return new PathStep { IsKey = true, DictKey = key, KeyText = text }; }
            public static PathStep ForIndex(int index) { return new PathStep { IsIndex = true, Index = index }; }

            public string MatchName
            {
                get
                {
                    if (Member != null) return Member.Name ?? "";
                    if (IsKey) return KeyText ?? "";
                    return "";
                }
            }

            public JSONNode ToJson()
            {
                if (Member != null) return new JSONString(Member.Name ?? "");
                if (IsKey) return new JSONObject { ["key"] = KeyText ?? "" };
                return new JSONObject { ["index"] = Index };
            }
        }

        private sealed class HitRecord
        {
            public object Root;
            public string Source;
            public List<PathStep> Path;
            public object SiblingOwner;
            public string SiblingExcludeKey;
            public object Value;
            public string ValueText;
            public string ValueTypeName;
            public bool Writable;
            public bool IsObscured;
            public string ObscuredLabel;
            public string UnwrappedLabel;
            public int Score;
            public string Reason;
        }

        private const int MaxCachedSearches = 8;
        private const int MaxDictEntriesPerNode = 128;
        private const int MaxListEntriesPerNode = 32;
        private const int MaxNodesPerRoot = 256;
        private const int MaxSiblings = 8;

        private readonly Dictionary<string, List<HitRecord>> _searches = new Dictionary<string, List<HitRecord>>(StringComparer.Ordinal);
        private readonly Queue<string> _searchOrder = new Queue<string>();
        private readonly Dictionary<Type, List<MemberInfo>> _instanceMemberCache = new Dictionary<Type, List<MemberInfo>>();
        private readonly Dictionary<Type, List<MemberInfo>> _staticMemberCache = new Dictionary<Type, List<MemberInfo>>();

        private static readonly Dictionary<string, CategoryPack> Categories = BuildCategories();
        private static readonly Dictionary<string, string> CategoryAliases = BuildCategoryAliases();
        private static readonly HashSet<string> RuntimeOwnerTokens = Set(
            "player", "runtime", "model", "save", "savedata", "playdata", "gamedata", "user", "userdata",
            "profile", "hero", "character", "chara", "actor", "unit", "party", "wallet", "inventory",
            "bag", "progress", "state", "status", "stats", "manager", "controller", "session", "record", "account");
        private static readonly HashSet<string> UiTypeTokens = Set(
            "view", "panel", "ui", "hud", "canvas", "widget", "window", "dialog", "dialogue", "popup",
            "tooltip", "button", "btn", "text", "label", "tmp", "display", "presenter", "overlay",
            "screen", "menu", "bar", "gauge", "slider", "icon", "sprite", "renderer", "mesh", "audio",
            "sound", "bgm", "se", "sfx", "voice", "effect", "particle", "vfx", "anim", "animator", "camera");
        private static readonly HashSet<string> UiMemberSuffixTokens = Set(
            "text", "txt", "label", "lbl", "str", "string", "format", "fmt", "msg", "message",
            "title", "desc", "description", "caption", "tooltip", "icon", "sprite", "color", "prefab", "audio", "clip", "bgm");
        private static readonly HashSet<string> CostOrConfigMemberTokens = Set(
            "cost", "price", "fee", "rate", "ratio", "need", "needs", "require", "required", "req",
            "min", "minimum", "cap", "reward", "rewards", "drop", "drops", "default", "init", "initial",
            "per", "single", "multi", "tax", "discount", "weight", "chance", "prob", "probability", "consume", "consumption", "spend");
        private static readonly HashSet<string> ConfigOrShopTypeTokens = Set(
            "gacha", "shop", "store", "market", "catalog", "catalogue", "config", "cfg", "setting", "settings",
            "master", "table", "database", "db", "template", "def", "definition", "preset", "recipe",
            "loot", "drop", "reward", "enemy", "monster", "mob", "npc", "boss", "tutorial", "debug", "mock");
        private static readonly HashSet<string> WrapperFieldNames = Set(
            "value", "_value", "m_value", "latestvalue", "currentvalue", "<value>k__backingfield", "val", "_val");
        private static readonly HashSet<string> WrapperTypeHints = Set(
            "reactiveproperty", "intreactiveproperty", "floatreactiveproperty", "boolreactiveproperty",
            "stringreactiveproperty", "longreactiveproperty", "doublereactiveproperty", "readonlyreactiveproperty",
            "bindable", "bindableproperty", "observable", "observableproperty", "statvalue", "livedata",
            "trackedvalue", "clampedfloat", "clampedint", "safefloat", "safeint");

        public void Clear()
        {
            _searches.Clear();
            _searchOrder.Clear();
            _instanceMemberCache.Clear();
            _staticMemberCache.Clear();
        }

        public IEnumerable<JSONNode> FindFrames(JSONNode args, StatHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            if (args != null && !args.IsObject) throw new InvalidOperationException("arguments-must-be-object");

            var previousId = args == null ? "" : (args["previousSearchId"].Value ?? args["searchId"].Value ?? "").Trim();
            var spec = ParseSpec(args, !String.IsNullOrEmpty(previousId));
            var hits = new List<HitRecord>();
            var clock = Stopwatch.StartNew();
            bool narrowed = false;

            if (!String.IsNullOrEmpty(previousId))
            {
                List<HitRecord> previous;
                if (!_searches.TryGetValue(previousId, out previous))
                    throw new InvalidOperationException("search-id-not-found");
                narrowed = true;
                for (int i = 0; i < previous.Count; ++i)
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    RecheckHit(previous[i], spec, host, hits);
                }
            }
            else
            {
                var seenRoots = new HashSet<object>(ReferenceEqualityComparer.Instance);

                // Stage 1: 活体 MonoBehaviour（优先级最高）
                if (host.FindMonoBehaviours != null)
                {
                    foreach (var raw in host.FindMonoBehaviours())
                    {
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        ScanRoot(raw, "component", spec, host, seenRoots, hits);
                    }
                }

                // Stage 2: 加载中的 ScriptableObject
                if (host.FindScriptableObjects != null)
                {
                    foreach (var raw in host.FindScriptableObjects())
                    {
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        ScanRoot(raw, "asset", spec, host, seenRoots, hits);
                    }
                }

                // Stage 3: 命中关键词的游戏静态类（先用纯元数据过滤，严禁触发无关类型的静态构造函数）
                var staticTypes = host.FindStaticTypes != null ? host.FindStaticTypes() : DefaultStaticTypes();
                foreach (var type in staticTypes)
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    if (type == null || !ShouldScanStaticType(type, spec, host)) continue;
                    ScanRoot(type, "static-type", spec, host, seenRoots, hits);
                }
            }

            // 按分数降序，同分优先可写、路径更浅、名字稳定排序
            hits.Sort((a, b) => {
                int cmp = b.Score.CompareTo(a.Score);
                if (cmp != 0) return cmp;
                cmp = b.Writable.CompareTo(a.Writable);
                if (cmp != 0) return cmp;
                cmp = a.Path.Count.CompareTo(b.Path.Count);
                if (cmp != 0) return cmp;
                return StringComparer.Ordinal.Compare(a.ValueTypeName, b.ValueTypeName);
            });

            var searchId = Guid.NewGuid().ToString("N");
            StoreSearch(searchId, hits);

            var candidates = new JSONArray();
            int count = Math.Min(hits.Count, spec.Limit);
            for (int i = 0; i < count; ++i)
            {
                if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                candidates.Add(BuildCandidateRow(hits[i], host));
            }

            var result = new JSONObject();
            result["searchId"] = searchId;
            result["totalMatched"] = hits.Count;
            result["narrowed"] = narrowed;
            result["candidates"] = candidates;
            yield return result;
        }

        private void StoreSearch(string id, List<HitRecord> hits)
        {
            _searches[id] = hits;
            _searchOrder.Enqueue(id);
            while (_searchOrder.Count > MaxCachedSearches)
                _searches.Remove(_searchOrder.Dequeue());
        }

        private static IEnumerable<Type> DefaultStaticTypes()
        {
            foreach (var obj in ValueSearch.StaticRoots())
            {
                var t = obj as Type;
                if (t != null) yield return t;
            }
        }

        private void ScanRoot(object raw, string source, QuerySpec spec, StatHost host, HashSet<object> seenRoots, List<HitRecord> hits)
        {
            object root;
            try
            {
                root = raw is Type ? raw : host.Project(raw);
                if (root == null) return;
                if (!(root is Type) && !host.IsAlive(root)) return;
            }
            catch { return; }

            var rootType = root as Type ?? root.GetType();
            if (rootType.IsEnum || !IsGameType(rootType)) return;
            if (!seenRoots.Add(root)) return;

            var visited = new HashSet<object>(ReferenceEqualityComparer.Instance);
            if (!(root is Type) && !rootType.IsValueType) visited.Add(root);
            int nodeBudget = MaxNodesPerRoot;
            var path = new List<PathStep>(4);
            ScanObject(root, source, root, root is Type, path, 0, true, spec, host, visited, ref nodeBudget, hits);
        }

        private void ScanObject(
            object root,
            string source,
            object current,
            bool isStaticTarget,
            List<PathStep> path,
            int depth,
            bool parentChainWritable,
            QuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<HitRecord> hits)
        {
            if (nodeBudget <= 0 || current == null) return;
            --nodeBudget;

            var currentType = isStaticTarget ? (Type)current : current.GetType();
            if (currentType.IsEnum) return;

            var members = GetFieldMembers(currentType, isStaticTarget, host);
            var instanceOwner = isStaticTarget ? null : current;

            for (int i = 0; i < members.Count && nodeBudget > 0; ++i)
            {
                var member = members[i];
                var memberName = member.Name ?? "";
                if (ShouldSkipMemberName(memberName)) continue;
                if (member.DeclaringType != null && !IsGameType(member.DeclaringType) && !currentType.IsValueType) continue;

                var declaredType = MemberType(member);
                if (declaredType == null || declaredType.IsPointer || declaredType.IsByRef || declaredType == typeof(IntPtr) || declaredType == typeof(UIntPtr)) continue;
                if (typeof(Delegate).IsAssignableFrom(declaredType) || typeof(MemberInfo).IsAssignableFrom(declaredType) || typeof(Assembly).IsAssignableFrom(declaredType)) continue;

                bool memberWritable = IsMemberWritable(member) && parentChainWritable;
                object rawVal;
                try { rawVal = ReadMember(member, instanceOwner); }
                catch { continue; }

                path.Add(PathStep.ForMember(member));
                try
                {
                    InspectValue(root, source, current, memberName, rawVal, declaredType, path, depth + 1, memberWritable, spec, host, visited, ref nodeBudget, hits);
                }
                finally
                {
                    path.RemoveAt(path.Count - 1);
                }
            }
        }

        private void InspectValue(
            object root,
            string source,
            object parentObj,
            string parentExcludeKey,
            object rawVal,
            Type declaredType,
            List<PathStep> path,
            int depth,
            bool leafWritable,
            QuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<HitRecord> hits)
        {
            if (rawVal == null) return;

            // 1. ACTk Obscured* 只读 XOR 解码
            object decoded;
            Type decodedType;
            string obscuredLabel;
            if (TryDecodeObscured(rawVal, out decoded, out decodedType, out obscuredLabel))
            {
                EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, decoded, decodedType,
                    writable: false, isObscured: true, obscuredLabel: obscuredLabel, unwrappedLabel: null, spec: spec, hits: hits);
                return;
            }

            // 2. 标量基元 / 字符串 / decimal / 枚举
            var actualType = rawVal.GetType();
            if (IsPlainScalar(actualType))
            {
                if (actualType.IsEnum && !AllowEnumField(path, spec)) return;
                EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, rawVal, actualType,
                    writable: leafWritable, isObscured: false, obscuredLabel: null, unwrappedLabel: null, spec: spec, hits: hits);
                return;
            }

            // 3. 投影 + 活体检查（防 Unity fake-null）
            object val;
            try
            {
                val = host.Project(rawVal);
                if (val == null || !host.IsAlive(val)) return;
            }
            catch { return; }

            actualType = val.GetType();
            if (IsUnityObjectType(actualType)) return;

            // 4. 包装器解包（ReactiveProperty<T> / Bindable<T> 等）：即便已在 maxDepth，也允许再剥一层叶包装
            MemberInfo innerMember;
            object innerVal;
            string wrapperLabel;
            if (TryUnwrapWrapper(val, host, out innerMember, out innerVal, out wrapperLabel))
            {
                if (innerVal != null)
                {
                    path.Add(PathStep.ForMember(innerMember));
                    try
                    {
                        var innerWritable = IsMemberWritable(innerMember) && (!actualType.IsValueType || leafWritable);
                        object obsDecoded;
                        Type obsType;
                        string obsLabel;
                        if (TryDecodeObscured(innerVal, out obsDecoded, out obsType, out obsLabel))
                        {
                            EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, obsDecoded, obsType,
                                writable: false, isObscured: true, obscuredLabel: obsLabel, unwrappedLabel: wrapperLabel, spec: spec, hits: hits);
                        }
                        else if (IsPlainScalar(innerVal.GetType()))
                        {
                            if (!innerVal.GetType().IsEnum || AllowEnumField(path, spec))
                            {
                                EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, innerVal, innerVal.GetType(),
                                    writable: innerWritable, isObscured: false, obscuredLabel: null, unwrappedLabel: wrapperLabel, spec: spec, hits: hits);
                            }
                        }
                    }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
                return;
            }

            if (depth >= spec.MaxDepth || nodeBudget <= 0) return;

            // 5. 循环引用保护（ReferenceComparer）
            if (!actualType.IsValueType && !visited.Add(val)) return;

            // 6. Dictionary 遍历（System.Collections.IDictionary + IL2CPP 反射字典）
            if (IsDictionary(val, actualType))
            {
                ScanDictionary(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits);
                return;
            }

            // 7. 有界列表/数组遍历（跳过二进制与数学向量数组）
            if (IsTraversableList(val, actualType))
            {
                ScanList(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits);
                return;
            }

            // 8. 普通嵌套游戏对象/结构体
            if (IsGameType(actualType))
            {
                bool chainWritable = !actualType.IsValueType || leafWritable;
                ScanObject(root, source, val, false, path, depth, chainWritable, spec, host, visited, ref nodeBudget, hits);
            }
        }

        private void ScanDictionary(
            object root,
            string source,
            object dictObj,
            List<PathStep> path,
            int depth,
            QuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<HitRecord> hits)
        {
            var idict = dictObj as IDictionary;
            if (idict != null)
            {
                bool writable = !idict.IsReadOnly;
                int seen = 0;
                foreach (DictionaryEntry entry in idict)
                {
                    if (++seen > MaxDictEntriesPerNode || nodeBudget <= 0) break;
                    if (entry.Key == null || entry.Value == null) continue;
                    var keyText = Convert.ToString(entry.Key, CultureInfo.InvariantCulture) ?? "";
                    path.Add(PathStep.ForKey(entry.Key, keyText));
                    try
                    {
                        InspectValue(root, source, dictObj, keyText, entry.Value, entry.Value.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits);
                    }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
                return;
            }

            // IL2CPP 字典回退：Keys + Item 索引器
            try
            {
                var type = dictObj.GetType();
                var keysProp = type.GetProperty("Keys", BindingFlags.Instance | BindingFlags.Public);
                var indexer = FindIndexer(type);
                if (keysProp == null || indexer == null) return;
                var keys = keysProp.GetValue(dictObj, null);
                if (keys == null) return;
                bool writable = indexer.CanWrite;
                int seen = 0;
                foreach (var key in EnumerateDynamic(keys))
                {
                    if (++seen > MaxDictEntriesPerNode || nodeBudget <= 0) break;
                    if (key == null) continue;
                    object val;
                    try { val = indexer.GetValue(dictObj, new[] { key }); }
                    catch { continue; }
                    if (val == null) continue;
                    var keyText = Convert.ToString(key, CultureInfo.InvariantCulture) ?? "";
                    path.Add(PathStep.ForKey(key, keyText));
                    try
                    {
                        InspectValue(root, source, dictObj, keyText, val, val.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits);
                    }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
            }
            catch { }
        }

        private void ScanList(
            object root,
            string source,
            object listObj,
            List<PathStep> path,
            int depth,
            QuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<HitRecord> hits)
        {
            var ilist = listObj as IList;
            if (ilist == null) return;
            bool writable = !ilist.IsReadOnly;
            int count = Math.Min(ilist.Count, MaxListEntriesPerNode);
            for (int i = 0; i < count && nodeBudget > 0; ++i)
            {
                object elem;
                try { elem = ilist[i]; }
                catch { continue; }
                if (elem == null) continue;
                var elemType = elem.GetType();
                // 标量列表只在父路径匹配关键词或按值搜索时检查，避免无意义的纯数字数组噪音
                if (IsPlainScalar(elemType) && !spec.HasCurrentValue && !PathMatchesAnyKeyword(path, spec)) continue;
                path.Add(PathStep.ForIndex(i));
                try
                {
                    InspectValue(root, source, listObj, i.ToString(CultureInfo.InvariantCulture), elem, elemType, path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits);
                }
                finally
                {
                    path.RemoveAt(path.Count - 1);
                }
            }
        }

        private void RecheckHit(HitRecord prev, QuerySpec spec, StatHost host, List<HitRecord> hits)
        {
            try
            {
                var root = prev.Root;
                if (root == null) return;
                if (!(root is Type) && !host.IsAlive(root)) return;

                object current = root;
                object parentObj = root;
                string parentExcludeKey = prev.SiblingExcludeKey;

                for (int i = 0; i < prev.Path.Count; ++i)
                {
                    var step = prev.Path[i];
                    if (i == prev.Path.Count - 1)
                    {
                        parentObj = current;
                        parentExcludeKey = step.MatchName;
                    }
                    current = StepGet(current, step);
                    if (current == null) return;
                    if (i < prev.Path.Count - 1)
                    {
                        current = host.Project(current);
                        if (current == null || !host.IsAlive(current)) return;
                    }
                }

                // 若包装器解包，保留原 SiblingOwner（外层模型对象）
                if (!String.IsNullOrEmpty(prev.UnwrappedLabel) && prev.SiblingOwner != null && host.IsAlive(prev.SiblingOwner))
                {
                    parentObj = prev.SiblingOwner;
                    parentExcludeKey = prev.SiblingExcludeKey;
                }

                object value = current;
                Type valueType = current.GetType();
                if (prev.IsObscured)
                {
                    object decoded;
                    Type decType;
                    string label;
                    if (!TryDecodeObscured(current, out decoded, out decType, out label)) return;
                    value = decoded;
                    valueType = decType;
                }

                EvaluateCandidate(prev.Root, prev.Source, parentObj, parentExcludeKey, prev.Path, value, valueType,
                    prev.Writable, prev.IsObscured, prev.ObscuredLabel, prev.UnwrappedLabel, spec, hits, isNarrowRecheck: true);
            }
            catch { }
        }

        private static object StepGet(object parent, PathStep step)
        {
            if (step.Member != null)
                return ReadMember(step.Member, parent is Type ? null : parent);
            if (step.IsKey)
            {
                var idict = parent as IDictionary;
                if (idict != null) return idict.Contains(step.DictKey) ? idict[step.DictKey] : null;
                var indexer = FindIndexer(parent.GetType());
                return indexer == null ? null : indexer.GetValue(parent, new[] { step.DictKey });
            }
            if (step.IsIndex)
            {
                var ilist = parent as IList;
                if (ilist != null && step.Index >= 0 && step.Index < ilist.Count) return ilist[step.Index];
            }
            return null;
        }

        private void EvaluateCandidate(
            object root,
            string source,
            object siblingOwner,
            string siblingExcludeKey,
            List<PathStep> path,
            object value,
            Type valueType,
            bool writable,
            bool isObscured,
            string obscuredLabel,
            string unwrappedLabel,
            QuerySpec spec,
            List<HitRecord> hits,
            bool isNarrowRecheck = false)
        {
            if (value == null) return;
            var valueText = FormatValue(value);

            // 1. currentValue 过滤（精确 + 浮点容差）
            bool valueExact = false;
            bool valueApprox = false;
            if (spec.HasCurrentValue)
            {
                if (!MatchesCurrentValue(value, valueText, valueType, spec, out valueExact, out valueApprox))
                    return;
            }

            // 2. 关键词匹配与评分
            var rootType = root as Type ?? root.GetType();
            var rootTypeName = rootType.Name ?? "";
            var rootTypeTokens = Tokenize(rootTypeName);
            var rootObjName = root is Type ? rootTypeName : "";

            // 收集路径中的有效命名段（若末尾是包装器内部字段如 "value"，主匹配名取其父段名）
            string leafRawName = path.Count > 0 ? path[path.Count - 1].MatchName : "";
            string effectiveName = leafRawName;
            if (!String.IsNullOrEmpty(unwrappedLabel) && path.Count >= 2)
                effectiveName = path[path.Count - 2].MatchName;
            if (String.IsNullOrEmpty(effectiveName))
            {
                for (int i = path.Count - 1; i >= 0; --i)
                {
                    if (!String.IsNullOrEmpty(path[i].MatchName)) { effectiveName = path[i].MatchName; break; }
                }
            }

            var reasons = new List<string>();
            int score = 0;
            bool keywordMatched = false;

            if (spec.HasKeywords)
            {
                string matchedToken;
                int nameScore = ScoreNameAgainstSpec(effectiveName, spec, out matchedToken);
                if (nameScore > 0)
                {
                    keywordMatched = true;
                    score += nameScore;
                    reasons.Add((String.IsNullOrEmpty(unwrappedLabel) ? "member-match:" : "path-match:") + matchedToken);
                }
                else
                {
                    // 检查更外层路径段（如 ["goldData", "current"] 或 ["inventory", {"key":"potion"}, "count"]）
                    int bestAncestor = 0;
                    string bestAncestorToken = null;
                    for (int i = 0; i < path.Count - 1; ++i)
                    {
                        string tok;
                        int ancScore = ScoreNameAgainstSpec(path[i].MatchName, spec, out tok);
                        if (ancScore > bestAncestor) { bestAncestor = ancScore; bestAncestorToken = tok; }
                    }
                    if (bestAncestor > 0)
                    {
                        keywordMatched = true;
                        score += Math.Max(20, bestAncestor - 10);
                        reasons.Add("path-match:" + bestAncestorToken);
                    }
                }

                // 类型名加分（仅在已有成员匹配，或按值搜索时辅助区分）
                string typeMatchToken;
                int typeScore = ScoreNameAgainstSpec(rootTypeName, spec, out typeMatchToken);
                if (typeScore > 0)
                {
                    if (keywordMatched)
                    {
                        score += 10;
                        reasons.Add("type-match:" + typeMatchToken);
                    }
                    else if (spec.HasCurrentValue || isNarrowRecheck)
                    {
                        keywordMatched = true;
                        score += 15;
                        reasons.Add("type-match:" + typeMatchToken);
                    }
                }

                if (!keywordMatched && !isNarrowRecheck) return;
            }

            // 3. 数值/值匹配加分
            if (valueExact) { score += 40; reasons.Add("value-exact"); }
            else if (valueApprox) { score += 30; reasons.Add("value-approx"); }

            // 4. 运行时数据宿主加分（Player / Runtime / Model / Save / Profile 等）
            bool isRuntimeOwner = HasAnyToken(rootTypeTokens, RuntimeOwnerTokens);
            if (!isRuntimeOwner && siblingOwner != null && !ReferenceEquals(siblingOwner, root) && !(siblingOwner is IDictionary))
                isRuntimeOwner = HasAnyToken(Tokenize(siblingOwner.GetType().Name ?? ""), RuntimeOwnerTokens);
            if (isRuntimeOwner)
            {
                score += 20;
                reasons.Add("runtime-owner");
            }

            // 5. 可写性加分
            if (writable)
            {
                score += 15;
                reasons.Add("writable");
            }

            // 6. 值类型适配度加减分
            var catKind = spec.Category != null ? spec.Category.Kind : CategoryKind.Any;
            bool isNumeric = IsNumericType(valueType);
            bool isBool = valueType == typeof(bool);
            bool isString = valueType == typeof(string);
            var effectiveTokens = Tokenize(NormalizeIdentifier(effectiveName));

            if (catKind == CategoryKind.FlagOrGallery)
            {
                if (isBool || IsIntegralType(valueType)) { score += 20; reasons.Add(isBool ? "bool-flag" : "numeric"); }
                else if (isString) { score -= 15; reasons.Add("string-penalty"); }
            }
            else if (catKind == CategoryKind.Numeric || catKind == CategoryKind.Inventory || catKind == CategoryKind.Any)
            {
                if (isNumeric) { score += 20; reasons.Add("numeric"); }
                else if (isString)
                {
                    if (catKind == CategoryKind.Numeric || spec.HasCurrentNumber)
                    {
                        score -= 35;
                        reasons.Add("ui-text-penalty");
                    }
                }
                else if (isBool && catKind == CategoryKind.Numeric)
                {
                    score -= 15;
                    reasons.Add("bool-in-numeric-penalty");
                }
            }

            // 字段名带 UI 文本后缀（如 moneyText / hpLabel）
            if (HasAnyToken(effectiveTokens, UiMemberSuffixTokens) && !spec.ExplicitlyMentionsNoiseWord)
            {
                if (!reasons.Contains("ui-text-penalty"))
                {
                    score -= 35;
                    reasons.Add("ui-text-penalty");
                }
            }

            // 7. UI / View / Panel / Renderer 类型降权
            if (HasAnyToken(rootTypeTokens, UiTypeTokens) && !spec.ExplicitlyMentionsNoiseWord)
            {
                score -= 30;
                reasons.Add("ui-view-penalty");
            }

            // 8. 商店/抽卡/消耗/配置/敌人类型或字段降权
            if (!spec.ExplicitlyMentionsNoiseWord)
            {
                if (HasAnyToken(effectiveTokens, CostOrConfigMemberTokens))
                {
                    score -= 35;
                    reasons.Add("cost-or-config-penalty");
                }
                if (HasAnyToken(rootTypeTokens, ConfigOrShopTypeTokens))
                {
                    score -= 25;
                    reasons.Add("shop-or-config-type-penalty");
                }
            }

            // 9. 包装器 / Obscured 注解与深度微调
            if (!String.IsNullOrEmpty(unwrappedLabel)) reasons.Add("unwrapped:" + unwrappedLabel);
            if (isObscured)
            {
                score -= 5;
                reasons.Add("obscured-xor-decoded(" + obscuredLabel + ",read-only)");
            }
            score -= Math.Max(0, path.Count - 1) * 2;

            hits.Add(new HitRecord
            {
                Root = root,
                Source = source,
                Path = new List<PathStep>(path),
                SiblingOwner = siblingOwner,
                SiblingExcludeKey = siblingExcludeKey,
                Value = value,
                ValueText = valueText,
                ValueTypeName = isObscured ? obscuredLabel : (valueType.FullName ?? valueType.Name),
                Writable = writable,
                IsObscured = isObscured,
                ObscuredLabel = obscuredLabel,
                UnwrappedLabel = unwrappedLabel,
                Score = score,
                Reason = String.Join(", ", reasons.ToArray())
            });
        }

        private JSONObject BuildCandidateRow(HitRecord hit, StatHost host)
        {
            var rootType = hit.Root as Type ?? hit.Root.GetType();
            var objectId = hit.Root is Type
                ? (host.RegisterType != null ? host.RegisterType((Type)hit.Root) : host.Register(hit.Root))
                : host.Register(hit.Root);

            var pathArr = new JSONArray();
            for (int i = 0; i < hit.Path.Count; ++i) pathArr.Add(hit.Path[i].ToJson());

            var row = new JSONObject();
            row["objectId"] = objectId ?? "";
            row["type"] = rootType.AssemblyQualifiedName ?? rootType.FullName ?? rootType.Name;
            row["name"] = (host.NameOf != null ? host.NameOf(hit.Root) : null) ?? rootType.Name;
            row["source"] = hit.Source ?? (hit.Root is Type ? "static-type" : "component");
            row["path"] = pathArr;
            row["value"] = hit.ValueText ?? "";
            row["valueType"] = hit.ValueTypeName ?? "";
            row["writable"] = hit.Writable;
            row["score"] = hit.Score;
            row["reason"] = hit.Reason ?? "";
            row["siblings"] = CollectSiblings(hit.SiblingOwner, hit.SiblingExcludeKey, host);
            return row;
        }

        private JSONObject CollectSiblings(object owner, string excludeKey, StatHost host)
        {
            var siblings = new JSONObject();
            if (owner == null) return siblings;

            var idict = owner as IDictionary;
            if (idict != null)
            {
                int count = 0;
                foreach (DictionaryEntry entry in idict)
                {
                    if (count >= MaxSiblings) break;
                    if (entry.Key == null || entry.Value == null) continue;
                    var keyText = Convert.ToString(entry.Key, CultureInfo.InvariantCulture) ?? "";
                    if (keyText.Length == 0 || StringComparer.Ordinal.Equals(keyText, excludeKey)) continue;
                    string sVal;
                    if (TryDescribeSiblingValue(entry.Value, host, out sVal))
                    {
                        siblings[keyText] = sVal;
                        ++count;
                    }
                }
                return siblings;
            }

            bool isStatic = owner is Type;
            var ownerType = isStatic ? (Type)owner : owner.GetType();
            var members = GetFieldMembers(ownerType, isStatic, host);
            var target = isStatic ? null : owner;
            int added = 0;

            for (int i = 0; i < members.Count && added < MaxSiblings; ++i)
            {
                var m = members[i];
                var mName = m.Name ?? "";
                if (mName.Length == 0 || ShouldSkipMemberName(mName) || StringComparer.Ordinal.Equals(mName, excludeKey)) continue;
                if (m.DeclaringType != null && !IsGameType(m.DeclaringType) && !ownerType.IsValueType) continue;
                var mType = MemberType(m);
                if (mType == null || mType.IsEnum) continue;

                object val;
                try { val = ReadMember(m, target); }
                catch { continue; }
                string sVal;
                if (TryDescribeSiblingValue(val, host, out sVal))
                {
                    siblings[mName] = sVal;
                    ++added;
                }
            }
            return siblings;
        }

        private bool TryDescribeSiblingValue(object rawVal, StatHost host, out string text)
        {
            text = null;
            if (rawVal == null) return false;

            object decoded;
            Type decodedType;
            string obsLabel;
            if (TryDecodeObscured(rawVal, out decoded, out decodedType, out obsLabel))
            {
                text = FormatValue(decoded);
                return true;
            }

            var type = rawVal.GetType();
            if (IsPlainScalar(type))
            {
                if (type.IsEnum) return false;
                var s = FormatValue(rawVal);
                if (s.Length > 64) return false;
                text = s;
                return true;
            }

            try
            {
                var val = host.Project(rawVal);
                if (val == null || !host.IsAlive(val)) return false;
                MemberInfo innerMember;
                object innerVal;
                string wrapperLabel;
                if (TryUnwrapWrapper(val, host, out innerMember, out innerVal, out wrapperLabel) && innerVal != null && IsPlainScalar(innerVal.GetType()) && !innerVal.GetType().IsEnum)
                {
                    var s = FormatValue(innerVal);
                    if (s.Length <= 64) { text = s; return true; }
                }
            }
            catch { }
            return false;
        }

        // ---- 静态类元数据预过滤（严禁对无关类调用 GetValue 触发 .cctor） ----

        private bool ShouldScanStaticType(Type type, QuerySpec spec, StatHost host)
        {
            if (type == null || type.IsInterface || type.IsEnum || type.ContainsGenericParameters) return false;
            if (typeof(Delegate).IsAssignableFrom(type) || type.Name.Contains("PrivateImplementationDetails")) return false;
            if (!IsGameType(type)) return false;
            var asmName = type.Assembly.GetName().Name ?? "";
            if (TypeSearch.Excluded(asmName)) return false;

            var staticMembers = GetFieldMembers(type, true, host);
            if (staticMembers.Count == 0) return false;

            if (spec.HasKeywords)
            {
                string tok;
                if (ScoreNameAgainstSpec(type.Name, spec, out tok) > 0) return true;
                for (int i = 0; i < staticMembers.Count; ++i)
                {
                    var m = staticMembers[i];
                    if (ScoreNameAgainstSpec(m.Name, spec, out tok) > 0) return true;
                    // 单例静态字段：只查该目标类型的元数据成员名，不读取字段值
                    var mt = MemberType(m);
                    if (mt != null && IsGameType(mt) && !mt.IsEnum && !IsPlainScalar(mt) && !IsUnityObjectType(mt))
                    {
                        var instMembers = GetFieldMembers(mt, false, host);
                        for (int j = 0; j < instMembers.Count; ++j)
                            if (ScoreNameAgainstSpec(instMembers[j].Name, spec, out tok) > 0) return true;
                    }
                }
                return false;
            }

            // 纯按 currentValue 搜索：仅扫有 singleton 提示或明确运行时数据名的静态类
            var hints = TypeSearch.Hints(type);
            for (int i = 0; i < hints.Count; ++i)
                if ((hints[i].Value ?? "").StartsWith("singleton:", StringComparison.Ordinal)) return true;
            return HasAnyToken(Tokenize(type.Name), RuntimeOwnerTokens);
        }

        // ---- ACTk Obscured* 只读 XOR 解码 ----

        private static bool TryDecodeObscured(object value, out object decoded, out Type decodedType, out string label)
        {
            decoded = null;
            decodedType = null;
            label = null;
            if (value == null) return false;
            var type = value.GetType();
            var name = type.Name ?? "";
            if (name.IndexOf("Obscured", StringComparison.Ordinal) < 0) return false;

            FieldInfo keyField = null;
            FieldInfo hiddenField = null;
            PropertyInfo keyProp = null;
            PropertyInfo hiddenProp = null;

            const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            foreach (var f in type.GetFields(flags))
            {
                var fn = f.Name ?? "";
                if (fn == "currentCryptoKey" || fn == "_currentCryptoKey" || fn == "cryptoKey" || fn == "_cryptoKey") keyField = f;
                else if (fn == "hiddenValue" || fn == "_hiddenValue" || fn == "encryptedValue" || fn == "_encryptedValue") hiddenField = f;
            }
            if (keyField == null || hiddenField == null)
            {
                foreach (var p in type.GetProperties(flags))
                {
                    if (p.GetIndexParameters().Length != 0 || !p.CanRead) continue;
                    var pn = p.Name ?? "";
                    if (keyField == null && (pn == "currentCryptoKey" || pn == "cryptoKey")) keyProp = p;
                    else if (hiddenField == null && (pn == "hiddenValue" || pn == "encryptedValue")) hiddenProp = p;
                }
            }
            if ((keyField == null && keyProp == null) || (hiddenField == null && hiddenProp == null)) return false;

            object keyObj, hiddenObj;
            try
            {
                keyObj = keyField != null ? keyField.GetValue(value) : keyProp.GetValue(value, null);
                hiddenObj = hiddenField != null ? hiddenField.GetValue(value) : hiddenProp.GetValue(value, null);
            }
            catch { return false; }
            if (keyObj == null || hiddenObj == null) return false;

            label = type.FullName ?? name;

            if (name.IndexOf("Float", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                int key = Convert.ToInt32(keyObj, CultureInfo.InvariantCulture);
                int raw;
                if (!TryReadInt32Raw(hiddenObj, out raw)) return false;
                var bytes = BitConverter.GetBytes(raw ^ key);
                decoded = BitConverter.ToSingle(bytes, 0);
                decodedType = typeof(float);
                return true;
            }
            if (name.IndexOf("Double", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                long key = Convert.ToInt64(keyObj, CultureInfo.InvariantCulture);
                long raw;
                if (!TryReadInt64Raw(hiddenObj, out raw)) return false;
                decoded = BitConverter.Int64BitsToDouble(raw ^ key);
                decodedType = typeof(double);
                return true;
            }
            if (name.IndexOf("Bool", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                int key = Convert.ToInt32(keyObj, CultureInfo.InvariantCulture);
                int raw = Convert.ToInt32(hiddenObj, CultureInfo.InvariantCulture);
                decoded = (raw ^ key) != 0;
                decodedType = typeof(bool);
                return true;
            }
            if (hiddenObj is int && keyObj is int)
            {
                decoded = ((int)hiddenObj) ^ ((int)keyObj);
                decodedType = typeof(int);
                return true;
            }
            if (hiddenObj is long && keyObj is long)
            {
                decoded = ((long)hiddenObj) ^ ((long)keyObj);
                decodedType = typeof(long);
                return true;
            }
            if (hiddenObj is uint && keyObj is uint)
            {
                decoded = ((uint)hiddenObj) ^ ((uint)keyObj);
                decodedType = typeof(uint);
                return true;
            }
            if (hiddenObj is ulong && keyObj is ulong)
            {
                decoded = ((ulong)hiddenObj) ^ ((ulong)keyObj);
                decodedType = typeof(ulong);
                return true;
            }
            if (hiddenObj is short && keyObj is short)
            {
                decoded = (short)(((short)hiddenObj) ^ ((short)keyObj));
                decodedType = typeof(short);
                return true;
            }
            if (hiddenObj is ushort && keyObj is ushort)
            {
                decoded = (ushort)(((ushort)hiddenObj) ^ ((ushort)keyObj));
                decodedType = typeof(ushort);
                return true;
            }
            if (hiddenObj is byte && keyObj is byte)
            {
                decoded = (byte)(((byte)hiddenObj) ^ ((byte)keyObj));
                decodedType = typeof(byte);
                return true;
            }
            if (hiddenObj is sbyte && keyObj is sbyte)
            {
                decoded = (sbyte)(((sbyte)hiddenObj) ^ ((sbyte)keyObj));
                decodedType = typeof(sbyte);
                return true;
            }
            return false;
        }

        private static bool TryReadInt32Raw(object hiddenObj, out int raw)
        {
            raw = 0;
            if (hiddenObj is int) { raw = (int)hiddenObj; return true; }
            if (hiddenObj is uint) { raw = unchecked((int)(uint)hiddenObj); return true; }
            // ACTkByte4 struct: fields b1, b2, b3, b4
            var t = hiddenObj.GetType();
            var b1 = t.GetField("b1", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            var b2 = t.GetField("b2", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            var b3 = t.GetField("b3", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            var b4 = t.GetField("b4", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            if (b1 != null && b2 != null && b3 != null && b4 != null)
            {
                var bytes = new byte[] {
                    Convert.ToByte(b1.GetValue(hiddenObj), CultureInfo.InvariantCulture),
                    Convert.ToByte(b2.GetValue(hiddenObj), CultureInfo.InvariantCulture),
                    Convert.ToByte(b3.GetValue(hiddenObj), CultureInfo.InvariantCulture),
                    Convert.ToByte(b4.GetValue(hiddenObj), CultureInfo.InvariantCulture)
                };
                raw = BitConverter.ToInt32(bytes, 0);
                return true;
            }
            return false;
        }

        private static bool TryReadInt64Raw(object hiddenObj, out long raw)
        {
            raw = 0;
            if (hiddenObj is long) { raw = (long)hiddenObj; return true; }
            if (hiddenObj is ulong) { raw = unchecked((long)(ulong)hiddenObj); return true; }
            var t = hiddenObj.GetType();
            var bytes = new byte[8];
            for (int i = 0; i < 8; ++i)
            {
                var bf = t.GetField("b" + (i + 1), BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
                if (bf == null) return false;
                bytes[i] = Convert.ToByte(bf.GetValue(hiddenObj), CultureInfo.InvariantCulture);
            }
            raw = BitConverter.ToInt64(bytes, 0);
            return true;
        }

        // ---- 包装器解包（ReactiveProperty<T> / Bindable<T> / StatValue<T> 等） ----

        private bool TryUnwrapWrapper(object obj, StatHost host, out MemberInfo innerMember, out object innerValue, out string label)
        {
            innerMember = null;
            innerValue = null;
            label = null;
            if (obj == null) return false;
            var type = obj.GetType();
            var shortName = StripGenericArity(type.Name ?? "");
            bool looksLikeWrapper = IsWrapperTypeName(shortName);

            var members = GetFieldMembers(type, false, host);
            MemberInfo candidate = null;
            int scalarFieldCount = 0;

            for (int i = 0; i < members.Count; ++i)
            {
                var m = members[i];
                var mt = MemberType(m);
                if (mt == null) continue;
                bool isValueField = WrapperFieldNames.Contains(m.Name ?? "");
                bool isLeafType = IsPlainScalar(mt) || (mt.Name ?? "").IndexOf("Obscured", StringComparison.Ordinal) >= 0;
                if (isLeafType) ++scalarFieldCount;
                if (isValueField && isLeafType)
                {
                    candidate = m;
                    break;
                }
            }

            if (candidate == null) return false;
            if (!looksLikeWrapper && !(scalarFieldCount == 1 && members.Count <= 4)) return false;

            try { innerValue = ReadMember(candidate, obj); }
            catch { return false; }

            innerMember = candidate;
            label = shortName;
            return true;
        }

        private static bool IsWrapperTypeName(string shortName)
        {
            if (String.IsNullOrEmpty(shortName)) return false;
            var lower = shortName.ToLowerInvariant();
            foreach (var hint in WrapperTypeHints)
                if (lower.Contains(hint)) return true;
            return false;
        }

        private static string StripGenericArity(string name)
        {
            var tick = name.IndexOf('`');
            return tick > 0 ? name.Substring(0, tick) : name;
        }

        // ---- 查询解析、分词、匹配与值比较 ----

        private static QuerySpec ParseSpec(JSONNode args, bool hasPrevious)
        {
            var rawCategory = args == null ? "" : (args["category"].Value ?? "").Trim();
            var rawQuery = args == null ? "" : (args["query"].Value ?? "").Trim();
            var rawValue = args == null || args["currentValue"] == null || args["currentValue"].IsNull ? "" : (args["currentValue"].Value ?? "").Trim();
            int limit = args != null && args["limit"].AsInt > 0 ? Math.Min(args["limit"].AsInt, 100) : 25;
            int maxDepth = args != null && args["maxDepth"].AsInt > 0 ? Math.Max(1, Math.Min(args["maxDepth"].AsInt, 4)) : 3;

            CategoryPack pack = null;
            var queryTokens = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            if (!String.IsNullOrEmpty(rawCategory))
            {
                pack = ResolveCategory(rawCategory);
                if (pack == null)
                {
                    foreach (var t in Tokenize(rawCategory)) queryTokens.Add(t);
                }
            }

            if (!String.IsNullOrEmpty(rawQuery))
            {
                if (pack == null) pack = InferCategoryFromQuery(rawQuery);
                foreach (var t in Tokenize(rawQuery))
                    if (t.Length > 0) queryTokens.Add(t);
            }

            bool hasKeywords = pack != null || queryTokens.Count > 0;
            bool hasCurrentValue = !String.IsNullOrEmpty(rawValue);

            if (!hasKeywords && !hasCurrentValue && !hasPrevious)
                throw new InvalidOperationException("query-or-value-required");

            double numVal = 0;
            bool hasNum = hasCurrentValue && Double.TryParse(rawValue, NumberStyles.Float, CultureInfo.InvariantCulture, out numVal) && !Double.IsNaN(numVal) && !Double.IsInfinity(numVal);
            decimal decVal = 0;
            bool hasDec = hasCurrentValue && Decimal.TryParse(rawValue, NumberStyles.Float, CultureInfo.InvariantCulture, out decVal);
            bool boolVal = false;
            bool hasBool = hasCurrentValue && Boolean.TryParse(rawValue, out boolVal);

            bool mentionsNoise = false;
            foreach (var tok in queryTokens)
            {
                if (UiTypeTokens.Contains(tok) || UiMemberSuffixTokens.Contains(tok)
                    || CostOrConfigMemberTokens.Contains(tok) || ConfigOrShopTypeTokens.Contains(tok))
                {
                    mentionsNoise = true;
                    break;
                }
            }

            return new QuerySpec
            {
                Category = pack,
                QueryTokens = queryTokens,
                RawQuery = rawQuery,
                HasKeywords = hasKeywords,
                HasCurrentValue = hasCurrentValue,
                CurrentValueText = rawValue,
                HasCurrentNumber = hasNum,
                CurrentNumber = numVal,
                HasCurrentDecimal = hasDec,
                CurrentDecimal = decVal,
                CurrentValueHasFraction = rawValue.IndexOf('.') >= 0 || rawValue.IndexOf('e') >= 0 || rawValue.IndexOf('E') >= 0,
                HasCurrentBool = hasBool,
                CurrentBool = boolVal,
                ExplicitlyMentionsNoiseWord = mentionsNoise,
                Limit = limit,
                MaxDepth = maxDepth
            };
        }

        private static bool MatchesCurrentValue(object value, string valueText, Type valueType, QuerySpec spec, out bool exact, out bool approx)
        {
            exact = false;
            approx = false;

            if (valueType == typeof(bool) && spec.HasCurrentBool)
            {
                exact = (bool)value == spec.CurrentBool;
                return exact;
            }
            if (StringComparer.OrdinalIgnoreCase.Equals(valueText, spec.CurrentValueText))
            {
                exact = true;
                return true;
            }
            if (!spec.HasCurrentNumber || !IsNumericType(valueType)) return false;

            if (IsFloatingType(valueType))
            {
                double actual = Convert.ToDouble(value, CultureInfo.InvariantCulture);
                if (Double.IsNaN(actual) || Double.IsInfinity(actual)) return false;
                double diff = Math.Abs(actual - spec.CurrentNumber);
                if (diff <= 1e-6) { exact = true; return true; }
                double tol = Math.Abs(spec.CurrentNumber) < 1.0
                    ? Math.Max(1e-4, Math.Abs(spec.CurrentNumber) * 1e-2)
                    : Math.Max(0.01, Math.Abs(spec.CurrentNumber) * 1e-3);
                if (diff <= tol) { approx = true; return true; }
                return false;
            }

            // 整数 / decimal：严格数值相等（允许 "100.0" 匹配整数 100，不允许 76 匹配 75.0）
            if (spec.HasCurrentDecimal)
            {
                try
                {
                    decimal actualDec = Convert.ToDecimal(value, CultureInfo.InvariantCulture);
                    if (actualDec == spec.CurrentDecimal) { exact = true; return true; }
                }
                catch { }
            }
            return false;
        }

        private static int ScoreNameAgainstSpec(string rawName, QuerySpec spec, out string matchedToken)
        {
            matchedToken = null;
            if (String.IsNullOrEmpty(rawName)) return 0;

            var normalized = NormalizeIdentifier(rawName);
            if (normalized.Length == 0) return 0;
            var lowerFull = normalized.ToLowerInvariant();
            var tokens = Tokenize(normalized);

            int best = 0;

            // 1. 显式 query 词匹配（优先级最高）
            if (spec.QueryTokens.Count > 0)
            {
                if (spec.QueryTokens.Contains(lowerFull))
                {
                    matchedToken = lowerFull;
                    return 60;
                }
                for (int i = 0; i < tokens.Count; ++i)
                {
                    if (spec.QueryTokens.Contains(tokens[i]))
                    {
                        int sc = tokens.Count == 1 ? 58 : 38;
                        if (sc > best) { best = sc; matchedToken = tokens[i]; }
                    }
                }
                if (best == 0 && !String.IsNullOrEmpty(spec.RawQuery) && spec.RawQuery.Length >= 3
                    && lowerFull.IndexOf(spec.RawQuery.ToLowerInvariant(), StringComparison.Ordinal) >= 0)
                {
                    best = 32;
                    matchedToken = spec.RawQuery.ToLowerInvariant();
                }
            }

            // 2. 分类同义词匹配
            if (spec.Category != null)
            {
                var cat = spec.Category;
                if (cat.Strong.Contains(lowerFull))
                {
                    if (55 > best) { best = 55; matchedToken = lowerFull; }
                }
                else if (cat.Secondary.Contains(lowerFull))
                {
                    if (40 > best) { best = 40; matchedToken = lowerFull; }
                }
                else
                {
                    for (int i = 0; i < tokens.Count; ++i)
                    {
                        var tok = tokens[i];
                        if (cat.Strong.Contains(tok))
                        {
                            int sc = tokens.Count == 1 ? 55 : 30;
                            if (sc > best) { best = sc; matchedToken = tok; }
                        }
                        else if (cat.Secondary.Contains(tok))
                        {
                            int sc = tokens.Count == 1 ? 40 : 20;
                            if (sc > best) { best = sc; matchedToken = tok; }
                        }
                    }
                }
            }

            return best;
        }

        private static bool PathMatchesAnyKeyword(List<PathStep> path, QuerySpec spec)
        {
            for (int i = 0; i < path.Count; ++i)
            {
                string tok;
                if (ScoreNameAgainstSpec(path[i].MatchName, spec, out tok) > 0) return true;
            }
            return false;
        }

        private static bool AllowEnumField(List<PathStep> path, QuerySpec spec)
        {
            return spec.Category != null && spec.Category.Name == "flags";
        }

        internal static string NormalizeIdentifier(string name)
        {
            if (String.IsNullOrEmpty(name)) return "";
            var s = name;
            var backing = s.IndexOf(">k__BackingField", StringComparison.Ordinal);
            if (backing > 1 && s[0] == '<')
                s = s.Substring(1, backing - 1);
            if (s.StartsWith("m_", StringComparison.Ordinal) || s.StartsWith("s_", StringComparison.Ordinal) || s.StartsWith("k_", StringComparison.Ordinal))
                s = s.Substring(2);
            while (s.Length > 0 && s[0] == '_') s = s.Substring(1);
            return s;
        }

        internal static List<string> Tokenize(string text)
        {
            var result = new List<string>();
            if (String.IsNullOrEmpty(text)) return result;
            var sb = new StringBuilder();
            for (int i = 0; i < text.Length; ++i)
            {
                char c = text[i];
                if (!Char.IsLetterOrDigit(c))
                {
                    FlushToken(sb, result);
                    continue;
                }
                if (sb.Length > 0)
                {
                    char prev = text[i - 1];
                    bool boundary = (Char.IsLower(prev) && Char.IsUpper(c))
                        || (Char.IsUpper(prev) && Char.IsUpper(c) && i + 1 < text.Length && Char.IsLower(text[i + 1]))
                        || (Char.IsDigit(prev) != Char.IsDigit(c));
                    if (boundary) FlushToken(sb, result);
                }
                sb.Append(Char.ToLowerInvariant(c));
            }
            FlushToken(sb, result);
            return result;
        }

        private static void FlushToken(StringBuilder sb, List<string> result)
        {
            if (sb.Length == 0) return;
            result.Add(sb.ToString());
            sb.Length = 0;
        }

        private static bool HasAnyToken(List<string> tokens, HashSet<string> table)
        {
            for (int i = 0; i < tokens.Count; ++i)
                if (table.Contains(tokens[i])) return true;
            return false;
        }

        // ---- 反射与类型辅助 ----

        private List<MemberInfo> GetFieldMembers(Type type, bool staticOnly, StatHost host)
        {
            var cache = staticOnly ? _staticMemberCache : _instanceMemberCache;
            List<MemberInfo> cached;
            if (cache.TryGetValue(type, out cached)) return cached;

            var list = new List<MemberInfo>();
            var all = TypeSearch.CollectHierarchyMembers(type, staticOnly);
            for (int i = 0; i < all.Count; ++i)
            {
                var m = all[i];
                if (host.IsField != null && !host.IsField(m)) continue;
                var f = m as FieldInfo;
                var p = m as PropertyInfo;
                if (f == null && p == null) continue;
                if (staticOnly)
                {
                    if (f != null && !f.IsStatic) continue;
                    if (p != null)
                    {
                        var getter = p.GetGetMethod(true);
                        if (getter == null || !getter.IsStatic) continue;
                    }
                }
                else
                {
                    if (f != null && f.IsStatic) continue;
                    if (p != null)
                    {
                        var getter = p.GetGetMethod(true);
                        if (getter == null || getter.IsStatic) continue;
                    }
                }
                list.Add(m);
            }
            cache[type] = list;
            return list;
        }

        private static bool ShouldSkipMemberName(string name)
        {
            if (String.IsNullOrEmpty(name)) return true;
            if (name.StartsWith("Native", StringComparison.Ordinal) && name.Contains("Ptr")) return true;
            return name == "Pointer" || name == "ObjectClass" || name == "WasCollected"
                || name == "m_CachedPtr" || name == "m_InstanceID" || name == "m_UnityRuntimeErrorString";
        }

        private static Type MemberType(MemberInfo m)
        {
            var f = m as FieldInfo;
            if (f != null) return f.FieldType;
            var p = m as PropertyInfo;
            return p != null ? p.PropertyType : null;
        }

        private static bool IsMemberWritable(MemberInfo m)
        {
            var f = m as FieldInfo;
            if (f != null) return !f.IsInitOnly && !f.IsLiteral;
            var p = m as PropertyInfo;
            return p != null && p.CanWrite;
        }

        private static object ReadMember(MemberInfo m, object owner)
        {
            var f = m as FieldInfo;
            if (f != null) return f.GetValue(owner);
            var p = m as PropertyInfo;
            return p == null ? null : p.GetValue(owner, null);
        }

        private static bool IsPlainScalar(Type t)
        {
            return (t.IsPrimitive && t != typeof(IntPtr) && t != typeof(UIntPtr))
                || t.IsEnum || t == typeof(string) || t == typeof(decimal);
        }

        private static bool IsFloatingType(Type t)
        {
            return t == typeof(float) || t == typeof(double);
        }

        private static bool IsIntegralType(Type t)
        {
            return t == typeof(byte) || t == typeof(sbyte) || t == typeof(short) || t == typeof(ushort)
                || t == typeof(int) || t == typeof(uint) || t == typeof(long) || t == typeof(ulong);
        }

        private static bool IsNumericType(Type t)
        {
            return IsIntegralType(t) || IsFloatingType(t) || t == typeof(decimal);
        }

        private static string FormatValue(object value)
        {
            if (value == null) return "null";
            if (value is float) return ((float)value).ToString("R", CultureInfo.InvariantCulture);
            if (value is double) return ((double)value).ToString("R", CultureInfo.InvariantCulture);
            return Convert.ToString(value, CultureInfo.InvariantCulture) ?? "";
        }

        private static bool IsUnityObjectType(Type type)
        {
            for (var current = type; current != null; current = current.BaseType)
                if (current.FullName == "UnityEngine.Object") return true;
            return false;
        }

        private static bool IsGameType(Type type)
        {
            if (type == null) return false;
            var full = type.FullName ?? "";
            if (full.Length == 0) return false;
            return !(full.StartsWith("System.", StringComparison.Ordinal)
                || full.StartsWith("Microsoft.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppSystem.", StringComparison.Ordinal)
                || full.StartsWith("UnityEngine.", StringComparison.Ordinal)
                || full.StartsWith("Unity.", StringComparison.Ordinal)
                || full.StartsWith("TMPro.", StringComparison.Ordinal)
                || full.StartsWith("BepInEx.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppInterop.", StringComparison.Ordinal)
                || full.StartsWith("SimpleJSON.", StringComparison.Ordinal)
                || full.StartsWith("UnityTools.", StringComparison.Ordinal));
        }

        private static bool IsDictionary(object val, Type type)
        {
            if (val is IDictionary) return true;
            var full = type.FullName ?? "";
            return full.Contains("Dictionary`2") && type.GetProperty("Keys", BindingFlags.Instance | BindingFlags.Public) != null && FindIndexer(type) != null;
        }

        private static bool IsTraversableList(object val, Type type)
        {
            if (!(val is IList)) return false;
            Type elem = null;
            if (type.IsArray) elem = type.GetElementType();
            else if (type.IsGenericType)
            {
                var args = type.GetGenericArguments();
                if (args.Length == 1) elem = args[0];
            }
            if (elem != null)
            {
                if (elem == typeof(byte) || elem == typeof(sbyte) || elem == typeof(char)) return false;
                var ef = elem.FullName ?? "";
                if (ef.StartsWith("UnityEngine.Vector", StringComparison.Ordinal)
                    || ef.StartsWith("UnityEngine.Color", StringComparison.Ordinal)
                    || ef.StartsWith("UnityEngine.Quaternion", StringComparison.Ordinal)
                    || ef.StartsWith("UnityEngine.Matrix", StringComparison.Ordinal))
                    return false;
            }
            return true;
        }

        private static PropertyInfo FindIndexer(Type type)
        {
            foreach (var p in type.GetProperties(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic))
                if (p.Name == "Item" && p.GetIndexParameters().Length == 1) return p;
            return null;
        }

        private static IEnumerable<object> EnumerateDynamic(object sequence)
        {
            var enumerable = sequence as IEnumerable;
            if (enumerable != null)
            {
                foreach (var item in enumerable) yield return item;
                yield break;
            }
            var get = sequence.GetType().GetMethod("GetEnumerator", Type.EmptyTypes);
            if (get == null) yield break;
            var enumerator = get.Invoke(sequence, null);
            if (enumerator == null) yield break;
            var move = enumerator.GetType().GetMethod("MoveNext");
            var current = enumerator.GetType().GetProperty("Current");
            if (move == null || current == null) yield break;
            while ((bool)move.Invoke(enumerator, null)) yield return current.GetValue(enumerator, null);
        }

        // ---- 13 类 EN + JP 罗马音同义词表 ----

        private static HashSet<string> Set(params string[] items)
        {
            return new HashSet<string>(items, StringComparer.OrdinalIgnoreCase);
        }

        private static Dictionary<string, CategoryPack> BuildCategories()
        {
            var packs = new[]
            {
                new CategoryPack
                {
                    Name = "currency",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "money", "gold", "coin", "coins", "cash", "yen", "gem", "gems", "diamond", "diamonds",
                        "crystal", "crystals", "credit", "credits", "currency", "wallet", "balance", "fund", "funds",
                        "gil", "zenny", "zeni", "okane", "kane", "shojikin", "syojikin", "kinka", "kahei", "rupee", "rupees",
                        "dollar", "dollars", "jewel", "jewels", "medal", "medals", "ticket", "tickets", "bank", "bankgold"),
                    Secondary = Set("token", "tokens", "point", "points", "pt", "pts", "silver", "copper", "soul", "souls", "stone", "stones", "ishi")
                },
                new CategoryPack
                {
                    Name = "hp",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "hp", "health", "life", "hitpoint", "hitpoints", "maxhp", "curhp", "currenthp", "nowhp",
                        "tairyoku", "seimei", "inochi", "inoti"),
                    Secondary = Set("vitality", "vit", "shield", "armor", "armour", "barrier", "durability", "heart", "hearts")
                },
                new CategoryPack
                {
                    Name = "mp",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "mp", "mana", "magicpoint", "magicpoints", "maxmp", "curmp", "currentmp", "nowmp",
                        "sp", "skillpoint", "skillpoints", "maryoku", "mahou", "mahouyoku"),
                    Secondary = Set("magic", "spirit", "chakra", "ether", "ki", "psyche", "focus", "ep")
                },
                new CategoryPack
                {
                    Name = "stamina",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "stamina", "energy", "fatigue", "endurance", "vigor", "hunger", "satiety", "actionpoint", "actionpoints",
                        "sutamina", "genki", "hirou", "kiryoku", "manpuku", "kufuku", "suimin"),
                    Secondary = Set("tired", "tiredness", "thirst", "sleep", "sleepiness", "rest", "ap", "bp", "fuel", "boost", "oxygen", "breath", "dash")
                },
                new CategoryPack
                {
                    Name = "ammo",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "ammo", "ammunition", "bullet", "bullets", "magazine", "mag", "clip", "shell", "shells",
                        "cartridge", "arrow", "arrows", "bolt", "bolts", "grenade", "grenades", "bomb", "bombs",
                        "missile", "missiles", "tama", "danyaku", "zandan", "juudan", "bakudan"),
                    Secondary = Set("round", "rounds", "reload", "loaded", "reserve", "shot", "shots", "charge", "charges", "ya")
                },
                new CategoryPack
                {
                    Name = "level",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "level", "lvl", "lv", "rank", "grade", "tier", "reberu", "ranku", "dan"),
                    Secondary = Set("stage", "floor", "prestige", "ascension", "awakening", "limitbreak", "star", "stars")
                },
                new CategoryPack
                {
                    Name = "exp",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "exp", "xp", "experience", "keiken", "keikenchi", "keikenti", "nextexp", "totalexp", "curexp", "currentexp", "needexp", "skillexp"),
                    Secondary = Set("proficiency", "mastery", "jukurendo", "growth")
                },
                new CategoryPack
                {
                    Name = "stats",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "atk", "attack", "str", "strength", "def", "defense", "defence", "agi", "agility",
                        "dex", "dexterity", "int", "intel", "intelligence", "luk", "luck", "spd", "speed",
                        "crit", "critical", "matk", "mdef", "stat", "stats", "status", "movespeed",
                        "kougeki", "bougyo", "subayasa", "chikara", "tikara", "kashikosa", "chiryoku", "nouryoku", "suteetasu"),
                    Secondary = Set("pow", "power", "res", "resist", "resistance", "eva", "evasion", "acc", "accuracy", "param", "params", "attribute", "attributes", "ability", "jump", "damage", "un")
                },
                new CategoryPack
                {
                    Name = "inventory",
                    Kind = CategoryKind.Inventory,
                    Strong = Set(
                        "inventory", "inv", "item", "items", "bag", "bags", "pouch", "backpack", "storage", "warehouse",
                        "equip", "equipment", "weapon", "weapons", "material", "materials", "potion", "potions", "consumable", "consumables",
                        "keyitem", "keyitems", "aitemu", "mochimono", "motimono", "soubi", "buki", "bougu", "sozai", "dougu", "shoji", "syoji", "kaban", "souko"),
                    Secondary = Set("slot", "slots", "owned", "possession", "possessions", "quantity", "qty", "stock", "box", "stash", "pack", "kazu", "kosuu", "fukuro")
                },
                new CategoryPack
                {
                    Name = "gallery",
                    Kind = CategoryKind.FlagOrGallery,
                    Strong = Set(
                        "gallery", "cg", "cgs", "recollection", "recollections", "album", "archive", "encyclopedia", "compendium", "bestiary",
                        "zukan", "kaisou", "kaisouroku", "gyararii", "gararii", "omake", "hscene", "hscenes", "replay", "replays", "unlock", "unlocked", "unlocks"),
                    Secondary = Set("memory", "memories", "omoide", "scene", "scenes", "collection", "collections", "viewed", "watched", "seen", "ending", "endings", "extra", "extras", "bonus", "illust", "illustration", "still", "stills", "movie", "movies", "ero", "ecchi", "secret")
                },
                new CategoryPack
                {
                    Name = "affection",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "affection", "love", "favor", "favour", "favorability", "favourability", "likability", "likeability",
                        "bond", "bonds", "intimacy", "trust", "friendship", "affinity", "loyalty",
                        "lewd", "lewdness", "corruption", "obedience", "submission", "arousal", "lust",
                        "koukando", "kokando", "shinmitsu", "sinmitu", "shinmitsudo", "aichaku", "aijou", "nakayoshi", "nakayosi",
                        "kizuna", "shinrai", "sinrai", "inran", "inrando", "kaikan", "koufun", "jujun", "kairaku", "hatsujou", "hatujou"),
                    Secondary = Set("relationship", "romance", "heart", "hearts", "charm", "mood", "pleasure", "desire", "rapport", "chujitsu")
                },
                new CategoryPack
                {
                    Name = "flags",
                    Kind = CategoryKind.FlagOrGallery,
                    Strong = Set(
                        "flag", "flags", "switch", "switches", "quest", "quests", "mission", "missions",
                        "progress", "progression", "story", "chapter", "cleared", "achievement", "achievements", "trophy", "trophies",
                        "furagu", "suicchi", "shinkou", "sinkou", "kuesuto", "kuria", "tassei", "kaihou", "jisseki", "shougou"),
                    Secondary = Set("event", "events", "ibento", "trigger", "triggered", "complete", "completed", "finished", "done", "unlocked", "opened", "visited", "phase", "step", "clear", "route", "routes")
                },
                new CategoryPack
                {
                    Name = "time",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "time", "day", "days", "date", "hour", "hours", "minute", "minutes", "clock", "calendar",
                        "week", "weekday", "month", "year", "season", "turn", "turns", "timer", "countdown", "playtime",
                        "jikan", "zikan", "nichiji", "nitiji", "nichi", "niti", "youbi", "taimu", "taimaa", "asa", "hiru", "yuugata", "yoru"),
                    Secondary = Set("second", "seconds", "period", "phase", "morning", "noon", "evening", "night", "dawn", "dusk", "elapsed", "keika", "tsuki", "tuki", "toshi", "tosi", "shuu", "syuu", "kikan", "hi")
                }
            };

            var map = new Dictionary<string, CategoryPack>(StringComparer.OrdinalIgnoreCase);
            for (int i = 0; i < packs.Length; ++i) map[packs[i].Name] = packs[i];
            return map;
        }

        private static Dictionary<string, string> BuildCategoryAliases()
        {
            return new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
            {
                ["gold"] = "currency", ["money"] = "currency", ["coin"] = "currency", ["coins"] = "currency", ["cash"] = "currency",
                ["金币"] = "currency", ["金钱"] = "currency", ["钱"] = "currency", ["货币"] = "currency", ["钻石"] = "currency",
                ["health"] = "hp", ["life"] = "hp", ["血"] = "hp", ["血量"] = "hp", ["生命"] = "hp", ["生命值"] = "hp",
                ["mana"] = "mp", ["sp"] = "mp", ["蓝"] = "mp", ["蓝量"] = "mp", ["魔力"] = "mp", ["魔法"] = "mp",
                ["energy"] = "stamina", ["体力"] = "stamina", ["精力"] = "stamina", ["耐力"] = "stamina", ["饥饿"] = "stamina",
                ["bullet"] = "ammo", ["bullets"] = "ammo", ["子弹"] = "ammo", ["弹药"] = "ammo",
                ["lv"] = "level", ["lvl"] = "level", ["等级"] = "level",
                ["xp"] = "exp", ["experience"] = "exp", ["经验"] = "exp", ["经验值"] = "exp",
                ["stat"] = "stats", ["attack"] = "stats", ["defense"] = "stats", ["属性"] = "stats", ["攻击"] = "stats", ["防御"] = "stats",
                ["item"] = "inventory", ["items"] = "inventory", ["bag"] = "inventory", ["道具"] = "inventory", ["背包"] = "inventory", ["物品"] = "inventory",
                ["cg"] = "gallery", ["unlock"] = "gallery", ["图鉴"] = "gallery", ["回想"] = "gallery", ["画廊"] = "gallery", ["全cg"] = "gallery",
                ["love"] = "affection", ["favor"] = "affection", ["好感"] = "affection", ["好感度"] = "affection", ["亲密"] = "affection", ["亲密度"] = "affection",
                ["flag"] = "flags", ["switch"] = "flags", ["quest"] = "flags", ["开关"] = "flags", ["标志"] = "flags", ["剧情"] = "flags", ["任务"] = "flags",
                ["day"] = "time", ["clock"] = "time", ["时间"] = "time", ["天数"] = "time", ["日期"] = "time"
            };
        }

        private static CategoryPack ResolveCategory(string raw)
        {
            CategoryPack pack;
            if (Categories.TryGetValue(raw, out pack)) return pack;
            string alias;
            if (CategoryAliases.TryGetValue(raw, out alias) && Categories.TryGetValue(alias, out pack)) return pack;
            return null;
        }

        private static CategoryPack InferCategoryFromQuery(string rawQuery)
        {
            CategoryPack direct = ResolveCategory(rawQuery);
            if (direct != null) return direct;
            foreach (var pair in CategoryAliases)
            {
                if (pair.Key.Length >= 2 && rawQuery.IndexOf(pair.Key, StringComparison.OrdinalIgnoreCase) >= 0)
                {
                    CategoryPack pack;
                    if (Categories.TryGetValue(pair.Value, out pack)) return pack;
                }
            }
            return null;
        }
    }
}
