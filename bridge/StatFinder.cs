using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Reflection;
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

    // 一步式游戏数值/资源/解锁/隐藏字段定位器门面（POST /stats/find，4 ms 帧预算协作让出），
    // 组合 StatCatalog、StatDecoder、StatTraversal 与 StatScorer 完成分阶段发现与收窄。
    public sealed class StatFinder
    {
        public sealed class DisplayedNumber
        {
            public string RawText;
            public double NumericValue;
            public bool IsPercent;
            public bool HasFraction;
        }

        private const int MaxCachedSearches = 8;
        private const int MaxUiBridgeValues = 2;

        private readonly Dictionary<string, List<StatHitRecord>> _searches = new Dictionary<string, List<StatHitRecord>>(StringComparer.Ordinal);
        private readonly Queue<string> _searchOrder = new Queue<string>();
        private readonly StatTraversal _traversal = new StatTraversal();

        public void Clear()
        {
            _searches.Clear();
            _searchOrder.Clear();
            _traversal.ClearCaches();
        }

        public static List<DisplayedNumber> ExtractDisplayedNumbers(string text)
        {
            return StatCatalog.ExtractDisplayedNumbers(text);
        }

        internal static string StripRichTextTags(string text)
        {
            return StatCatalog.StripRichTextTags(text);
        }

        internal static string NormalizeIdentifier(string name)
        {
            return StatDecoder.NormalizeIdentifier(name);
        }

        internal static List<string> Tokenize(string text)
        {
            return StatDecoder.Tokenize(text);
        }

        public IEnumerable<JSONNode> FindFrames(JSONNode args, StatHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            if (args != null && !args.IsObject) throw new InvalidOperationException("arguments-must-be-object");

            var previousId = args == null ? "" : (args["previousSearchId"].Value ?? args["searchId"].Value ?? "").Trim();
            var spec = StatDecoder.ParseSpec(args, !String.IsNullOrEmpty(previousId));
            var hits = new List<StatHitRecord>();
            JSONArray uiMatches = null;
            var checkDeadline = host.IsNearDeadline ?? (() => BridgeProtocol.IsNearActiveDeadline(1000));
            var clock = Stopwatch.StartNew();
            bool narrowed = false;
            bool truncated = false;

            if (!String.IsNullOrEmpty(previousId))
            {
                List<StatHitRecord> previous;
                if (!_searches.TryGetValue(previousId, out previous))
                    throw new InvalidOperationException("search-id-not-found");
                narrowed = true;
                for (int i = 0; i < previous.Count; ++i)
                {
                    if (checkDeadline()) { truncated = true; break; }
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    _traversal.RecheckHit(previous[i], spec, host, hits);
                }
            }
            else
            {
                var seenRoots = new HashSet<object>(StatObjectIdentityComparer.Instance);

                // Stage 1: 活体 MonoBehaviour（优先级最高）
                if (!truncated && host.FindMonoBehaviours != null)
                {
                    foreach (var raw in host.FindMonoBehaviours())
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        _traversal.ScanRoot(raw, "component", spec, host, seenRoots, hits, checkDeadline, ref truncated);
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
                        _traversal.ScanRoot(raw, "asset", spec, host, seenRoots, hits, checkDeadline, ref truncated);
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
                        if (type == null || !StatScorer.ShouldScanStaticType(type, spec, host, _traversal)) continue;
                        _traversal.ScanRoot(type, "static-type", spec, host, seenRoots, hits, checkDeadline, ref truncated);
                        if (truncated) break;
                    }
                }

                // Stage 4: 混淆游戏回退桥——仅在带关键词、无 currentValue、且 Stages 1-3 无可写/加密数据候选时触发
                if (!truncated && spec.HasKeywords && !spec.HasCurrentValue && host.FindUiTexts != null && !StatScorer.HasDataCandidate(hits) && !checkDeadline())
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
                        var matchedUi = StatCatalog.CollectUiMatches(uiList, spec);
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

                            var bridgeValues = StatCatalog.SelectBridgeNumbers(matchedUi, MaxUiBridgeValues);
                            var seenHits = new Dictionary<object, HashSet<string>>(StatObjectIdentityComparer.Instance);
                            for (int i = 0; i < hits.Count; ++i)
                                StatScorer.TryTrackHit(seenHits, hits[i], host);

                            for (int v = 0; v < bridgeValues.Count && !truncated; ++v)
                            {
                                if (checkDeadline()) { truncated = true; break; }
                                var valueSpec = StatCatalog.BuildValueBridgeSpec(spec, bridgeValues[v]);
                                var subHits = new List<StatHitRecord>();
                                var subSeen = new HashSet<object>(StatObjectIdentityComparer.Instance);

                                if (host.FindMonoBehaviours != null)
                                {
                                    foreach (var raw in host.FindMonoBehaviours())
                                    {
                                        if (checkDeadline()) { truncated = true; break; }
                                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                                        _traversal.ScanRoot(raw, "component", valueSpec, host, subSeen, subHits, checkDeadline, ref truncated);
                                        if (truncated) break;
                                    }
                                }

                                if (!truncated && host.FindScriptableObjects != null)
                                {
                                    foreach (var raw in host.FindScriptableObjects())
                                    {
                                        if (checkDeadline()) { truncated = true; break; }
                                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                                        _traversal.ScanRoot(raw, "asset", valueSpec, host, subSeen, subHits, checkDeadline, ref truncated);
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
                                        if (type == null || !StatScorer.ShouldScanStaticType(type, valueSpec, host, _traversal)) continue;
                                        _traversal.ScanRoot(type, "static-type", valueSpec, host, subSeen, subHits, checkDeadline, ref truncated);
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
                                    if (StatScorer.TryTrackHit(seenHits, sh, host))
                                        hits.Add(sh);
                                }
                            }
                        }
                    }
                }
            }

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
                candidates.Add(StatScorer.BuildCandidateRow(hits[i], host, _traversal));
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

        private void StoreSearch(string id, List<StatHitRecord> hits)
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
