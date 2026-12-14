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
    // IL2CPP 场景对象发现、马赛克候选扫描、对象检视与方法调用协作类（纯原生运行时与 Il2CppObjectBase 路径）。
    internal sealed class Il2CppObjectDiscovery
    {
        private readonly Il2CppObjectAccess _owner;
        private readonly Il2CppMemberAccessor _members;

        internal Il2CppObjectDiscovery(Il2CppObjectAccess owner, Il2CppMemberAccessor members)
        {
            _owner = owner;
            _members = members;
        }

        private static Type[] Types(Assembly assembly, string query)
        {
            if (!String.IsNullOrEmpty(query))
            {
                var exact = assembly.GetType(query.Split(',')[0].Trim(), false);
                if (exact != null) return new[] { exact };
            }
            try { return assembly.GetTypes(); }
            catch (ReflectionTypeLoadException error) { return error.Types.Where(type => type != null).ToArray(); }
            catch { return new Type[0]; }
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
                        if (Il2CppMemberAccessor.GameType(type) && !String.IsNullOrEmpty(query)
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
                            if (!Il2CppObjectAccess.Alive(item)) continue;
                            var actual = _owner.Project(item);
                            var gameObject = Il2CppObjectAccess.GameObjectOf(actual);
                            var native = item as Il2CppObjectBase;
                            if (gameObject == null)
                            {
                                var asset = (UnityEngine.Object)item;
                                if (!String.IsNullOrEmpty(name) && asset.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0) continue;
                                if (!seen.Add(((Il2CppObjectBase)actual).Pointer)) continue;
                                rows.Add(new JSONObject { ["objectId"] = _owner.Register(actual), ["type"] = actual.GetType().AssemblyQualifiedName,
                                    ["nativeType"] = Il2CppObjectAccess.NativeTypeName(native, true), ["name"] = asset.name, ["source"] = "asset" });
                                continue;
                            }
                            if (!gameObject.scene.isLoaded || (!String.IsNullOrEmpty(name) && gameObject.name.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                            if (!seen.Add(((Il2CppObjectBase)actual).Pointer)) continue;
                            rows.Add(new JSONObject { ["objectId"] = _owner.Register(actual), ["type"] = actual.GetType().AssemblyQualifiedName,
                                ["nativeType"] = Il2CppObjectAccess.NativeTypeName(native, true), ["name"] = gameObject.name,
                                ["scene"] = gameObject.scene.path, ["path"] = Il2CppObjectAccess.Hierarchy(gameObject) });
                        }
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
                    }
                    if (Il2CppMemberAccessor.GameType(type) && !typeof(Component).IsAssignableFrom(type) && TypeSearch.Hints(type).Count > 0) AddStaticType(type, rows, unsupported);
                }
            }
            yield return FindResult(rows, unsupported);
        }

        private void AddStaticType(Type type, JSONArray rows, JSONArray unsupported)
        {
            try { rows.Add(new JSONObject { ["objectId"] = _owner.Register(type), ["type"] = type.AssemblyQualifiedName, ["source"] = "static-type", ["path"] = type.FullName }); }
            catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
        }

        internal IEnumerable<JSONNode> MosaicFrames()
        {
            var rows = new JSONArray();
            var unsupported = new JSONArray();
            var items = new List<UnityEngine.Object>();
            var graphic = Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI");
            var graphicMaterial = graphic == null ? null : graphic.GetProperty("material");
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
            if (!Il2CppObjectAccess.Alive(item)) return;
            var component = item.TryCast<Component>();
            if (component == null || component.gameObject == null || !component.gameObject.scene.isLoaded) return;
            var gameObject = component.gameObject;
            if (item.TryCast<Camera>() != null)
            {
                foreach (var effect in gameObject.GetComponents<MonoBehaviour>())
                    if (effect != null && MosaicNames.Matches(Il2CppObjectAccess.NativeTypeName(effect, false))) rows.Add(MosaicRow(effect, "camera-effect", null, 0));
                return;
            }
            var renderer = item.TryCast<Renderer>();
            object[] rawMaterials;
            if (renderer != null) rawMaterials = UnityCoreReflect.GetRendererSharedMaterials(renderer);
            else rawMaterials = new object[] { graphicMaterial != null ? graphicMaterial.GetValue(_owner.Project(item)) : null };
            Material first = null, matched = null;
            foreach (var rawMat in rawMaterials)
            {
                var material = rawMat as Material;
                if (material == null) continue;
                if (first == null) first = material;
                if (matched == null && (MosaicNames.Matches(material.name) || material.shader != null && MosaicNames.Matches(material.shader.name))) matched = material;
            }
            if (matched == null && !MosaicNames.Matches(gameObject.name)) return;
            rows.Add(MosaicRow(component, renderer != null ? "renderer" : "graphic", matched ?? first, rawMaterials.Length));
        }

        private JSONObject MosaicRow(Component component, string kind, Material material, int materialCount)
        {
            var gameObject = component.gameObject;
            return new JSONObject { ["objectId"] = _owner.Register(component), ["type"] = Il2CppObjectAccess.NativeTypeName(component, true), ["name"] = gameObject.name,
                ["path"] = Il2CppObjectAccess.Hierarchy(gameObject), ["scene"] = gameObject.scene.path,
                ["material"] = material == null ? "" : material.name, ["shader"] = material == null || material.shader == null ? "" : material.shader.name,
                ["materialCount"] = materialCount, ["kind"] = kind };
        }

        private static JSONNode MosaicResult(JSONArray rows, JSONArray unsupported)
        {
            return new JSONObject { ["candidates"] = rows, ["total"] = rows.Count, ["unsupported"] = unsupported };
        }

        internal JSONNode Find(JSONNode args)
        {
            JSONNode result = null;
            foreach (var frame in FindFrames(args)) result = frame;
            return result ?? new JSONObject { ["candidates"] = new JSONArray(), ["unsupported"] = new JSONArray(), ["ambiguous"] = false };
        }

        internal IEnumerable<JSONNode> InspectFrames(JSONNode args)
        {
            if (args == null || !args.IsObject) throw new InvalidOperationException("arguments-must-be-object");
            var root = args["objectId"].Value;
            var target = _owner.Target(root);
            var type = Il2CppMemberAccessor.RuntimeType(target);
            var rows = new JSONArray();
            var calls = new JSONArray();
            var result = new JSONObject { ["objectId"] = root, ["type"] = type.AssemblyQualifiedName, ["members"] = rows, ["methods"] = calls };
            var work = 0;
            foreach (var member in TypeSearch.CollectHierarchyMembers(type, target is Type))
            {
                if (++work >= 32) { work = 0; _owner.Target(root); yield return null; }
                if (!Il2CppMemberAccessor.SafeMember(member)) continue;
                var field = member as FieldInfo;
                var property = member as PropertyInfo;
                if (target is Type && (field != null ? !field.IsStatic : property != null ? !((property.GetGetMethod(true) ?? property.GetSetMethod(true)).IsStatic) : member is MethodInfo && !((MethodInfo)member).IsStatic)) continue;
                if ((field != null && (Il2CppMemberAccessor.GameType(field.DeclaringType) || type.IsValueType))
                    || (property != null && property.GetIndexParameters().Length == 0 && (Il2CppMemberAccessor.GameType(property.DeclaringType) || typeof(Il2CppObjectBase).IsAssignableFrom(property.DeclaringType))))
                {
                    var declared = field != null ? field.FieldType : property.PropertyType;
                    var row = new JSONObject { ["name"] = member.Name, ["kind"] = field != null ? "field" : "property", ["type"] = declared.AssemblyQualifiedName,
                        ["projection"] = typeof(Il2CppObjectBase).IsAssignableFrom(type) ? "Il2CppInterop" : "managed-data", ["readable"] = field != null || property.CanRead,
                        ["writable"] = field != null ? !field.IsInitOnly && !field.IsLiteral : property.CanWrite };
                    if (member.DeclaringType != type) row["declaringType"] = member.DeclaringType.FullName ?? member.DeclaringType.Name;
                    var nativeName = Il2CppMemberAccessor.TryGetNativeFieldName(target, member);
                    if (nativeName != null) row["nativeName"] = nativeName;
                    if (NullableValue.IsInlinePreviewType(declared))
                    {
                        object previewVal;
                        if (Il2CppMemberAccessor.FieldBacked(member) && _members.TryNativeMemberRead(target, member, out previewVal))
                        {
                            row["value"] = NullableValue.FormatInlinePreview(previewVal, declared);
                        }
                        else if (field != null && !typeof(Il2CppObjectBase).IsAssignableFrom(type)
                            && ((!(target is Type) && !field.IsStatic) || Il2CppNativeRuntime.IsStaticClassReady(field.DeclaringType ?? type)))
                        {
                            try { row["value"] = NullableValue.FormatInlinePreview(field.GetValue(Il2CppMemberAccessor.Instance(target)), declared); }
                            catch { }
                        }
                    }
                    rows.Add(row);
                }
                var method = member as MethodInfo;
                if (method == null || !(Il2CppMemberAccessor.GameType(method.DeclaringType) || method.Name == "SetActive" && method.DeclaringType == typeof(GameObject))
                    || method.IsSpecialName || method.ContainsGenericParameters || !Il2CppMemberAccessor.SafeType(method.ReturnType)
                    || method.GetParameters().Any(p => p.IsOut || !Il2CppMemberAccessor.SafeType(p.ParameterType))) continue;
                var id = _owner.AddMethodBinding(root, method);
                var parameters = new JSONArray();
                foreach (var parameter in method.GetParameters()) parameters.Add(parameter.ParameterType.AssemblyQualifiedName);
                calls.Add(new JSONObject { ["name"] = method.Name, ["methodId"] = id, ["declaringType"] = method.DeclaringType.AssemblyQualifiedName,
                    ["static"] = method.IsStatic, ["parameters"] = parameters, ["supported"] = true });
            }
            var sceneObject = target as GameObject;
            if (sceneObject != null)
            {
                var components = new JSONArray();
                var children = new JSONArray();
                foreach (var component in sceneObject.GetComponents<Component>())
                    if (component != null) { var actual = _owner.Project(component); components.Add(new JSONObject { ["objectId"] = _owner.Register(actual), ["type"] = actual.GetType().AssemblyQualifiedName, ["name"] = component.name }); }
                var transform = sceneObject.transform;
                var offset = Math.Max(0, args["offset"].AsInt);
                for (int i = offset; i < transform.childCount && i < offset + TypeSearch.PageSize; ++i)
                {
                    if (++work >= 32) { work = 0; _owner.Target(root); yield return null; }
                    var child = transform.GetChild(i).gameObject;
                    children.Add(new JSONObject { ["objectId"] = _owner.Register(child), ["name"] = child.name });
                }
                result["components"] = components;
                result["children"] = children;
                result["childCount"] = transform.childCount;
            }
            var nativeDict = _members.TryReadDictionary(target, 512);
            if (nativeDict != null)
            {
                var entries = new JSONArray();
                result["entries"] = entries;
                var valType = Il2CppMemberAccessor.Indexer(type)?.PropertyType ?? typeof(object);
                for (int i = 0; i < nativeDict.Count; ++i)
                {
                    var kv = nativeDict[i];
                    var keyDeclared = kv.Key != null ? kv.Key.GetType() : typeof(object);
                    entries.Add(new JSONObject { ["key"] = _members.Describe(kv.Key, keyDeclared), ["value"] = _members.Describe(kv.Value, valType) });
                    if (++work >= 32) { work = 0; _owner.Target(root); yield return null; }
                }
                yield return result;
                yield break;
            }
            var nativeList = _members.TryReadList(target, 512);
            if (nativeList != null)
            {
                var entries = new JSONArray();
                result["entries"] = entries;
                var valType = Il2CppMemberAccessor.Indexer(type)?.PropertyType ?? typeof(object);
                for (int i = 0; i < nativeList.Count; ++i)
                {
                    entries.Add(new JSONObject { ["index"] = i, ["value"] = _members.Describe(nativeList[i], valType) });
                    if (++work >= 32) { work = 0; _owner.Target(root); yield return null; }
                }
                yield return result;
                yield break;
            }
            var indexer = Il2CppMemberAccessor.Indexer(type);
            if (indexer != null)
            {
                var count = Il2CppMemberAccessor.Count(target);
                var version = Il2CppMemberAccessor.Version(target);
                var entries = new JSONArray();
                result["entries"] = entries;
                var dictionary = type.GetProperty("Keys") != null && type.GetMethods().Any(m => m.Name == "ContainsKey");
                if (dictionary)
                {
                    foreach (var key in Enumerate(type.GetProperty("Keys").GetValue(target)))
                    {
                        entries.Add(new JSONObject { ["key"] = _members.Describe(key, key.GetType()), ["value"] = _members.Describe(indexer.GetValue(target, new[] { key }), indexer.PropertyType) });
                        if (++work >= 32) { work = 0; ValidateInspection(root, target, count, version); yield return null; }
                    }
                }
                else for (int i = 0; i < count; ++i)
                {
                    entries.Add(new JSONObject { ["index"] = i, ["value"] = _members.Describe(indexer.GetValue(target, new object[] { i }), indexer.PropertyType) });
                    if (++work >= 32) { work = 0; ValidateInspection(root, target, count, version); yield return null; }
                }
                ValidateInspection(root, target, count, version);
            }
            yield return result;
        }

        private void ValidateInspection(string root, object target, int count, object version)
        {
            if (!Il2CppObjectAccess.Same(_owner.Target(root), target) || Il2CppMemberAccessor.Count(target) != count || !Equals(Il2CppMemberAccessor.Version(target), version))
                throw new InvalidOperationException("stale-collection");
        }

        internal JSONObject Inspect(JSONNode args)
        {
            JSONNode final = null;
            foreach (var frame in InspectFrames(args)) if (frame != null) final = frame;
            return (JSONObject)final;
        }

        private static IEnumerable<object> Enumerate(object sequence)
        {
            var get = sequence.GetType().GetMethod("GetEnumerator", Type.EmptyTypes);
            var enumerator = get.Invoke(sequence, null);
            var move = enumerator.GetType().GetMethod("MoveNext");
            var current = enumerator.GetType().GetProperty("Current");
            while ((bool)move.Invoke(enumerator, null)) yield return current.GetValue(enumerator);
        }

        internal JSONNode Invoke(object target, string root, JSONNode args, ref bool started)
        {
            var method = _owner.ResolveBoundMethod(root, args["methodId"].Value ?? "");
            var parameters = method.GetParameters();
            var types = args["parameterTypes"].AsArray;
            var values = args["arguments"].AsArray;
            if (types == null || values == null || parameters.Length != types.Count || types.Count != values.Count)
                throw new InvalidOperationException("method-signature-required");
            var converted = new object[parameters.Length];
            for (int i = 0; i < converted.Length; ++i)
            {
                if (types[i].Value != parameters[i].ParameterType.AssemblyQualifiedName)
                    throw new InvalidOperationException("method-signature-mismatch");
                converted[i] = _members.ConvertValue(values[i], parameters[i].ParameterType);
            }
            started = true;
            var value = method.Invoke(method.IsStatic ? null : target, converted);
            return new JSONObject { ["state"] = "executed", ["value"] = _members.Describe(value, method.ReturnType) };
        }
    }
}
