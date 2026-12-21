using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
#if IL2CPP || NET6_0_OR_GREATER
using System.Security.Cryptography;
using System.Text;
#endif

namespace UnityTools
{
    // Load-time read-only IL scanner & O(1) RuntimeMethodHandle guard for broken Il2CppInteropGen methods
    // (G2: ldstr -> Il2CppSystem.Object crash stubs & "Method unstripping failed" NotSupportedException stubs).
    // Strictly read-only on game files; writes atomic cache only to %LOCALAPPDATA%\anonGameTools\cache\interop\.
    public static class UnsafeInteropGuard
    {
        public const int DetectorVersion = 1;

        public sealed class ScanStats
        {
            public int AssembliesScanned;
            public int CacheHits;
            public int CacheMisses;
            public int FlaggedCount;
            public int LdstrToObjectCount;
            public int UnstripStubCount;
            public int Errors;
        }

        private static readonly object _lock = new object();
        private static readonly HashSet<RuntimeMethodHandle> _blockedHandles = new HashSet<RuntimeMethodHandle>();
        private static readonly HashSet<string> _flaggedTypeMethods = new HashSet<string>(StringComparer.Ordinal);
#if IL2CPP || NET6_0_OR_GREATER
        private static readonly Dictionary<string, List<UnsafeInteropIlScanner.FlaggedEntry>> _pendingByAssembly =
            new Dictionary<string, List<UnsafeInteropIlScanner.FlaggedEntry>>(StringComparer.OrdinalIgnoreCase);
        private static readonly HashSet<string> _resolvedAssemblies = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
#endif
        private static volatile bool _hasAnyFlagged;

        public static bool IsSafe(MethodBase method)
        {
            if (method == null || !_hasAnyFlagged) return true;
            RuntimeMethodHandle handle;
            try { handle = method.MethodHandle; }
            catch { return true; }

            bool hasOpenHandle = false;
            RuntimeMethodHandle openHandle = default(RuntimeMethodHandle);
            if (method.IsGenericMethod && !method.IsGenericMethodDefinition)
            {
                var mi = method as MethodInfo;
                if (mi != null)
                {
                    try
                    {
                        var openDef = mi.GetGenericMethodDefinition();
                        if (openDef != null)
                        {
                            openHandle = openDef.MethodHandle;
                            hasOpenHandle = true;
                        }
                    }
                    catch { }
                }
            }

            lock (_lock)
            {
                if (_blockedHandles.Contains(handle)) return false;
                if (hasOpenHandle && _blockedHandles.Contains(openHandle)) return false;
#if IL2CPP || NET6_0_OR_GREATER
                if (_pendingByAssembly.Count > 0 && method.DeclaringType != null)
                {
                    var asm = method.DeclaringType.Assembly;
                    var asmName = asm != null ? asm.GetName().Name : null;
                    if (!String.IsNullOrEmpty(asmName) && _pendingByAssembly.ContainsKey(asmName))
                    {
                        ResolveAssemblyLocked(asm, asmName);
                        if (_blockedHandles.Contains(handle)) return false;
                        if (hasOpenHandle && _blockedHandles.Contains(openHandle)) return false;
                    }
                }
#endif
            }
            return true;
        }

        public static bool IsSafeProperty(PropertyInfo prop, bool forRead, bool forWrite)
        {
            if (prop == null) return false;
            if (forRead)
            {
                MethodInfo getter;
                try { getter = prop.GetGetMethod(true); }
                catch { return false; }
                if (getter == null || !IsSafe(getter)) return false;
            }
            if (forWrite)
            {
                MethodInfo setter;
                try { setter = prop.GetSetMethod(true); }
                catch { return false; }
                if (setter == null || !IsSafe(setter)) return false;
            }
            return true;
        }

        public static bool TryInvoke(MethodBase method, object target, object[] args, out object result)
        {
            result = null;
            if (method == null || !IsSafe(method)) return false;
            var ctor = target == null ? method as ConstructorInfo : null;
            result = ctor != null ? ctor.Invoke(args) : method.Invoke(target, args);
            return true;
        }

        public static bool TryGetPropertyValue(PropertyInfo prop, object target, object[] index, out object result)
        {
            result = null;
            if (!IsSafeProperty(prop, true, false)) return false;
            result = prop.GetValue(target, index);
            return true;
        }

        public static bool TrySetPropertyValue(PropertyInfo prop, object target, object value, object[] index)
        {
            if (!IsSafeProperty(prop, false, true)) return false;
            prop.SetValue(target, value, index);
            return true;
        }

        public static bool IsFlaggedDescriptor(string fullTypeName, string methodName)
        {
            if (String.IsNullOrEmpty(fullTypeName) || String.IsNullOrEmpty(methodName)) return false;
            lock (_lock)
            {
                return _flaggedTypeMethods.Contains(fullTypeName + "::" + methodName);
            }
        }

        public static void RegisterUnsafeMethodForTests(MethodBase method)
        {
            if (method == null) return;
            lock (_lock)
            {
                _blockedHandles.Add(method.MethodHandle);
                if (method.IsGenericMethod && !method.IsGenericMethodDefinition && method is MethodInfo)
                {
                    try
                    {
                        var open = ((MethodInfo)method).GetGenericMethodDefinition();
                        if (open != null) _blockedHandles.Add(open.MethodHandle);
                    }
                    catch { }
                }
                if (method.DeclaringType != null && !String.IsNullOrEmpty(method.DeclaringType.FullName))
                    _flaggedTypeMethods.Add(method.DeclaringType.FullName + "::" + method.Name);
                _hasAnyFlagged = true;
            }
        }

        public static void ResetForTests()
        {
            lock (_lock)
            {
                _blockedHandles.Clear();
                _flaggedTypeMethods.Clear();
#if IL2CPP || NET6_0_OR_GREATER
                _pendingByAssembly.Clear();
                _resolvedAssemblies.Clear();
#endif
                _hasAnyFlagged = false;
            }
        }

        public static string DefaultCacheDirectory()
        {
            var local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            if (String.IsNullOrEmpty(local)) return null;
            return Path.Combine(local, "anonGameTools", "cache", "interop");
        }

        public static ScanStats InitializeFromBepInEx(string bepInExRoot, Action<string> infoLog, Action<string> warnLog)
        {
            if (String.IsNullOrEmpty(bepInExRoot)) return new ScanStats();
            string interopDir = Path.Combine(bepInExRoot, "interop");
            return ScanInteropDirectory(interopDir, DefaultCacheDirectory(), infoLog, warnLog);
        }

#if !(IL2CPP || NET6_0_OR_GREATER)
        public static ScanStats ScanInteropDirectory(string interopDir, string cacheDirOverride, Action<string> infoLog, Action<string> warnLog)
        {
            return new ScanStats();
        }
#else
        private static void ResolveAssemblyLocked(Assembly asm, string asmSimpleName)
        {
            List<UnsafeInteropIlScanner.FlaggedEntry> entries;
            if (!_pendingByAssembly.TryGetValue(asmSimpleName, out entries)) return;
            _pendingByAssembly.Remove(asmSimpleName);
            _resolvedAssemblies.Add(asmSimpleName);
            ResolveEntriesAgainstAssemblyLocked(asm, entries);
        }

        private static void ResolveAllLoadedAssembliesLocked(List<UnsafeInteropIlScanner.FlaggedEntry> allEntries)
        {
            if (allEntries == null || allEntries.Count == 0) return;
            Assembly[] loaded;
            try { loaded = AppDomain.CurrentDomain.GetAssemblies(); }
            catch { return; }

            var byName = new Dictionary<string, Assembly>(StringComparer.OrdinalIgnoreCase);
            for (int i = 0; i < loaded.Length; ++i)
            {
                try
                {
                    var n = loaded[i].GetName().Name;
                    if (!String.IsNullOrEmpty(n) && !byName.ContainsKey(n)) byName[n] = loaded[i];
                }
                catch { }
            }

            var grouped = new Dictionary<string, List<UnsafeInteropIlScanner.FlaggedEntry>>(StringComparer.OrdinalIgnoreCase);
            for (int i = 0; i < allEntries.Count; ++i)
            {
                var e = allEntries[i];
                List<UnsafeInteropIlScanner.FlaggedEntry> list;
                if (!grouped.TryGetValue(e.AssemblySimpleName, out list))
                {
                    list = new List<UnsafeInteropIlScanner.FlaggedEntry>();
                    grouped[e.AssemblySimpleName] = list;
                }
                list.Add(e);
            }

            foreach (var kv in grouped)
            {
                Assembly targetAsm;
                if (byName.TryGetValue(kv.Key, out targetAsm))
                {
                    ResolveEntriesAgainstAssemblyLocked(targetAsm, kv.Value);
                    _resolvedAssemblies.Add(kv.Key);
                }
                else
                {
                    var remaining = new List<UnsafeInteropIlScanner.FlaggedEntry>();
                    for (int i = 0; i < kv.Value.Count; ++i)
                    {
                        var e = kv.Value[i];
                        bool matched = false;
                        for (int a = 0; a < loaded.Length; ++a)
                        {
                            if (TryResolveSingleEntryLocked(loaded[a], e))
                            {
                                matched = true;
                                break;
                            }
                        }
                        if (!matched) remaining.Add(e);
                    }
                    if (remaining.Count > 0)
                        _pendingByAssembly[kv.Key] = remaining;
                }
            }
        }

        private static void ResolveEntriesAgainstAssemblyLocked(Assembly asm, List<UnsafeInteropIlScanner.FlaggedEntry> entries)
        {
            if (asm == null || entries == null) return;
            for (int i = 0; i < entries.Count; ++i)
                TryResolveSingleEntryLocked(asm, entries[i]);
        }

        private static bool TryResolveSingleEntryLocked(Assembly asm, UnsafeInteropIlScanner.FlaggedEntry e)
        {
            Type type = null;
            try { type = asm.GetType(e.FullTypeName, false); }
            catch { return false; }
            if (type == null) return false;

            const BindingFlags flags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.Static | BindingFlags.DeclaredOnly;
            bool exactFound = false;

            if (String.Equals(e.MethodName, ".ctor", StringComparison.Ordinal)
                || String.Equals(e.MethodName, ".cctor", StringComparison.Ordinal))
            {
                ConstructorInfo[] ctors;
                try { ctors = type.GetConstructors(flags); }
                catch { return false; }
                for (int i = 0; i < ctors.Length; ++i)
                {
                    var c = ctors[i];
                    if (!String.Equals(c.Name, e.MethodName, StringComparison.Ordinal)) continue;
                    ParameterInfo[] ps;
                    try { ps = c.GetParameters(); }
                    catch { continue; }
                    if (ps.Length != e.ParamCount) continue;
                    if (String.Equals(UnsafeInteropIlScanner.FormatReflectionParams(ps), e.ParamSig, StringComparison.Ordinal))
                    {
                        _blockedHandles.Add(c.MethodHandle);
                        exactFound = true;
                    }
                }
                return exactFound;
            }

            MethodInfo[] methods;
            try { methods = type.GetMethods(flags); }
            catch { return false; }

            for (int i = 0; i < methods.Length; ++i)
            {
                var m = methods[i];
                if (!String.Equals(m.Name, e.MethodName, StringComparison.Ordinal)) continue;
                ParameterInfo[] ps;
                try { ps = m.GetParameters(); }
                catch { continue; }
                if (ps.Length != e.ParamCount) continue;
                if (String.Equals(UnsafeInteropIlScanner.FormatReflectionParams(ps), e.ParamSig, StringComparison.Ordinal))
                {
                    _blockedHandles.Add(m.MethodHandle);
                    exactFound = true;
                }
            }
            return exactFound;
        }

        public static ScanStats ScanInteropDirectory(string interopDir, string cacheDirOverride, Action<string> infoLog, Action<string> warnLog)
        {
            var stats = new ScanStats();
            if (String.IsNullOrEmpty(interopDir) || !Directory.Exists(interopDir))
                return stats;

            string[] dlls;
            try { dlls = Directory.GetFiles(interopDir, "Unity*.dll", SearchOption.TopDirectoryOnly); }
            catch (Exception ex)
            {
                ++stats.Errors;
                if (warnLog != null) warnLog("[interop-guard] failed listing " + interopDir + ": " + ex.Message);
                return stats;
            }

            Array.Sort(dlls, StringComparer.OrdinalIgnoreCase);
            string cacheDir = String.IsNullOrEmpty(cacheDirOverride) ? DefaultCacheDirectory() : cacheDirOverride;
            var allFlagged = new List<UnsafeInteropIlScanner.FlaggedEntry>();

            for (int i = 0; i < dlls.Length; ++i)
            {
                string dllPath = dlls[i];
                string asmSimpleName = Path.GetFileNameWithoutExtension(dllPath);
                try
                {
                    string sha256 = ComputeSha256Hex(dllPath);
                    List<UnsafeInteropIlScanner.FlaggedEntry> entries;
                    if (!String.IsNullOrEmpty(cacheDir) && TryReadCache(cacheDir, sha256, asmSimpleName, out entries))
                    {
                        ++stats.CacheHits;
                    }
                    else
                    {
                        entries = UnsafeInteropIlScanner.ScanAssemblyFile(dllPath, asmSimpleName);
                        ++stats.CacheMisses;
                        if (!String.IsNullOrEmpty(cacheDir))
                            TryWriteCacheAtomic(cacheDir, sha256, asmSimpleName, entries, warnLog);
                    }
                    ++stats.AssembliesScanned;
                    for (int j = 0; j < entries.Count; ++j)
                    {
                        allFlagged.Add(entries[j]);
                        ++stats.FlaggedCount;
                        if (String.Equals(entries[j].Reason, "ldstr-il2cpp-obj", StringComparison.Ordinal))
                            ++stats.LdstrToObjectCount;
                        else
                            ++stats.UnstripStubCount;
                    }
                }
                catch (Exception ex)
                {
                    ++stats.Errors;
                    if (warnLog != null) warnLog("[interop-guard] scan failed for " + Path.GetFileName(dllPath) + ": " + ex.Message);
                }
            }

            if (allFlagged.Count > 0)
            {
                lock (_lock)
                {
                    for (int i = 0; i < allFlagged.Count; ++i)
                    {
                        var e = allFlagged[i];
                        _flaggedTypeMethods.Add(e.FullTypeName + "::" + e.MethodName);
                    }
                    ResolveAllLoadedAssembliesLocked(allFlagged);
                    _hasAnyFlagged = true;
                }
            }

            if (infoLog != null)
            {
                infoLog("[interop-guard] scanned " + stats.AssembliesScanned + " Unity*.dll (hits=" + stats.CacheHits
                    + " misses=" + stats.CacheMisses + " flagged=" + stats.FlaggedCount
                    + " ldstr=" + stats.LdstrToObjectCount + " unstrip=" + stats.UnstripStubCount
                    + " errors=" + stats.Errors + ")");
            }
            return stats;
        }

        private static string ComputeSha256Hex(string filePath)
        {
            using (var fs = new FileStream(filePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            using (var sha = SHA256.Create())
            {
                byte[] hash = sha.ComputeHash(fs);
                var sb = new StringBuilder(hash.Length * 2);
                for (int i = 0; i < hash.Length; ++i) sb.Append(hash[i].ToString("x2"));
                return sb.ToString();
            }
        }

        private static string CacheFilePath(string cacheDir, string sha256)
        {
            return Path.Combine(cacheDir, sha256 + "_v" + DetectorVersion + ".txt");
        }

        private static bool TryReadCache(string cacheDir, string sha256, string asmSimpleName, out List<UnsafeInteropIlScanner.FlaggedEntry> entries)
        {
            entries = null;
            try
            {
                string path = CacheFilePath(cacheDir, sha256);
                if (!File.Exists(path)) return false;
                string[] lines = File.ReadAllLines(path, Encoding.UTF8);
                if (lines.Length == 0 || !lines[0].StartsWith("# v=" + DetectorVersion + " sha256=" + sha256, StringComparison.Ordinal))
                    return false;
                var list = new List<UnsafeInteropIlScanner.FlaggedEntry>(Math.Max(0, lines.Length - 1));
                for (int i = 1; i < lines.Length; ++i)
                {
                    if (String.IsNullOrEmpty(lines[i])) continue;
                    string[] parts = lines[i].Split('\t');
                    if (parts.Length < 4) continue;
                    int pCount = String.IsNullOrEmpty(parts[2]) ? 0 : UnsafeInteropIlScanner.CountTopLevelParams(parts[2]);
                    list.Add(new UnsafeInteropIlScanner.FlaggedEntry
                    {
                        AssemblySimpleName = asmSimpleName,
                        FullTypeName = parts[0],
                        MethodName = parts[1],
                        ParamSig = parts[2],
                        ParamCount = pCount,
                        Reason = parts[3]
                    });
                }
                entries = list;
                return true;
            }
            catch { return false; }
        }

        private static void TryWriteCacheAtomic(string cacheDir, string sha256, string asmSimpleName, List<UnsafeInteropIlScanner.FlaggedEntry> entries, Action<string> warnLog)
        {
            string tmp = null;
            try
            {
                Directory.CreateDirectory(cacheDir);
                string dst = CacheFilePath(cacheDir, sha256);
                tmp = dst + "." + Guid.NewGuid().ToString("N") + ".tmp";
                var sb = new StringBuilder();
                sb.Append("# v=").Append(DetectorVersion).Append(" sha256=").Append(sha256).Append(" asm=").Append(asmSimpleName).Append('\n');
                for (int i = 0; i < entries.Count; ++i)
                {
                    var e = entries[i];
                    sb.Append(e.FullTypeName).Append('\t').Append(e.MethodName).Append('\t').Append(e.ParamSig).Append('\t').Append(e.Reason).Append('\n');
                }
                File.WriteAllText(tmp, sb.ToString(), new UTF8Encoding(false));
                File.Move(tmp, dst, true);
                tmp = null;
            }
            catch (Exception ex)
            {
                if (tmp != null)
                {
                    try { if (File.Exists(tmp)) File.Delete(tmp); } catch { }
                }
                if (warnLog != null) warnLog("[interop-guard] cache write failed: " + ex.Message);
            }
        }
#endif
    }
}
