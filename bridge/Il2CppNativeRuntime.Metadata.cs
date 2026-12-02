using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using Il2CppInterop.Runtime;
using Il2CppInterop.Runtime.InteropTypes;
using Il2CppInterop.Runtime.Runtime;

namespace UnityTools
{
    public static unsafe partial class Il2CppNativeRuntime
    {
        // ------------------------------------------------------------------
        // Native IL2CPP metadata & class readiness
        // ------------------------------------------------------------------

        public static IntPtr GetObjectClass(IntPtr objPtr)
        {
            if (objPtr == IntPtr.Zero) return IntPtr.Zero;
            try { return IL2CPP.il2cpp_object_get_class(objPtr); }
            catch { return IntPtr.Zero; }
        }

        public static string GetClassName(IntPtr klass, bool fullName)
        {
            if (klass == IntPtr.Zero) return "";
            var cache = fullName ? NativeFullNames : NativeShortNames;
            string cached;
            if (cache.TryGetValue(klass, out cached)) return cached;
            try
            {
                var namePtr = IL2CPP.il2cpp_class_get_name(klass);
                var name = namePtr == IntPtr.Zero ? "" : (Marshal.PtrToStringUTF8(namePtr) ?? "");
                if (!fullName || String.IsNullOrEmpty(name)) return cache[klass] = name;
                var cur = klass;
                var outer = klass;
                for (var hop = 0; hop < 16; ++hop)
                {
                    var declaring = IL2CPP.il2cpp_class_get_declaring_type(cur);
                    if (declaring == IntPtr.Zero || declaring == cur) break;
                    var declPtr = IL2CPP.il2cpp_class_get_name(declaring);
                    var declName = declPtr == IntPtr.Zero ? "" : (Marshal.PtrToStringUTF8(declPtr) ?? "");
                    if (String.IsNullOrEmpty(declName)) break;
                    name = declName + "+" + name;
                    cur = declaring;
                    outer = declaring;
                }
                var nsPtr = IL2CPP.il2cpp_class_get_namespace(outer);
                var ns = nsPtr == IntPtr.Zero ? "" : (Marshal.PtrToStringUTF8(nsPtr) ?? "");
                var full = String.IsNullOrEmpty(ns) ? name : ns + "." + name;
                return cache[klass] = full;
            }
            catch { return ""; }
        }

        public static string GetObjectTypeName(Il2CppObjectBase obj, bool fullName)
        {
            if (obj == null || obj.WasCollected || obj.Pointer == IntPtr.Zero) return "";
            return GetClassName(GetObjectClass(obj.Pointer), fullName);
        }

        public static bool IsGameClass(IntPtr klass)
        {
            if (klass == IntPtr.Zero) return false;
            bool cached;
            if (GameClassCache.TryGetValue(klass, out cached)) return cached;
            bool isGame = true;
            try
            {
                var image = IL2CPP.il2cpp_class_get_image(klass);
                if (image != IntPtr.Zero)
                {
                    string imgName;
                    if (!ImageNamesCache.TryGetValue(image, out imgName))
                    {
                        var imgNamePtr = IL2CPP.il2cpp_image_get_name(image);
                        imgName = imgNamePtr == IntPtr.Zero ? "" : (Marshal.PtrToStringUTF8(imgNamePtr) ?? "");
                        if (imgName.EndsWith(".dll", StringComparison.OrdinalIgnoreCase))
                            imgName = imgName.Substring(0, imgName.Length - 4);
                        ImageNamesCache[image] = imgName;
                    }
                    if (!String.IsNullOrEmpty(imgName) && TypeSearch.ExcludedFromValueScan(imgName))
                        isGame = false;
                }
            }
            catch { isGame = true; }
            return GameClassCache[klass] = isGame;
        }

        public static bool IsGameObject(Il2CppObjectBase obj)
        {
            if (obj == null || obj.WasCollected || obj.Pointer == IntPtr.Zero) return false;
            return IsGameClass(GetObjectClass(obj.Pointer));
        }

        public static bool IsClassInitialized(IntPtr klass)
        {
            if (klass == IntPtr.Zero) return false;
            try { return UnityVersionHandler.Wrap((Il2CppClass*)klass).Initialized; }
            catch { return false; }
        }

        private static Dictionary<string, IntPtr> EnsureNativeClassIndex()
        {
            if (nativeClassIndexAttempted) return nativeClassesByFullName;
            nativeClassIndexAttempted = true;
            var map = new Dictionary<string, IntPtr>(StringComparer.Ordinal);
            try
            {
                var domain = IL2CPP.il2cpp_domain_get();
                if (domain == IntPtr.Zero) return null;
                uint asmCount = 0;
                var assemblies = IL2CPP.il2cpp_domain_get_assemblies(domain, ref asmCount);
                if (assemblies == null || asmCount == 0) return null;
                for (uint a = 0; a < asmCount; ++a)
                {
                    var asm = assemblies[a];
                    if (asm == IntPtr.Zero) continue;
                    var image = IL2CPP.il2cpp_assembly_get_image(asm);
                    if (image == IntPtr.Zero) continue;
                    var imgNamePtr = IL2CPP.il2cpp_image_get_name(image);
                    var imgName = imgNamePtr == IntPtr.Zero ? "" : (Marshal.PtrToStringUTF8(imgNamePtr) ?? "");
                    if (imgName.EndsWith(".dll", StringComparison.OrdinalIgnoreCase))
                        imgName = imgName.Substring(0, imgName.Length - 4);
                    if (TypeSearch.ExcludedFromValueScan(imgName)) continue;
                    var classCount = IL2CPP.il2cpp_image_get_class_count(image);
                    for (uint c = 0; c < classCount; ++c)
                    {
                        var klass = IL2CPP.il2cpp_image_get_class(image, c);
                        if (klass == IntPtr.Zero) continue;
                        var fullName = GetClassName(klass, true);
                        if (!String.IsNullOrEmpty(fullName) && !map.ContainsKey(fullName))
                            map[fullName] = klass;
                    }
                }
                nativeClassesByFullName = map;
            }
            catch
            {
                nativeClassesByFullName = null;
            }
            return nativeClassesByFullName;
        }

        public static IntPtr FindNativeClass(Type type)
        {
            if (type == null) return IntPtr.Zero;
            var map = EnsureNativeClassIndex();
            if (map == null || map.Count == 0) return IntPtr.Zero;
            var candidates = ResolveStaticClassNameCandidates(type.FullName);
            for (int i = 0; i < candidates.Length; ++i)
            {
                IntPtr klass;
                if (map.TryGetValue(candidates[i], out klass) && klass != IntPtr.Zero)
                    return klass;
            }
            return IntPtr.Zero;
        }

        public static bool IsStaticClassReady(Type type)
        {
            if (type == null) return false;
            try
            {
                var map = EnsureNativeClassIndex();
                if (map == null || map.Count == 0) return true;
                var candidates = ResolveStaticClassNameCandidates(type.FullName);
                IntPtr klass = IntPtr.Zero;
                for (int i = 0; i < candidates.Length; ++i)
                    if (map.TryGetValue(candidates[i], out klass) && klass != IntPtr.Zero) break;
                if (klass != IntPtr.Zero)
                    return IsClassInitialized(klass);
                // Unindexed Il2CppObjectBase proxy types (e.g. generic/excluded-image types) must stay skipped
                // rather than risking triggering a dormant .cctor.
                if (typeof(Il2CppObjectBase).IsAssignableFrom(type))
                    return false;
                if ((type.Name ?? "").EndsWith("Unique", StringComparison.Ordinal))
                    return false;
                return true;
            }
            catch
            {
                return true;
            }
        }

        private static int GetEnumUnderlyingTypeEnum(IntPtr enumKlass)
        {
            if (enumKlass == IntPtr.Zero) return IL2CPP_TYPE_I4;
            int cached;
            if (EnumBaseTypeCache.TryGetValue(enumKlass, out cached)) return cached;
            int result = IL2CPP_TYPE_I4;
            try
            {
                var baseType = IL2CPP.il2cpp_class_enum_basetype(enumKlass);
                if (baseType != IntPtr.Zero)
                {
                    var t = IL2CPP.il2cpp_type_get_type(baseType);
                    if (IsPrimitiveTypeEnum(t)) result = t;
                }
            }
            catch { }
            return EnumBaseTypeCache[enumKlass] = result;
        }

        private static NativeFieldDesc[] GetDeclaredFields(IntPtr klass)
        {
            if (klass == IntPtr.Zero) return new NativeFieldDesc[0];
            NativeFieldDesc[] cached;
            if (DeclaredFieldsCache.TryGetValue(klass, out cached)) return cached;
            var list = new List<NativeFieldDesc>();
            try
            {
                var iter = IntPtr.Zero;
                IntPtr fieldPtr;
                while ((fieldPtr = IL2CPP.il2cpp_class_get_fields(klass, ref iter)) != IntPtr.Zero)
                {
                    int flags = IL2CPP.il2cpp_field_get_flags(fieldPtr);
                    if ((flags & FieldAttributeLiteral) != 0) continue;
                    var namePtr = IL2CPP.il2cpp_field_get_name(fieldPtr);
                    var name = namePtr == IntPtr.Zero ? "" : (Marshal.PtrToStringUTF8(namePtr) ?? "");
                    var fieldType = IL2CPP.il2cpp_field_get_type(fieldPtr);
                    int typeEnum = fieldType != IntPtr.Zero ? IL2CPP.il2cpp_type_get_type(fieldType) : 0;
                    IntPtr fieldClass = fieldType != IntPtr.Zero ? IL2CPP.il2cpp_type_get_class_or_element_class(fieldType) : IntPtr.Zero;
                    if (fieldClass == IntPtr.Zero && fieldType != IntPtr.Zero
                        && (typeEnum == IL2CPP_TYPE_VALUETYPE || typeEnum == IL2CPP_TYPE_CLASS || typeEnum == IL2CPP_TYPE_GENERICINST))
                    {
                        try { fieldClass = IL2CPP.il2cpp_class_from_il2cpp_type(fieldType); } catch { }
                    }
                    bool rawIsEnum = fieldClass != IntPtr.Zero && IL2CPP.il2cpp_class_is_enum(fieldClass);
                    bool rawIsValueType = fieldClass != IntPtr.Zero && IL2CPP.il2cpp_class_is_valuetype(fieldClass);
                    int rawEnumBase = rawIsEnum && typeEnum != IL2CPP_TYPE_SZARRAY && typeEnum != IL2CPP_TYPE_ARRAY
                        ? GetEnumUnderlyingTypeEnum(fieldClass) : 0;
                    bool isEnum, isValueType;
                    int enumBase;
                    ClassifyFieldType(typeEnum, rawIsEnum, rawIsValueType, rawEnumBase, out isEnum, out isValueType, out enumBase);
                    list.Add(new NativeFieldDesc
                    {
                        FieldPtr = fieldPtr,
                        DeclaringClass = klass,
                        Name = name,
                        Offset = (int)IL2CPP.il2cpp_field_get_offset(fieldPtr),
                        Flags = flags,
                        IsStatic = (flags & FieldAttributeStatic) != 0,
                        IsInitOnly = (flags & FieldAttributeInitOnly) != 0,
                        TypeEnum = typeEnum,
                        FieldClass = fieldClass,
                        IsEnum = isEnum,
                        IsValueType = isValueType,
                        EnumUnderlyingTypeEnum = enumBase
                    });
                }
            }
            catch { }
            return DeclaredFieldsCache[klass] = list.ToArray();
        }

        public static NativeFieldDesc[] GetFields(IntPtr klass, bool includeBase, bool staticOnly)
        {
            if (klass == IntPtr.Zero) return new NativeFieldDesc[0];
            var result = new List<NativeFieldDesc>();
            var seenNames = includeBase ? new HashSet<string>(StringComparer.Ordinal) : null;
            var cur = klass;
            for (int hop = 0; hop < 32 && cur != IntPtr.Zero; ++hop)
            {
                var declared = GetDeclaredFields(cur);
                for (int i = 0; i < declared.Length; ++i)
                {
                    var f = declared[i];
                    if (f.IsStatic != staticOnly) continue;
                    if (seenNames != null && !String.IsNullOrEmpty(f.Name) && !seenNames.Add(f.Name)) continue;
                    result.Add(f);
                }
                if (!includeBase) break;
                IntPtr parent;
                try { parent = IL2CPP.il2cpp_class_get_parent(cur); } catch { break; }
                if (parent == IntPtr.Zero || parent == cur) break;
                var parentName = GetClassName(parent, true);
                if (parentName == "System.Object" || parentName == "System.ValueType") break;
                cur = parent;
            }
            return result.ToArray();
        }

        public static bool TryFindField(IntPtr klass, string name, bool staticOnly, out NativeFieldDesc field)
        {
            field = null;
            if (klass == IntPtr.Zero || String.IsNullOrEmpty(name)) return false;
            var fields = GetFields(klass, true, staticOnly);
            for (int i = 0; i < fields.Length; ++i)
            {
                if (MatchFieldName(fields[i].Name, name))
                {
                    field = fields[i];
                    return true;
                }
            }
            return false;
        }

        public static bool TryFindFieldByPtr(NativeFieldDesc[] fields, IntPtr fieldPtr, bool staticOnly, out NativeFieldDesc field)
        {
            field = null;
            if (fields == null || fieldPtr == IntPtr.Zero) return false;
            for (int i = 0; i < fields.Length; ++i)
            {
                var f = fields[i];
                if (f != null && f.IsStatic == staticOnly && f.FieldPtr == fieldPtr)
                {
                    field = f;
                    return true;
                }
            }
            return false;
        }

        public static bool TryFindFieldByPtr(IntPtr klass, IntPtr fieldPtr, bool staticOnly, out NativeFieldDesc field)
        {
            field = null;
            if (klass == IntPtr.Zero || fieldPtr == IntPtr.Zero) return false;
            var cur = klass;
            for (int hop = 0; hop < 32 && cur != IntPtr.Zero; ++hop)
            {
                if (TryFindFieldByPtr(GetDeclaredFields(cur), fieldPtr, staticOnly, out field))
                    return true;
                IntPtr parent;
                try { parent = IL2CPP.il2cpp_class_get_parent(cur); } catch { break; }
                if (parent == IntPtr.Zero || parent == cur) break;
                var parentName = GetClassName(parent, true);
                if (parentName == "System.Object" || parentName == "System.ValueType") break;
                cur = parent;
            }
            return false;
        }
    }
}
