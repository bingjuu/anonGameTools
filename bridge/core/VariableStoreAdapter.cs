using System;
using System.Collections.Generic;
using System.Reflection;

namespace UnityTools
{
    public sealed class VariableStoreEntry
    {
        public object Owner;
        public string OwnerTypeName;
        public string OwnerDisplayName;
        public string StoreName;
        public string VariableName;
        public string MapFieldName;
        public string RawValue;
        public bool IsGlobal;
        public bool Writable;
    }

    public interface IVariableStoreAdapter
    {
        string StoreName { get; }
        bool IsAvailable(Func<IEnumerable<Assembly>> assemblyProvider);
        void DiscoverEntries(
            Func<IEnumerable<Assembly>> assemblyProvider,
            List<VariableStoreEntry> output,
            ScanDiagnostics diagnostics,
            Func<bool> checkDeadline);
        bool TryWrite(object root, string mapFieldName, string key, object value);
    }

    // Single registry for pluggable engine variable-store adapters (zero UnityEngine.* compile-time refs).
    public static class VariableStoreRegistry
    {
        private static readonly object Gate = new object();
        private static IVariableStoreAdapter[] Adapters = CreateDefaultAdapters();

        private static IVariableStoreAdapter[] CreateDefaultAdapters()
        {
            return new IVariableStoreAdapter[] { new NaninovelVariableStoreAdapter() };
        }

        private static IVariableStoreAdapter[] Snapshot()
        {
            lock (Gate) return Adapters;
        }

        public static void SetAdaptersForTests(IEnumerable<IVariableStoreAdapter> adapters)
        {
            var list = new List<IVariableStoreAdapter>();
            if (adapters != null)
            {
                foreach (var a in adapters)
                    if (a != null) list.Add(a);
            }
            lock (Gate) Adapters = list.ToArray();
        }

        public static void ResetForTests()
        {
            NaninovelVariableStoreAdapter.ResetCachesForTests();
            lock (Gate) Adapters = CreateDefaultAdapters();
        }

        public static List<string> DetectAvailableStores(Func<IEnumerable<Assembly>> assemblyProvider = null)
        {
            var provider = assemblyProvider ?? DefaultAssemblies;
            var available = new List<string>();
            var list = Snapshot();
            for (int i = 0; i < list.Length; ++i)
            {
                var adapter = list[i];
                if (adapter == null) continue;
                var okRes = SafeRuntimeReader.TryCheckBool(() => adapter.IsAvailable(provider), null, "root", adapter.StoreName);
                if (okRes.Ok && okRes.Value && !String.IsNullOrEmpty(adapter.StoreName))
                    available.Add(adapter.StoreName);
            }
            return available;
        }

        public static void DiscoverAll(
            Func<IEnumerable<Assembly>> assemblyProvider,
            List<VariableStoreEntry> output,
            ScanDiagnostics diagnostics,
            Func<bool> checkDeadline)
        {
            if (output == null) return;
            var provider = assemblyProvider ?? DefaultAssemblies;
            var list = Snapshot();
            for (int i = 0; i < list.Length; ++i)
            {
                if (checkDeadline != null && checkDeadline()) return;
                var adapter = list[i];
                if (adapter == null) continue;
                try
                {
                    adapter.DiscoverEntries(provider, output, diagnostics, checkDeadline);
                }
                catch (Exception error)
                {
                    if (diagnostics != null)
                        diagnostics.RecordRootFault(error, "VariableStore:" + (adapter.StoreName ?? "unknown"));
                }
            }
        }

        public static bool TryWrite(object root, string mapFieldName, string key, object value)
        {
            if (root == null || String.IsNullOrEmpty(mapFieldName) || String.IsNullOrEmpty(key))
                return false;
            var list = Snapshot();
            for (int i = 0; i < list.Length; ++i)
            {
                var adapter = list[i];
                if (adapter == null) continue;
                if (adapter.TryWrite(root, mapFieldName, key, value))
                    return true;
            }
            return false;
        }

        private static IEnumerable<Assembly> DefaultAssemblies()
        {
            return AppDomain.CurrentDomain.GetAssemblies();
        }
    }
}
