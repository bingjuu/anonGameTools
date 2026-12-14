using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using System.Text;
using SimpleJSON;

namespace UnityTools
{
    // 候选数值评分、兄弟字段采集、结果序列化与静态类纯元数据预过滤。
    internal static class StatScorer
    {
        private const int MaxSiblings = 8;

        internal static bool HasDataCandidate(List<StatHitRecord> hits)
        {
            for (int i = 0; i < hits.Count; ++i)
            {
                var h = hits[i];
                if (h.IsObscured) return true;
                if (h.Writable && !h.IsUiNoise) return true;
            }
            return false;
        }

        internal static bool TryTrackHit(Dictionary<object, HashSet<string>> seenHits, StatHitRecord hit, StatHost host)
        {
            var rootKey = StatDecoder.IdentityOf(hit.Root, host);
            if (rootKey == null) return true;
            HashSet<string> paths;
            if (!seenHits.TryGetValue(rootKey, out paths))
            {
                paths = new HashSet<string>(StringComparer.Ordinal);
                seenHits[rootKey] = paths;
            }
            var sb = new StringBuilder();
            for (int i = 0; i < hit.Path.Count; ++i)
            {
                if (i > 0) sb.Append('.');
                var step = hit.Path[i];
                if (step.Member != null) sb.Append(step.Member.Name ?? "");
                else if (step.IsKey) sb.Append("[k:").Append(step.KeyText ?? "").Append(']');
                else sb.Append("[i:").Append(step.Index.ToString(CultureInfo.InvariantCulture)).Append(']');
            }
            return paths.Add(sb.ToString());
        }

        internal static void EvaluateCandidate(
            object root,
            string source,
            object siblingOwner,
            string siblingExcludeKey,
            List<StatPathStep> path,
            object value,
            Type valueType,
            bool writable,
            bool isObscured,
            string obscuredLabel,
            string unwrappedLabel,
            StatQuerySpec spec,
            List<StatHitRecord> hits,
            bool isNarrowRecheck = false)
        {
            if (value == null) return;
            var valueText = StatDecoder.FormatValue(value);

            bool valueExact = false;
            bool valueApprox = false;
            if (spec.HasCurrentValue)
            {
                if (!StatDecoder.MatchesCurrentValue(value, valueText, valueType, spec, out valueExact, out valueApprox))
                    return;
            }

            var rootType = root as Type ?? root.GetType();
            var rootTypeName = rootType.Name ?? "";
            var rootTypeTokens = StatDecoder.Tokenize(rootTypeName);

            string leafRawName = path.Count > 0 ? path[path.Count - 1].MatchName : "";
            string effectiveName = leafRawName;
            string effectiveNativeName = path.Count > 0 ? path[path.Count - 1].NativeName : null;
            if (!String.IsNullOrEmpty(unwrappedLabel) && path.Count >= 2)
            {
                effectiveName = path[path.Count - 2].MatchName;
                if (!String.IsNullOrEmpty(path[path.Count - 2].NativeName))
                    effectiveNativeName = path[path.Count - 2].NativeName;
            }
            if (String.IsNullOrEmpty(effectiveName))
            {
                for (int i = path.Count - 1; i >= 0; --i)
                {
                    if (!String.IsNullOrEmpty(path[i].MatchName)) { effectiveName = path[i].MatchName; break; }
                }
            }

            var reasons = new List<string>();
            int score = 0;
            bool keywordMatched = false;

            if (spec.HasKeywords)
            {
                string matchedToken;
                int nameScore = StatDecoder.ScoreNameAgainstSpec(effectiveName, spec, out matchedToken);
                bool matchedViaNative = false;
                if (!String.IsNullOrEmpty(effectiveNativeName))
                {
                    string nativeToken;
                    int nativeScore = StatDecoder.ScoreNameAgainstSpec(effectiveNativeName, spec, out nativeToken);
                    if (nativeScore > nameScore)
                    {
                        nameScore = nativeScore;
                        matchedToken = nativeToken;
                        matchedViaNative = true;
                    }
                }
                if (nameScore > 0)
                {
                    keywordMatched = true;
                    score += nameScore;
                    reasons.Add((matchedViaNative ? "native-member-match:" : (String.IsNullOrEmpty(unwrappedLabel) ? "member-match:" : "path-match:")) + matchedToken);
                }
                else
                {
                    int bestAncestor = 0;
                    string bestAncestorToken = null;
                    for (int i = 0; i < path.Count - 1; ++i)
                    {
                        string tok;
                        int ancScore = StatDecoder.ScoreNameAgainstSpec(path[i].MatchName, spec, out tok);
                        if (!String.IsNullOrEmpty(path[i].NativeName))
                        {
                            string ntok;
                            int nativeAncScore = StatDecoder.ScoreNameAgainstSpec(path[i].NativeName, spec, out ntok);
                            if (nativeAncScore > ancScore) { ancScore = nativeAncScore; tok = ntok; }
                        }
                        if (ancScore > bestAncestor) { bestAncestor = ancScore; bestAncestorToken = tok; }
                    }
                    if (bestAncestor > 0)
                    {
                        keywordMatched = true;
                        score += Math.Max(20, bestAncestor - 10);
                        reasons.Add("path-match:" + bestAncestorToken);
                    }
                }

                string typeMatchToken;
                int typeScore = StatDecoder.ScoreNameAgainstSpec(rootTypeName, spec, out typeMatchToken);
                if (typeScore > 0)
                {
                    if (keywordMatched)
                    {
                        score += 10;
                        reasons.Add("type-match:" + typeMatchToken);
                    }
                    else if (spec.HasCurrentValue || isNarrowRecheck)
                    {
                        keywordMatched = true;
                        score += 15;
                        reasons.Add("type-match:" + typeMatchToken);
                    }
                }

                if (!keywordMatched && !isNarrowRecheck) return;
            }

            if (valueExact) { score += 40; reasons.Add("value-exact"); }
            else if (valueApprox) { score += 30; reasons.Add("value-approx"); }

            bool isRuntimeOwner = StatDecoder.HasAnyToken(rootTypeTokens, StatCatalog.RuntimeOwnerTokens);
            if (!isRuntimeOwner && siblingOwner != null && !ReferenceEquals(siblingOwner, root) && !(siblingOwner is IDictionary))
                isRuntimeOwner = StatDecoder.HasAnyToken(StatDecoder.Tokenize(siblingOwner.GetType().Name ?? ""), StatCatalog.RuntimeOwnerTokens);
            if (isRuntimeOwner)
            {
                score += 20;
                reasons.Add("runtime-owner");
            }

            if (writable)
            {
                score += 15;
                reasons.Add("writable");
            }

            var catKind = spec.Category != null ? spec.Category.Kind : StatCategoryKind.Any;
            bool isNumeric = StatDecoder.IsNumericType(valueType);
            bool isBool = valueType == typeof(bool);
            bool isString = valueType == typeof(string);
            var effectiveTokens = StatDecoder.Tokenize(StatDecoder.NormalizeIdentifier(effectiveName));

            if (catKind == StatCategoryKind.FlagOrGallery)
            {
                if (isBool || StatDecoder.IsIntegralType(valueType)) { score += 20; reasons.Add(isBool ? "bool-flag" : "numeric"); }
                else if (isString) { score -= 15; reasons.Add("string-penalty"); }
            }
            else if (catKind == StatCategoryKind.Numeric || catKind == StatCategoryKind.Inventory || catKind == StatCategoryKind.Any)
            {
                if (isNumeric) { score += 20; reasons.Add("numeric"); }
                else if (isString)
                {
                    if (catKind == StatCategoryKind.Numeric || spec.HasCurrentNumber)
                    {
                        score -= 35;
                        reasons.Add("ui-text-penalty");
                    }
                }
                else if (isBool && catKind == StatCategoryKind.Numeric)
                {
                    score -= 15;
                    reasons.Add("bool-in-numeric-penalty");
                }
            }

            bool isUiNoise = false;

            if (StatDecoder.HasAnyToken(effectiveTokens, StatCatalog.UiMemberSuffixTokens) && !spec.ExplicitlyMentionsNoiseWord)
            {
                isUiNoise = true;
                if (!reasons.Contains("ui-text-penalty"))
                {
                    score -= 35;
                    reasons.Add("ui-text-penalty");
                }
            }

            if (StatDecoder.HasAnyToken(rootTypeTokens, StatCatalog.UiTypeTokens) && !spec.ExplicitlyMentionsNoiseWord)
            {
                if (!isRuntimeOwner) isUiNoise = true;
                score -= 30;
                reasons.Add("ui-view-penalty");
            }

            if (!spec.ExplicitlyMentionsNoiseWord)
            {
                if (StatDecoder.HasAnyToken(effectiveTokens, StatCatalog.CostOrConfigMemberTokens))
                {
                    score -= 35;
                    reasons.Add("cost-or-config-penalty");
                }
                if (StatDecoder.HasAnyToken(rootTypeTokens, StatCatalog.ConfigOrShopTypeTokens))
                {
                    score -= 25;
                    reasons.Add("shop-or-config-type-penalty");
                }
            }

            if (!String.IsNullOrEmpty(unwrappedLabel)) reasons.Add("unwrapped:" + unwrappedLabel);
            if (isObscured)
            {
                score -= 5;
                reasons.Add("obscured-xor-decoded(" + obscuredLabel + ",read-only)");
            }
            score -= Math.Max(0, path.Count - 1) * 2;

            hits.Add(new StatHitRecord
            {
                Root = root,
                Source = source,
                Path = new List<StatPathStep>(path),
                SiblingOwner = siblingOwner,
                SiblingExcludeKey = siblingExcludeKey,
                Value = value,
                ValueText = valueText,
                ValueTypeName = isObscured ? obscuredLabel : (valueType.FullName ?? valueType.Name),
                Writable = writable,
                IsObscured = isObscured,
                IsUiNoise = isUiNoise,
                ObscuredLabel = obscuredLabel,
                UnwrappedLabel = unwrappedLabel,
                NativeName = effectiveNativeName,
                Score = score,
                Reason = String.Join(", ", reasons.ToArray())
            });
        }

        internal static JSONObject BuildCandidateRow(StatHitRecord hit, StatHost host, StatTraversal traversal)
        {
            var rootType = hit.Root as Type ?? hit.Root.GetType();
            var objectId = hit.Root is Type
                ? (host.RegisterType != null ? host.RegisterType((Type)hit.Root) : host.Register(hit.Root))
                : host.Register(hit.Root);

            var pathArr = new JSONArray();
            for (int i = 0; i < hit.Path.Count; ++i) pathArr.Add(hit.Path[i].ToJson());

            var row = new JSONObject();
            row["objectId"] = objectId ?? "";
            row["type"] = rootType.AssemblyQualifiedName ?? rootType.FullName ?? rootType.Name;
            row["name"] = (host.NameOf != null ? host.NameOf(hit.Root) : null) ?? rootType.Name;
            row["source"] = hit.Source ?? (hit.Root is Type ? "static-type" : "component");
            row["path"] = pathArr;
            if (!String.IsNullOrEmpty(hit.NativeName)) row["nativeName"] = hit.NativeName;
            row["value"] = hit.ValueText ?? "";
            row["valueType"] = hit.ValueTypeName ?? "";
            row["writable"] = hit.Writable;
            row["score"] = hit.Score;
            row["reason"] = hit.Reason ?? "";
            if (!String.IsNullOrEmpty(hit.MatchedVia)) row["matchedVia"] = hit.MatchedVia;
            row["siblings"] = CollectSiblings(hit.SiblingOwner, hit.SiblingExcludeKey, host, traversal);
            return row;
        }

        private static JSONObject CollectSiblings(object owner, string excludeKey, StatHost host, StatTraversal traversal)
        {
            var siblings = new JSONObject();
            if (owner == null) return siblings;

            var idict = owner as IDictionary;
            if (idict != null)
            {
                int count = 0;
                foreach (DictionaryEntry entry in idict)
                {
                    if (count >= MaxSiblings) break;
                    if (entry.Key == null || entry.Value == null) continue;
                    var keyText = Convert.ToString(entry.Key, CultureInfo.InvariantCulture) ?? "";
                    if (keyText.Length == 0 || StringComparer.Ordinal.Equals(keyText, excludeKey)) continue;
                    string sVal;
                    if (TryDescribeSiblingValue(entry.Value, host, traversal, out sVal))
                    {
                        siblings[keyText] = sVal;
                        ++count;
                    }
                }
                return siblings;
            }

            bool isStatic = owner is Type;
            var ownerType = isStatic ? (Type)owner : owner.GetType();
            var members = traversal.GetFieldMembers(ownerType, isStatic, host);
            var target = isStatic ? null : owner;
            int added = 0;

            for (int i = 0; i < members.Count && added < MaxSiblings; ++i)
            {
                var m = members[i];
                var mName = m.Name ?? "";
                if (mName.Length == 0 || StatDecoder.ShouldSkipMemberName(mName) || StringComparer.Ordinal.Equals(mName, excludeKey)) continue;
                if (m.DeclaringType != null && !StatDecoder.IsGameType(m.DeclaringType) && !ownerType.IsValueType) continue;
                var mType = StatDecoder.MemberType(m);
                if (mType == null || mType.IsEnum) continue;

                object val;
                try
                {
                    if (host.TryReadMember == null || !host.TryReadMember(owner, m, out val))
                        val = StatDecoder.ReadMember(m, target);
                }
                catch { continue; }
                string sVal;
                if (TryDescribeSiblingValue(val, host, traversal, out sVal))
                {
                    siblings[mName] = sVal;
                    ++added;
                }
            }
            return siblings;
        }

        private static bool TryDescribeSiblingValue(object rawVal, StatHost host, StatTraversal traversal, out string text)
        {
            text = null;
            if (rawVal == null) return false;

            object decoded;
            Type decodedType;
            string obsLabel;
            if (StatDecoder.TryDecodeObscured(rawVal, out decoded, out decodedType, out obsLabel))
            {
                text = StatDecoder.FormatValue(decoded);
                return true;
            }

            var type = rawVal.GetType();
            if (StatDecoder.IsPlainScalar(type))
            {
                if (type.IsEnum) return false;
                var s = StatDecoder.FormatValue(rawVal);
                if (s.Length > 64) return false;
                text = s;
                return true;
            }

            try
            {
                var val = host.Project(rawVal);
                if (val == null || !host.IsAlive(val)) return false;
                object nullableVal;
                Type nullableType;
                bool hasNullable;
                if (NullableValue.TryUnwrap(val, val.GetType(), out nullableVal, out nullableType, out hasNullable))
                {
                    if (!hasNullable || nullableVal == null || !StatDecoder.IsPlainScalar(nullableVal.GetType()) || nullableVal.GetType().IsEnum) return false;
                    var ns = StatDecoder.FormatValue(nullableVal);
                    if (ns.Length <= 64) { text = ns; return true; }
                    return false;
                }
                MemberInfo innerMember;
                object innerVal;
                string wrapperLabel;
                if (StatDecoder.TryUnwrapWrapper(val, host, traversal, out innerMember, out innerVal, out wrapperLabel)
                    && innerVal != null && StatDecoder.IsPlainScalar(innerVal.GetType()) && !innerVal.GetType().IsEnum)
                {
                    var s = StatDecoder.FormatValue(innerVal);
                    if (s.Length <= 64) { text = s; return true; }
                }
            }
            catch { }
            return false;
        }

        internal static bool ShouldScanStaticType(Type type, StatQuerySpec spec, StatHost host, StatTraversal traversal)
        {
            if (type == null || type.IsInterface || type.IsEnum || type.ContainsGenericParameters) return false;
            if (typeof(Delegate).IsAssignableFrom(type) || type.Name.Contains("PrivateImplementationDetails")) return false;
            if (!StatDecoder.IsGameType(type)) return false;
            var asmName = type.Assembly.GetName().Name ?? "";
            if (TypeSearch.ExcludedFromValueScan(asmName)) return false;

            var staticMembers = traversal.GetFieldMembers(type, true, host);
            if (staticMembers.Count == 0) return false;

            bool staticReady = host.IsStaticClassReady == null || host.IsStaticClassReady(type);

            if (spec.HasKeywords)
            {
                if (host.IsStaticClassReady != null && !staticReady) return false;
                string tok;
                if (StatDecoder.ScoreNameAgainstSpec(type.Name, spec, out tok) > 0) return true;
                bool hasRenamedField = false;
                for (int i = 0; i < staticMembers.Count; ++i)
                {
                    var m = staticMembers[i];
                    var mn = m.Name ?? "";
                    if (mn.StartsWith("field_Public_", StringComparison.Ordinal) || mn.StartsWith("field_Private_", StringComparison.Ordinal))
                        hasRenamedField = true;
                    if (StatDecoder.ScoreNameAgainstSpec(mn, spec, out tok) > 0) return true;
                    if (host.NativeMemberName != null && staticReady)
                    {
                        string nativeName = null;
                        try { nativeName = host.NativeMemberName(type, m); }
                        catch { nativeName = null; }
                        if (!String.IsNullOrEmpty(nativeName) && StatDecoder.ScoreNameAgainstSpec(nativeName, spec, out tok) > 0) return true;
                    }
                    var mt = StatDecoder.MemberType(m);
                    if (mt != null && StatDecoder.IsGameType(mt) && !mt.IsEnum && !StatDecoder.IsPlainScalar(mt) && !StatDecoder.IsUnityObjectType(mt))
                    {
                        var instMembers = traversal.GetFieldMembers(mt, false, host);
                        for (int j = 0; j < instMembers.Count; ++j)
                        {
                            var imn = instMembers[j].Name ?? "";
                            if (imn.StartsWith("field_Public_", StringComparison.Ordinal) || imn.StartsWith("field_Private_", StringComparison.Ordinal))
                                hasRenamedField = true;
                            if (StatDecoder.ScoreNameAgainstSpec(imn, spec, out tok) > 0) return true;
                        }
                    }
                }
                if (staticReady && (host.NativeMemberName != null || hasRenamedField))
                {
                    if (hasRenamedField || StatDecoder.HasAnyToken(StatDecoder.Tokenize(type.Name), StatCatalog.RuntimeOwnerTokens))
                        return true;
                }
                return false;
            }

            if (host.IsStaticClassReady != null)
                return staticReady;

            var hints = TypeSearch.Hints(type);
            for (int i = 0; i < hints.Count; ++i)
                if ((hints[i].Value ?? "").StartsWith("singleton:", StringComparison.Ordinal)) return true;
            if (StatDecoder.HasAnyToken(StatDecoder.Tokenize(type.Name), StatCatalog.RuntimeOwnerTokens)) return true;
            for (int i = 0; i < staticMembers.Count; ++i)
            {
                var mn = staticMembers[i].Name ?? "";
                if (mn.StartsWith("field_", StringComparison.Ordinal)) return true;
            }
            return false;
        }
    }
}
