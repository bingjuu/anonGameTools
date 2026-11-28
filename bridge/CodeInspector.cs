using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using Mono.Cecil;
using Mono.Cecil.Cil;
using SimpleJSON;

namespace UnityTools
{
    // Mono-ONLY static/metadata code inspector backed by Mono.Cecil.
    // Reads game assemblies on demand with InMemory = true, ReadSymbols = false so disk DLLs are never locked.
    // All cached AssemblyDefinitions are disposed when the session closes.
    public sealed class CodeInspector : IDisposable
    {
        private readonly object _gate = new object();
        private readonly Dictionary<string, AssemblyDefinition> _cache = new Dictionary<string, AssemblyDefinition>(StringComparer.OrdinalIgnoreCase);
        private readonly Func<IEnumerable<string>> _assemblyPathProvider;

        public CodeInspector(Func<IEnumerable<string>> assemblyPathProvider = null)
        {
            _assemblyPathProvider = assemblyPathProvider;
        }

        public void Dispose()
        {
            Clear();
        }

        public void Clear()
        {
            lock (_gate)
            {
                foreach (var asm in _cache.Values)
                {
                    try { asm?.Dispose(); } catch { }
                }
                _cache.Clear();
            }
        }

        public JSONNode Inspect(JSONNode args)
        {
            if (args == null || !args.IsObject)
                return NotExecuted("arguments-must-be-object");

            var mode = (args["mode"].Value ?? "").Trim().ToLowerInvariant();
            if (mode.Length == 0 && !String.IsNullOrEmpty(args["query"].Value))
                mode = "find_refs";

            lock (_gate)
            {
                if (mode == "find_refs")
                    return FindRefs(args);
                if (mode == "read_method")
                    return ReadMethod(args);
            }

            return NotExecuted("invalid-code-inspect-mode");
        }

        private JSONNode FindRefs(JSONNode args)
        {
            var query = (args["query"].Value ?? "").Trim();
            if (query.Length == 0)
                return NotExecuted("query-required");

            var assemblyFilter = (args["assembly"].Value ?? "").Trim();
            var typeFilter = (args["type"].Value ?? "").Trim();
            var limit = Clamp(args["limit"].AsInt, 1, 100, 25);
            var offset = Math.Max(0, args["offset"].AsInt);

            var assemblies = LoadCandidateAssemblies(assemblyFilter);
            var hits = new List<RefHit>();

            foreach (var asm in assemblies)
            {
                var asmName = asm.Name != null ? (asm.Name.Name ?? "") : "";
                var isPrimary = String.Equals(asmName, "Assembly-CSharp", StringComparison.OrdinalIgnoreCase)
                    || String.Equals(asmName, "Assembly-CSharp-firstpass", StringComparison.OrdinalIgnoreCase);
                foreach (var type in EnumerateAllTypes(asm.MainModule))
                {
                    if (!MatchesTypeFilter(type, typeFilter)) continue;
                    foreach (var method in type.Methods)
                    {
                        if (!method.HasBody || method.Body == null) continue;
                        var instrs = method.Body.Instructions;
                        if (instrs == null || instrs.Count == 0) continue;

                        List<string> matchedStrings = null;
                        List<string> matchedFields = null;
                        List<string> matchedCalls = null;
                        HashSet<string> seenStrings = null;
                        HashSet<string> seenFields = null;
                        HashSet<string> seenCalls = null;

                        for (int i = 0; i < instrs.Count; ++i)
                        {
                            var instr = instrs[i];
                            if (instr.OpCode == OpCodes.Ldstr)
                            {
                                var s = instr.Operand as string;
                                if (!String.IsNullOrEmpty(s) && ContainsIgnoreCase(s, query))
                                {
                                    if (seenStrings == null) { seenStrings = new HashSet<string>(StringComparer.Ordinal); matchedStrings = new List<string>(); }
                                    if (matchedStrings.Count < 10)
                                    {
                                        var preview = Truncate(s, 160);
                                        if (seenStrings.Add(preview)) matchedStrings.Add(preview);
                                    }
                                }
                                continue;
                            }

                            var field = instr.Operand as FieldReference;
                            if (field != null)
                            {
                                var display = ShortTypeName(field.DeclaringType) + "." + field.Name;
                                if (ContainsIgnoreCase(field.Name, query) || ContainsIgnoreCase(display, query))
                                {
                                    if (seenFields == null) { seenFields = new HashSet<string>(StringComparer.Ordinal); matchedFields = new List<string>(); }
                                    if (matchedFields.Count < 10 && seenFields.Add(display))
                                        matchedFields.Add(display);
                                }
                                continue;
                            }

                            var call = instr.Operand as MethodReference;
                            if (call != null)
                            {
                                var display = ShortTypeName(call.DeclaringType) + "." + call.Name;
                                if (ContainsIgnoreCase(call.Name, query) || ContainsIgnoreCase(display, query))
                                {
                                    if (seenCalls == null) { seenCalls = new HashSet<string>(StringComparer.Ordinal); matchedCalls = new List<string>(); }
                                    if (matchedCalls.Count < 10 && seenCalls.Add(display))
                                        matchedCalls.Add(display);
                                }
                            }
                        }

                        if (matchedStrings == null && matchedFields == null && matchedCalls == null)
                            continue;

                        hits.Add(new RefHit
                        {
                            PrimaryPriority = isPrimary ? 0 : 1,
                            MatchScore = (matchedStrings != null ? matchedStrings.Count : 0)
                                       + (matchedFields != null ? matchedFields.Count * 2 : 0)
                                       + (matchedCalls != null ? matchedCalls.Count : 0),
                            AssemblyName = asmName,
                            TypeFullName = NormalizeTypeFullName(type),
                            MethodName = method.Name,
                            Signature = FormatMethodSignature(method),
                            InstructionCount = instrs.Count,
                            MatchedStrings = matchedStrings,
                            MatchedFields = matchedFields,
                            MatchedCalls = matchedCalls
                        });
                    }
                }
            }

            hits.Sort((a, b) =>
            {
                int cmp = a.PrimaryPriority.CompareTo(b.PrimaryPriority);
                if (cmp != 0) return cmp;
                cmp = b.MatchScore.CompareTo(a.MatchScore);
                if (cmp != 0) return cmp;
                cmp = String.Compare(a.TypeFullName, b.TypeFullName, StringComparison.Ordinal);
                if (cmp != 0) return cmp;
                return String.Compare(a.MethodName, b.MethodName, StringComparison.Ordinal);
            });

            var matchesArr = new JSONArray();
            int end = Math.Min(hits.Count, offset + limit);
            for (int i = offset; i < end; ++i)
            {
                var h = hits[i];
                var row = new JSONObject
                {
                    ["assembly"] = h.AssemblyName,
                    ["type"] = h.TypeFullName,
                    ["method"] = h.MethodName,
                    ["signature"] = h.Signature,
                    ["instructionCount"] = h.InstructionCount,
                    ["matchedStrings"] = ToJsonArray(h.MatchedStrings),
                    ["matchedFields"] = ToJsonArray(h.MatchedFields),
                    ["matchedCalls"] = ToJsonArray(h.MatchedCalls)
                };
                matchesArr.Add(row);
            }

            return new JSONObject
            {
                ["mode"] = "find_refs",
                ["runtime"] = "mono",
                ["query"] = query,
                ["total"] = hits.Count,
                ["offset"] = offset,
                ["limit"] = limit,
                ["hasMore"] = end < hits.Count,
                ["assembliesScanned"] = assemblies.Count,
                ["matches"] = matchesArr
            };
        }

        private JSONNode ReadMethod(JSONNode args)
        {
            var typeQuery = (args["type"].Value ?? "").Trim();
            if (typeQuery.Length == 0)
                return NotExecuted("type-required");

            var methodQuery = (args["method"].Value ?? "").Trim();
            if (methodQuery.Length == 0)
                return NotExecuted("method-required");

            var assemblyFilter = (args["assembly"].Value ?? "").Trim();
            var filter = (args["filter"].Value ?? "").Trim();
            var window = Clamp(args["window"].AsInt, 1, 50, 15);
            var maxInstructions = Clamp(args["maxInstructions"].AsInt, 10, 400, 120);

            var assemblies = LoadCandidateAssemblies(assemblyFilter);
            TypeDefinition matchedType = null;
            string matchedAsmName = "";

            foreach (var asm in assemblies)
            {
                foreach (var type in EnumerateAllTypes(asm.MainModule))
                {
                    if (IsExactTypeMatch(type, typeQuery))
                    {
                        matchedType = type;
                        matchedAsmName = asm.Name != null ? (asm.Name.Name ?? "") : "";
                        break;
                    }
                }
                if (matchedType != null) break;
            }

            // Fallback: case-insensitive match if exact case match missed
            if (matchedType == null)
            {
                foreach (var asm in assemblies)
                {
                    foreach (var type in EnumerateAllTypes(asm.MainModule))
                    {
                        if (IsCaseInsensitiveTypeMatch(type, typeQuery))
                        {
                            matchedType = type;
                            matchedAsmName = asm.Name != null ? (asm.Name.Name ?? "") : "";
                            break;
                        }
                    }
                    if (matchedType != null) break;
                }
            }

            if (matchedType == null)
                return NotExecuted("type-not-found");

            var overloads = new List<MethodDefinition>();
            foreach (var m in matchedType.Methods)
            {
                if (String.Equals(m.Name, methodQuery, StringComparison.OrdinalIgnoreCase)
                    || String.Equals(FormatMethodSignature(m), methodQuery, StringComparison.OrdinalIgnoreCase))
                {
                    overloads.Add(m);
                }
            }

            if (overloads.Count == 0)
                return NotExecuted("method-not-found");

            MethodDefinition target = null;
            foreach (var m in overloads)
            {
                if (String.Equals(FormatMethodSignature(m), methodQuery, StringComparison.OrdinalIgnoreCase) && m.HasBody)
                {
                    target = m;
                    break;
                }
            }
            if (target == null && filter.Length > 0)
            {
                foreach (var m in overloads)
                {
                    if (m.HasBody && MethodContainsFilter(m, filter))
                    {
                        target = m;
                        break;
                    }
                }
            }
            if (target == null)
            {
                foreach (var m in overloads)
                {
                    if (m.HasBody) { target = m; break; }
                }
            }
            if (target == null)
                return NotExecuted("method-has-no-il-body");

            var compact = new List<CompactLine>(target.Body.Instructions.Count);
            var summaryStrings = new List<string>();
            var summaryFields = new List<string>();
            var summaryCalls = new List<string>();
            var seenStrings = new HashSet<string>(StringComparer.Ordinal);
            var seenFields = new HashSet<string>(StringComparer.Ordinal);
            var seenCalls = new HashSet<string>(StringComparer.Ordinal);

            foreach (var instr in target.Body.Instructions)
            {
                if (instr.OpCode == OpCodes.Nop) continue;

                string rawLiteral = null;
                if (instr.OpCode == OpCodes.Ldstr)
                {
                    rawLiteral = instr.Operand as string;
                    if (rawLiteral != null && summaryStrings.Count < 50)
                    {
                        var preview = Truncate(rawLiteral, 120);
                        if (seenStrings.Add(preview)) summaryStrings.Add(preview);
                    }
                }
                else if (instr.Operand is FieldReference fRef)
                {
                    var fDisp = ShortTypeName(fRef.DeclaringType) + "." + fRef.Name;
                    if (summaryFields.Count < 50 && seenFields.Add(fDisp)) summaryFields.Add(fDisp);
                }
                else if (instr.Operand is MethodReference mRef)
                {
                    var mDisp = ShortTypeName(mRef.DeclaringType) + "." + mRef.Name;
                    if (summaryCalls.Count < 50 && seenCalls.Add(mDisp)) summaryCalls.Add(mDisp);
                }

                compact.Add(new CompactLine
                {
                    Text = FormatInstruction(target, instr),
                    RawLiteral = rawLiteral
                });
            }

            var outputLines = new JSONArray();
            bool truncated = false;
            int filterMatches = 0;

            if (filter.Length > 0)
            {
                var intervals = new List<IntRange>();
                for (int i = 0; i < compact.Count; ++i)
                {
                    bool hit = ContainsIgnoreCase(compact[i].Text, filter)
                        || (compact[i].RawLiteral != null && ContainsIgnoreCase(compact[i].RawLiteral, filter));
                    if (!hit) continue;
                    ++filterMatches;
                    int s = Math.Max(0, i - window);
                    int e = Math.Min(compact.Count - 1, i + window);
                    if (intervals.Count > 0 && s <= intervals[intervals.Count - 1].End + 1)
                    {
                        var last = intervals[intervals.Count - 1];
                        intervals[intervals.Count - 1] = new IntRange { Start = last.Start, End = Math.Max(last.End, e) };
                    }
                    else
                    {
                        intervals.Add(new IntRange { Start = s, End = e });
                    }
                }

                int emittedInstrs = 0;
                int prevEnd = -1;
                foreach (var range in intervals)
                {
                    if (prevEnd >= 0 && range.Start > prevEnd + 1)
                        outputLines.Add("--- skipped " + (range.Start - prevEnd - 1) + " instructions ---");
                    else if (prevEnd < 0 && range.Start > 0)
                        outputLines.Add("--- skipped " + range.Start + " leading instructions ---");

                    for (int i = range.Start; i <= range.End; ++i)
                    {
                        if (emittedInstrs >= maxInstructions)
                        {
                            truncated = true;
                            break;
                        }
                        outputLines.Add(compact[i].Text);
                        ++emittedInstrs;
                    }
                    prevEnd = range.End;
                    if (truncated) break;
                }
                if (!truncated && prevEnd >= 0 && prevEnd < compact.Count - 1)
                    outputLines.Add("--- skipped " + (compact.Count - 1 - prevEnd) + " trailing instructions ---");
            }
            else
            {
                int take = Math.Min(compact.Count, maxInstructions);
                for (int i = 0; i < take; ++i)
                    outputLines.Add(compact[i].Text);
                truncated = compact.Count > take;
            }

            var result = new JSONObject
            {
                ["mode"] = "read_method",
                ["runtime"] = "mono",
                ["assembly"] = matchedAsmName,
                ["type"] = NormalizeTypeFullName(matchedType),
                ["method"] = target.Name,
                ["signature"] = FormatMethodSignature(target),
                ["totalInstructions"] = compact.Count,
                ["returnedInstructions"] = outputLines.Count,
                ["truncated"] = truncated,
                ["instructions"] = outputLines,
                ["strings"] = ToJsonArray(summaryStrings),
                ["fields"] = ToJsonArray(summaryFields),
                ["calls"] = ToJsonArray(summaryCalls)
            };

            if (filter.Length > 0)
            {
                result["filter"] = filter;
                result["window"] = window;
                result["filterMatches"] = filterMatches;
            }
            if (truncated)
            {
                result["hint"] = "Method body truncated; pass filter (e.g. a string literal, field, or method name) to inspect a +-15 instruction window around matches.";
            }
            if (overloads.Count > 1)
            {
                var ov = new JSONArray();
                foreach (var m in overloads) ov.Add(FormatMethodSignature(m));
                result["overloads"] = ov;
            }
            return result;
        }

        private List<AssemblyDefinition> LoadCandidateAssemblies(string assemblyFilter)
        {
            var paths = CollectAssemblyPaths();
            var result = new List<AssemblyDefinition>();

            lock (_gate)
            {
                foreach (var path in paths)
                {
                    if (String.IsNullOrEmpty(path)) continue;
                    var stem = Path.GetFileNameWithoutExtension(path) ?? "";
                    if (!String.IsNullOrEmpty(assemblyFilter) && !ContainsIgnoreCase(stem, assemblyFilter))
                        continue;

                    AssemblyDefinition cached;
                    if (_cache.TryGetValue(path, out cached))
                    {
                        if (cached != null) result.Add(cached);
                        continue;
                    }

                    if (!File.Exists(path)) continue;
                    try
                    {
                        var rp = new ReaderParameters { InMemory = true, ReadSymbols = false };
                        var asm = AssemblyDefinition.ReadAssembly(path, rp);
                        _cache[path] = asm;
                        result.Add(asm);
                    }
                    catch
                    {
                        // Cache null sentinel for unreadable/native DLLs so we don't retry them every call
                        _cache[path] = null;
                    }
                }
            }
            return result;
        }

        private List<string> CollectAssemblyPaths()
        {
            var raw = new List<string>();
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            Action<string> addPath = p =>
            {
                if (String.IsNullOrEmpty(p)) return;
                string full;
                try { full = Path.GetFullPath(p); } catch { return; }
                if (!File.Exists(full)) return;
                if (seen.Add(full)) raw.Add(full);
            };

            if (_assemblyPathProvider != null)
            {
                foreach (var p in _assemblyPathProvider())
                    addPath(p);
                return raw;
            }

            string managedDir = null;
            foreach (var asm in AppDomain.CurrentDomain.GetAssemblies())
            {
                try
                {
                    if (asm.IsDynamic) continue;
                    var loc = asm.Location;
                    if (String.IsNullOrEmpty(loc) || !File.Exists(loc)) continue;
                    var name = asm.GetName().Name ?? "";
                    if (managedDir == null && (String.Equals(name, "Assembly-CSharp", StringComparison.OrdinalIgnoreCase)
                                               || String.Equals(name, "UnityEngine.CoreModule", StringComparison.OrdinalIgnoreCase)
                                               || String.Equals(name, "UnityEngine", StringComparison.OrdinalIgnoreCase)))
                    {
                        managedDir = Path.GetDirectoryName(loc);
                    }
                    if (!TypeSearch.Excluded(name))
                        addPath(loc);
                }
                catch { }
            }

            if (!String.IsNullOrEmpty(managedDir) && Directory.Exists(managedDir))
            {
                try
                {
                    foreach (var dll in Directory.GetFiles(managedDir, "*.dll"))
                    {
                        var stem = Path.GetFileNameWithoutExtension(dll) ?? "";
                        if (!TypeSearch.Excluded(stem))
                            addPath(dll);
                    }
                }
                catch { }
            }

            raw.Sort((a, b) =>
            {
                int pa = AssemblySortRank(a);
                int pb = AssemblySortRank(b);
                if (pa != pb) return pa.CompareTo(pb);
                return String.Compare(Path.GetFileName(a), Path.GetFileName(b), StringComparison.OrdinalIgnoreCase);
            });
            return raw;
        }

        private static int AssemblySortRank(string path)
        {
            var stem = Path.GetFileNameWithoutExtension(path) ?? "";
            if (String.Equals(stem, "Assembly-CSharp", StringComparison.OrdinalIgnoreCase)) return 0;
            if (String.Equals(stem, "Assembly-CSharp-firstpass", StringComparison.OrdinalIgnoreCase)) return 1;
            return 2;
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

        private static string NormalizeTypeFullName(TypeReference type)
        {
            if (type == null) return "";
            var full = type.FullName ?? type.Name ?? "";
            return full.Replace('/', '+');
        }

        private static bool MatchesTypeFilter(TypeDefinition type, string filter)
        {
            if (String.IsNullOrEmpty(filter)) return true;
            var full = NormalizeTypeFullName(type);
            return ContainsIgnoreCase(full, filter) || ContainsIgnoreCase(type.Name ?? "", filter);
        }

        private static bool IsExactTypeMatch(TypeDefinition type, string query)
        {
            var normalized = NormalizeTypeFullName(type);
            var qNorm = query.Replace('/', '+');
            return String.Equals(normalized, qNorm, StringComparison.Ordinal)
                || String.Equals(type.FullName, query, StringComparison.Ordinal)
                || String.Equals(type.Name, query, StringComparison.Ordinal);
        }

        private static bool IsCaseInsensitiveTypeMatch(TypeDefinition type, string query)
        {
            var normalized = NormalizeTypeFullName(type);
            var qNorm = query.Replace('/', '+');
            return String.Equals(normalized, qNorm, StringComparison.OrdinalIgnoreCase)
                || String.Equals(type.FullName, query, StringComparison.OrdinalIgnoreCase)
                || String.Equals(type.Name, query, StringComparison.OrdinalIgnoreCase);
        }

        private static bool MethodContainsFilter(MethodDefinition method, string filter)
        {
            if (!method.HasBody || method.Body == null) return false;
            foreach (var instr in method.Body.Instructions)
            {
                if (instr.OpCode == OpCodes.Nop) continue;
                if (instr.OpCode == OpCodes.Ldstr && instr.Operand is string s && ContainsIgnoreCase(s, filter))
                    return true;
                if (ContainsIgnoreCase(FormatInstruction(method, instr), filter))
                    return true;
            }
            return false;
        }

        private static string FormatMethodSignature(MethodReference method)
        {
            var sb = new StringBuilder();
            sb.Append(ShortTypeName(method.ReturnType)).Append(' ').Append(method.Name).Append('(');
            for (int i = 0; i < method.Parameters.Count; ++i)
            {
                if (i > 0) sb.Append(", ");
                var p = method.Parameters[i];
                sb.Append(ShortTypeName(p.ParameterType));
                if (!String.IsNullOrEmpty(p.Name))
                    sb.Append(' ').Append(p.Name);
            }
            sb.Append(')');
            return sb.ToString();
        }

        private static string ShortTypeName(TypeReference type)
        {
            if (type == null) return "?";
            var name = type.Name ?? type.FullName ?? "?";
            switch (type.FullName)
            {
                case "System.Void": return "void";
                case "System.Boolean": return "bool";
                case "System.Int32": return "int";
                case "System.Int64": return "long";
                case "System.Single": return "float";
                case "System.Double": return "double";
                case "System.String": return "string";
                case "System.Object": return "object";
            }
            return name;
        }

        private static string FormatInstruction(MethodDefinition method, Instruction instr)
        {
            var prefix = "IL_" + instr.Offset.ToString("X4") + ": " + instr.OpCode.Name;
            var op = instr.Operand;

            if (op == null)
            {
                var argHint = ImplicitArgHint(method, instr.OpCode);
                return argHint == null ? prefix : prefix + " (" + argHint + ")";
            }

            if (instr.OpCode == OpCodes.Ldstr && op is string str)
                return prefix + " \"" + EscapeString(Truncate(str, 160)) + "\"";

            if (op is Instruction target)
                return prefix + " IL_" + target.Offset.ToString("X4");

            if (op is Instruction[] targets)
            {
                var sb = new StringBuilder();
                sb.Append(prefix).Append(" [");
                int cap = Math.Min(targets.Length, 16);
                for (int i = 0; i < cap; ++i)
                {
                    if (i > 0) sb.Append(", ");
                    sb.Append("IL_").Append(targets[i].Offset.ToString("X4"));
                }
                if (targets.Length > cap) sb.Append(", ...(").Append(targets.Length).Append(')');
                sb.Append(']');
                return sb.ToString();
            }

            if (op is FieldReference field)
                return prefix + " " + ShortTypeName(field.DeclaringType) + "." + field.Name;

            if (op is MethodReference call)
            {
                var sb = new StringBuilder();
                sb.Append(prefix).Append(' ').Append(ShortTypeName(call.DeclaringType)).Append('.').Append(call.Name).Append('(');
                for (int i = 0; i < call.Parameters.Count; ++i)
                {
                    if (i > 0) sb.Append(", ");
                    sb.Append(ShortTypeName(call.Parameters[i].ParameterType));
                }
                sb.Append(')');
                return sb.ToString();
            }

            if (op is TypeReference typeRef)
                return prefix + " " + ShortTypeName(typeRef);

            if (op is ParameterDefinition param)
                return prefix + " " + (String.IsNullOrEmpty(param.Name) ? ("arg" + param.Index) : param.Name);

            if (op is VariableDefinition local)
                return prefix + " V_" + local.Index;

            return prefix + " " + Convert.ToString(op, CultureInfo.InvariantCulture);
        }

        private static string ImplicitArgHint(MethodDefinition method, OpCode code)
        {
            int idx = -1;
            if (code == OpCodes.Ldarg_0) idx = 0;
            else if (code == OpCodes.Ldarg_1) idx = 1;
            else if (code == OpCodes.Ldarg_2) idx = 2;
            else if (code == OpCodes.Ldarg_3) idx = 3;
            if (idx < 0) return null;

            if (!method.IsStatic)
            {
                if (idx == 0) return "this";
                int pIdx = idx - 1;
                return pIdx < method.Parameters.Count && !String.IsNullOrEmpty(method.Parameters[pIdx].Name)
                    ? method.Parameters[pIdx].Name
                    : null;
            }
            return idx < method.Parameters.Count && !String.IsNullOrEmpty(method.Parameters[idx].Name)
                ? method.Parameters[idx].Name
                : null;
        }

        private static string EscapeString(string s)
        {
            return s.Replace("\\", "\\\\")
                    .Replace("\"", "\\\"")
                    .Replace("\r", "\\r")
                    .Replace("\n", "\\n")
                    .Replace("\t", "\\t");
        }

        private static string Truncate(string s, int maxLen)
        {
            if (s == null || s.Length <= maxLen) return s ?? "";
            return s.Substring(0, maxLen) + "...";
        }

        private static bool ContainsIgnoreCase(string haystack, string needle)
        {
            return haystack != null && needle != null
                && haystack.IndexOf(needle, StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static int Clamp(int value, int min, int max, int defaultValue)
        {
            if (value <= 0) return defaultValue;
            if (value < min) return min;
            if (value > max) return max;
            return value;
        }

        private static JSONArray ToJsonArray(List<string> items)
        {
            var arr = new JSONArray();
            if (items != null)
                foreach (var s in items) arr.Add(s);
            return arr;
        }

        private static JSONObject NotExecuted(string error)
        {
            return new JSONObject
            {
                ["state"] = "not-executed",
                ["error"] = error
            };
        }

        private struct CompactLine
        {
            public string Text;
            public string RawLiteral;
        }

        private struct IntRange
        {
            public int Start;
            public int End;
        }

        private sealed class RefHit
        {
            public int PrimaryPriority;
            public int MatchScore;
            public string AssemblyName;
            public string TypeFullName;
            public string MethodName;
            public string Signature;
            public int InstructionCount;
            public List<string> MatchedStrings;
            public List<string> MatchedFields;
            public List<string> MatchedCalls;
        }
    }
}
