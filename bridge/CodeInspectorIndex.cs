using System;
using System.Collections.Generic;
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace UnityTools
{
    // Read-only lazy inverted index built once per loaded AssemblyDefinition.
    // Eliminates repeated IL opcode walking in CodeInspector.FindRefs and linear type scans in ReadMethod.
    internal sealed class AssemblyCodeIndex
    {
        private const int MaxIndexedStringChars = 512;

        internal sealed class IndexedMethod
        {
            public string TypeFullName;
            public string TypeShortName;
            public string MethodName;
            public string Signature;
            public int InstructionCount;
            public string[] Strings;
            public string[] FieldNames;
            public string[] FieldDisplays;
            public string[] CallNames;
            public string[] CallDisplays;
        }

        public string AssemblyName { get; private set; }
        public bool IsPrimary { get; private set; }

        private readonly List<IndexedMethod> _methods = new List<IndexedMethod>();
        private readonly Dictionary<string, List<int>> _trigrams = new Dictionary<string, List<int>>(StringComparer.Ordinal);
        private readonly Dictionary<char, List<int>> _nonAsciiChars = new Dictionary<char, List<int>>();
        private readonly List<int> _longStringMethods = new List<int>();

        private readonly Dictionary<string, TypeDefinition> _exactByNormFull = new Dictionary<string, TypeDefinition>(StringComparer.Ordinal);
        private readonly Dictionary<string, TypeDefinition> _exactByRawFull = new Dictionary<string, TypeDefinition>(StringComparer.Ordinal);
        private readonly Dictionary<string, TypeDefinition> _exactByShort = new Dictionary<string, TypeDefinition>(StringComparer.Ordinal);
        private readonly Dictionary<string, TypeDefinition> _ciByNormFull = new Dictionary<string, TypeDefinition>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, TypeDefinition> _ciByRawFull = new Dictionary<string, TypeDefinition>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, TypeDefinition> _ciByShort = new Dictionary<string, TypeDefinition>(StringComparer.OrdinalIgnoreCase);

        private AssemblyCodeIndex() { }

        public static AssemblyCodeIndex Build(
            AssemblyDefinition asm,
            Func<TypeReference, string> normalizeTypeFullName,
            Func<TypeReference, string> shortTypeName,
            Func<MethodReference, string> formatMethodSignature)
        {
            var idx = new AssemblyCodeIndex();
            var asmName = asm.Name != null ? (asm.Name.Name ?? "") : "";
            idx.AssemblyName = asmName;
            idx.IsPrimary = String.Equals(asmName, "Assembly-CSharp", StringComparison.OrdinalIgnoreCase)
                || String.Equals(asmName, "Assembly-CSharp-firstpass", StringComparison.OrdinalIgnoreCase);

            var methodStrings = new List<string>();
            var seenMethodStrings = new HashSet<string>(StringComparer.Ordinal);
            var methodFieldNames = new List<string>();
            var methodFieldDisplays = new List<string>();
            var seenMethodFields = new HashSet<string>(StringComparer.Ordinal);
            var methodCallNames = new List<string>();
            var methodCallDisplays = new List<string>();
            var seenMethodCalls = new HashSet<string>(StringComparer.Ordinal);

            var methodTrigrams = new HashSet<string>(StringComparer.Ordinal);
            var methodNonAscii = new HashSet<char>();

            foreach (var type in EnumerateAllTypes(asm.MainModule))
            {
                var normFull = normalizeTypeFullName(type);
                var rawFull = type.FullName ?? "";
                var shortName = type.Name ?? "";

                if (normFull.Length > 0)
                {
                    if (!idx._exactByNormFull.ContainsKey(normFull)) idx._exactByNormFull[normFull] = type;
                    if (!idx._ciByNormFull.ContainsKey(normFull)) idx._ciByNormFull[normFull] = type;
                }
                if (rawFull.Length > 0)
                {
                    if (!idx._exactByRawFull.ContainsKey(rawFull)) idx._exactByRawFull[rawFull] = type;
                    if (!idx._ciByRawFull.ContainsKey(rawFull)) idx._ciByRawFull[rawFull] = type;
                }
                if (shortName.Length > 0)
                {
                    if (!idx._exactByShort.ContainsKey(shortName)) idx._exactByShort[shortName] = type;
                    if (!idx._ciByShort.ContainsKey(shortName)) idx._ciByShort[shortName] = type;
                }

                foreach (var method in type.Methods)
                {
                    if (!method.HasBody || method.Body == null) continue;
                    var instrs = method.Body.Instructions;
                    if (instrs == null || instrs.Count == 0) continue;

                    methodStrings.Clear();
                    seenMethodStrings.Clear();
                    methodFieldNames.Clear();
                    methodFieldDisplays.Clear();
                    seenMethodFields.Clear();
                    methodCallNames.Clear();
                    methodCallDisplays.Clear();
                    seenMethodCalls.Clear();
                    methodTrigrams.Clear();
                    methodNonAscii.Clear();
                    bool hasLongString = false;

                    for (int i = 0; i < instrs.Count; ++i)
                    {
                        var instr = instrs[i];
                        if (instr.OpCode == OpCodes.Ldstr)
                        {
                            var s = instr.Operand as string;
                            if (!String.IsNullOrEmpty(s))
                            {
                                if (seenMethodStrings.Add(s)) methodStrings.Add(s);
                                if (s.Length > MaxIndexedStringChars) hasLongString = true;
                                CollectGrams(s, methodTrigrams, methodNonAscii);
                            }
                            continue;
                        }

                        var field = instr.Operand as FieldReference;
                        if (field != null)
                        {
                            var fname = field.Name ?? "";
                            var display = shortTypeName(field.DeclaringType) + "." + fname;
                            if (seenMethodFields.Add(display))
                            {
                                methodFieldNames.Add(fname);
                                methodFieldDisplays.Add(display);
                            }
                            if (display.Length > MaxIndexedStringChars) hasLongString = true;
                            CollectGrams(display, methodTrigrams, methodNonAscii);
                            continue;
                        }

                        var call = instr.Operand as MethodReference;
                        if (call != null)
                        {
                            var cname = call.Name ?? "";
                            var display = shortTypeName(call.DeclaringType) + "." + cname;
                            if (seenMethodCalls.Add(display))
                            {
                                methodCallNames.Add(cname);
                                methodCallDisplays.Add(display);
                            }
                            if (display.Length > MaxIndexedStringChars) hasLongString = true;
                            CollectGrams(display, methodTrigrams, methodNonAscii);
                        }
                    }

                    int methodId = idx._methods.Count;
                    idx._methods.Add(new IndexedMethod
                    {
                        TypeFullName = normFull,
                        TypeShortName = shortName,
                        MethodName = method.Name ?? "",
                        Signature = formatMethodSignature(method),
                        InstructionCount = instrs.Count,
                        Strings = methodStrings.Count > 0 ? methodStrings.ToArray() : EmptyStrings,
                        FieldNames = methodFieldNames.Count > 0 ? methodFieldNames.ToArray() : EmptyStrings,
                        FieldDisplays = methodFieldDisplays.Count > 0 ? methodFieldDisplays.ToArray() : EmptyStrings,
                        CallNames = methodCallNames.Count > 0 ? methodCallNames.ToArray() : EmptyStrings,
                        CallDisplays = methodCallDisplays.Count > 0 ? methodCallDisplays.ToArray() : EmptyStrings
                    });

                    if (hasLongString) idx._longStringMethods.Add(methodId);
                    foreach (var g in methodTrigrams) AppendPosting(idx._trigrams, g, methodId);
                    foreach (var ch in methodNonAscii) AppendCharPosting(idx._nonAsciiChars, ch, methodId);
                }
            }

            return idx;
        }

        public TypeDefinition TryFindTypeExact(string query)
        {
            var qNorm = query.Replace('/', '+');
            TypeDefinition td;
            if (_exactByNormFull.TryGetValue(qNorm, out td)) return td;
            if (_exactByRawFull.TryGetValue(query, out td)) return td;
            if (_exactByShort.TryGetValue(query, out td)) return td;
            return null;
        }

        public TypeDefinition TryFindTypeIgnoreCase(string query)
        {
            var qNorm = query.Replace('/', '+');
            TypeDefinition td;
            if (_ciByNormFull.TryGetValue(qNorm, out td)) return td;
            if (_ciByRawFull.TryGetValue(query, out td)) return td;
            if (_ciByShort.TryGetValue(query, out td)) return td;
            return null;
        }

        public IList<IndexedMethod> QueryCandidates(string query)
        {
            if (_methods.Count == 0 || String.IsNullOrEmpty(query))
                return EmptyMethods;

            var qLower = query.ToLowerInvariant();
            List<int> ids = null;

            if (qLower.Length >= 3)
            {
                var lists = new List<List<int>>();
                var seenG = new HashSet<string>(StringComparer.Ordinal);
                int maxStart = qLower.Length - 3;
                int step = maxStart > 24 ? Math.Max(1, maxStart / 16) : 1;
                for (int i = 0; i <= maxStart; i += step)
                {
                    var g = qLower.Substring(i, 3);
                    if (!seenG.Add(g)) continue;
                    List<int> post;
                    if (!_trigrams.TryGetValue(g, out post))
                    {
                        lists = null;
                        break;
                    }
                    lists.Add(post);
                }
                if (lists != null && maxStart > 0)
                {
                    var tail = qLower.Substring(maxStart, 3);
                    if (seenG.Add(tail))
                    {
                        List<int> post;
                        if (!_trigrams.TryGetValue(tail, out post))
                            lists = null;
                        else
                            lists.Add(post);
                    }
                }

                if (lists != null && lists.Count > 0)
                    ids = IntersectSortedPostings(lists);
                else
                    ids = new List<int>();

                if (_longStringMethods.Count > 0)
                    ids = UnionSorted(ids, _longStringMethods);
            }
            else
            {
                var charLists = new List<List<int>>();
                for (int i = 0; i < qLower.Length; ++i)
                {
                    if (qLower[i] >= 128)
                    {
                        List<int> post;
                        if (!_nonAsciiChars.TryGetValue(qLower[i], out post))
                            return _longStringMethods.Count == 0 ? EmptyMethods : Materialize(_longStringMethods);
                        charLists.Add(post);
                    }
                }
                if (charLists.Count > 0)
                {
                    ids = IntersectSortedPostings(charLists);
                    if (_longStringMethods.Count > 0)
                        ids = UnionSorted(ids, _longStringMethods);
                }
                else
                {
                    // 1-2 char pure-ASCII substring query: inspect pre-extracted method summaries without re-walking IL.
                    return _methods;
                }
            }

            if (ids == null || ids.Count == 0)
                return EmptyMethods;

            return Materialize(ids);
        }

        private List<IndexedMethod> Materialize(List<int> ids)
        {
            var result = new List<IndexedMethod>(ids.Count);
            for (int i = 0; i < ids.Count; ++i)
                result.Add(_methods[ids[i]]);
            return result;
        }

        private static void CollectGrams(string text, HashSet<string> trigrams, HashSet<char> nonAscii)
        {
            if (String.IsNullOrEmpty(text)) return;
            int len = Math.Min(text.Length, MaxIndexedStringChars);
            var lower = (len == text.Length ? text : text.Substring(0, len)).ToLowerInvariant();
            for (int i = 0; i < lower.Length; ++i)
            {
                if (lower[i] >= 128) nonAscii.Add(lower[i]);
                if (i + 3 <= lower.Length)
                    trigrams.Add(lower.Substring(i, 3));
            }
        }

        private static void AppendPosting(Dictionary<string, List<int>> map, string key, int id)
        {
            List<int> list;
            if (!map.TryGetValue(key, out list))
            {
                list = new List<int>(2);
                map[key] = list;
            }
            list.Add(id);
        }

        private static void AppendCharPosting(Dictionary<char, List<int>> map, char key, int id)
        {
            List<int> list;
            if (!map.TryGetValue(key, out list))
            {
                list = new List<int>(2);
                map[key] = list;
            }
            list.Add(id);
        }

        private static List<int> IntersectSortedPostings(List<List<int>> lists)
        {
            lists.Sort((a, b) => a.Count.CompareTo(b.Count));
            var acc = new List<int>(lists[0]);
            var next = new List<int>();
            for (int li = 1; li < lists.Count && acc.Count > 0; ++li)
            {
                var other = lists[li];
                next.Clear();
                int i = 0, j = 0;
                while (i < acc.Count && j < other.Count)
                {
                    int a = acc[i];
                    int b = other[j];
                    if (a == b) { next.Add(a); ++i; ++j; }
                    else if (a < b) ++i;
                    else ++j;
                }
                var tmp = acc;
                acc = next;
                next = tmp;
            }
            return acc;
        }

        private static List<int> UnionSorted(List<int> a, List<int> b)
        {
            if (a.Count == 0) return new List<int>(b);
            if (b.Count == 0) return a;
            var res = new List<int>(a.Count + b.Count);
            int i = 0, j = 0;
            while (i < a.Count && j < b.Count)
            {
                if (a[i] == b[j]) { res.Add(a[i]); ++i; ++j; }
                else if (a[i] < b[j]) res.Add(a[i++]);
                else res.Add(b[j++]);
            }
            while (i < a.Count) res.Add(a[i++]);
            while (j < b.Count) res.Add(b[j++]);
            return res;
        }

        private static IEnumerable<TypeDefinition> EnumerateAllTypes(ModuleDefinition module)
        {
            if (module == null) yield break;
            foreach (var type in module.Types)
            {
                foreach (var nested in EnumerateTypeTree(type))
                    yield return nested;
            }
        }

        private static IEnumerable<TypeDefinition> EnumerateTypeTree(TypeDefinition type)
        {
            if (type == null) yield break;
            if (type.Name != "<Module>")
                yield return type;
            if (type.HasNestedTypes)
            {
                foreach (var nested in type.NestedTypes)
                {
                    foreach (var sub in EnumerateTypeTree(nested))
                        yield return sub;
                }
            }
        }

        private static readonly string[] EmptyStrings = new string[0];
        private static readonly IndexedMethod[] EmptyMethods = new IndexedMethod[0];
    }
}
