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
    public sealed class UiTextEntry
    {
        public object Component;
        public string ObjectName;
        public string ParentName;
        public object ParentKey;
        public string Text;
    }

    // Mono / IL2CPP 双运行时共享适配器：零 UnityEngine / Il2CppInterop 编译期引用，便于双运行时复用与无引擎单元测试。
    public sealed class StatHost
    {
        public delegate bool TryReadMemberFunc(object owner, MemberInfo member, out object value);
        public Func<object, string> Register;
        public Func<Type, string> RegisterType;
        public Func<object, object> Project = value => value;
        public Func<object, bool> IsAlive = value => value != null;
        public Func<MemberInfo, bool> IsField = member => member is FieldInfo && !((FieldInfo)member).IsLiteral;
        public Func<object, string> NameOf = value => null;
        public Func<object, object> ObjectIdentity = value => value;
        public Func<bool> IsNearDeadline;
        public Func<IEnumerable<object>> FindMonoBehaviours;
        public Func<IEnumerable<object>> FindScriptableObjects;
        public Func<IEnumerable<Type>> FindStaticTypes;
        public Func<IEnumerable<UiTextEntry>> FindUiTexts;
        public Func<Type, bool> IsStaticClassReady;
        public TryReadMemberFunc TryReadMember;
        public Func<object, int, List<KeyValuePair<object, object>>> TryReadDictionary;
        public Func<object, int, List<object>> TryReadList;
        public Func<object, MemberInfo, string> NativeMemberName;
    }

    // 一步式游戏数值/资源/解锁/隐藏字段定位器（POST /stats/find，4 ms 帧预算协作让出）
    public sealed class StatFinder
    {
        private sealed class ObjectIdentityComparer : IEqualityComparer<object>
        {
            public static readonly ObjectIdentityComparer Instance = new ObjectIdentityComparer();
            public new bool Equals(object x, object y)
            {
                if (ReferenceEquals(x, y)) return true;
                if (x == null || y == null) return false;
                if (x is long && y is long) return (long)x == (long)y;
                return false;
            }
            public int GetHashCode(object obj)
            {
                if (obj == null) return 0;
                if (obj is long) return ((long)obj).GetHashCode();
                return RuntimeHelpers.GetHashCode(obj);
            }
        }

        private static object IdentityOf(object obj, StatHost host)
        {
            if (obj == null) return null;
            if (host != null && host.ObjectIdentity != null)
            {
                try { return host.ObjectIdentity(obj) ?? obj; }
                catch { return obj; }
            }
            return obj;
        }

        private enum CategoryKind { Any, Numeric, FlagOrGallery, Inventory }

        private sealed class CategoryPack
        {
            public string Name;
            public CategoryKind Kind;
            public HashSet<string> Strong;
            public HashSet<string> Secondary;
            public string[] NonAsciiStrong;
            public string[] NonAsciiSecondary;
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
            public double CurrentValueRoundingTolerance;
            public bool AllowPercentScaling;
            public bool HasCurrentBool;
            public bool CurrentBool;
            public bool ExplicitlyMentionsNoiseWord;
            public int Limit;
            public int MaxDepth;
        }

        public sealed class DisplayedNumber
        {
            public string RawText;
            public double NumericValue;
            public bool IsPercent;
            public bool HasFraction;
        }

        private sealed class UiMatchCandidate
        {
            public string Text;
            public string ObjectName;
            public string ParentName;
            public DisplayedNumber Number;
        }

        private sealed class PathStep
        {
            public MemberInfo Member;
            public string NativeName;
            public bool IsKey;
            public bool IsIndex;
            public object DictKey;
            public string KeyText;
            public int Index;

            public static PathStep ForMember(MemberInfo m, string nativeName = null) { return new PathStep { Member = m, NativeName = nativeName }; }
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
            public bool IsUiNoise;
            public string ObscuredLabel;
            public string UnwrappedLabel;
            public string NativeName;
            public string MatchedVia;
            public int Score;
            public string Reason;
        }

        private const int MaxCachedSearches = 8;
        private const int MaxDictEntriesPerNode = 128;
        private const int MaxListEntriesPerNode = 32;
        private const int MaxNodesPerRoot = 256;
        private const int MaxSiblings = 8;
        private const int MaxUiMatches = 8;
        private const int MaxUiBridgeValues = 2;

        private readonly Dictionary<string, List<HitRecord>> _searches = new Dictionary<string, List<HitRecord>>(StringComparer.Ordinal);
        private readonly Queue<string> _searchOrder = new Queue<string>();
        private readonly Dictionary<Type, List<MemberInfo>> _instanceMemberCache = new Dictionary<Type, List<MemberInfo>>();
        private readonly Dictionary<Type, List<MemberInfo>> _staticMemberCache = new Dictionary<Type, List<MemberInfo>>();

        private static readonly Dictionary<string, CategoryPack> Categories = BuildCategories();
        private static readonly Dictionary<string, string> CategoryAliases = BuildCategoryAliases();
        private static readonly Dictionary<string, string[]> CategoryUiTerms = BuildCategoryUiTerms();
        private static readonly HashSet<string> RuntimeOwnerTokens = Set(
            "player", "runtime", "model", "save", "savedata", "playdata", "gamedata", "user", "userdata",
            "profile", "hero", "character", "chara", "actor", "unit", "party", "wallet", "inventory",
            "bag", "progress", "state", "status", "stats", "manager", "controller", "session", "record", "account",
            "mana", "datamgr", "datamanager", "slotmanager", "savedataoncloud", "saveoncloud", "gamestate");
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
            JSONArray uiMatches = null;
            var checkDeadline = host.IsNearDeadline ?? (() => BridgeProtocol.IsNearActiveDeadline(1000));
            var clock = Stopwatch.StartNew();
            bool narrowed = false;
            bool truncated = false;

            if (!String.IsNullOrEmpty(previousId))
            {
                List<HitRecord> previous;
                if (!_searches.TryGetValue(previousId, out previous))
                    throw new InvalidOperationException("search-id-not-found");
                narrowed = true;
                for (int i = 0; i < previous.Count; ++i)
                {
                    if (checkDeadline()) { truncated = true; break; }
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    RecheckHit(previous[i], spec, host, hits);
                }
            }
            else
            {
                var seenRoots = new HashSet<object>(ObjectIdentityComparer.Instance);

                // Stage 1: 活体 MonoBehaviour（优先级最高）
                if (!truncated && host.FindMonoBehaviours != null)
                {
                    foreach (var raw in host.FindMonoBehaviours())
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        ScanRoot(raw, "component", spec, host, seenRoots, hits, checkDeadline, ref truncated);
                        if (truncated) break;
                    }
                }

                // Stage 2: 加载中的 ScriptableObject
                if (!truncated && host.FindScriptableObjects != null)
                {
                    foreach (var raw in host.FindScriptableObjects())
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        ScanRoot(raw, "asset", spec, host, seenRoots, hits, checkDeadline, ref truncated);
                        if (truncated) break;
                    }
                }

                // Stage 3: 命中关键词的游戏静态类（先用纯元数据过滤，严禁触发无关类型的静态构造函数）
                if (!truncated)
                {
                    var staticTypes = host.FindStaticTypes != null ? host.FindStaticTypes() : DefaultStaticTypes();
                    foreach (var type in staticTypes)
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        if (type == null || !ShouldScanStaticType(type, spec, host)) continue;
                        ScanRoot(type, "static-type", spec, host, seenRoots, hits, checkDeadline, ref truncated);
                        if (truncated) break;
                    }
                }

                // Stage 4: 混淆游戏回退桥——仅在带关键词、无 currentValue、且 Stages 1-3 无可写/加密数据候选时触发
                if (!truncated && spec.HasKeywords && !spec.HasCurrentValue && host.FindUiTexts != null && !HasDataCandidate(hits) && !checkDeadline())
                {
                    var uiList = new List<UiTextEntry>();
                    try
                    {
                        foreach (var entry in host.FindUiTexts())
                        {
                            if (checkDeadline()) { truncated = true; break; }
                            if (entry != null && !String.IsNullOrEmpty(entry.Text))
                                uiList.Add(entry);
                        }
                    }
                    catch { }

                    if (uiList.Count > 0 && !truncated)
                    {
                        var matchedUi = CollectUiMatches(uiList, spec);
                        if (matchedUi.Count > 0)
                        {
                            uiMatches = new JSONArray();
                            for (int i = 0; i < matchedUi.Count; ++i)
                            {
                                var m = matchedUi[i];
                                var row = new JSONObject();
                                row["text"] = m.Text ?? "";
                                row["objectName"] = m.ObjectName ?? "";
                                row["parentName"] = m.ParentName ?? "";
                                row["extractedValue"] = m.Number.RawText ?? "";
                                row["isPercent"] = m.Number.IsPercent;
                                uiMatches.Add(row);
                            }

                            var bridgeValues = SelectBridgeNumbers(matchedUi, MaxUiBridgeValues);
                            var seenHits = new Dictionary<object, HashSet<string>>(ObjectIdentityComparer.Instance);
                            for (int i = 0; i < hits.Count; ++i)
                                TryTrackHit(seenHits, hits[i], host);

                            for (int v = 0; v < bridgeValues.Count && !truncated; ++v)
                            {
                                if (checkDeadline()) { truncated = true; break; }
                                var valueSpec = BuildValueBridgeSpec(spec, bridgeValues[v]);
                                var subHits = new List<HitRecord>();
                                var subSeen = new HashSet<object>(ObjectIdentityComparer.Instance);

                                if (host.FindMonoBehaviours != null)
                                {
                                    foreach (var raw in host.FindMonoBehaviours())
                                    {
                                        if (checkDeadline()) { truncated = true; break; }
                                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                                        ScanRoot(raw, "component", valueSpec, host, subSeen, subHits, checkDeadline, ref truncated);
                                        if (truncated) break;
                                    }
                                }

                                if (!truncated && host.FindScriptableObjects != null)
                                {
                                    foreach (var raw in host.FindScriptableObjects())
                                    {
                                        if (checkDeadline()) { truncated = true; break; }
                                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                                        ScanRoot(raw, "asset", valueSpec, host, subSeen, subHits, checkDeadline, ref truncated);
                                        if (truncated) break;
                                    }
                                }

                                if (!truncated)
                                {
                                    var staticTypes = host.FindStaticTypes != null ? host.FindStaticTypes() : DefaultStaticTypes();
                                    foreach (var type in staticTypes)
                                    {
                                        if (checkDeadline()) { truncated = true; break; }
                                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                                        if (type == null || !ShouldScanStaticType(type, valueSpec, host)) continue;
                                        ScanRoot(type, "static-type", valueSpec, host, subSeen, subHits, checkDeadline, ref truncated);
                                        if (truncated) break;
                                    }
                                }

                                for (int i = 0; i < subHits.Count; ++i)
                                {
                                    var sh = subHits[i];
                                    if (!sh.Writable && !sh.IsObscured) continue;
                                    if (sh.IsUiNoise && sh.Value is string) continue;
                                    sh.MatchedVia = "ui-label-value-bridge";
                                    if (!sh.IsUiNoise && sh.Score < 60) sh.Score = 60;
                                    else if (sh.IsUiNoise && sh.Score >= 60) sh.Score = 55;
                                    sh.Reason = String.IsNullOrEmpty(sh.Reason) ? "ui-label-value-bridge" : (sh.Reason + ", ui-label-value-bridge");
                                    if (TryTrackHit(seenHits, sh, host))
                                        hits.Add(sh);
                                }
                            }
                        }
                    }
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
            if (truncated) result["truncated"] = true;
            if (uiMatches != null && uiMatches.Count > 0) result["uiMatches"] = uiMatches;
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

        private void ScanRoot(
            object raw,
            string source,
            QuerySpec spec,
            StatHost host,
            HashSet<object> seenRoots,
            List<HitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            if (truncated || checkDeadline()) { truncated = true; return; }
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
            var rootKey = IdentityOf(root, host);
            if (!seenRoots.Add(rootKey)) return;

            var visited = new HashSet<object>(ObjectIdentityComparer.Instance);
            if (!(root is Type) && !rootType.IsValueType) visited.Add(rootKey);
            int nodeBudget = MaxNodesPerRoot;
            var path = new List<PathStep>(4);
            ScanObject(root, source, root, root is Type, path, 0, true, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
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
            List<HitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            if (truncated || nodeBudget <= 0 || current == null) return;
            if (checkDeadline()) { truncated = true; return; }
            --nodeBudget;

            var currentType = isStaticTarget ? (Type)current : current.GetType();
            if (currentType.IsEnum) return;

            var members = GetFieldMembers(currentType, isStaticTarget, host);
            var instanceOwner = isStaticTarget ? null : current;

            for (int i = 0; i < members.Count && nodeBudget > 0 && !truncated; ++i)
            {
                if ((i & 7) == 0 && checkDeadline()) { truncated = true; break; }
                var member = members[i];
                var memberName = member.Name ?? "";
                if (ShouldSkipMemberName(memberName)) continue;
                if (member.DeclaringType != null && !IsGameType(member.DeclaringType) && !currentType.IsValueType) continue;

                var declaredType = MemberType(member);
                if (declaredType == null || declaredType.IsPointer || declaredType.IsByRef || declaredType == typeof(IntPtr) || declaredType == typeof(UIntPtr)) continue;
                if (typeof(Delegate).IsAssignableFrom(declaredType) || typeof(MemberInfo).IsAssignableFrom(declaredType) || typeof(Assembly).IsAssignableFrom(declaredType)) continue;

                bool memberWritable = IsMemberWritable(member) && parentChainWritable;
                object rawVal;
                try
                {
                    if (host.TryReadMember == null || !host.TryReadMember(current, member, out rawVal))
                        rawVal = ReadMember(member, instanceOwner);
                }
                catch { continue; }

                string nativeMemberName = null;
                if (host.NativeMemberName != null)
                {
                    try { nativeMemberName = host.NativeMemberName(current, member); }
                    catch { nativeMemberName = null; }
                }

                path.Add(PathStep.ForMember(member, nativeMemberName));
                try
                {
                    InspectValue(root, source, current, memberName, rawVal, declaredType, path, depth + 1, memberWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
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
            List<HitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            if (truncated || rawVal == null) return;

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

            // 3.5 Nullable<T> 解包（System.Nullable<T> 与 Il2CppSystem.Nullable<T>）：保持路径直接指向该成员，便于读写
            object nullableInner;
            Type nullableInnerType;
            bool hasNullableValue;
            if (NullableValue.TryUnwrap(val, declaredType, out nullableInner, out nullableInnerType, out hasNullableValue))
            {
                if (!hasNullableValue || nullableInner == null) return;
                object obsDecoded;
                Type obsType;
                string obsLabel;
                if (TryDecodeObscured(nullableInner, out obsDecoded, out obsType, out obsLabel))
                {
                    EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, obsDecoded, obsType,
                        writable: false, isObscured: true, obscuredLabel: obsLabel, unwrappedLabel: null, spec: spec, hits: hits);
                }
                else if (IsPlainScalar(nullableInner.GetType()))
                {
                    if (!nullableInner.GetType().IsEnum || AllowEnumField(path, spec))
                    {
                        EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, nullableInner, nullableInner.GetType(),
                            writable: leafWritable, isObscured: false, obscuredLabel: null, unwrappedLabel: null, spec: spec, hits: hits);
                    }
                }
                return;
            }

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

            // 5. 循环引用保护（IL2CPP 按原生指针去重，Mono 按托管对象引用去重）
            if (!actualType.IsValueType && !visited.Add(IdentityOf(val, host))) return;

            // 6. Dictionary 遍历（System.Collections.IDictionary + IL2CPP 反射/原生字典）
            if (IsDictionary(val, actualType) || (declaredType != null && IsDictionary(val, declaredType)))
            {
                ScanDictionary(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                return;
            }

            // 7. 有界列表/数组遍历（跳过二进制与数学向量数组）
            if (IsTraversableList(val, actualType) || (declaredType != null && IsTraversableList(val, declaredType)))
            {
                ScanList(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                return;
            }

            // 8. 普通嵌套游戏对象/结构体
            if (IsGameType(actualType))
            {
                bool chainWritable = !actualType.IsValueType || leafWritable;
                ScanObject(root, source, val, false, path, depth, chainWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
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
            List<HitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            var idict = dictObj as IDictionary;
            if (idict != null)
            {
                bool writable = !idict.IsReadOnly;
                int seen = 0;
                foreach (DictionaryEntry entry in idict)
                {
                    if (truncated || ++seen > MaxDictEntriesPerNode || nodeBudget <= 0) break;
                    if (checkDeadline()) { truncated = true; break; }
                    if (entry.Key == null || entry.Value == null) continue;
                    var keyText = Convert.ToString(entry.Key, CultureInfo.InvariantCulture) ?? "";
                    path.Add(PathStep.ForKey(entry.Key, keyText));
                    try
                    {
                        InspectValue(root, source, dictObj, keyText, entry.Value, entry.Value.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                    }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
                return;
            }

            // 原生 IL2CPP 字典直读（绕过被裁剪的 Keys / GetEnumerator）
            if (host.TryReadDictionary != null)
            {
                var nativeEntries = host.TryReadDictionary(dictObj, MaxDictEntriesPerNode);
                if (nativeEntries != null)
                {
                    var indexer = FindIndexer(dictObj.GetType());
                    bool writable = indexer != null && indexer.CanWrite;
                    for (int i = 0; i < nativeEntries.Count && nodeBudget > 0 && !truncated; ++i)
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        var kv = nativeEntries[i];
                        if (kv.Key == null || kv.Value == null) continue;
                        var keyText = Convert.ToString(kv.Key, CultureInfo.InvariantCulture) ?? "";
                        path.Add(PathStep.ForKey(kv.Key, keyText));
                        try
                        {
                            InspectValue(root, source, dictObj, keyText, kv.Value, kv.Value.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                        }
                        finally
                        {
                            path.RemoveAt(path.Count - 1);
                        }
                    }
                    return;
                }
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
                    if (truncated || ++seen > MaxDictEntriesPerNode || nodeBudget <= 0) break;
                    if (checkDeadline()) { truncated = true; break; }
                    if (key == null) continue;
                    object val;
                    try { val = indexer.GetValue(dictObj, new[] { key }); }
                    catch { continue; }
                    if (val == null) continue;
                    var keyText = Convert.ToString(key, CultureInfo.InvariantCulture) ?? "";
                    path.Add(PathStep.ForKey(key, keyText));
                    try
                    {
                        InspectValue(root, source, dictObj, keyText, val, val.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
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
            List<HitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            var ilist = listObj as IList;
            if (ilist == null && host.TryReadList != null)
            {
                var nativeItems = host.TryReadList(listObj, MaxListEntriesPerNode);
                if (nativeItems == null) return;
                var indexer = FindIndexer(listObj.GetType());
                bool nativeWritable = indexer != null && indexer.CanWrite;
                for (int i = 0; i < nativeItems.Count && nodeBudget > 0 && !truncated; ++i)
                {
                    if (checkDeadline()) { truncated = true; break; }
                    var elem = nativeItems[i];
                    if (elem == null) continue;
                    var elemType = elem.GetType();
                    if (IsPlainScalar(elemType) && !spec.HasCurrentValue && !PathMatchesAnyKeyword(path, spec)) continue;
                    path.Add(PathStep.ForIndex(i));
                    try
                    {
                        InspectValue(root, source, listObj, i.ToString(CultureInfo.InvariantCulture), elem, elemType, path, depth + 1, nativeWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                    }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
                return;
            }
            if (ilist == null) return;
            bool writable = !ilist.IsReadOnly;
            int count = Math.Min(ilist.Count, MaxListEntriesPerNode);
            for (int i = 0; i < count && nodeBudget > 0 && !truncated; ++i)
            {
                if (checkDeadline()) { truncated = true; break; }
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
                    InspectValue(root, source, listObj, i.ToString(CultureInfo.InvariantCulture), elem, elemType, path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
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
                    current = StepGet(current, step, host);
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
                object nullableVal;
                Type nullableType;
                bool hasNullable;
                if (NullableValue.TryUnwrap(current, valueType, out nullableVal, out nullableType, out hasNullable))
                {
                    if (!hasNullable || nullableVal == null) return;
                    value = nullableVal;
                    valueType = nullableVal.GetType();
                }
                if (prev.IsObscured)
                {
                    object decoded;
                    Type decType;
                    string label;
                    if (!TryDecodeObscured(value, out decoded, out decType, out label)) return;
                    value = decoded;
                    valueType = decType;
                }

                EvaluateCandidate(prev.Root, prev.Source, parentObj, parentExcludeKey, prev.Path, value, valueType,
                    prev.Writable, prev.IsObscured, prev.ObscuredLabel, prev.UnwrappedLabel, spec, hits, isNarrowRecheck: true);
            }
            catch { }
        }

        private static object StepGet(object parent, PathStep step, StatHost host)
        {
            if (step.Member != null)
            {
                object nativeVal;
                if (host != null && host.TryReadMember != null && host.TryReadMember(parent, step.Member, out nativeVal))
                    return nativeVal;
                return ReadMember(step.Member, parent is Type ? null : parent);
            }
            if (step.IsKey)
            {
                var idict = parent as IDictionary;
                if (idict != null) return idict.Contains(step.DictKey) ? idict[step.DictKey] : null;
                if (host != null && host.TryReadDictionary != null)
                {
                    var nativeEntries = host.TryReadDictionary(parent, MaxDictEntriesPerNode);
                    if (nativeEntries != null)
                    {
                        for (int i = 0; i < nativeEntries.Count; ++i)
                        {
                            var kv = nativeEntries[i];
                            if (Equals(kv.Key, step.DictKey)) return kv.Value;
                            var kt = kv.Key == null ? "" : (Convert.ToString(kv.Key, CultureInfo.InvariantCulture) ?? "");
                            if (StringComparer.Ordinal.Equals(kt, step.KeyText)) return kv.Value;
                        }
                        return null;
                    }
                }
                var indexer = FindIndexer(parent.GetType());
                return indexer == null ? null : indexer.GetValue(parent, new[] { step.DictKey });
            }
            if (step.IsIndex)
            {
                var ilist = parent as IList;
                if (ilist != null && step.Index >= 0 && step.Index < ilist.Count) return ilist[step.Index];
                if (host != null && host.TryReadList != null && step.Index >= 0)
                {
                    var nativeItems = host.TryReadList(parent, step.Index + 1);
                    if (nativeItems != null && step.Index < nativeItems.Count) return nativeItems[step.Index];
                }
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
            string effectiveNativeName = path.Count > 0 ? path[path.Count - 1].NativeName : null;
            if (!String.IsNullOrEmpty(unwrappedLabel) && path.Count >= 2)
            {
                effectiveName = path[path.Count - 2].MatchName;
                if (!String.IsNullOrEmpty(path[path.Count - 2].NativeName))
                    effectiveNativeName = path[path.Count - 2].NativeName;
            }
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
                bool matchedViaNative = false;
                if (!String.IsNullOrEmpty(effectiveNativeName))
                {
                    string nativeToken;
                    int nativeScore = ScoreNameAgainstSpec(effectiveNativeName, spec, out nativeToken);
                    if (nativeScore > nameScore)
                    {
                        nameScore = nativeScore;
                        matchedToken = nativeToken;
                        matchedViaNative = true;
                    }
                }
                if (nameScore > 0)
                {
                    keywordMatched = true;
                    score += nameScore;
                    reasons.Add((matchedViaNative ? "native-member-match:" : (String.IsNullOrEmpty(unwrappedLabel) ? "member-match:" : "path-match:")) + matchedToken);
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
                        if (!String.IsNullOrEmpty(path[i].NativeName))
                        {
                            string ntok;
                            int nativeAncScore = ScoreNameAgainstSpec(path[i].NativeName, spec, out ntok);
                            if (nativeAncScore > ancScore) { ancScore = nativeAncScore; tok = ntok; }
                        }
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

            bool isUiNoise = false;

            // 字段名带 UI 文本后缀（如 moneyText / hpLabel）
            if (HasAnyToken(effectiveTokens, UiMemberSuffixTokens) && !spec.ExplicitlyMentionsNoiseWord)
            {
                isUiNoise = true;
                if (!reasons.Contains("ui-text-penalty"))
                {
                    score -= 35;
                    reasons.Add("ui-text-penalty");
                }
            }

            // 7. UI / View / Panel / Renderer 类型降权
            if (HasAnyToken(rootTypeTokens, UiTypeTokens) && !spec.ExplicitlyMentionsNoiseWord)
            {
                if (!isRuntimeOwner) isUiNoise = true;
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
                IsUiNoise = isUiNoise,
                ObscuredLabel = obscuredLabel,
                UnwrappedLabel = unwrappedLabel,
                NativeName = effectiveNativeName,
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
            if (!String.IsNullOrEmpty(hit.NativeName)) row["nativeName"] = hit.NativeName;
            row["value"] = hit.ValueText ?? "";
            row["valueType"] = hit.ValueTypeName ?? "";
            row["writable"] = hit.Writable;
            row["score"] = hit.Score;
            row["reason"] = hit.Reason ?? "";
            if (!String.IsNullOrEmpty(hit.MatchedVia)) row["matchedVia"] = hit.MatchedVia;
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
                try
                {
                    if (host.TryReadMember == null || !host.TryReadMember(owner, m, out val))
                        val = ReadMember(m, target);
                }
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
                object nullableVal;
                Type nullableType;
                bool hasNullable;
                if (NullableValue.TryUnwrap(val, val.GetType(), out nullableVal, out nullableType, out hasNullable))
                {
                    if (!hasNullable || nullableVal == null || !IsPlainScalar(nullableVal.GetType()) || nullableVal.GetType().IsEnum) return false;
                    var ns = FormatValue(nullableVal);
                    if (ns.Length <= 64) { text = ns; return true; }
                    return false;
                }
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
            if (TypeSearch.ExcludedFromValueScan(asmName)) return false;

            var staticMembers = GetFieldMembers(type, true, host);
            if (staticMembers.Count == 0) return false;

            bool staticReady = host.IsStaticClassReady == null || host.IsStaticClassReady(type);

            if (spec.HasKeywords)
            {
                if (host.IsStaticClassReady != null && !staticReady) return false;
                string tok;
                if (ScoreNameAgainstSpec(type.Name, spec, out tok) > 0) return true;
                bool hasRenamedField = false;
                for (int i = 0; i < staticMembers.Count; ++i)
                {
                    var m = staticMembers[i];
                    var mn = m.Name ?? "";
                    if (mn.StartsWith("field_Public_", StringComparison.Ordinal) || mn.StartsWith("field_Private_", StringComparison.Ordinal))
                        hasRenamedField = true;
                    if (ScoreNameAgainstSpec(mn, spec, out tok) > 0) return true;
                    if (host.NativeMemberName != null && staticReady)
                    {
                        string nativeName = null;
                        try { nativeName = host.NativeMemberName(type, m); }
                        catch { nativeName = null; }
                        if (!String.IsNullOrEmpty(nativeName) && ScoreNameAgainstSpec(nativeName, spec, out tok) > 0) return true;
                    }
                    // 单例静态字段：只查该目标类型的元数据成员名，不读取字段值
                    var mt = MemberType(m);
                    if (mt != null && IsGameType(mt) && !mt.IsEnum && !IsPlainScalar(mt) && !IsUnityObjectType(mt))
                    {
                        var instMembers = GetFieldMembers(mt, false, host);
                        for (int j = 0; j < instMembers.Count; ++j)
                        {
                            var imn = instMembers[j].Name ?? "";
                            if (imn.StartsWith("field_Public_", StringComparison.Ordinal) || imn.StartsWith("field_Private_", StringComparison.Ordinal))
                                hasRenamedField = true;
                            if (ScoreNameAgainstSpec(imn, spec, out tok) > 0) return true;
                        }
                    }
                }
                // IL2CPP 原生字段名（如 SaveDataOnCloud+Data 的日文字段 paraコイン / para好感度）藏在深层嵌套类或重命名字段下，
                // 在类已初始化（staticReady，零休眠 .cctor 风险）时放行 RuntimeOwnerTokens 或含 field_Public_/field_Private_ 的静态宿主。
                if (staticReady && (host.NativeMemberName != null || hasRenamedField))
                {
                    if (hasRenamedField || HasAnyToken(Tokenize(type.Name), RuntimeOwnerTokens))
                        return true;
                }
                return false;
            }

            // 纯按 currentValue 搜索：
            // IL2CPP 若宿主提供 IsStaticClassReady（已初始化判定，零 .cctor 风险），允许扫描全部已初始化游戏静态类（含混淆类名）
            if (host.IsStaticClassReady != null)
                return staticReady;

            // Mono 回退：仅扫有 singleton 提示、明确运行时数据名或含混淆静态字段名的类，避免唤醒休眠类型的 .cctor
            var hints = TypeSearch.Hints(type);
            for (int i = 0; i < hints.Count; ++i)
                if ((hints[i].Value ?? "").StartsWith("singleton:", StringComparison.Ordinal)) return true;
            if (HasAnyToken(Tokenize(type.Name), RuntimeOwnerTokens)) return true;
            for (int i = 0; i < staticMembers.Count; ++i)
            {
                var mn = staticMembers[i].Name ?? "";
                if (mn.StartsWith("field_", StringComparison.Ordinal)) return true;
            }
            return false;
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
            int maxDepth = args != null && args["maxDepth"].AsInt > 0 ? Math.Max(1, Math.Min(args["maxDepth"].AsInt, 6)) : 5;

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

            bool allowPercentScaling = false;
            string numericCore = rawValue;
            if (hasCurrentValue && (rawValue.EndsWith("%", StringComparison.Ordinal) || rawValue.EndsWith("\uFF05", StringComparison.Ordinal)))
            {
                var stripped = rawValue.Substring(0, rawValue.Length - 1).Trim();
                if (stripped.Length > 0)
                {
                    allowPercentScaling = true;
                    numericCore = stripped;
                }
            }

            double numVal = 0;
            bool hasNum = hasCurrentValue && Double.TryParse(numericCore, NumberStyles.Float, CultureInfo.InvariantCulture, out numVal) && !Double.IsNaN(numVal) && !Double.IsInfinity(numVal);
            decimal decVal = 0;
            bool hasDec = hasCurrentValue && Decimal.TryParse(numericCore, NumberStyles.Float, CultureInfo.InvariantCulture, out decVal);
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

            bool hasFraction = numericCore.IndexOf('.') >= 0 || numericCore.IndexOf('e') >= 0 || numericCore.IndexOf('E') >= 0;
            double roundingTol = ComputeDecimalRoundingTolerance(numericCore);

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
                CurrentValueHasFraction = hasFraction,
                CurrentValueRoundingTolerance = roundingTol,
                AllowPercentScaling = allowPercentScaling,
                HasCurrentBool = hasBool,
                CurrentBool = boolVal,
                ExplicitlyMentionsNoiseWord = mentionsNoise,
                Limit = limit,
                MaxDepth = maxDepth
            };
        }

        private static double ComputeDecimalRoundingTolerance(string rawValue)
        {
            if (String.IsNullOrEmpty(rawValue)) return 0.0;
            if (rawValue.IndexOf('e') >= 0 || rawValue.IndexOf('E') >= 0) return 0.0;
            var dot = rawValue.IndexOf('.');
            if (dot < 0 || dot >= rawValue.Length - 1) return 0.0;
            int digits = 0;
            for (int i = dot + 1; i < rawValue.Length; ++i)
            {
                if (!Char.IsDigit(rawValue[i])) return 0.0;
                ++digits;
            }
            if (digits <= 0 || digits > 6) return 0.0;
            return 0.5 * Math.Pow(10.0, -digits);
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
                double baseTol = Math.Abs(spec.CurrentNumber) < 1.0
                    ? Math.Max(1e-4, Math.Abs(spec.CurrentNumber) * 1e-2)
                    : Math.Max(0.01, Math.Abs(spec.CurrentNumber) * 1e-3);
                double tol = Math.Max(baseTol, spec.CurrentValueRoundingTolerance);
                if (diff <= tol) { approx = true; return true; }

                // 百分比双向比例匹配（例如 "37.7%" 同时匹配 37.7 ± 0.05 与 0.377 ± 0.0005）
                if (spec.AllowPercentScaling)
                {
                    double ratioTarget = spec.CurrentNumber / 100.0;
                    double ratioDiff = Math.Abs(actual - ratioTarget);
                    if (ratioDiff <= 1e-6) { exact = true; return true; }
                    double ratioBaseTol = Math.Max(1e-4, Math.Abs(ratioTarget) * 1e-3);
                    double scaledRoundingTol = spec.CurrentValueRoundingTolerance > 0.0
                        ? (spec.CurrentValueRoundingTolerance / 100.0)
                        : (Math.Abs(spec.CurrentNumber) >= 1.0 ? 0.005 : 0.0);
                    double ratioTol = Math.Max(ratioBaseTol, scaledRoundingTol);
                    if (ratioDiff <= ratioTol) { approx = true; return true; }
                }
                return false;
            }

            // 整数 / decimal：严格数值相等（允许 "100.0" 匹配整数 100，不允许 76 匹配 75.0；百分比同时允许 100% 匹配 1 / 0.5m 等）
            if (spec.HasCurrentDecimal)
            {
                try
                {
                    decimal actualDec = Convert.ToDecimal(value, CultureInfo.InvariantCulture);
                    if (actualDec == spec.CurrentDecimal) { exact = true; return true; }
                    if (spec.AllowPercentScaling && actualDec == spec.CurrentDecimal / 100m) { exact = true; return true; }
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
                if (best == 0 && !String.IsNullOrEmpty(spec.RawQuery)
                    && (spec.RawQuery.Length >= 3 || (HasNonAscii(spec.RawQuery) && spec.RawQuery.Length >= 2))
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
                    // 日文/中文复合原生字段名（如 "現在コイン"、"妹好感度"）：对非 ASCII 词做子串匹配
                    if (best == 0 && HasNonAscii(lowerFull))
                    {
                        if (cat.NonAsciiStrong != null)
                        {
                            for (int i = 0; i < cat.NonAsciiStrong.Length; ++i)
                            {
                                var term = cat.NonAsciiStrong[i];
                                if (lowerFull.IndexOf(term, StringComparison.Ordinal) >= 0)
                                {
                                    best = 30;
                                    matchedToken = term;
                                    break;
                                }
                            }
                        }
                        if (best == 0 && cat.NonAsciiSecondary != null)
                        {
                            for (int i = 0; i < cat.NonAsciiSecondary.Length; ++i)
                            {
                                var term = cat.NonAsciiSecondary[i];
                                if (lowerFull.IndexOf(term, StringComparison.Ordinal) >= 0)
                                {
                                    best = 20;
                                    matchedToken = term;
                                    break;
                                }
                            }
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
                if (!String.IsNullOrEmpty(path[i].NativeName) && ScoreNameAgainstSpec(path[i].NativeName, spec, out tok) > 0) return true;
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
                        || (Char.IsDigit(prev) != Char.IsDigit(c))
                        || ((prev <= 127) != (c <= 127));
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
            if (full.StartsWith("System.", StringComparison.Ordinal)
                || full.StartsWith("Microsoft.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppSystem.", StringComparison.Ordinal)
                || full.StartsWith("UnityEngine.", StringComparison.Ordinal)
                || full.StartsWith("Unity.", StringComparison.Ordinal)
                || full.StartsWith("TMPro.", StringComparison.Ordinal)
                || full.StartsWith("BepInEx.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppInterop.", StringComparison.Ordinal)
                || full.StartsWith("SimpleJSON.", StringComparison.Ordinal)
                || full.StartsWith("UnityTools.", StringComparison.Ordinal))
                return false;
            var asmName = type.Assembly != null ? (type.Assembly.GetName().Name ?? "") : "";
            return !TypeSearch.ExcludedFromValueScan(asmName);
        }

        private static bool IsDictionary(object val, Type type)
        {
            if (val is IDictionary) return true;
            var full = type.FullName ?? "";
            return full.Contains("Dictionary`2") && (type.GetProperty("Keys", BindingFlags.Instance | BindingFlags.Public) != null || full.StartsWith("Il2CppSystem.Collections.Generic.Dictionary`2", StringComparison.Ordinal));
        }

        private static bool IsTraversableList(object val, Type type)
        {
            var full = type.FullName ?? "";
            if (!(val is IList) && !full.StartsWith("Il2CppSystem.Collections.Generic.List`", StringComparison.Ordinal)) return false;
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
                        "dollar", "dollars", "jewel", "jewels", "medal", "medals", "ticket", "tickets", "bank", "bankgold",
                        "コイン", "お金", "所持金", "ゴールド", "マネー"),
                    Secondary = Set("token", "tokens", "point", "points", "pt", "pts", "silver", "copper", "soul", "souls", "stone", "stones", "ishi", "ポイント")
                },
                new CategoryPack
                {
                    Name = "hp",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "hp", "health", "life", "hitpoint", "hitpoints", "maxhp", "curhp", "currenthp", "nowhp",
                        "tairyoku", "seimei", "inochi", "inoti", "体力", "生命"),
                    Secondary = Set("vitality", "vit", "shield", "armor", "armour", "barrier", "durability", "heart", "hearts")
                },
                new CategoryPack
                {
                    Name = "mp",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "mp", "mana", "magicpoint", "magicpoints", "maxmp", "curmp", "currentmp", "nowmp",
                        "sp", "skillpoint", "skillpoints", "maryoku", "mahou", "mahouyoku", "魔力", "スキル"),
                    Secondary = Set("magic", "spirit", "chakra", "ether", "ki", "psyche", "focus", "ep", "魔法")
                },
                new CategoryPack
                {
                    Name = "stamina",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "stamina", "energy", "fatigue", "endurance", "vigor", "hunger", "satiety", "actionpoint", "actionpoints",
                        "sutamina", "genki", "hirou", "kiryoku", "manpuku", "kufuku", "suimin",
                        "体力", "気力", "スタミナ", "元気"),
                    Secondary = Set("tired", "tiredness", "thirst", "sleep", "sleepiness", "rest", "ap", "bp", "fuel", "boost", "oxygen", "breath", "dash")
                },
                new CategoryPack
                {
                    Name = "ammo",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "ammo", "ammunition", "bullet", "bullets", "magazine", "mag", "clip", "shell", "shells",
                        "cartridge", "arrow", "arrows", "bolt", "bolts", "grenade", "grenades", "bomb", "bombs",
                        "missile", "missiles", "tama", "danyaku", "zandan", "juudan", "bakudan", "残弾", "弾薬"),
                    Secondary = Set("round", "rounds", "reload", "loaded", "reserve", "shot", "shots", "charge", "charges", "ya")
                },
                new CategoryPack
                {
                    Name = "level",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "level", "lvl", "lv", "rank", "grade", "tier", "reberu", "ranku", "dan", "レベル"),
                    Secondary = Set("stage", "floor", "prestige", "ascension", "awakening", "limitbreak", "star", "stars")
                },
                new CategoryPack
                {
                    Name = "exp",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "exp", "xp", "experience", "keiken", "keikenchi", "keikenti", "nextexp", "totalexp", "curexp", "currentexp", "needexp", "skillexp",
                        "経験値", "経験"),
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
                        "kougeki", "bougyo", "subayasa", "chikara", "tikara", "kashikosa", "chiryoku", "nouryoku", "suteetasu",
                        "スキル", "ポイント", "体力", "気力", "攻撃", "防御", "ステータス", "能力"),
                    Secondary = Set("pow", "power", "res", "resist", "resistance", "eva", "evasion", "acc", "accuracy", "param", "params", "attribute", "attributes", "ability", "jump", "damage", "un", "経験値", "レベル", "日数")
                },
                new CategoryPack
                {
                    Name = "inventory",
                    Kind = CategoryKind.Inventory,
                    Strong = Set(
                        "inventory", "inv", "item", "items", "bag", "bags", "pouch", "backpack", "storage", "warehouse",
                        "equip", "equipment", "weapon", "weapons", "material", "materials", "potion", "potions", "consumable", "consumables",
                        "keyitem", "keyitems", "aitemu", "mochimono", "motimono", "soubi", "buki", "bougu", "sozai", "dougu", "shoji", "syoji", "kaban", "souko",
                        "アイテム", "持ち物"),
                    Secondary = Set("slot", "slots", "owned", "possession", "possessions", "quantity", "qty", "stock", "box", "stash", "pack", "kazu", "kosuu", "fukuro")
                },
                new CategoryPack
                {
                    Name = "gallery",
                    Kind = CategoryKind.FlagOrGallery,
                    Strong = Set(
                        "gallery", "cg", "cgs", "recollection", "recollections", "album", "archive", "encyclopedia", "compendium", "bestiary",
                        "zukan", "kaisou", "kaisouroku", "gyararii", "gararii", "omake", "hscene", "hscenes", "replay", "replays", "unlock", "unlocked", "unlocks",
                        "ギャラリー", "回想", "図鑑"),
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
                        "kizuna", "shinrai", "sinrai", "inran", "inrando", "kaikan", "koufun", "jujun", "kairaku", "hatsujou", "hatujou",
                        "好感度", "好感", "親密度", "開発度", "愛情"),
                    Secondary = Set("relationship", "romance", "heart", "hearts", "charm", "mood", "pleasure", "desire", "rapport", "chujitsu", "親密")
                },
                new CategoryPack
                {
                    Name = "flags",
                    Kind = CategoryKind.FlagOrGallery,
                    Strong = Set(
                        "flag", "flags", "switch", "switches", "quest", "quests", "mission", "missions",
                        "progress", "progression", "story", "chapter", "cleared", "achievement", "achievements", "trophy", "trophies",
                        "furagu", "suicchi", "shinkou", "sinkou", "kuesuto", "kuria", "tassei", "kaihou", "jisseki", "shougou",
                        "フラグ", "進捗"),
                    Secondary = Set("event", "events", "ibento", "trigger", "triggered", "complete", "completed", "finished", "done", "unlocked", "opened", "visited", "phase", "step", "clear", "route", "routes")
                },
                new CategoryPack
                {
                    Name = "time",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "time", "day", "days", "date", "hour", "hours", "minute", "minutes", "clock", "calendar",
                        "week", "weekday", "month", "year", "season", "turn", "turns", "timer", "countdown", "playtime",
                        "jikan", "zikan", "nichiji", "nitiji", "nichi", "niti", "youbi", "taimu", "taimaa", "asa", "hiru", "yuugata", "yoru",
                        "日数", "時間", "日付"),
                    Secondary = Set("second", "seconds", "period", "phase", "morning", "noon", "evening", "night", "dawn", "dusk", "elapsed", "keika", "tsuki", "tuki", "toshi", "tosi", "shuu", "syuu", "kikan", "hi")
                }
            };

            var map = new Dictionary<string, CategoryPack>(StringComparer.OrdinalIgnoreCase);
            for (int i = 0; i < packs.Length; ++i)
            {
                var p = packs[i];
                p.NonAsciiStrong = ExtractNonAsciiTerms(p.Strong);
                p.NonAsciiSecondary = ExtractNonAsciiTerms(p.Secondary);
                map[p.Name] = p;
            }
            return map;
        }

        private static string[] ExtractNonAsciiTerms(HashSet<string> source)
        {
            if (source == null || source.Count == 0) return null;
            var list = new List<string>();
            foreach (var item in source)
                if (!String.IsNullOrEmpty(item) && item.Length >= 2 && HasNonAscii(item))
                    list.Add(item.ToLowerInvariant());
            return list.Count == 0 ? null : list.ToArray();
        }

        // ---- Stage 4: UI 文本标签 → 数值 → 混淆字段桥接辅助 ----

        private static bool HasDataCandidate(List<HitRecord> hits)
        {
            for (int i = 0; i < hits.Count; ++i)
            {
                var h = hits[i];
                if (h.IsObscured) return true;
                if (h.Writable && !h.IsUiNoise) return true;
            }
            return false;
        }

        private static bool TryTrackHit(Dictionary<object, HashSet<string>> seenHits, HitRecord hit, StatHost host)
        {
            var rootKey = IdentityOf(hit.Root, host);
            if (rootKey == null) return true;
            HashSet<string> paths;
            if (!seenHits.TryGetValue(rootKey, out paths))
            {
                paths = new HashSet<string>(StringComparer.Ordinal);
                seenHits[rootKey] = paths;
            }
            var sb = new StringBuilder();
            for (int i = 0; i < hit.Path.Count; ++i)
            {
                if (i > 0) sb.Append('.');
                var step = hit.Path[i];
                if (step.Member != null) sb.Append(step.Member.Name ?? "");
                else if (step.IsKey) sb.Append("[k:").Append(step.KeyText ?? "").Append(']');
                else sb.Append("[i:").Append(step.Index.ToString(CultureInfo.InvariantCulture)).Append(']');
            }
            return paths.Add(sb.ToString());
        }

        private static QuerySpec BuildValueBridgeSpec(QuerySpec baseSpec, DisplayedNumber num)
        {
            decimal decVal = 0m;
            bool hasDec = Decimal.TryParse(num.RawText, NumberStyles.Float, CultureInfo.InvariantCulture, out decVal);
            return new QuerySpec
            {
                Category = baseSpec.Category,
                QueryTokens = new HashSet<string>(StringComparer.OrdinalIgnoreCase),
                RawQuery = "",
                HasKeywords = false,
                HasCurrentValue = true,
                CurrentValueText = num.IsPercent ? (num.RawText + "%") : num.RawText,
                HasCurrentNumber = true,
                CurrentNumber = num.NumericValue,
                HasCurrentDecimal = hasDec,
                CurrentDecimal = decVal,
                CurrentValueHasFraction = num.HasFraction,
                CurrentValueRoundingTolerance = ComputeDecimalRoundingTolerance(num.RawText),
                AllowPercentScaling = num.IsPercent,
                HasCurrentBool = false,
                CurrentBool = false,
                ExplicitlyMentionsNoiseWord = baseSpec.ExplicitlyMentionsNoiseWord,
                Limit = baseSpec.Limit,
                MaxDepth = baseSpec.MaxDepth
            };
        }

        private static List<UiMatchCandidate> CollectUiMatches(List<UiTextEntry> entries, QuerySpec spec)
        {
            var results = new List<UiMatchCandidate>();
            var byParent = new Dictionary<object, List<UiTextEntry>>(ObjectIdentityComparer.Instance);
            for (int i = 0; i < entries.Count; ++i)
            {
                var e = entries[i];
                if (e.ParentKey == null) continue;
                List<UiTextEntry> group;
                if (!byParent.TryGetValue(e.ParentKey, out group))
                {
                    group = new List<UiTextEntry>(4);
                    byParent[e.ParentKey] = group;
                }
                group.Add(e);
            }

            var dedup = new HashSet<string>(StringComparer.Ordinal);
            for (int i = 0; i < entries.Count && results.Count < MaxUiMatches; ++i)
            {
                var entry = entries[i];
                if (!MatchesUiEntry(entry, spec)) continue;

                var nums = ExtractDisplayedNumbers(entry.Text);
                if (nums.Count > 0)
                {
                    var cleanText = StripRichTextTags(entry.Text).Trim();
                    for (int n = 0; n < nums.Count && results.Count < MaxUiMatches; ++n)
                    {
                        var num = nums[n];
                        var objName = entry.ObjectName ?? "";
                        var parentName = entry.ParentName ?? "";
                        var key = num.RawText + "|" + (num.IsPercent ? "1" : "0") + "|" + parentName + "|" + objName;
                        if (!dedup.Add(key)) continue;
                        results.Add(new UiMatchCandidate
                        {
                            Text = cleanText,
                            ObjectName = objName,
                            ParentName = parentName,
                            Number = num
                        });
                    }
                    continue;
                }

                // 纯标签无数字（如 "好感度"）：配对同父节点下的兄弟文本（如 "37.7%"）
                if (entry.ParentKey == null) continue;
                List<UiTextEntry> siblings;
                if (!byParent.TryGetValue(entry.ParentKey, out siblings)) continue;
                var labelClean = StripRichTextTags(entry.Text).Trim();
                for (int s = 0; s < siblings.Count && results.Count < MaxUiMatches; ++s)
                {
                    var sib = siblings[s];
                    if (ReferenceEquals(sib, entry)) continue;
                    var sibNums = ExtractDisplayedNumbers(sib.Text);
                    if (sibNums.Count == 0) continue;
                    var sibClean = StripRichTextTags(sib.Text).Trim();
                    var combinedText = labelClean.Length > 0 ? (labelClean + " " + sibClean) : sibClean;
                    var objName = !String.IsNullOrEmpty(sib.ObjectName) ? sib.ObjectName : (entry.ObjectName ?? "");
                    var parentName = !String.IsNullOrEmpty(entry.ParentName) ? entry.ParentName : (sib.ParentName ?? "");
                    for (int n = 0; n < sibNums.Count && results.Count < MaxUiMatches; ++n)
                    {
                        var num = sibNums[n];
                        var key = num.RawText + "|" + (num.IsPercent ? "1" : "0") + "|" + parentName + "|" + objName;
                        if (!dedup.Add(key)) continue;
                        results.Add(new UiMatchCandidate
                        {
                            Text = combinedText,
                            ObjectName = objName,
                            ParentName = parentName,
                            Number = num
                        });
                    }
                }
            }
            return results;
        }

        private static List<DisplayedNumber> SelectBridgeNumbers(List<UiMatchCandidate> matches, int maxCount)
        {
            var unique = new List<DisplayedNumber>();
            var priorities = new List<int>();
            var seen = new HashSet<string>(StringComparer.Ordinal);

            for (int i = 0; i < matches.Count; ++i)
            {
                var num = matches[i].Number;
                var key = num.RawText + (num.IsPercent ? "%" : "");
                if (!seen.Add(key)) continue;

                int prio = 0;
                double abs = Math.Abs(num.NumericValue);
                if (num.IsPercent && abs > 0.0) prio += 30;
                if (num.HasFraction && abs > 0.0) prio += 25;
                if (abs >= 10.0) prio += 20;
                else if (abs > 0.0 && Math.Abs(abs - 1.0) > 1e-6) prio += 10;
                else if (Math.Abs(abs - 1.0) <= 1e-6) prio += 2;

                unique.Add(num);
                priorities.Add(prio);
            }

            var picked = new List<DisplayedNumber>(Math.Min(maxCount, unique.Count));
            var used = new bool[unique.Count];
            for (int k = 0; k < maxCount && k < unique.Count; ++k)
            {
                int bestIdx = -1;
                int bestPrio = Int32.MinValue;
                for (int i = 0; i < unique.Count; ++i)
                {
                    if (used[i]) continue;
                    if (priorities[i] > bestPrio)
                    {
                        bestPrio = priorities[i];
                        bestIdx = i;
                    }
                }
                if (bestIdx < 0) break;
                used[bestIdx] = true;
                picked.Add(unique[bestIdx]);
            }
            return picked;
        }

        private static bool HasNonAscii(string s)
        {
            if (String.IsNullOrEmpty(s)) return false;
            for (int i = 0; i < s.Length; ++i)
                if (s[i] > 127) return true;
            return false;
        }

        private static bool MatchesUiEntry(UiTextEntry entry, QuerySpec spec)
        {
            if (entry == null) return false;
            var cleanText = StripRichTextTags(entry.Text ?? "");
            var objName = entry.ObjectName ?? "";
            var parentName = entry.ParentName ?? "";

            // 1. 原始查询词直接匹配（保留中文/日文原词如 "好感度"、"所持金"）
            if (!String.IsNullOrEmpty(spec.RawQuery))
            {
                bool rawNonAscii = HasNonAscii(spec.RawQuery);
                if (rawNonAscii || spec.RawQuery.Length >= 3)
                {
                    if (ContainsIgnoreCase(cleanText, spec.RawQuery)
                        || ContainsIgnoreCase(objName, spec.RawQuery)
                        || ContainsIgnoreCase(parentName, spec.RawQuery))
                        return true;
                }
            }

            // 预分词一次，供所有 ASCII token 与分类强词复用
            var tokens = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            AddTokens(tokens, cleanText);
            AddTokens(tokens, objName);
            AddTokens(tokens, parentName);

            // 2. QueryTokens 匹配
            foreach (var qtok in spec.QueryTokens)
            {
                if (String.IsNullOrEmpty(qtok)) continue;
                if (tokens.Contains(qtok)) return true;
                if (HasNonAscii(qtok) && qtok.Length >= 2
                    && (ContainsIgnoreCase(cleanText, qtok) || ContainsIgnoreCase(objName, qtok) || ContainsIgnoreCase(parentName, qtok)))
                    return true;
            }

            // 3. 分类 UI 词表 + 分类强词匹配
            if (spec.Category != null)
            {
                string[] uiTerms;
                if (CategoryUiTerms.TryGetValue(spec.Category.Name, out uiTerms))
                {
                    for (int i = 0; i < uiTerms.Length; ++i)
                    {
                        var term = uiTerms[i];
                        if (HasNonAscii(term))
                        {
                            if (ContainsIgnoreCase(cleanText, term) || ContainsIgnoreCase(objName, term) || ContainsIgnoreCase(parentName, term))
                                return true;
                        }
                        else if (tokens.Contains(term))
                        {
                            return true;
                        }
                    }
                }

                foreach (var tok in tokens)
                {
                    if (spec.Category.Strong.Contains(tok)) return true;
                }
            }

            return false;
        }

        private static bool ContainsIgnoreCase(string haystack, string needle)
        {
            return !String.IsNullOrEmpty(haystack) && !String.IsNullOrEmpty(needle)
                && haystack.IndexOf(needle, StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static void AddTokens(HashSet<string> target, string text)
        {
            if (String.IsNullOrEmpty(text)) return;
            var list = Tokenize(text);
            for (int i = 0; i < list.Count; ++i) target.Add(list[i]);
        }

        internal static string StripRichTextTags(string text)
        {
            if (String.IsNullOrEmpty(text) || text.IndexOf('<') < 0) return text ?? "";
            var sb = new StringBuilder(text.Length);
            int i = 0;
            while (i < text.Length)
            {
                if (text[i] == '<')
                {
                    int close = text.IndexOf('>', i + 1);
                    if (close > i && close - i <= 64)
                    {
                        i = close + 1;
                        continue;
                    }
                }
                sb.Append(text[i]);
                ++i;
            }
            return sb.ToString();
        }

        private static bool TryNormalizeDigit(char c, out char asciiDigit)
        {
            if (c >= '0' && c <= '9') { asciiDigit = c; return true; }
            if (c >= '\uFF10' && c <= '\uFF19') { asciiDigit = (char)('0' + (c - '\uFF10')); return true; }
            asciiDigit = '\0';
            return false;
        }

        public static List<DisplayedNumber> ExtractDisplayedNumbers(string text)
        {
            var result = new List<DisplayedNumber>();
            if (String.IsNullOrEmpty(text)) return result;
            var clean = StripRichTextTags(text);
            var sb = new StringBuilder(32);

            int i = 0;
            int len = clean.Length;
            while (i < len)
            {
                char d;
                if (!TryNormalizeDigit(clean[i], out d))
                {
                    ++i;
                    continue;
                }

                sb.Length = 0;
                if (i > 0 && clean[i - 1] == '-' && (i == 1 || !Char.IsLetterOrDigit(clean[i - 2])))
                    sb.Append('-');

                bool hasDot = false;
                while (i < len)
                {
                    if (TryNormalizeDigit(clean[i], out d))
                    {
                        sb.Append(d);
                        ++i;
                        continue;
                    }
                    // 千分位逗号（例如 29,040）
                    char d1, d2, d3, d4;
                    if (!hasDot && clean[i] == ',' && i + 3 < len
                        && TryNormalizeDigit(clean[i + 1], out d1)
                        && TryNormalizeDigit(clean[i + 2], out d2)
                        && TryNormalizeDigit(clean[i + 3], out d3)
                        && (i + 4 >= len || !TryNormalizeDigit(clean[i + 4], out d4)))
                    {
                        ++i;
                        continue;
                    }
                    // 小数点（半角或全角）
                    char nextD;
                    if (!hasDot && (clean[i] == '.' || clean[i] == '\uFF0E') && i + 1 < len && TryNormalizeDigit(clean[i + 1], out nextD))
                    {
                        hasDot = true;
                        sb.Append('.');
                        ++i;
                        continue;
                    }
                    break;
                }

                bool isPercent = false;
                int p = i;
                if (p < len && clean[p] == ' ') ++p;
                if (p < len && (clean[p] == '%' || clean[p] == '\uFF05'))
                {
                    isPercent = true;
                    i = p + 1;
                }

                var rawText = sb.ToString();
                double numVal;
                if (Double.TryParse(rawText, NumberStyles.Float, CultureInfo.InvariantCulture, out numVal)
                    && !Double.IsNaN(numVal) && !Double.IsInfinity(numVal))
                {
                    result.Add(new DisplayedNumber
                    {
                        RawText = rawText,
                        NumericValue = numVal,
                        IsPercent = isPercent,
                        HasFraction = hasDot
                    });
                }
            }
            return result;
        }

        private static Dictionary<string, string> BuildCategoryAliases()
        {
            return new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
            {
                ["gold"] = "currency", ["money"] = "currency", ["coin"] = "currency", ["coins"] = "currency", ["cash"] = "currency",
                ["金币"] = "currency", ["金钱"] = "currency", ["钱"] = "currency", ["货币"] = "currency", ["钻石"] = "currency",
                ["お金"] = "currency", ["所持金"] = "currency", ["残高"] = "currency", ["コイン"] = "currency", ["ゴールド"] = "currency", ["マネー"] = "currency",
                ["health"] = "hp", ["life"] = "hp", ["血"] = "hp", ["血量"] = "hp", ["生命"] = "hp", ["生命值"] = "hp",
                ["mana"] = "mp", ["sp"] = "mp", ["蓝"] = "mp", ["蓝量"] = "mp", ["魔力"] = "mp", ["魔法"] = "mp",
                ["energy"] = "stamina", ["体力"] = "stamina", ["精力"] = "stamina", ["耐力"] = "stamina", ["饥饿"] = "stamina", ["スタミナ"] = "stamina", ["気力"] = "stamina",
                ["bullet"] = "ammo", ["bullets"] = "ammo", ["子弹"] = "ammo", ["弹药"] = "ammo", ["残弾"] = "ammo",
                ["lv"] = "level", ["lvl"] = "level", ["等级"] = "level", ["レベル"] = "level",
                ["xp"] = "exp", ["experience"] = "exp", ["经验"] = "exp", ["经验值"] = "exp", ["経験値"] = "exp",
                ["stat"] = "stats", ["attack"] = "stats", ["defense"] = "stats", ["属性"] = "stats", ["攻击"] = "stats", ["防御"] = "stats", ["攻撃"] = "stats", ["スキル"] = "stats", ["ポイント"] = "stats",
                ["item"] = "inventory", ["items"] = "inventory", ["bag"] = "inventory", ["道具"] = "inventory", ["背包"] = "inventory", ["物品"] = "inventory", ["持ち物"] = "inventory", ["アイテム"] = "inventory",
                ["cg"] = "gallery", ["unlock"] = "gallery", ["图鉴"] = "gallery", ["回想"] = "gallery", ["画廊"] = "gallery", ["全cg"] = "gallery", ["ギャラリー"] = "gallery",
                ["love"] = "affection", ["favor"] = "affection", ["好感"] = "affection", ["好感度"] = "affection", ["亲密"] = "affection", ["亲密度"] = "affection", ["親密度"] = "affection", ["親密"] = "affection", ["愛情"] = "affection", ["開発度"] = "affection", ["开发度"] = "affection",
                ["flag"] = "flags", ["switch"] = "flags", ["quest"] = "flags", ["开关"] = "flags", ["标志"] = "flags", ["剧情"] = "flags", ["任务"] = "flags", ["進捗"] = "flags",
                ["day"] = "time", ["clock"] = "time", ["时间"] = "time", ["天数"] = "time", ["日期"] = "time", ["時間"] = "time", ["日数"] = "time"
            };
        }

        private static Dictionary<string, string[]> BuildCategoryUiTerms()
        {
            return new Dictionary<string, string[]>(StringComparer.OrdinalIgnoreCase)
            {
                ["currency"] = new[] { "金币", "金钱", "货币", "钻石", "所持金", "お金", "残高", "コイン", "ゴールド", "マネー", "gold", "money", "coin", "cash", "yen" },
                ["hp"] = new[] { "血量", "生命", "生命值", "体力", "hp", "health", "life" },
                ["mp"] = new[] { "蓝量", "魔力", "魔法", "mp", "mana", "sp" },
                ["stamina"] = new[] { "体力", "精力", "耐力", "饥饿", "スタミナ", "気力", "stamina", "energy" },
                ["ammo"] = new[] { "子弹", "弹药", "残弾", "ammo", "bullet" },
                ["level"] = new[] { "等级", "レベル", "level", "lv", "lvl", "rank" },
                ["exp"] = new[] { "经验", "经验值", "経験値", "exp", "xp" },
                ["stats"] = new[] { "属性", "攻击", "防御", "攻撃", "スキル", "ポイント", "atk", "def", "attack", "defense", "status" },
                ["inventory"] = new[] { "道具", "背包", "物品", "持ち物", "アイテム", "item", "bag", "inventory" },
                ["gallery"] = new[] { "图鉴", "回想", "画廊", "ギャラリー", "gallery", "cg" },
                ["affection"] = new[] { "好感度", "好感", "亲密度", "亲密", "親密度", "親密", "愛情", "開発度", "开发度", "affection", "love", "favor", "intimacy", "trust" },
                ["flags"] = new[] { "开关", "标志", "剧情", "任务", "進捗", "flag", "quest", "progress" },
                ["time"] = new[] { "时间", "天数", "日期", "時間", "日数", "day", "time" }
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
