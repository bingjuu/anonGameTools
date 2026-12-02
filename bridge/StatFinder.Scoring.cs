using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    public sealed partial class StatFinder
    {
        private void EvaluateCandidate(
            object root,
            string source,
            object siblingOwner,
            string siblingExcludeKey,
            List<PathStep> path,
            object value,
            Type valueType,
            bool writable,
            bool isObscured,
            string obscuredLabel,
            string unwrappedLabel,
            QuerySpec spec,
            List<HitRecord> hits,
            bool isNarrowRecheck = false)
        {
            if (value == null) return;
            var valueText = FormatValue(value);

            // 1. currentValue 过滤（精确 + 浮点容差）
            bool valueExact = false;
            bool valueApprox = false;
            if (spec.HasCurrentValue)
            {
                if (!MatchesCurrentValue(value, valueText, valueType, spec, out valueExact, out valueApprox))
                    return;
            }

            // 2. 关键词匹配与评分
            var rootType = root as Type ?? root.GetType();
            var rootTypeName = rootType.Name ?? "";
            var rootTypeTokens = Tokenize(rootTypeName);

            // 收集路径中的有效命名段（若末尾是包装器内部字段如 "value"，主匹配名取其父段名）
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
                int nameScore = ScoreNameAgainstSpec(effectiveName, spec, out matchedToken);
                bool matchedViaNative = false;
                if (!String.IsNullOrEmpty(effectiveNativeName))
                {
                    string nativeToken;
                    int nativeScore = ScoreNameAgainstSpec(effectiveNativeName, spec, out nativeToken);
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
                    // 检查更外层路径段（如 ["goldData", "current"] 或 ["inventory", {"key":"potion"}, "count"]）
                    int bestAncestor = 0;
                    string bestAncestorToken = null;
                    for (int i = 0; i < path.Count - 1; ++i)
                    {
                        string tok;
                        int ancScore = ScoreNameAgainstSpec(path[i].MatchName, spec, out tok);
                        if (!String.IsNullOrEmpty(path[i].NativeName))
                        {
                            string ntok;
                            int nativeAncScore = ScoreNameAgainstSpec(path[i].NativeName, spec, out ntok);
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

                // 类型名加分（仅在已有成员匹配，或按值搜索时辅助区分）
                string typeMatchToken;
                int typeScore = ScoreNameAgainstSpec(rootTypeName, spec, out typeMatchToken);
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

            // 3. 数值/值匹配加分
            if (valueExact) { score += 40; reasons.Add("value-exact"); }
            else if (valueApprox) { score += 30; reasons.Add("value-approx"); }

            // 4. 运行时数据宿主加分（Player / Runtime / Model / Save / Profile 等）
            bool isRuntimeOwner = HasAnyToken(rootTypeTokens, RuntimeOwnerTokens);
            if (!isRuntimeOwner && siblingOwner != null && !ReferenceEquals(siblingOwner, root) && !(siblingOwner is IDictionary))
                isRuntimeOwner = HasAnyToken(Tokenize(siblingOwner.GetType().Name ?? ""), RuntimeOwnerTokens);
            if (isRuntimeOwner)
            {
                score += 20;
                reasons.Add("runtime-owner");
            }

            // 5. 可写性加分
            if (writable)
            {
                score += 15;
                reasons.Add("writable");
            }

            // 6. 值类型适配度加减分
            var catKind = spec.Category != null ? spec.Category.Kind : CategoryKind.Any;
            bool isNumeric = IsNumericType(valueType);
            bool isBool = valueType == typeof(bool);
            bool isString = valueType == typeof(string);
            var effectiveTokens = Tokenize(NormalizeIdentifier(effectiveName));

            if (catKind == CategoryKind.FlagOrGallery)
            {
                if (isBool || IsIntegralType(valueType)) { score += 20; reasons.Add(isBool ? "bool-flag" : "numeric"); }
                else if (isString) { score -= 15; reasons.Add("string-penalty"); }
            }
            else if (catKind == CategoryKind.Numeric || catKind == CategoryKind.Inventory || catKind == CategoryKind.Any)
            {
                if (isNumeric) { score += 20; reasons.Add("numeric"); }
                else if (isString)
                {
                    if (catKind == CategoryKind.Numeric || spec.HasCurrentNumber)
                    {
                        score -= 35;
                        reasons.Add("ui-text-penalty");
                    }
                }
                else if (isBool && catKind == CategoryKind.Numeric)
                {
                    score -= 15;
                    reasons.Add("bool-in-numeric-penalty");
                }
            }

            bool isUiNoise = false;

            // 字段名带 UI 文本后缀（如 moneyText / hpLabel）
            if (HasAnyToken(effectiveTokens, UiMemberSuffixTokens) && !spec.ExplicitlyMentionsNoiseWord)
            {
                isUiNoise = true;
                if (!reasons.Contains("ui-text-penalty"))
                {
                    score -= 35;
                    reasons.Add("ui-text-penalty");
                }
            }

            // 7. UI / View / Panel / Renderer 类型降权
            if (HasAnyToken(rootTypeTokens, UiTypeTokens) && !spec.ExplicitlyMentionsNoiseWord)
            {
                if (!isRuntimeOwner) isUiNoise = true;
                score -= 30;
                reasons.Add("ui-view-penalty");
            }

            // 8. 商店/抽卡/消耗/配置/敌人类型或字段降权
            if (!spec.ExplicitlyMentionsNoiseWord)
            {
                if (HasAnyToken(effectiveTokens, CostOrConfigMemberTokens))
                {
                    score -= 35;
                    reasons.Add("cost-or-config-penalty");
                }
                if (HasAnyToken(rootTypeTokens, ConfigOrShopTypeTokens))
                {
                    score -= 25;
                    reasons.Add("shop-or-config-type-penalty");
                }
            }

            // 9. 包装器 / Obscured 注解与深度微调
            if (!String.IsNullOrEmpty(unwrappedLabel)) reasons.Add("unwrapped:" + unwrappedLabel);
            if (isObscured)
            {
                score -= 5;
                reasons.Add("obscured-xor-decoded(" + obscuredLabel + ",read-only)");
            }
            score -= Math.Max(0, path.Count - 1) * 2;

            hits.Add(new HitRecord
            {
                Root = root,
                Source = source,
                Path = new List<PathStep>(path),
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

        private JSONObject BuildCandidateRow(HitRecord hit, StatHost host)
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
            row["siblings"] = CollectSiblings(hit.SiblingOwner, hit.SiblingExcludeKey, host);
            return row;
        }

        private JSONObject CollectSiblings(object owner, string excludeKey, StatHost host)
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
                    if (TryDescribeSiblingValue(entry.Value, host, out sVal))
                    {
                        siblings[keyText] = sVal;
                        ++count;
                    }
                }
                return siblings;
            }

            bool isStatic = owner is Type;
            var ownerType = isStatic ? (Type)owner : owner.GetType();
            var members = GetFieldMembers(ownerType, isStatic, host);
            var target = isStatic ? null : owner;
            int added = 0;

            for (int i = 0; i < members.Count && added < MaxSiblings; ++i)
            {
                var m = members[i];
                var mName = m.Name ?? "";
                if (mName.Length == 0 || ShouldSkipMemberName(mName) || StringComparer.Ordinal.Equals(mName, excludeKey)) continue;
                if (m.DeclaringType != null && !IsGameType(m.DeclaringType) && !ownerType.IsValueType) continue;
                var mType = MemberType(m);
                if (mType == null || mType.IsEnum) continue;

                object val;
                try
                {
                    if (host.TryReadMember == null || !host.TryReadMember(owner, m, out val))
                        val = ReadMember(m, target);
                }
                catch { continue; }
                string sVal;
                if (TryDescribeSiblingValue(val, host, out sVal))
                {
                    siblings[mName] = sVal;
                    ++added;
                }
            }
            return siblings;
        }

        private bool TryDescribeSiblingValue(object rawVal, StatHost host, out string text)
        {
            text = null;
            if (rawVal == null) return false;

            object decoded;
            Type decodedType;
            string obsLabel;
            if (TryDecodeObscured(rawVal, out decoded, out decodedType, out obsLabel))
            {
                text = FormatValue(decoded);
                return true;
            }

            var type = rawVal.GetType();
            if (IsPlainScalar(type))
            {
                if (type.IsEnum) return false;
                var s = FormatValue(rawVal);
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
                    if (!hasNullable || nullableVal == null || !IsPlainScalar(nullableVal.GetType()) || nullableVal.GetType().IsEnum) return false;
                    var ns = FormatValue(nullableVal);
                    if (ns.Length <= 64) { text = ns; return true; }
                    return false;
                }
                MemberInfo innerMember;
                object innerVal;
                string wrapperLabel;
                if (TryUnwrapWrapper(val, host, out innerMember, out innerVal, out wrapperLabel) && innerVal != null && IsPlainScalar(innerVal.GetType()) && !innerVal.GetType().IsEnum)
                {
                    var s = FormatValue(innerVal);
                    if (s.Length <= 64) { text = s; return true; }
                }
            }
            catch { }
            return false;
        }

        // ---- 静态类元数据预过滤（严禁对无关类调用 GetValue 触发 .cctor） ----

        private bool ShouldScanStaticType(Type type, QuerySpec spec, StatHost host)
        {
            if (type == null || type.IsInterface || type.IsEnum || type.ContainsGenericParameters) return false;
            if (typeof(Delegate).IsAssignableFrom(type) || type.Name.Contains("PrivateImplementationDetails")) return false;
            if (!IsGameType(type)) return false;
            var asmName = type.Assembly.GetName().Name ?? "";
            if (TypeSearch.ExcludedFromValueScan(asmName)) return false;

            var staticMembers = GetFieldMembers(type, true, host);
            if (staticMembers.Count == 0) return false;

            bool staticReady = host.IsStaticClassReady == null || host.IsStaticClassReady(type);

            if (spec.HasKeywords)
            {
                if (host.IsStaticClassReady != null && !staticReady) return false;
                string tok;
                if (ScoreNameAgainstSpec(type.Name, spec, out tok) > 0) return true;
                bool hasRenamedField = false;
                for (int i = 0; i < staticMembers.Count; ++i)
                {
                    var m = staticMembers[i];
                    var mn = m.Name ?? "";
                    if (mn.StartsWith("field_Public_", StringComparison.Ordinal) || mn.StartsWith("field_Private_", StringComparison.Ordinal))
                        hasRenamedField = true;
                    if (ScoreNameAgainstSpec(mn, spec, out tok) > 0) return true;
                    if (host.NativeMemberName != null && staticReady)
                    {
                        string nativeName = null;
                        try { nativeName = host.NativeMemberName(type, m); }
                        catch { nativeName = null; }
                        if (!String.IsNullOrEmpty(nativeName) && ScoreNameAgainstSpec(nativeName, spec, out tok) > 0) return true;
                    }
                    // 单例静态字段：只查该目标类型的元数据成员名，不读取字段值
                    var mt = MemberType(m);
                    if (mt != null && IsGameType(mt) && !mt.IsEnum && !IsPlainScalar(mt) && !IsUnityObjectType(mt))
                    {
                        var instMembers = GetFieldMembers(mt, false, host);
                        for (int j = 0; j < instMembers.Count; ++j)
                        {
                            var imn = instMembers[j].Name ?? "";
                            if (imn.StartsWith("field_Public_", StringComparison.Ordinal) || imn.StartsWith("field_Private_", StringComparison.Ordinal))
                                hasRenamedField = true;
                            if (ScoreNameAgainstSpec(imn, spec, out tok) > 0) return true;
                        }
                    }
                }
                // IL2CPP 原生字段名（如 SaveDataOnCloud+Data 的日文字段 paraコイン / para好感度）藏在深层嵌套类或重命名字段下，
                // 在类已初始化（staticReady，零休眠 .cctor 风险）时放行 RuntimeOwnerTokens 或含 field_Public_/field_Private_ 的静态宿主。
                if (staticReady && (host.NativeMemberName != null || hasRenamedField))
                {
                    if (hasRenamedField || HasAnyToken(Tokenize(type.Name), RuntimeOwnerTokens))
                        return true;
                }
                return false;
            }

            // 纯按 currentValue 搜索：
            // IL2CPP 若宿主提供 IsStaticClassReady（已初始化判定，零 .cctor 风险），允许扫描全部已初始化游戏静态类（含混淆类名）
            if (host.IsStaticClassReady != null)
                return staticReady;

            // Mono 回退：仅扫有 singleton 提示、明确运行时数据名或含混淆静态字段名的类，避免唤醒休眠类型的 .cctor
            var hints = TypeSearch.Hints(type);
            for (int i = 0; i < hints.Count; ++i)
                if ((hints[i].Value ?? "").StartsWith("singleton:", StringComparison.Ordinal)) return true;
            if (HasAnyToken(Tokenize(type.Name), RuntimeOwnerTokens)) return true;
            for (int i = 0; i < staticMembers.Count; ++i)
            {
                var mn = staticMembers[i].Name ?? "";
                if (mn.StartsWith("field_", StringComparison.Ordinal)) return true;
            }
            return false;
        }
    }
}
