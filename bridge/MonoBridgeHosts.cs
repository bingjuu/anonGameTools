using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Reflection;
using UnityEngine;
using UnityEngine.SceneManagement;
using SimpleJSON;

namespace UnityTools
{
    // Mono 运行时宿主构建器、场景/对象图扫描与 UI 文本适配器（组合供 UnityToolsBridge 入口插件调用）。
    internal static class MonoBridgeHosts
    {
        private static Material _transparentMaterial;

        internal static bool IsAlive(object value)
        {
            if (value is UnityEngine.Object) return (UnityEngine.Object)value != null;
            return value != null;
        }

        internal static IEnumerable<object> ValueRoots()
        {
            foreach (var item in UnityCoreReflect.FindObjectsOfTypeAll<MonoBehaviour>())
                if (item != null && item.gameObject.scene.isLoaded) yield return item;
            foreach (var item in UnityCoreReflect.FindObjectsOfTypeAll<ScriptableObject>())
                if (item != null) yield return item;
            foreach (var type in ValueSearch.StaticRoots()) yield return type;
        }

        internal static IEnumerable<JSONNode> MosaicFrames(ObjectAccess objectAccess)
        {
            var candidates = new JSONArray();
            var unsupported = new JSONArray();
            var graphic = Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI");
            var items = new List<UnityEngine.Object>(UnityCoreReflect.FindObjectsOfTypeAll<Renderer>());
            if (graphic != null)
            {
                foreach (var obj in UnityCoreReflect.FindObjectsOfTypeAll(graphic))
                {
                    var uobj = obj as UnityEngine.Object;
                    if (uobj != null) items.Add(uobj);
                }
            }
            items.AddRange(UnityCoreReflect.FindObjectsOfTypeAll<Camera>());
            var graphicMaterial = graphic == null ? null : graphic.GetProperty("material");
            var clock = Stopwatch.StartNew();
            for (var i = 0; i < items.Count; ++i)
            {
                if (clock.ElapsedMilliseconds >= 4) { yield return MosaicResult(candidates, unsupported); clock.Reset(); clock.Start(); }
                try { ScanMosaic(objectAccess, items[i] as Component, graphicMaterial, candidates); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = items[i] == null ? "" : items[i].GetType().FullName, ["reason"] = error.Message }); }
            }
            yield return MosaicResult(candidates, unsupported);
        }

        private static void ScanMosaic(ObjectAccess objectAccess, Component component, PropertyInfo graphicMaterial, JSONArray candidates)
        {
            if (component == null || component.gameObject == null || !component.gameObject.scene.isLoaded) return;
            if (component is Camera)
            {
                foreach (var effect in component.GetComponents<MonoBehaviour>())
                    if (effect != null && MosaicNames.Matches(effect.GetType().Name)) candidates.Add(MosaicRow(objectAccess, effect, "camera-effect", null, 0));
                return;
            }
            var renderer = component as Renderer;
            var rawMaterials = renderer != null
                ? UnityCoreReflect.GetRendererSharedMaterials(renderer)
                : new object[] { graphicMaterial != null ? graphicMaterial.GetValue(component, null) : null };
            Material first = null, matched = null;
            foreach (var item in rawMaterials)
            {
                var material = item as Material;
                if (material == null) continue;
                if (first == null) first = material;
                if (matched == null && (MosaicNames.Matches(material.name) || material.shader != null && MosaicNames.Matches(material.shader.name))) matched = material;
            }
            if (matched == null && !MosaicNames.Matches(component.gameObject.name)) return;
            candidates.Add(MosaicRow(objectAccess, component, renderer != null ? "renderer" : "graphic", matched ?? first, rawMaterials.Length));
        }

        private static JSONObject MosaicRow(ObjectAccess objectAccess, Component component, string kind, Material material, int materialCount)
        {
            var row = new JSONObject();
            row["objectId"] = objectAccess.Register(component);
            row["type"] = component.GetType().AssemblyQualifiedName;
            row["name"] = component.gameObject.name;
            row["path"] = Hierarchy(component.gameObject);
            row["scene"] = component.gameObject.scene.path;
            row["material"] = material == null ? "" : material.name;
            row["shader"] = material == null || material.shader == null ? "" : material.shader.name;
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
                FindRenderers = () => FindLoadedComponents<Renderer>(),
                FindGraphics = FindLoadedGraphics,
                FindCameras = () => FindLoadedComponents<Camera>(),
                FindMonoBehaviours = () => FindLoadedComponents<MonoBehaviour>(),
                GetCameraEffects = cam => {
                    var list = new List<object>();
                    var component = cam as Component;
                    if (component != null)
                        foreach (var mb in component.GetComponents<MonoBehaviour>()) if (mb != null) list.Add(mb);
                    return list;
                },
                SceneSummary = BuildSceneSummary,
                CreateTransparentMaterial = GetOrCreateTransparentMaterial
            };
        }

        internal static StatHost BuildStatHost(ObjectAccess objectAccess)
        {
            return new StatHost
            {
                Register = obj => objectAccess.Register(obj),
                RegisterType = type => objectAccess.RegisterType(type),
                IsAlive = IsAlive,
                NameOf = value => value is UnityEngine.Object ? ((UnityEngine.Object)value).name : (value is Type ? ((Type)value).Name : null),
                ObjectIdentity = value => value,
                FindMonoBehaviours = () => FindLoadedComponents<MonoBehaviour>(),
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
            var items = UnityCoreReflect.FindObjectsOfTypeAll(textType);
            if (items == null) yield break;
            for (int i = 0; i < items.Length; ++i)
                yield return items[i];
        }

        private static bool ReadMonoUiMetadata(object rawItem, out object component, out string objectName, out string parentName, out object parentKey)
        {
            component = null;
            objectName = "";
            parentName = "";
            parentKey = null;
            var comp = rawItem as Component;
            if (!IsAlive(comp)) return false;
            GameObject go;
            try { go = comp.gameObject; } catch { return false; }
            if (!IsAlive(go)) return false;
            try { if (!go.activeInHierarchy || !go.scene.isLoaded) return false; } catch { return false; }
            component = comp;
            objectName = go.name ?? "";
            try
            {
                var tr = comp.transform;
                var parent = tr != null ? tr.parent : null;
                if (IsAlive(parent))
                {
                    parentName = parent.name ?? "";
                    parentKey = parent;
                }
            }
            catch { }
            return true;
        }

        private static string ReadMonoUiText(object comp, Type textType, string nativeFieldName, PropertyInfo textProp)
        {
            if (comp == null || textProp == null) return null;
            try { return textProp.GetValue(comp, null) as string; }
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
                FindMonoBehaviours = () => FindLoadedComponents<MonoBehaviour>(),
                FindObjectsByTag = tag => {
                    var list = new List<object>();
                    try
                    {
                        foreach (var go in GameObject.FindGameObjectsWithTag(tag))
                            if (go != null && go.scene.isLoaded) list.Add(go);
                    }
                    catch { }
                    return list;
                },
                GetComponents = (goObj, compType, includeChildren) => {
                    var list = new List<object>();
                    var go = goObj as GameObject;
                    if (go == null || compType == null || !IsAlive(go)) return list;
                    var comps = includeChildren ? go.GetComponentsInChildren(compType, true) : go.GetComponents(compType);
                    if (comps != null)
                        foreach (var c in comps)
                            if (IsAlive(c)) list.Add(c);
                    return list;
                },
                GetAllComponents = goObj => {
                    var list = new List<object>();
                    var go = goObj as GameObject;
                    if (go == null || !IsAlive(go)) return list;
                    foreach (var c in go.GetComponents<Component>())
                        if (IsAlive(c)) list.Add(c);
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
                SceneSummary = BuildSceneSummary,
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
                NameOf = value => value is UnityEngine.Object ? ((UnityEngine.Object)value).name : (value is Type ? ((Type)value).Name : null),
                FindMonoBehaviours = () => FindLoadedComponents<MonoBehaviour>(),
                FindScriptableObjects = FindLoadedScriptableObjects,
                FindTextAssets = FindLoadedTextAssets,
                Entries = entries,
                SceneSummary = BuildSceneSummary
            };
        }

        private static IEnumerable<object> FindLoadedTextAssets()
        {
            foreach (var item in UnityCoreReflect.FindObjectsOfTypeAll<TextAsset>())
                if (item != null) yield return item;
        }

        private static IEnumerable<object> FindLoadedGameObjects()
        {
            foreach (var go in UnityCoreReflect.FindObjectsOfTypeAll<GameObject>())
                if (go != null && go.scene.isLoaded) yield return go;
        }

        private static IEnumerable<object> FindLoadedScriptableObjects()
        {
            foreach (var item in UnityCoreReflect.FindObjectsOfTypeAll<ScriptableObject>())
                if (item != null) yield return item;
        }

        private static IEnumerable<object> FindLoadedComponents<T>() where T : Component
        {
            foreach (var item in UnityCoreReflect.FindObjectsOfTypeAll<T>())
                if (item != null && item.gameObject != null && item.gameObject.scene.isLoaded) yield return item;
        }

        private static IEnumerable<object> FindLoadedGraphics()
        {
            var graphic = Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI");
            if (graphic == null) yield break;
            foreach (var item in UnityCoreReflect.FindObjectsOfTypeAll(graphic))
            {
                var comp = item as Component;
                if (comp != null && comp.gameObject != null && comp.gameObject.scene.isLoaded) yield return comp;
            }
        }

        private static JSONObject BuildSceneSummary()
        {
            var scenes = new JSONArray();
            var active = SceneManager.GetActiveScene();
            for (int i = 0; i < SceneManager.sceneCount; ++i)
            {
                var s = SceneManager.GetSceneAt(i);
                if (s.isLoaded)
                {
                    var path = s.path;
                    scenes.Add(String.IsNullOrEmpty(path) ? UnityCoreReflect.GetSceneName(s, path) : path);
                }
            }
            return new JSONObject { ["activeScene"] = UnityCoreReflect.GetSceneName(active, active.path), ["loadedScenes"] = scenes };
        }

        private static object GetOrCreateTransparentMaterial(object originalObj)
        {
            if (_transparentMaterial != null) return _transparentMaterial;
            var shader = Shader.Find("Hidden/Internal-Colored")
                ?? Shader.Find("Sprites/Default")
                ?? Shader.Find("UI/Default")
                ?? Shader.Find("Unlit/Transparent")
                ?? Shader.Find("Standard");
            if (shader == null)
            {
                var orig = originalObj as Material;
                if (orig != null) shader = orig.shader;
            }
            if (shader == null) return null;
            var mat = new Material(shader);
            mat.name = "UnityTools_Transparent";
            mat.hideFlags = HideFlags.HideAndDontSave;
            if (mat.HasProperty("_Color")) mat.SetColor("_Color", new Color(0f, 0f, 0f, 0f));
            if (mat.HasProperty("_BaseColor")) mat.SetColor("_BaseColor", new Color(0f, 0f, 0f, 0f));
            mat.renderQueue = 3000;
            _transparentMaterial = mat;
            return mat;
        }

        internal static IEnumerable<JSONNode> FindObjectsFrames(ObjectAccess objectAccess, JSONNode args)
        {
            var query = args["type"].Value;
            var name = args["name"].Value;
            var candidates = new JSONArray();
            var unsupported = new JSONArray();
            var clock = Stopwatch.StartNew();

            if (String.IsNullOrEmpty(query))
            {
                var gameObjects = new List<GameObject>();
                try { gameObjects.AddRange(UnityCoreReflect.FindObjectsOfTypeAll<GameObject>()); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = "UnityEngine.GameObject", ["reason"] = error.Message }); }
                foreach (var gameObject in gameObjects)
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(candidates, unsupported); clock.Reset(); clock.Start(); }
                    if (gameObject == null || !gameObject.scene.isLoaded || (!String.IsNullOrEmpty(name) && gameObject.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                    try
                    {
                        var row = new JSONObject();
                        row["objectId"] = objectAccess.Register(gameObject);
                        row["type"] = typeof(GameObject).AssemblyQualifiedName;
                        row["name"] = gameObject.name;
                        row["scene"] = gameObject.scene.path;
                        row["path"] = Hierarchy(gameObject);
                        candidates.Add(row);
                    }
                    catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = "UnityEngine.GameObject", ["reason"] = error.Message }); }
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
                    var exact = String.Equals(type.FullName, query, StringComparison.Ordinal)
                        || String.Equals(type.Name, query, StringComparison.Ordinal)
                        || String.Equals(type.AssemblyQualifiedName, query, StringComparison.Ordinal);
                    if (!exact) continue;
                    if (typeof(UnityEngine.Object).IsAssignableFrom(type) && !typeof(GameObject).IsAssignableFrom(type))
                    {
                        var items = new List<UnityEngine.Object>();
                        try
                        {
                            foreach (var raw in UnityCoreReflect.FindObjectsOfTypeAll(type))
                            {
                                var item = raw as UnityEngine.Object;
                                if (item != null) items.Add(item);
                            }
                        }
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = error.Message }); }
                        foreach (var item in items)
                        {
                            if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(candidates, unsupported); clock.Reset(); clock.Start(); }
                            try
                            {
                                var component = item as Component;
                                if (component == null)
                                {
                                    if (item == null || item is GameObject || (!String.IsNullOrEmpty(name) && item.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                                    candidates.Add(new JSONObject { ["objectId"] = objectAccess.Register(item), ["type"] = item.GetType().AssemblyQualifiedName,
                                        ["name"] = item.name, ["source"] = "asset" });
                                    continue;
                                }
                                if (component.gameObject == null || !component.gameObject.scene.isLoaded
                                    || (!String.IsNullOrEmpty(name) && component.gameObject.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                                var row = new JSONObject();
                                row["objectId"] = objectAccess.Register(item);
                                row["type"] = type.AssemblyQualifiedName;
                                row["name"] = component.gameObject.name;
                                row["scene"] = component.gameObject.scene.path;
                                row["path"] = Hierarchy(component.gameObject);
                                candidates.Add(row);
                            }
                            catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = error.Message }); }
                        }
                    }
                    if (IsGameType(type) && (!typeof(UnityEngine.Object).IsAssignableFrom(type)
                        || !typeof(Component).IsAssignableFrom(type) && TypeSearch.Hints(type).Count > 0))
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
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = error.Message }); }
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
            var gameObject = target as GameObject;
            if (gameObject == null) return;
            var components = new JSONArray();
            foreach (var component in gameObject.GetComponents<Component>())
                if (component != null) components.Add(new JSONObject { ["objectId"] = objectAccess.Register(component), ["type"] = component.GetType().AssemblyQualifiedName, ["name"] = component.name });
            var children = new JSONArray();
            var transform = gameObject.transform;
            for (var i = offset; i < transform.childCount && i < offset + TypeSearch.PageSize; ++i)
            {
                var child = transform.GetChild(i).gameObject;
                children.Add(new JSONObject { ["objectId"] = objectAccess.Register(child), ["name"] = child.name });
            }
            result["components"] = components;
            result["children"] = children;
            result["childCount"] = transform.childCount;
        }

        private static string Hierarchy(GameObject gameObject)
        {
            var path = gameObject.name;
            for (var parent = gameObject.transform.parent; parent != null; parent = parent.parent) path = parent.name + "/" + path;
            return path;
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
