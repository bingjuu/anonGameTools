using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace UnityTools
{
    internal enum StatCategoryKind { Any, Numeric, FlagOrGallery, Inventory }

    internal sealed class StatCategoryPack
    {
        public string Name;
        public StatCategoryKind Kind;
        public HashSet<string> Strong;
        public HashSet<string> Secondary;
        public string[] NonAsciiStrong;
        public string[] NonAsciiSecondary;
    }

    internal sealed class StatUiMatchCandidate
    {
        public string Text;
        public string ObjectName;
        public string ParentName;
        public StatFinder.DisplayedNumber Number;
    }

    // 13 类 EN + JP 罗马音数值词表、领域噪声词表与 Stage 4 UI 文本数字桥接提取。
    internal static class StatCatalog
    {
        internal const int MaxUiMatches = 8;

        internal static readonly Dictionary<string, StatCategoryPack> Categories = BuildCategories();
        internal static readonly Dictionary<string, string> CategoryAliases = BuildCategoryAliases();
        internal static readonly Dictionary<string, string[]> CategoryUiTerms = BuildCategoryUiTerms();

        internal static readonly HashSet<string> RuntimeOwnerTokens = Set(StatCatalogVocab.RuntimeOwnerTokens);
        internal static readonly HashSet<string> UiTypeTokens = Set(StatCatalogVocab.UiTypeTokens);
        internal static readonly HashSet<string> UiMemberSuffixTokens = Set(StatCatalogVocab.UiMemberSuffixTokens);
        internal static readonly HashSet<string> CostOrConfigMemberTokens = Set(StatCatalogVocab.CostOrConfigMemberTokens);
        internal static readonly HashSet<string> ConfigOrShopTypeTokens = Set(StatCatalogVocab.ConfigOrShopTypeTokens);
        internal static readonly HashSet<string> WrapperFieldNames = Set(StatCatalogVocab.WrapperFieldNames);
        internal static readonly HashSet<string> WrapperTypeHints = Set(StatCatalogVocab.WrapperTypeHints);

        private static HashSet<string> Set(params string[] items)
        {
            return new HashSet<string>(items, StringComparer.OrdinalIgnoreCase);
        }

        private static Dictionary<string, StatCategoryPack> BuildCategories()
        {
            var map = new Dictionary<string, StatCategoryPack>(StringComparer.OrdinalIgnoreCase);
            var defs = StatCatalogVocab.Categories;
            for (int i = 0; i < defs.Length; ++i)
            {
                var d = defs[i];
                var strong = Set(d.Strong);
                var secondary = Set(d.Secondary);
                map[d.Name] = new StatCategoryPack
                {
                    Name = d.Name,
                    Kind = d.Kind,
                    Strong = strong,
                    Secondary = secondary,
                    NonAsciiStrong = ExtractNonAsciiTerms(strong),
                    NonAsciiSecondary = ExtractNonAsciiTerms(secondary)
                };
            }
            return map;
        }

        private static string[] ExtractNonAsciiTerms(HashSet<string> source)
        {
            if (source == null || source.Count == 0) return null;
            var list = new List<string>();
            foreach (var item in source)
                if (!String.IsNullOrEmpty(item) && item.Length >= 2 && HasNonAscii(item))
                    list.Add(item.ToLowerInvariant());
            return list.Count == 0 ? null : list.ToArray();
        }

        internal static StatQuerySpec BuildValueBridgeSpec(StatQuerySpec baseSpec, StatFinder.DisplayedNumber num)
        {
            decimal decVal = 0m;
            bool hasDec = Decimal.TryParse(num.RawText, NumberStyles.Float, CultureInfo.InvariantCulture, out decVal);
            return new StatQuerySpec
            {
                Category = baseSpec.Category,
                QueryTokens = new HashSet<string>(StringComparer.OrdinalIgnoreCase),
                RawQuery = "",
                HasKeywords = false,
                HasCurrentValue = true,
                CurrentValueText = num.IsPercent ? (num.RawText + "%") : num.RawText,
                HasCurrentNumber = true,
                CurrentNumber = num.NumericValue,
                HasCurrentDecimal = hasDec,
                CurrentDecimal = decVal,
                CurrentValueHasFraction = num.HasFraction,
                CurrentValueRoundingTolerance = StatDecoder.ComputeDecimalRoundingTolerance(num.RawText),
                AllowPercentScaling = num.IsPercent,
                HasCurrentBool = false,
                CurrentBool = false,
                ExplicitlyMentionsNoiseWord = baseSpec.ExplicitlyMentionsNoiseWord,
                Limit = baseSpec.Limit,
                MaxDepth = baseSpec.MaxDepth
            };
        }

        internal static List<StatUiMatchCandidate> CollectUiMatches(List<UiTextEntry> entries, StatQuerySpec spec)
        {
            var results = new List<StatUiMatchCandidate>();
            var byParent = new Dictionary<object, List<UiTextEntry>>(StatObjectIdentityComparer.Instance);
            for (int i = 0; i < entries.Count; ++i)
            {
                var e = entries[i];
                if (e.ParentKey == null) continue;
                List<UiTextEntry> group;
                if (!byParent.TryGetValue(e.ParentKey, out group))
                {
                    group = new List<UiTextEntry>(4);
                    byParent[e.ParentKey] = group;
                }
                group.Add(e);
            }

            var dedup = new HashSet<string>(StringComparer.Ordinal);
            for (int i = 0; i < entries.Count && results.Count < MaxUiMatches; ++i)
            {
                var entry = entries[i];
                if (!MatchesUiEntry(entry, spec)) continue;

                var nums = ExtractDisplayedNumbers(entry.Text);
                if (nums.Count > 0)
                {
                    var cleanText = StripRichTextTags(entry.Text).Trim();
                    for (int n = 0; n < nums.Count && results.Count < MaxUiMatches; ++n)
                    {
                        var num = nums[n];
                        var objName = entry.ObjectName ?? "";
                        var parentName = entry.ParentName ?? "";
                        var key = num.RawText + "|" + (num.IsPercent ? "1" : "0") + "|" + parentName + "|" + objName;
                        if (!dedup.Add(key)) continue;
                        results.Add(new StatUiMatchCandidate
                        {
                            Text = cleanText,
                            ObjectName = objName,
                            ParentName = parentName,
                            Number = num
                        });
                    }
                    continue;
                }

                if (entry.ParentKey == null) continue;
                List<UiTextEntry> siblings;
                if (!byParent.TryGetValue(entry.ParentKey, out siblings)) continue;
                var labelClean = StripRichTextTags(entry.Text).Trim();
                for (int s = 0; s < siblings.Count && results.Count < MaxUiMatches; ++s)
                {
                    var sib = siblings[s];
                    if (ReferenceEquals(sib, entry)) continue;
                    var sibNums = ExtractDisplayedNumbers(sib.Text);
                    if (sibNums.Count == 0) continue;
                    var sibClean = StripRichTextTags(sib.Text).Trim();
                    var combinedText = labelClean.Length > 0 ? (labelClean + " " + sibClean) : sibClean;
                    var objName = !String.IsNullOrEmpty(sib.ObjectName) ? sib.ObjectName : (entry.ObjectName ?? "");
                    var parentName = !String.IsNullOrEmpty(entry.ParentName) ? entry.ParentName : (sib.ParentName ?? "");
                    for (int n = 0; n < sibNums.Count && results.Count < MaxUiMatches; ++n)
                    {
                        var num = sibNums[n];
                        var key = num.RawText + "|" + (num.IsPercent ? "1" : "0") + "|" + parentName + "|" + objName;
                        if (!dedup.Add(key)) continue;
                        results.Add(new StatUiMatchCandidate
                        {
                            Text = combinedText,
                            ObjectName = objName,
                            ParentName = parentName,
                            Number = num
                        });
                    }
                }
            }
            return results;
        }

        internal static List<StatFinder.DisplayedNumber> SelectBridgeNumbers(List<StatUiMatchCandidate> matches, int maxCount)
        {
            var unique = new List<StatFinder.DisplayedNumber>();
            var priorities = new List<int>();
            var seen = new HashSet<string>(StringComparer.Ordinal);

            for (int i = 0; i < matches.Count; ++i)
            {
                var num = matches[i].Number;
                var key = num.RawText + (num.IsPercent ? "%" : "");
                if (!seen.Add(key)) continue;

                int prio = 0;
                double abs = Math.Abs(num.NumericValue);
                if (num.IsPercent && abs > 0.0) prio += 30;
                if (num.HasFraction && abs > 0.0) prio += 25;
                if (abs >= 10.0) prio += 20;
                else if (abs > 0.0 && Math.Abs(abs - 1.0) > 1e-6) prio += 10;
                else if (Math.Abs(abs - 1.0) <= 1e-6) prio += 2;

                unique.Add(num);
                priorities.Add(prio);
            }

            var picked = new List<StatFinder.DisplayedNumber>(Math.Min(maxCount, unique.Count));
            var used = new bool[unique.Count];
            for (int k = 0; k < maxCount && k < unique.Count; ++k)
            {
                int bestIdx = -1;
                int bestPrio = Int32.MinValue;
                for (int i = 0; i < unique.Count; ++i)
                {
                    if (used[i]) continue;
                    if (priorities[i] > bestPrio)
                    {
                        bestPrio = priorities[i];
                        bestIdx = i;
                    }
                }
                if (bestIdx < 0) break;
                used[bestIdx] = true;
                picked.Add(unique[bestIdx]);
            }
            return picked;
        }

        internal static bool HasNonAscii(string s)
        {
            if (String.IsNullOrEmpty(s)) return false;
            for (int i = 0; i < s.Length; ++i)
                if (s[i] > 127) return true;
            return false;
        }

        private static bool MatchesUiEntry(UiTextEntry entry, StatQuerySpec spec)
        {
            if (entry == null) return false;
            var cleanText = StripRichTextTags(entry.Text ?? "");
            var objName = entry.ObjectName ?? "";
            var parentName = entry.ParentName ?? "";

            if (!String.IsNullOrEmpty(spec.RawQuery))
            {
                bool rawNonAscii = HasNonAscii(spec.RawQuery);
                if (rawNonAscii || spec.RawQuery.Length >= 3)
                {
                    if (ContainsIgnoreCase(cleanText, spec.RawQuery)
                        || ContainsIgnoreCase(objName, spec.RawQuery)
                        || ContainsIgnoreCase(parentName, spec.RawQuery))
                        return true;
                }
            }

            var tokens = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            AddTokens(tokens, cleanText);
            AddTokens(tokens, objName);
            AddTokens(tokens, parentName);

            foreach (var qtok in spec.QueryTokens)
            {
                if (String.IsNullOrEmpty(qtok)) continue;
                if (tokens.Contains(qtok)) return true;
                if (HasNonAscii(qtok) && qtok.Length >= 2
                    && (ContainsIgnoreCase(cleanText, qtok) || ContainsIgnoreCase(objName, qtok) || ContainsIgnoreCase(parentName, qtok)))
                    return true;
            }

            if (spec.Category != null)
            {
                string[] uiTerms;
                if (CategoryUiTerms.TryGetValue(spec.Category.Name, out uiTerms))
                {
                    for (int i = 0; i < uiTerms.Length; ++i)
                    {
                        var term = uiTerms[i];
                        if (HasNonAscii(term))
                        {
                            if (ContainsIgnoreCase(cleanText, term) || ContainsIgnoreCase(objName, term) || ContainsIgnoreCase(parentName, term))
                                return true;
                        }
                        else if (tokens.Contains(term))
                        {
                            return true;
                        }
                    }
                }

                foreach (var tok in tokens)
                {
                    if (spec.Category.Strong.Contains(tok)) return true;
                }
            }

            return false;
        }

        internal static bool ContainsIgnoreCase(string haystack, string needle)
        {
            return !String.IsNullOrEmpty(haystack) && !String.IsNullOrEmpty(needle)
                && haystack.IndexOf(needle, StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static void AddTokens(HashSet<string> target, string text)
        {
            if (String.IsNullOrEmpty(text)) return;
            var list = StatDecoder.Tokenize(text);
            for (int i = 0; i < list.Count; ++i) target.Add(list[i]);
        }

        internal static string StripRichTextTags(string text)
        {
            if (String.IsNullOrEmpty(text) || text.IndexOf('<') < 0) return text ?? "";
            var sb = new StringBuilder(text.Length);
            int i = 0;
            while (i < text.Length)
            {
                if (text[i] == '<')
                {
                    int close = text.IndexOf('>', i + 1);
                    if (close > i && close - i <= 64)
                    {
                        i = close + 1;
                        continue;
                    }
                }
                sb.Append(text[i]);
                ++i;
            }
            return sb.ToString();
        }

        private static bool TryNormalizeDigit(char c, out char asciiDigit)
        {
            if (c >= '0' && c <= '9') { asciiDigit = c; return true; }
            if (c >= '\uFF10' && c <= '\uFF19') { asciiDigit = (char)('0' + (c - '\uFF10')); return true; }
            asciiDigit = '\0';
            return false;
        }

        internal static List<StatFinder.DisplayedNumber> ExtractDisplayedNumbers(string text)
        {
            var result = new List<StatFinder.DisplayedNumber>();
            if (String.IsNullOrEmpty(text)) return result;
            var clean = StripRichTextTags(text);
            var sb = new StringBuilder(32);

            int i = 0;
            int len = clean.Length;
            while (i < len)
            {
                char d;
                if (!TryNormalizeDigit(clean[i], out d))
                {
                    ++i;
                    continue;
                }

                sb.Length = 0;
                if (i > 0 && clean[i - 1] == '-' && (i == 1 || !Char.IsLetterOrDigit(clean[i - 2])))
                    sb.Append('-');

                bool hasDot = false;
                while (i < len)
                {
                    if (TryNormalizeDigit(clean[i], out d))
                    {
                        sb.Append(d);
                        ++i;
                        continue;
                    }
                    char d1, d2, d3, d4;
                    if (!hasDot && clean[i] == ',' && i + 3 < len
                        && TryNormalizeDigit(clean[i + 1], out d1)
                        && TryNormalizeDigit(clean[i + 2], out d2)
                        && TryNormalizeDigit(clean[i + 3], out d3)
                        && (i + 4 >= len || !TryNormalizeDigit(clean[i + 4], out d4)))
                    {
                        ++i;
                        continue;
                    }
                    char nextD;
                    if (!hasDot && (clean[i] == '.' || clean[i] == '\uFF0E') && i + 1 < len && TryNormalizeDigit(clean[i + 1], out nextD))
                    {
                        hasDot = true;
                        sb.Append('.');
                        ++i;
                        continue;
                    }
                    break;
                }

                bool isPercent = false;
                int p = i;
                if (p < len && clean[p] == ' ') ++p;
                if (p < len && (clean[p] == '%' || clean[p] == '\uFF05'))
                {
                    isPercent = true;
                    i = p + 1;
                }

                var rawText = sb.ToString();
                double numVal;
                if (Double.TryParse(rawText, NumberStyles.Float, CultureInfo.InvariantCulture, out numVal)
                    && !Double.IsNaN(numVal) && !Double.IsInfinity(numVal))
                {
                    result.Add(new StatFinder.DisplayedNumber
                    {
                        RawText = rawText,
                        NumericValue = numVal,
                        IsPercent = isPercent,
                        HasFraction = hasDot
                    });
                }
            }
            return result;
        }

        private static Dictionary<string, string> BuildCategoryAliases()
        {
            var map = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            var defs = StatCatalogVocab.Categories;
            for (int i = 0; i < defs.Length; ++i)
            {
                var d = defs[i];
                if (d.Aliases == null) continue;
                for (int j = 0; j < d.Aliases.Length; ++j)
                    map[d.Aliases[j]] = d.Name;
            }
            return map;
        }

        private static Dictionary<string, string[]> BuildCategoryUiTerms()
        {
            var map = new Dictionary<string, string[]>(StringComparer.OrdinalIgnoreCase);
            var defs = StatCatalogVocab.Categories;
            for (int i = 0; i < defs.Length; ++i)
            {
                var d = defs[i];
                if (d.UiTerms != null) map[d.Name] = d.UiTerms;
            }
            return map;
        }

        internal static StatCategoryPack ResolveCategory(string raw)
        {
            StatCategoryPack pack;
            if (Categories.TryGetValue(raw, out pack)) return pack;
            string alias;
            if (CategoryAliases.TryGetValue(raw, out alias) && Categories.TryGetValue(alias, out pack)) return pack;
            return null;
        }

        internal static StatCategoryPack InferCategoryFromQuery(string rawQuery)
        {
            StatCategoryPack direct = ResolveCategory(rawQuery);
            if (direct != null) return direct;
            foreach (var pair in CategoryAliases)
            {
                if (pair.Key.Length >= 2 && rawQuery.IndexOf(pair.Key, StringComparison.OrdinalIgnoreCase) >= 0)
                {
                    StatCategoryPack pack;
                    if (Categories.TryGetValue(pair.Value, out pack)) return pack;
                }
            }
            return null;
        }
    }
}
