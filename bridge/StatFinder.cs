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
        public Func<IEnumerable<Assembly>> FindStoreAssemblies;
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
        private readonly WeakHandleRegistry _hitHandles;
        private readonly StatTraversal _traversal = new StatTraversal();

        public StatFinder(WeakHandleRegistry hitHandles = null)
        {
            _hitHandles = hitHandles ?? new WeakHandleRegistry(NativeWeakRefOps.CreateRuntimeDefault(), null);
        }

        public void Clear()
        {
            foreach (var pair in _searches)
                ReleaseHitList(pair.Value);
            _searches.Clear();
            _searchOrder.Clear();
            _hitHandles.Clear();
            _traversal.ClearCaches();
        }

        private void ReleaseHitList(List<StatHitRecord> list)
        {
            if (list == null) return;
            for (int i = 0; i < list.Count; ++i)
                if (list[i] != null) list[i].ReleaseHandles(_hitHandles);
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
            var cursorStr = args == null ? "" : (args["cursor"].Value ?? "").Trim();
            int cursorOffset = 0;
            if (!String.IsNullOrEmpty(cursorStr))
            {
                int parsedCursor;
                if (Int32.TryParse(cursorStr, out parsedCursor) && parsedCursor > 0) cursorOffset = parsedCursor;
            }
            var spec = StatDecoder.ParseSpec(args, !String.IsNullOrEmpty(previousId));
            int pageSize = spec.Limit;
            if (args != null && args["pageSize"] != null && args["pageSize"].AsInt > 0)
            {
                pageSize = Math.Min(Math.Max(args["pageSize"].AsInt, 1), 256);
            }
            long currentEpoch = RuntimeIndex.Shared.SnapshotEpoch;
            spec.HitHandles = _hitHandles;
            spec.SnapshotEpoch = currentEpoch;
            var hits = new List<StatHitRecord>();
            bool committed = false;
            try
            {
            var diag = new ScanDiagnostics();
            JSONArray uiMatches = null;
            var checkDeadline = host.IsNearDeadline ?? (() => BridgeProtocol.IsNearActiveDeadline(1500));
            var clock = Stopwatch.StartNew();
            bool narrowed = false;
            bool truncated = false;

            if (!String.IsNullOrEmpty(previousId) && !String.IsNullOrEmpty(cursorStr)
                && !spec.HasCurrentValue && !spec.HasKeywords && spec.Category == null)
            {
                PruneStaleEpochs(currentEpoch);
                List<StatHitRecord> cached;
                if (!_searches.TryGetValue(previousId, out cached))
                    throw new InvalidOperationException("search-id-not-found");
                var pageCandidates = new JSONArray();
                int start = Math.Min(cursorOffset, cached.Count);
                int end = Math.Min(start + pageSize, cached.Count);
                for (int i = start; i < end; ++i)
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    try
                    {
                        var row = StatScorer.BuildCandidateRow(cached[i], host, _traversal, _hitHandles, diag);
                        if (row != null) pageCandidates.Add(row);
                    }
                    catch (Exception error) { diag.RecordRootFault(error, "BuildCandidateRow"); }
                }
                var pageInfo = new JSONObject();
                pageInfo["hasNextPage"] = end < cached.Count;
                pageInfo["endCursor"] = end < cached.Count ? end.ToString() : "";
                pageInfo["totalKnown"] = cached.Count;
                var pagedRes = new JSONObject();
                pagedRes["searchId"] = previousId;
                pagedRes["totalMatched"] = cached.Count;
                pagedRes["narrowed"] = false;
                pagedRes["pageInfo"] = pageInfo;
                if (diag.HasFaults) pagedRes["diagnostics"] = diag.ToJson();
                pagedRes["candidates"] = pageCandidates;
                yield return pagedRes;
                yield break;
            }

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
                    if (previous[i].SnapshotEpoch != currentEpoch) continue;
                    _traversal.RecheckHit(previous[i], spec, host, hits, diag);
                }
            }
            else
            {
                var seenRoots = new HashSet<object>(StatObjectIdentityComparer.Instance);

                // Stage 0: 引擎内置变量库（如 Naninovel CustomVariableManager）— O(V) 快速发现，优先于大规模对象图扫描，无 128 截断与 ui-text 惩罚
                if (!truncated && !checkDeadline())
                {
                    var storeEntries = new List<VariableStoreEntry>();
                    VariableStoreRegistry.DiscoverAll(host.FindStoreAssemblies, storeEntries, diag, checkDeadline);
                    if (checkDeadline()) truncated = true;

                    var mapMemberCache = new Dictionary<string, MemberInfo>(StringComparer.Ordinal);
                    var mapDictCache = new Dictionary<object, Dictionary<string, object>>(StatObjectIdentityComparer.Instance);

                    for (int i = 0; i < storeEntries.Count && !truncated; ++i)
                    {
                        if ((i & 15) == 0 && checkDeadline()) { truncated = true; break; }
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        var entry = storeEntries[i];
                        if (entry == null || entry.Owner == null || String.IsNullOrEmpty(entry.VariableName)) continue;

                        object owner;
                        try
                        {
                            owner = host.Project(entry.Owner);
                            if (owner == null || !host.IsAlive(owner)) continue;
                        }
                        catch (Exception error)
                        {
                            diag.RecordRootFault(error, entry.StoreName ?? "variable-store");
                            continue;
                        }

                        var ownerKey = StatDecoder.IdentityOf(owner, host);
                        if (ownerKey != null) seenRoots.Add(ownerKey);

                        var mapField = entry.MapFieldName ?? "";
                        var ownerType = owner.GetType();
                        var memberCacheKey = (ownerType.FullName ?? ownerType.Name ?? "") + "|" + mapField;
                        MemberInfo mapMember;
                        if (!mapMemberCache.TryGetValue(memberCacheKey, out mapMember))
                        {
                            mapMember = ResolveMapMember(ownerType, mapField, diag);
                            mapMemberCache[memberCacheKey] = mapMember;
                        }
                        var dictOwnerKey = ownerKey ?? owner;
                        Dictionary<string, object> perOwnerMaps;
                        if (!mapDictCache.TryGetValue(dictOwnerKey, out perOwnerMaps))
                        {
                            perOwnerMaps = new Dictionary<string, object>(StringComparer.Ordinal);
                            mapDictCache[dictOwnerKey] = perOwnerMaps;
                        }
                        object siblingMap;
                        if (!perOwnerMaps.TryGetValue(mapField, out siblingMap))
                        {
                            siblingMap = ReadMapObject(owner, mapMember, host, diag);
                            perOwnerMaps[mapField] = siblingMap;
                        }

                        var path = new List<StatPathStep>(2)
                        {
                            mapMember != null ? StatPathStep.ForMember(mapMember) : StatPathStep.ForMemberName(mapField),
                            StatPathStep.ForKey(entry.VariableName, entry.VariableName)
                        };
                        var sourceName = String.IsNullOrEmpty(entry.StoreName) ? "store-variable" : (entry.StoreName + "-variable");
                        StatScorer.EvaluateCandidate(
                            root: owner,
                            source: sourceName,
                            siblingOwner: siblingMap ?? owner,
                            siblingExcludeKey: entry.VariableName,
                            path: path,
                            value: entry.RawValue ?? "",
                            valueType: typeof(string),
                            writable: entry.Writable,
                            isObscured: false,
                            obscuredLabel: null,
                            unwrappedLabel: null,
                            spec: spec,
                            hits: hits);
                    }
                }

                // Stage 1: 活体 MonoBehaviour（优先级最高）
                if (!truncated && host.FindMonoBehaviours != null)
                {
                    foreach (var raw in SafeRuntimeReader.SafeEnumerate(host.FindMonoBehaviours, diag, "root"))
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        _traversal.ScanRoot(raw, "component", spec, host, seenRoots, hits, checkDeadline, ref truncated, diag);
                        if (truncated) break;
                    }
                }

                // Stage 2: 加载中的 ScriptableObject
                if (!truncated && host.FindScriptableObjects != null)
                {
                    foreach (var raw in SafeRuntimeReader.SafeEnumerate(host.FindScriptableObjects, diag, "root"))
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        _traversal.ScanRoot(raw, "asset", spec, host, seenRoots, hits, checkDeadline, ref truncated, diag);
                        if (truncated) break;
                    }
                }

                // Stage 3: 命中关键词的游戏静态类（先用纯元数据过滤，严禁触发无关类型的静态构造函数）
                if (!truncated)
                {
                    Func<IEnumerable<Type>> staticProducer = host.FindStaticTypes ?? DefaultStaticTypes;
                    foreach (var type in SafeRuntimeReader.SafeEnumerate(staticProducer, diag, "type"))
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        if (type == null || !StatScorer.ShouldScanStaticType(type, spec, host, _traversal, diag)) continue;
                        _traversal.ScanRoot(type, "static-type", spec, host, seenRoots, hits, checkDeadline, ref truncated, diag);
                        if (truncated) break;
                    }
                }

                // Stage 4: 混淆游戏回退桥——仅在带关键词、无 currentValue、且 Stages 1-3 无可写/加密数据候选时触发
                if (!truncated && spec.HasKeywords && !spec.HasCurrentValue && host.FindUiTexts != null && !StatScorer.HasDataCandidate(hits) && !checkDeadline())
                {
                    var uiList = new List<UiTextEntry>();
                    foreach (var entry in SafeRuntimeReader.SafeEnumerate(host.FindUiTexts, diag, "entry"))
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        if (entry != null && !String.IsNullOrEmpty(entry.Text))
                            uiList.Add(entry);
                    }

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
                                StatScorer.TryTrackHit(seenHits, hits[i], host, _hitHandles);

                            for (int v = 0; v < bridgeValues.Count && !truncated; ++v)
                            {
                                if (checkDeadline()) { truncated = true; break; }
                                var valueSpec = StatCatalog.BuildValueBridgeSpec(spec, bridgeValues[v]);
                                valueSpec.HitHandles = _hitHandles;
                                valueSpec.SnapshotEpoch = currentEpoch;
                                var subHits = new List<StatHitRecord>();
                                var subSeen = new HashSet<object>(StatObjectIdentityComparer.Instance);
                                try
                                {
                                    if (host.FindMonoBehaviours != null)
                                    {
                                        foreach (var raw in SafeRuntimeReader.SafeEnumerate(host.FindMonoBehaviours, diag, "root"))
                                        {
                                            if (checkDeadline()) { truncated = true; break; }
                                            if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                                            _traversal.ScanRoot(raw, "component", valueSpec, host, subSeen, subHits, checkDeadline, ref truncated, diag);
                                            if (truncated) break;
                                        }
                                    }

                                    if (!truncated && host.FindScriptableObjects != null)
                                    {
                                        foreach (var raw in SafeRuntimeReader.SafeEnumerate(host.FindScriptableObjects, diag, "root"))
                                        {
                                            if (checkDeadline()) { truncated = true; break; }
                                            if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                                            _traversal.ScanRoot(raw, "asset", valueSpec, host, subSeen, subHits, checkDeadline, ref truncated, diag);
                                            if (truncated) break;
                                        }
                                    }

                                    if (!truncated)
                                    {
                                        Func<IEnumerable<Type>> staticProducer = host.FindStaticTypes ?? DefaultStaticTypes;
                                        foreach (var type in SafeRuntimeReader.SafeEnumerate(staticProducer, diag, "type"))
                                        {
                                            if (checkDeadline()) { truncated = true; break; }
                                            if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                                            if (type == null || !StatScorer.ShouldScanStaticType(type, valueSpec, host, _traversal, diag)) continue;
                                            _traversal.ScanRoot(type, "static-type", valueSpec, host, subSeen, subHits, checkDeadline, ref truncated, diag);
                                            if (truncated) break;
                                        }
                                    }

                                    for (int i = 0; i < subHits.Count; ++i)
                                    {
                                        var sh = subHits[i];
                                        if (sh == null) continue;
                                        if (!sh.Writable && !sh.IsObscured)
                                        {
                                            sh.ReleaseHandles(_hitHandles);
                                            subHits[i] = null;
                                            continue;
                                        }
                                        if (sh.IsUiNoise && sh.Value is string)
                                        {
                                            sh.ReleaseHandles(_hitHandles);
                                            subHits[i] = null;
                                            continue;
                                        }
                                        sh.MatchedVia = "ui-label-value-bridge";
                                        if (!sh.IsUiNoise && sh.Score < 60) sh.Score = 60;
                                        else if (sh.IsUiNoise && sh.Score >= 60) sh.Score = 55;
                                        sh.Reason = String.IsNullOrEmpty(sh.Reason) ? "ui-label-value-bridge" : (sh.Reason + ", ui-label-value-bridge");
                                        if (StatScorer.TryTrackHit(seenHits, sh, host, _hitHandles))
                                        {
                                            hits.Add(sh);
                                            subHits[i] = null;
                                        }
                                        else
                                        {
                                            sh.ReleaseHandles(_hitHandles);
                                            subHits[i] = null;
                                        }
                                    }
                                }
                                finally
                                {
                                    ReleaseHitList(subHits);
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
            committed = true;

            var candidates = new JSONArray();
            int startIdx = Math.Min(cursorOffset, hits.Count);
            int endIdx = Math.Min(startIdx + pageSize, hits.Count);
            for (int i = startIdx; i < endIdx; ++i)
            {
                if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                try
                {
                    var row = StatScorer.BuildCandidateRow(hits[i], host, _traversal, _hitHandles, diag);
                    if (row != null) candidates.Add(row);
                }
                catch (Exception error) { diag.RecordRootFault(error, "BuildCandidateRow"); }
            }

            var pageInfoOut = new JSONObject();
            pageInfoOut["hasNextPage"] = endIdx < hits.Count;
            pageInfoOut["endCursor"] = endIdx < hits.Count ? endIdx.ToString() : "";
            pageInfoOut["totalKnown"] = hits.Count;

            var result = new JSONObject();
            result["searchId"] = searchId;
            result["totalMatched"] = hits.Count;
            result["narrowed"] = narrowed;
            result["pageInfo"] = pageInfoOut;
            if (truncated) result["truncated"] = true;
            if (uiMatches != null && uiMatches.Count > 0) result["uiMatches"] = uiMatches;
            if (diag.HasFaults) result["diagnostics"] = diag.ToJson();
            result["candidates"] = candidates;
            yield return result;
            }
            finally
            {
                if (!committed) ReleaseHitList(hits);
            }
        }

        private void StoreSearch(string id, List<StatHitRecord> hits)
        {
            PruneStaleEpochs(RuntimeIndex.Shared.SnapshotEpoch);
            _searches[id] = hits;
            _searchOrder.Enqueue(id);
            while (_searchOrder.Count > MaxCachedSearches)
            {
                var evictedId = _searchOrder.Dequeue();
                List<StatHitRecord> evicted;
                if (_searches.TryGetValue(evictedId, out evicted))
                {
                    ReleaseHitList(evicted);
                    _searches.Remove(evictedId);
                }
            }
        }

        private void PruneStaleEpochs(long currentEpoch)
        {
            if (_searches.Count == 0) return;
            List<string> staleIds = null;
            foreach (var pair in _searches)
            {
                var list = pair.Value;
                if (list != null && list.Count > 0 && list[0].SnapshotEpoch != currentEpoch)
                {
                    if (staleIds == null) staleIds = new List<string>();
                    staleIds.Add(pair.Key);
                }
            }
            if (staleIds == null) return;
            for (int i = 0; i < staleIds.Count; ++i)
            {
                List<StatHitRecord> old;
                if (_searches.TryGetValue(staleIds[i], out old))
                {
                    ReleaseHitList(old);
                    _searches.Remove(staleIds[i]);
                }
            }
        }

        private static MemberInfo ResolveMapMember(Type ownerType, string mapFieldName, ScanDiagnostics diag)
        {
            if (ownerType == null || String.IsNullOrEmpty(mapFieldName)) return null;
            const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
            for (var cur = ownerType; cur != null; )
            {
                var fRes = SafeRuntimeReader.TryRead(() => cur.GetField(mapFieldName, flags), diag, "type", mapFieldName);
                if (fRes.Ok && fRes.Value != null) return fRes.Value;
                var pRes = SafeRuntimeReader.TryRead(() => cur.GetProperty(mapFieldName, flags), diag, "type", mapFieldName);
                if (pRes.Ok && pRes.Value != null)
                {
                    var idxLen = SafeRuntimeReader.TryGetIndexParametersLength(pRes.Value, diag);
                    if (idxLen.Ok && idxLen.Value == 0) return pRes.Value;
                }
                var baseRes = SafeRuntimeReader.TryGetBaseType(cur, diag);
                if (!baseRes.Ok) break;
                cur = baseRes.Value;
            }
            return null;
        }

        private static object ReadMapObject(object owner, MemberInfo mapMember, StatHost host, ScanDiagnostics diag)
        {
            if (owner == null || mapMember == null) return null;
            var res = SafeRuntimeReader.TryRead(() =>
            {
                object val;
                if (host != null && host.TryReadMember != null && host.TryReadMember(owner, mapMember, out val))
                    return val;
                return StatDecoder.ReadMember(mapMember, owner);
            }, diag, "member", mapMember.Name);
            return res.Ok ? res.Value : null;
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
