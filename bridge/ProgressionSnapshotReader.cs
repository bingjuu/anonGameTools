using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    // ProgressionInspector 的只读快照展开、反射成员采集与查询匹配辅助（零 UnityEngine / Il2CppInterop 编译期引用）。
    internal static class ProgressionSnapshotReader
    {
        internal const int MaxDictEntries = 64;
        internal const int MaxListEntries = 32;
        internal const int MaxStringFieldChars = 500;

        internal static readonly string[] ProgressionTokens =
        {
            "progress", "progression", "story", "scenario", "chapter", "quest", "mission", "task",
            "event", "flag", "flags", "achieve", "achievement", "trophy", "ending", "route",
            "gallery", "cg", "unlock", "unlocked", "clear", "cleared", "complete", "completed",
            "stage", "phase", "save", "savedata", "playdata", "gamedata", "profile", "record",
            "journal", "diary", "condition", "trigger", "affection", "favor", "bond", "relationship",
            "romance", "trust", "heroine", "dialogue", "dialog", "variable", "vars", "memory",
            "recollection", "milestone", "codex", "album", "collection",
            "kaisou", "shinario", "furagu", "jisseki", "koukando", "shinko", "endingu", "ruuto"
        };

        internal static readonly string[] ConditionFieldTokens =
        {
            "id", "title", "hint", "condition", "conditiondescription", "requirement", "requirements",
            "description", "desc", "unlock", "unlockcondition", "trigger", "flag", "flagkey",
            "threshold", "required", "chapter", "ending", "route", "reward", "objectives",
            "steps", "criteria", "unlocked", "achieved", "completed", "cleared"
        };

        internal static readonly string[] TextAssetHintTokens =
        {
            "story", "scenario", "chapter", "dialogue", "dialog", "script", "ending", "route",
            "achieve", "achievement", "quest", "mission", "event", "flag", "condition", "hint",
            "unlock", "gallery", "cg", "save", "config", "table", "master", "data", "yarn", "nani", "ink"
        };

        internal static JSONNode ExpandValue(object value, int depth, int maxDepth, ProgressionHost host, HashSet<object> visited, ref int budget)
        {
            if (value == null) return new JSONString("");
            object unwrapped;
            Type unwrappedType;
            bool hasNullable;
            if (NullableValue.TryUnwrap(value, value.GetType(), out unwrapped, out unwrappedType, out hasNullable))
            {
                if (!hasNullable || unwrapped == null) return JSONNull.CreateOrGet();
                value = unwrapped;
            }
            var type = value.GetType();

            if (value is bool) return new JSONBool((bool)value);
            if (value is string)
            {
                var s = (string)value;
                return new JSONString(s.Length > MaxStringFieldChars ? s.Substring(0, MaxStringFieldChars) + "…" : s);
            }
            if (type.IsPrimitive || type.IsEnum || value is decimal)
                return new JSONString(Convert.ToString(value, CultureInfo.InvariantCulture) ?? "");

            object projected;
            try
            {
                projected = host.Project(value);
                if (projected == null || !host.IsAlive(projected)) return new JSONString("<destroyed>");
            }
            catch { return new JSONString("<unreadable>"); }

            if (!ReferenceEquals(projected, value) && NullableValue.TryUnwrap(projected, projected.GetType(), out unwrapped, out unwrappedType, out hasNullable))
            {
                if (!hasNullable || unwrapped == null) return JSONNull.CreateOrGet();
                return ExpandValue(unwrapped, depth, maxDepth, host, visited, ref budget);
            }

            type = projected.GetType();
            if (IsUnityObjectType(type))
            {
                var uName = SafeNameOf(projected, host) ?? "";
                return new JSONString(String.IsNullOrEmpty(uName) ? type.Name : (type.Name + "(" + uName + ")"));
            }

            if (budget <= 0) return new JSONString("[" + type.Name + "]");

            // 1. Dictionary（托管 IDictionary + IL2CPP 反射字典）
            if (IsDictionary(projected, type))
            {
                if (visited.Contains(projected)) return new JSONString("[circular]");
                if (depth > maxDepth) return new JSONString("[Dictionary:" + type.Name + "]");
                --budget;
                visited.Add(projected);
                try
                {
                    var obj = new JSONObject();
                    int count = 0;
                    IEnumerable<KeyValuePair<object, object>> dictItems = host.TryReadDictionary != null ? host.TryReadDictionary(projected, MaxDictEntries) : null;
                    foreach (var entry in dictItems ?? EnumerateDictionary(projected))
                    {
                        if (++count > MaxDictEntries || budget <= 0) break;
                        var keyText = Convert.ToString(entry.Key, CultureInfo.InvariantCulture) ?? "";
                        obj[keyText] = ExpandValue(entry.Value, depth + 1, maxDepth, host, visited, ref budget);
                    }
                    return obj;
                }
                finally { visited.Remove(projected); }
            }

            // 2. List / Array（托管 IList + IL2CPP List）
            if (IsList(projected, type))
            {
                if (visited.Contains(projected)) return new JSONString("[circular]");
                if (depth > maxDepth) return new JSONString("[List:" + type.Name + "]");
                --budget;
                visited.Add(projected);
                try
                {
                    var arr = new JSONArray();
                    int count = 0;
                    IEnumerable<object> seqItems = host.TryReadList != null ? host.TryReadList(projected, MaxListEntries) : null;
                    foreach (var item in seqItems ?? EnumerateSequence(projected))
                    {
                        if (++count > MaxListEntries || budget <= 0) break;
                        arr.Add(ExpandValue(item, depth + 1, maxDepth, host, visited, ref budget));
                    }
                    return arr;
                }
                finally { visited.Remove(projected); }
            }

            // 3. 嵌套游戏对象 / 结构体
            if (IsGameType(type))
            {
                if (!type.IsValueType && visited.Contains(projected)) return new JSONString("[circular]");
                if (depth > maxDepth) return new JSONString("[" + type.Name + "]");
                --budget;
                if (!type.IsValueType) visited.Add(projected);
                try
                {
                    var members = GetFieldMembers(type, false, host);
                    var obj = new JSONObject();
                    int added = 0;
                    for (int i = 0; i < members.Count && added < 24 && budget > 0; ++i)
                    {
                        var m = members[i];
                        var clean = NormalizeMemberName(m.Name ?? "");
                        if (ShouldSkipMemberName(clean) || obj[clean] != null) continue;
                        object fv;
                        try { fv = ReadMember(m, projected, host); }
                        catch { continue; }
                        if (fv == null) continue;
                        obj[clean] = ExpandValue(fv, depth + 1, maxDepth, host, visited, ref budget);
                        ++added;
                    }
                    return added > 0 ? (JSONNode)obj : new JSONString(type.FullName ?? type.Name);
                }
                finally { if (!type.IsValueType) visited.Remove(projected); }
            }

            return new JSONString(type.FullName ?? type.Name);
        }

        internal static bool ShouldScanStaticType(Type type, string query, List<string> queryTokens, ProgressionHost host)
        {
            if (!IsGameType(type) || type.IsEnum || type.IsInterface || type.ContainsGenericParameters) return false;
            var tName = type.Name ?? "";
            if (tName.Contains("PrivateImplementationDetails")) return false;
            // 纯元数据检查（绝不触碰任何静态字段值，避免触发无关静态构造函数）
            if (MatchesAnyToken(tName, ProgressionTokens)) return true;
            if (queryTokens.Count > 0 && TextMatchesQuery(tName, query, queryTokens)) return true;
            var members = GetFieldMembers(type, true, host);
            for (int i = 0; i < members.Count; ++i)
            {
                var clean = NormalizeMemberName(members[i].Name ?? "");
                if (MatchesAnyToken(clean, ProgressionTokens)) return true;
                if (queryTokens.Count > 0 && TextMatchesQuery(clean, query, queryTokens)) return true;
            }
            return false;
        }

        internal static IEnumerable<Type> DefaultStaticTypes()
        {
            foreach (var obj in ValueSearch.StaticRoots())
            {
                var t = obj as Type;
                if (t != null) yield return t;
            }
        }

        internal static List<MemberInfo> GetFieldMembers(Type type, bool staticOnly, ProgressionHost host)
        {
            var result = new List<MemberInfo>();
            var all = TypeSearch.CollectHierarchyMembers(type, staticOnly);
            for (int i = 0; i < all.Count; ++i)
            {
                var m = all[i];
                if (m is MethodInfo) continue;
                var f = m as FieldInfo;
                var p = m as PropertyInfo;
                if (f != null && f.IsStatic != staticOnly) continue;
                if (p != null)
                {
                    if (host == null || host.TryReadMember == null) continue;
                    var getter = p.GetGetMethod(true);
                    if (getter == null || getter.IsStatic != staticOnly) continue;
                }
                if (!host.IsField(m)) continue;
                var mt = MemberType(m);
                if (mt == null || mt.IsPointer || mt.IsByRef || mt == typeof(IntPtr) || mt == typeof(UIntPtr)) continue;
                if (typeof(Delegate).IsAssignableFrom(mt) || typeof(MemberInfo).IsAssignableFrom(mt) || typeof(Assembly).IsAssignableFrom(mt)) continue;
                result.Add(m);
            }
            return result;
        }

        internal static Type MemberType(MemberInfo m)
        {
            var f = m as FieldInfo;
            if (f != null) return f.FieldType;
            var p = m as PropertyInfo;
            return p != null ? p.PropertyType : null;
        }

        // T1 Fields-Only: reads FieldInfo directly; IL2CPP FieldBacked properties read natively via host.TryReadMember -> SafeNativeMemory.
        internal static object ReadMember(MemberInfo m, object owner, ProgressionHost host = null)
        {
            var f = m as FieldInfo;
            if (f != null) return f.GetValue(owner);
            object nativeVal;
            if (host != null && host.TryReadMember != null && host.TryReadMember(owner ?? m.DeclaringType, m, out nativeVal))
                return nativeVal;
            return null;
        }

        internal static string ReadStringMember(object target, string name)
        {
            if (target == null) return null;
            if (name == "name" && UnityHostReflect.IsUnityObject(target))
            {
                var uName = UnityHostReflect.GetObjectName(target);
                if (!String.IsNullOrEmpty(uName)) return uName;
            }
            const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            for (var t = target.GetType(); t != null && !TypeSearch.IsHierarchyStop(t); t = t.BaseType)
            {
                try
                {
                    var f = t.GetField(name, flags | BindingFlags.DeclaredOnly);
                    if (f != null && f.FieldType == typeof(string))
                        return f.GetValue(target) as string;
                }
                catch { }
            }
            return null;
        }

        internal static string SafeNameOf(object obj, ProgressionHost host)
        {
            try
            {
                var n = host.NameOf != null ? host.NameOf(obj) : null;
                if (!String.IsNullOrEmpty(n)) return n;
            }
            catch { }
            return ReadStringMember(obj, "name");
        }

        private static bool IsDictionary(object obj, Type type)
        {
            if (obj is IDictionary) return true;
            var full = type.FullName ?? "";
            return full.StartsWith("Il2CppSystem.Collections.Generic.Dictionary`", StringComparison.Ordinal);
        }

        private static bool IsList(object obj, Type type)
        {
            if (type == typeof(byte[]) || type == typeof(sbyte[])) return false;
            if (obj is IList) return true;
            var full = type.FullName ?? "";
            return full.StartsWith("Il2CppSystem.Collections.Generic.List`", StringComparison.Ordinal);
        }

        private static IEnumerable<KeyValuePair<object, object>> EnumerateDictionary(object dict)
        {
            var managed = dict as IDictionary;
            if (managed != null)
            {
                foreach (DictionaryEntry e in managed)
                    yield return new KeyValuePair<object, object>(e.Key, e.Value);
                yield break;
            }
            var type = dict.GetType();
            var keysGetter = type.GetMethod("get_Keys", BindingFlags.Instance | BindingFlags.Public, null, Type.EmptyTypes, null);
            MethodInfo idxGetter = null;
            foreach (var p in type.GetProperties(BindingFlags.Instance | BindingFlags.Public))
                if (p.Name == "Item" && p.GetIndexParameters().Length == 1) { idxGetter = p.GetGetMethod(true); break; }
            if (keysGetter == null || idxGetter == null || !UnsafeInteropGuard.IsSafe(keysGetter) || !UnsafeInteropGuard.IsSafe(idxGetter)) yield break;
            object keysObj;
            try { keysObj = keysGetter.Invoke(dict, null); } catch { yield break; }
            foreach (var key in EnumerateSequence(keysObj))
            {
                object val;
                try { val = idxGetter.Invoke(dict, new[] { key }); } catch { continue; }
                yield return new KeyValuePair<object, object>(key, val);
            }
        }

        private static IEnumerable<object> EnumerateSequence(object seq)
        {
            if (seq == null) yield break;
            var managed = seq as IEnumerable;
            if (managed != null)
            {
                foreach (var item in managed) yield return item;
                yield break;
            }
            object enumerator;
            MethodInfo moveNext;
            MethodInfo getCurrent;
            try
            {
                var getEnum = seq.GetType().GetMethod("GetEnumerator", Type.EmptyTypes);
                if (getEnum == null || !UnsafeInteropGuard.IsSafe(getEnum)) yield break;
                enumerator = getEnum.Invoke(seq, null);
                if (enumerator == null) yield break;
                moveNext = enumerator.GetType().GetMethod("MoveNext", Type.EmptyTypes);
                getCurrent = enumerator.GetType().GetMethod("get_Current", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic, null, Type.EmptyTypes, null);
                if (moveNext == null || getCurrent == null || !UnsafeInteropGuard.IsSafe(moveNext) || !UnsafeInteropGuard.IsSafe(getCurrent)) yield break;
            }
            catch { yield break; }

            while (true)
            {
                bool moved;
                try { moved = (bool)moveNext.Invoke(enumerator, null); } catch { yield break; }
                if (!moved) yield break;
                object item;
                try { item = getCurrent.Invoke(enumerator, null); } catch { continue; }
                yield return item;
            }
        }

        internal static bool IsBinaryText(string text)
        {
            if (text.StartsWith("UnityFS", StringComparison.Ordinal)
                || text.StartsWith("UnityWeb", StringComparison.Ordinal)
                || text.StartsWith("UnityRaw", StringComparison.Ordinal))
                return true;
            int checkLen = Math.Min(text.Length, 2048);
            int controlCount = 0;
            for (int i = 0; i < checkLen; ++i)
            {
                char c = text[i];
                if (c == '\0') return true;
                if (c < 0x09 || (c >= 0x0E && c < 0x20)) ++controlCount;
            }
            return checkLen > 0 && (controlCount * 10 > checkLen);
        }

        internal static bool LooksStructuredScript(string text)
        {
            var trimmed = text.TrimStart();
            if (trimmed.Length == 0) return false;
            if (trimmed[0] == '{' || trimmed[0] == '[' || trimmed[0] == '<') return true;
            return text.Contains("title:") || text.Contains("<<if") || text.Contains("@if") || text.Contains("condition") || text.Contains("achievement");
        }

        internal static string BuildPreview(string text, int matchPos, int maxChars, out bool truncated)
        {
            if (text.Length <= maxChars)
            {
                truncated = false;
                return text;
            }
            truncated = true;
            if (matchPos > maxChars / 2)
            {
                int start = Math.Max(0, matchPos - maxChars / 3);
                int len = Math.Min(maxChars, text.Length - start);
                return (start > 0 ? "…" : "") + text.Substring(start, len) + (start + len < text.Length ? "…" : "");
            }
            return text.Substring(0, maxChars) + "…";
        }

        internal static bool JsonMatchesQuery(JSONNode node, string query, List<string> tokens)
        {
            if (node == null) return false;
            if (node.IsString || node.IsNumber || node.IsBoolean)
                return TextMatchesQuery(node.Value ?? "", query, tokens);
            if (node.IsObject)
            {
                foreach (var kv in node.AsObject)
                {
                    if (TextMatchesQuery(kv.Key, query, tokens)) return true;
                    if (JsonMatchesQuery(kv.Value, query, tokens)) return true;
                }
                return false;
            }
            if (node.IsArray)
            {
                foreach (var child in node.AsArray.Children)
                    if (JsonMatchesQuery(child, query, tokens)) return true;
                return false;
            }
            return false;
        }

        internal static List<string> SplitQueryTokens(string query)
        {
            var tokens = new List<string>();
            if (String.IsNullOrEmpty(query)) return tokens;
            var parts = query.Split(new[] { ' ', '\t', '\r', '\n', '_', '-', '.', '/', '\\', ',', ';' }, StringSplitOptions.RemoveEmptyEntries);
            for (int i = 0; i < parts.Length; ++i)
            {
                var p = parts[i].Trim().ToLowerInvariant();
                if (p.Length > 0 && !tokens.Contains(p)) tokens.Add(p);
            }
            return tokens;
        }

        internal static bool TextMatchesQuery(string text, string rawQuery, List<string> tokens)
        {
            if (String.IsNullOrEmpty(text)) return false;
            if (!String.IsNullOrEmpty(rawQuery) && text.IndexOf(rawQuery, StringComparison.OrdinalIgnoreCase) >= 0) return true;
            if (tokens.Count == 0) return false;
            var lower = text.ToLowerInvariant();
            if (tokens.Count == 1) return lower.Contains(tokens[0]);
            var compact = String.Concat(tokens.ToArray());
            if (compact.Length > 0 && lower.Contains(compact)) return true;
            for (int i = 0; i < tokens.Count; ++i)
                if (!lower.Contains(tokens[i])) return false;
            return true;
        }

        internal static int FindFirstMatchIndex(string text, string rawQuery, List<string> tokens)
        {
            if (String.IsNullOrEmpty(text)) return -1;
            if (!String.IsNullOrEmpty(rawQuery))
            {
                int idx = text.IndexOf(rawQuery, StringComparison.OrdinalIgnoreCase);
                if (idx >= 0) return idx;
            }
            if (tokens.Count > 1)
            {
                var compact = String.Concat(tokens.ToArray());
                int cIdx = text.IndexOf(compact, StringComparison.OrdinalIgnoreCase);
                if (cIdx >= 0) return cIdx;
                int first = -1;
                for (int i = 0; i < tokens.Count; ++i)
                {
                    int p = text.IndexOf(tokens[i], StringComparison.OrdinalIgnoreCase);
                    if (p < 0) return -1;
                    if (first < 0 || p < first) first = p;
                }
                return first;
            }
            if (tokens.Count == 1) return text.IndexOf(tokens[0], StringComparison.OrdinalIgnoreCase);
            return -1;
        }

        internal static bool MatchesAnyToken(string name, string[] tokens)
        {
            if (String.IsNullOrEmpty(name)) return false;
            var lower = name.ToLowerInvariant();
            for (int i = 0; i < tokens.Length; ++i)
                if (lower.Contains(tokens[i])) return true;
            return false;
        }

        internal static string NormalizeMemberName(string name)
        {
            if (name.Length > 17 && name[0] == '<')
            {
                int end = name.IndexOf(">k__BackingField", StringComparison.Ordinal);
                if (end > 1) return name.Substring(1, end - 1);
            }
            return name;
        }

        internal static bool ShouldSkipMemberName(string name)
        {
            if (String.IsNullOrEmpty(name)) return true;
            if (name.StartsWith("NativeFieldInfoPtr_", StringComparison.Ordinal)
                || name.StartsWith("NativeMethodInfoPtr_", StringComparison.Ordinal)
                || name.StartsWith("Il2Cpp", StringComparison.Ordinal))
                return true;
            return false;
        }

        internal static bool IsUnityObjectType(Type type)
        {
            for (var c = type; c != null; c = c.BaseType)
                if (c.FullName == "UnityEngine.Object") return true;
            return false;
        }

        internal static bool IsGameType(Type type)
        {
            if (type == null) return false;
            var full = type.FullName ?? "";
            if (full.Length == 0) return false;
            if (full.StartsWith("System.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppSystem.", StringComparison.Ordinal)
                || full.StartsWith("UnityEngine.", StringComparison.Ordinal)
                || full.StartsWith("Unity.", StringComparison.Ordinal)
                || full.StartsWith("TMPro.", StringComparison.Ordinal)
                || full.StartsWith("BepInEx.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppInterop.", StringComparison.Ordinal)
                || full.StartsWith("UnityTools.", StringComparison.Ordinal)
                || full.StartsWith("SimpleJSON.", StringComparison.Ordinal))
                return false;
            var asmName = type.Assembly != null ? (type.Assembly.GetName().Name ?? "") : "";
            return !TypeSearch.ExcludedFromValueScan(asmName);
        }

        internal static int Clamp(int value, int min, int max)
        {
            return value < min ? min : (value > max ? max : value);
        }
    }
}
