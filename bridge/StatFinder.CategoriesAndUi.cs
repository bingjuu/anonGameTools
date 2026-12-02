using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace UnityTools
{
    public sealed partial class StatFinder
    {
        // ---- 13 类 EN + JP 罗马音同义词表 ----

        private static HashSet<string> Set(params string[] items)
        {
            return new HashSet<string>(items, StringComparer.OrdinalIgnoreCase);
        }

        private static Dictionary<string, CategoryPack> BuildCategories()
        {
            var packs = new[]
            {
                new CategoryPack
                {
                    Name = "currency",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "money", "gold", "coin", "coins", "cash", "yen", "gem", "gems", "diamond", "diamonds",
                        "crystal", "crystals", "credit", "credits", "currency", "wallet", "balance", "fund", "funds",
                        "gil", "zenny", "zeni", "okane", "kane", "shojikin", "syojikin", "kinka", "kahei", "rupee", "rupees",
                        "dollar", "dollars", "jewel", "jewels", "medal", "medals", "ticket", "tickets", "bank", "bankgold",
                        "コイン", "お金", "所持金", "ゴールド", "マネー"),
                    Secondary = Set("token", "tokens", "point", "points", "pt", "pts", "silver", "copper", "soul", "souls", "stone", "stones", "ishi", "ポイント")
                },
                new CategoryPack
                {
                    Name = "hp",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "hp", "health", "life", "hitpoint", "hitpoints", "maxhp", "curhp", "currenthp", "nowhp",
                        "tairyoku", "seimei", "inochi", "inoti", "体力", "生命"),
                    Secondary = Set("vitality", "vit", "shield", "armor", "armour", "barrier", "durability", "heart", "hearts")
                },
                new CategoryPack
                {
                    Name = "mp",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "mp", "mana", "magicpoint", "magicpoints", "maxmp", "curmp", "currentmp", "nowmp",
                        "sp", "skillpoint", "skillpoints", "maryoku", "mahou", "mahouyoku", "魔力", "スキル"),
                    Secondary = Set("magic", "spirit", "chakra", "ether", "ki", "psyche", "focus", "ep", "魔法")
                },
                new CategoryPack
                {
                    Name = "stamina",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "stamina", "energy", "fatigue", "endurance", "vigor", "hunger", "satiety", "actionpoint", "actionpoints",
                        "sutamina", "genki", "hirou", "kiryoku", "manpuku", "kufuku", "suimin",
                        "体力", "気力", "スタミナ", "元気"),
                    Secondary = Set("tired", "tiredness", "thirst", "sleep", "sleepiness", "rest", "ap", "bp", "fuel", "boost", "oxygen", "breath", "dash")
                },
                new CategoryPack
                {
                    Name = "ammo",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "ammo", "ammunition", "bullet", "bullets", "magazine", "mag", "clip", "shell", "shells",
                        "cartridge", "arrow", "arrows", "bolt", "bolts", "grenade", "grenades", "bomb", "bombs",
                        "missile", "missiles", "tama", "danyaku", "zandan", "juudan", "bakudan", "残弾", "弾薬"),
                    Secondary = Set("round", "rounds", "reload", "loaded", "reserve", "shot", "shots", "charge", "charges", "ya")
                },
                new CategoryPack
                {
                    Name = "level",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "level", "lvl", "lv", "rank", "grade", "tier", "reberu", "ranku", "dan", "レベル"),
                    Secondary = Set("stage", "floor", "prestige", "ascension", "awakening", "limitbreak", "star", "stars")
                },
                new CategoryPack
                {
                    Name = "exp",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "exp", "xp", "experience", "keiken", "keikenchi", "keikenti", "nextexp", "totalexp", "curexp", "currentexp", "needexp", "skillexp",
                        "経験値", "経験"),
                    Secondary = Set("proficiency", "mastery", "jukurendo", "growth")
                },
                new CategoryPack
                {
                    Name = "stats",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "atk", "attack", "str", "strength", "def", "defense", "defence", "agi", "agility",
                        "dex", "dexterity", "int", "intel", "intelligence", "luk", "luck", "spd", "speed",
                        "crit", "critical", "matk", "mdef", "stat", "stats", "status", "movespeed",
                        "kougeki", "bougyo", "subayasa", "chikara", "tikara", "kashikosa", "chiryoku", "nouryoku", "suteetasu",
                        "スキル", "ポイント", "体力", "気力", "攻撃", "防御", "ステータス", "能力"),
                    Secondary = Set("pow", "power", "res", "resist", "resistance", "eva", "evasion", "acc", "accuracy", "param", "params", "attribute", "attributes", "ability", "jump", "damage", "un", "経験値", "レベル", "日数")
                },
                new CategoryPack
                {
                    Name = "inventory",
                    Kind = CategoryKind.Inventory,
                    Strong = Set(
                        "inventory", "inv", "item", "items", "bag", "bags", "pouch", "backpack", "storage", "warehouse",
                        "equip", "equipment", "weapon", "weapons", "material", "materials", "potion", "potions", "consumable", "consumables",
                        "keyitem", "keyitems", "aitemu", "mochimono", "motimono", "soubi", "buki", "bougu", "sozai", "dougu", "shoji", "syoji", "kaban", "souko",
                        "アイテム", "持ち物"),
                    Secondary = Set("slot", "slots", "owned", "possession", "possessions", "quantity", "qty", "stock", "box", "stash", "pack", "kazu", "kosuu", "fukuro")
                },
                new CategoryPack
                {
                    Name = "gallery",
                    Kind = CategoryKind.FlagOrGallery,
                    Strong = Set(
                        "gallery", "cg", "cgs", "recollection", "recollections", "album", "archive", "encyclopedia", "compendium", "bestiary",
                        "zukan", "kaisou", "kaisouroku", "gyararii", "gararii", "omake", "hscene", "hscenes", "replay", "replays", "unlock", "unlocked", "unlocks",
                        "ギャラリー", "回想", "図鑑"),
                    Secondary = Set("memory", "memories", "omoide", "scene", "scenes", "collection", "collections", "viewed", "watched", "seen", "ending", "endings", "extra", "extras", "bonus", "illust", "illustration", "still", "stills", "movie", "movies", "ero", "ecchi", "secret")
                },
                new CategoryPack
                {
                    Name = "affection",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "affection", "love", "favor", "favour", "favorability", "favourability", "likability", "likeability",
                        "bond", "bonds", "intimacy", "trust", "friendship", "affinity", "loyalty",
                        "lewd", "lewdness", "corruption", "obedience", "submission", "arousal", "lust",
                        "koukando", "kokando", "shinmitsu", "sinmitu", "shinmitsudo", "aichaku", "aijou", "nakayoshi", "nakayosi",
                        "kizuna", "shinrai", "sinrai", "inran", "inrando", "kaikan", "koufun", "jujun", "kairaku", "hatsujou", "hatujou",
                        "好感度", "好感", "親密度", "開発度", "愛情"),
                    Secondary = Set("relationship", "romance", "heart", "hearts", "charm", "mood", "pleasure", "desire", "rapport", "chujitsu", "親密")
                },
                new CategoryPack
                {
                    Name = "flags",
                    Kind = CategoryKind.FlagOrGallery,
                    Strong = Set(
                        "flag", "flags", "switch", "switches", "quest", "quests", "mission", "missions",
                        "progress", "progression", "story", "chapter", "cleared", "achievement", "achievements", "trophy", "trophies",
                        "furagu", "suicchi", "shinkou", "sinkou", "kuesuto", "kuria", "tassei", "kaihou", "jisseki", "shougou",
                        "フラグ", "進捗"),
                    Secondary = Set("event", "events", "ibento", "trigger", "triggered", "complete", "completed", "finished", "done", "unlocked", "opened", "visited", "phase", "step", "clear", "route", "routes")
                },
                new CategoryPack
                {
                    Name = "time",
                    Kind = CategoryKind.Numeric,
                    Strong = Set(
                        "time", "day", "days", "date", "hour", "hours", "minute", "minutes", "clock", "calendar",
                        "week", "weekday", "month", "year", "season", "turn", "turns", "timer", "countdown", "playtime",
                        "jikan", "zikan", "nichiji", "nitiji", "nichi", "niti", "youbi", "taimu", "taimaa", "asa", "hiru", "yuugata", "yoru",
                        "日数", "時間", "日付"),
                    Secondary = Set("second", "seconds", "period", "phase", "morning", "noon", "evening", "night", "dawn", "dusk", "elapsed", "keika", "tsuki", "tuki", "toshi", "tosi", "shuu", "syuu", "kikan", "hi")
                }
            };

            var map = new Dictionary<string, CategoryPack>(StringComparer.OrdinalIgnoreCase);
            for (int i = 0; i < packs.Length; ++i)
            {
                var p = packs[i];
                p.NonAsciiStrong = ExtractNonAsciiTerms(p.Strong);
                p.NonAsciiSecondary = ExtractNonAsciiTerms(p.Secondary);
                map[p.Name] = p;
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

        // ---- Stage 4: UI 文本标签 → 数值 → 混淆字段桥接辅助 ----

        private static bool HasDataCandidate(List<HitRecord> hits)
        {
            for (int i = 0; i < hits.Count; ++i)
            {
                var h = hits[i];
                if (h.IsObscured) return true;
                if (h.Writable && !h.IsUiNoise) return true;
            }
            return false;
        }

        private static bool TryTrackHit(Dictionary<object, HashSet<string>> seenHits, HitRecord hit, StatHost host)
        {
            var rootKey = IdentityOf(hit.Root, host);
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

        private static QuerySpec BuildValueBridgeSpec(QuerySpec baseSpec, DisplayedNumber num)
        {
            decimal decVal = 0m;
            bool hasDec = Decimal.TryParse(num.RawText, NumberStyles.Float, CultureInfo.InvariantCulture, out decVal);
            return new QuerySpec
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
                CurrentValueRoundingTolerance = ComputeDecimalRoundingTolerance(num.RawText),
                AllowPercentScaling = num.IsPercent,
                HasCurrentBool = false,
                CurrentBool = false,
                ExplicitlyMentionsNoiseWord = baseSpec.ExplicitlyMentionsNoiseWord,
                Limit = baseSpec.Limit,
                MaxDepth = baseSpec.MaxDepth
            };
        }

        private static List<UiMatchCandidate> CollectUiMatches(List<UiTextEntry> entries, QuerySpec spec)
        {
            var results = new List<UiMatchCandidate>();
            var byParent = new Dictionary<object, List<UiTextEntry>>(ObjectIdentityComparer.Instance);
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
                        results.Add(new UiMatchCandidate
                        {
                            Text = cleanText,
                            ObjectName = objName,
                            ParentName = parentName,
                            Number = num
                        });
                    }
                    continue;
                }

                // 纯标签无数字（如 "好感度"）：配对同父节点下的兄弟文本（如 "37.7%"）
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
                        results.Add(new UiMatchCandidate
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

        private static List<DisplayedNumber> SelectBridgeNumbers(List<UiMatchCandidate> matches, int maxCount)
        {
            var unique = new List<DisplayedNumber>();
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

            var picked = new List<DisplayedNumber>(Math.Min(maxCount, unique.Count));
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

        private static bool HasNonAscii(string s)
        {
            if (String.IsNullOrEmpty(s)) return false;
            for (int i = 0; i < s.Length; ++i)
                if (s[i] > 127) return true;
            return false;
        }

        private static bool MatchesUiEntry(UiTextEntry entry, QuerySpec spec)
        {
            if (entry == null) return false;
            var cleanText = StripRichTextTags(entry.Text ?? "");
            var objName = entry.ObjectName ?? "";
            var parentName = entry.ParentName ?? "";

            // 1. 原始查询词直接匹配（保留中文/日文原词如 "好感度"、"所持金"）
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

            // 预分词一次，供所有 ASCII token 与分类强词复用
            var tokens = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            AddTokens(tokens, cleanText);
            AddTokens(tokens, objName);
            AddTokens(tokens, parentName);

            // 2. QueryTokens 匹配
            foreach (var qtok in spec.QueryTokens)
            {
                if (String.IsNullOrEmpty(qtok)) continue;
                if (tokens.Contains(qtok)) return true;
                if (HasNonAscii(qtok) && qtok.Length >= 2
                    && (ContainsIgnoreCase(cleanText, qtok) || ContainsIgnoreCase(objName, qtok) || ContainsIgnoreCase(parentName, qtok)))
                    return true;
            }

            // 3. 分类 UI 词表 + 分类强词匹配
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

        private static bool ContainsIgnoreCase(string haystack, string needle)
        {
            return !String.IsNullOrEmpty(haystack) && !String.IsNullOrEmpty(needle)
                && haystack.IndexOf(needle, StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static void AddTokens(HashSet<string> target, string text)
        {
            if (String.IsNullOrEmpty(text)) return;
            var list = Tokenize(text);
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

        public static List<DisplayedNumber> ExtractDisplayedNumbers(string text)
        {
            var result = new List<DisplayedNumber>();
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
                    // 千分位逗号（例如 29,040）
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
                    // 小数点（半角或全角）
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
                    result.Add(new DisplayedNumber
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
            return new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
            {
                ["gold"] = "currency", ["money"] = "currency", ["coin"] = "currency", ["coins"] = "currency", ["cash"] = "currency",
                ["金币"] = "currency", ["金钱"] = "currency", ["钱"] = "currency", ["货币"] = "currency", ["钻石"] = "currency",
                ["お金"] = "currency", ["所持金"] = "currency", ["残高"] = "currency", ["コイン"] = "currency", ["ゴールド"] = "currency", ["マネー"] = "currency",
                ["health"] = "hp", ["life"] = "hp", ["血"] = "hp", ["血量"] = "hp", ["生命"] = "hp", ["生命值"] = "hp",
                ["mana"] = "mp", ["sp"] = "mp", ["蓝"] = "mp", ["蓝量"] = "mp", ["魔力"] = "mp", ["魔法"] = "mp",
                ["energy"] = "stamina", ["体力"] = "stamina", ["精力"] = "stamina", ["耐力"] = "stamina", ["饥饿"] = "stamina", ["スタミナ"] = "stamina", ["気力"] = "stamina",
                ["bullet"] = "ammo", ["bullets"] = "ammo", ["子弹"] = "ammo", ["弹药"] = "ammo", ["残弾"] = "ammo",
                ["lv"] = "level", ["lvl"] = "level", ["等级"] = "level", ["レベル"] = "level",
                ["xp"] = "exp", ["experience"] = "exp", ["经验"] = "exp", ["经验值"] = "exp", ["経験値"] = "exp",
                ["stat"] = "stats", ["attack"] = "stats", ["defense"] = "stats", ["属性"] = "stats", ["攻击"] = "stats", ["防御"] = "stats", ["攻撃"] = "stats", ["スキル"] = "stats", ["ポイント"] = "stats",
                ["item"] = "inventory", ["items"] = "inventory", ["bag"] = "inventory", ["道具"] = "inventory", ["背包"] = "inventory", ["物品"] = "inventory", ["持ち物"] = "inventory", ["アイテム"] = "inventory",
                ["cg"] = "gallery", ["unlock"] = "gallery", ["图鉴"] = "gallery", ["回想"] = "gallery", ["画廊"] = "gallery", ["全cg"] = "gallery", ["ギャラリー"] = "gallery",
                ["love"] = "affection", ["favor"] = "affection", ["好感"] = "affection", ["好感度"] = "affection", ["亲密"] = "affection", ["亲密度"] = "affection", ["親密度"] = "affection", ["親密"] = "affection", ["愛情"] = "affection", ["開発度"] = "affection", ["开发度"] = "affection",
                ["flag"] = "flags", ["switch"] = "flags", ["quest"] = "flags", ["开关"] = "flags", ["标志"] = "flags", ["剧情"] = "flags", ["任务"] = "flags", ["進捗"] = "flags",
                ["day"] = "time", ["clock"] = "time", ["时间"] = "time", ["天数"] = "time", ["日期"] = "time", ["時間"] = "time", ["日数"] = "time"
            };
        }

        private static Dictionary<string, string[]> BuildCategoryUiTerms()
        {
            return new Dictionary<string, string[]>(StringComparer.OrdinalIgnoreCase)
            {
                ["currency"] = new[] { "金币", "金钱", "货币", "钻石", "所持金", "お金", "残高", "コイン", "ゴールド", "マネー", "gold", "money", "coin", "cash", "yen" },
                ["hp"] = new[] { "血量", "生命", "生命值", "体力", "hp", "health", "life" },
                ["mp"] = new[] { "蓝量", "魔力", "魔法", "mp", "mana", "sp" },
                ["stamina"] = new[] { "体力", "精力", "耐力", "饥饿", "スタミナ", "気力", "stamina", "energy" },
                ["ammo"] = new[] { "子弹", "弹药", "残弾", "ammo", "bullet" },
                ["level"] = new[] { "等级", "レベル", "level", "lv", "lvl", "rank" },
                ["exp"] = new[] { "经验", "经验值", "経験値", "exp", "xp" },
                ["stats"] = new[] { "属性", "攻击", "防御", "攻撃", "スキル", "ポイント", "atk", "def", "attack", "defense", "status" },
                ["inventory"] = new[] { "道具", "背包", "物品", "持ち物", "アイテム", "item", "bag", "inventory" },
                ["gallery"] = new[] { "图鉴", "回想", "画廊", "ギャラリー", "gallery", "cg" },
                ["affection"] = new[] { "好感度", "好感", "亲密度", "亲密", "親密度", "親密", "愛情", "開発度", "开发度", "affection", "love", "favor", "intimacy", "trust" },
                ["flags"] = new[] { "开关", "标志", "剧情", "任务", "進捗", "flag", "quest", "progress" },
                ["time"] = new[] { "时间", "天数", "日期", "時間", "日数", "day", "time" }
            };
        }

        private static CategoryPack ResolveCategory(string raw)
        {
            CategoryPack pack;
            if (Categories.TryGetValue(raw, out pack)) return pack;
            string alias;
            if (CategoryAliases.TryGetValue(raw, out alias) && Categories.TryGetValue(alias, out pack)) return pack;
            return null;
        }

        private static CategoryPack InferCategoryFromQuery(string rawQuery)
        {
            CategoryPack direct = ResolveCategory(rawQuery);
            if (direct != null) return direct;
            foreach (var pair in CategoryAliases)
            {
                if (pair.Key.Length >= 2 && rawQuery.IndexOf(pair.Key, StringComparison.OrdinalIgnoreCase) >= 0)
                {
                    CategoryPack pack;
                    if (Categories.TryGetValue(pair.Value, out pack)) return pack;
                }
            }
            return null;
        }
    }
}
