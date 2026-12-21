using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text;
using SimpleJSON;

namespace UnityTools
{
    internal sealed class StatObjectIdentityComparer : IEqualityComparer<object>
    {
        public static readonly StatObjectIdentityComparer Instance = new StatObjectIdentityComparer();
        public new bool Equals(object x, object y)
        {
            if (ReferenceEquals(x, y)) return true;
            if (x == null || y == null) return false;
            if (x is long && y is long) return (long)x == (long)y;
            return false;
        }
        public int GetHashCode(object obj)
        {
            if (obj == null) return 0;
            if (obj is long) return ((long)obj).GetHashCode();
            return RuntimeHelpers.GetHashCode(obj);
        }
    }

    internal sealed class StatQuerySpec
    {
        public StatCategoryPack Category;
        public HashSet<string> QueryTokens;
        public string RawQuery;
        public bool HasKeywords;
        public bool HasCurrentValue;
        public string CurrentValueText;
        public bool HasCurrentNumber;
        public double CurrentNumber;
        public decimal CurrentDecimal;
        public bool HasCurrentDecimal;
        public bool CurrentValueHasFraction;
        public double CurrentValueRoundingTolerance;
        public bool AllowPercentScaling;
        public bool HasCurrentBool;
        public bool CurrentBool;
        public bool ExplicitlyMentionsNoiseWord;
        public int Limit;
        public int MaxDepth;
        public WeakHandleRegistry HitHandles;
        public long SnapshotEpoch;
    }

    internal sealed class StatPathStep
    {
        public MemberInfo Member;
        public string MemberName;
        public string NativeName;
        public bool IsKey;
        public bool IsIndex;
        public object DictKey;
        public string KeyText;
        public int Index;

        public static StatPathStep ForMember(MemberInfo m, string nativeName = null) { return new StatPathStep { Member = m, MemberName = m != null ? m.Name : null, NativeName = nativeName }; }
        public static StatPathStep ForMemberName(string memberName) { return new StatPathStep { MemberName = memberName }; }
        public static StatPathStep ForKey(object key, string text) { return new StatPathStep { IsKey = true, DictKey = key, KeyText = text }; }
        public static StatPathStep ForIndex(int index) { return new StatPathStep { IsIndex = true, Index = index }; }

        public string MatchName
        {
            get
            {
                if (Member != null) return Member.Name ?? "";
                if (!String.IsNullOrEmpty(MemberName)) return MemberName;
                if (IsKey) return KeyText ?? "";
                return "";
            }
        }

        public JSONNode ToJson()
        {
            if (Member != null) return new JSONString(Member.Name ?? "");
            if (!String.IsNullOrEmpty(MemberName)) return new JSONString(MemberName);
            if (IsKey) return new JSONObject { ["key"] = KeyText ?? "" };
            return new JSONObject { ["index"] = Index };
        }
    }

    internal sealed class StatHitRecord
    {
        public TrackedWeakHandle RootHandle;
        public string Source;
        public List<StatPathStep> Path;
        public TrackedWeakHandle SiblingOwnerHandle;
        public string SiblingExcludeKey;
        public long SnapshotEpoch;
        public object Value;
        public string ValueText;
        public string ValueTypeName;
        public bool Writable;
        public bool IsObscured;
        public bool IsUiNoise;
        public string ObscuredLabel;
        public string UnwrappedLabel;
        public string NativeName;
        public string MatchedVia;
        public int Score;
        public string Reason;

        internal object ResolveRoot(WeakHandleRegistry reg)
        {
            object target;
            return reg != null && RootHandle != null && reg.TryResolve(RootHandle, out target, requireCurrentEpoch: false, checkMonoAlive: false) ? target : null;
        }

        internal object ResolveSiblingOwner(WeakHandleRegistry reg)
        {
            object target;
            return reg != null && SiblingOwnerHandle != null && reg.TryResolve(SiblingOwnerHandle, out target, requireCurrentEpoch: false, checkMonoAlive: false) ? target : null;
        }

        internal void ReleaseHandles(WeakHandleRegistry reg)
        {
            if (reg == null) return;
            if (RootHandle != null) { reg.Release(RootHandle); RootHandle = null; }
            if (SiblingOwnerHandle != null) { reg.Release(SiblingOwnerHandle); SiblingOwnerHandle = null; }
        }
    }

    // ACTk Obscured* 解码、包装器解包、查询解析/值比较与反射类型判别工具。
    internal static class StatDecoder
    {
        internal static object IdentityOf(object obj, StatHost host)
        {
            if (obj == null) return null;
            if (host != null && host.ObjectIdentity != null)
            {
                try { return host.ObjectIdentity(obj) ?? obj; }
                catch { return obj; }
            }
            return obj;
        }

        internal static bool TryDecodeObscured(object value, out object decoded, out Type decodedType, out string label, ScanDiagnostics diag = null, StatHost host = null)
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
            var fieldsRes = SafeRuntimeReader.TryGetFields(type, flags, diag);
            if (fieldsRes.Ok)
            {
                foreach (var f in fieldsRes.Value)
                {
                    var fn = f.Name ?? "";
                    if (fn == "currentCryptoKey" || fn == "_currentCryptoKey" || fn == "cryptoKey" || fn == "_cryptoKey") keyField = f;
                    else if (fn == "hiddenValue" || fn == "_hiddenValue" || fn == "encryptedValue" || fn == "_encryptedValue") hiddenField = f;
                }
            }
            if (keyField == null || hiddenField == null)
            {
                var propsRes = SafeRuntimeReader.TryGetProperties(type, flags, diag);
                if (propsRes.Ok)
                {
                    foreach (var p in propsRes.Value)
                    {
                        var idxLen = SafeRuntimeReader.TryGetIndexParametersLength(p, diag);
                        if (!idxLen.Ok || idxLen.Value != 0 || !p.CanRead) continue;
                        var pn = p.Name ?? "";
                        if (keyField == null && (pn == "currentCryptoKey" || pn == "cryptoKey")) keyProp = p;
                        else if (hiddenField == null && (pn == "hiddenValue" || pn == "encryptedValue")) hiddenProp = p;
                    }
                }
            }
            if ((keyField == null && keyProp == null) || (hiddenField == null && hiddenProp == null)) return false;

            object keyObj = null, hiddenObj = null;
            try
            {
                if (keyField != null) keyObj = keyField.GetValue(value);
                else if (host != null && host.TryReadMember != null && host.TryReadMember(value, keyProp, out keyObj)) { }
                else return false;

                if (hiddenField != null) hiddenObj = hiddenField.GetValue(value);
                else if (host != null && host.TryReadMember != null && host.TryReadMember(value, hiddenProp, out hiddenObj)) { }
                else return false;
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordMemberFault(error, name);
                return false;
            }
            if (keyObj == null || hiddenObj == null) return false;

            label = type.FullName ?? name;
            try
            {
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
                if (hiddenObj is int && keyObj is int) { decoded = ((int)hiddenObj) ^ ((int)keyObj); decodedType = typeof(int); return true; }
                if (hiddenObj is long && keyObj is long) { decoded = ((long)hiddenObj) ^ ((long)keyObj); decodedType = typeof(long); return true; }
                if (hiddenObj is uint && keyObj is uint) { decoded = ((uint)hiddenObj) ^ ((uint)keyObj); decodedType = typeof(uint); return true; }
                if (hiddenObj is ulong && keyObj is ulong) { decoded = ((ulong)hiddenObj) ^ ((ulong)keyObj); decodedType = typeof(ulong); return true; }
                if (hiddenObj is short && keyObj is short) { decoded = (short)(((short)hiddenObj) ^ ((short)keyObj)); decodedType = typeof(short); return true; }
                if (hiddenObj is ushort && keyObj is ushort) { decoded = (ushort)(((ushort)hiddenObj) ^ ((ushort)keyObj)); decodedType = typeof(ushort); return true; }
                if (hiddenObj is byte && keyObj is byte) { decoded = (byte)(((byte)hiddenObj) ^ ((byte)keyObj)); decodedType = typeof(byte); return true; }
                if (hiddenObj is sbyte && keyObj is sbyte) { decoded = (sbyte)(((sbyte)hiddenObj) ^ ((sbyte)keyObj)); decodedType = typeof(sbyte); return true; }
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordMemberFault(error, label);
            }
            return false;
        }

        private static bool TryReadInt32Raw(object hiddenObj, out int raw)
        {
            raw = 0;
            if (hiddenObj is int) { raw = (int)hiddenObj; return true; }
            if (hiddenObj is uint) { raw = unchecked((int)(uint)hiddenObj); return true; }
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

        internal static bool TryUnwrapWrapper(object obj, StatHost host, StatTraversal traversal, out MemberInfo innerMember, out object innerValue, out string label, ScanDiagnostics diag = null)
        {
            innerMember = null;
            innerValue = null;
            label = null;
            if (obj == null) return false;
            var type = obj.GetType();
            var shortName = StripGenericArity(type.Name ?? "");
            bool looksLikeWrapper = IsWrapperTypeName(shortName);

            var members = traversal.GetFieldMembers(type, false, host, diag);
            MemberInfo candidate = null;
            int scalarFieldCount = 0;

            for (int i = 0; i < members.Count; ++i)
            {
                var m = members[i];
                var mtRes = SafeRuntimeReader.TryGetMemberType(m, diag);
                if (!mtRes.Ok || mtRes.Value == null) continue;
                var mt = mtRes.Value;
                bool isValueField = StatCatalog.WrapperFieldNames.Contains(m.Name ?? "");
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

            try
            {
                if (host == null || host.TryReadMember == null || !host.TryReadMember(obj, candidate, out innerValue))
                    innerValue = ReadMember(candidate, obj);
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordMemberFault(error, candidate.Name);
                return false;
            }

            innerMember = candidate;
            label = shortName;
            return true;
        }

        private static bool IsWrapperTypeName(string shortName)
        {
            if (String.IsNullOrEmpty(shortName)) return false;
            var lower = shortName.ToLowerInvariant();
            foreach (var hint in StatCatalog.WrapperTypeHints)
                if (lower.Contains(hint)) return true;
            return false;
        }

        private static string StripGenericArity(string name)
        {
            var tick = name.IndexOf('`');
            return tick > 0 ? name.Substring(0, tick) : name;
        }

        internal static StatQuerySpec ParseSpec(JSONNode args, bool hasPrevious)
        {
            var rawCategory = args == null ? "" : (args["category"].Value ?? "").Trim();
            var rawQuery = args == null ? "" : (args["query"].Value ?? "").Trim();
            var rawValue = args == null || args["currentValue"] == null || args["currentValue"].IsNull ? "" : (args["currentValue"].Value ?? "").Trim();
            int limit = args != null && args["limit"].AsInt > 0 ? Math.Min(args["limit"].AsInt, 100) : 25;
            int maxDepth = args != null && args["maxDepth"].AsInt > 0 ? Math.Max(1, Math.Min(args["maxDepth"].AsInt, 6)) : 5;

            StatCategoryPack pack = null;
            var queryTokens = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            if (!String.IsNullOrEmpty(rawCategory))
            {
                pack = StatCatalog.ResolveCategory(rawCategory);
                if (pack == null)
                {
                    foreach (var t in Tokenize(rawCategory)) queryTokens.Add(t);
                }
            }

            if (!String.IsNullOrEmpty(rawQuery))
            {
                if (pack == null) pack = StatCatalog.InferCategoryFromQuery(rawQuery);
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
                if (StatCatalog.UiTypeTokens.Contains(tok) || StatCatalog.UiMemberSuffixTokens.Contains(tok)
                    || StatCatalog.CostOrConfigMemberTokens.Contains(tok) || StatCatalog.ConfigOrShopTypeTokens.Contains(tok))
                {
                    mentionsNoise = true;
                    break;
                }
            }

            bool hasFraction = numericCore.IndexOf('.') >= 0 || numericCore.IndexOf('e') >= 0 || numericCore.IndexOf('E') >= 0;
            double roundingTol = ComputeDecimalRoundingTolerance(numericCore);

            return new StatQuerySpec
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

        internal static double ComputeDecimalRoundingTolerance(string rawValue)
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

        internal static bool TryParseVariableStoreScalar(string rawText, out object parsed, out Type parsedType)
        {
            parsed = null;
            parsedType = null;
            if (String.IsNullOrEmpty(rawText)) return false;
            var trimmed = rawText.Trim();
            if (trimmed.Length == 0) return false;

            bool boolVal;
            if (Boolean.TryParse(trimmed, out boolVal))
            {
                parsed = boolVal;
                parsedType = typeof(bool);
                return true;
            }

            bool hasFloatMarkers = trimmed.IndexOf('.') >= 0 || trimmed.IndexOf('e') >= 0 || trimmed.IndexOf('E') >= 0;
            if (!hasFloatMarkers)
            {
                decimal decVal;
                if (Decimal.TryParse(trimmed, NumberStyles.Integer | NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out decVal))
                {
                    parsed = decVal;
                    parsedType = typeof(decimal);
                    return true;
                }
            }

            double dblVal;
            if (Double.TryParse(trimmed, NumberStyles.Float, CultureInfo.InvariantCulture, out dblVal)
                && !Double.IsNaN(dblVal) && !Double.IsInfinity(dblVal))
            {
                parsed = dblVal;
                parsedType = typeof(double);
                return true;
            }
            return false;
        }

        internal static bool MatchesCurrentValue(object value, string valueText, Type valueType, StatQuerySpec spec, out bool exact, out bool approx)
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

        internal static int ScoreNameAgainstSpec(string rawName, StatQuerySpec spec, out string matchedToken)
        {
            matchedToken = null;
            if (String.IsNullOrEmpty(rawName)) return 0;

            var normalized = NormalizeIdentifier(rawName);
            if (normalized.Length == 0) return 0;
            var lowerFull = normalized.ToLowerInvariant();
            var tokens = Tokenize(normalized);

            int best = 0;

            if (spec.QueryTokens.Count > 0)
            {
                if (!String.IsNullOrEmpty(spec.RawQuery))
                {
                    var rawNorm = NormalizeIdentifier(spec.RawQuery).ToLowerInvariant();
                    if (rawNorm.Length > 0 && StringComparer.Ordinal.Equals(lowerFull, rawNorm))
                    {
                        matchedToken = lowerFull;
                        return 60;
                    }
                }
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
                    && (spec.RawQuery.Length >= 3 || (StatCatalog.HasNonAscii(spec.RawQuery) && spec.RawQuery.Length >= 2))
                    && lowerFull.IndexOf(spec.RawQuery.ToLowerInvariant(), StringComparison.Ordinal) >= 0)
                {
                    best = 32;
                    matchedToken = spec.RawQuery.ToLowerInvariant();
                }
            }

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
                    if (best == 0 && StatCatalog.HasNonAscii(lowerFull))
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

        internal static bool PathMatchesAnyKeyword(List<StatPathStep> path, StatQuerySpec spec)
        {
            for (int i = 0; i < path.Count; ++i)
            {
                string tok;
                if (ScoreNameAgainstSpec(path[i].MatchName, spec, out tok) > 0) return true;
                if (!String.IsNullOrEmpty(path[i].NativeName) && ScoreNameAgainstSpec(path[i].NativeName, spec, out tok) > 0) return true;
            }
            return false;
        }

        internal static bool AllowEnumField(List<StatPathStep> path, StatQuerySpec spec)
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

        internal static bool HasAnyToken(List<string> tokens, HashSet<string> table)
        {
            for (int i = 0; i < tokens.Count; ++i)
                if (table.Contains(tokens[i])) return true;
            return false;
        }

        internal static bool ShouldSkipMemberName(string name)
        {
            if (String.IsNullOrEmpty(name)) return true;
            if (name.StartsWith("Native", StringComparison.Ordinal) && name.Contains("Ptr")) return true;
            return name == "Pointer" || name == "ObjectClass" || name == "WasCollected"
                || name == "m_CachedPtr" || name == "m_InstanceID" || name == "m_UnityRuntimeErrorString";
        }

        internal static Type MemberType(MemberInfo m)
        {
            var f = m as FieldInfo;
            if (f != null) return f.FieldType;
            var p = m as PropertyInfo;
            return p != null ? p.PropertyType : null;
        }

        internal static bool IsMemberWritable(MemberInfo m)
        {
            var f = m as FieldInfo;
            if (f != null) return !f.IsInitOnly && !f.IsLiteral;
            var p = m as PropertyInfo;
            return p != null && p.CanWrite;
        }

        // T1 Fields-Only: only reads FieldInfo.GetValue; IL2CPP FieldBacked properties must go through host.TryReadMember -> SafeNativeMemory.
        internal static object ReadMember(MemberInfo m, object owner)
        {
            var f = m as FieldInfo;
            return f != null ? f.GetValue(owner) : null;
        }

        internal static bool IsPlainScalar(Type t)
        {
            return (t.IsPrimitive && t != typeof(IntPtr) && t != typeof(UIntPtr))
                || t.IsEnum || t == typeof(string) || t == typeof(decimal);
        }

        internal static bool IsFloatingType(Type t)
        {
            return t == typeof(float) || t == typeof(double);
        }

        internal static bool IsIntegralType(Type t)
        {
            return t == typeof(byte) || t == typeof(sbyte) || t == typeof(short) || t == typeof(ushort)
                || t == typeof(int) || t == typeof(uint) || t == typeof(long) || t == typeof(ulong);
        }

        internal static bool IsNumericType(Type t)
        {
            return IsIntegralType(t) || IsFloatingType(t) || t == typeof(decimal);
        }

        internal static string FormatValue(object value)
        {
            if (value == null) return "null";
            if (value is float) return ((float)value).ToString("R", CultureInfo.InvariantCulture);
            if (value is double) return ((double)value).ToString("R", CultureInfo.InvariantCulture);
            return Convert.ToString(value, CultureInfo.InvariantCulture) ?? "";
        }

        internal static bool IsUnityObjectType(Type type, ScanDiagnostics diag = null)
        {
            for (var current = type; current != null; )
            {
                if (current.FullName == "UnityEngine.Object") return true;
                var baseRes = SafeRuntimeReader.TryGetBaseType(current, diag);
                if (!baseRes.Ok) return false;
                current = baseRes.Value;
            }
            return false;
        }

        internal static bool IsGameType(Type type, ScanDiagnostics diag = null)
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
                || full.StartsWith("UnityTools.", StringComparison.Ordinal)
                || full.StartsWith("Live2D.Cubism.", StringComparison.Ordinal)
                || full.StartsWith("UniRx.", StringComparison.Ordinal)
                || full.StartsWith("Sirenix.", StringComparison.Ordinal)
                || full.StartsWith("Cysharp.", StringComparison.Ordinal))
                return false;
            var asmRes = SafeRuntimeReader.TryGetAssemblyName(type, diag);
            if (!asmRes.Ok) return false;
            return !TypeSearch.ExcludedFromValueScan(asmRes.Value);
        }

        internal static bool IsDictionary(object val, Type type, ScanDiagnostics diag = null)
        {
            if (val is IDictionary) return true;
            var full = type.FullName ?? "";
            if (!full.Contains("Dictionary`2")) return false;
            if (full.StartsWith("Il2CppSystem.Collections.Generic.Dictionary`2", StringComparison.Ordinal)) return true;
            var propRes = SafeRuntimeReader.TryRead(() => type.GetProperty("Keys", BindingFlags.Instance | BindingFlags.Public), diag, "type", type.Name);
            return propRes.Ok && propRes.Value != null;
        }

        internal static bool IsTraversableList(object val, Type type, ScanDiagnostics diag = null)
        {
            var full = type.FullName ?? "";
            if (!(val is IList) && !full.StartsWith("Il2CppSystem.Collections.Generic.List`", StringComparison.Ordinal)) return false;
            Type elem = null;
            if (type.IsArray) elem = type.GetElementType();
            else if (type.IsGenericType)
            {
                var argsRes = SafeRuntimeReader.TryRead(() => type.GetGenericArguments(), diag, "type", type.Name);
                if (argsRes.Ok && argsRes.Value != null && argsRes.Value.Length == 1) elem = argsRes.Value[0];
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

        internal static PropertyInfo FindIndexer(Type type, ScanDiagnostics diag = null)
        {
            var propsRes = SafeRuntimeReader.TryGetProperties(type, BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic, diag);
            if (!propsRes.Ok) return null;
            foreach (var p in propsRes.Value)
            {
                if (p.Name != "Item") continue;
                var idxLen = SafeRuntimeReader.TryGetIndexParametersLength(p, diag);
                if (idxLen.Ok && idxLen.Value == 1) return p;
            }
            return null;
        }

        internal static IEnumerable<object> EnumerateDynamic(object sequence, ScanDiagnostics diag = null)
        {
            if (sequence == null) yield break;
            var enumerable = sequence as IEnumerable;
            if (enumerable != null)
            {
                IEnumerator enumerator;
                try { enumerator = enumerable.GetEnumerator(); }
                catch (Exception error)
                {
                    if (diag != null) diag.RecordEntryFault(error, "IEnumerable.GetEnumerator");
                    yield break;
                }
                if (enumerator == null) yield break;
                try
                {
                    while (true)
                    {
                        bool moved;
                        try { moved = enumerator.MoveNext(); }
                        catch (Exception error)
                        {
                            if (diag != null) diag.RecordEntryFault(error, "IEnumerable.MoveNext");
                            yield break;
                        }
                        if (!moved) yield break;
                        object item;
                        try { item = enumerator.Current; }
                        catch (Exception error)
                        {
                            if (diag != null) diag.RecordEntryFault(error, "IEnumerable.Current");
                            continue;
                        }
                        yield return item;
                    }
                }
                finally
                {
                    var disp = enumerator as IDisposable;
                    if (disp != null) { try { disp.Dispose(); } catch { } }
                }
            }

            MethodInfo get;
            object dynEnum;
            MethodInfo move;
            MethodInfo getCurrent;
            try
            {
                get = sequence.GetType().GetMethod("GetEnumerator", Type.EmptyTypes);
                if (get == null || !UnsafeInteropGuard.IsSafe(get)) yield break;
                dynEnum = get.Invoke(sequence, null);
                if (dynEnum == null) yield break;
                move = dynEnum.GetType().GetMethod("MoveNext");
                getCurrent = dynEnum.GetType().GetMethod("get_Current", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic, null, Type.EmptyTypes, null);
                if (move == null || getCurrent == null || !UnsafeInteropGuard.IsSafe(move) || !UnsafeInteropGuard.IsSafe(getCurrent)) yield break;
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordEntryFault(error, "DynamicEnumerator.Init");
                yield break;
            }

            try
            {
                while (true)
                {
                    bool moved;
                    try { moved = (bool)move.Invoke(dynEnum, null); }
                    catch (Exception error)
                    {
                        if (diag != null) diag.RecordEntryFault(error, "DynamicEnumerator.MoveNext");
                        yield break;
                    }
                    if (!moved) yield break;
                    object item;
                    try { item = getCurrent.Invoke(dynEnum, null); }
                    catch (Exception error)
                    {
                        if (diag != null) diag.RecordEntryFault(error, "DynamicEnumerator.Current");
                        continue;
                    }
                    yield return item;
                }
            }
            finally
            {
                var disp = dynEnum as IDisposable;
                if (disp != null) { try { disp.Dispose(); } catch { } }
            }
        }
    }
}
