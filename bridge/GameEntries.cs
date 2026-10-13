using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    public sealed class GameEntries
    {
        private sealed class Provider
        {
            public WeakReference target;
            public MethodInfo method;
            public string objectId;
            public string source;
        }
        private readonly Dictionary<string, Provider> providers = new Dictionary<string, Provider>();
        private readonly Dictionary<string, MethodInfo> consoles = new Dictionary<string, MethodInfo>();
        public Func<object, bool> IsAlive = value => value != null;
        public Func<string, object> ResolveObject;
        public Func<object, object, bool> SameObject = ReferenceEquals;
        public Func<object, string> RegisterObject;
        // 运行时在命令调用期间临时挂 BepInEx 日志监听，返回期间产生的日志行（Ruling 31）
        public Func<Action, string[]> CaptureOutput = run => { run(); return new string[0]; };

        public void Clear() { providers.Clear(); consoles.Clear(); }
        public JSONArray DiscoverProviders(IEnumerable<object> objects)
        {
            foreach (var value in objects) RegisterProvider(value, null);
            return ProviderRows();
        }
        public void RegisterProvider(object value, string objectId)
        {
            if (value == null || !IsAlive(value) || value is Type) return;
            var type = value.GetType();
            MethodInfo method;
            try { method = type.GetMethod("GetCurrentPlayData", BindingFlags.Instance | BindingFlags.Public, null, Type.EmptyTypes, null); }
            catch { return; }
            if (method == null || method.ContainsGenericParameters || !DictionaryType(method.ReturnType)) return;
            foreach (var pair in providers)
                if (SameObject(pair.Value.target.Target, value)) {
                    if (!String.IsNullOrEmpty(objectId)) { pair.Value.target = new WeakReference(value); pair.Value.objectId = objectId; }
                    return;
                }
            var id = Guid.NewGuid().ToString("N");
            var record = new Provider { target = new WeakReference(value), method = method, objectId = objectId, source = type.AssemblyQualifiedName };
            providers[id] = record;
            if (String.IsNullOrEmpty(objectId) && RegisterObject != null)
            {
                var bound = RegisterObject(value);
                if (String.IsNullOrEmpty(record.objectId)) record.objectId = bound;
            }
        }
        private static bool DictionaryType(Type type)
        {
            return typeof(IDictionary).IsAssignableFrom(type) || (type.FullName ?? "").StartsWith("Il2CppSystem.Collections.Generic.Dictionary`", StringComparison.Ordinal);
        }
        public JSONArray ProviderRows()
        {
            var rows = new JSONArray();
            foreach (var pair in providers.ToArray())
            {
                var value = pair.Value.target.Target;
                if (value == null || !IsAlive(value) || !String.IsNullOrEmpty(pair.Value.objectId) && (ResolveObject == null || !SameObject(ResolveObject(pair.Value.objectId), value))) { providers.Remove(pair.Key); continue; }
                rows.Add(new JSONObject { ["providerId"] = pair.Key, ["type"] = pair.Value.source, ["source"] = pair.Value.objectId ?? "loaded-scene-object",
                    ["method"] = "GetCurrentPlayData", ["snapshotOnly"] = true });
            }
            return rows;
        }
        // Ruling 31：IngameDebugConsole 与 Quantum Console 的静态命令入口（各含 Il2CppInterop 加前缀的投影命名空间）
        private static readonly string[][] ConsoleEntries = {
            new[] { "IngameDebugConsole.DebugLogConsole", "ExecuteCommand" },
            new[] { "Il2CppIngameDebugConsole.DebugLogConsole", "ExecuteCommand" },
            new[] { "QFSW.QC.QuantumConsoleProcessor", "InvokeCommand" },
            new[] { "Il2CppQFSW.QC.QuantumConsoleProcessor", "InvokeCommand" } };
        public JSONArray DiscoverConsoles(IEnumerable<Assembly> assemblies)
        {
            foreach (var assembly in assemblies)
                foreach (var entry in ConsoleEntries)
                {
                    var type = assembly.GetType(entry[0], false);
                    if (type == null) continue;
                    var method = type.GetMethod(entry[1], BindingFlags.Public | BindingFlags.Static, null, new[] { typeof(string) }, null);
                    if (method == null || method.ContainsGenericParameters || method.DeclaringType != type) continue;
                    if (consoles.Values.Contains(method)) continue;
                    consoles[Guid.NewGuid().ToString("N")] = method;
                }
            var rows = new JSONArray();
            foreach (var pair in consoles) rows.Add(new JSONObject { ["consoleId"] = pair.Key, ["type"] = pair.Value.DeclaringType.AssemblyQualifiedName,
                ["source"] = pair.Value.DeclaringType.FullName + "." + pair.Value.Name + "(string)", ["resultScope"] = "submitted",
                ["commands"] = Commands(pair.Value.DeclaringType) });
            return rows;
        }
        // 命令表：优先公开的 GetAllCommands()，否则读 DebugLogConsole 的静态 methods 列表；
        // 每项取 command/CommandName 为名，CommandDescription/signature 为说明（Il2Cpp 投影里字段是属性）
        private static JSONArray Commands(Type type)
        {
            var commands = new JSONArray();
            try
            {
                var all = type.GetMethod("GetAllCommands", BindingFlags.Public | BindingFlags.Static, null, Type.EmptyTypes, null);
                foreach (var item in Items(all != null ? all.Invoke(null, null) : Member(type, null, "methods")))
                {
                    var row = new JSONObject { ["name"] = Convert.ToString(Member(item.GetType(), item, "command") ?? Member(item.GetType(), item, "CommandName"), CultureInfo.InvariantCulture) };
                    var description = Convert.ToString(Member(item.GetType(), item, "CommandDescription") ?? Member(item.GetType(), item, "signature"), CultureInfo.InvariantCulture);
                    if (!String.IsNullOrEmpty(description)) row["description"] = description;
                    commands.Add(row);
                }
            }
            catch { }
            return commands;
        }
        private static object Member(Type type, object target, string name)
        {
            const BindingFlags flags = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
            var field = type.GetField(name, flags);
            if (field != null) return field.GetValue(target);
            var property = type.GetProperty(name, flags);
            return property == null ? null : property.GetValue(target, null);
        }
        // 托管集合直接枚举；Il2Cpp 集合走 GetEnumerator/MoveNext/Current
        private static IEnumerable<object> Items(object list)
        {
            if (list == null) yield break;
            var managed = list as IEnumerable;
            if (managed != null) { foreach (var item in managed) yield return item; yield break; }
            var enumerator = list.GetType().GetMethod("GetEnumerator", Type.EmptyTypes).Invoke(list, null);
            var move = enumerator.GetType().GetMethod("MoveNext", Type.EmptyTypes);
            var current = enumerator.GetType().GetProperty("Current");
            while ((bool)move.Invoke(enumerator, null)) yield return current.GetValue(enumerator, null);
        }
        public JSONNode ReadPlayData(JSONNode args)
        {
            var started = false;
            try
            {
                Provider provider;
                var id = args["providerId"].Value;
                if (String.IsNullOrEmpty(id) || !providers.TryGetValue(id, out provider)) return Error("provider-selection-required", false);
                var target = provider.target.Target;
                if (target == null || !IsAlive(target)) return Error("stale-reference", false);
                if (!String.IsNullOrEmpty(provider.objectId) && (ResolveObject == null || !SameObject(ResolveObject(provider.objectId), target))) return Error("stale-reference", false);
                started = true;
                var dictionary = provider.method.Invoke(target, null);
                var rows = new JSONArray();
                var managed = dictionary as IDictionary;
                if (managed != null)
                {
                    foreach (DictionaryEntry entry in managed) rows.Add(Row(entry.Key, entry.Value));
                }
                else if (dictionary != null)
                {
                    var type = dictionary.GetType();
                    var indexer = type.GetProperties().First(p => p.Name == "Item" && p.GetIndexParameters().Length == 1);
                    foreach (var key in Items(type.GetProperty("Keys").GetValue(dictionary, null)))
                        rows.Add(Row(key, indexer.GetValue(dictionary, new[] { key })));
                }
                else return Error("playdata-is-not-dictionary", true);
                return new JSONObject { ["rows"] = rows, ["providerId"] = id, ["snapshotOnly"] = true, ["state"] = "completed" };
            }
            catch (Exception error) { return Error((error.InnerException ?? error).Message, started); }
        }
        private static JSONNode Row(object key, object value)
        {
            var type = value == null ? null : value.GetType();
            var text = type == null ? "" : type.IsPrimitive || type.IsEnum || value is string || value is decimal
                ? Convert.ToString(value, CultureInfo.InvariantCulture) : type.FullName;
            return new JSONObject { ["key"] = Convert.ToString(key, CultureInfo.InvariantCulture), ["value"] = text,
                ["type"] = type == null ? "null" : type.AssemblyQualifiedName };
        }
        public JSONNode SendCommand(JSONNode args)
        {
            MethodInfo method;
            if (String.IsNullOrEmpty(args["consoleId"].Value) || !consoles.TryGetValue(args["consoleId"].Value, out method)) return Error("identified-console-required", false);
            if (!args["cmd"].IsString) return Error("command-text-required", false);
            try
            {
                // 命令抛异常时在捕获内接住，保留抛出前已捕获的日志行随错误一起返回
                object returned = null;
                Exception failure = null;
                var output = new JSONArray();
                foreach (var line in CaptureOutput(() => {
                    try { returned = method.Invoke(null, new object[] { args["cmd"].Value }); }
                    catch (Exception error) { failure = error; }
                })) output.Add(line);
                if (failure != null) { var failed = Error((failure.InnerException ?? failure).Message, true); failed["output"] = output; return failed; }
                if (returned != null) output.Add(Convert.ToString(returned, CultureInfo.InvariantCulture));
                return new JSONObject { ["state"] = "submitted", ["reason"] = "registered-game-command-entry-called", ["consoleId"] = args["consoleId"].Value, ["output"] = output };
            }
            catch (Exception error) { return Error((error.InnerException ?? error).Message, true); }
        }
        private static JSONNode Error(string error, bool started)
        {
            return new JSONObject { ["state"] = started ? "executed-unverified" : "not-executed", ["error"] = error };
        }
    }
}
