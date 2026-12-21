using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Reflection;
using Il2CppInterop.Runtime.InteropTypes;
using SimpleJSON;

namespace UnityTools
{
    // IL2CPP 成员读写、投影转换、集合直读与值描述符序列化协作类（纯原生运行时与 Il2CppObjectBase 路径）。
    internal sealed class Il2CppMemberAccessor
    {
        internal static readonly BindingFlags Flags = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        private static readonly MethodInfo CastMethod = typeof(Il2CppObjectBase).GetMethods().Single(m => m.Name == "TryCast" && m.IsGenericMethodDefinition);
        private static readonly Dictionary<Type, Dictionary<string, FieldInfo>> NativeFieldPtrsByType = new Dictionary<Type, Dictionary<string, FieldInfo>>();
        private static readonly Dictionary<FieldInfo, IntPtr> NativeFieldPtrValues = new Dictionary<FieldInfo, IntPtr>();

        private readonly Il2CppObjectAccess _owner;
        private readonly Dictionary<Type, MethodInfo> _castMethods = new Dictionary<Type, MethodInfo>();

        internal Il2CppMemberAccessor(Il2CppObjectAccess owner)
        {
            _owner = owner;
        }

        internal static Type RuntimeType(object value) { return value as Type ?? value.GetType(); }
        internal static object Instance(object value) { return value is Type ? null : value; }

        internal static bool GameType(Type type)
        {
            var name = type.FullName ?? "";
            var assembly = type.Assembly.GetName().Name;
            return !name.StartsWith("System.") && !name.StartsWith("Il2CppSystem.") && !name.StartsWith("UnityEngine.")
                && !name.StartsWith("Il2CppInterop.") && !name.StartsWith("BepInEx.") && !name.StartsWith("SimpleJSON.")
                && assembly != "UnityToolsBridge-il2cpp";
        }

        internal static bool SafeType(Type type)
        {
            if (type == null || type.IsPointer || type.IsByRef || type == typeof(IntPtr) || type == typeof(UIntPtr)) return false;
            if (typeof(MemberInfo).IsAssignableFrom(type) || typeof(Assembly).IsAssignableFrom(type) || typeof(Delegate).IsAssignableFrom(type)) return false;
            if (type.IsArray) return SafeType(type.GetElementType());
            return !type.IsGenericType || type.GetGenericArguments().All(SafeType);
        }

        internal static bool SafeMember(MemberInfo member)
        {
            var field = member as FieldInfo;
            var property = member as PropertyInfo;
            var type = field != null ? field.FieldType : property != null ? property.PropertyType : null;
            if (member.Name.StartsWith("Native") || member.Name == "Pointer" || member.Name == "ObjectClass" || member.Name == "WasCollected") return false;
            return type == null || SafeType(type);
        }

        internal static Dictionary<string, FieldInfo> GetNativeFieldPtrs(Type declaring)
        {
            Dictionary<string, FieldInfo> map;
            if (!NativeFieldPtrsByType.TryGetValue(declaring, out map))
            {
                map = new Dictionary<string, FieldInfo>(StringComparer.Ordinal);
                foreach (var f in declaring.GetFields(BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
                {
                    if (f.Name.StartsWith("NativeFieldInfoPtr_", StringComparison.Ordinal))
                        map[f.Name.Substring(19)] = f;
                }
                NativeFieldPtrsByType[declaring] = map;
            }
            return map;
        }

        internal static bool FieldBacked(MemberInfo member)
        {
            var property = member as PropertyInfo;
            if (property != null)
            {
                if (property.GetIndexParameters().Length != 0) return false;
                var declaring = property.DeclaringType;
                return declaring != null && GetNativeFieldPtrs(declaring).ContainsKey(property.Name);
            }
            var field = member as FieldInfo;
            return field != null && !field.IsStatic && !field.IsLiteral && field.DeclaringType.IsValueType;
        }

        internal object TryCastToType(Il2CppObjectBase native, Type targetType)
        {
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero || !Il2CppNativeRuntime.IsSafeProjectionType(targetType)) return native;
            if (targetType.IsInstanceOfType(native)) return native;
            if (Il2CppObjectAccess.FailedCastTypes.Contains(targetType)) return native;
            try
            {
                MethodInfo cast;
                if (!_castMethods.TryGetValue(targetType, out cast))
                    _castMethods[targetType] = cast = CastMethod.MakeGenericMethod(targetType);
                if (cast == null || !UnsafeInteropGuard.IsSafe(cast)) return native;
                return cast.Invoke(native, null) ?? native;
            }
            catch (Exception error)
            {
                var inner = error;
                while (inner is TargetInvocationException && inner.InnerException != null)
                    inner = inner.InnerException;
                if (inner is TypeInitializationException || inner is MissingMethodException || inner is NotSupportedException)
                    Il2CppObjectAccess.AddFailedCastType(targetType);
                return native;
            }
        }

        private object WrapNativeValue(object raw, Type expectedType)
        {
            if (raw == null) return null;
            if (raw is IntPtr)
            {
                var ptr = (IntPtr)raw;
                if (ptr == IntPtr.Zero) return null;
                raw = _owner.Project(new Il2CppObjectBase(ptr));
            }
            var native = raw as Il2CppObjectBase;
            if (native != null)
            {
                if (Il2CppNativeRuntime.IsSafeProjectionType(expectedType)
                    && expectedType.FullName != "Il2CppSystem.Object"
                    && !expectedType.IsInstanceOfType(native))
                {
                    return TryCastToType(native, expectedType);
                }
                return native;
            }
            return Il2CppNativeRuntime.CoerceNativeScalarForExpectedType(raw, expectedType);
        }

        internal static Type InferCollectionValueType(Type collectionType, bool isDictionary)
        {
            if (collectionType == null) return null;
            if (collectionType.IsArray) return collectionType.GetElementType();
            if (collectionType.IsGenericType && !collectionType.ContainsGenericParameters)
            {
                var args = collectionType.GetGenericArguments();
                if (isDictionary && args.Length == 2) return args[1];
                if (!isDictionary && args.Length == 1) return args[0];
            }
            var indexer = Indexer(collectionType);
            return indexer != null ? indexer.PropertyType : null;
        }

        private static Type InferDictionaryKeyType(Type dictType)
        {
            if (dictType == null) return null;
            if (dictType.IsGenericType && !dictType.ContainsGenericParameters)
            {
                var args = dictType.GetGenericArguments();
                if (args.Length == 2) return args[0];
            }
            var indexer = Indexer(dictType);
            if (indexer != null)
            {
                var parms = indexer.GetIndexParameters();
                if (parms.Length == 1) return parms[0].ParameterType;
            }
            return null;
        }

        internal List<object> TryReadListPage(object target, int startIndex, int pageSize, string expectedVersionTag, out int nextIndex, out bool hasNextPage, out int version, out int totalKnown, out bool staleCursor)
        {
            nextIndex = startIndex;
            hasNextPage = false;
            version = 0;
            totalKnown = -1;
            staleCursor = false;
            var native = target as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return null;
            List<object> raw;
            if (!Il2CppNativeRuntime.TryReadNativeListPage(native.Pointer, startIndex, pageSize, expectedVersionTag, out raw, out nextIndex, out hasNextPage, out version, out totalKnown, out staleCursor))
            {
                if (staleCursor) return null;
                var full = Il2CppObjectAccess.NativeTypeName(native, true);
                if (String.IsNullOrEmpty(full) || !full.EndsWith("[]", StringComparison.Ordinal)) return null;
                if (!Il2CppNativeRuntime.TryReadNativeArrayPage(native.Pointer, startIndex, pageSize, expectedVersionTag, out raw, out nextIndex, out hasNextPage, out totalKnown, out staleCursor)) return null;
                version = totalKnown;
            }
            var elemType = InferCollectionValueType(target.GetType(), false);
            var wrapped = new List<object>(raw.Count);
            for (int i = 0; i < raw.Count; ++i) wrapped.Add(WrapNativeValue(raw[i], elemType));
            return wrapped;
        }

        internal List<KeyValuePair<object, object>> TryReadDictionaryPage(object target, int startSlot, int pageSize, string expectedVersionTag, out int nextSlot, out bool hasNextPage, out int version, out int totalKnown, out bool staleCursor)
        {
            nextSlot = startSlot;
            hasNextPage = false;
            version = 0;
            totalKnown = -1;
            staleCursor = false;
            var native = target as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return null;
            List<KeyValuePair<object, object>> raw;
            if (!Il2CppNativeRuntime.TryReadNativeDictionaryPage(native.Pointer, startSlot, pageSize, expectedVersionTag, out raw, out nextSlot, out hasNextPage, out version, out totalKnown, out staleCursor)) return null;
            var keyType = InferDictionaryKeyType(target.GetType());
            var valType = InferCollectionValueType(target.GetType(), true);
            var wrapped = new List<KeyValuePair<object, object>>(raw.Count);
            for (int i = 0; i < raw.Count; ++i)
                wrapped.Add(new KeyValuePair<object, object>(WrapNativeValue(raw[i].Key, keyType), WrapNativeValue(raw[i].Value, valType)));
            return wrapped;
        }

        internal List<object> TryReadList(object target, int maxItems)
        {
            var native = target as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return null;
            List<object> raw;
            if (!Il2CppNativeRuntime.TryReadNativeList(native.Pointer, out raw, maxItems))
            {
                var full = Il2CppObjectAccess.NativeTypeName(native, true);
                if (String.IsNullOrEmpty(full) || !full.EndsWith("[]", StringComparison.Ordinal)) return null;
                if (!Il2CppNativeRuntime.TryReadNativeArray(native.Pointer, out raw, maxItems)) return null;
            }
            var elemType = InferCollectionValueType(target.GetType(), false);
            var wrapped = new List<object>(raw.Count);
            for (int i = 0; i < raw.Count; ++i) wrapped.Add(WrapNativeValue(raw[i], elemType));
            return wrapped;
        }

        internal List<KeyValuePair<object, object>> TryReadDictionary(object target, int maxEntries)
        {
            var native = target as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return null;
            List<KeyValuePair<object, object>> raw;
            if (!Il2CppNativeRuntime.TryReadNativeDictionary(native.Pointer, out raw, maxEntries)) return null;
            var keyType = InferDictionaryKeyType(target.GetType());
            var valType = InferCollectionValueType(target.GetType(), true);
            var wrapped = new List<KeyValuePair<object, object>>(raw.Count);
            for (int i = 0; i < raw.Count; ++i)
                wrapped.Add(new KeyValuePair<object, object>(WrapNativeValue(raw[i].Key, keyType), WrapNativeValue(raw[i].Value, valType)));
            return wrapped;
        }

        internal static JSONArray Path(JSONNode args)
        {
            JSONArray path;
            if (args["path"] != null) path = args["path"].AsArray;
            else { path = new JSONArray(); if (!String.IsNullOrEmpty(args["member"].Value)) path.Add(args["member"].Value); }
            if (path == null || path.Count == 0) throw new InvalidOperationException("member-path-required");
            return path;
        }

        internal object Resolve(object root, JSONArray path)
        {
            var current = root;
            foreach (var step in path.Children) current = _owner.Project(Get(current, step));
            return current;
        }

        internal static PropertyInfo Indexer(Type type)
        {
            return type.GetProperties(Flags).FirstOrDefault(p => p.Name == "Item" && p.GetIndexParameters().Length == 1);
        }

        internal static int Count(object value)
        {
            var native = value as Il2CppObjectBase;
            if (native != null && !native.WasCollected && native.Pointer != IntPtr.Zero)
            {
                int nativeCount;
                if (Il2CppNativeRuntime.TryGetNativeCollectionCount(native.Pointer, out nativeCount))
                    return nativeCount;
            }
            var count = value.GetType().GetProperty("Count") ?? value.GetType().GetProperty("Length");
            object countVal;
            if (count == null || !UnsafeInteropGuard.TryGetPropertyValue(count, value, null, out countVal))
                throw new InvalidOperationException("unsupported-collection");
            return Convert.ToInt32(countVal, CultureInfo.InvariantCulture);
        }

        internal static object Version(object value)
        {
            var native = value as Il2CppObjectBase;
            if (native != null && !native.WasCollected && native.Pointer != IntPtr.Zero)
            {
                var klass = Il2CppNativeRuntime.GetObjectClass(native.Pointer);
                Il2CppNativeRuntime.NativeFieldDesc verField;
                object verObj;
                if (klass != IntPtr.Zero
                    && (Il2CppNativeRuntime.TryFindField(klass, "_version", false, out verField) || Il2CppNativeRuntime.TryFindField(klass, "version", false, out verField))
                    && Il2CppNativeRuntime.TryReadField(native.Pointer, verField, out verObj))
                    return verObj;
            }
            var property = value.GetType().GetProperty("_version", Flags) ?? value.GetType().GetProperty("version", Flags);
            if (property != null)
            {
                object verVal;
                if (UnsafeInteropGuard.TryGetPropertyValue(property, value, null, out verVal)) return verVal;
            }
            var field = value.GetType().GetField("_version", Flags);
            return field == null ? null : field.GetValue(value);
        }

        internal static string TryGetNativeFieldName(object parent, MemberInfo member)
        {
            if (parent == null || member == null || !FieldBacked(member)) return null;
            Il2CppNativeRuntime.NativeFieldDesc nf = null;
            var staticType = parent as Type;
            if (staticType != null)
            {
                var klass = Il2CppNativeRuntime.FindNativeClass(staticType);
                if (klass == IntPtr.Zero || !Il2CppNativeRuntime.IsClassInitialized(klass)) return null;
                if (!TryResolveNativeField(klass, member, true, out nf)) return null;
            }
            else
            {
                var native = parent as Il2CppObjectBase;
                if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return null;
                var objKlass = Il2CppNativeRuntime.GetObjectClass(native.Pointer);
                if (objKlass == IntPtr.Zero) return null;
                bool staticMember = IsStaticMember(member);
                if (staticMember && !Il2CppNativeRuntime.IsClassInitialized(objKlass)) return null;
                if (!TryResolveNativeField(objKlass, member, staticMember, out nf)) return null;
            }
            if (nf == null || String.IsNullOrEmpty(nf.Name) || String.Equals(nf.Name, member.Name, StringComparison.Ordinal))
                return null;
            return nf.Name;
        }

        private static bool IsStaticMember(MemberInfo member)
        {
            var field = member as FieldInfo;
            if (field != null) return field.IsStatic;
            var property = member as PropertyInfo;
            if (property != null)
            {
                var accessor = property.GetGetMethod(true) ?? property.GetSetMethod(true);
                return accessor != null && accessor.IsStatic;
            }
            return false;
        }

        private static bool TryResolveNativeField(IntPtr klass, MemberInfo member, bool staticOnly, out Il2CppNativeRuntime.NativeFieldDesc field)
        {
            field = null;
            if (klass == IntPtr.Zero || member == null) return false;
            if (Il2CppNativeRuntime.TryFindField(klass, member.Name, staticOnly, out field))
                return true;
            var property = member as PropertyInfo;
            if (property == null) return false;
            var declaring = property.DeclaringType;
            if (declaring == null) return false;
            if (staticOnly)
            {
                if (!Il2CppNativeRuntime.IsClassInitialized(klass)) return false;
                var declKlass = Il2CppNativeRuntime.FindNativeClass(declaring);
                if (declKlass != IntPtr.Zero && !Il2CppNativeRuntime.IsClassInitialized(declKlass)) return false;
            }
            FieldInfo ptrField;
            if (!GetNativeFieldPtrs(declaring).TryGetValue(property.Name, out ptrField) || ptrField == null)
                return false;
            IntPtr fieldPtr;
            if (!NativeFieldPtrValues.TryGetValue(ptrField, out fieldPtr))
            {
                try
                {
                    var raw = ptrField.GetValue(null);
                    fieldPtr = raw is IntPtr ? (IntPtr)raw : IntPtr.Zero;
                }
                catch
                {
                    fieldPtr = IntPtr.Zero;
                }
                NativeFieldPtrValues[ptrField] = fieldPtr;
            }
            if (fieldPtr == IntPtr.Zero) return false;
            return Il2CppNativeRuntime.TryFindFieldByPtr(klass, fieldPtr, staticOnly, out field);
        }

        internal bool TryNativeMemberRead(object parent, MemberInfo member, out object value)
        {
            value = null;
            if (parent == null || member == null || !FieldBacked(member)) return false;
            var expectedType = member is FieldInfo ? ((FieldInfo)member).FieldType : ((PropertyInfo)member).PropertyType;
            var staticType = parent as Type;
            if (staticType != null)
            {
                var klass = Il2CppNativeRuntime.FindNativeClass(staticType);
                Il2CppNativeRuntime.NativeFieldDesc nf;
                object raw;
                if (klass != IntPtr.Zero && TryResolveNativeField(klass, member, true, out nf)
                    && Il2CppNativeRuntime.TryReadField(IntPtr.Zero, nf, out raw))
                {
                    value = WrapNativeValue(raw, expectedType);
                    return true;
                }
                return false;
            }
            var native = parent as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return false;
            var objKlass = Il2CppNativeRuntime.GetObjectClass(native.Pointer);
            bool staticMember = IsStaticMember(member);
            Il2CppNativeRuntime.NativeFieldDesc instField;
            object instRaw;
            if (objKlass != IntPtr.Zero && TryResolveNativeField(objKlass, member, staticMember, out instField)
                && Il2CppNativeRuntime.TryReadField(staticMember ? IntPtr.Zero : native.Pointer, instField, out instRaw))
            {
                value = WrapNativeValue(instRaw, expectedType);
                return true;
            }
            return false;
        }

        internal bool TryNativeMemberWrite(object parent, MemberInfo member, object value)
        {
            if (parent == null || member == null || !FieldBacked(member)) return false;
            var staticType = parent as Type;
            if (staticType != null)
            {
                var klass = Il2CppNativeRuntime.FindNativeClass(staticType);
                Il2CppNativeRuntime.NativeFieldDesc nf;
                if (klass != IntPtr.Zero && TryResolveNativeField(klass, member, true, out nf)
                    && Il2CppNativeRuntime.TryWriteField(IntPtr.Zero, nf, value))
                    return true;
                return false;
            }
            var native = parent as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return false;
            var objKlass = Il2CppNativeRuntime.GetObjectClass(native.Pointer);
            bool staticMember = IsStaticMember(member);
            Il2CppNativeRuntime.NativeFieldDesc instField;
            if (objKlass != IntPtr.Zero && TryResolveNativeField(objKlass, member, staticMember, out instField)
                && Il2CppNativeRuntime.TryWriteField(staticMember ? IntPtr.Zero : native.Pointer, instField, value))
                return true;
            return false;
        }

        private object Key(object parent, JSONNode step, PropertyInfo indexer)
        {
            var type = indexer.GetIndexParameters()[0].ParameterType;
            if (step["key"] != null) return ConvertValue(step["key"].IsObject ? step["key"] : new JSONObject { ["text"] = step["key"].Value }, type);
            if (step["index"] == null || !Int32.TryParse(step["index"].Value, out var index) || index < 0 || index >= Count(parent)) throw new InvalidOperationException("index-out-of-range");
            return index;
        }

        internal object Get(object parent, JSONNode step)
        {
            if (!Il2CppObjectAccess.Alive(parent)) throw new InvalidOperationException("stale-reference");
            if (step.IsString)
            {
                var member = Member(RuntimeType(parent), step.Value);
                object nativeVal;
                if (TryNativeMemberRead(parent, member, out nativeVal)) return nativeVal;
                var field = member as FieldInfo;
                if (field != null) return field.GetValue(Instance(parent));
                object propVal;
                if (!UnsafeInteropGuard.TryGetPropertyValue((PropertyInfo)member, Instance(parent), null, out propVal))
                    throw new InvalidOperationException("unsafe-interop-member");
                return propVal;
            }
            if (step["index"] != null && Int32.TryParse(step["index"].Value, out var nativeIndex))
            {
                if (nativeIndex < 0) throw new InvalidOperationException("index-out-of-range");
                var listItems = TryReadList(parent, nativeIndex + 1);
                if (listItems != null)
                {
                    if (nativeIndex >= listItems.Count) throw new InvalidOperationException("index-out-of-range");
                    return listItems[nativeIndex];
                }
            }
            var indexer = Indexer(parent.GetType());
            if (step["key"] != null)
            {
                var dictEntries = TryReadDictionary(parent, 2048);
                if (dictEntries != null)
                {
                    object lookupKey = indexer != null
                        ? Key(parent, step, indexer)
                        : (step["key"].IsObject ? step["key"]["text"].Value : step["key"].Value);
                    for (int i = 0; i < dictEntries.Count; ++i)
                    {
                        if (Il2CppNativeRuntime.NativeKeyEquals(dictEntries[i].Key, lookupKey))
                            return dictEntries[i].Value;
                        if (indexer == null && dictEntries[i].Key != null && lookupKey is string
                            && String.Equals(Convert.ToString(dictEntries[i].Key, CultureInfo.InvariantCulture), (string)lookupKey, StringComparison.Ordinal))
                            return dictEntries[i].Value;
                    }
                    if (dictEntries.Count < 2048 || indexer == null) throw new InvalidOperationException("missing-key");
                }
                if (indexer == null) throw new InvalidOperationException("unsupported-collection");
                var key = Key(parent, step, indexer);
                var contains = parent.GetType().GetMethod("ContainsKey", new[] { key.GetType() });
                object hasKey;
                if (contains == null || !UnsafeInteropGuard.TryInvoke(contains, parent, new[] { key }, out hasKey) || !(hasKey is bool) || !(bool)hasKey)
                    throw new InvalidOperationException("missing-key");
                object keyedVal;
                if (!UnsafeInteropGuard.TryGetPropertyValue(indexer, parent, new[] { key }, out keyedVal))
                    throw new InvalidOperationException("unsafe-interop-member");
                return keyedVal;
            }
            if (indexer == null) throw new InvalidOperationException("unsupported-collection");
            object indexedVal;
            if (!UnsafeInteropGuard.TryGetPropertyValue(indexer, parent, new[] { Key(parent, step, indexer) }, out indexedVal))
                throw new InvalidOperationException("unsafe-interop-member");
            return indexedVal;
        }

        internal void Set(object parent, JSONNode step, object value)
        {
            Writable(parent, step);
            if (step.IsString)
            {
                var member = Member(RuntimeType(parent), step.Value);
                if (TryNativeMemberWrite(parent, member, value)) return;
                var field = member as FieldInfo;
                var declared = field != null ? field.FieldType : ((PropertyInfo)member).PropertyType;
                var managedVal = value;
                if (NullableValue.IsIl2CppNullableType(declared) && (managedVal == null || !declared.IsInstanceOfType(managedVal)))
                    managedVal = BoxIl2CppNullable(declared, managedVal);
                if (field != null) field.SetValue(Instance(parent), managedVal);
                else if (!UnsafeInteropGuard.TrySetPropertyValue((PropertyInfo)member, Instance(parent), managedVal, null))
                    throw new InvalidOperationException("unsafe-interop-member");
                return;
            }
            var indexer = Indexer(parent.GetType());
            if (indexer == null) throw new InvalidOperationException("unsupported-collection");
            Get(parent, step);
            if (!UnsafeInteropGuard.TrySetPropertyValue(indexer, parent, value, new[] { Key(parent, step, indexer) }))
                throw new InvalidOperationException("unsafe-interop-member");
        }

        internal static void Writable(object parent, JSONNode step)
        {
            var member = step.IsString ? Member(RuntimeType(parent), step.Value) : Indexer(parent.GetType());
            var field = member as FieldInfo;
            var property = member as PropertyInfo;
            if (field != null ? field.IsInitOnly || field.IsLiteral : property == null || !property.CanWrite)
                throw new InvalidOperationException("readonly-member");
        }

        internal static Type DeclaredType(object parent, JSONNode step)
        {
            if (step.IsString)
            {
                var member = Member(RuntimeType(parent), step.Value);
                var field = member as FieldInfo;
                return field != null ? field.FieldType : ((PropertyInfo)member).PropertyType;
            }
            var parentType = parent.GetType();
            var indexer = Indexer(parentType);
            if (indexer != null) return indexer.PropertyType;
            return InferCollectionValueType(parentType, step["key"] != null) ?? typeof(object);
        }

        private static MemberInfo Member(Type type, string name)
        {
            for (var current = type; current != null; current = current.BaseType)
            {
                var property = current.GetProperty(name, Flags | BindingFlags.DeclaredOnly);
                if (property != null && property.GetIndexParameters().Length == 0 && SafeMember(property) && !current.FullName.StartsWith("Il2CppInterop.")) return property;
                var field = current.GetField(name, Flags | BindingFlags.DeclaredOnly);
                if (field != null && SafeMember(field) && (current.IsValueType || GameType(current))) return field;
            }
            throw new MissingMemberException(type.FullName, name);
        }

        internal bool TryConvertInnerNullable(JSONNode value, Type nullableType, out object plainInner)
        {
            plainInner = null;
            if (!NullableValue.IsIl2CppNullableType(nullableType)) return false;
            if (value["objectId"] != null) return false;
            if (value["null"].AsBool)
            {
                plainInner = null;
                return true;
            }
            var innerType = NullableValue.UnderlyingType(nullableType);
            if (innerType == null) return false;
            plainInner = ConvertValue(value, innerType);
            return true;
        }

        private static object BoxIl2CppNullable(Type type, object plainInner)
        {
            if (plainInner == null) return Activator.CreateInstance(type);
            if (type.IsInstanceOfType(plainInner)) return plainInner;
            const BindingFlags instFlags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            var hasProp = type.GetProperty("hasValue", instFlags) ?? type.GetProperty("has_value", instFlags);
            var valProp = type.GetProperty("value", instFlags);
            if (hasProp != null && hasProp.GetIndexParameters().Length == 0 && UnsafeInteropGuard.IsSafeProperty(hasProp, false, true)
                && valProp != null && valProp.GetIndexParameters().Length == 0 && UnsafeInteropGuard.IsSafeProperty(valProp, false, true))
            {
                var boxed = Activator.CreateInstance(type);
                if (UnsafeInteropGuard.TrySetPropertyValue(valProp, boxed, plainInner, null)
                    && UnsafeInteropGuard.TrySetPropertyValue(hasProp, boxed, true, null))
                    return boxed;
            }
            return Activator.CreateInstance(type, plainInner);
        }

        internal object ConvertValue(JSONNode value, Type type)
        {
            if (value["objectId"] != null)
            {
                var target = _owner.Target(value["objectId"].Value);
                if (!type.IsInstanceOfType(target)) throw new InvalidCastException("object-type-mismatch");
                return target;
            }
            if (NullableValue.IsIl2CppNullableType(type))
            {
                object plainInner;
                if (TryConvertInnerNullable(value, type, out plainInner))
                    return BoxIl2CppNullable(type, plainInner);
            }
            if (value["null"].AsBool)
            {
                if (type.IsValueType && Nullable.GetUnderlyingType(type) == null) throw new InvalidCastException("null-for-value-type");
                return null;
            }
            type = Nullable.GetUnderlyingType(type) ?? type;
            var text = value["text"].Value;
            if (type == typeof(string)) return text;
            if (type.IsEnum) return Enum.Parse(type, text, false);
            if (type == typeof(decimal)) return NumericValue.ParseDecimalExact(text);
            if (type.IsPrimitive) return Convert.ChangeType(text, type, CultureInfo.InvariantCulture);
            throw new InvalidCastException("unsupported-interop-value-type");
        }

        private static void AddNumericMetadata(JSONObject result, Type type)
        {
            var actual = type.IsEnum ? Enum.GetUnderlyingType(type) : type;
            if (actual == typeof(byte) || actual == typeof(sbyte) || actual == typeof(short) || actual == typeof(ushort)
                || actual == typeof(int) || actual == typeof(uint) || actual == typeof(long) || actual == typeof(ulong))
            {
                result["bits"] = actual == typeof(byte) || actual == typeof(sbyte) ? 8 : actual == typeof(short) || actual == typeof(ushort) ? 16 : actual == typeof(int) || actual == typeof(uint) ? 32 : 64;
                result["signed"] = actual == typeof(sbyte) || actual == typeof(short) || actual == typeof(int) || actual == typeof(long);
            }
            else if (actual == typeof(decimal)) { result["bits"] = 128; result["signed"] = true; }
            if (type.IsEnum) result["enum"] = true;
        }

        internal static bool SameDescriptor(JSONNode expected, JSONNode actual)
        {
            foreach (var field in new[] { "type", "projectionType", "bits", "signed", "enum", "null", "text", "objectId" })
                if (expected[field].ToString() != actual[field].ToString()) return false;
            return true;
        }

        internal JSONObject Describe(object value, Type declared, string root = null, JSONArray path = null)
        {
            value = _owner.Project(value);
            if (value == null) return new JSONObject { ["type"] = declared.AssemblyQualifiedName, ["null"] = true };
            object unwrapped;
            Type unwrappedType;
            bool hasNullable;
            if (NullableValue.TryUnwrap(value, declared, out unwrapped, out unwrappedType, out hasNullable))
            {
                if (!hasNullable || unwrapped == null) return new JSONObject { ["type"] = declared.AssemblyQualifiedName, ["null"] = true };
                value = unwrapped;
            }
            var type = value.GetType();
            var result = new JSONObject { ["type"] = declared.AssemblyQualifiedName, ["projectionType"] = type.AssemblyQualifiedName, ["null"] = false };
            if (type.IsPrimitive || type.IsEnum || value is string || value is decimal)
            {
                var nativeObj = value as Il2CppObjectBase;
                result["text"] = nativeObj != null ? Il2CppObjectAccess.NativeTypeName(nativeObj, false) : Convert.ToString(value, CultureInfo.InvariantCulture);
                AddNumericMetadata(result, type);
            }
            else if (!type.IsValueType)
            {
                var id = _owner.Register(value, root, path);
                result["objectId"] = id;
                if (!String.IsNullOrEmpty(root)) result["parentId"] = root;
            }
            return result;
        }
    }
}
