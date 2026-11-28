using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    // Mono / IL2CPP 双运行时共享适配器：零 UnityEngine / Il2CppInterop 编译期引用，便于双运行时复用与无引擎单元测试。
    public sealed class MosaicHost
    {
        public string Runtime = "mono";
        public Func<string, object> Resolve;
        public Func<object, string> Register;
        public Func<object, object> Project = value => value;
        public Func<object, bool> IsAlive = value => value != null;
        public Func<object, object, bool> SameObject = (a, b) => ReferenceEquals(a, b);
        public Func<MemberInfo, bool> IsField = member => member is FieldInfo && !((FieldInfo)member).IsLiteral;
        public Func<IEnumerable<object>> FindRenderers;
        public Func<IEnumerable<object>> FindGraphics;
        public Func<IEnumerable<object>> FindCameras;
        public Func<IEnumerable<object>> FindMonoBehaviours;
        public Func<object, IEnumerable<object>> GetCameraEffects;
        public Func<JSONObject> SceneSummary;
        public Func<object, object> CreateTransparentMaterial;
    }

    internal static class MosaicReflect
    {
        internal const BindingFlags InstanceFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance;

        internal static object GetMember(object obj, string name)
        {
            if (obj == null) return null;
            for (var type = obj.GetType(); type != null; type = type.BaseType)
            {
                var prop = type.GetProperty(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.CanRead && prop.GetIndexParameters().Length == 0)
                    return prop.GetValue(obj, null);
                var field = type.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null)
                    return field.GetValue(obj);
            }
            return null;
        }

        internal static bool TryGetMember(object obj, string name, out object value)
        {
            value = null;
            if (obj == null) return false;
            for (var type = obj.GetType(); type != null; type = type.BaseType)
            {
                var prop = type.GetProperty(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.CanRead && prop.GetIndexParameters().Length == 0)
                {
                    value = prop.GetValue(obj, null);
                    return true;
                }
                var field = type.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null)
                {
                    value = field.GetValue(obj);
                    return true;
                }
            }
            return false;
        }

        internal static bool SetMember(object obj, string name, object value)
        {
            if (obj == null) return false;
            for (var type = obj.GetType(); type != null; type = type.BaseType)
            {
                var prop = type.GetProperty(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.CanWrite && prop.GetIndexParameters().Length == 0)
                {
                    prop.SetValue(obj, value, null);
                    return true;
                }
                var field = type.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null && !field.IsInitOnly && !field.IsLiteral)
                {
                    field.SetValue(obj, value);
                    return true;
                }
            }
            return false;
        }

        internal static string GetString(object obj, string name)
        {
            var val = GetMember(obj, name);
            return val as string ?? "";
        }

        internal static bool GetBool(object obj, string name, bool fallback = false)
        {
            object val;
            if (TryGetMember(obj, name, out val) && val is bool) return (bool)val;
            return fallback;
        }

        internal static object GetGameObject(object obj)
        {
            if (obj == null) return null;
            if (obj.GetType().GetMethod("SetActive", InstanceFlags, null, new[] { typeof(bool) }, null) != null)
                return obj;
            return GetMember(obj, "gameObject");
        }

        internal static string HierarchyPath(object gameObject)
        {
            if (gameObject == null) return "";
            var path = GetString(gameObject, "name");
            var transform = GetMember(gameObject, "transform");
            int guard = 0;
            while (transform != null && ++guard < 64)
            {
                var parent = GetMember(transform, "parent");
                if (parent == null) break;
                var parentName = GetString(parent, "name");
                if (!String.IsNullOrEmpty(parentName)) path = parentName + "/" + path;
                transform = parent;
            }
            return path;
        }

        internal static string ParentName(object gameObject)
        {
            if (gameObject == null) return "";
            var transform = GetMember(gameObject, "transform");
            var parent = transform == null ? null : GetMember(transform, "parent");
            return parent == null ? "" : GetString(parent, "name");
        }

        internal static string ScenePath(object gameObject)
        {
            if (gameObject == null) return "";
            var scene = GetMember(gameObject, "scene");
            if (scene == null) return "";
            var path = GetString(scene, "path");
            return !String.IsNullOrEmpty(path) ? path : GetString(scene, "name");
        }

        internal static List<object> ReadMaterialList(object component, bool isRenderer, out object rawCollection)
        {
            rawCollection = null;
            var list = new List<object>();
            if (component == null) return list;
            if (isRenderer)
            {
                rawCollection = GetMember(component, "sharedMaterials") ?? GetMember(component, "materials");
                if (rawCollection == null) return list;
                var enumerable = rawCollection as IEnumerable;
                if (enumerable != null)
                {
                    foreach (var item in enumerable) list.Add(item);
                    return list;
                }
                int count = CollectionCount(rawCollection);
                for (int i = 0; i < count; ++i) list.Add(GetIndexed(rawCollection, i));
                return list;
            }
            var single = GetMember(component, "material");
            if (single != null) list.Add(single);
            return list;
        }

        internal static int CollectionCount(object collection)
        {
            if (collection == null) return 0;
            var arr = collection as Array;
            if (arr != null) return arr.Length;
            var icoll = collection as ICollection;
            if (icoll != null) return icoll.Count;
            var prop = collection.GetType().GetProperty("Length", InstanceFlags) ?? collection.GetType().GetProperty("Count", InstanceFlags);
            return prop == null ? 0 : Convert.ToInt32(prop.GetValue(collection, null), CultureInfo.InvariantCulture);
        }

        internal static object GetIndexed(object collection, int index)
        {
            var arr = collection as Array;
            if (arr != null) return arr.GetValue(index);
            var list = collection as IList;
            if (list != null) return list[index];
            var getter = collection.GetType().GetMethod("get_Item", InstanceFlags, null, new[] { typeof(int) }, null);
            return getter == null ? null : getter.Invoke(collection, new object[] { index });
        }

        internal static bool SetIndexed(object collection, int index, object value)
        {
            var arr = collection as Array;
            if (arr != null) { arr.SetValue(value, index); return true; }
            var list = collection as IList;
            if (list != null) { list[index] = value; return true; }
            MethodInfo setter = null;
            foreach (var m in collection.GetType().GetMethods(InstanceFlags))
            {
                if (m.Name != "set_Item") continue;
                var p = m.GetParameters();
                if (p.Length == 2 && p[0].ParameterType == typeof(int)) { setter = m; break; }
            }
            if (setter == null) return false;
            setter.Invoke(collection, new[] { (object)index, value });
            return true;
        }

        internal static bool HasProperty(object material, string propName)
        {
            if (material == null || String.IsNullOrEmpty(propName)) return false;
            var m = material.GetType().GetMethod("HasProperty", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null) return false;
            return (bool)m.Invoke(material, new object[] { propName });
        }

        internal static float GetFloat(object material, string propName)
        {
            var m = material.GetType().GetMethod("GetFloat", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null) throw new InvalidOperationException("material-getfloat-unavailable");
            return Convert.ToSingle(m.Invoke(material, new object[] { propName }), CultureInfo.InvariantCulture);
        }

        internal static void SetFloat(object material, string propName, float value)
        {
            var m = material.GetType().GetMethod("SetFloat", InstanceFlags, null, new[] { typeof(string), typeof(float) }, null);
            if (m == null) throw new InvalidOperationException("material-setfloat-unavailable");
            m.Invoke(material, new object[] { propName, value });
        }

        internal static bool IsKeywordEnabled(object material, string keyword)
        {
            var m = material.GetType().GetMethod("IsKeywordEnabled", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m != null) return (bool)m.Invoke(material, new object[] { keyword });
            var kws = GetKeywords(material);
            for (int i = 0; i < kws.Count; ++i)
                if (StringComparer.Ordinal.Equals(kws[i], keyword)) return true;
            return false;
        }

        internal static void DisableKeyword(object material, string keyword)
        {
            var m = material.GetType().GetMethod("DisableKeyword", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null) throw new InvalidOperationException("material-disablekeyword-unavailable");
            m.Invoke(material, new object[] { keyword });
        }

        internal static void EnableKeyword(object material, string keyword)
        {
            var m = material.GetType().GetMethod("EnableKeyword", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null) throw new InvalidOperationException("material-enablekeyword-unavailable");
            m.Invoke(material, new object[] { keyword });
        }

        internal static List<string> GetKeywords(object material)
        {
            var result = new List<string>();
            if (material == null) return result;
            var raw = GetMember(material, "shaderKeywords");
            if (raw == null) return result;
            var enumerable = raw as IEnumerable;
            if (enumerable != null)
            {
                foreach (var item in enumerable)
                {
                    var s = item as string;
                    if (!String.IsNullOrEmpty(s)) result.Add(s);
                }
                return result;
            }
            int count = CollectionCount(raw);
            for (int i = 0; i < count; ++i)
            {
                var s = GetIndexed(raw, i) as string;
                if (!String.IsNullOrEmpty(s)) result.Add(s);
            }
            return result;
        }

        internal static bool IsGameBehaviourType(Type type)
        {
            if (type == null) return false;
            var full = type.FullName ?? "";
            if (full.Length == 0) return false;
            return !(full.StartsWith("System.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppSystem.", StringComparison.Ordinal)
                || full.StartsWith("UnityEngine.", StringComparison.Ordinal)
                || full.StartsWith("Unity.", StringComparison.Ordinal)
                || full.StartsWith("TMPro.", StringComparison.Ordinal)
                || full.StartsWith("BepInEx.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppInterop.", StringComparison.Ordinal)
                || full.StartsWith("UnityTools.", StringComparison.Ordinal)
                || full.StartsWith("SimpleJSON.", StringComparison.Ordinal));
        }
    }

    // 多信号一步式去马赛克诊断（POST /mosaic/inspect，4 ms 帧预算协作让出）
    public static class MosaicInspector
    {
        private sealed class ScoredRow
        {
            public int Score;
            public JSONObject Row;
        }

        public static IEnumerable<JSONNode> InspectFrames(JSONNode args, MosaicHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            var query = args == null ? "" : (args["query"].Value ?? "").Trim();
            var includeAll = args != null && args["includeAll"].AsBool;
            var limit = args != null && args["limit"].AsInt > 0 ? Math.Min(args["limit"].AsInt, 200) : 50;

            var rendererRows = new List<ScoredRow>();
            var weakRendererRows = new List<ScoredRow>();
            var cameraRows = new List<ScoredRow>();
            var switchRows = new List<ScoredRow>();
            var unsupported = new JSONArray();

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
                        var comp = host.Project(raw);
                        if (!host.IsAlive(comp)) continue;
                        ++rendererCount;
                        var typeName = comp.GetType().FullName ?? "";
                        if (!hasCubism && typeName.IndexOf("Cubism", StringComparison.OrdinalIgnoreCase) >= 0) hasCubism = true;
                        InspectRenderable(comp, true, query, host, rendererRows, weakRendererRows);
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
                        var comp = host.Project(raw);
                        if (!host.IsAlive(comp)) continue;
                        ++graphicCount;
                        InspectRenderable(comp, false, query, host, rendererRows, weakRendererRows);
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
                        var cam = host.Project(rawCam);
                        if (!host.IsAlive(cam)) continue;
                        ++cameraCount;
                        foreach (var rawEff in EnumerateCameraEffects(cam, host))
                        {
                            var eff = host.Project(rawEff);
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
                        var mb = host.Project(rawMb);
                        if (!host.IsAlive(mb)) continue;
                        ++behaviourCount;
                        var type = mb.GetType();
                        var fullName = type.FullName ?? "";
                        if (!hasCubism && fullName.IndexOf("Cubism", StringComparison.OrdinalIgnoreCase) >= 0) hasCubism = true;
                        if (!MosaicReflect.IsGameBehaviourType(type)) continue;
                        InspectSwitchBehaviour(mb, type, query, host, switchRows);
                    }
                    catch (Exception error)
                    {
                        unsupported.Add(new JSONObject { ["stage"] = "switch", ["reason"] = (error.InnerException ?? error).Message });
                    }
                }
            }

            // If no strong/medium renderer hits, surface weak heuristic hits automatically
            if (includeAll || rendererRows.Count == 0)
                rendererRows.AddRange(weakRendererRows);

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
            result["renderers"] = SortAndCap(rendererRows, limit);
            result["totalRenderers"] = rendererRows.Count;
            result["cameraEffects"] = SortAndCap(cameraRows, limit);
            result["switches"] = SortAndCap(switchRows, limit);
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

        private static JSONObject BuildEikanyaStatus()
        {
            var status = new JSONObject();
            status["available"] = DemosaicBridge.ActionsAvailable;
            if (DemosaicBridge.ActionsAvailable)
            {
                try
                {
                    var snap = DemosaicBridge.Action(new JSONObject { ["action"] = "status" });
                    var running = snap != null && snap["error"].Value != "eikanya-not-running" && snap["error"].Value != "eikanya-not-loaded";
                    status["running"] = running;
                    if (running)
                    {
                        if (snap["processed"] != null) status["processed"] = snap["processed"];
                        if (snap["scanning"] != null) status["scanning"] = snap["scanning"];
                    }
                }
                catch { status["running"] = false; }
            }
            else
            {
                status["running"] = false;
            }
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
            if (getComps == null) yield break;
            var raw = getComps.Invoke(go, null) as IEnumerable;
            if (raw == null) yield break;
            foreach (var item in raw) yield return item;
        }

        private static void InspectRenderable(object comp, bool isRenderer, string query, MosaicHost host,
            List<ScoredRow> hits, List<ScoredRow> weakHits)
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
            var materials = MosaicReflect.ReadMaterialList(comp, isRenderer, out rawMats);
            for (int i = 0; i < materials.Count; ++i)
            {
                var mat = materials[i];
                if (mat == null || !host.IsAlive(mat)) continue;
                var matName = MosaicReflect.GetString(mat, "name");
                var shader = MosaicReflect.GetMember(mat, "shader");
                var shaderAlive = shader != null && host.IsAlive(shader);
                var shaderName = shaderAlive ? MosaicReflect.GetString(shader, "name") : "";

                int matScore = ScoreWithQuery(matName, query);
                int shaderScore = ScoreWithQuery(shaderName, query);

                var matchedProps = FindMatchedShaderProperties(mat, shaderAlive ? shader : null);
                var matchedKws = FindMatchedKeywords(mat);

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

            var entry = new ScoredRow { Score = row["score"].AsInt, Row = row };
            if (bestScore >= 2) hits.Add(entry);
            else weakHits.Add(entry);
        }

        private static JSONArray FindMatchedShaderProperties(object mat, object shader)
        {
            var props = new JSONArray();
            var seen = new HashSet<string>(StringComparer.Ordinal);
            bool usedShaderApi = false;

            if (shader != null)
            {
                var getCount = shader.GetType().GetMethod("GetPropertyCount", MosaicReflect.InstanceFlags, null, Type.EmptyTypes, null);
                var getName = shader.GetType().GetMethod("GetPropertyName", MosaicReflect.InstanceFlags, null, new[] { typeof(int) }, null);
                var getType = shader.GetType().GetMethod("GetPropertyType", MosaicReflect.InstanceFlags, null, new[] { typeof(int) }, null);
                if (getCount != null && getName != null)
                {
                    try
                    {
                        int count = Convert.ToInt32(getCount.Invoke(shader, null), CultureInfo.InvariantCulture);
                        usedShaderApi = count > 0;
                        for (int i = 0; i < count; ++i)
                        {
                            var propName = getName.Invoke(shader, new object[] { i }) as string;
                            if (!MosaicNames.MatchesShaderProperty(propName) || !seen.Add(propName)) continue;
                            var propType = getType == null ? "Float" : Convert.ToString(getType.Invoke(shader, new object[] { i }), CultureInfo.InvariantCulture);
                            if (propType != null && (propType.IndexOf("Texture", StringComparison.OrdinalIgnoreCase) >= 0
                                || propType.IndexOf("Color", StringComparison.OrdinalIgnoreCase) >= 0
                                || propType.IndexOf("Vector", StringComparison.OrdinalIgnoreCase) >= 0))
                                continue;
                            TryAddFloatProp(mat, propName, propType ?? "Float", props);
                        }
                    }
                    catch { usedShaderApi = false; }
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

        private static JSONArray FindMatchedKeywords(object mat)
        {
            var matched = new JSONArray();
            try
            {
                var kws = MosaicReflect.GetKeywords(mat);
                for (int i = 0; i < kws.Count; ++i)
                    if (MosaicNames.MatchesShaderKeyword(kws[i])) matched.Add(kws[i]);
            }
            catch { }
            return matched;
        }

        private static void InspectCameraEffect(object effect, string query, MosaicHost host, List<ScoredRow> cameraRows)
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
            cameraRows.Add(new ScoredRow { Score = score, Row = row });
        }

        private static void InspectSwitchBehaviour(object mb, Type type, string query, MosaicHost host, List<ScoredRow> switchRows)
        {
            int typeScore = ScoreWithQuery(type.Name, query);
            var members = TypeSearch.CollectHierarchyMembers(type, false);
            var go = MosaicReflect.GetGameObject(mb);

            for (int i = 0; i < members.Count; ++i)
            {
                var member = members[i];
                if (host.IsField != null && !host.IsField(member)) continue;
                var field = member as FieldInfo;
                var prop = member as PropertyInfo;
                if (field == null && prop == null) continue;
                if (field != null && field.IsStatic) continue;
                if (prop != null && (prop.GetGetMethod(true) == null || prop.GetGetMethod(true).IsStatic)) continue;

                var memberType = field != null ? field.FieldType : prop.PropertyType;
                if (!IsSwitchValueType(memberType)) continue;

                var name = member.Name ?? "";
                if (name == "enabled" || (member.DeclaringType != null && !MosaicReflect.IsGameBehaviourType(member.DeclaringType))) continue;
                bool memberMatch = MosaicNames.MatchesSwitchMember(name)
                    || (!String.IsNullOrEmpty(query) && name.IndexOf(query, StringComparison.OrdinalIgnoreCase) >= 0);
                if (!memberMatch && !(typeScore >= 2 && memberType == typeof(bool))) continue;

                object val;
                try { val = field != null ? field.GetValue(mb) : prop.GetValue(mb, null); }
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
                switchRows.Add(new ScoredRow { Score = score, Row = row });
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

        private static JSONArray SortAndCap(List<ScoredRow> list, int limit)
        {
            list.Sort((a, b) => b.Score.CompareTo(a.Score));
            var arr = new JSONArray();
            for (int i = 0; i < list.Count && i < limit; ++i) arr.Add(list[i].Row);
            return arr;
        }
    }

    // 实时去马赛克批量执行器（7 种模式 + 读回校验 + 会话级 Undo 栈）
    public static class LiveDemosaic
    {
        private sealed class UndoEntry
        {
            public string Mode;
            public string ObjectId;
            public object Target;
            public Action<MosaicHost> Undo;
            public Func<MosaicHost, bool> VerifyUndo;
        }

        private sealed class UndoBatch
        {
            public string BatchId;
            public readonly List<UndoEntry> Entries = new List<UndoEntry>();
        }

        private static readonly object Gate = new object();
        private static readonly List<UndoBatch> UndoStack = new List<UndoBatch>();
        private static int _batchSeq;

        public static int UndoStackDepth
        {
            get { lock (Gate) return UndoStack.Count; }
        }

        public static void ClearUndoHistory()
        {
            lock (Gate) UndoStack.Clear();
        }

        public static JSONNode Apply(JSONNode args, MosaicHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            var actions = args == null ? null : args["actions"].AsArray;
            if (actions == null || actions.Count == 0)
                return new JSONObject { ["state"] = "not-executed", ["error"] = "actions-required", ["applied"] = 0, ["verified"] = 0, ["failed"] = 0 };

            int seq;
            lock (Gate) seq = ++_batchSeq;
            var batch = new UndoBatch { BatchId = "batch-" + seq };
            var results = new JSONArray();
            int applied = 0, verified = 0, failed = 0;

            for (int i = 0; i < actions.Count; ++i)
            {
                var action = actions[i];
                var mode = (action["mode"].Value ?? "").Trim();
                var objectId = action["objectId"].Value ?? "";
                var row = new JSONObject { ["index"] = i, ["mode"] = mode, ["objectId"] = objectId };

                try
                {
                    var target = host.Resolve == null ? null : host.Resolve(objectId);
                    if (target == null || !host.IsAlive(target))
                    {
                        row["state"] = "not-executed";
                        row["error"] = "stale-reference";
                        ++failed;
                        results.Add(row);
                        continue;
                    }
                    target = host.Project(target);

                    UndoEntry undo;
                    bool ok = ExecuteOne(mode, target, objectId, action, host, row, out undo);
                    ++applied;
                    if (ok) { row["state"] = "verified"; ++verified; }
                    else { row["state"] = "executed-unverified"; }
                    if (undo != null) batch.Entries.Add(undo);
                }
                catch (Exception error)
                {
                    row["state"] = "not-executed";
                    row["error"] = (error.InnerException ?? error).Message;
                    ++failed;
                }
                results.Add(row);
            }

            int depth;
            lock (Gate)
            {
                if (batch.Entries.Count > 0) UndoStack.Add(batch);
                depth = UndoStack.Count;
            }

            string overall;
            if (applied == 0) overall = "not-executed";
            else if (failed == 0 && verified == applied) overall = "verified";
            else if (verified > 0) overall = "partial";
            else overall = "executed-unverified";

            return new JSONObject
            {
                ["batchId"] = batch.Entries.Count > 0 ? batch.BatchId : "",
                ["state"] = overall,
                ["applied"] = applied,
                ["verified"] = verified,
                ["failed"] = failed,
                ["results"] = results,
                ["undoStackDepth"] = depth
            };
        }

        public static JSONNode RevertRequest(JSONNode args, MosaicHost host)
        {
            if (args != null && args["all"].AsBool) return RevertAll(host);
            var batchId = args == null ? null : args["batchId"].Value;
            return Revert(batchId, host);
        }

        public static JSONNode Revert(string batchId, MosaicHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            UndoBatch batch = null;
            lock (Gate)
            {
                if (UndoStack.Count == 0)
                    return new JSONObject { ["state"] = "not-executed", ["error"] = "nothing-to-revert", ["reverted"] = 0, ["undoStackDepth"] = 0 };
                if (String.IsNullOrEmpty(batchId))
                {
                    batch = UndoStack[UndoStack.Count - 1];
                    UndoStack.RemoveAt(UndoStack.Count - 1);
                }
                else
                {
                    for (int i = UndoStack.Count - 1; i >= 0; --i)
                    {
                        if (UndoStack[i].BatchId == batchId)
                        {
                            batch = UndoStack[i];
                            UndoStack.RemoveAt(i);
                            break;
                        }
                    }
                    if (batch == null)
                        return new JSONObject { ["state"] = "not-executed", ["error"] = "batch-not-found", ["reverted"] = 0, ["undoStackDepth"] = UndoStack.Count };
                }
            }
            return RunRevertBatches(new List<UndoBatch> { batch }, host);
        }

        public static JSONNode RevertAll(MosaicHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            List<UndoBatch> batches;
            lock (Gate)
            {
                if (UndoStack.Count == 0)
                    return new JSONObject { ["state"] = "not-executed", ["error"] = "nothing-to-revert", ["reverted"] = 0, ["undoStackDepth"] = 0 };
                batches = new List<UndoBatch>(UndoStack);
                UndoStack.Clear();
            }
            batches.Reverse();
            return RunRevertBatches(batches, host);
        }

        private static JSONNode RunRevertBatches(List<UndoBatch> batches, MosaicHost host)
        {
            var revertedBatches = new JSONArray();
            var results = new JSONArray();
            int reverted = 0, failed = 0;

            for (int b = 0; b < batches.Count; ++b)
            {
                var batch = batches[b];
                revertedBatches.Add(batch.BatchId);
                for (int i = batch.Entries.Count - 1; i >= 0; --i)
                {
                    var entry = batch.Entries[i];
                    var row = new JSONObject { ["batchId"] = batch.BatchId, ["mode"] = entry.Mode, ["objectId"] = entry.ObjectId };
                    try
                    {
                        if (!host.IsAlive(entry.Target))
                        {
                            row["state"] = "stale";
                            row["error"] = "target-destroyed";
                            ++failed;
                        }
                        else
                        {
                            entry.Undo(host);
                            bool ok = entry.VerifyUndo == null || entry.VerifyUndo(host);
                            row["state"] = ok ? "verified" : "executed-unverified";
                            ++reverted;
                        }
                    }
                    catch (Exception error)
                    {
                        row["state"] = "failed";
                        row["error"] = (error.InnerException ?? error).Message;
                        ++failed;
                    }
                    results.Add(row);
                }
            }

            return new JSONObject
            {
                ["state"] = "completed",
                ["revertedBatches"] = revertedBatches,
                ["reverted"] = reverted,
                ["failed"] = failed,
                ["results"] = results,
                ["undoStackDepth"] = UndoStackDepth
            };
        }

        private static bool ExecuteOne(string mode, object target, string objectId, JSONNode action, MosaicHost host,
            JSONObject row, out UndoEntry undo)
        {
            undo = null;
            if (mode == "disable-renderer" || mode == "disable-camera-effect")
            {
                object beforeObj;
                if (!MosaicReflect.TryGetMember(target, "enabled", out beforeObj) || !(beforeObj is bool))
                    throw new InvalidOperationException("enabled-member-missing");
                bool before = (bool)beforeObj;
                if (!MosaicReflect.SetMember(target, "enabled", false))
                    throw new InvalidOperationException("enabled-not-writable");
                bool after = MosaicReflect.GetBool(target, "enabled", true);
                row["before"] = before ? "True" : "False";
                row["after"] = after ? "True" : "False";
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = target,
                    Undo = h => MosaicReflect.SetMember(target, "enabled", before),
                    VerifyUndo = h => MosaicReflect.GetBool(target, "enabled", !before) == before
                };
                return !after;
            }

            if (mode == "disable-object")
            {
                var go = MosaicReflect.GetGameObject(target);
                if (go == null || !host.IsAlive(go)) throw new InvalidOperationException("gameobject-missing");
                var setActive = go.GetType().GetMethod("SetActive", MosaicReflect.InstanceFlags, null, new[] { typeof(bool) }, null);
                if (setActive == null) throw new InvalidOperationException("setactive-missing");
                bool before = MosaicReflect.GetBool(go, "activeSelf", true);
                setActive.Invoke(go, new object[] { false });
                bool after = MosaicReflect.GetBool(go, "activeSelf", true);
                row["before"] = before ? "True" : "False";
                row["after"] = after ? "True" : "False";
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = go,
                    Undo = h => setActive.Invoke(go, new object[] { before }),
                    VerifyUndo = h => MosaicReflect.GetBool(go, "activeSelf", !before) == before
                };
                return !after;
            }

            if (mode == "transparent-slot")
            {
                int slot = action["materialIndex"] != null ? action["materialIndex"].AsInt
                    : (action["slot"] != null ? action["slot"].AsInt : 0);
                object rawMats;
                bool hasShared = MosaicReflect.TryGetMember(target, "sharedMaterials", out rawMats);
                if (hasShared && rawMats != null)
                {
                    int count = MosaicReflect.CollectionCount(rawMats);
                    if (slot < 0 || slot >= count) throw new InvalidOperationException("material-index-out-of-range");
                    var prevMat = MosaicReflect.GetIndexed(rawMats, slot);
                    var prevAlive = prevMat != null && host.IsAlive(prevMat);
                    var beforeName = prevAlive ? MosaicReflect.GetString(prevMat, "name") : "";
                    var transMat = host.CreateTransparentMaterial == null ? null : host.CreateTransparentMaterial(prevAlive ? prevMat : null);
                    if (transMat == null || !host.IsAlive(transMat)) throw new InvalidOperationException("transparent-material-unavailable");

                    WriteMaterialSlot(target, rawMats, slot, transMat);

                    object afterRaw;
                    MosaicReflect.TryGetMember(target, "sharedMaterials", out afterRaw);
                    var afterMat = afterRaw == null ? null : MosaicReflect.GetIndexed(afterRaw, slot);
                    var afterAlive = afterMat != null && host.IsAlive(afterMat);
                    row["materialIndex"] = slot;
                    row["before"] = beforeName;
                    row["after"] = afterAlive ? MosaicReflect.GetString(afterMat, "name") : "";
                    undo = new UndoEntry
                    {
                        Mode = mode, ObjectId = objectId, Target = target,
                        Undo = h => {
                            object cur;
                            if (MosaicReflect.TryGetMember(target, "sharedMaterials", out cur) && cur != null
                                && slot < MosaicReflect.CollectionCount(cur))
                                WriteMaterialSlot(target, cur, slot, prevMat);
                        },
                        VerifyUndo = h => {
                            object cur;
                            if (!MosaicReflect.TryGetMember(target, "sharedMaterials", out cur) || cur == null || slot >= MosaicReflect.CollectionCount(cur)) return false;
                            return h.SameObject(MosaicReflect.GetIndexed(cur, slot), prevMat);
                        }
                    };
                    return afterAlive && host.SameObject(afterMat, transMat);
                }
                else
                {
                    var prevMat = MosaicReflect.GetMember(target, "material");
                    var prevAlive = prevMat != null && host.IsAlive(prevMat);
                    var beforeName = prevAlive ? MosaicReflect.GetString(prevMat, "name") : "";
                    var transMat = host.CreateTransparentMaterial == null ? null : host.CreateTransparentMaterial(prevAlive ? prevMat : null);
                    if (transMat == null || !host.IsAlive(transMat)) throw new InvalidOperationException("transparent-material-unavailable");
                    if (!MosaicReflect.SetMember(target, "material", transMat))
                        throw new InvalidOperationException("material-not-writable");
                    var afterMat = MosaicReflect.GetMember(target, "material");
                    var afterAlive = afterMat != null && host.IsAlive(afterMat);
                    row["before"] = beforeName;
                    row["after"] = afterAlive ? MosaicReflect.GetString(afterMat, "name") : "";
                    undo = new UndoEntry
                    {
                        Mode = mode, ObjectId = objectId, Target = target,
                        Undo = h => MosaicReflect.SetMember(target, "material", prevMat),
                        VerifyUndo = h => h.SameObject(MosaicReflect.GetMember(target, "material"), prevMat)
                    };
                    return afterAlive && host.SameObject(afterMat, transMat);
                }
            }

            if (mode == "zero-shader-prop")
            {
                var propName = (action["property"].Value ?? "").Trim();
                if (propName.Length == 0) throw new InvalidOperationException("property-required");
                float targetVal = action["value"] != null && !action["value"].IsNull ? action["value"].AsFloat : 0f;
                var mat = ResolveMaterial(target, action, propName, null, host);
                if (mat == null) throw new InvalidOperationException("material-not-found");
                if (!MosaicReflect.HasProperty(mat, propName)) throw new InvalidOperationException("shader-property-not-found");
                float before = MosaicReflect.GetFloat(mat, propName);
                MosaicReflect.SetFloat(mat, propName, targetVal);
                float after = MosaicReflect.GetFloat(mat, propName);
                row["property"] = propName;
                row["before"] = before.ToString(CultureInfo.InvariantCulture);
                row["after"] = after.ToString(CultureInfo.InvariantCulture);
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = mat,
                    Undo = h => MosaicReflect.SetFloat(mat, propName, before),
                    VerifyUndo = h => Math.Abs(MosaicReflect.GetFloat(mat, propName) - before) < 1e-4f
                };
                return Math.Abs(after - targetVal) < 1e-4f;
            }

            if (mode == "disable-keyword")
            {
                var keyword = (action["keyword"].Value ?? "").Trim();
                if (keyword.Length == 0) throw new InvalidOperationException("keyword-required");
                var mat = ResolveMaterial(target, action, null, keyword, host);
                if (mat == null) throw new InvalidOperationException("material-not-found");
                bool before = MosaicReflect.IsKeywordEnabled(mat, keyword);
                MosaicReflect.DisableKeyword(mat, keyword);
                bool after = MosaicReflect.IsKeywordEnabled(mat, keyword);
                row["keyword"] = keyword;
                row["before"] = before ? "True" : "False";
                row["after"] = after ? "True" : "False";
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = mat,
                    Undo = h => { if (before) MosaicReflect.EnableKeyword(mat, keyword); else MosaicReflect.DisableKeyword(mat, keyword); },
                    VerifyUndo = h => MosaicReflect.IsKeywordEnabled(mat, keyword) == before
                };
                return !after;
            }

            if (mode == "set-switch")
            {
                var memberName = (action["member"].Value ?? "").Trim();
                if (memberName.Length == 0) throw new InvalidOperationException("member-required");
                MemberInfo member = FindHierarchyMember(target.GetType(), memberName);
                if (member == null) throw new InvalidOperationException("member-not-found");
                var field = member as FieldInfo;
                var prop = member as PropertyInfo;
                if (field != null && (field.IsInitOnly || field.IsLiteral)) throw new InvalidOperationException("readonly-member");
                if (prop != null && !prop.CanWrite) throw new InvalidOperationException("readonly-member");

                var declaredType = field != null ? field.FieldType : prop.PropertyType;
                object before = field != null ? field.GetValue(target) : prop.GetValue(target, null);
                object desired = ConvertSwitchValue(action["value"], declaredType);

                if (field != null) field.SetValue(target, desired);
                else prop.SetValue(target, desired, null);

                object after = field != null ? field.GetValue(target) : prop.GetValue(target, null);
                row["member"] = memberName;
                row["before"] = before == null ? "null" : Convert.ToString(before, CultureInfo.InvariantCulture);
                row["after"] = after == null ? "null" : Convert.ToString(after, CultureInfo.InvariantCulture);
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = target,
                    Undo = h => { if (field != null) field.SetValue(target, before); else prop.SetValue(target, before, null); },
                    VerifyUndo = h => ValuesEqual(field != null ? field.GetValue(target) : prop.GetValue(target, null), before)
                };
                return ValuesEqual(after, desired);
            }

            throw new InvalidOperationException("unknown-demosaic-mode:" + mode);
        }

        private static void WriteMaterialSlot(object renderer, object rawMats, int slot, object newMat)
        {
            var arr = rawMats as Array;
            if (arr != null)
            {
                var copy = (Array)arr.Clone();
                copy.SetValue(newMat, slot);
                if (!MosaicReflect.SetMember(renderer, "sharedMaterials", copy))
                    throw new InvalidOperationException("shared-materials-not-writable");
            }
            else
            {
                if (!MosaicReflect.SetIndexed(rawMats, slot, newMat))
                    throw new InvalidOperationException("material-slot-not-writable");
                if (!MosaicReflect.SetMember(renderer, "sharedMaterials", rawMats))
                    throw new InvalidOperationException("shared-materials-not-writable");
            }
        }

        private static object ResolveMaterial(object target, JSONNode action, string requiredProp, string preferredKeyword, MosaicHost host)
        {
            if (target == null || !host.IsAlive(target)) return null;
            // Direct Material target
            if (target.GetType().GetMethod("HasProperty", MosaicReflect.InstanceFlags, null, new[] { typeof(string) }, null) != null
                || target.GetType().GetMethod("DisableKeyword", MosaicReflect.InstanceFlags, null, new[] { typeof(string) }, null) != null)
                return target;

            object rawMats;
            bool hasShared = MosaicReflect.TryGetMember(target, "sharedMaterials", out rawMats);
            var mats = MosaicReflect.ReadMaterialList(target, hasShared, out rawMats);
            if (mats.Count == 0) return null;

            bool explicitIdx = action["materialIndex"] != null || action["slot"] != null;
            if (explicitIdx)
            {
                int idx = action["materialIndex"] != null ? action["materialIndex"].AsInt : action["slot"].AsInt;
                return idx >= 0 && idx < mats.Count && mats[idx] != null && host.IsAlive(mats[idx]) ? mats[idx] : null;
            }
            if (!String.IsNullOrEmpty(requiredProp))
            {
                for (int i = 0; i < mats.Count; ++i)
                    if (mats[i] != null && host.IsAlive(mats[i]) && MosaicReflect.HasProperty(mats[i], requiredProp)) return mats[i];
            }
            if (!String.IsNullOrEmpty(preferredKeyword))
            {
                for (int i = 0; i < mats.Count; ++i)
                    if (mats[i] != null && host.IsAlive(mats[i]) && MosaicReflect.IsKeywordEnabled(mats[i], preferredKeyword)) return mats[i];
            }
            for (int i = 0; i < mats.Count; ++i)
                if (mats[i] != null && host.IsAlive(mats[i])) return mats[i];
            return null;
        }

        private static MemberInfo FindHierarchyMember(Type type, string name)
        {
            var members = TypeSearch.CollectHierarchyMembers(type, false);
            for (int i = 0; i < members.Count; ++i)
            {
                var m = members[i];
                if ((m is FieldInfo || (m is PropertyInfo && ((PropertyInfo)m).GetIndexParameters().Length == 0))
                    && StringComparer.Ordinal.Equals(m.Name, name))
                    return m;
            }
            return null;
        }

        private static object ConvertSwitchValue(JSONNode node, Type targetType)
        {
            var actual = Nullable.GetUnderlyingType(targetType) ?? targetType;
            if (node == null || node.IsNull)
            {
                if (actual == typeof(bool)) return false;
                if (actual.IsPrimitive) return Convert.ChangeType(0, actual, CultureInfo.InvariantCulture);
                return null;
            }
            string text = node.IsObject && node["text"] != null ? node["text"].Value : node.Value;
            if (actual == typeof(bool))
            {
                if (node.IsBoolean) return node.AsBool;
                if (text == "0") return false;
                if (text == "1") return true;
                return Boolean.Parse(text);
            }
            if (actual.IsEnum) return Enum.Parse(actual, text, true);
            if (actual == typeof(string)) return text;
            return Convert.ChangeType(text, actual, CultureInfo.InvariantCulture);
        }

        private static bool ValuesEqual(object a, object b)
        {
            if (a == null || b == null) return a == b;
            if (a is float && b is float) return Math.Abs((float)a - (float)b) < 1e-4f;
            if (a is double && b is double) return Math.Abs((double)a - (double)b) < 1e-6;
            return Equals(a, b);
        }
    }
}
