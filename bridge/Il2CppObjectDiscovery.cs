using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using System.Reflection;
using Il2CppInterop.Runtime.InteropTypes;
using SimpleJSON;

namespace UnityTools
{
    // IL2CPP 场景对象发现、马赛克候选扫描、对象检视与方法调用协作类（零 UnityEngine.* 编译期引用，纯原生运行时与 Il2CppObjectBase 路径）。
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
                try
                {
                    var exact = assembly.GetType(query.Split(',')[0].Trim(), false);
                    if (exact != null) return new[] { exact };
                }
                catch { }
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
            var refresh = args["refresh"].AsBool;
            var rows = new JSONArray();
            var unsupported = new JSONArray();
            var seen = new HashSet<IntPtr>();
            var clock = Stopwatch.StartNew();

            var unityObjectType = UnityHostReflect.UnityObjectType;
            var componentType = UnityHostReflect.ComponentType;
            var gameObjectType = UnityHostReflect.GameObjectType;

            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
            {
                foreach (var type in Types(assembly, query))
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(rows, unsupported); clock.Reset(); clock.Start(); }
                    if (type == null) continue;
                    var isUnityObj = SafeRuntimeReader.TryIsAssignableFrom(unityObjectType, type, null);
                    if (!isUnityObj.Ok || !isUnityObj.Value)
                    {
                        bool matchStatic = false;
                        try
                        {
                            matchStatic = Il2CppMemberAccessor.GameType(type) && !String.IsNullOrEmpty(query)
                                && (type.FullName == query || type.Name == query || type.AssemblyQualifiedName == query);
                        }
                        catch { matchStatic = false; }
                        if (matchStatic)
                        {
                            AddStaticType(type, rows, unsupported);
                            if (clock.ElapsedMilliseconds >= 4) { yield return FindResult(rows, unsupported); clock.Reset(); clock.Start(); }
                        }
                        continue;
                    }
                    if (type == unityObjectType) continue;
                    bool matchesQuery;
                    try
                    {
                        matchesQuery = String.IsNullOrEmpty(query)
                            ? (type == componentType || type == gameObjectType)
                            : (type.FullName == query || type.Name == query || type.AssemblyQualifiedName == query);
                    }
                    catch { continue; }
                    if (!matchesQuery) continue;
                    var found = new List<object>();
                    try
                    {
                        foreach (var item in RuntimeIndex.Shared.ByType(type, refresh)) found.Add(item);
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
                                var assetName = UnityHostReflect.GetObjectName(item) ?? "";
                                if (!String.IsNullOrEmpty(name) && assetName.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0) continue;
                                if (!seen.Add(((Il2CppObjectBase)actual).Pointer)) continue;
                                rows.Add(new JSONObject
                                {
                                    ["objectId"] = _owner.Register(actual),
                                    ["type"] = actual.GetType().AssemblyQualifiedName,
                                    ["nativeType"] = Il2CppObjectAccess.NativeTypeName(native, true),
                                    ["name"] = assetName,
                                    ["source"] = "asset"
                                });
                                continue;
                            }
                            var goName = UnityHostReflect.GetObjectName(gameObject) ?? "";
                            if (!UnityHostReflect.IsGameObjectInLoadedScene(gameObject)
                                || (!String.IsNullOrEmpty(name) && goName.IndexOf(name, StringComparison.OrdinalIgnoreCase) < 0)) continue;
                            if (!seen.Add(((Il2CppObjectBase)actual).Pointer)) continue;
                            rows.Add(new JSONObject
                            {
                                ["objectId"] = _owner.Register(actual),
                                ["type"] = actual.GetType().AssemblyQualifiedName,
                                ["nativeType"] = Il2CppObjectAccess.NativeTypeName(native, true),
                                ["name"] = goName,
                                ["scene"] = UnityHostReflect.GetScenePath(UnityHostReflect.GetGameObjectScene(gameObject)),
                                ["path"] = Il2CppObjectAccess.Hierarchy(gameObject)
                            });
                        }
                        catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
                    }
                    var isComp = SafeRuntimeReader.TryIsAssignableFrom(componentType, type, null);
                    if (Il2CppMemberAccessor.GameType(type) && isComp.Ok && !isComp.Value && TypeSearch.Hints(type).Count > 0) AddStaticType(type, rows, unsupported);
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
            var items = new List<object>();
            var graphic = Type.GetType("UnityEngine.UI.Graphic, UnityEngine.UI");
            var graphicSharedMatGetter = ResolveSafeGetter(graphic, "sharedMaterial");
            MemberInfo graphicMaterialField = graphic == null ? null : ((MemberInfo)graphic.GetField("m_Material", Il2CppMemberAccessor.Flags) ?? graphic.GetProperty("m_Material", Il2CppMemberAccessor.Flags));
            foreach (var type in new[] { UnityHostReflect.RendererType, graphic, UnityHostReflect.CameraType })
            {
                if (type == null) continue;
                try { foreach (var item in RuntimeIndex.Shared.ByType(type)) items.Add(item); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = type.FullName, ["reason"] = (error.InnerException ?? error).Message }); }
            }
            var clock = Stopwatch.StartNew();
            for (var i = 0; i < items.Count; ++i)
            {
                if (clock.ElapsedMilliseconds >= 4) { yield return MosaicResult(rows, unsupported); clock.Reset(); clock.Start(); }
                try { ScanMosaic(items[i], graphicSharedMatGetter, graphicMaterialField, rows); }
                catch (Exception error) { unsupported.Add(new JSONObject { ["type"] = "", ["reason"] = (error.InnerException ?? error).Message }); }
            }
            yield return MosaicResult(rows, unsupported);
        }

        private static MethodInfo ResolveSafeGetter(Type type, string propName)
        {
            if (type == null) return null;
            var getter = type.GetMethod("get_" + propName, Il2CppMemberAccessor.Flags, null, Type.EmptyTypes, null);
            if (getter == null)
            {
                var p = type.GetProperty(propName, Il2CppMemberAccessor.Flags);
                getter = p != null ? p.GetGetMethod(true) : null;
            }
            return getter != null && UnsafeInteropGuard.IsSafe(getter) ? getter : null;
        }

        private void ScanMosaic(object item, MethodInfo graphicSharedMatGetter, MemberInfo graphicMaterialField, JSONArray rows)
        {
            if (!Il2CppObjectAccess.Alive(item)) return;
            var component = UnityHostReflect.TryAsComponent(item);
            if (component == null) return;
            var gameObject = UnityHostReflect.GetComponentGameObject(component);
            if (!UnityHostReflect.IsGameObjectInLoadedScene(gameObject)) return;
            if (UnityHostReflect.TryAsCamera(item) != null)
            {
                foreach (var effect in UnityHostReflect.GetGameObjectComponents(gameObject, UnityHostReflect.MonoBehaviourType))
                {
                    var effectNative = effect as Il2CppObjectBase;
                    if (effectNative != null && Il2CppObjectAccess.Alive(effect)
                        && MosaicNames.Matches(Il2CppObjectAccess.NativeTypeName(effectNative, false)))
                        rows.Add(MosaicRow(effect, gameObject, "camera-effect", null, 0));
                }
                return;
            }
            var renderer = UnityHostReflect.TryAsRenderer(item);
            object[] rawMaterials;
            if (renderer != null)
            {
                rawMaterials = UnityCoreReflect.GetRendererSharedMaterials(renderer);
            }
            else
            {
                object gMat = null;
                var projected = _owner.Project(item);
                if (projected != null)
                {
                    if (graphicSharedMatGetter != null && UnsafeInteropGuard.IsSafe(graphicSharedMatGetter))
                    {
                        try { gMat = graphicSharedMatGetter.Invoke(projected, null); } catch { gMat = null; }
                    }
                    if (gMat == null && graphicMaterialField != null)
                    {
                        if (graphicMaterialField is FieldInfo)
                            try { gMat = ((FieldInfo)graphicMaterialField).GetValue(projected); } catch { gMat = null; }
                        else
                            _members.TryNativeMemberRead(projected, graphicMaterialField, out gMat);
                    }
                }
                rawMaterials = new object[] { gMat };
            }
            object first = null, matched = null;
            foreach (var rawMat in rawMaterials)
            {
                var material = UnityHostReflect.TryAsMaterial(rawMat);
                if (material == null || !Il2CppObjectAccess.Alive(material)) continue;
                if (first == null) first = material;
                var matName = UnityHostReflect.GetObjectName(material) ?? "";
                var shader = UnityHostReflect.GetMaterialShader(material);
                var shaderName = UnityHostReflect.GetShaderName(shader);
                if (matched == null && (MosaicNames.Matches(matName) || !String.IsNullOrEmpty(shaderName) && MosaicNames.Matches(shaderName)))
                    matched = material;
            }
            var goName = UnityHostReflect.GetObjectName(gameObject) ?? "";
            if (matched == null && !MosaicNames.Matches(goName)) return;
            rows.Add(MosaicRow(component, gameObject, renderer != null ? "renderer" : "graphic", matched ?? first, rawMaterials.Length));
        }

        private JSONObject MosaicRow(object component, object gameObject, string kind, object material, int materialCount)
        {
            var shader = material == null ? null : UnityHostReflect.GetMaterialShader(material);
            var nativeComp = component as Il2CppObjectBase;
            return new JSONObject
            {
                ["objectId"] = _owner.Register(component),
                ["type"] = nativeComp != null ? Il2CppObjectAccess.NativeTypeName(nativeComp, true) : component.GetType().AssemblyQualifiedName,
                ["name"] = UnityHostReflect.GetObjectName(gameObject) ?? "",
                ["path"] = Il2CppObjectAccess.Hierarchy(gameObject),
                ["scene"] = UnityHostReflect.GetScenePath(UnityHostReflect.GetGameObjectScene(gameObject)),
                ["material"] = material == null ? "" : (UnityHostReflect.GetObjectName(material) ?? ""),
                ["shader"] = shader == null ? "" : UnityHostReflect.GetShaderName(shader),
                ["materialCount"] = materialCount,
                ["kind"] = kind
            };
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
            var gameObjectType = UnityHostReflect.GameObjectType;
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
                var isNonIndexedProp = false;
                if (property != null)
                {
                    var idxLen = SafeRuntimeReader.TryGetIndexParametersLength(property, null);
                    if (idxLen.Ok && idxLen.Value == 0)
                    {
                        var isIl2CppBase = SafeRuntimeReader.TryIsAssignableFrom(typeof(Il2CppObjectBase), property.DeclaringType, null);
                        isNonIndexedProp = Il2CppMemberAccessor.GameType(property.DeclaringType) || (isIl2CppBase.Ok && isIl2CppBase.Value);
                    }
                }
                if ((field != null && (Il2CppMemberAccessor.GameType(field.DeclaringType) || type.IsValueType)) || isNonIndexedProp)
                {
                    var declaredRes = SafeRuntimeReader.TryGetMemberType(member, null);
                    if (!declaredRes.Ok || declaredRes.Value == null) continue;
                    var declared = declaredRes.Value;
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
                if (method == null || !(Il2CppMemberAccessor.GameType(method.DeclaringType) || method.Name == "SetActive" && method.DeclaringType == gameObjectType)
                    || !UnsafeInteropGuard.IsSafe(method)
                    || method.IsSpecialName || method.ContainsGenericParameters || !Il2CppMemberAccessor.SafeType(method.ReturnType)
                    || method.GetParameters().Any(p => p.IsOut || !Il2CppMemberAccessor.SafeType(p.ParameterType))) continue;
                var id = _owner.AddMethodBinding(root, method);
                var parameters = new JSONArray();
                foreach (var parameter in method.GetParameters()) parameters.Add(parameter.ParameterType.AssemblyQualifiedName);
                calls.Add(new JSONObject { ["name"] = method.Name, ["methodId"] = id, ["declaringType"] = method.DeclaringType.AssemblyQualifiedName,
                    ["static"] = method.IsStatic, ["parameters"] = parameters, ["supported"] = true });
            }
            if (UnityHostReflect.IsGameObject(target))
            {
                var components = new JSONArray();
                var children = new JSONArray();
                foreach (var component in UnityHostReflect.GetGameObjectComponents(target, UnityHostReflect.ComponentType))
                {
                    if (Il2CppObjectAccess.Alive(component))
                    {
                        var actual = _owner.Project(component);
                        components.Add(new JSONObject
                        {
                            ["objectId"] = _owner.Register(actual),
                            ["type"] = actual.GetType().AssemblyQualifiedName,
                            ["name"] = UnityHostReflect.GetObjectName(component) ?? ""
                        });
                    }
                }
                var transform = UnityHostReflect.GetGameObjectTransform(target);
                var childCount = UnityHostReflect.GetTransformChildCount(transform);
                var offset = Math.Max(0, args["offset"].AsInt);
                for (int i = offset; i < childCount && i < offset + TypeSearch.PageSize; ++i)
                {
                    if (++work >= 32) { work = 0; _owner.Target(root); yield return null; }
                    var childTr = UnityHostReflect.GetTransformChild(transform, i);
                    var child = UnityHostReflect.GetTransformGameObject(childTr);
                    if (Il2CppObjectAccess.Alive(child))
                        children.Add(new JSONObject { ["objectId"] = _owner.Register(child), ["name"] = UnityHostReflect.GetObjectName(child) ?? "" });
                }
                result["components"] = components;
                result["children"] = children;
                result["childCount"] = childCount;
            }
            int pageSize = CollectionCursor.ClampPageSize(args);
            string cursor = CollectionCursor.ExtractCursor(args);
            int requestedStartSlot = 0;
            string expectedVerTag = null;
            if (!String.IsNullOrEmpty(cursor))
            {
                string curHandle;
                if (!CollectionCursor.TryDecode(cursor, out curHandle, out expectedVerTag, out requestedStartSlot)
                    || !String.Equals(curHandle, root, StringComparison.Ordinal))
                    throw new InvalidOperationException("cursor-stale");
            }

            int dictNextSlot, dictVersion, dictTotal;
            bool dictHasNext, dictStale;
            var nativeDict = _members.TryReadDictionaryPage(target, requestedStartSlot, pageSize, expectedVerTag, out dictNextSlot, out dictHasNext, out dictVersion, out dictTotal, out dictStale);
            if (dictStale) throw new InvalidOperationException("cursor-stale");
            if (nativeDict != null)
            {
                var verTag = "v" + dictVersion + "_" + dictTotal;
                var items = new JSONArray();
                result["items"] = items;
                var dictIndexer = Il2CppMemberAccessor.Indexer(type);
                var valTypeRes = SafeRuntimeReader.TryGetMemberType(dictIndexer, null);
                var valType = (valTypeRes.Ok && valTypeRes.Value != null) ? valTypeRes.Value : typeof(object);
                for (int i = 0; i < nativeDict.Count; ++i)
                {
                    var kv = nativeDict[i];
                    var keyDeclared = kv.Key != null ? kv.Key.GetType() : typeof(object);
                    items.Add(new JSONObject { ["key"] = _members.Describe(kv.Key, keyDeclared), ["value"] = _members.Describe(kv.Value, valType) });
                    if (++work >= 32) { work = 0; _owner.Target(root); yield return null; }
                }
                result["pageInfo"] = CollectionCursor.BuildPageInfo(dictHasNext, CollectionCursor.Encode(root, verTag, dictNextSlot), dictTotal);
                yield return result;
                yield break;
            }
            int listNextIdx, listVersion, listTotal;
            bool listHasNext, listStale;
            var nativeList = _members.TryReadListPage(target, requestedStartSlot, pageSize, expectedVerTag, out listNextIdx, out listHasNext, out listVersion, out listTotal, out listStale);
            if (listStale) throw new InvalidOperationException("cursor-stale");
            if (nativeList != null)
            {
                var verTag = "v" + listVersion + "_" + listTotal;
                var items = new JSONArray();
                result["items"] = items;
                var listIndexer = Il2CppMemberAccessor.Indexer(type);
                var valTypeRes = SafeRuntimeReader.TryGetMemberType(listIndexer, null);
                var valType = (valTypeRes.Ok && valTypeRes.Value != null) ? valTypeRes.Value : typeof(object);
                for (int i = 0; i < nativeList.Count; ++i)
                {
                    items.Add(new JSONObject { ["index"] = requestedStartSlot + i, ["value"] = _members.Describe(nativeList[i], valType) });
                    if (++work >= 32) { work = 0; _owner.Target(root); yield return null; }
                }
                result["pageInfo"] = CollectionCursor.BuildPageInfo(listHasNext, CollectionCursor.Encode(root, verTag, listNextIdx), listTotal);
                yield return result;
                yield break;
            }
            var indexer = Il2CppMemberAccessor.Indexer(type);
            if (indexer != null)
            {
                var indexerTypeRes = SafeRuntimeReader.TryGetMemberType(indexer, null);
                var indexerValType = (indexerTypeRes.Ok && indexerTypeRes.Value != null) ? indexerTypeRes.Value : typeof(object);
                var count = Il2CppMemberAccessor.Count(target);
                var version = Il2CppMemberAccessor.Version(target);
                var verTag = "c" + count + "_" + (version == null ? "0" : Convert.ToString(version, System.Globalization.CultureInfo.InvariantCulture));
                int startIdx = CollectionCursor.ResolveStartSlotOrThrow(cursor, root, verTag);
                var items = new JSONArray();
                result["items"] = items;
                bool hasNext = false;
                int nextIdx = startIdx;
                var keysGetter = ResolveSafeGetter(type, "Keys");
                var indexerGetter = indexer.GetGetMethod(true);
                if (indexerGetter != null && !UnsafeInteropGuard.IsSafe(indexerGetter)) indexerGetter = null;
                var dictionary = keysGetter != null && type.GetMethods().Any(m => m.Name == "ContainsKey");
                if (dictionary && indexerGetter != null)
                {
                    int seen = 0;
                    foreach (var key in Enumerate(keysGetter.Invoke(target, null)))
                    {
                        if (seen < startIdx) { ++seen; continue; }
                        if (items.Count >= pageSize) { hasNext = true; break; }
                        items.Add(new JSONObject { ["key"] = _members.Describe(key, key.GetType()), ["value"] = _members.Describe(indexerGetter.Invoke(target, new[] { key }), indexerValType) });
                        ++seen;
                        nextIdx = seen;
                        if (++work >= 32) { work = 0; ValidateInspection(root, target, count, version); yield return null; }
                    }
                }
                else if (indexerGetter != null)
                {
                    int end = Math.Min(count, startIdx + pageSize);
                    for (int i = startIdx; i < end; ++i)
                    {
                        items.Add(new JSONObject { ["index"] = i, ["value"] = _members.Describe(indexerGetter.Invoke(target, new object[] { i }), indexerValType) });
                        nextIdx = i + 1;
                        if (++work >= 32) { work = 0; ValidateInspection(root, target, count, version); yield return null; }
                    }
                    hasNext = nextIdx < count;
                }
                ValidateInspection(root, target, count, version);
                result["pageInfo"] = CollectionCursor.BuildPageInfo(hasNext, CollectionCursor.Encode(root, verTag, nextIdx), count);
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
            return StatDecoder.EnumerateDynamic(sequence, null);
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
            if (!UnsafeInteropGuard.IsSafe(method))
                throw new InvalidOperationException("unsafe-interop-method");
            started = true;
            object value;
            if (!UnsafeInteropGuard.TryInvoke(method, method.IsStatic ? null : target, converted, out value))
                throw new InvalidOperationException("unsafe-interop-method");
            return new JSONObject { ["state"] = "executed", ["value"] = _members.Describe(value, method.ReturnType) };
        }
    }
}
