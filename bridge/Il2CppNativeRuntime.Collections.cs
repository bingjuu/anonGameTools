using System;
using System.Collections.Generic;
using System.Globalization;
using Il2CppInterop.Runtime;
using Il2CppInterop.Runtime.InteropTypes;

namespace UnityTools
{
    public static unsafe partial class Il2CppNativeRuntime
    {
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
