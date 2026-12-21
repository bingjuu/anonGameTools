using System;
using System.Collections.Generic;
using System.Globalization;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Il2CppInterop.Runtime;
using Il2CppInterop.Runtime.InteropTypes;

namespace UnityTools
{
    // 原生 IL2CPP 字段/Nullable<T>/数组/List<T>/Dictionary<K,V> 安全直读直写器（零 [Il2Cppmscorlib] 调用，零裸指针解引用）。
    // 所有 T1/T2 读路径经由 SafeNativeMemory (ReadProcessMemory) 批量切片读取；T3 写路径仅允许主线程持有有效引用时执行。
    public static unsafe class Il2CppNativeCollections
    {
        private const int BulkChunkBytes = 65536;

        internal static bool TryReadNativeNullable(IntPtr structOrBoxedPtr, IntPtr nullableKlass, bool isBoxedObject, out bool hasValue, out object value)
        {
            hasValue = false;
            value = null;
            if (structOrBoxedPtr == IntPtr.Zero || !SafeNativeMemory.IsValidReadableKlass(nullableKlass)) return false;
            Il2CppNativeRuntime.NativeFieldDesc hasF, valF;
            if (!Il2CppNativeRuntime.TryFindNullableFields(Il2CppMetadataReader.GetDeclaredFields(nullableKlass), out hasF, out valF)) return false;
            return Il2CppNativeRuntime.TryReadNullableFromMemory(structOrBoxedPtr, hasF, valF, isBoxedObject, out hasValue, out value);
        }

        private static bool TryReadNativeNullableFromBuffer(byte[] buf, int baseOffset, IntPtr nullableKlass, bool isBoxedObject, out bool hasValue, out object value)
        {
            hasValue = false;
            value = null;
            if (buf == null || baseOffset < 0 || baseOffset >= buf.Length || !SafeNativeMemory.IsValidReadableKlass(nullableKlass)) return false;
            Il2CppNativeRuntime.NativeFieldDesc hasF, valF;
            if (!Il2CppNativeRuntime.TryFindNullableFields(Il2CppMetadataReader.GetDeclaredFields(nullableKlass), out hasF, out valF)) return false;
            int hasOff = Il2CppNativeRuntime.ComputeFieldOffset(hasF.Offset, isBoxedObject);
            int valOff = Il2CppNativeRuntime.ComputeFieldOffset(valF.Offset, isBoxedObject);
            if (hasOff < 0 || hasOff > buf.Length - 1 - baseOffset || valOff < 0 || valOff > buf.Length - baseOffset) return false;
            object hasObj;
            if (!SafeNativeMemory.TryReadScalarFromBuffer(buf, baseOffset + hasOff, Il2CppNativeRuntime.IL2CPP_TYPE_BOOLEAN, out hasObj)) return false;
            hasValue = (bool)hasObj;
            if (!hasValue) return true;
            int eff = Il2CppNativeRuntime.EffectiveTypeEnum(valF.TypeEnum, valF.IsEnum, valF.EnumUnderlyingTypeEnum);
            if (!Il2CppNativeRuntime.IsPrimitiveTypeEnum(eff)) return false;
            return SafeNativeMemory.TryReadScalarFromBuffer(buf, baseOffset + valOff, eff, out value);
        }

        public static bool TryWriteNativeNullableFieldsToBuffer(byte[] buf, int baseOffset, int hasOff, int valOff, int valEffTypeEnum, bool hasValue, object value)
        {
            if (buf == null || baseOffset < 0 || baseOffset >= buf.Length) return false;
            if (hasOff < 0 || hasOff > buf.Length - 1 - baseOffset) return false;
            if (valOff < 0 || valOff > buf.Length - baseOffset) return false;
            if (!Il2CppNativeRuntime.IsPrimitiveTypeEnum(valEffTypeEnum)) return false;

            if (!hasValue)
            {
                buf[baseOffset + hasOff] = 0;
                return true;
            }
            if (value == null) return false;
            byte[] encoded;
            if (!SafeNativeMemory.TryEncodeScalar(valEffTypeEnum, value, out encoded) || encoded == null) return false;
            if (encoded.Length > buf.Length - (baseOffset + valOff)) return false;
            Buffer.BlockCopy(encoded, 0, buf, baseOffset + valOff, encoded.Length);
            buf[baseOffset + hasOff] = 1;
            return true;
        }

        private static bool TryWriteNativeNullableToBuffer(byte[] buf, int baseOffset, IntPtr nullableKlass, bool isBoxedObject, bool hasValue, object value)
        {
            if (buf == null || !SafeNativeMemory.IsValidReadableKlass(nullableKlass)) return false;
            Il2CppNativeRuntime.NativeFieldDesc hasF, valF;
            if (!Il2CppNativeRuntime.TryFindNullableFields(Il2CppMetadataReader.GetDeclaredFields(nullableKlass), out hasF, out valF)) return false;
            int hasOff = Il2CppNativeRuntime.ComputeFieldOffset(hasF.Offset, isBoxedObject);
            int valOff = Il2CppNativeRuntime.ComputeFieldOffset(valF.Offset, isBoxedObject);
            int eff = Il2CppNativeRuntime.EffectiveTypeEnum(valF.TypeEnum, valF.IsEnum, valF.EnumUnderlyingTypeEnum);
            return TryWriteNativeNullableFieldsToBuffer(buf, baseOffset, hasOff, valOff, eff, hasValue, value);
        }

        internal static bool TryWriteNativeNullable(IntPtr structOrBoxedPtr, IntPtr nullableKlass, bool isBoxedObject, bool hasValue, object value)
        {
            if (structOrBoxedPtr == IntPtr.Zero || !SafeNativeMemory.IsValidReadableKlass(nullableKlass)) return false;
            Il2CppNativeRuntime.NativeFieldDesc hasF, valF;
            if (!Il2CppNativeRuntime.TryFindNullableFields(Il2CppMetadataReader.GetDeclaredFields(nullableKlass), out hasF, out valF)) return false;
            return Il2CppNativeRuntime.TryWriteNullableToMemory(structOrBoxedPtr, hasF, valF, isBoxedObject, hasValue, value);
        }

        internal static bool TryUnwrapBoxedNullable(object value, out object innerValue, out Type innerType, out bool hasValue)
        {
            innerValue = null;
            innerType = null;
            hasValue = false;
            var native = value as Il2CppObjectBase;
            if (native == null || native.WasCollected || native.Pointer == IntPtr.Zero) return false;
            var klass = Il2CppMetadataReader.GetObjectClass(native.Pointer);
            if (klass == IntPtr.Zero || !Il2CppNativeRuntime.IsNullableClassName(Il2CppMetadataReader.GetClassName(klass, true))) return false;
            object rawInner;
            if (!TryReadNativeNullable(native.Pointer, klass, true, out hasValue, out rawInner)) return false;
            innerType = NullableValue.UnderlyingType(value.GetType());
            if (hasValue && rawInner != null && innerType != null)
                rawInner = Il2CppNativeRuntime.CoerceNativeScalarForExpectedType(rawInner, innerType);
            innerValue = hasValue ? rawInner : null;
            return true;
        }

        internal static bool TryReadField(IntPtr objPtr, Il2CppNativeRuntime.NativeFieldDesc field, out object value)
        {
            value = null;
            if (field == null || field.FieldPtr == IntPtr.Zero) return false;
            if (field.IsStatic)
            {
                if (field.DeclaringClass == IntPtr.Zero || !Il2CppMetadataReader.IsClassInitialized(field.DeclaringClass)) return false;
            }
            else
            {
                IntPtr objKlass;
                if (!SafeNativeMemory.IsValidReadableObjectAndKlass(objPtr, out objKlass)) return false;
            }

            try
            {
                int eff = Il2CppNativeRuntime.EffectiveTypeEnum(field.TypeEnum, field.IsEnum, field.EnumUnderlyingTypeEnum);
                if (Il2CppNativeRuntime.IsPrimitiveTypeEnum(eff))
                {
                    if (!field.IsStatic && field.Offset >= 0)
                    {
                        IntPtr fieldAddr;
                        if (SafeNativeMemory.TryAddOffsetChecked(objPtr, field.Offset, out fieldAddr))
                            return SafeNativeMemory.TryReadScalar(fieldAddr, eff, out value);
                    }
                    byte[] buf = new byte[16];
                    fixed (byte* p = buf)
                    {
                        if (field.IsStatic) IL2CPP.il2cpp_field_static_get_value(field.FieldPtr, p);
                        else IL2CPP.il2cpp_field_get_value(objPtr, field.FieldPtr, p);
                    }
                    return SafeNativeMemory.TryReadScalarFromBuffer(buf, 0, eff, out value);
                }

                if (field.TypeEnum == Il2CppNativeRuntime.IL2CPP_TYPE_STRING)
                {
                    IntPtr strPtr;
                    if (!TryReadFieldPointer(objPtr, field, out strPtr)) return false;
                    if (strPtr == IntPtr.Zero)
                    {
                        value = null;
                        return true;
                    }
                    string str;
                    if (!SafeNativeMemory.TryReadIl2CppString(strPtr, out str)) return false;
                    value = str;
                    return true;
                }

                if (Il2CppNativeRuntime.IsReferenceFieldType(field.TypeEnum, field.IsValueType))
                {
                    IntPtr refPtr;
                    if (!TryReadFieldPointer(objPtr, field, out refPtr)) return false;
                    value = refPtr == IntPtr.Zero ? null : (object)refPtr;
                    return true;
                }

                if ((field.TypeEnum == Il2CppNativeRuntime.IL2CPP_TYPE_VALUETYPE || field.TypeEnum == Il2CppNativeRuntime.IL2CPP_TYPE_GENERICINST)
                    && field.IsValueType && field.FieldClass != IntPtr.Zero
                    && Il2CppNativeRuntime.IsNullableClassName(Il2CppMetadataReader.GetClassName(field.FieldClass, true)))
                {
                    bool hasVal;
                    object innerVal;
                    if (!field.IsStatic)
                    {
                        IntPtr fieldAddr;
                        if (!SafeNativeMemory.TryAddOffsetChecked(objPtr, field.Offset, out fieldAddr)) return false;
                        if (!TryReadNativeNullable(fieldAddr, field.FieldClass, false, out hasVal, out innerVal))
                            return false;
                        value = hasVal ? innerVal : null;
                        return true;
                    }
                    if (!SafeNativeMemory.IsValidReadableFullKlassStruct(field.FieldClass)) return false;
                    uint align = 0;
                    int sz = IL2CPP.il2cpp_class_value_size(field.FieldClass, ref align);
                    if (sz <= 0 || sz > 64) return false;
                    byte[] sbuf = new byte[sz];
                    fixed (byte* p = sbuf)
                    {
                        IL2CPP.il2cpp_field_static_get_value(field.FieldPtr, p);
                    }
                    if (!TryReadNativeNullableFromBuffer(sbuf, 0, field.FieldClass, false, out hasVal, out innerVal))
                        return false;
                    value = hasVal ? innerVal : null;
                    return true;
                }

                return false;
            }
            catch { return false; }
        }

        private static bool TryReadFieldPointer(IntPtr objPtr, Il2CppNativeRuntime.NativeFieldDesc field, out IntPtr ptrValue)
        {
            ptrValue = IntPtr.Zero;
            if (!field.IsStatic && field.Offset >= 0)
            {
                IntPtr fieldAddr;
                if (SafeNativeMemory.TryAddOffsetChecked(objPtr, field.Offset, out fieldAddr))
                    return SafeNativeMemory.TryReadIntPtr(fieldAddr, out ptrValue);
            }
            byte[] buf = new byte[IntPtr.Size];
            fixed (byte* p = buf)
            {
                if (field.IsStatic) IL2CPP.il2cpp_field_static_get_value(field.FieldPtr, p);
                else IL2CPP.il2cpp_field_get_value(objPtr, field.FieldPtr, p);
            }
            ptrValue = SafeNativeMemory.ReadIntPtrFromBuffer(buf, 0);
            return true;
        }

        // T3 write path: caller MUST execute strictly on Unity main thread holding a validated live reference.
        internal static bool TryWriteField(IntPtr objPtr, Il2CppNativeRuntime.NativeFieldDesc field, object value)
        {
            if (field == null || field.FieldPtr == IntPtr.Zero) return false;
            if (field.IsStatic)
            {
                if (field.DeclaringClass == IntPtr.Zero || !Il2CppMetadataReader.IsClassInitialized(field.DeclaringClass)) return false;
            }
            else
            {
                IntPtr objKlass;
                if (!SafeNativeMemory.IsValidReadableObjectAndKlass(objPtr, out objKlass)) return false;
            }

            try
            {
                int eff = Il2CppNativeRuntime.EffectiveTypeEnum(field.TypeEnum, field.IsEnum, field.EnumUnderlyingTypeEnum);
                if (Il2CppNativeRuntime.IsPrimitiveTypeEnum(eff))
                {
                    byte[] encoded;
                    if (!SafeNativeMemory.TryEncodeScalar(eff, value, out encoded) || encoded == null || encoded.Length == 0)
                        return false;
                    byte[] buf = new byte[16];
                    Buffer.BlockCopy(encoded, 0, buf, 0, encoded.Length);
                    fixed (byte* p = buf)
                    {
                        if (field.IsStatic) IL2CPP.il2cpp_field_static_set_value(field.FieldPtr, p);
                        else IL2CPP.il2cpp_field_set_value(objPtr, field.FieldPtr, p);
                    }
                    return true;
                }

                if (field.TypeEnum == Il2CppNativeRuntime.IL2CPP_TYPE_STRING)
                {
                    IntPtr strPtr = value == null
                        ? IntPtr.Zero
                        : IL2CPP.ManagedStringToIl2Cpp(value as string ?? Convert.ToString(value, CultureInfo.InvariantCulture));
                    if (field.IsStatic) IL2CPP.il2cpp_field_static_set_value(field.FieldPtr, (void*)strPtr);
                    else IL2CPP.il2cpp_field_set_value(objPtr, field.FieldPtr, (void*)strPtr);
                    return true;
                }

                if (Il2CppNativeRuntime.IsReferenceFieldType(field.TypeEnum, field.IsValueType))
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

                if ((field.TypeEnum == Il2CppNativeRuntime.IL2CPP_TYPE_VALUETYPE || field.TypeEnum == Il2CppNativeRuntime.IL2CPP_TYPE_GENERICINST)
                    && field.IsValueType && field.FieldClass != IntPtr.Zero
                    && Il2CppNativeRuntime.IsNullableClassName(Il2CppMetadataReader.GetClassName(field.FieldClass, true)))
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
                    {
                        IntPtr fieldAddr;
                        if (!SafeNativeMemory.TryAddOffsetChecked(objPtr, field.Offset, out fieldAddr)) return false;
                        return TryWriteNativeNullable(fieldAddr, field.FieldClass, false, hasVal, innerVal);
                    }
                    if (!SafeNativeMemory.IsValidReadableFullKlassStruct(field.FieldClass)) return false;
                    uint align = 0;
                    int sz = IL2CPP.il2cpp_class_value_size(field.FieldClass, ref align);
                    if (sz <= 0 || sz > 64) return false;
                    byte[] sbuf = new byte[sz];
                    if (!TryWriteNativeNullableToBuffer(sbuf, 0, field.FieldClass, false, hasVal, innerVal))
                        return false;
                    fixed (byte* p = sbuf)
                    {
                        IL2CPP.il2cpp_field_static_set_value(field.FieldPtr, p);
                    }
                    return true;
                }

                return false;
            }
            catch { return false; }
        }

        private static bool TryDecodeSlotFromSlice(
            byte[] slice,
            int offsetInSlice,
            int typeEnum,
            IntPtr slotClass,
            bool isEnum,
            int enumBase,
            bool isValueType,
            out object value)
        {
            value = null;
            if (slice == null || offsetInSlice < 0 || offsetInSlice >= slice.Length) return false;
            int eff = Il2CppNativeRuntime.EffectiveTypeEnum(typeEnum, isEnum, enumBase);
            if (Il2CppNativeRuntime.IsPrimitiveTypeEnum(eff))
                return SafeNativeMemory.TryReadScalarFromBuffer(slice, offsetInSlice, eff, out value);

            if (typeEnum == Il2CppNativeRuntime.IL2CPP_TYPE_STRING)
            {
                if (IntPtr.Size > slice.Length - offsetInSlice) return false;
                IntPtr strPtr = SafeNativeMemory.ReadIntPtrFromBuffer(slice, offsetInSlice);
                if (strPtr == IntPtr.Zero)
                {
                    value = null;
                    return true;
                }
                string str;
                if (!SafeNativeMemory.TryReadIl2CppString(strPtr, out str)) return false;
                value = str;
                return true;
            }

            if (!isValueType)
            {
                if (IntPtr.Size > slice.Length - offsetInSlice) return false;
                IntPtr refPtr = SafeNativeMemory.ReadIntPtrFromBuffer(slice, offsetInSlice);
                value = refPtr == IntPtr.Zero ? null : (object)refPtr;
                return true;
            }

            if (slotClass != IntPtr.Zero && Il2CppNativeRuntime.IsNullableClassName(Il2CppMetadataReader.GetClassName(slotClass, true)))
            {
                bool hasVal;
                object innerVal;
                if (TryReadNativeNullableFromBuffer(slice, offsetInSlice, slotClass, false, out hasVal, out innerVal))
                {
                    value = hasVal ? innerVal : null;
                    return true;
                }
                return false;
            }

            if (slotClass != IntPtr.Zero && SafeNativeMemory.IsValidReadableFullKlassStruct(slotClass))
                return TryBoxValueTypeSlot(slotClass, slice, offsetInSlice, out value);
            return false;
        }

        public static bool IsValidSliceSpan(int sliceLength, int offsetInSlice, int valueSize)
        {
            if (sliceLength <= 0 || offsetInSlice < 0 || offsetInSlice > sliceLength || valueSize <= 0 || valueSize > sliceLength - offsetInSlice)
                return false;
            return true;
        }

        [MethodImpl(MethodImplOptions.NoInlining)]
        private static bool TryBoxValueTypeSlot(IntPtr slotClass, byte[] slice, int offsetInSlice, out object value)
        {
            value = null;
            if (slice == null || offsetInSlice < 0 || offsetInSlice >= slice.Length) return false;
            if (!SafeNativeMemory.IsValidReadableFullKlassStruct(slotClass)) return false;
            uint align = 0;
            int valueSize = 0;
            try { valueSize = IL2CPP.il2cpp_class_value_size(slotClass, ref align); }
            catch { return false; }
            if (!IsValidSliceSpan(slice.Length, offsetInSlice, valueSize)) return false;
            var pin = GCHandle.Alloc(slice, GCHandleType.Pinned);
            try
            {
                IntPtr pinnedSlotAddr = Marshal.UnsafeAddrOfPinnedArrayElement(slice, offsetInSlice);
                var boxed = IL2CPP.il2cpp_value_box(slotClass, pinnedSlotAddr);
                value = boxed == IntPtr.Zero ? null : (object)boxed;
                return true;
            }
            catch { return false; }
            finally
            {
                pin.Free();
            }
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

        internal static bool TryReadNativeArraySlice(
            IntPtr dataStart,
            int count,
            int elemSize,
            int elemTypeEnum,
            IntPtr elemKlass,
            bool elemIsEnum,
            int enumBase,
            bool elemIsValueType,
            out List<object> items)
        {
            return TryReadNativeArraySliceRange(dataStart, 0, count, elemSize, elemTypeEnum, elemKlass, elemIsEnum, enumBase, elemIsValueType, out items);
        }

        internal static bool TryReadNativeArraySliceRange(
            IntPtr dataStart,
            int startIndex,
            int count,
            int elemSize,
            int elemTypeEnum,
            IntPtr elemKlass,
            bool elemIsEnum,
            int enumBase,
            bool elemIsValueType,
            out List<object> items)
        {
            items = null;
            if (dataStart == IntPtr.Zero || startIndex < 0 || count < 0 || elemSize <= 0) return false;
            items = new List<object>(count);
            if (count == 0) return true;

            try
            {
                int itemsPerChunk = Math.Max(1, BulkChunkBytes / elemSize);
                int read = 0;
                while (read < count)
                {
                    int batch = Math.Min(count - read, itemsPerChunk);
                    long byteOff = checked(((long)startIndex + read) * (long)elemSize);
                    long chunkBytesLong = checked((long)batch * (long)elemSize);
                    if (chunkBytesLong <= 0 || chunkBytesLong > SafeNativeMemory.MaxSliceBytes) return false;

                    IntPtr chunkAddr;
                    if (!SafeNativeMemory.TryAddOffsetChecked(dataStart, byteOff, out chunkAddr)) return false;

                    byte[] slice = SafeNativeMemory.TryReadSlice(chunkAddr, (int)chunkBytesLong);
                    if (slice == null) return false;

                    for (int k = 0; k < batch; ++k)
                    {
                        int slotOff = k * elemSize;
                        object elemVal;
                        if (!TryDecodeSlotFromSlice(slice, slotOff, elemTypeEnum, elemKlass, elemIsEnum, enumBase, elemIsValueType, out elemVal))
                            elemVal = null;
                        items.Add(elemVal);
                    }
                    read += batch;
                }
                return true;
            }
            catch
            {
                items = null;
                return false;
            }
        }

        public static bool IsVersionTagStale(string expectedVersionTag, string actualVersionTag)
        {
            return expectedVersionTag != null
                && !String.Equals(actualVersionTag, expectedVersionTag, StringComparison.Ordinal);
        }

        internal static bool TryReadNativeArray(IntPtr arrayPtr, out List<object> items, int maxItems)
        {
            int nextIndex, totalKnown;
            bool hasNext, stale;
            return TryReadNativeArrayPage(arrayPtr, 0, maxItems, null, out items, out nextIndex, out hasNext, out totalKnown, out stale);
        }

        internal static bool TryReadNativeArrayPage(
            IntPtr arrayPtr,
            int startIndex,
            int pageSize,
            string expectedVersionTag,
            out List<object> items,
            out int nextIndex,
            out bool hasNextPage,
            out int totalKnown,
            out bool staleCursor)
        {
            items = null;
            nextIndex = startIndex;
            hasNextPage = false;
            totalKnown = -1;
            staleCursor = false;
            if (arrayPtr == IntPtr.Zero || startIndex < 0 || pageSize <= 0) return false;
            try
            {
                var arrayKlass = Il2CppMetadataReader.GetObjectClass(arrayPtr);
                if (!SafeNativeMemory.IsValidReadableFullKlassStruct(arrayKlass)) return false;
                byte[] arrHdr = new byte[Il2CppNativeRuntime.ArrayHeaderSize];
                if (!SafeNativeMemory.TryReadBytes(arrayPtr, arrHdr, arrHdr.Length)) return false;

                var elemKlass = IL2CPP.il2cpp_class_get_element_class(arrayKlass);
                if (!SafeNativeMemory.IsValidReadableFullKlassStruct(elemKlass)) return false;

                ulong rawLen = IL2CPP.il2cpp_array_length(arrayPtr);
                int total = rawLen > (ulong)int.MaxValue ? int.MaxValue : (int)rawLen;
                totalKnown = total;
                if (IsVersionTagStale(expectedVersionTag, "v" + total + "_" + total))
                {
                    staleCursor = true;
                    return false;
                }
                if (startIndex >= total)
                {
                    items = new List<object>(0);
                    nextIndex = total;
                    hasNextPage = false;
                    return true;
                }
                int count = Math.Min(total - startIndex, pageSize);

                bool elemIsValueType = IL2CPP.il2cpp_class_is_valuetype(elemKlass);
                bool elemIsEnum = IL2CPP.il2cpp_class_is_enum(elemKlass);
                int enumBase = elemIsEnum ? Il2CppMetadataReader.GetEnumUnderlyingTypeEnum(elemKlass) : 0;
                var elemTypePtr = IL2CPP.il2cpp_class_get_type(elemKlass);
                int elemTypeEnum = elemTypePtr != IntPtr.Zero
                    ? IL2CPP.il2cpp_type_get_type(elemTypePtr)
                    : (elemIsValueType ? Il2CppNativeRuntime.IL2CPP_TYPE_VALUETYPE : Il2CppNativeRuntime.IL2CPP_TYPE_CLASS);
                int elemSize = ResolveArrayElementSize(arrayKlass, elemKlass, elemIsValueType);
                if (elemSize <= 0) return false;

                IntPtr dataStart;
                if (!SafeNativeMemory.TryAddOffsetChecked(arrayPtr, Il2CppNativeRuntime.ArrayHeaderSize, out dataStart))
                    return false;
                if (!TryReadNativeArraySliceRange(dataStart, startIndex, count, elemSize, elemTypeEnum, elemKlass, elemIsEnum, enumBase, elemIsValueType, out items))
                    return false;
                nextIndex = startIndex + items.Count;
                hasNextPage = nextIndex < total;
                return true;
            }
            catch
            {
                items = null;
                return false;
            }
        }

        internal static bool TryReadNativeList(IntPtr listPtr, out List<object> items, int maxItems)
        {
            int nextIndex, version, totalKnown;
            bool hasNext, stale;
            return TryReadNativeListPage(listPtr, 0, maxItems, null, out items, out nextIndex, out hasNext, out version, out totalKnown, out stale);
        }

        internal static bool TryReadNativeListPage(
            IntPtr listPtr,
            int startIndex,
            int pageSize,
            string expectedVersionTag,
            out List<object> items,
            out int nextIndex,
            out bool hasNextPage,
            out int version,
            out int totalKnown,
            out bool staleCursor)
        {
            items = null;
            nextIndex = startIndex;
            hasNextPage = false;
            version = 0;
            totalKnown = -1;
            staleCursor = false;
            if (listPtr == IntPtr.Zero || startIndex < 0 || pageSize <= 0) return false;
            try
            {
                var klass = Il2CppMetadataReader.GetObjectClass(listPtr);
                if (klass == IntPtr.Zero) return false;
                var fields = Il2CppMetadataReader.GetFields(klass, true, false);
                Il2CppNativeRuntime.NativeFieldDesc itemsField, sizeField;
                if (!Il2CppNativeRuntime.TryFindListFields(fields, out itemsField, out sizeField)) return false;

                Il2CppNativeRuntime.NativeFieldDesc versionField;
                object verObj;
                if (Il2CppNativeRuntime.TryFindVersionField(fields, out versionField)
                    && TryReadField(listPtr, versionField, out verObj) && verObj != null)
                    version = Convert.ToInt32(verObj, CultureInfo.InvariantCulture);

                object sizeObj;
                if (!TryReadField(listPtr, sizeField, out sizeObj) || sizeObj == null) return false;
                int size = Math.Max(0, Convert.ToInt32(sizeObj, CultureInfo.InvariantCulture));
                totalKnown = size;
                if (IsVersionTagStale(expectedVersionTag, "v" + version + "_" + size))
                {
                    staleCursor = true;
                    return false;
                }
                if (size <= 0 || startIndex >= size)
                {
                    items = new List<object>();
                    nextIndex = size;
                    hasNextPage = false;
                    return true;
                }

                object itemsArrObj;
                if (!TryReadField(listPtr, itemsField, out itemsArrObj)) return false;
                if (!(itemsArrObj is IntPtr) || (IntPtr)itemsArrObj == IntPtr.Zero)
                {
                    items = new List<object>();
                    nextIndex = size;
                    hasNextPage = false;
                    return true;
                }

                int take = Math.Min(size - startIndex, pageSize);
                int arrNext, arrTotal;
                bool arrHasNext, arrStale;
                if (!TryReadNativeArrayPage((IntPtr)itemsArrObj, startIndex, take, null, out items, out arrNext, out arrHasNext, out arrTotal, out arrStale))
                    return false;
                nextIndex = startIndex + items.Count;
                hasNextPage = nextIndex < size;
                return true;
            }
            catch
            {
                items = null;
                return false;
            }
        }

        internal static bool TryGetNativeCollectionCount(IntPtr objPtr, out int count)
        {
            count = 0;
            if (objPtr == IntPtr.Zero) return false;
            try
            {
                var klass = Il2CppMetadataReader.GetObjectClass(objPtr);
                if (klass == IntPtr.Zero) return false;
                var fields = Il2CppMetadataReader.GetFields(klass, true, false);

                Il2CppNativeRuntime.NativeFieldDesc itemsField, sizeField;
                if (Il2CppNativeRuntime.TryFindListFields(fields, out itemsField, out sizeField))
                {
                    object sizeObj;
                    if (TryReadField(objPtr, sizeField, out sizeObj) && sizeObj != null)
                    {
                        count = Math.Max(0, Convert.ToInt32(sizeObj, CultureInfo.InvariantCulture));
                        return true;
                    }
                }

                Il2CppNativeRuntime.NativeFieldDesc entriesField, countField, freeCountField;
                if (Il2CppNativeRuntime.TryFindDictionaryFields(fields, out entriesField, out countField, out freeCountField))
                {
                    object countObj;
                    if (TryReadField(objPtr, countField, out countObj) && countObj != null)
                    {
                        int rawCount = Convert.ToInt32(countObj, CultureInfo.InvariantCulture);
                        int freeCount = 0;
                        object freeObj;
                        if (freeCountField != null && TryReadField(objPtr, freeCountField, out freeObj) && freeObj != null)
                            freeCount = Convert.ToInt32(freeObj, CultureInfo.InvariantCulture);
                        count = Il2CppNativeRuntime.ComputeLiveDictionaryCount(rawCount, freeCount);
                        return true;
                    }
                }

                var full = Il2CppMetadataReader.GetClassName(klass, true);
                if (!String.IsNullOrEmpty(full) && full.EndsWith("[]", StringComparison.Ordinal))
                {
                    byte[] arrHdr = new byte[Il2CppNativeRuntime.ArrayHeaderSize];
                    if (!SafeNativeMemory.TryReadBytes(objPtr, arrHdr, arrHdr.Length)) return false;
                    ulong rawLen = IL2CPP.il2cpp_array_length(objPtr);
                    count = rawLen > (ulong)int.MaxValue ? int.MaxValue : (int)rawLen;
                    return true;
                }
                return false;
            }
            catch { return false; }
        }

        public static bool TryReadNativeDictionarySlice(
            IntPtr dataStart,
            int entryCount,
            int maxEntries,
            int entrySize,
            int hashOff,
            int hashTypeEnum,
            int nextOff,
            int keyOff,
            int keyTypeEnum,
            IntPtr keyClass,
            bool keyIsEnum,
            int keyEnumBase,
            bool keyIsValueType,
            int valOff,
            int valTypeEnum,
            IntPtr valClass,
            bool valIsEnum,
            int valEnumBase,
            bool valIsValueType,
            out List<KeyValuePair<object, object>> entries)
        {
            int nextSlot;
            bool hasNext;
            return TryReadNativeDictionarySlice(
                dataStart, entryCount, 0, maxEntries, entrySize,
                hashOff, hashTypeEnum, nextOff,
                keyOff, keyTypeEnum, keyClass, keyIsEnum, keyEnumBase, keyIsValueType,
                valOff, valTypeEnum, valClass, valIsEnum, valEnumBase, valIsValueType,
                out entries, out nextSlot, out hasNext);
        }

        // O(pageSize) native dictionary slice starting directly at startSlot (never rescans from slot 0).
        // Peeks 1 active entry past maxEntries to compute exact hasNextPage and nextEntrySlot.
        public static bool TryReadNativeDictionarySlice(
            IntPtr dataStart,
            int entryCount,
            int startSlot,
            int maxEntries,
            int entrySize,
            int hashOff,
            int hashTypeEnum,
            int nextOff,
            int keyOff,
            int keyTypeEnum,
            IntPtr keyClass,
            bool keyIsEnum,
            int keyEnumBase,
            bool keyIsValueType,
            int valOff,
            int valTypeEnum,
            IntPtr valClass,
            bool valIsEnum,
            int valEnumBase,
            bool valIsValueType,
            out List<KeyValuePair<object, object>> entries,
            out int nextEntrySlot,
            out bool hasNextPage)
        {
            entries = null;
            nextEntrySlot = Math.Max(0, startSlot);
            hasNextPage = false;
            if (dataStart == IntPtr.Zero || entryCount < 0 || startSlot < 0 || maxEntries <= 0 || entrySize <= 0) return false;
            if (hashOff < 0 || entrySize < 4 || hashOff > entrySize - 4) return false;
            if (nextOff >= 0 && (entrySize < 4 || nextOff > entrySize - 4)) return false;
            if (keyOff < 0 || keyOff >= entrySize || valOff < 0 || valOff >= entrySize) return false;

            entries = new List<KeyValuePair<object, object>>(Math.Min(Math.Max(0, entryCount - startSlot), maxEntries));
            if (entryCount == 0 || startSlot >= entryCount)
            {
                nextEntrySlot = entryCount;
                hasNextPage = false;
                return true;
            }

            try
            {
                int entriesPerChunk = Math.Max(1, BulkChunkBytes / entrySize);
                int idx = startSlot;
                while (idx < entryCount)
                {
                    int remainingNeeded = (maxEntries - entries.Count) + 1;
                    int targetBatch = Math.Max(64, Math.Min(entriesPerChunk, remainingNeeded * 2));
                    int batch = Math.Min(entryCount - idx, Math.Min(entriesPerChunk, targetBatch));
                    long byteOff = checked((long)idx * (long)entrySize);
                    long chunkBytesLong = checked((long)batch * (long)entrySize);
                    if (chunkBytesLong <= 0 || chunkBytesLong > SafeNativeMemory.MaxSliceBytes) return false;

                    IntPtr chunkAddr;
                    if (!SafeNativeMemory.TryAddOffsetChecked(dataStart, byteOff, out chunkAddr)) return false;

                    byte[] slice = SafeNativeMemory.TryReadSlice(chunkAddr, (int)chunkBytesLong);
                    if (slice == null) return false;

                    for (int k = 0; k < batch; ++k)
                    {
                        int slotIndex = idx + k;
                        int baseOff = k * entrySize;
                        int hashSigned = SafeNativeMemory.ReadInt32FromBuffer(slice, baseOff + hashOff);
                        int nextVal = nextOff >= 0 ? SafeNativeMemory.ReadInt32FromBuffer(slice, baseOff + nextOff) : -1;
                        if (!Il2CppNativeRuntime.IsDictionaryEntryActive(hashTypeEnum, hashSigned, nextVal)) continue;

                        if (entries.Count >= maxEntries)
                        {
                            nextEntrySlot = slotIndex;
                            hasNextPage = true;
                            return true;
                        }

                        object keyVal;
                        if (!TryDecodeSlotFromSlice(slice, baseOff + keyOff, keyTypeEnum, keyClass, keyIsEnum, keyEnumBase, keyIsValueType, out keyVal))
                            continue;
                        object valVal;
                        if (!TryDecodeSlotFromSlice(slice, baseOff + valOff, valTypeEnum, valClass, valIsEnum, valEnumBase, valIsValueType, out valVal))
                            valVal = null;
                        entries.Add(new KeyValuePair<object, object>(keyVal, valVal));
                    }
                    idx += batch;
                }
                nextEntrySlot = entryCount;
                hasNextPage = false;
                return true;
            }
            catch
            {
                entries = null;
                return false;
            }
        }

        internal static bool TryReadNativeDictionary(IntPtr dictPtr, out List<KeyValuePair<object, object>> entries, int maxEntries)
        {
            int nextSlot, version, totalKnown;
            bool hasNext, stale;
            return TryReadNativeDictionaryPage(dictPtr, 0, maxEntries, null, out entries, out nextSlot, out hasNext, out version, out totalKnown, out stale);
        }

        internal static bool TryReadNativeDictionaryPage(
            IntPtr dictPtr,
            int startSlot,
            int pageSize,
            string expectedVersionTag,
            out List<KeyValuePair<object, object>> entries,
            out int nextEntrySlot,
            out bool hasNextPage,
            out int version,
            out int totalKnown,
            out bool staleCursor)
        {
            entries = null;
            nextEntrySlot = Math.Max(0, startSlot);
            hasNextPage = false;
            version = 0;
            totalKnown = -1;
            staleCursor = false;
            if (dictPtr == IntPtr.Zero || startSlot < 0 || pageSize <= 0) return false;
            try
            {
                var klass = Il2CppMetadataReader.GetObjectClass(dictPtr);
                if (klass == IntPtr.Zero) return false;
                var fields = Il2CppMetadataReader.GetFields(klass, true, false);
                Il2CppNativeRuntime.NativeFieldDesc entriesField, countField, freeCountField;
                if (!Il2CppNativeRuntime.TryFindDictionaryFields(fields, out entriesField, out countField, out freeCountField)) return false;

                Il2CppNativeRuntime.NativeFieldDesc versionField;
                object verObj;
                if (Il2CppNativeRuntime.TryFindVersionField(fields, out versionField)
                    && TryReadField(dictPtr, versionField, out verObj) && verObj != null)
                    version = Convert.ToInt32(verObj, CultureInfo.InvariantCulture);

                object countObj;
                if (!TryReadField(dictPtr, countField, out countObj) || countObj == null) return false;
                int count = Convert.ToInt32(countObj, CultureInfo.InvariantCulture);
                int freeCount = 0;
                object freeObj;
                if (freeCountField != null && TryReadField(dictPtr, freeCountField, out freeObj) && freeObj != null)
                    freeCount = Convert.ToInt32(freeObj, CultureInfo.InvariantCulture);
                totalKnown = Il2CppNativeRuntime.ComputeLiveDictionaryCount(count, freeCount);

                if (IsVersionTagStale(expectedVersionTag, "v" + version + "_" + totalKnown))
                {
                    staleCursor = true;
                    return false;
                }

                if (count <= 0 || startSlot >= count)
                {
                    entries = new List<KeyValuePair<object, object>>();
                    nextEntrySlot = Math.Max(0, count);
                    hasNextPage = false;
                    return true;
                }

                object entriesArrObj;
                if (!TryReadField(dictPtr, entriesField, out entriesArrObj)) return false;
                if (!(entriesArrObj is IntPtr) || (IntPtr)entriesArrObj == IntPtr.Zero)
                {
                    entries = new List<KeyValuePair<object, object>>();
                    nextEntrySlot = count;
                    hasNextPage = false;
                    return true;
                }

                IntPtr arrPtr = (IntPtr)entriesArrObj;
                var arrKlass = Il2CppMetadataReader.GetObjectClass(arrPtr);
                if (!SafeNativeMemory.IsValidReadableFullKlassStruct(arrKlass)) return false;
                byte[] arrHdr = new byte[Il2CppNativeRuntime.ArrayHeaderSize];
                if (!SafeNativeMemory.TryReadBytes(arrPtr, arrHdr, arrHdr.Length)) return false;

                var entryKlass = IL2CPP.il2cpp_class_get_element_class(arrKlass);
                if (!SafeNativeMemory.IsValidReadableFullKlassStruct(entryKlass)) return false;

                var entryFields = Il2CppMetadataReader.GetDeclaredFields(entryKlass);
                Il2CppNativeRuntime.NativeFieldDesc hashF, nextF, keyF, valF;
                if (!Il2CppNativeRuntime.TryFindDictionaryEntryFields(entryFields, out hashF, out nextF, out keyF, out valF)) return false;

                int entrySize = ResolveArrayElementSize(arrKlass, entryKlass, true);
                if (entrySize <= 0) return false;

                ulong arrLen = IL2CPP.il2cpp_array_length(arrPtr);
                ulong limitU = Math.Min((ulong)(uint)count, arrLen);
                int limit = limitU > (ulong)int.MaxValue ? int.MaxValue : (int)limitU;
                int hashOff = Il2CppNativeRuntime.ComputeFieldOffset(hashF.Offset, false);
                int nextOff = nextF != null ? Il2CppNativeRuntime.ComputeFieldOffset(nextF.Offset, false) : -1;
                int keyOff = Il2CppNativeRuntime.ComputeFieldOffset(keyF.Offset, false);
                int valOff = Il2CppNativeRuntime.ComputeFieldOffset(valF.Offset, false);
                if (hashOff < 0 || keyOff < 0 || valOff < 0) return false;

                IntPtr dataStart;
                if (!SafeNativeMemory.TryAddOffsetChecked(arrPtr, Il2CppNativeRuntime.ArrayHeaderSize, out dataStart))
                    return false;

                return TryReadNativeDictionarySlice(
                    dataStart, limit, startSlot, pageSize, entrySize,
                    hashOff, hashF.TypeEnum, nextOff,
                    keyOff, keyF.TypeEnum, keyF.FieldClass, keyF.IsEnum, keyF.EnumUnderlyingTypeEnum, keyF.IsValueType,
                    valOff, valF.TypeEnum, valF.FieldClass, valF.IsEnum, valF.EnumUnderlyingTypeEnum, valF.IsValueType,
                    out entries, out nextEntrySlot, out hasNextPage);
            }
            catch
            {
                entries = null;
                return false;
            }
        }
    }
}
