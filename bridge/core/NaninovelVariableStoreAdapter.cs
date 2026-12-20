using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;

namespace UnityTools
{
    // Reflection-based adapter for Naninovel's CustomVariableManager (zero UnityEngine.* / Naninovel compile-time refs).
    // Verified against Elringus.Naninovel.Runtime.dll IL:
    //   Naninovel.Engine.Initialized (static bool)
    //   Naninovel.Engine.GetService(Type) / static services list fallback
    //   Naninovel.ICustomVariableManager.GetAllVariables() / SetVariableValue(string, string)
    //   Naninovel.CustomVariableManager.globalVariableMap / localVariableMap
    public sealed class NaninovelVariableStoreAdapter : IVariableStoreAdapter
    {
        private const string EngineTypeName = "Naninovel.Engine";
        private const string ManagerInterfaceName = "Naninovel.ICustomVariableManager";
        private const string ManagerClassName = "Naninovel.CustomVariableManager";
        private const string GlobalMapField = "globalVariableMap";
        private const string LocalMapField = "localVariableMap";
        private const int SafeMaxScanItems = 65536;

        private sealed class EngineBinding
        {
            public bool Found;
            public Type EngineType;
            public Type ManagerInterfaceType;
            public PropertyInfo InitializedProp;
            public FieldInfo InitializedField;
            public MethodInfo GetServiceByType;
            public FieldInfo ServicesField;
            public PropertyInfo ServicesProp;
        }

        private sealed class ManagerBinding
        {
            public bool IsNaninovelManager;
            public MethodInfo GetAllVariables;
            public MethodInfo SetVariableValue;
            public MemberInfo GlobalMapMember;
            public MemberInfo LocalMapMember;
        }

        private sealed class VariableItemBinding
        {
            public MemberInfo NameMember;
            public MemberInfo ValueMember;
            public MemberInfo GlobalMember;
            public MemberInfo ScopeMember;
        }

        private sealed class MapEntryBinding
        {
            public MemberInfo KeyMember;
            public MemberInfo ValueMember;
        }

        private static readonly object CacheGate = new object();
        private static readonly Dictionary<Assembly, EngineBinding> EngineCache = new Dictionary<Assembly, EngineBinding>();
        private static readonly Dictionary<Type, ManagerBinding> ManagerCache = new Dictionary<Type, ManagerBinding>();
        private static readonly Dictionary<Type, VariableItemBinding> ItemCache = new Dictionary<Type, VariableItemBinding>();
        private static readonly Dictionary<Type, MapEntryBinding> MapEntryCache = new Dictionary<Type, MapEntryBinding>();

        public string StoreName { get { return "naninovel"; } }

        internal static void ResetCachesForTests()
        {
            lock (CacheGate)
            {
                EngineCache.Clear();
                ManagerCache.Clear();
                ItemCache.Clear();
                MapEntryCache.Clear();
            }
        }

        public bool IsAvailable(Func<IEnumerable<Assembly>> assemblyProvider)
        {
            return ResolveManager(assemblyProvider, null) != null;
        }

        public void DiscoverEntries(
            Func<IEnumerable<Assembly>> assemblyProvider,
            List<VariableStoreEntry> output,
            ScanDiagnostics diagnostics,
            Func<bool> checkDeadline)
        {
            if (output == null) return;
            if (checkDeadline != null && checkDeadline()) return;

            var manager = ResolveManager(assemblyProvider, diagnostics);
            if (manager == null) return;

            var managerType = manager.GetType();
            var binding = GetOrBuildManagerBinding(managerType, diagnostics);
            var ownerTypeName = managerType.FullName ?? managerType.Name ?? ManagerClassName;
            var ownerDisplayName = managerType.Name ?? "CustomVariableManager";
            bool defaultWritable = binding.SetVariableValue != null;

            bool enumeratedViaApi = false;
            if (binding.GetAllVariables != null)
            {
                var allRes = SafeRuntimeReader.TryRead(
                    () => binding.GetAllVariables.Invoke(manager, null),
                    diagnostics, "root", "Naninovel.GetAllVariables");
                if (allRes.Ok && allRes.Value != null)
                {
                    enumeratedViaApi = true;
                    CollectFromEnumerable(allRes.Value, manager, ownerTypeName, ownerDisplayName, defaultWritable, output, diagnostics, checkDeadline);
                }
            }

            if (!enumeratedViaApi)
            {
                CollectFromMapMember(manager, binding.GlobalMapMember, GlobalMapField, true, ownerTypeName, ownerDisplayName, defaultWritable, output, diagnostics, checkDeadline);
                if (checkDeadline != null && checkDeadline()) return;
                CollectFromMapMember(manager, binding.LocalMapMember, LocalMapField, false, ownerTypeName, ownerDisplayName, defaultWritable, output, diagnostics, checkDeadline);
            }
        }

        public bool TryWrite(object root, string mapFieldName, string key, object value)
        {
            if (root == null || value == null || String.IsNullOrEmpty(key)) return false;
            bool isGlobalField = StringComparer.Ordinal.Equals(mapFieldName, GlobalMapField);
            if (!isGlobalField && !StringComparer.Ordinal.Equals(mapFieldName, LocalMapField))
                return false;

            // Naninovel's SetVariableValue routes solely by G_ prefix; if the caller explicitly targets
            // the opposite map (e.g. a G_-prefixed key stored in localVariableMap), fall back to direct map mutation.
            bool keyIsGlobalByPrefix = key.StartsWith("G_", StringComparison.OrdinalIgnoreCase);
            if (isGlobalField != keyIsGlobalByPrefix)
                return false;

            var binding = GetOrBuildManagerBinding(root.GetType(), null);
            if (!binding.IsNaninovelManager || binding.SetVariableValue == null)
                return false;

            var text = value as string ?? Convert.ToString(value, CultureInfo.InvariantCulture) ?? "";
            binding.SetVariableValue.Invoke(root, new object[] { key, text });
            return true;
        }

        private static object ResolveManager(Func<IEnumerable<Assembly>> assemblyProvider, ScanDiagnostics diagnostics)
        {
            EngineBinding engineBinding = null;
            Type interfaceType = null;

            foreach (var asm in SafeRuntimeReader.SafeEnumerate(assemblyProvider, diagnostics, "root"))
            {
                if (asm == null) continue;
                var candidate = GetOrBuildEngineBinding(asm, diagnostics);
                if (candidate.Found && engineBinding == null)
                    engineBinding = candidate;
                if (interfaceType == null && candidate.ManagerInterfaceType != null)
                    interfaceType = candidate.ManagerInterfaceType;
                if (engineBinding != null && interfaceType != null)
                    break;
            }

            if (engineBinding == null || !engineBinding.Found) return null;
            if (interfaceType == null) interfaceType = engineBinding.ManagerInterfaceType;

            var initRes = SafeRuntimeReader.TryCheckBool(() => ReadEngineInitialized(engineBinding), diagnostics, "root", "Naninovel.Engine.Initialized");
            if (!initRes.Ok || !initRes.Value) return null;

            if (engineBinding.GetServiceByType != null && interfaceType != null)
            {
                var svcRes = SafeRuntimeReader.TryRead(
                    () => engineBinding.GetServiceByType.Invoke(null, new object[] { interfaceType }),
                    diagnostics, "root", "Naninovel.Engine.GetService");
                if (svcRes.Ok && svcRes.Value != null)
                    return svcRes.Value;
            }

            var servicesRes = SafeRuntimeReader.TryRead(() => ReadEngineServices(engineBinding), diagnostics, "root", "Naninovel.Engine.services");
            if (!servicesRes.Ok || servicesRes.Value == null) return null;

            int steps = 0;
            foreach (var svc in StatDecoder.EnumerateDynamic(servicesRes.Value, diagnostics))
            {
                if (++steps > 512) break;
                if (svc == null) continue;
                if (interfaceType != null)
                {
                    var assignRes = SafeRuntimeReader.TryIsAssignableFrom(interfaceType, svc.GetType(), diagnostics);
                    if (assignRes.Ok && assignRes.Value) return svc;
                }
                if (IsNaninovelManagerType(svc.GetType()))
                    return svc;
            }

            return null;
        }

        private static bool ReadEngineInitialized(EngineBinding binding)
        {
            if (binding.InitializedProp != null)
            {
                var val = binding.InitializedProp.GetValue(null, null);
                return val is bool && (bool)val;
            }
            if (binding.InitializedField != null)
            {
                var val = binding.InitializedField.GetValue(null);
                return val is bool && (bool)val;
            }
            return false;
        }

        private static object ReadEngineServices(EngineBinding binding)
        {
            if (binding.ServicesField != null) return binding.ServicesField.GetValue(null);
            if (binding.ServicesProp != null) return binding.ServicesProp.GetValue(null, null);
            return null;
        }

        private static EngineBinding GetOrBuildEngineBinding(Assembly asm, ScanDiagnostics diagnostics)
        {
            lock (CacheGate)
            {
                EngineBinding cached;
                if (EngineCache.TryGetValue(asm, out cached)) return cached;
            }

            var binding = new EngineBinding();
            var engineRes = SafeRuntimeReader.TryRead(() => asm.GetType(EngineTypeName, false), diagnostics, "type", EngineTypeName);
            var ifaceRes = SafeRuntimeReader.TryRead(() => asm.GetType(ManagerInterfaceName, false), diagnostics, "type", ManagerInterfaceName);
            binding.ManagerInterfaceType = ifaceRes.Ok ? ifaceRes.Value : null;

            var engineType = engineRes.Ok ? engineRes.Value : null;
            if (engineType != null)
            {
                const BindingFlags staticFlags = BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
                binding.Found = true;
                binding.EngineType = engineType;
                binding.InitializedProp = SafeGetProperty(engineType, "Initialized", staticFlags, diagnostics);
                binding.InitializedField = SafeGetField(engineType, "initialized", staticFlags, diagnostics)
                    ?? SafeGetField(engineType, "Initialized", staticFlags, diagnostics);
                binding.GetServiceByType = FindStaticGetService(engineType, diagnostics);
                binding.ServicesField = SafeGetField(engineType, "services", staticFlags, diagnostics)
                    ?? SafeGetField(engineType, "Services", staticFlags, diagnostics);
                binding.ServicesProp = SafeGetProperty(engineType, "Services", staticFlags, diagnostics);
            }

            lock (CacheGate)
            {
                if (EngineCache.Count >= 512) EngineCache.Clear();
                EngineCache[asm] = binding;
            }
            return binding;
        }

        private static MethodInfo FindStaticGetService(Type engineType, ScanDiagnostics diagnostics)
        {
            var methodsRes = SafeRuntimeReader.TryRead(
                () => engineType.GetMethods(BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic),
                diagnostics, "type", engineType.Name);
            if (!methodsRes.Ok || methodsRes.Value == null) return null;
            for (int i = 0; i < methodsRes.Value.Length; ++i)
            {
                var m = methodsRes.Value[i];
                if (m == null || m.Name != "GetService" || m.IsGenericMethodDefinition || m.ContainsGenericParameters) continue;
                ParameterInfo[] pars;
                try { pars = m.GetParameters(); }
                catch { continue; }
                if (pars != null && pars.Length == 1 && pars[0].ParameterType == typeof(Type))
                    return m;
            }
            return null;
        }

        private static ManagerBinding GetOrBuildManagerBinding(Type managerType, ScanDiagnostics diagnostics)
        {
            lock (CacheGate)
            {
                ManagerBinding cached;
                if (ManagerCache.TryGetValue(managerType, out cached)) return cached;
            }

            var binding = new ManagerBinding
            {
                IsNaninovelManager = IsNaninovelManagerType(managerType),
                GetAllVariables = FindInstanceMethod(managerType, "GetAllVariables", Type.EmptyTypes, diagnostics),
                SetVariableValue = FindInstanceMethod(managerType, "SetVariableValue", new[] { typeof(string), typeof(string) }, diagnostics),
                GlobalMapMember = FindHierarchyMember(managerType, GlobalMapField, diagnostics),
                LocalMapMember = FindHierarchyMember(managerType, LocalMapField, diagnostics)
            };

            lock (CacheGate)
            {
                if (ManagerCache.Count >= 256) ManagerCache.Clear();
                ManagerCache[managerType] = binding;
            }
            return binding;
        }

        private static bool IsNaninovelManagerType(Type type)
        {
            if (type == null) return false;
            try
            {
                for (var cur = type; cur != null; cur = cur.BaseType)
                {
                    var full = cur.FullName ?? "";
                    if (full == ManagerClassName || full == ManagerInterfaceName)
                        return true;
                }
                var ifaces = type.GetInterfaces();
                for (int i = 0; i < ifaces.Length; ++i)
                {
                    if ((ifaces[i].FullName ?? "") == ManagerInterfaceName)
                        return true;
                }
            }
            catch { }
            return false;
        }

        private static MethodInfo FindInstanceMethod(Type type, string name, Type[] paramTypes, ScanDiagnostics diagnostics)
        {
            const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
            for (var cur = type; cur != null; )
            {
                var found = MatchMethodOnType(cur, name, paramTypes, flags, diagnostics);
                if (found != null) return found;
                var baseRes = SafeRuntimeReader.TryGetBaseType(cur, diagnostics);
                if (!baseRes.Ok) break;
                cur = baseRes.Value;
            }
            var ifacesRes = SafeRuntimeReader.TryRead(() => type.GetInterfaces(), diagnostics, "type", type.Name);
            if (ifacesRes.Ok && ifacesRes.Value != null)
            {
                for (int i = 0; i < ifacesRes.Value.Length; ++i)
                {
                    var found = MatchMethodOnType(ifacesRes.Value[i], name, paramTypes, BindingFlags.Instance | BindingFlags.Public, diagnostics);
                    if (found != null) return found;
                }
            }
            return null;
        }

        private static MethodInfo MatchMethodOnType(Type type, string name, Type[] paramTypes, BindingFlags flags, ScanDiagnostics diagnostics)
        {
            var methodsRes = SafeRuntimeReader.TryRead(() => type.GetMethods(flags), diagnostics, "type", type.Name);
            if (!methodsRes.Ok || methodsRes.Value == null) return null;
            for (int i = 0; i < methodsRes.Value.Length; ++i)
            {
                var m = methodsRes.Value[i];
                if (m == null || m.Name != name || m.ContainsGenericParameters) continue;
                ParameterInfo[] pars;
                try { pars = m.GetParameters(); }
                catch { continue; }
                if (pars == null || pars.Length != paramTypes.Length) continue;
                bool match = true;
                for (int p = 0; p < pars.Length; ++p)
                {
                    if (pars[p].ParameterType != paramTypes[p]) { match = false; break; }
                }
                if (match) return m;
            }
            return null;
        }

        private static MemberInfo FindHierarchyMember(Type type, string name, ScanDiagnostics diagnostics)
        {
            const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
            for (var cur = type; cur != null; )
            {
                var field = SafeGetField(cur, name, flags, diagnostics);
                if (field != null) return field;
                var prop = SafeGetProperty(cur, name, flags, diagnostics);
                if (prop != null)
                {
                    var idxLen = SafeRuntimeReader.TryGetIndexParametersLength(prop, diagnostics);
                    if (idxLen.Ok && idxLen.Value == 0) return prop;
                }
                var baseRes = SafeRuntimeReader.TryGetBaseType(cur, diagnostics);
                if (!baseRes.Ok) break;
                cur = baseRes.Value;
            }
            return null;
        }

        private static FieldInfo SafeGetField(Type type, string name, BindingFlags flags, ScanDiagnostics diagnostics)
        {
            var res = SafeRuntimeReader.TryRead(() => type.GetField(name, flags), diagnostics, "type", type.Name + "." + name);
            return res.Ok ? res.Value : null;
        }

        private static PropertyInfo SafeGetProperty(Type type, string name, BindingFlags flags, ScanDiagnostics diagnostics)
        {
            var res = SafeRuntimeReader.TryRead(() => type.GetProperty(name, flags), diagnostics, "type", type.Name + "." + name);
            return res.Ok ? res.Value : null;
        }

        private void CollectFromEnumerable(
            object sequence,
            object manager,
            string ownerTypeName,
            string ownerDisplayName,
            bool writable,
            List<VariableStoreEntry> output,
            ScanDiagnostics diagnostics,
            Func<bool> checkDeadline)
        {
            int count = 0;
            foreach (var item in StatDecoder.EnumerateDynamic(sequence, diagnostics))
            {
                if (count >= SafeMaxScanItems) break;
                if ((count & 15) == 0 && checkDeadline != null && checkDeadline()) break;
                ++count;
                if (item == null) continue;

                var itemBinding = GetOrBuildItemBinding(item.GetType(), diagnostics);
                var nameObj = ReadMemberQuiet(itemBinding.NameMember, item, diagnostics);
                var name = nameObj as string ?? (nameObj == null ? null : Convert.ToString(nameObj, CultureInfo.InvariantCulture));
                if (String.IsNullOrEmpty(name)) continue;

                var valObj = ReadMemberQuiet(itemBinding.ValueMember, item, diagnostics);
                var rawVal = valObj == null ? "" : (valObj as string ?? Convert.ToString(valObj, CultureInfo.InvariantCulture) ?? "");

                bool isGlobal = ResolveIsGlobal(item, itemBinding, name, diagnostics);
                output.Add(new VariableStoreEntry
                {
                    Owner = manager,
                    OwnerTypeName = ownerTypeName,
                    OwnerDisplayName = ownerDisplayName,
                    StoreName = StoreName,
                    VariableName = name,
                    MapFieldName = isGlobal ? GlobalMapField : LocalMapField,
                    RawValue = rawVal,
                    IsGlobal = isGlobal,
                    Writable = writable
                });
            }
        }

        private void CollectFromMapMember(
            object manager,
            MemberInfo mapMember,
            string mapFieldName,
            bool isGlobal,
            string ownerTypeName,
            string ownerDisplayName,
            bool writableByApi,
            List<VariableStoreEntry> output,
            ScanDiagnostics diagnostics,
            Func<bool> checkDeadline)
        {
            if (mapMember == null) return;
            var mapObj = ReadMemberQuiet(mapMember, manager, diagnostics);
            if (mapObj == null) return;

            var resolvedMapField = isGlobal ? GlobalMapField : LocalMapField;
            var dict = mapObj as IDictionary;
            if (dict != null)
            {
                var roRes = SafeRuntimeReader.TryCheckBool(() => dict.IsReadOnly, diagnostics, "entry", mapFieldName + ".IsReadOnly");
                bool writable = writableByApi || (roRes.Ok && !roRes.Value);

                IDictionaryEnumerator enumerator;
                try { enumerator = dict.GetEnumerator(); }
                catch (Exception error)
                {
                    if (diagnostics != null) diagnostics.RecordEntryFault(error, mapFieldName + ".GetEnumerator");
                    return;
                }
                if (enumerator == null) return;

                try
                {
                    int count = 0;
                    while (count < SafeMaxScanItems)
                    {
                        if ((count & 15) == 0 && checkDeadline != null && checkDeadline()) break;
                        bool moved;
                        try { moved = enumerator.MoveNext(); }
                        catch (Exception error)
                        {
                            if (diagnostics != null) diagnostics.RecordEntryFault(error, mapFieldName + ".MoveNext");
                            break;
                        }
                        if (!moved) break;
                        ++count;

                        object keyObj;
                        object valObj;
                        try
                        {
                            var entry = enumerator.Entry;
                            keyObj = entry.Key;
                            valObj = entry.Value;
                        }
                        catch (Exception error)
                        {
                            if (diagnostics != null) diagnostics.RecordEntryFault(error, mapFieldName + ".Entry");
                            continue;
                        }
                        AppendMapEntry(manager, ownerTypeName, ownerDisplayName, resolvedMapField, isGlobal, writable, keyObj, valObj, output);
                    }
                }
                finally
                {
                    var disposable = enumerator as IDisposable;
                    if (disposable != null) { try { disposable.Dispose(); } catch { } }
                }
                return;
            }

            // IL2CPP / duck-typed dictionary fallback (e.g. Il2CppSystem.Collections.Generic.Dictionary<string, string>)
            bool dynWritable = writableByApi;
            if (!dynWritable)
            {
                var indexer = StatDecoder.FindIndexer(mapObj.GetType(), diagnostics);
                var writeRes = SafeRuntimeReader.TryIsMemberWritable(indexer, diagnostics);
                dynWritable = writeRes.Ok && writeRes.Value;
            }

            int dynCount = 0;
            foreach (var item in StatDecoder.EnumerateDynamic(mapObj, diagnostics))
            {
                if (dynCount >= SafeMaxScanItems) break;
                if ((dynCount & 15) == 0 && checkDeadline != null && checkDeadline()) break;
                ++dynCount;
                if (item == null) continue;

                var entryBinding = GetOrBuildMapEntryBinding(item.GetType(), diagnostics);
                if (entryBinding.KeyMember == null) continue;
                var keyObj = ReadMemberQuiet(entryBinding.KeyMember, item, diagnostics);
                var valObj = ReadMemberQuiet(entryBinding.ValueMember, item, diagnostics);
                AppendMapEntry(manager, ownerTypeName, ownerDisplayName, resolvedMapField, isGlobal, dynWritable, keyObj, valObj, output);
            }
        }

        private void AppendMapEntry(
            object manager,
            string ownerTypeName,
            string ownerDisplayName,
            string mapFieldName,
            bool isGlobal,
            bool writable,
            object keyObj,
            object valObj,
            List<VariableStoreEntry> output)
        {
            var name = keyObj as string ?? (keyObj == null ? null : Convert.ToString(keyObj, CultureInfo.InvariantCulture));
            if (String.IsNullOrEmpty(name)) return;
            var rawVal = valObj == null ? "" : (valObj as string ?? Convert.ToString(valObj, CultureInfo.InvariantCulture) ?? "");
            output.Add(new VariableStoreEntry
            {
                Owner = manager,
                OwnerTypeName = ownerTypeName,
                OwnerDisplayName = ownerDisplayName,
                StoreName = StoreName,
                VariableName = name,
                MapFieldName = mapFieldName,
                RawValue = rawVal,
                IsGlobal = isGlobal,
                Writable = writable
            });
        }

        private static MapEntryBinding GetOrBuildMapEntryBinding(Type entryType, ScanDiagnostics diagnostics)
        {
            lock (CacheGate)
            {
                MapEntryBinding cached;
                if (MapEntryCache.TryGetValue(entryType, out cached)) return cached;
            }

            var binding = new MapEntryBinding
            {
                KeyMember = FindHierarchyMember(entryType, "Key", diagnostics) ?? FindHierarchyMember(entryType, "key", diagnostics),
                ValueMember = FindHierarchyMember(entryType, "Value", diagnostics) ?? FindHierarchyMember(entryType, "value", diagnostics)
            };

            lock (CacheGate)
            {
                if (MapEntryCache.Count >= 128) MapEntryCache.Clear();
                MapEntryCache[entryType] = binding;
            }
            return binding;
        }

        private static VariableItemBinding GetOrBuildItemBinding(Type itemType, ScanDiagnostics diagnostics)
        {
            lock (CacheGate)
            {
                VariableItemBinding cached;
                if (ItemCache.TryGetValue(itemType, out cached)) return cached;
            }

            var binding = new VariableItemBinding
            {
                NameMember = FindHierarchyMember(itemType, "Name", diagnostics) ?? FindHierarchyMember(itemType, "name", diagnostics),
                ValueMember = FindHierarchyMember(itemType, "Value", diagnostics) ?? FindHierarchyMember(itemType, "value", diagnostics),
                GlobalMember = FindHierarchyMember(itemType, "Global", diagnostics) ?? FindHierarchyMember(itemType, "global", diagnostics),
                ScopeMember = FindHierarchyMember(itemType, "Scope", diagnostics) ?? FindHierarchyMember(itemType, "scope", diagnostics)
            };

            lock (CacheGate)
            {
                if (ItemCache.Count >= 128) ItemCache.Clear();
                ItemCache[itemType] = binding;
            }
            return binding;
        }

        private static bool ResolveIsGlobal(object item, VariableItemBinding binding, string name, ScanDiagnostics diagnostics)
        {
            if (binding.GlobalMember != null)
            {
                var gObj = ReadMemberQuiet(binding.GlobalMember, item, diagnostics);
                if (gObj is bool) return (bool)gObj;
            }
            if (binding.ScopeMember != null)
            {
                var sObj = ReadMemberQuiet(binding.ScopeMember, item, diagnostics);
                if (sObj != null)
                {
                    var text = Convert.ToString(sObj, CultureInfo.InvariantCulture) ?? "";
                    if (text.Equals("Global", StringComparison.OrdinalIgnoreCase)) return true;
                    if (text.Equals("Local", StringComparison.OrdinalIgnoreCase)) return false;
                }
            }
            return name.StartsWith("G_", StringComparison.OrdinalIgnoreCase);
        }

        private static object ReadMemberQuiet(MemberInfo member, object instance, ScanDiagnostics diagnostics)
        {
            if (member == null || instance == null) return null;
            var res = SafeRuntimeReader.TryRead(() =>
            {
                var field = member as FieldInfo;
                if (field != null) return field.GetValue(instance);
                var prop = member as PropertyInfo;
                return prop != null ? prop.GetValue(instance, null) : null;
            }, diagnostics, "member", member.Name);
            return res.Ok ? res.Value : null;
        }
    }
}
