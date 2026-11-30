using System;
using System.Collections.Generic;
using System.Globalization;
using System.Runtime.InteropServices;
using Il2CppInterop.Runtime;
using Il2CppInterop.Runtime.InteropTypes;
using Il2CppInterop.Runtime.Runtime;

namespace UnityTools
{
    // Single owner for all native IL2CPP C API metadata inspection and data read/write.
    // Uses only stable Il2CppInterop.Runtime.IL2CPP P/Invokes present identically in 1.4.6.0 and 1.5.3.0.
    // Makes zero direct calls into [Il2Cppmscorlib] and never triggers dormant .cctor initializers.
    public static unsafe class Il2CppNativeRuntime
    {
        public const int FieldAttributeStatic = 0x0010;
        public const int FieldAttributeInitOnly = 0x0020;
        public const int FieldAttributeLiteral = 0x0040;

        public const int IL2CPP_TYPE_BOOLEAN = 0x02;
        public const int IL2CPP_TYPE_CHAR = 0x03;
        public const int IL2CPP_TYPE_I1 = 0x04;
        public const int IL2CPP_TYPE_U1 = 0x05;
        public const int IL2CPP_TYPE_I2 = 0x06;
        public const int IL2CPP_TYPE_U2 = 0x07;
        public const int IL2CPP_TYPE_I4 = 0x08;
        public const int IL2CPP_TYPE_U4 = 0x09;
        public const int IL2CPP_TYPE_I8 = 0x0a;
        public const int IL2CPP_TYPE_U8 = 0x0b;
        public const int IL2CPP_TYPE_R4 = 0x0c;
        public const int IL2CPP_TYPE_R8 = 0x0d;
        public const int IL2CPP_TYPE_STRING = 0x0e;
        public const int IL2CPP_TYPE_VALUETYPE = 0x11;
        public const int IL2CPP_TYPE_CLASS = 0x12;
        public const int IL2CPP_TYPE_ARRAY = 0x14;
        public const int IL2CPP_TYPE_GENERICINST = 0x15;
        public const int IL2CPP_TYPE_OBJECT = 0x1c;
        public const int IL2CPP_TYPE_SZARRAY = 0x1d;
        public const int IL2CPP_TYPE_ENUM = 0x55;

        // Il2CppObject = { Il2CppClass* klass; MonitorData* monitor; } -> 2 * IntPtr.Size
        public static int ObjectHeaderSize => 2 * IntPtr.Size;

        // Il2CppArray = { Il2CppObject obj; Il2CppArrayBounds* bounds; il2cpp_array_size_t max_length; } -> 4 * IntPtr.Size
        public static int ArrayHeaderSize => 4 * IntPtr.Size;

        public sealed class NativeFieldDesc
        {
            public IntPtr FieldPtr;
            public IntPtr DeclaringClass;
            public string Name;
            public int Offset;
            public int Flags;
            public bool IsStatic;
            public bool IsInitOnly;
            public int TypeEnum;
            public IntPtr FieldClass;
            public bool IsEnum;
            public bool IsValueType;
            public int EnumUnderlyingTypeEnum;
        }

        private static readonly Dictionary<IntPtr, string> NativeFullNames = new Dictionary<IntPtr, string>();
        private static readonly Dictionary<IntPtr, string> NativeShortNames = new Dictionary<IntPtr, string>();
        private static readonly Dictionary<IntPtr, string> ImageNamesCache = new Dictionary<IntPtr, string>();
        private static readonly Dictionary<IntPtr, bool> GameClassCache = new Dictionary<IntPtr, bool>();
        private static readonly Dictionary<IntPtr, NativeFieldDesc[]> DeclaredFieldsCache = new Dictionary<IntPtr, NativeFieldDesc[]>();
        private static readonly Dictionary<IntPtr, int> EnumBaseTypeCache = new Dictionary<IntPtr, int>();
        private static Dictionary<string, IntPtr> nativeClassesByFullName;
        private static bool nativeClassIndexAttempted;

        // ------------------------------------------------------------------
        // Pure-C# layout / naming / primitive helpers (offline unit-testable)
        // ------------------------------------------------------------------

        public static int EffectiveTypeEnum(int typeEnum, bool isEnum, int enumUnderlyingTypeEnum)
        {
            if (typeEnum == IL2CPP_TYPE_SZARRAY || typeEnum == IL2CPP_TYPE_ARRAY)
                return typeEnum;
            if (isEnum || typeEnum == IL2CPP_TYPE_ENUM)
                return IsPrimitiveTypeEnum(enumUnderlyingTypeEnum) ? enumUnderlyingTypeEnum : IL2CPP_TYPE_I4;
            return typeEnum;
        }

        // For SZARRAY / ARRAY fields, il2cpp_type_get_class_or_element_class returns the *element* class
        // (e.g. MyEnum or MyStruct), NOT the array class. Never classify array fields as enum or valuetype.
        public static void ClassifyFieldType(
            int typeEnum,
            bool classIsEnum,
            bool classIsValueType,
            int classEnumUnderlying,
            out bool isEnum,
            out bool isValueType,
            out int enumUnderlyingTypeEnum)
        {
            if (typeEnum == IL2CPP_TYPE_SZARRAY || typeEnum == IL2CPP_TYPE_ARRAY)
            {
                isEnum = false;
                isValueType = false;
                enumUnderlyingTypeEnum = 0;
                return;
            }
            isEnum = classIsEnum;
            isValueType = classIsValueType;
            enumUnderlyingTypeEnum = isEnum ? (IsPrimitiveTypeEnum(classEnumUnderlying) ? classEnumUnderlying : IL2CPP_TYPE_I4) : 0;
        }

        public static bool IsSafeProjectionType(Type candidate)
        {
            if (candidate == null || candidate.ContainsGenericParameters) return false;
            for (var cur = candidate; cur != null; cur = cur.BaseType)
            {
                if (String.Equals(cur.FullName, "Il2CppInterop.Runtime.InteropTypes.Il2CppObjectBase", StringComparison.Ordinal))
                    return true;
            }
            return false;
        }

        public static object CoerceNativeScalarForExpectedType(object raw, Type expectedType)
        {
            if (raw == null || expectedType == null) return raw;
            var targetEnum = expectedType.IsEnum ? expectedType : NullableValue.UnderlyingType(expectedType);
            if (targetEnum != null && targetEnum.IsEnum && !targetEnum.IsInstanceOfType(raw))
            {
                try
                {
                    var underlying = Enum.GetUnderlyingType(targetEnum);
                    var converted = Convert.ChangeType(raw, underlying, CultureInfo.InvariantCulture);
                    return Enum.ToObject(targetEnum, converted);
                }
                catch
                {
                    try { return Enum.ToObject(targetEnum, raw); } catch { }
                }
            }
            return raw;
        }

        public static bool NativeKeyEquals(object entryKey, object requestedKey)
        {
            if (Equals(entryKey, requestedKey)) return true;
            if (entryKey == null || requestedKey == null) return false;
            var entryIsEnum = entryKey.GetType().IsEnum;
            var reqIsEnum = requestedKey.GetType().IsEnum;
            if (entryIsEnum || reqIsEnum)
            {
                if (entryIsEnum && requestedKey is string)
                    return String.Equals(entryKey.ToString(), (string)requestedKey, StringComparison.Ordinal);
                if (reqIsEnum && entryKey is string)
                    return String.Equals(requestedKey.ToString(), (string)entryKey, StringComparison.Ordinal);
                try
                {
                    var a = entryIsEnum ? Convert.ChangeType(entryKey, Enum.GetUnderlyingType(entryKey.GetType()), CultureInfo.InvariantCulture) : entryKey;
                    var b = reqIsEnum ? Convert.ChangeType(requestedKey, Enum.GetUnderlyingType(requestedKey.GetType()), CultureInfo.InvariantCulture) : requestedKey;
                    return Convert.ToDecimal(a, CultureInfo.InvariantCulture) == Convert.ToDecimal(b, CultureInfo.InvariantCulture);
                }
                catch { return false; }
            }
            return false;
        }

        public static bool IsPrimitiveTypeEnum(int typeEnum)
        {
            return typeEnum >= IL2CPP_TYPE_BOOLEAN && typeEnum <= IL2CPP_TYPE_R8;
        }

        public static bool IsReferenceFieldType(int typeEnum, bool isValueType)
        {
            if (isValueType) return false;
            return typeEnum == IL2CPP_TYPE_STRING
                || typeEnum == IL2CPP_TYPE_CLASS
                || typeEnum == IL2CPP_TYPE_OBJECT
                || typeEnum == IL2CPP_TYPE_SZARRAY
                || typeEnum == IL2CPP_TYPE_ARRAY
                || typeEnum == IL2CPP_TYPE_GENERICINST;
        }

        public static int ComputeFieldOffset(int rawFieldOffset, bool isBoxedObject)
        {
            if (isBoxedObject) return rawFieldOffset;
            int hdr = ObjectHeaderSize;
            return rawFieldOffset >= hdr ? rawFieldOffset - hdr : rawFieldOffset;
        }

        public static bool IsNullableClassName(string fullName)
        {
            if (String.IsNullOrEmpty(fullName)) return false;
            return String.Equals(fullName, "System.Nullable`1", StringComparison.Ordinal)
                || String.Equals(fullName, "Nullable`1", StringComparison.Ordinal)
                || fullName.StartsWith("System.Nullable`1[", StringComparison.Ordinal)
                || fullName.StartsWith("System.Nullable`1<", StringComparison.Ordinal);
        }

        public static bool MatchFieldName(string candidateName, string requestedName)
        {
            if (String.IsNullOrEmpty(candidateName) || String.IsNullOrEmpty(requestedName)) return false;
            if (String.Equals(candidateName, requestedName, StringComparison.Ordinal)) return true;
            if (requestedName.StartsWith("NativeFieldInfoPtr_", StringComparison.Ordinal))
            {
                var stripped = requestedName.Substring(19);
                if (String.Equals(candidateName, stripped, StringComparison.Ordinal)) return true;
                if (String.Equals(candidateName, "<" + stripped + ">k__BackingField", StringComparison.Ordinal)) return true;
            }
            if (String.Equals(candidateName, "<" + requestedName + ">k__BackingField", StringComparison.Ordinal)) return true;
            return false;
        }

        public static string[] ResolveStaticClassNameCandidates(string fullName)
        {
            if (String.IsNullOrEmpty(fullName)) return new string[0];
            if (fullName.StartsWith("Il2Cpp.", StringComparison.Ordinal))
                return new[] { fullName, fullName.Substring(7) };
            if (fullName.StartsWith("Il2Cpp", StringComparison.Ordinal) && fullName.Length > 6)
                return new[] { fullName, fullName.Substring(6) };
            return new[] { fullName };
        }

        public static bool TryFindNullableFields(NativeFieldDesc[] fields, out NativeFieldDesc hasValueField, out NativeFieldDesc valueField)
        {
            hasValueField = null;
            valueField = null;
            if (fields == null || fields.Length == 0) return false;
            for (int i = 0; i < fields.Length; ++i)
            {
                var f = fields[i];
                if (f == null || f.IsStatic || String.IsNullOrEmpty(f.Name)) continue;
                if (hasValueField == null && (String.Equals(f.Name, "hasValue", StringComparison.Ordinal) || String.Equals(f.Name, "has_value", StringComparison.Ordinal)))
                    hasValueField = f;
                else if (valueField == null && String.Equals(f.Name, "value", StringComparison.Ordinal))
                    valueField = f;
            }
            if (hasValueField == null || valueField == null)
            {
                for (int i = 0; i < fields.Length; ++i)
                {
                    var f = fields[i];
                    if (f == null || f.IsStatic || String.IsNullOrEmpty(f.Name)) continue;
                    if (hasValueField == null && (String.Equals(f.Name, "hasValue", StringComparison.OrdinalIgnoreCase) || String.Equals(f.Name, "has_value", StringComparison.OrdinalIgnoreCase)))
                        hasValueField = f;
                    else if (valueField == null && String.Equals(f.Name, "value", StringComparison.OrdinalIgnoreCase))
                        valueField = f;
                }
            }
            return hasValueField != null && valueField != null;
        }

        public static bool TryFindListFields(NativeFieldDesc[] fields, out NativeFieldDesc itemsField, out NativeFieldDesc sizeField)
        {
            itemsField = null;
            sizeField = null;
            if (fields == null || fields.Length == 0) return false;
            for (int i = 0; i < fields.Length; ++i)
            {
                var f = fields[i];
                if (f == null || f.IsStatic || String.IsNullOrEmpty(f.Name)) continue;
                if (itemsField == null && (String.Equals(f.Name, "_items", StringComparison.Ordinal) || String.Equals(f.Name, "items", StringComparison.Ordinal)))
                    itemsField = f;
                else if (sizeField == null && (String.Equals(f.Name, "_size", StringComparison.Ordinal) || String.Equals(f.Name, "size", StringComparison.Ordinal)))
                    sizeField = f;
            }
            return itemsField != null && sizeField != null;
        }

        public static bool TryFindDictionaryFields(NativeFieldDesc[] fields, out NativeFieldDesc entriesField, out NativeFieldDesc countField)
        {
            NativeFieldDesc ignoredFreeCount;
            return TryFindDictionaryFields(fields, out entriesField, out countField, out ignoredFreeCount);
        }

        public static bool TryFindDictionaryFields(
            NativeFieldDesc[] fields,
            out NativeFieldDesc entriesField,
            out NativeFieldDesc countField,
            out NativeFieldDesc freeCountField)
        {
            entriesField = null;
            countField = null;
            freeCountField = null;
            if (fields == null || fields.Length == 0) return false;
            for (int i = 0; i < fields.Length; ++i)
            {
                var f = fields[i];
                if (f == null || f.IsStatic || String.IsNullOrEmpty(f.Name)) continue;
                if (entriesField == null && (String.Equals(f.Name, "_entries", StringComparison.Ordinal) || String.Equals(f.Name, "entries", StringComparison.Ordinal)))
                    entriesField = f;
                else if (countField == null && (String.Equals(f.Name, "_count", StringComparison.Ordinal) || String.Equals(f.Name, "count", StringComparison.Ordinal)))
                    countField = f;
                else if (freeCountField == null && (String.Equals(f.Name, "_freeCount", StringComparison.Ordinal) || String.Equals(f.Name, "freeCount", StringComparison.Ordinal)))
                    freeCountField = f;
            }
            return entriesField != null && countField != null;
        }

        public static int ComputeLiveDictionaryCount(int count, int freeCount)
        {
            return Math.Max(0, count - Math.Max(0, freeCount));
        }

        public static bool TryFindDictionaryEntryFields(
            NativeFieldDesc[] fields,
            out NativeFieldDesc hashCodeField,
            out NativeFieldDesc nextField,
            out NativeFieldDesc keyField,
            out NativeFieldDesc valueField)
        {
            hashCodeField = null;
            nextField = null;
            keyField = null;
            valueField = null;
            if (fields == null || fields.Length == 0) return false;
            for (int i = 0; i < fields.Length; ++i)
            {
                var f = fields[i];
                if (f == null || f.IsStatic || String.IsNullOrEmpty(f.Name)) continue;
                if (hashCodeField == null && String.Equals(f.Name, "hashCode", StringComparison.Ordinal)) hashCodeField = f;
                else if (nextField == null && String.Equals(f.Name, "next", StringComparison.Ordinal)) nextField = f;
                else if (keyField == null && String.Equals(f.Name, "key", StringComparison.Ordinal)) keyField = f;
                else if (valueField == null && String.Equals(f.Name, "value", StringComparison.Ordinal)) valueField = f;
            }
            return hashCodeField != null && keyField != null && valueField != null;
        }

        // Mono mscorlib uses int hashCode (free slot: hashCode < 0).
        // CoreCLR (.NET 5+/CoreLib) uses uint hashCode + int next (free slot: next < -1, StartOfFreeList = -3).
        public static bool IsDictionaryEntryActive(int hashCodeTypeEnum, int hashCodeSigned, int nextVal)
        {
            if (hashCodeTypeEnum == IL2CPP_TYPE_U4)
                return nextVal >= -1;
            return hashCodeSigned >= 0;
        }

        public static bool TryReadPrimitiveAtAddress(IntPtr addr, int typeEnum, out object value)
        {
            value = null;
            if (addr == IntPtr.Zero) return false;
            try
            {
                switch (typeEnum)
                {
                    case IL2CPP_TYPE_BOOLEAN: value = *(byte*)addr != 0; return true;
                    case IL2CPP_TYPE_CHAR:    value = *(char*)addr; return true;
                    case IL2CPP_TYPE_I1:      value = *(sbyte*)addr; return true;
                    case IL2CPP_TYPE_U1:      value = *(byte*)addr; return true;
                    case IL2CPP_TYPE_I2:      value = *(short*)addr; return true;
                    case IL2CPP_TYPE_U2:      value = *(ushort*)addr; return true;
                    case IL2CPP_TYPE_I4:      value = *(int*)addr; return true;
                    case IL2CPP_TYPE_U4:      value = *(uint*)addr; return true;
                    case IL2CPP_TYPE_I8:      value = *(long*)addr; return true;
                    case IL2CPP_TYPE_U8:      value = *(ulong*)addr; return true;
                    case IL2CPP_TYPE_R4:      value = *(float*)addr; return true;
                    case IL2CPP_TYPE_R8:      value = *(double*)addr; return true;
                    default:                  return false;
                }
            }
            catch { return false; }
        }

        public static bool TryWritePrimitiveAtAddress(IntPtr addr, int typeEnum, object value)
        {
            if (addr == IntPtr.Zero || value == null) return false;
            try
            {
                var vt = value.GetType();
                if (vt.IsEnum) value = Convert.ChangeType(value, Enum.GetUnderlyingType(vt), CultureInfo.InvariantCulture);
                switch (typeEnum)
                {
                    case IL2CPP_TYPE_BOOLEAN: *(byte*)addr = Convert.ToBoolean(value, CultureInfo.InvariantCulture) ? (byte)1 : (byte)0; return true;
                    case IL2CPP_TYPE_CHAR:    *(char*)addr = Convert.ToChar(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_I1:      *(sbyte*)addr = Convert.ToSByte(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_U1:      *(byte*)addr = Convert.ToByte(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_I2:      *(short*)addr = Convert.ToInt16(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_U2:      *(ushort*)addr = Convert.ToUInt16(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_I4:      *(int*)addr = Convert.ToInt32(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_U4:      *(uint*)addr = Convert.ToUInt32(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_I8:      *(long*)addr = Convert.ToInt64(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_U8:      *(ulong*)addr = Convert.ToUInt64(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_R4:      *(float*)addr = Convert.ToSingle(value, CultureInfo.InvariantCulture); return true;
                    case IL2CPP_TYPE_R8:      *(double*)addr = Convert.ToDouble(value, CultureInfo.InvariantCulture); return true;
                    default:                  return false;
                }
            }
            catch { return false; }
        }

        public static bool TryReadNullableFromMemory(
            IntPtr ptr,
            NativeFieldDesc hasValueField,
            NativeFieldDesc valueField,
            bool isBoxedObject,
            out bool hasValue,
            out object value)
        {
            hasValue = false;
            value = null;
            if (ptr == IntPtr.Zero || hasValueField == null || valueField == null) return false;
            int hasOff = ComputeFieldOffset(hasValueField.Offset, isBoxedObject);
            int valOff = ComputeFieldOffset(valueField.Offset, isBoxedObject);
            if (hasOff < 0 || valOff < 0) return false;
            object hasObj;
            if (!TryReadPrimitiveAtAddress(IntPtr.Add(ptr, hasOff), IL2CPP_TYPE_BOOLEAN, out hasObj)) return false;
            hasValue = (bool)hasObj;
            if (!hasValue) return true;
            int eff = EffectiveTypeEnum(valueField.TypeEnum, valueField.IsEnum, valueField.EnumUnderlyingTypeEnum);
            if (!IsPrimitiveTypeEnum(eff)) return false;
            return TryReadPrimitiveAtAddress(IntPtr.Add(ptr, valOff), eff, out value);
        }

        public static bool TryWriteNullableToMemory(
            IntPtr ptr,
            NativeFieldDesc hasValueField,
            NativeFieldDesc valueField,
            bool isBoxedObject,
            bool hasValue,
            object value)
        {
            if (ptr == IntPtr.Zero || hasValueField == null || valueField == null) return false;
            int hasOff = ComputeFieldOffset(hasValueField.Offset, isBoxedObject);
            int valOff = ComputeFieldOffset(valueField.Offset, isBoxedObject);
            if (hasOff < 0 || valOff < 0) return false;
            int eff = EffectiveTypeEnum(valueField.TypeEnum, valueField.IsEnum, valueField.EnumUnderlyingTypeEnum);
            if (!IsPrimitiveTypeEnum(eff)) return false;

            if (!hasValue)
            {
                if (!TryWritePrimitiveAtAddress(IntPtr.Add(ptr, hasOff), IL2CPP_TYPE_BOOLEAN, false)) return false;
                TryWritePrimitiveAtAddress(IntPtr.Add(ptr, valOff), eff, 0);
                return true;
            }
            if (value == null) return false;
            // Write payload before flipping hasValue to true so readers never observe partial state
            if (!TryWritePrimitiveAtAddress(IntPtr.Add(ptr, valOff), eff, value)) return false;
            return TryWritePrimitiveAtAddress(IntPtr.Add(ptr, hasOff), IL2CPP_TYPE_BOOLEAN, true);
        }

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

        // ------------------------------------------------------------------
        // Native field read / write & Nullable<T>
        // ------------------------------------------------------------------

        public static bool TryReadNativeNullable(IntPtr structOrBoxedPtr, IntPtr nullableKlass, bool isBoxedObject, out bool hasValue, out object value)
        {
            hasValue = false;
            value = null;
            if (structOrBoxedPtr == IntPtr.Zero || nullableKlass == IntPtr.Zero) return false;
            NativeFieldDesc hasF, valF;
            if (!TryFindNullableFields(GetDeclaredFields(nullableKlass), out hasF, out valF)) return false;
            return TryReadNullableFromMemory(structOrBoxedPtr, hasF, valF, isBoxedObject, out hasValue, out value);
        }

        public static bool TryWriteNativeNullable(IntPtr structOrBoxedPtr, IntPtr nullableKlass, bool isBoxedObject, bool hasValue, object value)
        {
            if (structOrBoxedPtr == IntPtr.Zero || nullableKlass == IntPtr.Zero) return false;
            NativeFieldDesc hasF, valF;
            if (!TryFindNullableFields(GetDeclaredFields(nullableKlass), out hasF, out valF)) return false;
            return TryWriteNullableToMemory(structOrBoxedPtr, hasF, valF, isBoxedObject, hasValue, value);
        }

        // Direct native memory reader for boxed Il2CppSystem.Nullable<T> objects (bypasses Il2CppInterop PointerToValueGeneric double-boxing bug in get_value()).
        public static bool TryUnwrapBoxedNullable(object value, out object innerValue, out Type innerType, out bool hasValue)
        {
            innerValue = null;
            innerType = null;
            hasValue = false;
            var native = value as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return false;
            var klass = GetObjectClass(native.Pointer);
            if (klass == IntPtr.Zero || !IsNullableClassName(GetClassName(klass, true))) return false;
            object rawInner;
            if (!TryReadNativeNullable(native.Pointer, klass, true, out hasValue, out rawInner)) return false;
            innerType = NullableValue.UnderlyingType(value.GetType());
            if (hasValue && rawInner != null && innerType != null)
                rawInner = CoerceNativeScalarForExpectedType(rawInner, innerType);
            innerValue = hasValue ? rawInner : null;
            return true;
        }

        public static bool TryReadField(IntPtr objPtr, NativeFieldDesc field, out object value)
        {
            value = null;
            if (field == null || field.FieldPtr == IntPtr.Zero) return false;
            if (field.IsStatic)
            {
                if (field.DeclaringClass == IntPtr.Zero || !IsClassInitialized(field.DeclaringClass)) return false;
            }
            else if (objPtr == IntPtr.Zero)
            {
                return false;
            }

            try
            {
                int eff = EffectiveTypeEnum(field.TypeEnum, field.IsEnum, field.EnumUnderlyingTypeEnum);
                if (IsPrimitiveTypeEnum(eff))
                {
                    byte* buf = stackalloc byte[16];
                    if (field.IsStatic) IL2CPP.il2cpp_field_static_get_value(field.FieldPtr, buf);
                    else IL2CPP.il2cpp_field_get_value(objPtr, field.FieldPtr, buf);
                    return TryReadPrimitiveAtAddress((IntPtr)buf, eff, out value);
                }

                if (field.TypeEnum == IL2CPP_TYPE_STRING)
                {
                    IntPtr strPtr = IntPtr.Zero;
                    if (field.IsStatic) IL2CPP.il2cpp_field_static_get_value(field.FieldPtr, &strPtr);
                    else IL2CPP.il2cpp_field_get_value(objPtr, field.FieldPtr, &strPtr);
                    value = strPtr == IntPtr.Zero ? null : IL2CPP.Il2CppStringToManaged(strPtr);
                    return true;
                }

                if (IsReferenceFieldType(field.TypeEnum, field.IsValueType))
                {
                    IntPtr refPtr = IntPtr.Zero;
                    if (field.IsStatic) IL2CPP.il2cpp_field_static_get_value(field.FieldPtr, &refPtr);
                    else IL2CPP.il2cpp_field_get_value(objPtr, field.FieldPtr, &refPtr);
                    value = refPtr == IntPtr.Zero ? null : (object)refPtr;
                    return true;
                }

                if ((field.TypeEnum == IL2CPP_TYPE_VALUETYPE || field.TypeEnum == IL2CPP_TYPE_GENERICINST)
                    && field.IsValueType && field.FieldClass != IntPtr.Zero
                    && IsNullableClassName(GetClassName(field.FieldClass, true)))
                {
                    bool hasVal;
                    object innerVal;
                    if (!field.IsStatic)
                    {
                        if (!TryReadNativeNullable(IntPtr.Add(objPtr, field.Offset), field.FieldClass, false, out hasVal, out innerVal))
                            return false;
                        value = hasVal ? innerVal : null;
                        return true;
                    }
                    uint align = 0;
                    int sz = IL2CPP.il2cpp_class_value_size(field.FieldClass, ref align);
                    if (sz <= 0 || sz > 64) return false;
                    byte* sbuf = stackalloc byte[sz];
                    IL2CPP.il2cpp_field_static_get_value(field.FieldPtr, sbuf);
                    if (!TryReadNativeNullable((IntPtr)sbuf, field.FieldClass, false, out hasVal, out innerVal))
                        return false;
                    value = hasVal ? innerVal : null;
                    return true;
                }

                return false;
            }
            catch { return false; }
        }

        public static bool TryWriteField(IntPtr objPtr, NativeFieldDesc field, object value)
        {
            if (field == null || field.FieldPtr == IntPtr.Zero) return false;
            if (field.IsStatic)
            {
                if (field.DeclaringClass == IntPtr.Zero || !IsClassInitialized(field.DeclaringClass)) return false;
            }
            else if (objPtr == IntPtr.Zero)
            {
                return false;
            }

            try
            {
                int eff = EffectiveTypeEnum(field.TypeEnum, field.IsEnum, field.EnumUnderlyingTypeEnum);
                if (IsPrimitiveTypeEnum(eff))
                {
                    byte* buf = stackalloc byte[16];
                    if (!TryWritePrimitiveAtAddress((IntPtr)buf, eff, value)) return false;
                    if (field.IsStatic) IL2CPP.il2cpp_field_static_set_value(field.FieldPtr, buf);
                    else IL2CPP.il2cpp_field_set_value(objPtr, field.FieldPtr, buf);
                    return true;
                }

                // IL2CPP Field::SetValue / StaticSetValue takes Il2CppObject* directly (NOT Il2CppObject**) for reference types!
                if (field.TypeEnum == IL2CPP_TYPE_STRING)
                {
                    IntPtr strPtr = value == null
                        ? IntPtr.Zero
                        : IL2CPP.ManagedStringToIl2Cpp(value as string ?? Convert.ToString(value, CultureInfo.InvariantCulture));
                    if (field.IsStatic) IL2CPP.il2cpp_field_static_set_value(field.FieldPtr, (void*)strPtr);
                    else IL2CPP.il2cpp_field_set_value(objPtr, field.FieldPtr, (void*)strPtr);
                    return true;
                }

                if (IsReferenceFieldType(field.TypeEnum, field.IsValueType))
                {
                    IntPtr refPtr;
                    if (value == null) refPtr = IntPtr.Zero;
                    else if (value is IntPtr) refPtr = (IntPtr)value;
                    else if (value is Il2CppObjectBase)
                    {
                        var b = (Il2CppObjectBase)value;
                        if (b.WasCollected) return false;
                        refPtr = b.Pointer;
                    }
                    else return false;
                    if (field.IsStatic) IL2CPP.il2cpp_field_static_set_value(field.FieldPtr, (void*)refPtr);
                    else IL2CPP.il2cpp_field_set_value(objPtr, field.FieldPtr, (void*)refPtr);
                    return true;
                }

                if ((field.TypeEnum == IL2CPP_TYPE_VALUETYPE || field.TypeEnum == IL2CPP_TYPE_GENERICINST)
                    && field.IsValueType && field.FieldClass != IntPtr.Zero
                    && IsNullableClassName(GetClassName(field.FieldClass, true)))
                {
                    bool hasVal = value != null;
                    object innerVal = value;
                    if (value != null && NullableValue.IsIl2CppNullableType(value.GetType()))
                    {
                        object uVal; Type uType; bool uHas;
                        if (NullableValue.TryUnwrap(value, value.GetType(), out uVal, out uType, out uHas))
                        {
                            hasVal = uHas;
                            innerVal = uVal;
                        }
                    }
                    if (!field.IsStatic)
                        return TryWriteNativeNullable(IntPtr.Add(objPtr, field.Offset), field.FieldClass, false, hasVal, innerVal);
                    uint align = 0;
                    int sz = IL2CPP.il2cpp_class_value_size(field.FieldClass, ref align);
                    if (sz <= 0 || sz > 64) return false;
                    byte* sbuf = stackalloc byte[sz];
                    for (int i = 0; i < sz; ++i) sbuf[i] = 0;
                    if (!TryWriteNativeNullable((IntPtr)sbuf, field.FieldClass, false, hasVal, innerVal))
                        return false;
                    IL2CPP.il2cpp_field_static_set_value(field.FieldPtr, sbuf);
                    return true;
                }

                return false;
            }
            catch { return false; }
        }

        // ------------------------------------------------------------------
        // Native array, List<T>, and Dictionary<K,V> direct memory readers
        // ------------------------------------------------------------------

        private static bool TryReadSlotAtAddress(
            IntPtr slotPtr,
            int typeEnum,
            IntPtr slotClass,
            bool isEnum,
            int enumBase,
            bool isValueType,
            out object value)
        {
            value = null;
            if (slotPtr == IntPtr.Zero) return false;
            int eff = EffectiveTypeEnum(typeEnum, isEnum, enumBase);
            if (IsPrimitiveTypeEnum(eff))
                return TryReadPrimitiveAtAddress(slotPtr, eff, out value);
            if (typeEnum == IL2CPP_TYPE_STRING)
            {
                IntPtr strPtr = *(IntPtr*)slotPtr;
                value = strPtr == IntPtr.Zero ? null : IL2CPP.Il2CppStringToManaged(strPtr);
                return true;
            }
            if (!isValueType)
            {
                IntPtr refPtr = *(IntPtr*)slotPtr;
                value = refPtr == IntPtr.Zero ? null : (object)refPtr;
                return true;
            }
            if (slotClass != IntPtr.Zero && IsNullableClassName(GetClassName(slotClass, true)))
            {
                bool hasVal;
                object innerVal;
                if (!TryReadNativeNullable(slotPtr, slotClass, false, out hasVal, out innerVal))
                    return false;
                value = hasVal ? innerVal : null;
                return true;
            }
            if (slotClass != IntPtr.Zero)
            {
                try
                {
                    var boxed = IL2CPP.il2cpp_value_box(slotClass, slotPtr);
                    value = boxed == IntPtr.Zero ? null : (object)boxed;
                    return true;
                }
                catch { return false; }
            }
            return false;
        }

        private static int ResolveArrayElementSize(IntPtr arrayKlass, IntPtr elemKlass, bool elemIsValueType)
        {
            int size = 0;
            try { size = IL2CPP.il2cpp_array_element_size(arrayKlass); } catch { }
            if (size <= 0 && elemKlass != IntPtr.Zero)
            {
                try { size = IL2CPP.il2cpp_class_array_element_size(elemKlass); } catch { }
            }
            if (size <= 0)
            {
                if (!elemIsValueType) return IntPtr.Size;
                uint align = 0;
                try { size = IL2CPP.il2cpp_class_value_size(elemKlass, ref align); } catch { }
            }
            return size;
        }

        public static bool TryReadNativeArray(IntPtr arrayPtr, out List<object> items, int maxItems)
        {
            items = null;
            if (arrayPtr == IntPtr.Zero || maxItems <= 0) return false;
            try
            {
                var arrayKlass = GetObjectClass(arrayPtr);
                if (arrayKlass == IntPtr.Zero) return false;
                var elemKlass = IL2CPP.il2cpp_class_get_element_class(arrayKlass);
                if (elemKlass == IntPtr.Zero) return false;

                uint rawLen = IL2CPP.il2cpp_array_length(arrayPtr);
                int count = (int)Math.Min(rawLen, (uint)maxItems);
                items = new List<object>(count);
                if (count == 0) return true;

                bool elemIsValueType = IL2CPP.il2cpp_class_is_valuetype(elemKlass);
                bool elemIsEnum = IL2CPP.il2cpp_class_is_enum(elemKlass);
                int enumBase = elemIsEnum ? GetEnumUnderlyingTypeEnum(elemKlass) : 0;
                var elemTypePtr = IL2CPP.il2cpp_class_get_type(elemKlass);
                int elemTypeEnum = elemTypePtr != IntPtr.Zero ? IL2CPP.il2cpp_type_get_type(elemTypePtr) : (elemIsValueType ? IL2CPP_TYPE_VALUETYPE : IL2CPP_TYPE_CLASS);
                int elemSize = ResolveArrayElementSize(arrayKlass, elemKlass, elemIsValueType);
                if (elemSize <= 0) return false;

                IntPtr dataStart = IntPtr.Add(arrayPtr, ArrayHeaderSize);
                for (int i = 0; i < count; ++i)
                {
                    IntPtr slot = IntPtr.Add(dataStart, i * elemSize);
                    object elemVal;
                    if (!TryReadSlotAtAddress(slot, elemTypeEnum, elemKlass, elemIsEnum, enumBase, elemIsValueType, out elemVal))
                        elemVal = null;
                    items.Add(elemVal);
                }
                return true;
            }
            catch
            {
                items = null;
                return false;
            }
        }

        public static bool TryReadNativeList(IntPtr listPtr, out List<object> items, int maxItems)
        {
            items = null;
            if (listPtr == IntPtr.Zero || maxItems <= 0) return false;
            try
            {
                var klass = GetObjectClass(listPtr);
                if (klass == IntPtr.Zero) return false;
                var fields = GetFields(klass, true, false);
                NativeFieldDesc itemsField, sizeField;
                if (!TryFindListFields(fields, out itemsField, out sizeField)) return false;

                object sizeObj;
                if (!TryReadField(listPtr, sizeField, out sizeObj) || sizeObj == null) return false;
                int size = Convert.ToInt32(sizeObj, CultureInfo.InvariantCulture);
                if (size <= 0)
                {
                    items = new List<object>();
                    return true;
                }

                object itemsArrObj;
                if (!TryReadField(listPtr, itemsField, out itemsArrObj)) return false;
                if (!(itemsArrObj is IntPtr) || (IntPtr)itemsArrObj == IntPtr.Zero)
                {
                    items = new List<object>();
                    return true;
                }

                return TryReadNativeArray((IntPtr)itemsArrObj, out items, Math.Min(size, maxItems));
            }
            catch
            {
                items = null;
                return false;
            }
        }

        public static bool TryGetNativeCollectionCount(IntPtr objPtr, out int count)
        {
            count = 0;
            if (objPtr == IntPtr.Zero) return false;
            try
            {
                var klass = GetObjectClass(objPtr);
                if (klass == IntPtr.Zero) return false;
                var fields = GetFields(klass, true, false);

                NativeFieldDesc itemsField, sizeField;
                if (TryFindListFields(fields, out itemsField, out sizeField))
                {
                    object sizeObj;
                    if (TryReadField(objPtr, sizeField, out sizeObj) && sizeObj != null)
                    {
                        count = Math.Max(0, Convert.ToInt32(sizeObj, CultureInfo.InvariantCulture));
                        return true;
                    }
                }

                NativeFieldDesc entriesField, countField, freeCountField;
                if (TryFindDictionaryFields(fields, out entriesField, out countField, out freeCountField))
                {
                    object countObj;
                    if (TryReadField(objPtr, countField, out countObj) && countObj != null)
                    {
                        int rawCount = Convert.ToInt32(countObj, CultureInfo.InvariantCulture);
                        int freeCount = 0;
                        object freeObj;
                        if (freeCountField != null && TryReadField(objPtr, freeCountField, out freeObj) && freeObj != null)
                            freeCount = Convert.ToInt32(freeObj, CultureInfo.InvariantCulture);
                        count = ComputeLiveDictionaryCount(rawCount, freeCount);
                        return true;
                    }
                }

                var full = GetClassName(klass, true);
                if (!String.IsNullOrEmpty(full) && full.EndsWith("[]", StringComparison.Ordinal))
                {
                    count = (int)IL2CPP.il2cpp_array_length(objPtr);
                    return true;
                }
                return false;
            }
            catch { return false; }
        }

        public static bool TryReadNativeDictionary(IntPtr dictPtr, out List<KeyValuePair<object, object>> entries, int maxEntries)
        {
            entries = null;
            if (dictPtr == IntPtr.Zero || maxEntries <= 0) return false;
            try
            {
                var klass = GetObjectClass(dictPtr);
                if (klass == IntPtr.Zero) return false;
                var fields = GetFields(klass, true, false);
                NativeFieldDesc entriesField, countField;
                if (!TryFindDictionaryFields(fields, out entriesField, out countField)) return false;

                object countObj;
                if (!TryReadField(dictPtr, countField, out countObj) || countObj == null) return false;
                int count = Convert.ToInt32(countObj, CultureInfo.InvariantCulture);
                if (count <= 0)
                {
                    entries = new List<KeyValuePair<object, object>>();
                    return true;
                }

                object entriesArrObj;
                if (!TryReadField(dictPtr, entriesField, out entriesArrObj)) return false;
                if (!(entriesArrObj is IntPtr) || (IntPtr)entriesArrObj == IntPtr.Zero)
                {
                    entries = new List<KeyValuePair<object, object>>();
                    return true;
                }

                IntPtr arrPtr = (IntPtr)entriesArrObj;
                var arrKlass = GetObjectClass(arrPtr);
                if (arrKlass == IntPtr.Zero) return false;
                var entryKlass = IL2CPP.il2cpp_class_get_element_class(arrKlass);
                if (entryKlass == IntPtr.Zero) return false;

                var entryFields = GetDeclaredFields(entryKlass);
                NativeFieldDesc hashF, nextF, keyF, valF;
                if (!TryFindDictionaryEntryFields(entryFields, out hashF, out nextF, out keyF, out valF)) return false;

                int entrySize = ResolveArrayElementSize(arrKlass, entryKlass, true);
                if (entrySize <= 0) return false;

                int arrLen = (int)IL2CPP.il2cpp_array_length(arrPtr);
                int limit = Math.Min(count, arrLen);
                int hashOff = ComputeFieldOffset(hashF.Offset, false);
                int nextOff = nextF != null ? ComputeFieldOffset(nextF.Offset, false) : -1;
                int keyOff = ComputeFieldOffset(keyF.Offset, false);
                int valOff = ComputeFieldOffset(valF.Offset, false);
                if (hashOff < 0 || keyOff < 0 || valOff < 0) return false;

                entries = new List<KeyValuePair<object, object>>(Math.Min(limit, maxEntries));
                IntPtr dataStart = IntPtr.Add(arrPtr, ArrayHeaderSize);
                for (int i = 0; i < limit && entries.Count < maxEntries; ++i)
                {
                    IntPtr entryPtr = IntPtr.Add(dataStart, i * entrySize);
                    int hashSigned = *(int*)IntPtr.Add(entryPtr, hashOff);
                    int nextVal = nextOff >= 0 ? *(int*)IntPtr.Add(entryPtr, nextOff) : -1;
                    if (!IsDictionaryEntryActive(hashF.TypeEnum, hashSigned, nextVal)) continue;

                    object keyVal;
                    if (!TryReadSlotAtAddress(IntPtr.Add(entryPtr, keyOff), keyF.TypeEnum, keyF.FieldClass, keyF.IsEnum, keyF.EnumUnderlyingTypeEnum, keyF.IsValueType, out keyVal))
                        continue;
                    object valVal;
                    if (!TryReadSlotAtAddress(IntPtr.Add(entryPtr, valOff), valF.TypeEnum, valF.FieldClass, valF.IsEnum, valF.EnumUnderlyingTypeEnum, valF.IsValueType, out valVal))
                        valVal = null;
                    entries.Add(new KeyValuePair<object, object>(keyVal, valVal));
                }
                return true;
            }
            catch
            {
                entries = null;
                return false;
            }
        }
    }
}
