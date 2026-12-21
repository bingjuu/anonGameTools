using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    // Mono 运行时宿主构建器、场景/对象图扫描与 UI 文本适配器（零 UnityEngine.* 编译期引用，统一经 UnityHostReflect / UnityCoreReflect 调度）。
    internal static class MonoBridgeHosts
    {
        internal static bool IsAlive(object value)
        {
            return UnityHostReflect.IsUnityAlive(value);
        }

        internal static string SafeNameOf(object value)
        {
            if (value == null) return null;
            try
            {
                if (UnityHostReflect.IsUnityObject(value))
                    return UnityHostReflect.GetObjectName(value);
                var t = value as Type;
                return t != null ? t.Name : null;
            }
            catch { return null; }
        }

        internal static IEnumerable<object> ValueRoots()
        {
            foreach (var item in FindLoadedComponents(UnityHostReflect.MonoBehaviourType))
                yield return item;
            foreach (var item in FindLoadedScriptableObjects())
                yield return item;
            foreach (var type in ValueSearch.StaticRoots()) yield return type;
        }

        internal static IEnumerable<JSONNode> MosaicFrames(ObjectAccess objectAccess)
        {
            var candidates = new JSONArray();
            var unsupported = new JSONArray();
            var graphic = Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI");
            var items = new List<object>(RuntimeIndex.Shared.Renderers());
            if (graphic != null)
            {
                foreach (var obj in RuntimeIndex.Shared.ByType(graphic))
                {
                    if (UnityHostReflect.IsUnityObject(obj)) items.Add(obj);
                }
            }
            items.AddRange(RuntimeIndex.Shared.Cameras());
            const BindingFlags gFlags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            MethodInfo graphicSharedGetter = null;
            FieldInfo graphicMaterialField = null;
            if (graphic != null)
            {
                var sharedProp = graphic.GetProperty("sharedMaterial", gFlags);
                graphicSharedGetter = sharedProp != null ? sharedProp.GetGetMethod(true) : null;
                if (graphicSharedGetter != null && !UnsafeInteropGuard.IsSafe(graphicSharedGetter)) graphicSharedGetter = null;
                graphicMaterialField = graphic.GetField("m_Material", gFlags);
            }
            var clock = Stopwatch.StartNew();
            for (var i = 0; i < items.Count; ++i)
            {
                if (clock.ElapsedMilliseconds >= 4) { yield return MosaicResult(candidates, unsupported); clock.Reset(); clock.Start(); }
                try { ScanMosaic(objectAccess, items[i], graphicSharedGetter, graphicMaterialField, candidates); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = items[i] == null ? "" : items[i].GetType().FullName, ["reason"] = error.Message }); }
            }
            yield return MosaicResult(candidates, unsupported);
        }

        private static void ScanMosaic(ObjectAccess objectAccess, object item, MethodInfo graphicSharedGetter, FieldInfo graphicMaterialField, JSONArray candidates)
        {
            if (!UnityHostReflect.IsComponent(item) || !IsAlive(item)) return;
            var go = UnityHostReflect.GetComponentGameObject(item);
            if (!UnityHostReflect.IsGameObjectInLoadedScene(go)) return;
            if (UnityHostReflect.IsCamera(item))
            {
                foreach (var effect in UnityHostReflect.GetGameObjectComponents(go, UnityHostReflect.MonoBehaviourType))
                    if (IsAlive(effect) && MosaicNames.Matches(effect.GetType().Name))
                        candidates.Add(MosaicRow(objectAccess, effect, go, "camera-effect", null, 0));
                return;
            }
            bool isRenderer = UnityHostReflect.IsRenderer(item);
            object[] rawMaterials;
            if (isRenderer)
            {
                rawMaterials = UnityCoreReflect.GetRendererSharedMaterials(item);
            }
            else
            {
                object gMat = null;
                if (graphicSharedGetter != null)
                {
                    try { gMat = graphicSharedGetter.Invoke(item, null); } catch { gMat = null; }
                }
                if (gMat == null && graphicMaterialField != null)
                {
                    try { gMat = graphicMaterialField.GetValue(item); } catch { gMat = null; }
                }
                rawMaterials = new object[] { gMat };
            }
            object first = null, matched = null;
            foreach (var rawMat in rawMaterials)
            {
                if (!UnityHostReflect.IsMaterial(rawMat) || !IsAlive(rawMat)) continue;
                if (first == null) first = rawMat;
                var matName = UnityHostReflect.GetObjectName(rawMat) ?? "";
                var shader = UnityHostReflect.GetMaterialShader(rawMat);
                var shaderName = UnityHostReflect.GetShaderName(shader);
                if (matched == null && (MosaicNames.Matches(matName) || !String.IsNullOrEmpty(shaderName) && MosaicNames.Matches(shaderName)))
                    matched = rawMat;
            }
            var goName = UnityHostReflect.GetObjectName(go) ?? "";
            if (matched == null && !MosaicNames.Matches(goName)) return;
            candidates.Add(MosaicRow(objectAccess, item, go, isRenderer ? "renderer" : "graphic", matched ?? first, rawMaterials.Length));
        }

        private static JSONObject MosaicRow(ObjectAccess objectAccess, object component, object go, string kind, object material, int materialCount)
        {
            var shader = material == null ? null : UnityHostReflect.GetMaterialShader(material);
            var row = new JSONObject();
            row["objectId"] = objectAccess.Register(component);
            row["type"] = component.GetType().AssemblyQualifiedName;
            row["name"] = UnityHostReflect.GetObjectName(go) ?? "";
            row["path"] = UnityHostReflect.GetHierarchyPath(go);
            row["scene"] = UnityHostReflect.GetScenePath(UnityHostReflect.GetGameObjectScene(go));
            row["material"] = material == null ? "" : (UnityHostReflect.GetObjectName(material) ?? "");
            row["shader"] = shader == null ? "" : UnityHostReflect.GetShaderName(shader);
            row["materialCount"] = materialCount;
            row["kind"] = kind;
            return row;
        }

        private static JSONNode MosaicResult(JSONArray candidates, JSONArray unsupported)
        {
            var result = new JSONObject();
            result["candidates"] = candidates;
            result["total"] = candidates.Count;
            result["unsupported"] = unsupported;
            return result;
        }

        internal static MosaicHost BuildMosaicHost(ObjectAccess objectAccess)
        {
            return new MosaicHost
            {
                Runtime = "mono",
                Resolve = id => objectAccess.ResolveForBridge(id),
                Register = obj => objectAccess.Register(obj),
                IsAlive = IsAlive,
                SameObject = (a, b) => ReferenceEquals(a, b),
                FindRenderers = () => FindLoadedComponents(UnityHostReflect.RendererType),
                FindGraphics = FindLoadedGraphics,
                FindCameras = () => FindLoadedComponents(UnityHostReflect.CameraType),
                FindMonoBehaviours = () => FindLoadedComponents(UnityHostReflect.MonoBehaviourType),
                GetCameraEffects = cam => {
                    var list = new List<object>();
                    var go = UnityHostReflect.GetGameObjectOf(cam);
                    if (go != null)
                        foreach (var mb in UnityHostReflect.GetGameObjectComponents(go, UnityHostReflect.MonoBehaviourType))
                            if (IsAlive(mb)) list.Add(mb);
                    return list;
                },
                SceneSummary = UnityHostReflect.BuildSceneSummary,
                CreateTransparentMaterial = UnityHostReflect.GetOrCreateTransparentMaterial
            };
        }

        internal static StatHost BuildStatHost(ObjectAccess objectAccess)
        {
            return new StatHost
            {
                Register = obj => objectAccess.Register(obj),
                RegisterType = type => objectAccess.RegisterType(type),
                IsAlive = IsAlive,
                NameOf = SafeNameOf,
                ObjectIdentity = value => value,
                FindMonoBehaviours = () => FindLoadedComponents(UnityHostReflect.MonoBehaviourType),
                FindScriptableObjects = FindLoadedScriptableObjects,
                FindUiTexts = FindActiveUiTexts
            };
        }

        private static IEnumerable<UiTextEntry> FindActiveUiTexts()
        {
            return UiTextCollector.CollectUiTexts(FindMonoUiObjects, ReadMonoUiMetadata, ReadMonoUiText);
        }

        private static IEnumerable<object> FindMonoUiObjects(Type textType)
        {
            var items = RuntimeIndex.Shared.ByType(textType);
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
                yield return items[i];
        }

        private static bool ReadMonoUiMetadata(object rawItem, out object component, out string objectName, out string parentName, out object parentKey)
        {
            component = null;
            objectName = "";
            parentName = "";
            parentKey = null;
            if (!UnityHostReflect.IsComponent(rawItem) || !IsAlive(rawItem)) return false;
            var go = UnityHostReflect.GetComponentGameObject(rawItem);
            if (!IsAlive(go)) return false;
            if (!UnityHostReflect.IsGameObjectActiveInHierarchy(go) || !UnityHostReflect.IsGameObjectInLoadedScene(go)) return false;
            component = rawItem;
            objectName = UnityHostReflect.GetObjectName(go) ?? "";
            try
            {
                var tr = UnityHostReflect.GetComponentTransform(rawItem);
                var parent = tr != null ? UnityHostReflect.GetTransformParent(tr) : null;
                if (IsAlive(parent))
                {
                    parentName = UnityHostReflect.GetObjectName(parent) ?? "";
                    parentKey = parent;
                }
            }
            catch { }
            return true;
        }

        private static string ReadMonoUiText(object comp, Type textType, string nativeFieldName, PropertyInfo textProp)
        {
            if (comp == null) return null;
            if (!String.IsNullOrEmpty(nativeFieldName))
            {
                var field = comp.GetType().GetField(nativeFieldName, BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
                if (field != null && field.FieldType == typeof(string))
                {
                    try { return field.GetValue(comp) as string; } catch { }
                }
            }
            var getter = textProp != null ? textProp.GetGetMethod(true) : null;
            if (getter == null || !UnsafeInteropGuard.IsSafe(getter)) return null;
            try { return getter.Invoke(comp, null) as string; }
            catch { return null; }
        }

        internal static WorldHost BuildWorldHost(ObjectAccess objectAccess, ValueFreeze valueFreeze, NoclipController noclip, TeleportController teleport)
        {
            return new WorldHost
            {
                Runtime = "mono",
                Resolve = id => objectAccess.ResolveForBridge(id),
                Register = obj => objectAccess.Register(obj),
                RegisterMethod = (objId, method) => objectAccess.RegisterMethodForBridge(objId, method),
                ResolveHookTarget = objectAccess.HookTarget,
                IsAlive = IsAlive,
                SameObject = (a, b) => ReferenceEquals(a, b),
                FindGameObjects = FindLoadedGameObjects,
                FindMonoBehaviours = () => FindLoadedComponents(UnityHostReflect.MonoBehaviourType),
                FindObjectsByTag = tag => {
                    var list = new List<object>();
                    var found = UnityHostReflect.FindGameObjectsWithTag(tag);
                    for (int i = 0; i < found.Length; ++i)
                    {
                        var go = found[i];
                        if (UnityHostReflect.IsGameObjectInLoadedScene(go)) list.Add(go);
                    }
                    return list;
                },
                GetComponents = (goObj, compType, includeChildren) => {
                    var list = new List<object>();
                    if (goObj == null || compType == null || !IsAlive(goObj)) return list;
                    var comps = includeChildren
                        ? UnityHostReflect.GetGameObjectComponentsInChildren(goObj, compType, true)
                        : UnityHostReflect.GetGameObjectComponents(goObj, compType);
                    for (int i = 0; i < comps.Length; ++i)
                        if (IsAlive(comps[i])) list.Add(comps[i]);
                    return list;
                },
                GetAllComponents = goObj => {
                    var list = new List<object>();
                    if (goObj == null || !IsAlive(goObj)) return list;
                    var comps = UnityHostReflect.GetGameObjectComponents(goObj, UnityHostReflect.ComponentType);
                    for (int i = 0; i < comps.Length; ++i)
                        if (IsAlive(comps[i])) list.Add(comps[i]);
                    return list;
                },
                ExecuteWrite = writeArgs => {
                    var readArgs = new JSONObject { ["objectId"] = writeArgs["objectId"] };
                    if (writeArgs["path"] != null) readArgs["path"] = writeArgs["path"];
                    else readArgs["member"] = writeArgs["member"];
                    var readRes = objectAccess.ExecuteNode("read", readArgs);
                    if (readRes["state"].Value == "not-executed" || !String.IsNullOrEmpty(readRes["error"].Value))
                        return readRes;
                    writeArgs["snapshotId"] = readRes["snapshotId"].Value ?? "";
                    return objectAccess.ExecuteNode("write", writeArgs);
                },
                SceneSummary = UnityHostReflect.BuildSceneSummary,
                Freezer = valueFreeze,
                Noclip = noclip,
                Teleport = teleport
            };
        }

        internal static ProgressionHost BuildProgressionHost(ObjectAccess objectAccess, GameEntries entries)
        {
            return new ProgressionHost
            {
                Runtime = "mono",
                Register = obj => objectAccess.Register(obj),
                RegisterType = type => objectAccess.RegisterType(type),
                IsAlive = IsAlive,
                SameObject = (a, b) => ReferenceEquals(a, b),
                NameOf = SafeNameOf,
                FindMonoBehaviours = () => FindLoadedComponents(UnityHostReflect.MonoBehaviourType),
                FindScriptableObjects = FindLoadedScriptableObjects,
                FindTextAssets = FindLoadedTextAssets,
                Entries = entries,
                SceneSummary = UnityHostReflect.BuildSceneSummary
            };
        }

        private static IEnumerable<object> FindLoadedTextAssets()
        {
            List<object> items;
            try { items = RuntimeIndex.Shared.TextAssets(); }
            catch { yield break; }
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
            {
                var item = items[i];
                if (IsAlive(item)) yield return item;
            }
        }

        private static IEnumerable<object> FindLoadedGameObjects()
        {
            List<object> items;
            try { items = RuntimeIndex.Shared.GameObjects(); }
            catch { yield break; }
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
            {
                var go = items[i];
                if (UnityHostReflect.IsGameObjectInLoadedScene(go)) yield return go;
            }
        }

        private static IEnumerable<object> FindLoadedScriptableObjects()
        {
            List<object> items;
            try { items = RuntimeIndex.Shared.ScriptableObjects(); }
            catch { yield break; }
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
            {
                var item = items[i];
                if (IsAlive(item)) yield return item;
            }
        }

        private static IEnumerable<object> FindLoadedComponents(Type componentType)
        {
            if (componentType == null) yield break;
            List<object> items;
            try { items = RuntimeIndex.Shared.ByType(componentType); }
            catch { yield break; }
            if (items == null) yield break;
            for (int i = 0; i < items.Count; ++i)
            {
                var item = items[i];
                if (UnityHostReflect.IsComponent(item) && UnityHostReflect.IsObjectInLoadedScene(item))
                    yield return item;
            }
        }

        private static IEnumerable<object> FindLoadedGraphics()
        {
            var graphic = Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI");
            if (graphic == null) yield break;
            foreach (var item in FindLoadedComponents(graphic))
                yield return item;
        }

        internal static IEnumerable<JSONNode> FindObjectsFrames(ObjectAccess objectAccess, JSONNode args)
        {
            var query = args["type"].Value;
            var name = args["name"].Value;
            var refresh = args["refresh"].AsBool;
            var candidates = new JSONArray();
            var unsupported = new JSONArray();
            var clock = Stopwatch.StartNew();

            var gameObjectType = UnityHostReflect.GameObjectType;
            var unityObjectType = UnityHostReflect.UnityObjectType;
            var componentType = UnityHostReflect.ComponentType;

            if (String.IsNullOrEmpty(query))
            {
                var gameObjects = new List<object>();
                try { gameObjects.AddRange(RuntimeIndex.Shared.GameObjects(refresh)); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = "UnityEngine.GameObject", ["reason"] = error.Message }); }
                var goTypeName = gameObjectType != null ? gameObjectType.AssemblyQualifiedName : "UnityEngine.GameObject";
                foreach (var gameObject in gameObjects)
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(candidates, unsupported); clock.Reset(); clock.Start(); }
                    try
                    {
                        if (!UnityHostReflect.IsGameObjectInLoadedScene(gameObject)) continue;
                        var goName = UnityHostReflect.GetObjectName(gameObject) ?? "";
                        if (!String.IsNullOrEmpty(name) && goName.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0) continue;
                        var row = new JSONObject();
                        row["objectId"] = objectAccess.Register(gameObject);
                        row["type"] = goTypeName;
                        row["name"] = goName;
                        row["scene"] = UnityHostReflect.GetScenePath(UnityHostReflect.GetGameObjectScene(gameObject));
                        row["path"] = UnityHostReflect.GetHierarchyPath(gameObject);
                        candidates.Add(row);
                    }
                    catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = "UnityEngine.GameObject", ["reason"] = SafeRuntimeReader.DescribeException(error) }); }
                }
                yield return FindResult(candidates, unsupported);
                yield break;
            }

            foreach (var asm in AppDomain.CurrentDomain.GetAssemblies())
            {
                Type[] types;
                try { types = asm.GetTypes(); } catch { continue; }
                foreach (var type in types)
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(candidates, unsupported); clock.Reset(); clock.Start(); }
                    if (type == null) continue;
                    bool exact;
                    try
                    {
                        exact = String.Equals(type.FullName, query, StringComparison.Ordinal)
                            || String.Equals(type.Name, query, StringComparison.Ordinal)
                            || String.Equals(type.AssemblyQualifiedName, query, StringComparison.Ordinal);
                    }
                    catch { continue; }
                    if (!exact) continue;
                    var isUnityObj = SafeRuntimeReader.TryIsAssignableFrom(unityObjectType, type, null);
                    var isGameObj = SafeRuntimeReader.TryIsAssignableFrom(gameObjectType, type, null);
                    if (isUnityObj.Ok && isUnityObj.Value && (!isGameObj.Ok || !isGameObj.Value))
                    {
                        var items = new List<object>();
                        try
                        {
                            foreach (var raw in RuntimeIndex.Shared.ByType(type, refresh))
                            {
                                if (UnityHostReflect.IsUnityObject(raw)) items.Add(raw);
                            }
                        }
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = SafeRuntimeReader.DescribeException(error) }); }
                        foreach (var item in items)
                        {
                            if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(candidates, unsupported); clock.Reset(); clock.Start(); }
                            try
                            {
                                if (!UnityHostReflect.IsComponent(item))
                                {
                                    if (!IsAlive(item) || UnityHostReflect.IsGameObject(item)) continue;
                                    var itemName = UnityHostReflect.GetObjectName(item) ?? "";
                                    if (!String.IsNullOrEmpty(name) && itemName.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0) continue;
                                    candidates.Add(new JSONObject
                                    {
                                        ["objectId"] = objectAccess.Register(item),
                                        ["type"] = item.GetType().AssemblyQualifiedName,
                                        ["name"] = itemName,
                                        ["source"] = "asset"
                                    });
                                    continue;
                                }
                                var go = UnityHostReflect.GetComponentGameObject(item);
                                if (!UnityHostReflect.IsGameObjectInLoadedScene(go)) continue;
                                var goName = UnityHostReflect.GetObjectName(go) ?? "";
                                if (!String.IsNullOrEmpty(name) && goName.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0) continue;
                                var row = new JSONObject();
                                row["objectId"] = objectAccess.Register(item);
                                row["type"] = type.AssemblyQualifiedName;
                                row["name"] = goName;
                                row["scene"] = UnityHostReflect.GetScenePath(UnityHostReflect.GetGameObjectScene(go));
                                row["path"] = UnityHostReflect.GetHierarchyPath(go);
                                candidates.Add(row);
                            }
                            catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = SafeRuntimeReader.DescribeException(error) }); }
                        }
                    }
                    var isComp = SafeRuntimeReader.TryIsAssignableFrom(componentType, type, null);
                    bool includeStatic = false;
                    try
                    {
                        includeStatic = IsGameType(type) && ((!isUnityObj.Ok || !isUnityObj.Value)
                            || ((!isComp.Ok || !isComp.Value) && TypeSearch.Hints(type).Count > 0));
                    }
                    catch { includeStatic = false; }
                    if (includeStatic)
                    {
                        try
                        {
                            var row = new JSONObject();
                            row["objectId"] = objectAccess.RegisterType(type);
                            row["type"] = type.AssemblyQualifiedName;
                            row["name"] = type.Name;
                            row["path"] = type.FullName;
                            row["source"] = "static-type";
                            candidates.Add(row);
                        }
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = SafeRuntimeReader.DescribeException(error) }); }
                        if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(candidates, unsupported); clock.Reset(); clock.Start(); }
                    }
                }
            }
            yield return FindResult(candidates, unsupported);
        }

        private static JSONNode FindResult(JSONArray candidates, JSONArray unsupported)
        {
            var result = new JSONObject();
            result["candidates"] = candidates;
            result["unsupported"] = unsupported;
            result["ambiguous"] = candidates.Count > 1;
            return result;
        }

        internal static void SceneGraph(ObjectAccess objectAccess, object target, JSONObject result, int offset)
        {
            if (!UnityHostReflect.IsGameObject(target) || !IsAlive(target)) return;
            var components = new JSONArray();
            foreach (var component in UnityHostReflect.GetGameObjectComponents(target, UnityHostReflect.ComponentType))
                if (IsAlive(component))
                    components.Add(new JSONObject { ["objectId"] = objectAccess.Register(component), ["type"] = component.GetType().AssemblyQualifiedName, ["name"] = UnityHostReflect.GetObjectName(component) ?? "" });
            var children = new JSONArray();
            var transform = UnityHostReflect.GetGameObjectTransform(target);
            int childCount = UnityHostReflect.GetTransformChildCount(transform);
            for (var i = offset; i < childCount && i < offset + TypeSearch.PageSize; ++i)
            {
                var childTr = UnityHostReflect.GetTransformChild(transform, i);
                var child = UnityHostReflect.GetTransformGameObject(childTr);
                if (IsAlive(child))
                    children.Add(new JSONObject { ["objectId"] = objectAccess.Register(child), ["name"] = UnityHostReflect.GetObjectName(child) ?? "" });
            }
            result["components"] = components;
            result["children"] = children;
            result["childCount"] = childCount;
        }

        private static bool IsGameType(Type type)
        {
            var fullName = type == null ? "" : type.FullName ?? "";
            return !fullName.StartsWith("System.", StringComparison.Ordinal)
                && !fullName.StartsWith("Microsoft.", StringComparison.Ordinal)
                && !fullName.StartsWith("UnityEngine.", StringComparison.Ordinal)
                && !fullName.StartsWith("BepInEx.", StringComparison.Ordinal)
                && !fullName.StartsWith("Il2Cpp", StringComparison.Ordinal)
                && !typeof(MemberInfo).IsAssignableFrom(type)
                && !typeof(Assembly).IsAssignableFrom(type);
        }
    }
}
