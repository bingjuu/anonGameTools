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

        internal static bool TryTrackHit(Dictionary<object, HashSet<string>> seenHits, StatHitRecord hit, StatHost host, WeakHandleRegistry hitHandles = null)
        {
            var rootObj = hit.ResolveRoot(hitHandles ?? WeakHandleRegistry.Shared);
            if (rootObj == null) return false;
            var rootKey = StatDecoder.IdentityOf(rootObj, host);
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
                else if (!String.IsNullOrEmpty(step.MemberName)) sb.Append(step.MemberName);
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
            bool isVariableStore = !String.IsNullOrEmpty(source) && source.EndsWith("-variable", StringComparison.Ordinal);

            object parsedStoreScalar = null;
            Type parsedStoreType = null;
            if (isVariableStore && value is string)
                StatDecoder.TryParseVariableStoreScalar((string)value, out parsedStoreScalar, out parsedStoreType);

            bool valueExact = false;
            bool valueApprox = false;
            if (spec.HasCurrentValue)
            {
                bool matched = StatDecoder.MatchesCurrentValue(value, valueText, valueType, spec, out valueExact, out valueApprox);
                if (!matched && parsedStoreScalar != null && parsedStoreType != null)
                    matched = StatDecoder.MatchesCurrentValue(parsedStoreScalar, valueText, parsedStoreType, spec, out valueExact, out valueApprox);
                if (!matched)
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
            var evalType = (isVariableStore && parsedStoreType != null) ? parsedStoreType : valueType;
            bool isNumeric = StatDecoder.IsNumericType(evalType);
            bool isBool = evalType == typeof(bool);
            bool isString = evalType == typeof(string);
            var effectiveTokens = StatDecoder.Tokenize(StatDecoder.NormalizeIdentifier(effectiveName));

            if (catKind == StatCategoryKind.FlagOrGallery)
            {
                if (isBool || StatDecoder.IsIntegralType(evalType) || (isVariableStore && isNumeric)) { score += 20; reasons.Add(isBool ? "bool-flag" : "numeric"); }
                else if (isString && !isVariableStore) { score -= 15; reasons.Add("string-penalty"); }
            }
            else if (catKind == StatCategoryKind.Numeric || catKind == StatCategoryKind.Inventory || catKind == StatCategoryKind.Any)
            {
                if (isNumeric) { score += 20; reasons.Add("numeric"); }
                else if (isString && !isVariableStore)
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

            if (!isVariableStore && StatDecoder.HasAnyToken(effectiveTokens, StatCatalog.UiMemberSuffixTokens) && !spec.ExplicitlyMentionsNoiseWord)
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

            var reg = spec.HitHandles ?? WeakHandleRegistry.Shared;
            var rootHandle = reg.Track(root, checkUnityAlive: !(root is Type));
            var siblingHandle = siblingOwner == null
                ? null
                : (ReferenceEquals(siblingOwner, root)
                    ? null
                    : reg.Track(siblingOwner, checkUnityAlive: !(siblingOwner is Type)));

            hits.Add(new StatHitRecord
            {
                RootHandle = rootHandle,
                Source = source,
                Path = new List<StatPathStep>(path),
                SiblingOwnerHandle = siblingHandle,
                SiblingExcludeKey = siblingExcludeKey,
                SnapshotEpoch = spec.SnapshotEpoch,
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

        internal static JSONObject BuildCandidateRow(StatHitRecord hit, StatHost host, StatTraversal traversal, WeakHandleRegistry hitHandles = null, ScanDiagnostics diag = null)
        {
            var reg = hitHandles ?? WeakHandleRegistry.Shared;
            var rootObj = hit.ResolveRoot(reg);
            if (rootObj == null) return null;
            var siblingObj = hit.SiblingOwnerHandle != null ? hit.ResolveSiblingOwner(reg) : rootObj;

            var rootType = rootObj as Type ?? rootObj.GetType();
            var objectId = rootObj is Type
                ? (host.RegisterType != null ? host.RegisterType((Type)rootObj) : host.Register(rootObj))
                : host.Register(rootObj);

            var pathArr = new JSONArray();
            for (int i = 0; i < hit.Path.Count; ++i) pathArr.Add(hit.Path[i].ToJson());

            string displayName = null;
            if (host.NameOf != null)
            {
                var nameRes = SafeRuntimeReader.TryRead(() => host.NameOf(rootObj), diag, "root", rootType.Name);
                if (nameRes.Ok) displayName = nameRes.Value;
            }

            var row = new JSONObject();
            row["objectId"] = objectId ?? "";
            row["type"] = rootType.AssemblyQualifiedName ?? rootType.FullName ?? rootType.Name;
            row["name"] = displayName ?? rootType.Name;
            row["source"] = hit.Source ?? (rootObj is Type ? "static-type" : "component");
            row["path"] = pathArr;
            if (!String.IsNullOrEmpty(hit.NativeName)) row["nativeName"] = hit.NativeName;
            row["value"] = hit.ValueText ?? "";
            row["valueType"] = hit.ValueTypeName ?? "";
            row["writable"] = hit.Writable;
            row["score"] = hit.Score;
            row["reason"] = hit.Reason ?? "";
            if (!String.IsNullOrEmpty(hit.MatchedVia)) row["matchedVia"] = hit.MatchedVia;
            row["siblings"] = CollectSiblings(siblingObj, hit.SiblingExcludeKey, host, traversal, diag);
            return row;
        }

        private static JSONObject CollectSiblings(object owner, string excludeKey, StatHost host, StatTraversal traversal, ScanDiagnostics diag)
        {
            var siblings = new JSONObject();
            if (owner == null) return siblings;

            var idict = owner as IDictionary;
            if (idict != null)
            {
                var entriesRes = SafeRuntimeReader.TryReadDictionaryEntries(idict, MaxSiblings * 4, diag);
                if (!entriesRes.Ok || entriesRes.Value == null) return siblings;
                int count = 0;
                for (int i = 0; i < entriesRes.Value.Count && count < MaxSiblings; ++i)
                {
                    var entry = entriesRes.Value[i];
                    if (entry.Key == null || entry.Value == null) continue;
                    string keyText;
                    try { keyText = Convert.ToString(entry.Key, CultureInfo.InvariantCulture) ?? ""; }
                    catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, "SiblingDictKey"); continue; }
                    if (keyText.Length == 0 || StringComparer.Ordinal.Equals(keyText, excludeKey)) continue;
                    string sVal;
                    if (TryDescribeSiblingValue(entry.Value, host, traversal, diag, out sVal))
                    {
                        siblings[keyText] = sVal;
                        ++count;
                    }
                }
                return siblings;
            }

            bool isStatic = owner is Type;
            Type ownerType;
            try { ownerType = isStatic ? (Type)owner : owner.GetType(); }
            catch (Exception error) { if (diag != null) diag.RecordTypeFault(error, "CollectSiblings"); return siblings; }
            var members = traversal.GetFieldMembers(ownerType, isStatic, host, diag);
            var target = isStatic ? null : owner;
            int added = 0;

            for (int i = 0; i < members.Count && added < MaxSiblings; ++i)
            {
                var m = members[i];
                var mName = m.Name ?? "";
                if (mName.Length == 0 || StatDecoder.ShouldSkipMemberName(mName) || StringComparer.Ordinal.Equals(mName, excludeKey)) continue;
                Type declType;
                try { declType = m.DeclaringType; }
                catch (Exception error) { if (diag != null) diag.RecordMemberFault(error, mName); continue; }
                if (declType != null && !StatDecoder.IsGameType(declType, diag) && !ownerType.IsValueType) continue;
                var mTypeRes = SafeRuntimeReader.TryGetMemberType(m, diag);
                if (!mTypeRes.Ok || mTypeRes.Value == null || mTypeRes.Value.IsEnum) continue;

                object val;
                try
                {
                    if (host.TryReadMember == null || !host.TryReadMember(owner, m, out val))
                        val = StatDecoder.ReadMember(m, target);
                }
                catch (Exception error)
                {
                    if (diag != null) diag.RecordMemberFault(error, mName);
                    continue;
                }
                string sVal;
                if (TryDescribeSiblingValue(val, host, traversal, diag, out sVal))
                {
                    siblings[mName] = sVal;
                    ++added;
                }
            }
            return siblings;
        }

        private static bool TryDescribeSiblingValue(object rawVal, StatHost host, StatTraversal traversal, ScanDiagnostics diag, out string text)
        {
            text = null;
            if (rawVal == null) return false;

            object decoded;
            Type decodedType;
            string obsLabel;
            if (StatDecoder.TryDecodeObscured(rawVal, out decoded, out decodedType, out obsLabel, diag))
            {
                text = StatDecoder.FormatValue(decoded);
                return true;
            }

            try
            {
                var type = rawVal.GetType();
                if (StatDecoder.IsPlainScalar(type))
                {
                    if (type.IsEnum) return false;
                    var s = StatDecoder.FormatValue(rawVal);
                    if (s.Length > 64) return false;
                    text = s;
                    return true;
                }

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
                if (StatDecoder.TryUnwrapWrapper(val, host, traversal, out innerMember, out innerVal, out wrapperLabel, diag)
                    && innerVal != null && StatDecoder.IsPlainScalar(innerVal.GetType()) && !innerVal.GetType().IsEnum)
                {
                    var s = StatDecoder.FormatValue(innerVal);
                    if (s.Length <= 64) { text = s; return true; }
                }
            }
            catch { }
            return false;
        }

        internal static bool ShouldScanStaticType(Type type, StatQuerySpec spec, StatHost host, StatTraversal traversal, ScanDiagnostics diag = null)
        {
            if (type == null) return false;
            try
            {
                if (type.IsInterface || type.IsEnum || type.ContainsGenericParameters) return false;
                var isDel = SafeRuntimeReader.TryIsAssignableFrom(typeof(Delegate), type, diag);
                if (!isDel.Ok || isDel.Value) return false;
                if ((type.Name ?? "").Contains("PrivateImplementationDetails")) return false;
                if (!StatDecoder.IsGameType(type, diag)) return false;
                var asmRes = SafeRuntimeReader.TryGetAssemblyName(type, diag);
                if (!asmRes.Ok || TypeSearch.ExcludedFromValueScan(asmRes.Value)) return false;

                var staticMembers = traversal.GetFieldMembers(type, true, host, diag);
                if (staticMembers.Count == 0) return false;

                bool staticReady = true;
                if (host.IsStaticClassReady != null)
                {
                    var readyRes = SafeRuntimeReader.TryCheckBool(() => host.IsStaticClassReady(type), diag, "type", type.Name);
                    if (!readyRes.Ok) return false;
                    staticReady = readyRes.Value;
                }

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
                        var mtRes = SafeRuntimeReader.TryGetMemberType(m, diag);
                        var mt = mtRes.Ok ? mtRes.Value : null;
                        if (mt != null && StatDecoder.IsGameType(mt, diag) && !mt.IsEnum && !StatDecoder.IsPlainScalar(mt) && !StatDecoder.IsUnityObjectType(mt, diag))
                        {
                            var instMembers = traversal.GetFieldMembers(mt, false, host, diag);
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

                var hints = TypeSearch.Hints(type, diag);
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
            catch (Exception error)
            {
                if (diag != null) diag.RecordTypeFault(error, type.Name);
                return false;
            }
        }
    }
}
