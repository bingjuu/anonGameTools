using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    // Mono / IL2CPP 双运行时共享适配器：零 UnityEngine.PhysicsModule / Physics2DModule / AIModule 编译期引用。
    public sealed class WorldHost
    {
        public string Runtime = "mono";
        public Func<string, object> Resolve;
        public Func<object, string> Register;
        public Func<string, MethodInfo, string> RegisterMethod;
        public Func<string, string, MethodInfo> ResolveHookTarget;
        public Func<object, object> Project = value => value;
        public Func<object, bool> IsAlive = value => value != null;
        public Func<object, object, bool> SameObject = (a, b) => ReferenceEquals(a, b);
        public Func<IEnumerable<object>> FindGameObjects;
        public Func<IEnumerable<object>> FindMonoBehaviours;
        public Func<string, IEnumerable<object>> FindObjectsByTag;
        public Func<object, Type, bool, IEnumerable<object>> GetComponents;
        public Func<object, IEnumerable<object>> GetAllComponents;
        public Func<string, Type> ResolveType = WorldPhysicsTypes.Resolve;
        public Func<JSONNode, JSONNode> ExecuteWrite;
        public Func<JSONObject> SceneSummary;
        public ValueFreeze Freezer;
        public NoclipController Noclip;
        public TeleportController Teleport;
    }

    internal static class WorldPhysicsTypes
    {
        public const string CharacterControllerName = "UnityEngine.CharacterController";
        public const string ColliderName = "UnityEngine.Collider";
        public const string Collider2DName = "UnityEngine.Collider2D";
        public const string RigidbodyName = "UnityEngine.Rigidbody";
        public const string Rigidbody2DName = "UnityEngine.Rigidbody2D";
        public const string NavMeshAgentName = "UnityEngine.AI.NavMeshAgent";

        private static readonly string[] AssemblyHints =
        {
            "UnityEngine.PhysicsModule",
            "UnityEngine.Physics2DModule",
            "UnityEngine.AIModule",
            "UnityEngine"
        };

        private static readonly Dictionary<string, Type> Cache = new Dictionary<string, Type>(StringComparer.Ordinal);

        public static Type Resolve(string fullTypeName)
        {
            lock (Cache)
            {
                Type cached;
                if (Cache.TryGetValue(fullTypeName, out cached)) return cached;
            }
            Type found = null;
            for (int i = 0; i < AssemblyHints.Length && found == null; ++i)
                found = Type.GetType(fullTypeName + ", " + AssemblyHints[i], false);
            if (found == null)
            {
                foreach (var asm in AppDomain.CurrentDomain.GetAssemblies())
                {
                    try { found = asm.GetType(fullTypeName, false); } catch { }
                    if (found != null) break;
                }
            }
            lock (Cache) Cache[fullTypeName] = found;
            return found;
        }
    }

    internal static class WorldReflect
    {
        internal const BindingFlags InstanceFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance;

        internal static bool TryGetMember(object obj, string name, out object value)
        {
            value = null;
            if (obj == null) return false;
            for (var type = obj.GetType(); type != null; type = type.BaseType)
            {
                var prop = type.GetProperty(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.CanRead && prop.GetIndexParameters().Length == 0)
                {
                    var getter = prop.GetGetMethod(true);
                    if (getter != null && UnsafeInteropGuard.IsSafe(getter))
                    {
                        value = getter.Invoke(obj, null);
                        return true;
                    }
                }
                var field = type.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null)
                {
                    value = field.GetValue(obj);
                    return true;
                }
            }
            return false;
        }

        internal static bool SetMember(object obj, string name, object value)
        {
            if (obj == null) return false;
            for (var type = obj.GetType(); type != null; type = type.BaseType)
            {
                var prop = type.GetProperty(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.CanWrite && prop.GetIndexParameters().Length == 0)
                {
                    var setter = prop.GetSetMethod(true);
                    if (setter != null && UnsafeInteropGuard.IsSafe(setter))
                    {
                        setter.Invoke(obj, new[] { value });
                        return true;
                    }
                }
                var field = type.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null && !field.IsInitOnly && !field.IsLiteral)
                {
                    field.SetValue(obj, value);
                    return true;
                }
            }
            return false;
        }

        internal static object GetMember(object obj, string name)
        {
            object val;
            return TryGetMember(obj, name, out val) ? val : null;
        }

        internal static string GetString(object obj, string name)
        {
            return GetMember(obj, name) as string ?? "";
        }

        internal static bool GetBool(object obj, string name, bool fallback)
        {
            object val;
            return TryGetMember(obj, name, out val) && val is bool ? (bool)val : fallback;
        }

        internal static object ResolveGameObject(object target, WorldHost host)
        {
            if (target == null) return null;
            target = host.Project(target);
            if (!host.IsAlive(target)) return null;
            if (target.GetType().GetMethod("SetActive", InstanceFlags, null, new[] { typeof(bool) }, null) != null)
                return target;
            var go = GetMember(target, "gameObject");
            if (go == null) return null;
            go = host.Project(go);
            return host.IsAlive(go) ? go : null;
        }

        internal static bool TryReadVector3(object vec, out float x, out float y, out float z)
        {
            x = y = z = 0f;
            if (vec == null) return false;
            object ox, oy, oz;
            if (!TryGetMember(vec, "x", out ox) || !TryGetMember(vec, "y", out oy) || !TryGetMember(vec, "z", out oz))
                return false;
            x = Convert.ToSingle(ox, CultureInfo.InvariantCulture);
            y = Convert.ToSingle(oy, CultureInfo.InvariantCulture);
            z = Convert.ToSingle(oz, CultureInfo.InvariantCulture);
            return true;
        }

        internal static object MakeVector(Type vectorType, float x, float y, float z)
        {
            var ctor3 = vectorType.GetConstructor(new[] { typeof(float), typeof(float), typeof(float) });
            object created;
            if (ctor3 != null && UnsafeInteropGuard.TryInvoke(ctor3, null, new object[] { x, y, z }, out created)) return created;
            var ctor2 = vectorType.GetConstructor(new[] { typeof(float), typeof(float) });
            if (ctor2 != null && UnsafeInteropGuard.TryInvoke(ctor2, null, new object[] { x, y }, out created)) return created;
            var instance = Activator.CreateInstance(vectorType);
            SetMember(instance, "x", x);
            SetMember(instance, "y", y);
            SetMember(instance, "z", z);
            return instance;
        }

        internal static JSONObject VecJson(float x, float y, float z)
        {
            return new JSONObject { ["x"] = x, ["y"] = y, ["z"] = z };
        }

        internal static string HierarchyPath(object gameObject, WorldHost host = null)
        {
            if (gameObject == null || (host != null && !host.IsAlive(gameObject))) return "";
            var path = GetString(gameObject, "name");
            var transform = GetMember(gameObject, "transform");
            int guard = 0;
            while (transform != null && (host == null || host.IsAlive(transform)) && ++guard < 64)
            {
                var parent = GetMember(transform, "parent");
                if (parent == null || (host != null && !host.IsAlive(parent))) break;
                var parentName = GetString(parent, "name");
                if (!String.IsNullOrEmpty(parentName)) path = parentName + "/" + path;
                transform = parent;
            }
            return path;
        }

        internal static string ScenePath(object gameObject)
        {
            if (gameObject == null) return "";
            var scene = GetMember(gameObject, "scene");
            if (scene == null) return "";
            var path = GetString(scene, "path");
            return !String.IsNullOrEmpty(path) ? path : GetString(scene, "name");
        }

        internal static Type ResolveType(WorldHost host, string fullTypeName)
        {
            return host != null && host.ResolveType != null ? host.ResolveType(fullTypeName) : WorldPhysicsTypes.Resolve(fullTypeName);
        }

        internal static List<object> FindComponents(object go, string fullTypeName, bool includeChildren, WorldHost host)
        {
            var list = new List<object>();
            if (go == null || !host.IsAlive(go)) return list;
            var compType = ResolveType(host, fullTypeName);
            if (compType == null) return list;
            if (host.GetComponents != null)
            {
                foreach (var raw in host.GetComponents(go, compType, includeChildren))
                {
                    if (raw == null) continue;
                    var projected = host.Project(raw);
                    if (host.IsAlive(projected)) list.Add(projected);
                }
            }
            return list;
        }

        internal static bool IsGameType(Type type)
        {
            if (type == null) return false;
            var full = type.FullName ?? "";
            if (full.Length == 0) return false;
            return !(full.StartsWith("System.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppSystem.", StringComparison.Ordinal)
                || full.StartsWith("UnityEngine.", StringComparison.Ordinal)
                || full.StartsWith("Unity.", StringComparison.Ordinal)
                || full.StartsWith("TMPro.", StringComparison.Ordinal)
                || full.StartsWith("BepInEx.", StringComparison.Ordinal)
                || full.StartsWith("Il2CppInterop.", StringComparison.Ordinal)
                || full.StartsWith("UnityTools.", StringComparison.Ordinal)
                || full.StartsWith("SimpleJSON.", StringComparison.Ordinal));
        }

        internal static bool SafeType(Type type)
        {
            if (type == null || type.IsPointer || type.IsByRef || type == typeof(IntPtr) || type == typeof(UIntPtr)) return false;
            if (typeof(MemberInfo).IsAssignableFrom(type) || typeof(Assembly).IsAssignableFrom(type) || typeof(Delegate).IsAssignableFrom(type)) return false;
            if (type.IsArray) return SafeType(type.GetElementType());
            if (!type.IsGenericType) return true;
            foreach (var arg in type.GetGenericArguments()) if (!SafeType(arg)) return false;
            return true;
        }
    }
}
