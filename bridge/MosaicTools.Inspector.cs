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
    // 多信号一步式去马赛克诊断（POST /mosaic/inspect，4 ms 帧预算协作让出）
    public static class MosaicInspector
    {
        private const int MaxInspectorCacheEntries = 2048;

        private sealed class ScoredRow
        {
            public int Score;
            public int Order;
            public JSONObject Row;
        }

        // Fixed-size Top-K min-heap: keeps at most K highest-scoring rows in O(N log K) time and O(K) memory.
        private sealed class TopKMinHeap
        {
            private readonly int _capacity;
            private readonly List<ScoredRow> _heap;
            private int _totalSeen;
            private int _seq;

            public TopKMinHeap(int capacity)
            {
                _capacity = Math.Max(1, capacity);
                _heap = new List<ScoredRow>(_capacity);
            }

            public int TotalSeen { get { return _totalSeen; } }
            public int Count { get { return _heap.Count; } }

            public void Push(int score, JSONObject row)
            {
                ++_totalSeen;
                var item = new ScoredRow { Score = score, Order = ++_seq, Row = row };
                if (_heap.Count < _capacity)
                {
                    _heap.Add(item);
                    SiftUp(_heap.Count - 1);
                    return;
                }
                if (IsBetter(item, _heap[0]))
                {
                    _heap[0] = item;
                    SiftDown(0);
                }
            }

            public void MergeFrom(TopKMinHeap other)
            {
                if (other == null) return;
                _totalSeen += other._totalSeen;
                for (int i = 0; i < other._heap.Count; ++i)
                {
                    var item = other._heap[i];
                    if (_heap.Count < _capacity)
                    {
                        _heap.Add(item);
                        SiftUp(_heap.Count - 1);
                    }
                    else if (IsBetter(item, _heap[0]))
                    {
                        _heap[0] = item;
                        SiftDown(0);
                    }
                }
            }

            public JSONArray ToDescendingJsonArray()
            {
                var sorted = new List<ScoredRow>(_heap);
                sorted.Sort((a, b) =>
                {
                    int cmp = b.Score.CompareTo(a.Score);
                    return cmp != 0 ? cmp : a.Order.CompareTo(b.Order);
                });
                var arr = new JSONArray();
                for (int i = 0; i < sorted.Count; ++i) arr.Add(sorted[i].Row);
                return arr;
            }

            private static bool IsBetter(ScoredRow candidate, ScoredRow incumbent)
            {
                if (candidate.Score != incumbent.Score) return candidate.Score > incumbent.Score;
                return candidate.Order < incumbent.Order;
            }

            private void SiftUp(int idx)
            {
                while (idx > 0)
                {
                    int parent = (idx - 1) >> 1;
                    // Min-heap root holds the WORST item among the top K.
                    if (!IsBetter(_heap[parent], _heap[idx])) break;
                    var tmp = _heap[parent]; _heap[parent] = _heap[idx]; _heap[idx] = tmp;
                    idx = parent;
                }
            }

            private void SiftDown(int idx)
            {
                int count = _heap.Count;
                while (true)
                {
                    int left = (idx << 1) + 1;
                    int right = left + 1;
                    int worst = idx;
                    if (left < count && IsBetter(_heap[worst], _heap[left])) worst = left;
                    if (right < count && IsBetter(_heap[worst], _heap[right])) worst = right;
                    if (worst == idx) break;
                    var tmp = _heap[idx]; _heap[idx] = _heap[worst]; _heap[worst] = tmp;
                    idx = worst;
                }
            }
        }

        private sealed class ShaderApiMethods
        {
            public MethodInfo GetCount;
            public MethodInfo GetName;
            public MethodInfo GetPropType;
        }

        private sealed class InspectCache
        {
            public readonly BoundedLruCache<int, List<JSONNode>> ShaderPropCache = new BoundedLruCache<int, List<JSONNode>>(MaxInspectorCacheEntries);
            public readonly BoundedLruCache<int, List<string>> MaterialKwCache = new BoundedLruCache<int, List<string>>(MaxInspectorCacheEntries);
            public readonly Dictionary<Type, List<MemberInfo>> SwitchTypeCache = new Dictionary<Type, List<MemberInfo>>();
            public readonly Dictionary<Type, MethodInfo> InstanceIdCache = new Dictionary<Type, MethodInfo>();
            public readonly Dictionary<Type, ShaderApiMethods> ShaderApiCache = new Dictionary<Type, ShaderApiMethods>();
            public readonly BoundedLruCache<string, int> ShaderCounts = new BoundedLruCache<string, int>(MaxInspectorCacheEntries, StringComparer.Ordinal);
        }

        public static IEnumerable<JSONNode> InspectFrames(JSONNode args, MosaicHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            var query = args == null ? "" : (args["query"].Value ?? "").Trim();
            var includeAll = args != null && args["includeAll"].AsBool;
            var limit = args != null && args["limit"].AsInt > 0 ? Math.Min(args["limit"].AsInt, 200) : 50;

            var rendererRows = new TopKMinHeap(limit);
            var weakRendererRows = new TopKMinHeap(limit);
            var cameraRows = new TopKMinHeap(limit);
            var switchRows = new TopKMinHeap(limit);
            var unsupported = new JSONArray();
            var cache = new InspectCache();

            int rendererCount = 0;
            int graphicCount = 0;
            int cameraCount = 0;
            int behaviourCount = 0;
            bool hasCubism = false;

            var clock = Stopwatch.StartNew();

            // 1. Renderers
            if (host.FindRenderers != null)
            {
                foreach (var raw in host.FindRenderers())
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    try
                    {
                        var comp = ProjectIfNeeded(host, raw);
                        if (!host.IsAlive(comp)) continue;
                        ++rendererCount;
                        var typeName = comp.GetType().FullName ?? "";
                        if (!hasCubism && typeName.IndexOf("Cubism", StringComparison.OrdinalIgnoreCase) >= 0) hasCubism = true;
                        InspectRenderable(comp, true, query, host, cache, rendererRows, weakRendererRows);
                    }
                    catch (Exception error)
                    {
                        unsupported.Add(new JSONObject { ["stage"] = "renderer", ["reason"] = (error.InnerException ?? error).Message });
                    }
                }
            }

            // 2. UI Graphics
            if (host.FindGraphics != null)
            {
                foreach (var raw in host.FindGraphics())
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    try
                    {
                        var comp = ProjectIfNeeded(host, raw);
                        if (!host.IsAlive(comp)) continue;
                        ++graphicCount;
                        InspectRenderable(comp, false, query, host, cache, rendererRows, weakRendererRows);
                    }
                    catch (Exception error)
                    {
                        unsupported.Add(new JSONObject { ["stage"] = "graphic", ["reason"] = (error.InnerException ?? error).Message });
                    }
                }
            }

            // 3. Camera post-processing effects
            if (host.FindCameras != null)
            {
                foreach (var rawCam in host.FindCameras())
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    try
                    {
                        var cam = ProjectIfNeeded(host, rawCam);
                        if (!host.IsAlive(cam)) continue;
                        ++cameraCount;
                        foreach (var rawEff in EnumerateCameraEffects(cam, host))
                        {
                            var eff = ProjectIfNeeded(host, rawEff);
                            if (!host.IsAlive(eff) || host.SameObject(eff, cam)) continue;
                            InspectCameraEffect(eff, query, host, cameraRows);
                        }
                    }
                    catch (Exception error)
                    {
                        unsupported.Add(new JSONObject { ["stage"] = "camera", ["reason"] = (error.InnerException ?? error).Message });
                    }
                }
            }

            // 4. Mosaic switch components (MonoBehaviours — safe field/field-backed property scan via TypeSearch.CollectHierarchyMembers)
            if (host.FindMonoBehaviours != null)
            {
                foreach (var rawMb in host.FindMonoBehaviours())
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    try
                    {
                        var mb = ProjectIfNeeded(host, rawMb);
                        if (!host.IsAlive(mb)) continue;
                        ++behaviourCount;
                        var type = mb.GetType();
                        var fullName = type.FullName ?? "";
                        if (!hasCubism && fullName.IndexOf("Cubism", StringComparison.OrdinalIgnoreCase) >= 0) hasCubism = true;
                        if (!MosaicReflect.IsGameBehaviourType(type)) continue;
                        InspectSwitchBehaviour(mb, type, query, host, cache, switchRows);
                    }
                    catch (Exception error)
                    {
                        unsupported.Add(new JSONObject { ["stage"] = "switch", ["reason"] = (error.InnerException ?? error).Message });
                    }
                }
            }

            int strongCount = rendererRows.TotalSeen + cameraRows.TotalSeen + switchRows.TotalSeen;
            int weakIgnoredCount = includeAll ? 0 : weakRendererRows.TotalSeen;
            if (includeAll)
                rendererRows.MergeFrom(weakRendererRows);

            var topShaderPairs = cache.ShaderCounts.SnapshotPairs();
            topShaderPairs.Sort((a, b) =>
            {
                int cmp = b.Value.CompareTo(a.Value);
                return cmp != 0 ? cmp : StringComparer.Ordinal.Compare(a.Key, b.Key);
            });
            var topShaders = new JSONArray();
            for (int i = 0; i < topShaderPairs.Count && i < 5; ++i)
                topShaders.Add(topShaderPairs[i].Key);

            var result = new JSONObject();
            var overview = host.SceneSummary != null ? host.SceneSummary() : new JSONObject();
            overview["runtime"] = host.Runtime ?? "mono";
            overview["rendererCount"] = rendererCount;
            overview["graphicCount"] = graphicCount;
            overview["cameraCount"] = cameraCount;
            overview["monoBehaviourCount"] = behaviourCount;
            overview["hasCubism"] = hasCubism;
            overview["activeUndoBatches"] = LiveDemosaic.UndoStackDepth;
            overview["eikanya"] = BuildEikanyaStatus();

            result["sceneOverview"] = overview;
            result["renderers"] = rendererRows.ToDescendingJsonArray();
            result["totalRenderers"] = rendererRows.TotalSeen;
            result["cameraEffects"] = cameraRows.ToDescendingJsonArray();
            result["switches"] = switchRows.ToDescendingJsonArray();
            result["strongCount"] = strongCount;
            result["weakIgnoredCount"] = weakIgnoredCount;
            result["uniqueShadersScanned"] = cache.ShaderCounts.Count;
            result["topShaders"] = topShaders;
            result["assessment"] = strongCount == 0 ? "no-runtime-mosaic-detected" : "candidates-found";
            result["unsupported"] = unsupported;

            // Optional live config readback in the same round-trip when controller passes configGuids
            if (args != null && args["configGuids"].IsArray && args["configGuids"].Count > 0)
            {
                try
                {
                    var cfgNode = DemosaicBridge.Config(new JSONObject { ["guids"] = args["configGuids"], ["reload"] = false });
                    if (cfgNode != null && cfgNode["configs"] != null) result["configs"] = cfgNode["configs"];
                }
                catch { }
            }

            yield return result;
        }

        private static object ProjectIfNeeded(MosaicHost host, object raw)
        {
            if (raw == null || host.PreProjected || host.Project == null) return raw;
            return host.Project(raw);
        }

        // Static-only status: T1 inspect_demosaic_scene NEVER reflects live DemosaicEngine.Instance or calls DemosaicBridge.Action("status").
        private static JSONObject BuildEikanyaStatus()
        {
            var status = new JSONObject();
            status["loaded"] = DemosaicBridge.IsLoaded;
            status["available"] = DemosaicBridge.ActionsAvailable;
            status["blockedOnUnity6Urp"] = DemosaicBridge.IsUnity6Il2CppUrp();
            status["reason"] = DemosaicBridge.ActionsReason;
            return status;
        }

        private static IEnumerable<object> EnumerateCameraEffects(object cam, MosaicHost host)
        {
            if (host.GetCameraEffects != null)
            {
                foreach (var item in host.GetCameraEffects(cam)) yield return item;
                yield break;
            }
            var go = MosaicReflect.GetGameObject(cam);
            if (go == null) yield break;
            var getComps = go.GetType().GetMethod("GetComponents", MosaicReflect.InstanceFlags, null, Type.EmptyTypes, null);
            if (getComps == null || !UnsafeInteropGuard.IsSafe(getComps)) yield break;
            var raw = getComps.Invoke(go, null) as IEnumerable;
            if (raw == null) yield break;
            foreach (var item in raw) yield return item;
        }

        private static void InspectRenderable(object comp, bool isRenderer, string query, MosaicHost host,
            InspectCache cache, TopKMinHeap hits, TopKMinHeap weakHits)
        {
            var go = MosaicReflect.GetGameObject(comp);
            var goName = MosaicReflect.GetString(go, "name");
            var parentName = MosaicReflect.ParentName(go);
            var path = MosaicReflect.HierarchyPath(go);
            var scene = MosaicReflect.ScenePath(go);

            int bestScore = 0;
            var signals = new JSONArray();
            var matchedMaterials = new JSONArray();
            bool hasActiveProp = false;
            bool hasActiveKeyword = false;
            int matchedSlotCount = 0;

            int goScore = ScoreWithQuery(goName, query);
            if (goScore > 0) { bestScore = Math.Max(bestScore, goScore); signals.Add("object-name:" + goName); }
            int parentScore = ScoreWithQuery(parentName, query);
            if (parentScore >= 2) { bestScore = Math.Max(bestScore, parentScore - 1); signals.Add("parent-name:" + parentName); }

            // Check sharedMesh on SkinnedMeshRenderer (no extra GetComponent calls)
            var sharedMesh = MosaicReflect.GetMember(comp, "sharedMesh");
            if (sharedMesh != null && host.IsAlive(sharedMesh))
            {
                var meshName = MosaicReflect.GetString(sharedMesh, "name");
                int meshScore = ScoreWithQuery(meshName, query);
                if (meshScore > 0) { bestScore = Math.Max(bestScore, meshScore); signals.Add("mesh-name:" + meshName); }
            }

            object rawMats;
            var materials = MosaicReflect.ReadMaterialList(comp, isRenderer, out rawMats, host);
            for (int i = 0; i < materials.Count; ++i)
            {
                var mat = materials[i];
                if (mat == null || !host.IsAlive(mat)) continue;
                var matName = MosaicReflect.GetString(mat, "name");
                var shader = MosaicReflect.GetMember(mat, "shader");
                var shaderAlive = shader != null && host.IsAlive(shader);
                var shaderName = shaderAlive ? MosaicReflect.GetString(shader, "name") : "";
                if (!String.IsNullOrEmpty(shaderName))
                {
                    int prevCount;
                    cache.ShaderCounts.TryGet(shaderName, out prevCount);
                    cache.ShaderCounts.Set(shaderName, prevCount + 1);
                }

                int matScore = ScoreWithQuery(matName, query);
                int shaderScore = ScoreWithQuery(shaderName, query);

                var skipShaderProps = shaderAlive && MosaicNames.IsExcludedEngineName(shaderName);
                var matchedProps = skipShaderProps ? new JSONArray() : FindMatchedShaderProperties(mat, shaderAlive ? shader : null, cache);
                var matchedKws = FindMatchedKeywords(mat, cache);

                bool slotHit = matScore > 0 || shaderScore > 0 || matchedProps.Count > 0 || matchedKws.Count > 0;
                if (!slotHit) continue;

                ++matchedSlotCount;
                if (matScore > 0) { bestScore = Math.Max(bestScore, matScore); signals.Add("material:" + matName); }
                if (shaderScore > 0) { bestScore = Math.Max(bestScore, shaderScore); signals.Add("shader:" + shaderName); }
                if (matchedProps.Count > 0)
                {
                    bestScore = Math.Max(bestScore, 3);
                    foreach (var p in matchedProps.Children)
                    {
                        var val = p["value"].AsFloat;
                        if (Math.Abs(val) > 1e-4f) hasActiveProp = true;
                        signals.Add("shader-prop:" + p["name"].Value + "=" + p["value"].Value);
                    }
                }
                if (matchedKws.Count > 0)
                {
                    bestScore = Math.Max(bestScore, 3);
                    hasActiveKeyword = true;
                    foreach (var kw in matchedKws.Children) signals.Add("keyword:" + kw.Value);
                }

                var matRow = new JSONObject
                {
                    ["index"] = i,
                    ["name"] = matName,
                    ["shader"] = shaderName
                };
                if (matchedProps.Count > 0) matRow["matchedProperties"] = matchedProps;
                if (matchedKws.Count > 0) matRow["matchedKeywords"] = matchedKws;
                matchedMaterials.Add(matRow);
            }

            if (bestScore <= 0) return;

            string recommended;
            if (hasActiveProp) recommended = "zero-shader-prop";
            else if (hasActiveKeyword) recommended = "disable-keyword";
            else if (isRenderer && materials.Count > 1 && matchedSlotCount > 0 && matchedSlotCount < materials.Count) recommended = "transparent-slot";
            else recommended = "disable-renderer";

            var row = new JSONObject
            {
                ["objectId"] = host.Register(comp),
                ["gameObjectId"] = go == null ? "" : host.Register(go),
                ["kind"] = isRenderer ? "renderer" : "graphic",
                ["type"] = comp.GetType().AssemblyQualifiedName,
                ["name"] = goName,
                ["path"] = path,
                ["scene"] = scene,
                ["enabled"] = MosaicReflect.GetBool(comp, "enabled", true),
                ["activeSelf"] = go == null ? true : MosaicReflect.GetBool(go, "activeSelf", true),
                ["materialCount"] = materials.Count,
                ["materials"] = matchedMaterials,
                ["score"] = bestScore + (hasActiveProp ? 2 : 0) + (hasActiveKeyword ? 1 : 0),
                ["signals"] = signals,
                ["recommendedMode"] = recommended
            };

            int finalScore = row["score"].AsInt;
            if (bestScore >= 2) hits.Push(finalScore, row);
            else weakHits.Push(finalScore, row);
        }

        private static int GetObjectIdKey(object obj, InspectCache cache)
        {
            var type = obj.GetType();
            MethodInfo getId;
            if (!cache.InstanceIdCache.TryGetValue(type, out getId))
            {
                getId = type.GetMethod("GetInstanceID", MosaicReflect.InstanceFlags, null, Type.EmptyTypes, null);
                cache.InstanceIdCache[type] = getId;
            }
            if (getId != null && UnsafeInteropGuard.IsSafe(getId))
            {
                try
                {
                    int id = Convert.ToInt32(getId.Invoke(obj, null), CultureInfo.InvariantCulture);
                    if (id != 0) return id;
                }
                catch { }
            }
            return RuntimeHelpers.GetHashCode(obj);
        }

        private static JSONArray FindMatchedShaderProperties(object mat, object shader, InspectCache cache)
        {
            var props = new JSONArray();
            var seen = new HashSet<string>(StringComparer.Ordinal);
            bool usedShaderApi = false;

            if (shader != null)
            {
                int shaderKey = GetObjectIdKey(shader, cache);
                List<JSONNode> cachedProps;
                if (!cache.ShaderPropCache.TryGet(shaderKey, out cachedProps))
                {
                    var shaderType = shader.GetType();
                    ShaderApiMethods api;
                    if (!cache.ShaderApiCache.TryGetValue(shaderType, out api))
                    {
                        var getCount = shaderType.GetMethod("GetPropertyCount", MosaicReflect.InstanceFlags, null, Type.EmptyTypes, null);
                        var getName = shaderType.GetMethod("GetPropertyName", MosaicReflect.InstanceFlags, null, new[] { typeof(int) }, null);
                        var getPropType = shaderType.GetMethod("GetPropertyType", MosaicReflect.InstanceFlags, null, new[] { typeof(int) }, null);
                        api = new ShaderApiMethods
                        {
                            GetCount = getCount != null && UnsafeInteropGuard.IsSafe(getCount) ? getCount : null,
                            GetName = getName != null && UnsafeInteropGuard.IsSafe(getName) ? getName : null,
                            GetPropType = getPropType != null && UnsafeInteropGuard.IsSafe(getPropType) ? getPropType : null
                        };
                        cache.ShaderApiCache[shaderType] = api;
                    }
                    if (api.GetCount != null && api.GetName != null)
                    {
                        try
                        {
                            int count = Convert.ToInt32(api.GetCount.Invoke(shader, null), CultureInfo.InvariantCulture);
                            if (count > 0)
                            {
                                cachedProps = new List<JSONNode>();
                                var shaderSeen = new HashSet<string>(StringComparer.Ordinal);
                                for (int i = 0; i < count; ++i)
                                {
                                    var propName = api.GetName.Invoke(shader, new object[] { i }) as string;
                                    if (!MosaicNames.MatchesShaderProperty(propName) || !shaderSeen.Add(propName)) continue;
                                    var propType = api.GetPropType == null ? "Float" : Convert.ToString(api.GetPropType.Invoke(shader, new object[] { i }), CultureInfo.InvariantCulture);
                                    if (propType != null && (propType.IndexOf("Texture", StringComparison.OrdinalIgnoreCase) >= 0
                                        || propType.IndexOf("Color", StringComparison.OrdinalIgnoreCase) >= 0
                                        || propType.IndexOf("Vector", StringComparison.OrdinalIgnoreCase) >= 0))
                                        continue;
                                    cachedProps.Add(new JSONObject { ["name"] = propName, ["type"] = propType ?? "Float" });
                                }
                            }
                        }
                        catch { cachedProps = null; }
                    }
                    cache.ShaderPropCache.Set(shaderKey, cachedProps);
                }

                if (cachedProps != null)
                {
                    usedShaderApi = true;
                    for (int i = 0; i < cachedProps.Count; ++i)
                    {
                        var entry = cachedProps[i];
                        var propName = entry["name"].Value;
                        if (seen.Add(propName))
                            TryAddFloatProp(mat, propName, entry["type"].Value, props);
                    }
                }
            }

            if (!usedShaderApi)
            {
                for (int i = 0; i < MosaicNames.CommonShaderProperties.Length; ++i)
                {
                    var propName = MosaicNames.CommonShaderProperties[i];
                    if (!seen.Add(propName)) continue;
                    try
                    {
                        if (MosaicReflect.HasProperty(mat, propName))
                            TryAddFloatProp(mat, propName, "Float", props);
                    }
                    catch { }
                }
            }

            return props;
        }

        private static void TryAddFloatProp(object mat, string propName, string propType, JSONArray props)
        {
            try
            {
                var val = MosaicReflect.GetFloat(mat, propName);
                props.Add(new JSONObject
                {
                    ["name"] = propName,
                    ["type"] = propType,
                    ["value"] = val
                });
            }
            catch { }
        }

        private static JSONArray FindMatchedKeywords(object mat, InspectCache cache)
        {
            var matched = new JSONArray();
            try
            {
                int matKey = GetObjectIdKey(mat, cache);
                List<string> cachedKws;
                if (!cache.MaterialKwCache.TryGet(matKey, out cachedKws))
                {
                    cachedKws = new List<string>();
                    var kws = MosaicReflect.GetKeywords(mat);
                    for (int i = 0; i < kws.Count; ++i)
                        if (MosaicNames.MatchesShaderKeyword(kws[i])) cachedKws.Add(kws[i]);
                    cache.MaterialKwCache.Set(matKey, cachedKws);
                }
                for (int i = 0; i < cachedKws.Count; ++i)
                    matched.Add(cachedKws[i]);
            }
            catch { }
            return matched;
        }

        private static void InspectCameraEffect(object effect, string query, MosaicHost host, TopKMinHeap cameraRows)
        {
            var typeName = effect.GetType().Name;
            int score = ScoreWithQuery(typeName, query);
            if (score <= 0) return;

            var camSignals = new JSONArray();
            camSignals.Add("camera-effect:" + typeName);
            var go = MosaicReflect.GetGameObject(effect);
            var row = new JSONObject
            {
                ["objectId"] = host.Register(effect),
                ["gameObjectId"] = go == null ? "" : host.Register(go),
                ["kind"] = "camera-effect",
                ["type"] = effect.GetType().AssemblyQualifiedName,
                ["name"] = MosaicReflect.GetString(go, "name"),
                ["path"] = MosaicReflect.HierarchyPath(go),
                ["scene"] = MosaicReflect.ScenePath(go),
                ["enabled"] = MosaicReflect.GetBool(effect, "enabled", true),
                ["score"] = score,
                ["signals"] = camSignals,
                ["recommendedMode"] = "disable-camera-effect"
            };
            cameraRows.Push(score, row);
        }

        private static void InspectSwitchBehaviour(object mb, Type type, string query, MosaicHost host, InspectCache cache, TopKMinHeap switchRows)
        {
            int typeScore = ScoreWithQuery(type.Name, query);
            List<MemberInfo> members;
            if (!cache.SwitchTypeCache.TryGetValue(type, out members))
            {
                var rawMembers = TypeSearch.CollectHierarchyMembers(type, false);
                members = new List<MemberInfo>();
                for (int i = 0; i < rawMembers.Count; ++i)
                {
                    var member = rawMembers[i];
                    if (host.IsField != null && !host.IsField(member)) continue;
                    var field = member as FieldInfo;
                    var prop = member as PropertyInfo;
                    if (field == null && prop == null) continue;
                    if (prop != null && host.TryReadMember == null) continue;
                    if (field != null && field.IsStatic) continue;
                    if (prop != null && (prop.GetGetMethod(true) == null || prop.GetGetMethod(true).IsStatic)) continue;

                    var memberType = field != null ? field.FieldType : prop.PropertyType;
                    if (!IsSwitchValueType(memberType)) continue;
                    var mName = member.Name ?? "";
                    if (mName == "enabled" || (member.DeclaringType != null && !MosaicReflect.IsGameBehaviourType(member.DeclaringType))) continue;
                    members.Add(member);
                }
                cache.SwitchTypeCache[type] = members;
            }

            if (members.Count == 0) return;
            var go = MosaicReflect.GetGameObject(mb);

            for (int i = 0; i < members.Count; ++i)
            {
                var member = members[i];
                var field = member as FieldInfo;
                var prop = member as PropertyInfo;
                var memberType = field != null ? field.FieldType : prop.PropertyType;
                var name = member.Name ?? "";
                bool memberMatch = MosaicNames.MatchesSwitchMember(name)
                    || (!String.IsNullOrEmpty(query) && name.IndexOf(query, StringComparison.OrdinalIgnoreCase) >= 0);
                if (!memberMatch && !(typeScore >= 2 && memberType == typeof(bool))) continue;

                object val = null;
                try
                {
                    if (field != null) val = field.GetValue(mb);
                    else if (host.TryReadMember == null || !host.TryReadMember(mb, member, out val)) continue;
                }
                catch { continue; }

                bool writable = field != null ? !(field.IsInitOnly || field.IsLiteral) : prop.CanWrite;
                int score = Math.Max(typeScore, MosaicNames.MatchScore(name));
                if (score <= 0) score = 2;

                var row = new JSONObject
                {
                    ["objectId"] = host.Register(mb),
                    ["gameObjectId"] = go == null ? "" : host.Register(go),
                    ["type"] = type.AssemblyQualifiedName,
                    ["name"] = MosaicReflect.GetString(go, "name"),
                    ["path"] = MosaicReflect.HierarchyPath(go),
                    ["scene"] = MosaicReflect.ScenePath(go),
                    ["member"] = name,
                    ["memberType"] = memberType.FullName ?? memberType.Name,
                    ["value"] = val == null ? "null" : Convert.ToString(val, CultureInfo.InvariantCulture),
                    ["writable"] = writable,
                    ["score"] = score,
                    ["recommendedMode"] = "set-switch"
                };
                if (member.DeclaringType != type) row["declaringType"] = member.DeclaringType.FullName ?? member.DeclaringType.Name;
                switchRows.Push(score, row);
            }
        }

        private static bool IsSwitchValueType(Type t)
        {
            return t == typeof(bool) || t == typeof(int) || t == typeof(float) || t == typeof(byte) || t == typeof(short);
        }

        private static int ScoreWithQuery(string text, string query)
        {
            if (String.IsNullOrEmpty(text)) return 0;
            int score = MosaicNames.MatchScore(text);
            if (!String.IsNullOrEmpty(query) && text.IndexOf(query, StringComparison.OrdinalIgnoreCase) >= 0)
                score = Math.Max(score, 3);
            return score;
        }
    }
}
