using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using SimpleJSON;

namespace UnityTools
{
    // Mono / IL2CPP 双运行时共享适配器：零 UnityEngine / Il2CppInterop 编译期引用，便于双运行时复用与无引擎单元测试。
    public sealed class ProgressionHost
    {
        public string Runtime = "mono";
        public Func<object, string> Register;
        public Func<Type, string> RegisterType;
        public Func<object, object> Project = value => value;
        public Func<object, bool> IsAlive = value => value != null;
        public Func<object, object, bool> SameObject = (a, b) => ReferenceEquals(a, b);
        public Func<MemberInfo, bool> IsField = member => member is FieldInfo && !((FieldInfo)member).IsLiteral;
        public Func<object, string> NameOf = value => null;
        public Func<IEnumerable<object>> FindMonoBehaviours;
        public Func<IEnumerable<object>> FindScriptableObjects;
        public Func<IEnumerable<object>> FindTextAssets;
        public Func<IEnumerable<Type>> FindStaticTypes;
        public Func<object, int, List<KeyValuePair<object, object>>> TryReadDictionary;
        public Func<object, int, List<object>> TryReadList;
        public GameEntries Entries;
        public Func<JSONObject> SceneSummary;
    }

    // 数据层进度 / 剧情 / 成就 / 条件表 / 脚本文本一步式只读检视器（POST /progression/inspect，4 ms 帧预算协作让出）
    public static class ProgressionInspector
    {
        private sealed class ReferenceComparer : IEqualityComparer<object>
        {
            public static readonly ReferenceComparer Instance = new ReferenceComparer();
            public new bool Equals(object x, object y) { return ReferenceEquals(x, y); }
            public int GetHashCode(object obj) { return obj == null ? 0 : RuntimeHelpers.GetHashCode(obj); }
        }

        private sealed class ScoredEntry
        {
            public int Score;
            public object Target;
            public bool IsType;
            public JSONObject Row;
        }

        private const int DefaultMaxDepth = 3;
        private const int DefaultLimit = 25;
        private const int MaxDictEntries = 64;
        private const int MaxListEntries = 32;
        private const int MaxFieldsPerObject = 40;
        private const int MaxNodesPerRoot = 180;
        private const int MaxTextPreviewChars = 1200;
        private const int MaxStringFieldChars = 500;

        private static readonly string[] ProgressionTokens =
        {
            "progress", "progression", "story", "scenario", "chapter", "quest", "mission", "task",
            "event", "flag", "flags", "achieve", "achievement", "trophy", "ending", "route",
            "gallery", "cg", "unlock", "unlocked", "clear", "cleared", "complete", "completed",
            "stage", "phase", "save", "savedata", "playdata", "gamedata", "profile", "record",
            "journal", "diary", "condition", "trigger", "affection", "favor", "bond", "relationship",
            "romance", "trust", "heroine", "dialogue", "dialog", "variable", "vars", "memory",
            "recollection", "milestone", "codex", "album", "collection",
            "kaisou", "shinario", "furagu", "jisseki", "koukando", "shinko", "endingu", "ruuto"
        };

        private static readonly string[] ConditionFieldTokens =
        {
            "id", "title", "hint", "condition", "conditiondescription", "requirement", "requirements",
            "description", "desc", "unlock", "unlockcondition", "trigger", "flag", "flagkey",
            "threshold", "required", "chapter", "ending", "route", "reward", "objectives",
            "steps", "criteria", "unlocked", "achieved", "completed", "cleared"
        };

        private static readonly string[] TextAssetHintTokens =
        {
            "story", "scenario", "chapter", "dialogue", "dialog", "script", "ending", "route",
            "achieve", "achievement", "quest", "mission", "event", "flag", "condition", "hint",
            "unlock", "gallery", "cg", "save", "config", "table", "master", "data", "yarn", "nani", "ink"
        };

        public static IEnumerable<JSONNode> InspectFrames(JSONNode args, ProgressionHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            if (args != null && !args.IsObject) throw new InvalidOperationException("arguments-must-be-object");

            var query = args == null ? "" : (args["query"].Value ?? "").Trim();
            var queryTokens = SplitQueryTokens(query);
            int maxDepth = args != null && args["maxDepth"] != null ? Clamp(args["maxDepth"].AsInt, 1, 5) : DefaultMaxDepth;
            int limit = args != null && args["limit"] != null ? Clamp(args["limit"].AsInt, 1, 100) : DefaultLimit;
            bool includeAssets = args == null || args["includeAssets"] == null || args["includeAssets"].AsBool;
            bool includePlayData = args == null || args["includePlayData"] == null || args["includePlayData"].AsBool;
            bool includeManagers = args == null || args["includeManagers"] == null || args["includeManagers"].AsBool;

            var clock = Stopwatch.StartNew();

            // 只枚举一次活体 MonoBehaviour，供 PlayData 提供者发现与进度管理器扫描共用
            List<object> monoBehaviours = null;
            if (host.FindMonoBehaviours != null && ((includePlayData && host.Entries != null) || includeManagers))
            {
                monoBehaviours = new List<object>();
                foreach (var raw in host.FindMonoBehaviours())
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    monoBehaviours.Add(raw);
                }
            }

            // 1. PlayData 提供者（复用 GameEntries.ReadPlayData；IL2CPP 下顺带发现尚未观察的 GetCurrentPlayData 宿主）
            var playDataArr = new JSONArray();
            if (includePlayData && host.Entries != null)
            {
                if (monoBehaviours != null)
                {
                    for (int i = 0; i < monoBehaviours.Count; ++i)
                    {
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        try
                        {
                            var projected = host.Project(monoBehaviours[i]);
                            if (projected != null && host.IsAlive(projected))
                                host.Entries.RegisterProvider(projected, null);
                        }
                        catch { }
                    }
                }
                var providers = host.Entries.ProviderRows();
                foreach (var prov in providers.Children)
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    var pid = prov["providerId"].Value;
                    if (String.IsNullOrEmpty(pid)) continue;
                    var readRes = host.Entries.ReadPlayData(new JSONObject { ["providerId"] = pid, ["maxDepth"] = maxDepth });
                    if (readRes == null || readRes["state"].Value != "completed") continue;
                    var rows = readRes["rows"].AsArray;
                    if (rows == null) continue;
                    var outRows = new JSONArray();
                    int totalRows = rows.Count;
                    for (int i = 0; i < rows.Count && outRows.Count < limit; ++i)
                    {
                        var r = rows[i];
                        if (queryTokens.Count > 0 && !JsonMatchesQuery(r, query, queryTokens)) continue;
                        outRows.Add(r);
                    }
                    if (queryTokens.Count > 0 && outRows.Count == 0) continue;
                    playDataArr.Add(new JSONObject
                    {
                        ["providerId"] = pid,
                        ["type"] = prov["type"].Value ?? "",
                        ["totalRows"] = totalRows,
                        ["rows"] = outRows
                    });
                }
            }

            // 2. 活体 MonoBehaviour 与命中元数据的静态类进度状态
            var stateCandidates = new List<ScoredEntry>();
            if (includeManagers)
            {
                var seen = new HashSet<object>(ReferenceComparer.Instance);
                if (monoBehaviours != null)
                {
                    for (int i = 0; i < monoBehaviours.Count; ++i)
                    {
                        if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                        ScanProgressionRoot(monoBehaviours[i], false, "component", query, queryTokens, maxDepth, host, seen, stateCandidates);
                    }
                }

                var staticTypes = host.FindStaticTypes != null ? host.FindStaticTypes() : DefaultStaticTypes();
                foreach (var type in staticTypes)
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    if (type == null || !ShouldScanStaticType(type, query, queryTokens, host)) continue;
                    ScanProgressionRoot(type, true, "static-type", query, queryTokens, maxDepth, host, seen, stateCandidates);
                }
            }

            // 3. ScriptableObject 条件/成就/剧情配置表
            var conditionCandidates = new List<ScoredEntry>();
            if (includeAssets && host.FindScriptableObjects != null)
            {
                var seenAssets = new HashSet<object>(ReferenceComparer.Instance);
                foreach (var raw in host.FindScriptableObjects())
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    ScanConditionAsset(raw, query, queryTokens, maxDepth, host, seenAssets, conditionCandidates);
                }
            }

            // 4. TextAsset 对话/剧本/JSON/CSV/Yarn/Naninovel 文本
            var textCandidates = new List<ScoredEntry>();
            if (includeAssets && host.FindTextAssets != null)
            {
                var seenTexts = new HashSet<object>(ReferenceComparer.Instance);
                foreach (var raw in host.FindTextAssets())
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    ScanTextAsset(raw, query, queryTokens, host, seenTexts, textCandidates);
                }
            }

            // 5. 排序、截断，并仅对最终返回的条目延迟注册 objectId（防止泄漏废弃强引用）
            stateCandidates.Sort((a, b) => b.Score.CompareTo(a.Score));
            conditionCandidates.Sort((a, b) => b.Score.CompareTo(a.Score));
            textCandidates.Sort((a, b) => b.Score.CompareTo(a.Score));

            var progressionStates = EmitDeferred(stateCandidates, limit, host);
            var conditionAssets = EmitDeferred(conditionCandidates, limit, host);
            var textAssets = EmitDeferred(textCandidates, limit, host);

            var overview = host.SceneSummary != null ? host.SceneSummary() : new JSONObject();
            overview["runtime"] = host.Runtime ?? "mono";

            var result = new JSONObject
            {
                ["sceneOverview"] = overview,
                ["query"] = query,
                ["maxDepth"] = maxDepth,
                ["playData"] = playDataArr,
                ["progressionStates"] = progressionStates,
                ["conditionAssets"] = conditionAssets,
                ["textAssets"] = textAssets,
                ["counts"] = new JSONObject
                {
                    ["playDataProviders"] = playDataArr.Count,
                    ["progressionStates"] = progressionStates.Count,
                    ["conditionAssets"] = conditionAssets.Count,
                    ["textAssets"] = textAssets.Count
                }
            };
            yield return result;
        }

        private static JSONArray EmitDeferred(List<ScoredEntry> entries, int limit, ProgressionHost host)
        {
            var arr = new JSONArray();
            for (int i = 0; i < entries.Count && arr.Count < limit; ++i)
            {
                var entry = entries[i];
                if (entry.Target == null) continue;
                if (!entry.IsType && !host.IsAlive(entry.Target)) continue;
                string id = null;
                try
                {
                    if (entry.IsType)
                        id = host.RegisterType != null ? host.RegisterType((Type)entry.Target) : (host.Register != null ? host.Register(entry.Target) : null);
                    else if (host.Register != null)
                        id = host.Register(entry.Target);
                }
                catch { }
                if (!String.IsNullOrEmpty(id)) entry.Row["objectId"] = id;
                arr.Add(entry.Row);
            }
            return arr;
        }

        private static void ScanProgressionRoot(
            object raw,
            bool isStatic,
            string source,
            string query,
            List<string> queryTokens,
            int maxDepth,
            ProgressionHost host,
            HashSet<object> seen,
            List<ScoredEntry> outList)
        {
            object target;
            try
            {
                target = isStatic ? raw : host.Project(raw);
                if (target == null) return;
                if (!isStatic && !host.IsAlive(target)) return;
            }
            catch { return; }

            var type = isStatic ? (Type)target : target.GetType();
            if (!IsGameType(type) || type.IsEnum) return;
            if (!seen.Add(target)) return;

            var typeName = type.Name ?? "";
            var objName = isStatic ? typeName : (SafeNameOf(target, host) ?? typeName);

            var members = GetFieldMembers(type, isStatic, host);
            if (members.Count == 0) return;

            bool typeMatchesProg = MatchesAnyToken(typeName, ProgressionTokens) || MatchesAnyToken(objName, ProgressionTokens);
            bool typeMatchesQuery = queryTokens.Count > 0 && (TextMatchesQuery(typeName, query, queryTokens) || TextMatchesQuery(objName, query, queryTokens));

            var queryMembers = new List<MemberInfo>();
            var progMembers = new List<MemberInfo>();
            var genericMembers = new List<MemberInfo>();
            var matchedKeys = new JSONArray();
            int score = 0;

            if (typeMatchesProg) score += 40;
            if (typeMatchesQuery) score += 50;

            for (int i = 0; i < members.Count; ++i)
            {
                var m = members[i];
                var cleanName = NormalizeMemberName(m.Name ?? "");
                if (ShouldSkipMemberName(cleanName)) continue;
                bool mProg = MatchesAnyToken(cleanName, ProgressionTokens);
                bool mQuery = queryTokens.Count > 0 && TextMatchesQuery(cleanName, query, queryTokens);
                if (mProg) score += 20;
                if (mQuery) score += 35;
                if (mQuery)
                {
                    queryMembers.Add(m);
                    matchedKeys.Add(cleanName);
                }
                else if (mProg)
                {
                    progMembers.Add(m);
                    matchedKeys.Add(cleanName);
                }
                else if (typeMatchesProg || typeMatchesQuery)
                {
                    genericMembers.Add(m);
                }
            }

            // 优先级排序：先 query 命中字段，再 progression 关键词字段，最后通用字段（防止大型 GameManager 前 40 个无关字段挤掉进度字段）
            var selectedMembers = new List<MemberInfo>(queryMembers.Count + progMembers.Count + genericMembers.Count);
            selectedMembers.AddRange(queryMembers);
            selectedMembers.AddRange(progMembers);
            selectedMembers.AddRange(genericMembers);

            // 无进度信号且无查询命中时，跳过无关组件（避免噪声与不必要的字段读取）
            if (selectedMembers.Count == 0) return;
            if (!typeMatchesProg && !typeMatchesQuery && matchedKeys.Count == 0) return;

            var stateObj = new JSONObject();
            var owner = isStatic ? null : target;
            var visited = new HashSet<object>(ReferenceComparer.Instance);
            if (!isStatic && !type.IsValueType) visited.Add(target);
            int budget = MaxNodesPerRoot;
            int fieldsAdded = 0;

            for (int i = 0; i < selectedMembers.Count && fieldsAdded < MaxFieldsPerObject && budget > 0; ++i)
            {
                var m = selectedMembers[i];
                var cleanName = NormalizeMemberName(m.Name ?? "");
                if (stateObj[cleanName] != null) continue;
                object val;
                try { val = ReadMember(m, owner); }
                catch { continue; }
                if (val == null) continue;
                stateObj[cleanName] = ExpandValue(val, 1, maxDepth, host, visited, ref budget);
                ++fieldsAdded;
            }

            if (fieldsAdded == 0) return;

            if (queryTokens.Count > 0)
            {
                bool contentMatched = typeMatchesQuery || JsonMatchesQuery(stateObj, query, queryTokens);
                if (!contentMatched) return;
                score += 40;
            }

            if (source == "component") score += 10;

            var row = new JSONObject
            {
                ["name"] = objName,
                ["type"] = type.AssemblyQualifiedName ?? type.FullName ?? type.Name,
                ["source"] = source,
                ["score"] = score,
                ["matchedKeys"] = matchedKeys,
                ["state"] = stateObj
            };
            outList.Add(new ScoredEntry { Score = score, Target = target, IsType = isStatic, Row = row });
        }

        private static void ScanConditionAsset(
            object raw,
            string query,
            List<string> queryTokens,
            int maxDepth,
            ProgressionHost host,
            HashSet<object> seen,
            List<ScoredEntry> outList)
        {
            object asset;
            try
            {
                asset = host.Project(raw);
                if (asset == null || !host.IsAlive(asset)) return;
            }
            catch { return; }

            var type = asset.GetType();
            if (!IsGameType(type) || type.IsEnum) return;
            if (!seen.Add(asset)) return;

            var typeName = type.Name ?? "";
            var assetName = SafeNameOf(asset, host) ?? typeName;

            var members = GetFieldMembers(type, false, host);
            if (members.Count == 0) return;

            int conditionFieldHits = 0;
            bool hasProgressionType = MatchesAnyToken(typeName, ProgressionTokens) || MatchesAnyToken(assetName, ProgressionTokens);
            bool nameMatchesQuery = queryTokens.Count > 0 && (TextMatchesQuery(typeName, query, queryTokens) || TextMatchesQuery(assetName, query, queryTokens));

            for (int i = 0; i < members.Count; ++i)
            {
                var clean = NormalizeMemberName(members[i].Name ?? "");
                if (MatchesAnyToken(clean, ConditionFieldTokens)) ++conditionFieldHits;
            }

            // 无 query 时只收看起来像条件/成就/剧情表的 ScriptableObject，跳过调色板/音频配置等无关资源
            if (queryTokens.Count == 0 && !hasProgressionType && conditionFieldHits < 2) return;
            // 有 query 时，若既不像条件表又名字不沾边且没有字符串/容器字段可搜索，直接跳过
            if (queryTokens.Count > 0 && !hasProgressionType && !nameMatchesQuery && conditionFieldHits == 0) return;

            var fieldsObj = new JSONObject();
            var visited = new HashSet<object>(ReferenceComparer.Instance) { asset };
            int budget = MaxNodesPerRoot;
            int added = 0;

            for (int i = 0; i < members.Count && added < MaxFieldsPerObject && budget > 0; ++i)
            {
                var m = members[i];
                var cleanName = NormalizeMemberName(m.Name ?? "");
                if (ShouldSkipMemberName(cleanName) || fieldsObj[cleanName] != null) continue;
                object val;
                try { val = ReadMember(m, asset); }
                catch { continue; }
                if (val == null) continue;
                fieldsObj[cleanName] = ExpandValue(val, 1, maxDepth, host, visited, ref budget);
                ++added;
            }

            if (added == 0) return;

            int score = conditionFieldHits * 12 + (hasProgressionType ? 35 : 0);
            if (queryTokens.Count > 0)
            {
                bool matched = nameMatchesQuery || JsonMatchesQuery(fieldsObj, query, queryTokens);
                if (!matched) return;
                score += nameMatchesQuery ? 60 : 45;
            }

            var row = new JSONObject
            {
                ["name"] = assetName,
                ["type"] = type.AssemblyQualifiedName ?? type.FullName ?? type.Name,
                ["score"] = score,
                ["fields"] = fieldsObj
            };
            outList.Add(new ScoredEntry { Score = score, Target = asset, IsType = false, Row = row });
        }

        private static void ScanTextAsset(
            object raw,
            string query,
            List<string> queryTokens,
            ProgressionHost host,
            HashSet<object> seen,
            List<ScoredEntry> outList)
        {
            object asset;
            try
            {
                asset = host.Project(raw);
                if (asset == null || !host.IsAlive(asset)) return;
            }
            catch { return; }

            if (!seen.Add(asset)) return;

            var type = asset.GetType();
            var assetName = SafeNameOf(asset, host) ?? type.Name ?? "";
            var text = ReadStringMember(asset, "text");
            if (String.IsNullOrEmpty(text)) return;
            if (IsBinaryText(text)) return;

            int score = 0;
            bool nameHit = queryTokens.Count > 0 && TextMatchesQuery(assetName, query, queryTokens);
            int matchPos = queryTokens.Count > 0 ? FindFirstMatchIndex(text, query, queryTokens) : -1;
            bool textHit = matchPos >= 0;

            if (queryTokens.Count > 0)
            {
                if (!nameHit && !textHit) return;
                score += nameHit ? 65 : 0;
                score += textHit ? 50 : 0;
            }
            else
            {
                bool hintName = MatchesAnyToken(assetName, TextAssetHintTokens);
                bool structuredText = LooksStructuredScript(text);
                if (!hintName && !structuredText) return;
                if (hintName) score += 35;
                if (structuredText) score += 20;
            }

            bool truncated;
            var preview = BuildPreview(text, matchPos, MaxTextPreviewChars, out truncated);

            var row = new JSONObject
            {
                ["name"] = assetName,
                ["type"] = type.AssemblyQualifiedName ?? type.FullName ?? type.Name,
                ["length"] = text.Length,
                ["score"] = score,
                ["preview"] = preview,
                ["truncated"] = truncated
            };
            outList.Add(new ScoredEntry { Score = score, Target = asset, IsType = false, Row = row });
        }

        private static JSONNode ExpandValue(object value, int depth, int maxDepth, ProgressionHost host, HashSet<object> visited, ref int budget)
        {
            if (value == null) return new JSONString("");
            object unwrapped;
            Type unwrappedType;
            bool hasNullable;
            if (NullableValue.TryUnwrap(value, value.GetType(), out unwrapped, out unwrappedType, out hasNullable))
            {
                if (!hasNullable || unwrapped == null) return JSONNull.CreateOrGet();
                value = unwrapped;
            }
            var type = value.GetType();

            if (value is bool) return new JSONBool((bool)value);
            if (value is string)
            {
                var s = (string)value;
                return new JSONString(s.Length > MaxStringFieldChars ? s.Substring(0, MaxStringFieldChars) + "…" : s);
            }
            if (type.IsPrimitive || type.IsEnum || value is decimal)
                return new JSONString(Convert.ToString(value, CultureInfo.InvariantCulture) ?? "");

            object projected;
            try
            {
                projected = host.Project(value);
                if (projected == null || !host.IsAlive(projected)) return new JSONString("<destroyed>");
            }
            catch { return new JSONString("<unreadable>"); }

            if (!ReferenceEquals(projected, value) && NullableValue.TryUnwrap(projected, projected.GetType(), out unwrapped, out unwrappedType, out hasNullable))
            {
                if (!hasNullable || unwrapped == null) return JSONNull.CreateOrGet();
                return ExpandValue(unwrapped, depth, maxDepth, host, visited, ref budget);
            }

            type = projected.GetType();
            if (IsUnityObjectType(type))
            {
                var uName = SafeNameOf(projected, host) ?? "";
                return new JSONString(String.IsNullOrEmpty(uName) ? type.Name : (type.Name + "(" + uName + ")"));
            }

            if (budget <= 0) return new JSONString("[" + type.Name + "]");

            // 1. Dictionary（托管 IDictionary + IL2CPP 反射字典）
            if (IsDictionary(projected, type))
            {
                if (visited.Contains(projected)) return new JSONString("[circular]");
                if (depth > maxDepth) return new JSONString("[Dictionary:" + type.Name + "]");
                --budget;
                visited.Add(projected);
                try
                {
                    var obj = new JSONObject();
                    int count = 0;
                    IEnumerable<KeyValuePair<object, object>> dictItems = host.TryReadDictionary != null ? host.TryReadDictionary(projected, MaxDictEntries) : null;
                    foreach (var entry in dictItems ?? EnumerateDictionary(projected))
                    {
                        if (++count > MaxDictEntries || budget <= 0) break;
                        var keyText = Convert.ToString(entry.Key, CultureInfo.InvariantCulture) ?? "";
                        obj[keyText] = ExpandValue(entry.Value, depth + 1, maxDepth, host, visited, ref budget);
                    }
                    return obj;
                }
                finally { visited.Remove(projected); }
            }

            // 2. List / Array（托管 IList + IL2CPP List）
            if (IsList(projected, type))
            {
                if (visited.Contains(projected)) return new JSONString("[circular]");
                if (depth > maxDepth) return new JSONString("[List:" + type.Name + "]");
                --budget;
                visited.Add(projected);
                try
                {
                    var arr = new JSONArray();
                    int count = 0;
                    IEnumerable<object> seqItems = host.TryReadList != null ? host.TryReadList(projected, MaxListEntries) : null;
                    foreach (var item in seqItems ?? EnumerateSequence(projected))
                    {
                        if (++count > MaxListEntries || budget <= 0) break;
                        arr.Add(ExpandValue(item, depth + 1, maxDepth, host, visited, ref budget));
                    }
                    return arr;
                }
                finally { visited.Remove(projected); }
            }

            // 3. 嵌套游戏对象 / 结构体
            if (IsGameType(type))
            {
                if (!type.IsValueType && visited.Contains(projected)) return new JSONString("[circular]");
                if (depth > maxDepth) return new JSONString("[" + type.Name + "]");
                --budget;
                if (!type.IsValueType) visited.Add(projected);
                try
                {
                    var members = GetFieldMembers(type, false, host);
                    var obj = new JSONObject();
                    int added = 0;
                    for (int i = 0; i < members.Count && added < 24 && budget > 0; ++i)
                    {
                        var m = members[i];
                        var clean = NormalizeMemberName(m.Name ?? "");
                        if (ShouldSkipMemberName(clean) || obj[clean] != null) continue;
                        object fv;
                        try { fv = ReadMember(m, projected); }
                        catch { continue; }
                        if (fv == null) continue;
                        obj[clean] = ExpandValue(fv, depth + 1, maxDepth, host, visited, ref budget);
                        ++added;
                    }
                    return added > 0 ? (JSONNode)obj : new JSONString(type.FullName ?? type.Name);
                }
                finally { if (!type.IsValueType) visited.Remove(projected); }
            }

            return new JSONString(type.FullName ?? type.Name);
        }

        private static bool ShouldScanStaticType(Type type, string query, List<string> queryTokens, ProgressionHost host)
        {
            if (!IsGameType(type) || type.IsEnum || type.IsInterface || type.ContainsGenericParameters) return false;
            var tName = type.Name ?? "";
            if (tName.Contains("PrivateImplementationDetails")) return false;
            // 纯元数据检查（绝不触碰任何静态字段值，避免触发无关静态构造函数）
            if (MatchesAnyToken(tName, ProgressionTokens)) return true;
            if (queryTokens.Count > 0 && TextMatchesQuery(tName, query, queryTokens)) return true;
            var members = GetFieldMembers(type, true, host);
            for (int i = 0; i < members.Count; ++i)
            {
                var clean = NormalizeMemberName(members[i].Name ?? "");
                if (MatchesAnyToken(clean, ProgressionTokens)) return true;
                if (queryTokens.Count > 0 && TextMatchesQuery(clean, query, queryTokens)) return true;
            }
            return false;
        }

        private static IEnumerable<Type> DefaultStaticTypes()
        {
            foreach (var obj in ValueSearch.StaticRoots())
            {
                var t = obj as Type;
                if (t != null) yield return t;
            }
        }

        private static List<MemberInfo> GetFieldMembers(Type type, bool staticOnly, ProgressionHost host)
        {
            var result = new List<MemberInfo>();
            var all = TypeSearch.CollectHierarchyMembers(type, staticOnly);
            for (int i = 0; i < all.Count; ++i)
            {
                var m = all[i];
                if (m is MethodInfo) continue;
                var f = m as FieldInfo;
                var p = m as PropertyInfo;
                if (f != null && f.IsStatic != staticOnly) continue;
                if (p != null)
                {
                    var getter = p.GetGetMethod(true);
                    if (getter == null || getter.IsStatic != staticOnly) continue;
                }
                if (!host.IsField(m)) continue;
                var mt = MemberType(m);
                if (mt == null || mt.IsPointer || mt.IsByRef || mt == typeof(IntPtr) || mt == typeof(UIntPtr)) continue;
                if (typeof(Delegate).IsAssignableFrom(mt) || typeof(MemberInfo).IsAssignableFrom(mt) || typeof(Assembly).IsAssignableFrom(mt)) continue;
                result.Add(m);
            }
            return result;
        }

        private static Type MemberType(MemberInfo m)
        {
            var f = m as FieldInfo;
            if (f != null) return f.FieldType;
            var p = m as PropertyInfo;
            return p != null ? p.PropertyType : null;
        }

        private static object ReadMember(MemberInfo m, object owner)
        {
            var f = m as FieldInfo;
            if (f != null) return f.GetValue(owner);
            var p = m as PropertyInfo;
            return p != null ? p.GetValue(owner, null) : null;
        }

        private static string ReadStringMember(object target, string name)
        {
            if (target == null) return null;
            const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            for (var t = target.GetType(); t != null && !TypeSearch.IsHierarchyStop(t); t = t.BaseType)
            {
                try
                {
                    var p = t.GetProperty(name, flags | BindingFlags.DeclaredOnly);
                    if (p != null && p.CanRead && p.GetIndexParameters().Length == 0 && p.PropertyType == typeof(string))
                        return p.GetValue(target, null) as string;
                    var f = t.GetField(name, flags | BindingFlags.DeclaredOnly);
                    if (f != null && f.FieldType == typeof(string))
                        return f.GetValue(target) as string;
                }
                catch { }
            }
            return null;
        }

        private static string SafeNameOf(object obj, ProgressionHost host)
        {
            try
            {
                var n = host.NameOf != null ? host.NameOf(obj) : null;
                if (!String.IsNullOrEmpty(n)) return n;
            }
            catch { }
            return ReadStringMember(obj, "name");
        }

        private static bool IsDictionary(object obj, Type type)
        {
            if (obj is IDictionary) return true;
            var full = type.FullName ?? "";
            return full.StartsWith("Il2CppSystem.Collections.Generic.Dictionary`", StringComparison.Ordinal);
        }

        private static bool IsList(object obj, Type type)
        {
            if (type == typeof(byte[]) || type == typeof(sbyte[])) return false;
            if (obj is IList) return true;
            var full = type.FullName ?? "";
            return full.StartsWith("Il2CppSystem.Collections.Generic.List`", StringComparison.Ordinal);
        }

        private static IEnumerable<KeyValuePair<object, object>> EnumerateDictionary(object dict)
        {
            var managed = dict as IDictionary;
            if (managed != null)
            {
                foreach (DictionaryEntry e in managed)
                    yield return new KeyValuePair<object, object>(e.Key, e.Value);
                yield break;
            }
            var type = dict.GetType();
            var keysProp = type.GetProperty("Keys", BindingFlags.Instance | BindingFlags.Public);
            PropertyInfo indexer = null;
            foreach (var p in type.GetProperties(BindingFlags.Instance | BindingFlags.Public))
                if (p.Name == "Item" && p.GetIndexParameters().Length == 1) { indexer = p; break; }
            if (keysProp == null || indexer == null) yield break;
            object keysObj;
            try { keysObj = keysProp.GetValue(dict, null); } catch { yield break; }
            foreach (var key in EnumerateSequence(keysObj))
            {
                object val;
                try { val = indexer.GetValue(dict, new[] { key }); } catch { continue; }
                yield return new KeyValuePair<object, object>(key, val);
            }
        }

        private static IEnumerable<object> EnumerateSequence(object seq)
        {
            if (seq == null) yield break;
            var managed = seq as IEnumerable;
            if (managed != null)
            {
                foreach (var item in managed) yield return item;
                yield break;
            }
            object enumerator;
            MethodInfo moveNext;
            PropertyInfo current;
            try
            {
                var getEnum = seq.GetType().GetMethod("GetEnumerator", Type.EmptyTypes);
                if (getEnum == null) yield break;
                enumerator = getEnum.Invoke(seq, null);
                if (enumerator == null) yield break;
                moveNext = enumerator.GetType().GetMethod("MoveNext", Type.EmptyTypes);
                current = enumerator.GetType().GetProperty("Current");
                if (moveNext == null || current == null) yield break;
            }
            catch { yield break; }

            while (true)
            {
                bool moved;
                try { moved = (bool)moveNext.Invoke(enumerator, null); } catch { yield break; }
                if (!moved) yield break;
                object item;
                try { item = current.GetValue(enumerator, null); } catch { continue; }
                yield return item;
            }
        }

        private static bool IsBinaryText(string text)
        {
            if (text.StartsWith("UnityFS", StringComparison.Ordinal)
                || text.StartsWith("UnityWeb", StringComparison.Ordinal)
                || text.StartsWith("UnityRaw", StringComparison.Ordinal))
                return true;
            int checkLen = Math.Min(text.Length, 2048);
            int controlCount = 0;
            for (int i = 0; i < checkLen; ++i)
            {
                char c = text[i];
                if (c == '\0') return true;
                if (c < 0x09 || (c >= 0x0E && c < 0x20)) ++controlCount;
            }
            return checkLen > 0 && (controlCount * 10 > checkLen);
        }

        private static bool LooksStructuredScript(string text)
        {
            var trimmed = text.TrimStart();
            if (trimmed.Length == 0) return false;
            if (trimmed[0] == '{' || trimmed[0] == '[' || trimmed[0] == '<') return true;
            return text.Contains("title:") || text.Contains("<<if") || text.Contains("@if") || text.Contains("condition") || text.Contains("achievement");
        }

        private static string BuildPreview(string text, int matchPos, int maxChars, out bool truncated)
        {
            if (text.Length <= maxChars)
            {
                truncated = false;
                return text;
            }
            truncated = true;
            if (matchPos > maxChars / 2)
            {
                int start = Math.Max(0, matchPos - maxChars / 3);
                int len = Math.Min(maxChars, text.Length - start);
                return (start > 0 ? "…" : "") + text.Substring(start, len) + (start + len < text.Length ? "…" : "");
            }
            return text.Substring(0, maxChars) + "…";
        }

        private static bool JsonMatchesQuery(JSONNode node, string query, List<string> tokens)
        {
            if (node == null) return false;
            if (node.IsString || node.IsNumber || node.IsBoolean)
                return TextMatchesQuery(node.Value ?? "", query, tokens);
            if (node.IsObject)
            {
                foreach (var kv in node.AsObject)
                {
                    if (TextMatchesQuery(kv.Key, query, tokens)) return true;
                    if (JsonMatchesQuery(kv.Value, query, tokens)) return true;
                }
                return false;
            }
            if (node.IsArray)
            {
                foreach (var child in node.AsArray.Children)
                    if (JsonMatchesQuery(child, query, tokens)) return true;
                return false;
            }
            return false;
        }

        private static List<string> SplitQueryTokens(string query)
        {
            var tokens = new List<string>();
            if (String.IsNullOrEmpty(query)) return tokens;
            var parts = query.Split(new[] { ' ', '\t', '\r', '\n', '_', '-', '.', '/', '\\', ',', ';' }, StringSplitOptions.RemoveEmptyEntries);
            for (int i = 0; i < parts.Length; ++i)
            {
                var p = parts[i].Trim().ToLowerInvariant();
                if (p.Length > 0 && !tokens.Contains(p)) tokens.Add(p);
            }
            return tokens;
        }

        private static bool TextMatchesQuery(string text, string rawQuery, List<string> tokens)
        {
            if (String.IsNullOrEmpty(text)) return false;
            if (!String.IsNullOrEmpty(rawQuery) && text.IndexOf(rawQuery, StringComparison.OrdinalIgnoreCase) >= 0) return true;
            if (tokens.Count == 0) return false;
            var lower = text.ToLowerInvariant();
            if (tokens.Count == 1) return lower.Contains(tokens[0]);
            // 多词查询（如 "True Ending"）：既支持完整短语，也支持去空格拼接（如 "TrueEnding"）或全部词命中
            var compact = String.Concat(tokens.ToArray());
            if (compact.Length > 0 && lower.Contains(compact)) return true;
            for (int i = 0; i < tokens.Count; ++i)
                if (!lower.Contains(tokens[i])) return false;
            return true;
        }

        private static int FindFirstMatchIndex(string text, string rawQuery, List<string> tokens)
        {
            if (String.IsNullOrEmpty(text)) return -1;
            if (!String.IsNullOrEmpty(rawQuery))
            {
                int idx = text.IndexOf(rawQuery, StringComparison.OrdinalIgnoreCase);
                if (idx >= 0) return idx;
            }
            if (tokens.Count > 1)
            {
                var compact = String.Concat(tokens.ToArray());
                int cIdx = text.IndexOf(compact, StringComparison.OrdinalIgnoreCase);
                if (cIdx >= 0) return cIdx;
                // 所有 token 都出现时返回第一个 token 的位置
                int first = -1;
                for (int i = 0; i < tokens.Count; ++i)
                {
                    int p = text.IndexOf(tokens[i], StringComparison.OrdinalIgnoreCase);
                    if (p < 0) return -1;
                    if (first < 0 || p < first) first = p;
                }
                return first;
            }
            if (tokens.Count == 1) return text.IndexOf(tokens[0], StringComparison.OrdinalIgnoreCase);
            return -1;
        }

        private static bool MatchesAnyToken(string name, string[] tokens)
        {
            if (String.IsNullOrEmpty(name)) return false;
            var lower = name.ToLowerInvariant();
            for (int i = 0; i < tokens.Length; ++i)
                if (lower.Contains(tokens[i])) return true;
            return false;
        }

        private static string NormalizeMemberName(string name)
        {
            if (name.Length > 17 && name[0] == '<')
            {
                int end = name.IndexOf(">k__BackingField", StringComparison.Ordinal);
                if (end > 1) return name.Substring(1, end - 1);
            }
            return name;
        }

        private static bool ShouldSkipMemberName(string name)
        {
            if (String.IsNullOrEmpty(name)) return true;
            if (name.StartsWith("NativeFieldInfoPtr_", StringComparison.Ordinal)
                || name.StartsWith("NativeMethodInfoPtr_", StringComparison.Ordinal)
                || name.StartsWith("Il2Cpp", StringComparison.Ordinal))
                return true;
            return false;
        }

        private static bool IsUnityObjectType(Type type)
        {
            for (var c = type; c != null; c = c.BaseType)
                if (c.FullName == "UnityEngine.Object") return true;
            return false;
        }

        private static bool IsGameType(Type type)
        {
            if (type == null) return false;
            var full = type.FullName ?? "";
            if (full.Length == 0) return false;
            if (full.StartsWith("System.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppSystem.", StringComparison.Ordinal)
                || full.StartsWith("UnityEngine.", StringComparison.Ordinal)
                || full.StartsWith("Unity.", StringComparison.Ordinal)
                || full.StartsWith("TMPro.", StringComparison.Ordinal)
                || full.StartsWith("BepInEx.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppInterop.", StringComparison.Ordinal)
                || full.StartsWith("UnityTools.", StringComparison.Ordinal)
                || full.StartsWith("SimpleJSON.", StringComparison.Ordinal))
                return false;
            var asmName = type.Assembly != null ? (type.Assembly.GetName().Name ?? "") : "";
            return !TypeSearch.ExcludedFromValueScan(asmName);
        }

        private static int Clamp(int value, int min, int max)
        {
            return value < min ? min : (value > max ? max : value);
        }
    }
}
