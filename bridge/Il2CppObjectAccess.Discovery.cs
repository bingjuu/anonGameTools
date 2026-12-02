using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using System.Reflection;
using Il2CppInterop.Runtime;
using Il2CppInterop.Runtime.InteropTypes;
using SimpleJSON;
using UnityEngine;

namespace UnityTools
{
    internal sealed partial class Il2CppObjectAccess
    {
        private static Type[] Types(Assembly assembly, string query)
        {
            if (!String.IsNullOrEmpty(query)) { var exact = assembly.GetType(query.Split(',')[0].Trim(), false); if (exact != null) return new[] { exact }; }
            try { return assembly.GetTypes(); }
            catch (ReflectionTypeLoadException error) { return error.Types.Where(type => type != null).ToArray(); }
            catch { return new Type[0]; }
        }
        private static bool GameType(Type type)
        {
            var name = type.FullName ?? ""; var assembly = type.Assembly.GetName().Name;
            return !name.StartsWith("System.") && !name.StartsWith("Il2CppSystem.") && !name.StartsWith("UnityEngine.")
                && !name.StartsWith("Il2CppInterop.") && !name.StartsWith("BepInEx.") && !name.StartsWith("SimpleJSON.") && assembly != "UnityToolsBridge-il2cpp";
        }
        private static JSONNode FindResult(JSONArray rows, JSONArray unsupported)
        {
            return new JSONObject { ["candidates"] = rows, ["unsupported"] = unsupported, ["ambiguous"] = rows.Count > 1 };
        }

        internal IEnumerable<JSONNode> FindFrames(JSONNode args)
        {
            var query = args["type"].Value;
            var name = args["name"].Value;
            var rows = new JSONArray();
            var unsupported = new JSONArray();
            var seen = new HashSet<IntPtr>();
            var clock = Stopwatch.StartNew();
            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
            {
                foreach (var type in Types(assembly, query))
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(rows, unsupported); clock.Reset(); clock.Start(); }
                    if (!typeof(UnityEngine.Object).IsAssignableFrom(type))
                    {
                        if (GameType(type) && !String.IsNullOrEmpty(query)
                            && (type.FullName == query || type.Name == query || type.AssemblyQualifiedName == query))
                        {
                            AddStaticType(type, rows, unsupported);
                            if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(rows, unsupported); clock.Reset(); clock.Start(); }
                        }
                        continue;
                    }
                    if (type == typeof(UnityEngine.Object)) continue;
                    if (!String.IsNullOrEmpty(query) && type.FullName != query && type.Name != query && type.AssemblyQualifiedName != query) continue;
                    if (String.IsNullOrEmpty(query) && type != typeof(Component) && type != typeof(GameObject)) continue;
                    var found = new List<object>();
                    try
                    {
                        var nativeType = Il2CppType.From(type, false);
                        if (!ReferenceEquals(nativeType, null)) foreach (var item in Resources.FindObjectsOfTypeAll(nativeType)) found.Add(item);
                    }
                    catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
                    foreach (var item in found)
                    {
                        if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(rows, unsupported); clock.Reset(); clock.Start(); }
                        try
                        {
                            if (!Alive(item)) continue;
                            var actual = Project(item);
                            var gameObject = GameObjectOf(actual);
                            var native = item as Il2CppObjectBase;
                            // 非组件、非 GameObject 的 UnityEngine.Object（ScriptableObject 等资源）按 source:"asset" 返回，无场景/路径
                            if (gameObject == null)
                            {
                                var asset = (UnityEngine.Object)item;
                                if (!String.IsNullOrEmpty(name) && asset.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0) continue;
                                if (!seen.Add(((Il2CppObjectBase)actual).Pointer)) continue;
                                rows.Add(new JSONObject { ["objectId"] = Register(actual), ["type"] = actual.GetType().AssemblyQualifiedName,
                                    ["nativeType"] = NativeTypeName(native, true), ["name"] = asset.name, ["source"] = "asset" });
                                continue;
                            }
                            if (!gameObject.scene.isLoaded || (!String.IsNullOrEmpty(name) && gameObject.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                            if (!seen.Add(((Il2CppObjectBase)actual).Pointer)) continue;
                            rows.Add(new JSONObject { ["objectId"] = Register(actual), ["type"] = actual.GetType().AssemblyQualifiedName,
                                ["nativeType"] = NativeTypeName(native, true), ["name"] = gameObject.name,
                                ["scene"] = gameObject.scene.path, ["path"] = Hierarchy(gameObject) });
                        }
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
                    }
                    // 非组件资源类型（ScriptableObject 等）有静态成员时也附带静态入口，无实例加载时仍可达（同 Mono）
                    if (GameType(type) && !typeof(Component).IsAssignableFrom(type) && TypeSearch.Hints(type).Count > 0) AddStaticType(type, rows, unsupported);
                }
            }
            yield return FindResult(rows, unsupported);
        }
        private void AddStaticType(Type type, JSONArray rows, JSONArray unsupported)
        {
            try { rows.Add(new JSONObject { ["objectId"] = Register(type), ["type"] = type.AssemblyQualifiedName, ["source"] = "static-type", ["path"] = type.FullName }); }
            catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
        }

        // 只读列出疑似马赛克（同 Mono 桥）：渲染器/UI 图形按物体、材质、着色器名匹配，相机上的脚本按类型名匹配；每满 4 ms 让出一帧
        internal IEnumerable<JSONNode> MosaicFrames()
        {
            var rows = new JSONArray();
            var unsupported = new JSONArray();
            var items = new List<UnityEngine.Object>();
            var graphic = Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI");
            var graphicMaterial = graphic == null ? null : graphic.GetProperty("material");   // 同 Mono：按基类 Graphic 取，派生类覆盖/隐藏同名属性也不歧义
            foreach (var type in new[] { typeof(Renderer), graphic, typeof(Camera) })
            {
                if (type == null) continue;
                try { foreach (var item in Resources.FindObjectsOfTypeAll(Il2CppType.From(type))) items.Add(item); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
            }
            var clock = Stopwatch.StartNew();
            for (var i = 0; i < items.Count; ++i)
            {
                if (clock.ElapsedMilliseconds >= 4) { yield return MosaicResult(rows, unsupported); clock.Reset(); clock.Start(); }
                try { ScanMosaic(items[i], graphicMaterial, rows); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = "", ["reason"] = (error.InnerException ?? error).Message }); }
            }
            yield return MosaicResult(rows, unsupported);
        }
        private void ScanMosaic(UnityEngine.Object item, PropertyInfo graphicMaterial, JSONArray rows)
        {
            if (!Alive(item)) return;
            var component = item.TryCast<Component>();
            if (component == null || component.gameObject == null || !component.gameObject.scene.isLoaded) return;
            var gameObject = component.gameObject;
            if (item.TryCast<Camera>() != null)
            {
                foreach (var effect in gameObject.GetComponents<MonoBehaviour>())
                    if (effect != null && MosaicNames.Matches(NativeTypeName(effect, false))) rows.Add(MosaicRow(effect, "camera-effect", null, 0));
                return;
            }
            var renderer = item.TryCast<Renderer>();
            IList<Material> materials;
            if (renderer != null) materials = renderer.sharedMaterials;
            else materials = new[] { graphicMaterial.GetValue(Project(item)) as Material };
            Material first = null, matched = null;
            foreach (var material in materials)
            {
                if (material == null) continue;
                if (first == null) first = material;
                if (matched == null && (MosaicNames.Matches(material.name) || material.shader != null && MosaicNames.Matches(material.shader.name))) matched = material;
            }
            if (matched == null && !MosaicNames.Matches(gameObject.name)) return;
            rows.Add(MosaicRow(component, renderer != null ? "renderer" : "graphic", matched ?? first, materials.Count));
        }
        private JSONObject MosaicRow(Component component, string kind, Material material, int materialCount)
        {
            var gameObject = component.gameObject;
            return new JSONObject { ["objectId"] = Register(component), ["type"] = NativeTypeName(component, true), ["name"] = gameObject.name,
                ["path"] = Hierarchy(gameObject), ["scene"] = gameObject.scene.path,
                ["material"] = material == null ? "" : material.name, ["shader"] = material == null || material.shader == null ? "" : material.shader.name,
                ["materialCount"] = materialCount, ["kind"] = kind };
        }
        private static JSONNode MosaicResult(JSONArray rows, JSONArray unsupported)
        {
            return new JSONObject { ["candidates"] = rows, ["total"] = rows.Count, ["unsupported"] = unsupported };
        }

        private JSONNode Find(JSONNode args)
        {
            JSONNode result = null;
            foreach (var frame in FindFrames(args)) result = frame;
            return result ?? new JSONObject { ["candidates"] = new JSONArray(), ["unsupported"] = new JSONArray(), ["ambiguous"] = false };
        }

        private static bool SafeMember(MemberInfo member)
        {
            var field = member as FieldInfo; var property = member as PropertyInfo;
            var type = field != null ? field.FieldType : property != null ? property.PropertyType : null;
            if (member.Name.StartsWith("Native") || member.Name == "Pointer" || member.Name == "ObjectClass" || member.Name == "WasCollected") return false;
            return type == null || SafeType(type);
        }
        internal IEnumerable<JSONNode> InspectFrames(JSONNode args)
        {
            if (args == null || !args.IsObject) throw new InvalidOperationException("arguments-must-be-object");
            var root = args["objectId"].Value;
            var target = Target(root);
            var type = RuntimeType(target);
            var rows = new JSONArray(); var calls = new JSONArray();
            var result = new JSONObject { ["objectId"] = root, ["type"] = type.AssemblyQualifiedName, ["members"] = rows, ["methods"] = calls };
            var work = 0;
            // 沿基类链收集成员（含继承来的 private 字段/属性及静态单例，同名子类覆盖去重）
            foreach (var member in TypeSearch.CollectHierarchyMembers(type, target is Type))
            {
                if (++work >= 32) { work = 0; Target(root); yield return null; }
                if (!SafeMember(member)) continue;
                var field = member as FieldInfo; var property = member as PropertyInfo;
                if (target is Type && (field != null ? !field.IsStatic : property != null ? !((property.GetGetMethod(true) ?? property.GetSetMethod(true)).IsStatic) : member is MethodInfo && !((MethodInfo)member).IsStatic)) continue;
                if ((field != null && (GameType(field.DeclaringType) || type.IsValueType))
                    || (property != null && property.GetIndexParameters().Length == 0 && (GameType(property.DeclaringType) || typeof(Il2CppObjectBase).IsAssignableFrom(property.DeclaringType))))
                {
                    var declared = field != null ? field.FieldType : property.PropertyType;
                    var row = new JSONObject { ["name"] = member.Name, ["kind"] = field != null ? "field" : "property", ["type"] = declared.AssemblyQualifiedName,
                        ["projection"] = typeof(Il2CppObjectBase).IsAssignableFrom(type) ? "Il2CppInterop" : "managed-data", ["readable"] = field != null || property.CanRead,
                        ["writable"] = field != null ? !field.IsInitOnly && !field.IsLiteral : property.CanWrite };
                    if (member.DeclaringType != type) row["declaringType"] = member.DeclaringType.FullName ?? member.DeclaringType.Name;
                    var nativeName = TryGetNativeFieldName(target, member);
                    if (nativeName != null) row["nativeName"] = nativeName;
                    if (NullableValue.IsInlinePreviewType(declared))
                    {
                        object previewVal;
                        if (FieldBacked(member) && TryNativeMemberRead(target, member, out previewVal))
                        {
                            row["value"] = NullableValue.FormatInlinePreview(previewVal, declared);
                        }
                        else if (field != null && !typeof(Il2CppObjectBase).IsAssignableFrom(type)
                            && ((!(target is Type) && !field.IsStatic) || Il2CppNativeRuntime.IsStaticClassReady(field.DeclaringType ?? type)))
                        {
                            try { row["value"] = NullableValue.FormatInlinePreview(field.GetValue(Instance(target)), declared); }
                            catch { }
                        }
                    }
                    rows.Add(row);
                }
                var method = member as MethodInfo;
                // UnityEngine 方法里只放行 GameObject.SetActive(bool)（Ruling 30）
                if (method == null || !(GameType(method.DeclaringType) || method.Name == "SetActive" && method.DeclaringType == typeof(GameObject)) || method.IsSpecialName || method.ContainsGenericParameters || !SafeType(method.ReturnType) || method.GetParameters().Any(p => p.IsOut || !SafeType(p.ParameterType))) continue;
                var id = Guid.NewGuid().ToString("N"); methods[id] = new MethodBinding { root = root, method = method };
                var parameters = new JSONArray(); foreach (var parameter in method.GetParameters()) parameters.Add(parameter.ParameterType.AssemblyQualifiedName);
                calls.Add(new JSONObject { ["name"] = method.Name, ["methodId"] = id, ["declaringType"] = method.DeclaringType.AssemblyQualifiedName,
                    ["static"] = method.IsStatic, ["parameters"] = parameters, ["supported"] = true });
            }
            // GameObject 列出挂载组件与子物体（子物体从 offset 起每页 20 个，childCount 为总数），各自登记 objectId（Ruling 30）
            var sceneObject = target as GameObject;
            if (sceneObject != null)
            {
                var components = new JSONArray(); var children = new JSONArray();
                foreach (var component in sceneObject.GetComponents<Component>())
                    if (component != null) { var actual = Project(component); components.Add(new JSONObject { ["objectId"] = Register(actual), ["type"] = actual.GetType().AssemblyQualifiedName, ["name"] = component.name }); }
                var transform = sceneObject.transform;
                var offset = Math.Max(0, args["offset"].AsInt);
                for (int i = offset; i < transform.childCount && i < offset + TypeSearch.PageSize; ++i)
                {
                    if (++work >= 32) { work = 0; Target(root); yield return null; }
                    var child = transform.GetChild(i).gameObject;
                    children.Add(new JSONObject { ["objectId"] = Register(child), ["name"] = child.name });
                }
                result["components"] = components; result["children"] = children; result["childCount"] = transform.childCount;
            }
            var nativeDict = TryReadDictionaryForBridge(target, 512);
            if (nativeDict != null)
            {
                var entries = new JSONArray(); result["entries"] = entries;
                var valType = Indexer(type)?.PropertyType ?? typeof(object);
                for (int i = 0; i < nativeDict.Count; ++i)
                {
                    var kv = nativeDict[i];
                    var keyDeclared = kv.Key != null ? kv.Key.GetType() : typeof(object);
                    entries.Add(new JSONObject { ["key"] = Describe(kv.Key, keyDeclared), ["value"] = Describe(kv.Value, valType) });
                    if (++work >= 32) { work = 0; Target(root); yield return null; }
                }
                yield return result;
                yield break;
            }
            var nativeList = TryReadListForBridge(target, 512);
            if (nativeList != null)
            {
                var entries = new JSONArray(); result["entries"] = entries;
                var valType = Indexer(type)?.PropertyType ?? typeof(object);
                for (int i = 0; i < nativeList.Count; ++i)
                {
                    entries.Add(new JSONObject { ["index"] = i, ["value"] = Describe(nativeList[i], valType) });
                    if (++work >= 32) { work = 0; Target(root); yield return null; }
                }
                yield return result;
                yield break;
            }
            var indexer = Indexer(type);
            if (indexer != null)
            {
                var count = Count(target); var version = Version(target);
                var entries = new JSONArray(); result["entries"] = entries;
                var dictionary = type.GetProperty("Keys") != null && type.GetMethods().Any(m => m.Name == "ContainsKey");
                if (dictionary)
                {
                    foreach (var key in Enumerate(type.GetProperty("Keys").GetValue(target)))
                    {
                        entries.Add(new JSONObject { ["key"] = Describe(key, key.GetType()), ["value"] = Describe(indexer.GetValue(target, new[] { key }), indexer.PropertyType) });
                        if (++work >= 32) { work = 0; ValidateInspection(root, target, count, version); yield return null; }
                    }
                }
                else for (int i = 0; i < count; ++i)
                {
                    entries.Add(new JSONObject { ["index"] = i, ["value"] = Describe(indexer.GetValue(target, new object[] { i }), indexer.PropertyType) });
                    if (++work >= 32) { work = 0; ValidateInspection(root, target, count, version); yield return null; }
                }
                ValidateInspection(root, target, count, version);
            }
            yield return result;
        }
        private void ValidateInspection(string root, object target, int count, object version)
        {
            if (!Same(Target(root), target) || Count(target) != count || !Equals(Version(target), version)) throw new InvalidOperationException("stale-collection");
        }
        private JSONObject Inspect(JSONNode args)
        {
            JSONNode final = null;
            foreach (var frame in InspectFrames(args)) if (frame != null) final = frame;
            return (JSONObject)final;
        }
        private static bool SafeType(Type type)
        {
            if (type == null || type.IsPointer || type.IsByRef || type == typeof(IntPtr) || type == typeof(UIntPtr)) return false;
            if (typeof(MemberInfo).IsAssignableFrom(type) || typeof(Assembly).IsAssignableFrom(type) || typeof(Delegate).IsAssignableFrom(type)) return false;
            if (type.IsArray) return SafeType(type.GetElementType());
            return !type.IsGenericType || type.GetGenericArguments().All(SafeType);
        }
        private static IEnumerable<object> Enumerate(object sequence)
        {
            var get = sequence.GetType().GetMethod("GetEnumerator", Type.EmptyTypes);
            var enumerator = get.Invoke(sequence, null); var move = enumerator.GetType().GetMethod("MoveNext"); var current = enumerator.GetType().GetProperty("Current");
            while ((bool)move.Invoke(enumerator, null)) yield return current.GetValue(enumerator);
        }
        private JSONNode Invoke(object target, string root, JSONNode args, ref bool started)
        {
            MethodBinding binding;
            if (!methods.TryGetValue(args["methodId"].Value ?? "", out binding) || binding.root != root) throw new InvalidOperationException("method-inspection-required");
            var parameters = binding.method.GetParameters(); var types = args["parameterTypes"].AsArray; var values = args["arguments"].AsArray;
            if (types == null || values == null || parameters.Length != types.Count || types.Count != values.Count) throw new InvalidOperationException("method-signature-required");
            var converted = new object[parameters.Length];
            for (int i = 0; i < converted.Length; ++i) { if (types[i].Value != parameters[i].ParameterType.AssemblyQualifiedName) throw new InvalidOperationException("method-signature-mismatch"); converted[i] = ConvertValue(values[i], parameters[i].ParameterType); }
            started = true;
            var value = binding.method.Invoke(binding.method.IsStatic ? null : target, converted);
            return new JSONObject { ["state"] = "executed", ["value"] = Describe(value, binding.method.ReturnType) };
        }
    }
}
