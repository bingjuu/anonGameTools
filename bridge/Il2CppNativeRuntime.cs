using System;
using System.Collections.Generic;
using System.Globalization;
using Il2CppInterop.Runtime.InteropTypes;

namespace UnityTools
{
    // Single facade for all native IL2CPP C API metadata inspection and data read/write.
    // Delegates runtime P/Invoke metadata queries to Il2CppMetadataReader and direct memory/collection I/O to Il2CppNativeCollections.
    // Makes zero direct calls into [Il2Cppmscorlib] and never triggers dormant .cctor initializers.
    public static class Il2CppNativeRuntime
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

        public static bool TryFindVersionField(NativeFieldDesc[] fields, out NativeFieldDesc versionField)
        {
            versionField = null;
            if (fields == null || fields.Length == 0) return false;
            for (int i = 0; i < fields.Length; ++i)
            {
                var f = fields[i];
                if (f == null || f.IsStatic || String.IsNullOrEmpty(f.Name)) continue;
                if (String.Equals(f.Name, "_version", StringComparison.Ordinal) || String.Equals(f.Name, "version", StringComparison.Ordinal))
                {
                    versionField = f;
                    return true;
                }
            }
            return false;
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

        public static bool IsDictionaryEntryActive(int hashCodeTypeEnum, int hashCodeSigned, int nextVal)
        {
            if (hashCodeTypeEnum == IL2CPP_TYPE_U4)
                return nextVal >= -1;
            return hashCodeSigned >= 0;
        }

        public static bool TryReadPrimitiveAtAddress(IntPtr addr, int typeEnum, out object value)
        {
            return SafeNativeMemory.TryReadScalar(addr, typeEnum, out value);
        }

        public static bool TryWritePrimitiveAtAddress(IntPtr addr, int typeEnum, object value)
        {
            if (addr == IntPtr.Zero || value == null) return false;
            byte[] encoded;
            if (!SafeNativeMemory.TryEncodeScalar(typeEnum, value, out encoded) || encoded == null || encoded.Length == 0)
                return false;
            return SafeNativeMemory.TryWriteBytes(addr, encoded, encoded.Length);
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
            IntPtr hasAddr, valAddr;
            if (!SafeNativeMemory.TryAddOffsetChecked(ptr, hasOff, out hasAddr)) return false;
            if (!SafeNativeMemory.TryAddOffsetChecked(ptr, valOff, out valAddr)) return false;
            object hasObj;
            if (!TryReadPrimitiveAtAddress(hasAddr, IL2CPP_TYPE_BOOLEAN, out hasObj)) return false;
            hasValue = (bool)hasObj;
            if (!hasValue) return true;
            int eff = EffectiveTypeEnum(valueField.TypeEnum, valueField.IsEnum, valueField.EnumUnderlyingTypeEnum);
            if (!IsPrimitiveTypeEnum(eff)) return false;
            return TryReadPrimitiveAtAddress(valAddr, eff, out value);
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
            IntPtr hasAddr, valAddr;
            if (!SafeNativeMemory.TryAddOffsetChecked(ptr, hasOff, out hasAddr)) return false;
            if (!SafeNativeMemory.TryAddOffsetChecked(ptr, valOff, out valAddr)) return false;
            int eff = EffectiveTypeEnum(valueField.TypeEnum, valueField.IsEnum, valueField.EnumUnderlyingTypeEnum);
            if (!IsPrimitiveTypeEnum(eff)) return false;

            if (!hasValue)
            {
                if (!TryWritePrimitiveAtAddress(hasAddr, IL2CPP_TYPE_BOOLEAN, false)) return false;
                TryWritePrimitiveAtAddress(valAddr, eff, 0);
                return true;
            }
            if (value == null) return false;
            if (!TryWritePrimitiveAtAddress(valAddr, eff, value)) return false;
            return TryWritePrimitiveAtAddress(hasAddr, IL2CPP_TYPE_BOOLEAN, true);
        }

        // ------------------------------------------------------------------
        // Facade forwarding to Il2CppMetadataReader & Il2CppNativeCollections
        // ------------------------------------------------------------------

        public static IntPtr GetObjectClass(IntPtr objPtr) { return Il2CppMetadataReader.GetObjectClass(objPtr); }
        public static string GetClassName(IntPtr klass, bool fullName) { return Il2CppMetadataReader.GetClassName(klass, fullName); }
        public static string GetObjectTypeName(Il2CppObjectBase obj, bool fullName) { return Il2CppMetadataReader.GetObjectTypeName(obj, fullName); }
        public static bool IsGameClass(IntPtr klass) { return Il2CppMetadataReader.IsGameClass(klass); }
        public static bool IsGameObject(Il2CppObjectBase obj) { return Il2CppMetadataReader.IsGameObject(obj); }
        public static bool IsClassInitialized(IntPtr klass) { return Il2CppMetadataReader.IsClassInitialized(klass); }
        public static IntPtr FindNativeClass(Type type) { return Il2CppMetadataReader.FindNativeClass(type); }
        public static bool IsStaticClassReady(Type type) { return Il2CppMetadataReader.IsStaticClassReady(type); }
        public static NativeFieldDesc[] GetFields(IntPtr klass, bool includeBase, bool staticOnly) { return Il2CppMetadataReader.GetFields(klass, includeBase, staticOnly); }
        public static bool TryFindField(IntPtr klass, string name, bool staticOnly, out NativeFieldDesc field) { return Il2CppMetadataReader.TryFindField(klass, name, staticOnly, out field); }
        public static bool TryFindFieldByPtr(NativeFieldDesc[] fields, IntPtr fieldPtr, bool staticOnly, out NativeFieldDesc field) { return Il2CppMetadataReader.TryFindFieldByPtr(fields, fieldPtr, staticOnly, out field); }
        public static bool TryFindFieldByPtr(IntPtr klass, IntPtr fieldPtr, bool staticOnly, out NativeFieldDesc field) { return Il2CppMetadataReader.TryFindFieldByPtr(klass, fieldPtr, staticOnly, out field); }

        public static bool TryReadNativeNullable(IntPtr structOrBoxedPtr, IntPtr nullableKlass, bool isBoxedObject, out bool hasValue, out object value) { return Il2CppNativeCollections.TryReadNativeNullable(structOrBoxedPtr, nullableKlass, isBoxedObject, out hasValue, out value); }
        public static bool TryWriteNativeNullable(IntPtr structOrBoxedPtr, IntPtr nullableKlass, bool isBoxedObject, bool hasValue, object value) { return Il2CppNativeCollections.TryWriteNativeNullable(structOrBoxedPtr, nullableKlass, isBoxedObject, hasValue, value); }
        public static bool TryUnwrapBoxedNullable(object value, out object innerValue, out Type innerType, out bool hasValue) { return Il2CppNativeCollections.TryUnwrapBoxedNullable(value, out innerValue, out innerType, out hasValue); }
        public static bool TryReadField(IntPtr objPtr, NativeFieldDesc field, out object value) { return Il2CppNativeCollections.TryReadField(objPtr, field, out value); }
        public static bool TryWriteField(IntPtr objPtr, NativeFieldDesc field, object value) { return Il2CppNativeCollections.TryWriteField(objPtr, field, value); }
        public static bool TryReadNativeArray(IntPtr arrayPtr, out List<object> items, int maxItems) { return Il2CppNativeCollections.TryReadNativeArray(arrayPtr, out items, maxItems); }
        public static bool TryReadNativeArraySlice(IntPtr dataStart, int count, int elemSize, int elemTypeEnum, IntPtr elemKlass, bool elemIsEnum, int enumBase, bool elemIsValueType, out List<object> items) { return Il2CppNativeCollections.TryReadNativeArraySlice(dataStart, count, elemSize, elemTypeEnum, elemKlass, elemIsEnum, enumBase, elemIsValueType, out items); }
        public static bool TryReadNativeList(IntPtr listPtr, out List<object> items, int maxItems) { return Il2CppNativeCollections.TryReadNativeList(listPtr, out items, maxItems); }
        public static bool TryGetNativeCollectionCount(IntPtr objPtr, out int count) { return Il2CppNativeCollections.TryGetNativeCollectionCount(objPtr, out count); }
        public static bool TryReadNativeDictionary(IntPtr dictPtr, out List<KeyValuePair<object, object>> entries, int maxEntries) { return Il2CppNativeCollections.TryReadNativeDictionary(dictPtr, out entries, maxEntries); }
        public static bool TryReadNativeArrayPage(IntPtr arrayPtr, int startIndex, int pageSize, string expectedVersionTag, out List<object> items, out int nextIndex, out bool hasNextPage, out int totalKnown, out bool staleCursor) { return Il2CppNativeCollections.TryReadNativeArrayPage(arrayPtr, startIndex, pageSize, expectedVersionTag, out items, out nextIndex, out hasNextPage, out totalKnown, out staleCursor); }
        public static bool TryReadNativeListPage(IntPtr listPtr, int startIndex, int pageSize, string expectedVersionTag, out List<object> items, out int nextIndex, out bool hasNextPage, out int version, out int totalKnown, out bool staleCursor) { return Il2CppNativeCollections.TryReadNativeListPage(listPtr, startIndex, pageSize, expectedVersionTag, out items, out nextIndex, out hasNextPage, out version, out totalKnown, out staleCursor); }
        public static bool TryReadNativeDictionaryPage(IntPtr dictPtr, int startSlot, int pageSize, string expectedVersionTag, out List<KeyValuePair<object, object>> entries, out int nextEntrySlot, out bool hasNextPage, out int version, out int totalKnown, out bool staleCursor) { return Il2CppNativeCollections.TryReadNativeDictionaryPage(dictPtr, startSlot, pageSize, expectedVersionTag, out entries, out nextEntrySlot, out hasNextPage, out version, out totalKnown, out staleCursor); }
        public static bool TryReadNativeDictionarySlice(
            IntPtr dataStart, int entryCount, int maxEntries, int entrySize,
            int hashOff, int hashTypeEnum, int nextOff,
            int keyOff, int keyTypeEnum, IntPtr keyClass, bool keyIsEnum, int keyEnumBase, bool keyIsValueType,
            int valOff, int valTypeEnum, IntPtr valClass, bool valIsEnum, int valEnumBase, bool valIsValueType,
            out List<KeyValuePair<object, object>> entries)
        {
            return Il2CppNativeCollections.TryReadNativeDictionarySlice(
                dataStart, entryCount, maxEntries, entrySize,
                hashOff, hashTypeEnum, nextOff,
                keyOff, keyTypeEnum, keyClass, keyIsEnum, keyEnumBase, keyIsValueType,
                valOff, valTypeEnum, valClass, valIsEnum, valEnumBase, valIsValueType,
                out entries);
        }
    }
}
