using System;
using System.Globalization;
using System.Linq;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    internal static class NumericValue
    {
        public static decimal ParseDecimalExact(string text)
        {
            if (String.IsNullOrWhiteSpace(text)) throw new FormatException("invalid-decimal");
            var raw = text.Trim();
            var mantissa = raw;
            var exponent = 0;
            var exponentIndex = raw.IndexOfAny(new[] { 'e', 'E' });
            if (exponentIndex >= 0)
            {
                mantissa = raw.Substring(0, exponentIndex);
                if (!Int32.TryParse(raw.Substring(exponentIndex + 1), NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out exponent))
                    throw new FormatException("invalid-decimal");
            }
            if (mantissa.StartsWith("+") || mantissa.StartsWith("-")) mantissa = mantissa.Substring(1);
            var dot = mantissa.IndexOf('.');
            var fractional = dot < 0 ? 0 : mantissa.Length - dot - 1;
            var digits = dot < 0 ? mantissa : mantissa.Remove(dot, 1);
            if (digits.Length == 0 || digits.Any(c => c < '0' || c > '9')) throw new FormatException("invalid-decimal");
            digits = digits.TrimStart('0');
            if (digits.Length == 0) return 0m;
            long scale = (long)fractional - exponent;
            while (scale > 0 && digits.EndsWith("0", StringComparison.Ordinal))
            {
                digits = digits.Substring(0, digits.Length - 1);
                --scale;
            }
            if (scale < 0)
            {
                if (digits.Length - scale > 29) throw new OverflowException("decimal-overflow");
                digits += new string('0', (int)-scale);
                scale = 0;
            }
            const string maximumCoefficient = "79228162514264337593543950335";
            if (scale > 28 || digits.Length > maximumCoefficient.Length
                || (digits.Length == maximumCoefficient.Length && String.CompareOrdinal(digits, maximumCoefficient) > 0))
                throw new OverflowException("decimal-precision-loss");
            decimal result;
            if (!Decimal.TryParse(raw, NumberStyles.Float, CultureInfo.InvariantCulture, out result))
                throw new OverflowException("decimal-overflow");
            return result;
        }
    }

    // System.Nullable<T> 与 Il2CppSystem.Nullable<T> 统一解包（ValueSearch / StatFinder / ProgressionInspector / Il2CppObjectAccess 共用）
    public static class NullableValue
    {
        public delegate bool BoxedNullableUnwrapper(object value, out object innerValue, out Type innerType, out bool hasValue);
        public static BoxedNullableUnwrapper NativeBoxedUnwrapper;

        private const BindingFlags InstanceFlags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;

        public static bool IsPlainScalar(Type type)
        {
            if (type == null) return false;
            return (type.IsPrimitive && type != typeof(IntPtr) && type != typeof(UIntPtr))
                || type.IsEnum || type == typeof(string) || type == typeof(decimal);
        }

        public static bool IsInlinePreviewType(Type declaredType)
        {
            if (declaredType == null) return false;
            var inner = UnderlyingType(declaredType) ?? declaredType;
            return IsPlainScalar(inner);
        }

        public static JSONNode FormatInlinePreview(object rawValue, Type declaredType, int maxStringLength = 80)
        {
            object inner;
            Type innerType;
            bool hasVal;
            if (TryUnwrap(rawValue, declaredType, out inner, out innerType, out hasVal))
            {
                if (!hasVal || inner == null) return JSONNull.CreateOrGet();
                rawValue = inner;
            }
            if (rawValue == null) return JSONNull.CreateOrGet();
            if (rawValue is bool) return new JSONBool((bool)rawValue);
            var str = rawValue as string;
            if (str != null)
            {
                if (maxStringLength > 0 && str.Length > maxStringLength)
                    str = str.Substring(0, maxStringLength) + "...";
                return new JSONString(str);
            }
            if (rawValue is char) return new JSONString(((char)rawValue).ToString());
            var actualType = rawValue.GetType();
            if (actualType.IsEnum) return new JSONString(Convert.ToString(rawValue, CultureInfo.InvariantCulture));
            if (rawValue is decimal) return new JSONString(((decimal)rawValue).ToString(CultureInfo.InvariantCulture));
            if (rawValue is long)
            {
                var l = (long)rawValue;
                if (l > 9007199254740991L || l < -9007199254740991L)
                    return new JSONString(l.ToString(CultureInfo.InvariantCulture));
                return new JSONNumber((double)l);
            }
            if (rawValue is ulong)
            {
                var ul = (ulong)rawValue;
                if (ul > 9007199254740991UL)
                    return new JSONString(ul.ToString(CultureInfo.InvariantCulture));
                return new JSONNumber((double)ul);
            }
            if (rawValue is float)
            {
                var f = (float)rawValue;
                if (Single.IsNaN(f) || Single.IsInfinity(f))
                    return new JSONString(f.ToString(CultureInfo.InvariantCulture));
                return new JSONNumber((double)f);
            }
            if (rawValue is double)
            {
                var d = (double)rawValue;
                if (Double.IsNaN(d) || Double.IsInfinity(d))
                    return new JSONString(d.ToString(CultureInfo.InvariantCulture));
                return new JSONNumber(d);
            }
            if (actualType.IsPrimitive)
                return new JSONNumber(Convert.ToDouble(rawValue, CultureInfo.InvariantCulture));
            return new JSONString(Convert.ToString(rawValue, CultureInfo.InvariantCulture) ?? "");
        }

        public static bool IsIl2CppNullableType(Type type)
        {
            if (type == null || !type.IsGenericType || type.IsGenericTypeDefinition) return false;
            if (Nullable.GetUnderlyingType(type) != null) return false;
            var full = type.FullName ?? "";
            if (full.StartsWith("Il2CppSystem.Nullable`1", StringComparison.Ordinal)) return true;
            if (type.Name != "Nullable`1") return false;
            var has = (MemberInfo)type.GetProperty("hasValue", InstanceFlags)
                ?? (MemberInfo)type.GetProperty("has_value", InstanceFlags)
                ?? (MemberInfo)type.GetProperty("HasValue", InstanceFlags)
                ?? (MemberInfo)type.GetField("hasValue", InstanceFlags)
                ?? (MemberInfo)type.GetField("has_value", InstanceFlags);
            var val = (MemberInfo)type.GetProperty("value", InstanceFlags)
                ?? (MemberInfo)type.GetProperty("Value", InstanceFlags)
                ?? (MemberInfo)type.GetField("value", InstanceFlags);
            return has != null && val != null;
        }

        public static Type UnderlyingType(Type type)
        {
            if (type == null) return null;
            var sys = Nullable.GetUnderlyingType(type);
            if (sys != null) return sys;
            if (IsIl2CppNullableType(type))
            {
                var args = type.GetGenericArguments();
                if (args.Length == 1) return args[0];
            }
            return null;
        }

        public static bool IsNullableType(Type type)
        {
            return UnderlyingType(type) != null;
        }

        // 返回 true 表示类型/值是 Nullable 包装器：hasValue==false 时 innerValue==null；hasValue==true 时返回解包后的值与内层类型
        public static bool TryUnwrap(object value, Type declaredType, out object innerValue, out Type innerType, out bool hasValue)
        {
            innerValue = null;
            innerType = null;
            hasValue = false;

            var sysUnderlying = declaredType != null ? Nullable.GetUnderlyingType(declaredType) : null;
            if (sysUnderlying != null)
            {
                innerType = sysUnderlying;
                if (value == null) return true;
                innerValue = value;
                hasValue = true;
                return true;
            }

            var actualType = value != null ? value.GetType() : declaredType;
            if (actualType == null || !IsIl2CppNullableType(actualType)) return false;

            var args = actualType.GetGenericArguments();
            if (args.Length != 1) return false;
            innerType = args[0];
            if (value == null) return true;

            // IL2CPP 托管侧 Il2CppSystem.Nullable<T>.get_value() 会经 PointerToValueGeneric 双重装箱损坏值类型；
            // 优先走原生内存直读钩子，彻底绕过 get_value()。
            var nativeUnwrapper = NativeBoxedUnwrapper;
            if (nativeUnwrapper != null)
            {
                object nativeInner;
                Type nativeInnerType;
                bool nativeHasValue;
                if (nativeUnwrapper(value, out nativeInner, out nativeInnerType, out nativeHasValue))
                {
                    innerValue = nativeInner;
                    if (nativeInnerType != null) innerType = nativeInnerType;
                    hasValue = nativeHasValue;
                    return true;
                }
            }

            try
            {
                // 优先字段投影属性或底层字段 hasValue/has_value/value，避免调用可能触发额外逻辑的 HasValue/Value getter
                object hasObj = null;
                var hasProp = actualType.GetProperty("hasValue", InstanceFlags) ?? actualType.GetProperty("has_value", InstanceFlags);
                if (hasProp != null && hasProp.GetIndexParameters().Length == 0)
                    UnsafeInteropGuard.TryGetPropertyValue(hasProp, value, null, out hasObj);
                else
                {
                    var hasField = actualType.GetField("hasValue", InstanceFlags) ?? actualType.GetField("has_value", InstanceFlags);
                    if (hasField != null) hasObj = hasField.GetValue(value);
                    else
                    {
                        var hasFallback = actualType.GetProperty("HasValue", InstanceFlags);
                        if (hasFallback != null && hasFallback.GetIndexParameters().Length == 0)
                            UnsafeInteropGuard.TryGetPropertyValue(hasFallback, value, null, out hasObj);
                    }
                }
                if (!(hasObj is bool) || !(bool)hasObj) return true;

                object valObj = null;
                var valProp = actualType.GetProperty("value", InstanceFlags);
                if (valProp != null && valProp.GetIndexParameters().Length == 0)
                    UnsafeInteropGuard.TryGetPropertyValue(valProp, value, null, out valObj);
                else
                {
                    var valField = actualType.GetField("value", InstanceFlags);
                    if (valField != null) valObj = valField.GetValue(value);
                    else
                    {
                        var valFallback = actualType.GetProperty("Value", InstanceFlags);
                        if (valFallback != null && valFallback.GetIndexParameters().Length == 0)
                            UnsafeInteropGuard.TryGetPropertyValue(valFallback, value, null, out valObj);
                    }
                }
                innerValue = valObj;
                hasValue = true;
                return true;
            }
            catch
            {
                return true;
            }
        }
    }
}
