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
    public sealed partial class StatFinder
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
    }
}
