using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using System.Text;
using SimpleJSON;

namespace UnityTools
{
    public sealed partial class StatFinder
    {
        // ---- ACTk Obscured* 只读 XOR 解码 ----

        private static bool TryDecodeObscured(object value, out object decoded, out Type decodedType, out string label)
        {
            decoded = null;
            decodedType = null;
            label = null;
            if (value == null) return false;
            var type = value.GetType();
            var name = type.Name ?? "";
            if (name.IndexOf("Obscured", StringComparison.Ordinal) < 0) return false;

            FieldInfo keyField = null;
            FieldInfo hiddenField = null;
            PropertyInfo keyProp = null;
            PropertyInfo hiddenProp = null;

            const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            foreach (var f in type.GetFields(flags))
            {
                var fn = f.Name ?? "";
                if (fn == "currentCryptoKey" || fn == "_currentCryptoKey" || fn == "cryptoKey" || fn == "_cryptoKey") keyField = f;
                else if (fn == "hiddenValue" || fn == "_hiddenValue" || fn == "encryptedValue" || fn == "_encryptedValue") hiddenField = f;
            }
            if (keyField == null || hiddenField == null)
            {
                foreach (var p in type.GetProperties(flags))
                {
                    if (p.GetIndexParameters().Length != 0 || !p.CanRead) continue;
                    var pn = p.Name ?? "";
                    if (keyField == null && (pn == "currentCryptoKey" || pn == "cryptoKey")) keyProp = p;
                    else if (hiddenField == null && (pn == "hiddenValue" || pn == "encryptedValue")) hiddenProp = p;
                }
            }
            if ((keyField == null && keyProp == null) || (hiddenField == null && hiddenProp == null)) return false;

            object keyObj, hiddenObj;
            try
            {
                keyObj = keyField != null ? keyField.GetValue(value) : keyProp.GetValue(value, null);
                hiddenObj = hiddenField != null ? hiddenField.GetValue(value) : hiddenProp.GetValue(value, null);
            }
            catch { return false; }
            if (keyObj == null || hiddenObj == null) return false;

            label = type.FullName ?? name;

            if (name.IndexOf("Float", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                int key = Convert.ToInt32(keyObj, CultureInfo.InvariantCulture);
                int raw;
                if (!TryReadInt32Raw(hiddenObj, out raw)) return false;
                var bytes = BitConverter.GetBytes(raw ^ key);
                decoded = BitConverter.ToSingle(bytes, 0);
                decodedType = typeof(float);
                return true;
            }
            if (name.IndexOf("Double", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                long key = Convert.ToInt64(keyObj, CultureInfo.InvariantCulture);
                long raw;
                if (!TryReadInt64Raw(hiddenObj, out raw)) return false;
                decoded = BitConverter.Int64BitsToDouble(raw ^ key);
                decodedType = typeof(double);
                return true;
            }
            if (name.IndexOf("Bool", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                int key = Convert.ToInt32(keyObj, CultureInfo.InvariantCulture);
                int raw = Convert.ToInt32(hiddenObj, CultureInfo.InvariantCulture);
                decoded = (raw ^ key) != 0;
                decodedType = typeof(bool);
                return true;
            }
            if (hiddenObj is int && keyObj is int)
            {
                decoded = ((int)hiddenObj) ^ ((int)keyObj);
                decodedType = typeof(int);
                return true;
            }
            if (hiddenObj is long && keyObj is long)
            {
                decoded = ((long)hiddenObj) ^ ((long)keyObj);
                decodedType = typeof(long);
                return true;
            }
            if (hiddenObj is uint && keyObj is uint)
            {
                decoded = ((uint)hiddenObj) ^ ((uint)keyObj);
                decodedType = typeof(uint);
                return true;
            }
            if (hiddenObj is ulong && keyObj is ulong)
            {
                decoded = ((ulong)hiddenObj) ^ ((ulong)keyObj);
                decodedType = typeof(ulong);
                return true;
            }
            if (hiddenObj is short && keyObj is short)
            {
                decoded = (short)(((short)hiddenObj) ^ ((short)keyObj));
                decodedType = typeof(short);
                return true;
            }
            if (hiddenObj is ushort && keyObj is ushort)
            {
                decoded = (ushort)(((ushort)hiddenObj) ^ ((ushort)keyObj));
                decodedType = typeof(ushort);
                return true;
            }
            if (hiddenObj is byte && keyObj is byte)
            {
                decoded = (byte)(((byte)hiddenObj) ^ ((byte)keyObj));
                decodedType = typeof(byte);
                return true;
            }
            if (hiddenObj is sbyte && keyObj is sbyte)
            {
                decoded = (sbyte)(((sbyte)hiddenObj) ^ ((sbyte)keyObj));
                decodedType = typeof(sbyte);
                return true;
            }
            return false;
        }

        private static bool TryReadInt32Raw(object hiddenObj, out int raw)
        {
            raw = 0;
            if (hiddenObj is int) { raw = (int)hiddenObj; return true; }
            if (hiddenObj is uint) { raw = unchecked((int)(uint)hiddenObj); return true; }
            // ACTkByte4 struct: fields b1, b2, b3, b4
            var t = hiddenObj.GetType();
            var b1 = t.GetField("b1", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            var b2 = t.GetField("b2", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            var b3 = t.GetField("b3", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            var b4 = t.GetField("b4", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            if (b1 != null && b2 != null && b3 != null && b4 != null)
            {
                var bytes = new byte[] {
                    Convert.ToByte(b1.GetValue(hiddenObj), CultureInfo.InvariantCulture),
                    Convert.ToByte(b2.GetValue(hiddenObj), CultureInfo.InvariantCulture),
                    Convert.ToByte(b3.GetValue(hiddenObj), CultureInfo.InvariantCulture),
                    Convert.ToByte(b4.GetValue(hiddenObj), CultureInfo.InvariantCulture)
                };
                raw = BitConverter.ToInt32(bytes, 0);
                return true;
            }
            return false;
        }

        private static bool TryReadInt64Raw(object hiddenObj, out long raw)
        {
            raw = 0;
            if (hiddenObj is long) { raw = (long)hiddenObj; return true; }
            if (hiddenObj is ulong) { raw = unchecked((long)(ulong)hiddenObj); return true; }
            var t = hiddenObj.GetType();
            var bytes = new byte[8];
            for (int i = 0; i < 8; ++i)
            {
                var bf = t.GetField("b" + (i + 1), BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
                if (bf == null) return false;
                bytes[i] = Convert.ToByte(bf.GetValue(hiddenObj), CultureInfo.InvariantCulture);
            }
            raw = BitConverter.ToInt64(bytes, 0);
            return true;
        }

        // ---- 包装器解包（ReactiveProperty<T> / Bindable<T> / StatValue<T> 等） ----

        private bool TryUnwrapWrapper(object obj, StatHost host, out MemberInfo innerMember, out object innerValue, out string label)
        {
            innerMember = null;
            innerValue = null;
            label = null;
            if (obj == null) return false;
            var type = obj.GetType();
            var shortName = StripGenericArity(type.Name ?? "");
            bool looksLikeWrapper = IsWrapperTypeName(shortName);

            var members = GetFieldMembers(type, false, host);
            MemberInfo candidate = null;
            int scalarFieldCount = 0;

            for (int i = 0; i < members.Count; ++i)
            {
                var m = members[i];
                var mt = MemberType(m);
                if (mt == null) continue;
                bool isValueField = WrapperFieldNames.Contains(m.Name ?? "");
                bool isLeafType = IsPlainScalar(mt) || (mt.Name ?? "").IndexOf("Obscured", StringComparison.Ordinal) >= 0;
                if (isLeafType) ++scalarFieldCount;
                if (isValueField && isLeafType)
                {
                    candidate = m;
                    break;
                }
            }

            if (candidate == null) return false;
            if (!looksLikeWrapper && !(scalarFieldCount == 1 && members.Count <= 4)) return false;

            try { innerValue = ReadMember(candidate, obj); }
            catch { return false; }

            innerMember = candidate;
            label = shortName;
            return true;
        }

        private static bool IsWrapperTypeName(string shortName)
        {
            if (String.IsNullOrEmpty(shortName)) return false;
            var lower = shortName.ToLowerInvariant();
            foreach (var hint in WrapperTypeHints)
                if (lower.Contains(hint)) return true;
            return false;
        }

        private static string StripGenericArity(string name)
        {
            var tick = name.IndexOf('`');
            return tick > 0 ? name.Substring(0, tick) : name;
        }

        // ---- 查询解析、分词、匹配与值比较 ----

        private static QuerySpec ParseSpec(JSONNode args, bool hasPrevious)
        {
            var rawCategory = args == null ? "" : (args["category"].Value ?? "").Trim();
            var rawQuery = args == null ? "" : (args["query"].Value ?? "").Trim();
            var rawValue = args == null || args["currentValue"] == null || args["currentValue"].IsNull ? "" : (args["currentValue"].Value ?? "").Trim();
            int limit = args != null && args["limit"].AsInt > 0 ? Math.Min(args["limit"].AsInt, 100) : 25;
            int maxDepth = args != null && args["maxDepth"].AsInt > 0 ? Math.Max(1, Math.Min(args["maxDepth"].AsInt, 6)) : 5;

            CategoryPack pack = null;
            var queryTokens = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            if (!String.IsNullOrEmpty(rawCategory))
            {
                pack = ResolveCategory(rawCategory);
                if (pack == null)
                {
                    foreach (var t in Tokenize(rawCategory)) queryTokens.Add(t);
                }
            }

            if (!String.IsNullOrEmpty(rawQuery))
            {
                if (pack == null) pack = InferCategoryFromQuery(rawQuery);
                foreach (var t in Tokenize(rawQuery))
                    if (t.Length > 0) queryTokens.Add(t);
            }

            bool hasKeywords = pack != null || queryTokens.Count > 0;
            bool hasCurrentValue = !String.IsNullOrEmpty(rawValue);

            if (!hasKeywords && !hasCurrentValue && !hasPrevious)
                throw new InvalidOperationException("query-or-value-required");

            bool allowPercentScaling = false;
            string numericCore = rawValue;
            if (hasCurrentValue && (rawValue.EndsWith("%", StringComparison.Ordinal) || rawValue.EndsWith("\uFF05", StringComparison.Ordinal)))
            {
                var stripped = rawValue.Substring(0, rawValue.Length - 1).Trim();
                if (stripped.Length > 0)
                {
                    allowPercentScaling = true;
                    numericCore = stripped;
                }
            }

            double numVal = 0;
            bool hasNum = hasCurrentValue && Double.TryParse(numericCore, NumberStyles.Float, CultureInfo.InvariantCulture, out numVal) && !Double.IsNaN(numVal) && !Double.IsInfinity(numVal);
            decimal decVal = 0;
            bool hasDec = hasCurrentValue && Decimal.TryParse(numericCore, NumberStyles.Float, CultureInfo.InvariantCulture, out decVal);
            bool boolVal = false;
            bool hasBool = hasCurrentValue && Boolean.TryParse(rawValue, out boolVal);

            bool mentionsNoise = false;
            foreach (var tok in queryTokens)
            {
                if (UiTypeTokens.Contains(tok) || UiMemberSuffixTokens.Contains(tok)
                    || CostOrConfigMemberTokens.Contains(tok) || ConfigOrShopTypeTokens.Contains(tok))
                {
                    mentionsNoise = true;
                    break;
                }
            }

            bool hasFraction = numericCore.IndexOf('.') >= 0 || numericCore.IndexOf('e') >= 0 || numericCore.IndexOf('E') >= 0;
            double roundingTol = ComputeDecimalRoundingTolerance(numericCore);

            return new QuerySpec
            {
                Category = pack,
                QueryTokens = queryTokens,
                RawQuery = rawQuery,
                HasKeywords = hasKeywords,
                HasCurrentValue = hasCurrentValue,
                CurrentValueText = rawValue,
                HasCurrentNumber = hasNum,
                CurrentNumber = numVal,
                HasCurrentDecimal = hasDec,
                CurrentDecimal = decVal,
                CurrentValueHasFraction = hasFraction,
                CurrentValueRoundingTolerance = roundingTol,
                AllowPercentScaling = allowPercentScaling,
                HasCurrentBool = hasBool,
                CurrentBool = boolVal,
                ExplicitlyMentionsNoiseWord = mentionsNoise,
                Limit = limit,
                MaxDepth = maxDepth
            };
        }

        private static double ComputeDecimalRoundingTolerance(string rawValue)
        {
            if (String.IsNullOrEmpty(rawValue)) return 0.0;
            if (rawValue.IndexOf('e') >= 0 || rawValue.IndexOf('E') >= 0) return 0.0;
            var dot = rawValue.IndexOf('.');
            if (dot < 0 || dot >= rawValue.Length - 1) return 0.0;
            int digits = 0;
            for (int i = dot + 1; i < rawValue.Length; ++i)
            {
                if (!Char.IsDigit(rawValue[i])) return 0.0;
                ++digits;
            }
            if (digits <= 0 || digits > 6) return 0.0;
            return 0.5 * Math.Pow(10.0, -digits);
        }

        private static bool MatchesCurrentValue(object value, string valueText, Type valueType, QuerySpec spec, out bool exact, out bool approx)
        {
            exact = false;
            approx = false;

            if (valueType == typeof(bool) && spec.HasCurrentBool)
            {
                exact = (bool)value == spec.CurrentBool;
                return exact;
            }
            if (StringComparer.OrdinalIgnoreCase.Equals(valueText, spec.CurrentValueText))
            {
                exact = true;
                return true;
            }
            if (!spec.HasCurrentNumber || !IsNumericType(valueType)) return false;

            if (IsFloatingType(valueType))
            {
                double actual = Convert.ToDouble(value, CultureInfo.InvariantCulture);
                if (Double.IsNaN(actual) || Double.IsInfinity(actual)) return false;
                double diff = Math.Abs(actual - spec.CurrentNumber);
                if (diff <= 1e-6) { exact = true; return true; }
                double baseTol = Math.Abs(spec.CurrentNumber) < 1.0
                    ? Math.Max(1e-4, Math.Abs(spec.CurrentNumber) * 1e-2)
                    : Math.Max(0.01, Math.Abs(spec.CurrentNumber) * 1e-3);
                double tol = Math.Max(baseTol, spec.CurrentValueRoundingTolerance);
                if (diff <= tol) { approx = true; return true; }

                // 百分比双向比例匹配（例如 "37.7%" 同时匹配 37.7 ± 0.05 与 0.377 ± 0.0005）
                if (spec.AllowPercentScaling)
                {
                    double ratioTarget = spec.CurrentNumber / 100.0;
                    double ratioDiff = Math.Abs(actual - ratioTarget);
                    if (ratioDiff <= 1e-6) { exact = true; return true; }
                    double ratioBaseTol = Math.Max(1e-4, Math.Abs(ratioTarget) * 1e-3);
                    double scaledRoundingTol = spec.CurrentValueRoundingTolerance > 0.0
                        ? (spec.CurrentValueRoundingTolerance / 100.0)
                        : (Math.Abs(spec.CurrentNumber) >= 1.0 ? 0.005 : 0.0);
                    double ratioTol = Math.Max(ratioBaseTol, scaledRoundingTol);
                    if (ratioDiff <= ratioTol) { approx = true; return true; }
                }
                return false;
            }

            // 整数 / decimal：严格数值相等（允许 "100.0" 匹配整数 100，不允许 76 匹配 75.0；百分比同时允许 100% 匹配 1 / 0.5m 等）
            if (spec.HasCurrentDecimal)
            {
                try
                {
                    decimal actualDec = Convert.ToDecimal(value, CultureInfo.InvariantCulture);
                    if (actualDec == spec.CurrentDecimal) { exact = true; return true; }
                    if (spec.AllowPercentScaling && actualDec == spec.CurrentDecimal / 100m) { exact = true; return true; }
                }
                catch { }
            }
            return false;
        }

        private static int ScoreNameAgainstSpec(string rawName, QuerySpec spec, out string matchedToken)
        {
            matchedToken = null;
            if (String.IsNullOrEmpty(rawName)) return 0;

            var normalized = NormalizeIdentifier(rawName);
            if (normalized.Length == 0) return 0;
            var lowerFull = normalized.ToLowerInvariant();
            var tokens = Tokenize(normalized);

            int best = 0;

            // 1. 显式 query 词匹配（优先级最高）
            if (spec.QueryTokens.Count > 0)
            {
                if (spec.QueryTokens.Contains(lowerFull))
                {
                    matchedToken = lowerFull;
                    return 60;
                }
                for (int i = 0; i < tokens.Count; ++i)
                {
                    if (spec.QueryTokens.Contains(tokens[i]))
                    {
                        int sc = tokens.Count == 1 ? 58 : 38;
                        if (sc > best) { best = sc; matchedToken = tokens[i]; }
                    }
                }
                if (best == 0 && !String.IsNullOrEmpty(spec.RawQuery)
                    && (spec.RawQuery.Length >= 3 || (HasNonAscii(spec.RawQuery) && spec.RawQuery.Length >= 2))
                    && lowerFull.IndexOf(spec.RawQuery.ToLowerInvariant(), StringComparison.Ordinal) >= 0)
                {
                    best = 32;
                    matchedToken = spec.RawQuery.ToLowerInvariant();
                }
            }

            // 2. 分类同义词匹配
            if (spec.Category != null)
            {
                var cat = spec.Category;
                if (cat.Strong.Contains(lowerFull))
                {
                    if (55 > best) { best = 55; matchedToken = lowerFull; }
                }
                else if (cat.Secondary.Contains(lowerFull))
                {
                    if (40 > best) { best = 40; matchedToken = lowerFull; }
                }
                else
                {
                    for (int i = 0; i < tokens.Count; ++i)
                    {
                        var tok = tokens[i];
                        if (cat.Strong.Contains(tok))
                        {
                            int sc = tokens.Count == 1 ? 55 : 30;
                            if (sc > best) { best = sc; matchedToken = tok; }
                        }
                        else if (cat.Secondary.Contains(tok))
                        {
                            int sc = tokens.Count == 1 ? 40 : 20;
                            if (sc > best) { best = sc; matchedToken = tok; }
                        }
                    }
                    // 日文/中文复合原生字段名（如 "現在コイン"、"妹好感度"）：对非 ASCII 词做子串匹配
                    if (best == 0 && HasNonAscii(lowerFull))
                    {
                        if (cat.NonAsciiStrong != null)
                        {
                            for (int i = 0; i < cat.NonAsciiStrong.Length; ++i)
                            {
                                var term = cat.NonAsciiStrong[i];
                                if (lowerFull.IndexOf(term, StringComparison.Ordinal) >= 0)
                                {
                                    best = 30;
                                    matchedToken = term;
                                    break;
                                }
                            }
                        }
                        if (best == 0 && cat.NonAsciiSecondary != null)
                        {
                            for (int i = 0; i < cat.NonAsciiSecondary.Length; ++i)
                            {
                                var term = cat.NonAsciiSecondary[i];
                                if (lowerFull.IndexOf(term, StringComparison.Ordinal) >= 0)
                                {
                                    best = 20;
                                    matchedToken = term;
                                    break;
                                }
                            }
                        }
                    }
                }
            }

            return best;
        }

        private static bool PathMatchesAnyKeyword(List<PathStep> path, QuerySpec spec)
        {
            for (int i = 0; i < path.Count; ++i)
            {
                string tok;
                if (ScoreNameAgainstSpec(path[i].MatchName, spec, out tok) > 0) return true;
                if (!String.IsNullOrEmpty(path[i].NativeName) && ScoreNameAgainstSpec(path[i].NativeName, spec, out tok) > 0) return true;
            }
            return false;
        }

        private static bool AllowEnumField(List<PathStep> path, QuerySpec spec)
        {
            return spec.Category != null && spec.Category.Name == "flags";
        }

        internal static string NormalizeIdentifier(string name)
        {
            if (String.IsNullOrEmpty(name)) return "";
            var s = name;
            var backing = s.IndexOf(">k__BackingField", StringComparison.Ordinal);
            if (backing > 1 && s[0] == '<')
                s = s.Substring(1, backing - 1);
            if (s.StartsWith("m_", StringComparison.Ordinal) || s.StartsWith("s_", StringComparison.Ordinal) || s.StartsWith("k_", StringComparison.Ordinal))
                s = s.Substring(2);
            while (s.Length > 0 && s[0] == '_') s = s.Substring(1);
            return s;
        }

        internal static List<string> Tokenize(string text)
        {
            var result = new List<string>();
            if (String.IsNullOrEmpty(text)) return result;
            var sb = new StringBuilder();
            for (int i = 0; i < text.Length; ++i)
            {
                char c = text[i];
                if (!Char.IsLetterOrDigit(c))
                {
                    FlushToken(sb, result);
                    continue;
                }
                if (sb.Length > 0)
                {
                    char prev = text[i - 1];
                    bool boundary = (Char.IsLower(prev) && Char.IsUpper(c))
                        || (Char.IsUpper(prev) && Char.IsUpper(c) && i + 1 < text.Length && Char.IsLower(text[i + 1]))
                        || (Char.IsDigit(prev) != Char.IsDigit(c))
                        || ((prev <= 127) != (c <= 127));
                    if (boundary) FlushToken(sb, result);
                }
                sb.Append(Char.ToLowerInvariant(c));
            }
            FlushToken(sb, result);
            return result;
        }

        private static void FlushToken(StringBuilder sb, List<string> result)
        {
            if (sb.Length == 0) return;
            result.Add(sb.ToString());
            sb.Length = 0;
        }

        private static bool HasAnyToken(List<string> tokens, HashSet<string> table)
        {
            for (int i = 0; i < tokens.Count; ++i)
                if (table.Contains(tokens[i])) return true;
            return false;
        }

        // ---- 反射与类型辅助 ----

        private List<MemberInfo> GetFieldMembers(Type type, bool staticOnly, StatHost host)
        {
            var cache = staticOnly ? _staticMemberCache : _instanceMemberCache;
            List<MemberInfo> cached;
            if (cache.TryGetValue(type, out cached)) return cached;

            var list = new List<MemberInfo>();
            var all = TypeSearch.CollectHierarchyMembers(type, staticOnly);
            for (int i = 0; i < all.Count; ++i)
            {
                var m = all[i];
                if (host.IsField != null && !host.IsField(m)) continue;
                var f = m as FieldInfo;
                var p = m as PropertyInfo;
                if (f == null && p == null) continue;
                if (staticOnly)
                {
                    if (f != null && !f.IsStatic) continue;
                    if (p != null)
                    {
                        var getter = p.GetGetMethod(true);
                        if (getter == null || !getter.IsStatic) continue;
                    }
                }
                else
                {
                    if (f != null && f.IsStatic) continue;
                    if (p != null)
                    {
                        var getter = p.GetGetMethod(true);
                        if (getter == null || getter.IsStatic) continue;
                    }
                }
                list.Add(m);
            }
            cache[type] = list;
            return list;
        }

        private static bool ShouldSkipMemberName(string name)
        {
            if (String.IsNullOrEmpty(name)) return true;
            if (name.StartsWith("Native", StringComparison.Ordinal) && name.Contains("Ptr")) return true;
            return name == "Pointer" || name == "ObjectClass" || name == "WasCollected"
                || name == "m_CachedPtr" || name == "m_InstanceID" || name == "m_UnityRuntimeErrorString";
        }

        private static Type MemberType(MemberInfo m)
        {
            var f = m as FieldInfo;
            if (f != null) return f.FieldType;
            var p = m as PropertyInfo;
            return p != null ? p.PropertyType : null;
        }

        private static bool IsMemberWritable(MemberInfo m)
        {
            var f = m as FieldInfo;
            if (f != null) return !f.IsInitOnly && !f.IsLiteral;
            var p = m as PropertyInfo;
            return p != null && p.CanWrite;
        }

        private static object ReadMember(MemberInfo m, object owner)
        {
            var f = m as FieldInfo;
            if (f != null) return f.GetValue(owner);
            var p = m as PropertyInfo;
            return p == null ? null : p.GetValue(owner, null);
        }

        private static bool IsPlainScalar(Type t)
        {
            return (t.IsPrimitive && t != typeof(IntPtr) && t != typeof(UIntPtr))
                || t.IsEnum || t == typeof(string) || t == typeof(decimal);
        }

        private static bool IsFloatingType(Type t)
        {
            return t == typeof(float) || t == typeof(double);
        }

        private static bool IsIntegralType(Type t)
        {
            return t == typeof(byte) || t == typeof(sbyte) || t == typeof(short) || t == typeof(ushort)
                || t == typeof(int) || t == typeof(uint) || t == typeof(long) || t == typeof(ulong);
        }

        private static bool IsNumericType(Type t)
        {
            return IsIntegralType(t) || IsFloatingType(t) || t == typeof(decimal);
        }

        private static string FormatValue(object value)
        {
            if (value == null) return "null";
            if (value is float) return ((float)value).ToString("R", CultureInfo.InvariantCulture);
            if (value is double) return ((double)value).ToString("R", CultureInfo.InvariantCulture);
            return Convert.ToString(value, CultureInfo.InvariantCulture) ?? "";
        }

        private static bool IsUnityObjectType(Type type)
        {
            for (var current = type; current != null; current = current.BaseType)
                if (current.FullName == "UnityEngine.Object") return true;
            return false;
        }

        private static bool IsGameType(Type type)
        {
            if (type == null) return false;
            var full = type.FullName ?? "";
            if (full.Length == 0) return false;
            if (full.StartsWith("System.", StringComparison.Ordinal)
                || full.StartsWith("Microsoft.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppSystem.", StringComparison.Ordinal)
                || full.StartsWith("UnityEngine.", StringComparison.Ordinal)
                || full.StartsWith("Unity.", StringComparison.Ordinal)
                || full.StartsWith("TMPro.", StringComparison.Ordinal)
                || full.StartsWith("BepInEx.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppInterop.", StringComparison.Ordinal)
                || full.StartsWith("SimpleJSON.", StringComparison.Ordinal)
                || full.StartsWith("UnityTools.", StringComparison.Ordinal))
                return false;
            var asmName = type.Assembly != null ? (type.Assembly.GetName().Name ?? "") : "";
            return !TypeSearch.ExcludedFromValueScan(asmName);
        }

        private static bool IsDictionary(object val, Type type)
        {
            if (val is IDictionary) return true;
            var full = type.FullName ?? "";
            return full.Contains("Dictionary`2") && (type.GetProperty("Keys", BindingFlags.Instance | BindingFlags.Public) != null || full.StartsWith("Il2CppSystem.Collections.Generic.Dictionary`2", StringComparison.Ordinal));
        }

        private static bool IsTraversableList(object val, Type type)
        {
            var full = type.FullName ?? "";
            if (!(val is IList) && !full.StartsWith("Il2CppSystem.Collections.Generic.List`", StringComparison.Ordinal)) return false;
            Type elem = null;
            if (type.IsArray) elem = type.GetElementType();
            else if (type.IsGenericType)
            {
                var args = type.GetGenericArguments();
                if (args.Length == 1) elem = args[0];
            }
            if (elem != null)
            {
                if (elem == typeof(byte) || elem == typeof(sbyte) || elem == typeof(char)) return false;
                var ef = elem.FullName ?? "";
                if (ef.StartsWith("UnityEngine.Vector", StringComparison.Ordinal)
                    || ef.StartsWith("UnityEngine.Color", StringComparison.Ordinal)
                    || ef.StartsWith("UnityEngine.Quaternion", StringComparison.Ordinal)
                    || ef.StartsWith("UnityEngine.Matrix", StringComparison.Ordinal))
                    return false;
            }
            return true;
        }

        private static PropertyInfo FindIndexer(Type type)
        {
            foreach (var p in type.GetProperties(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic))
                if (p.Name == "Item" && p.GetIndexParameters().Length == 1) return p;
            return null;
        }

        private static IEnumerable<object> EnumerateDynamic(object sequence)
        {
            var enumerable = sequence as IEnumerable;
            if (enumerable != null)
            {
                foreach (var item in enumerable) yield return item;
                yield break;
            }
            var get = sequence.GetType().GetMethod("GetEnumerator", Type.EmptyTypes);
            if (get == null) yield break;
            var enumerator = get.Invoke(sequence, null);
            if (enumerator == null) yield break;
            var move = enumerator.GetType().GetMethod("MoveNext");
            var current = enumerator.GetType().GetProperty("Current");
            if (move == null || current == null) yield break;
            while ((bool)move.Invoke(enumerator, null)) yield return current.GetValue(enumerator, null);
        }
    }
}
