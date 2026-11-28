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
                    value = prop.GetValue(obj, null);
                    return true;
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
                    prop.SetValue(obj, value, null);
                    return true;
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
            if (ctor3 != null) return ctor3.Invoke(new object[] { x, y, z });
            var ctor2 = vectorType.GetConstructor(new[] { typeof(float), typeof(float) });
            if (ctor2 != null) return ctor2.Invoke(new object[] { x, y });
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

    // 穿墙控制器：精确记录每个 2D/3D 物理组件的原始状态（Collider/Collider2D.enabled、CharacterController.detectCollisions、
    // Rigidbody.useGravity、Rigidbody2D.gravityScale），关闭或会话结束时逐项还原原值。
    public sealed class NoclipController
    {
        private sealed class SavedProperty
        {
            public object Component;
            public string ComponentType;
            public string PropertyName;
            public object OriginalValue;
        }

        private sealed class NoclipEntry
        {
            public string ObjectId;
            public object GameObject;
            public string Name;
            public readonly List<SavedProperty> Saved = new List<SavedProperty>();
        }

        private readonly object _gate = new object();
        private readonly List<NoclipEntry> _active = new List<NoclipEntry>();

        public bool AnyActive { get { lock (_gate) return _active.Count > 0; } }
        public int ActiveCount { get { lock (_gate) return _active.Count; } }

        public JSONObject Set(string objectId, object target, bool enabled, WorldHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            if (!enabled)
            {
                if (target == null && String.IsNullOrEmpty(objectId))
                {
                    int restoredAll = ClearAll(host);
                    return new JSONObject
                    {
                        ["enabled"] = false,
                        ["restored"] = restoredAll,
                        ["activeCount"] = ActiveCount,
                        ["state"] = "verified"
                    };
                }
                return DisableTarget(objectId, target, host);
            }

            var go = WorldReflect.ResolveGameObject(target, host);
            if (go == null) throw new InvalidOperationException("stale-reference");

            // 幂等保护：已开启穿墙的目标不覆盖原始快照
            lock (_gate)
            {
                for (int i = 0; i < _active.Count; ++i)
                {
                    if (host.IsAlive(_active[i].GameObject) && host.SameObject(_active[i].GameObject, go))
                    {
                        return new JSONObject
                        {
                            ["objectId"] = objectId ?? _active[i].ObjectId,
                            ["name"] = _active[i].Name,
                            ["enabled"] = true,
                            ["modifiedCount"] = _active[i].Saved.Count,
                            ["alreadyActive"] = true,
                            ["activeCount"] = _active.Count,
                            ["state"] = "verified"
                        };
                    }
                }
            }

            var entry = new NoclipEntry
            {
                ObjectId = objectId ?? "",
                GameObject = go,
                Name = WorldReflect.GetString(go, "name")
            };

            // 1. CharacterController：只关闭 detectCollisions，保持 enabled=true 以便移动脚本正常工作
            var ccType = WorldReflect.ResolveType(host, WorldPhysicsTypes.CharacterControllerName);
            var controllers = WorldReflect.FindComponents(go, WorldPhysicsTypes.CharacterControllerName, true, host);
            for (int i = 0; i < controllers.Count; ++i)
                SaveAndSetBool(controllers[i], "detectCollisions", false, entry);

            // 2. 3D Collider（显式跳过 CharacterController 子类，避免禁用角色移动控制器本身）
            var colliders = WorldReflect.FindComponents(go, WorldPhysicsTypes.ColliderName, true, host);
            for (int i = 0; i < colliders.Count; ++i)
            {
                if (ccType != null && ccType.IsInstanceOfType(colliders[i])) continue;
                SaveAndSetBool(colliders[i], "enabled", false, entry);
            }

            // 3. 2D Collider2D
            var colliders2d = WorldReflect.FindComponents(go, WorldPhysicsTypes.Collider2DName, true, host);
            for (int i = 0; i < colliders2d.Count; ++i)
                SaveAndSetBool(colliders2d[i], "enabled", false, entry);

            // 4. 3D Rigidbody：关重力 + 关碰撞检测（若存在），防止穿墙后坠落
            var rigidbodies = WorldReflect.FindComponents(go, WorldPhysicsTypes.RigidbodyName, true, host);
            for (int i = 0; i < rigidbodies.Count; ++i)
            {
                SaveAndSetBool(rigidbodies[i], "useGravity", false, entry);
                SaveAndSetBool(rigidbodies[i], "detectCollisions", false, entry);
            }

            // 5. 2D Rigidbody2D：gravityScale 归零（精确保存原浮点值）
            var rigidbodies2d = WorldReflect.FindComponents(go, WorldPhysicsTypes.Rigidbody2DName, true, host);
            for (int i = 0; i < rigidbodies2d.Count; ++i)
                SaveAndSetFloat(rigidbodies2d[i], "gravityScale", 0f, entry);

            if (entry.Saved.Count == 0)
                throw new InvalidOperationException("no-physics-components-found");

            lock (_gate) _active.Add(entry);

            return new JSONObject
            {
                ["objectId"] = entry.ObjectId,
                ["name"] = entry.Name,
                ["enabled"] = true,
                ["modifiedCount"] = entry.Saved.Count,
                ["activeCount"] = ActiveCount,
                ["state"] = "verified"
            };
        }

        private JSONObject DisableTarget(string objectId, object target, WorldHost host)
        {
            var go = target != null ? WorldReflect.ResolveGameObject(target, host) : null;
            NoclipEntry entry = null;
            lock (_gate)
            {
                for (int i = _active.Count - 1; i >= 0; --i)
                {
                    bool match = (go != null && host.IsAlive(_active[i].GameObject) && host.SameObject(_active[i].GameObject, go))
                        || (!String.IsNullOrEmpty(objectId) && _active[i].ObjectId == objectId);
                    if (match)
                    {
                        entry = _active[i];
                        _active.RemoveAt(i);
                        break;
                    }
                }
            }
            if (entry == null)
            {
                return new JSONObject
                {
                    ["objectId"] = objectId ?? "",
                    ["enabled"] = false,
                    ["restored"] = 0,
                    ["activeCount"] = ActiveCount,
                    ["state"] = "verified"
                };
            }
            int restored, skipped;
            RestoreEntry(entry, host, out restored, out skipped);
            return new JSONObject
            {
                ["objectId"] = entry.ObjectId,
                ["name"] = entry.Name,
                ["enabled"] = false,
                ["restored"] = restored,
                ["skippedDead"] = skipped,
                ["activeCount"] = ActiveCount,
                ["state"] = "verified"
            };
        }

        public int ClearAll(WorldHost host)
        {
            List<NoclipEntry> snapshot;
            lock (_gate)
            {
                if (_active.Count == 0) return 0;
                snapshot = new List<NoclipEntry>(_active);
                _active.Clear();
            }
            int totalRestored = 0;
            for (int i = snapshot.Count - 1; i >= 0; --i)
            {
                int restored, skipped;
                RestoreEntry(snapshot[i], host, out restored, out skipped);
                totalRestored += restored;
            }
            return totalRestored;
        }

        public JSONArray Status()
        {
            var rows = new JSONArray();
            lock (_gate)
            {
                for (int i = 0; i < _active.Count; ++i)
                {
                    rows.Add(new JSONObject
                    {
                        ["objectId"] = _active[i].ObjectId,
                        ["name"] = _active[i].Name,
                        ["modifiedCount"] = _active[i].Saved.Count
                    });
                }
            }
            return rows;
        }

        private static void SaveAndSetBool(object comp, string propName, bool newValue, NoclipEntry entry)
        {
            object orig;
            if (!WorldReflect.TryGetMember(comp, propName, out orig) || !(orig is bool)) return;
            if (WorldReflect.SetMember(comp, propName, newValue))
            {
                entry.Saved.Add(new SavedProperty
                {
                    Component = comp,
                    ComponentType = comp.GetType().Name,
                    PropertyName = propName,
                    OriginalValue = orig
                });
            }
        }

        private static void SaveAndSetFloat(object comp, string propName, float newValue, NoclipEntry entry)
        {
            object orig;
            if (!WorldReflect.TryGetMember(comp, propName, out orig)) return;
            if (!(orig is float || orig is double)) return;
            float origFloat = Convert.ToSingle(orig, CultureInfo.InvariantCulture);
            if (WorldReflect.SetMember(comp, propName, newValue))
            {
                entry.Saved.Add(new SavedProperty
                {
                    Component = comp,
                    ComponentType = comp.GetType().Name,
                    PropertyName = propName,
                    OriginalValue = origFloat
                });
            }
        }

        private static void RestoreEntry(NoclipEntry entry, WorldHost host, out int restored, out int skipped)
        {
            restored = 0;
            skipped = 0;
            for (int i = entry.Saved.Count - 1; i >= 0; --i)
            {
                var item = entry.Saved[i];
                try
                {
                    if (item.Component == null || (host != null && !host.IsAlive(item.Component)))
                    {
                        ++skipped;
                        continue;
                    }
                    if (WorldReflect.SetMember(item.Component, item.PropertyName, item.OriginalValue))
                        ++restored;
                }
                catch
                {
                    ++skipped;
                }
            }
        }
    }

    // 安全传送控制器：先禁用 CharacterController.enabled -> 写 transform.position -> NavMeshAgent.Warp ->
    // 清空 Rigidbody/Rigidbody2D 速度 -> 恢复 CharacterController.enabled，并维护传送历史栈支持 teleport-back。
    public sealed class TeleportController
    {
        private sealed class HistoryEntry
        {
            public string ObjectId;
            public object GameObject;
            public string Name;
            public float BeforeX, BeforeY, BeforeZ;
            public float AfterX, AfterY, AfterZ;
        }

        private const int MaxHistory = 50;
        private readonly object _gate = new object();
        private readonly List<HistoryEntry> _history = new List<HistoryEntry>();

        public int HistoryDepth { get { lock (_gate) return _history.Count; } }

        public void ClearAll()
        {
            lock (_gate) _history.Clear();
        }

        public JSONObject Teleport(string objectId, object target, float x, float y, float z, WorldHost host)
        {
            return ExecuteTeleport(objectId, target, x, y, z, host, recordHistory: true);
        }

        public JSONObject TeleportToTarget(string objectId, object target, string destId, object destination, float offsetX, float offsetY, float offsetZ, WorldHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            var destGo = WorldReflect.ResolveGameObject(destination, host);
            if (destGo == null) throw new InvalidOperationException("stale-destination-reference");
            var destTransform = WorldReflect.GetMember(destGo, "transform");
            if (destTransform == null || !host.IsAlive(destTransform)) throw new InvalidOperationException("destination-transform-missing");
            var destPosObj = WorldReflect.GetMember(destTransform, "position");
            float dx, dy, dz;
            if (!WorldReflect.TryReadVector3(destPosObj, out dx, out dy, out dz))
                throw new InvalidOperationException("destination-position-unreadable");
            return ExecuteTeleport(objectId, target, dx + offsetX, dy + offsetY, dz + offsetZ, host, recordHistory: true);
        }

        public JSONObject TeleportBack(string objectId, WorldHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            object resolvedGo = null;
            if (!String.IsNullOrEmpty(objectId) && host.Resolve != null)
            {
                var resolved = host.Resolve(objectId);
                if (resolved != null) resolvedGo = WorldReflect.ResolveGameObject(resolved, host);
            }
            HistoryEntry entry = null;
            lock (_gate)
            {
                for (int i = _history.Count - 1; i >= 0; --i)
                {
                    bool match = String.IsNullOrEmpty(objectId)
                        || _history[i].ObjectId == objectId
                        || (resolvedGo != null && _history[i].GameObject != null && host.IsAlive(_history[i].GameObject) && host.SameObject(_history[i].GameObject, resolvedGo));
                    if (match)
                    {
                        entry = _history[i];
                        _history.RemoveAt(i);
                        break;
                    }
                }
            }
            if (entry == null)
                return new JSONObject { ["state"] = "not-executed", ["error"] = "no-teleport-history", ["historyDepth"] = HistoryDepth };
            if (entry.GameObject == null || !host.IsAlive(entry.GameObject))
                return new JSONObject { ["state"] = "not-executed", ["error"] = "stale-reference", ["historyDepth"] = HistoryDepth };
            var effectiveId = !String.IsNullOrEmpty(objectId) ? objectId : entry.ObjectId;
            return ExecuteTeleport(effectiveId, entry.GameObject, entry.BeforeX, entry.BeforeY, entry.BeforeZ, host, recordHistory: false);
        }

        private JSONObject ExecuteTeleport(string objectId, object target, float x, float y, float z, WorldHost host, bool recordHistory)
        {
            if (host == null) throw new ArgumentNullException("host");
            var go = WorldReflect.ResolveGameObject(target, host);
            if (go == null) throw new InvalidOperationException("stale-reference");
            var transform = WorldReflect.GetMember(go, "transform");
            if (transform == null || !host.IsAlive(transform)) throw new InvalidOperationException("transform-missing");

            var beforePosObj = WorldReflect.GetMember(transform, "position");
            float bx, by, bz;
            if (beforePosObj == null || !WorldReflect.TryReadVector3(beforePosObj, out bx, out by, out bz))
                throw new InvalidOperationException("position-unreadable");

            var vecType = beforePosObj.GetType();
            var targetVec = WorldReflect.MakeVector(vecType, x, y, z);

            var controllers = WorldReflect.FindComponents(go, WorldPhysicsTypes.CharacterControllerName, false, host);
            var savedControllers = new List<KeyValuePair<object, bool>>(controllers.Count);
            bool ccToggled = false;
            bool navWarped = false;
            bool rbZeroed = false;

            try
            {
                // 1. 传送前必须先禁用 CharacterController.enabled
                for (int i = 0; i < controllers.Count; ++i)
                {
                    bool wasEnabled = WorldReflect.GetBool(controllers[i], "enabled", false);
                    savedControllers.Add(new KeyValuePair<object, bool>(controllers[i], wasEnabled));
                    if (wasEnabled && WorldReflect.SetMember(controllers[i], "enabled", false))
                        ccToggled = true;
                }

                // 2. 写 transform.position
                if (!WorldReflect.SetMember(transform, "position", targetVec))
                    throw new InvalidOperationException("position-not-writable");

                // 3. NavMeshAgent 调 Warp
                var agents = WorldReflect.FindComponents(go, WorldPhysicsTypes.NavMeshAgentName, false, host);
                for (int i = 0; i < agents.Count; ++i)
                {
                    var agent = agents[i];
                    if (!WorldReflect.GetBool(agent, "enabled", true)) continue;
                    var warp = agent.GetType().GetMethod("Warp", WorldReflect.InstanceFlags);
                    if (warp != null && warp.GetParameters().Length == 1)
                    {
                        var paramType = warp.GetParameters()[0].ParameterType;
                        var warpArg = paramType.IsInstanceOfType(targetVec) ? targetVec : WorldReflect.MakeVector(paramType, x, y, z);
                        try { warp.Invoke(agent, new[] { warpArg }); navWarped = true; } catch { }
                    }
                }

                // 4. Rigidbody / Rigidbody2D 清速度
                var rbs = WorldReflect.FindComponents(go, WorldPhysicsTypes.RigidbodyName, false, host);
                for (int i = 0; i < rbs.Count; ++i)
                {
                    var rb = rbs[i];
                    if (WorldReflect.GetBool(rb, "isKinematic", false)) continue;
                    object velObj;
                    string velProp = WorldReflect.TryGetMember(rb, "velocity", out velObj) ? "velocity"
                        : (WorldReflect.TryGetMember(rb, "linearVelocity", out velObj) ? "linearVelocity" : null);
                    if (velProp != null && velObj != null)
                    {
                        var zero3 = WorldReflect.MakeVector(velObj.GetType(), 0f, 0f, 0f);
                        if (WorldReflect.SetMember(rb, velProp, zero3)) rbZeroed = true;
                    }
                    object angObj;
                    if (WorldReflect.TryGetMember(rb, "angularVelocity", out angObj) && angObj != null)
                        WorldReflect.SetMember(rb, "angularVelocity", WorldReflect.MakeVector(angObj.GetType(), 0f, 0f, 0f));
                }

                var rbs2d = WorldReflect.FindComponents(go, WorldPhysicsTypes.Rigidbody2DName, false, host);
                for (int i = 0; i < rbs2d.Count; ++i)
                {
                    var rb2 = rbs2d[i];
                    object velObj;
                    string velProp = WorldReflect.TryGetMember(rb2, "velocity", out velObj) ? "velocity"
                        : (WorldReflect.TryGetMember(rb2, "linearVelocity", out velObj) ? "linearVelocity" : null);
                    if (velProp != null && velObj != null)
                    {
                        var zero2 = WorldReflect.MakeVector(velObj.GetType(), 0f, 0f, 0f);
                        if (WorldReflect.SetMember(rb2, velProp, zero2)) rbZeroed = true;
                    }
                    object ang2;
                    if (WorldReflect.TryGetMember(rb2, "angularVelocity", out ang2) && (ang2 is float || ang2 is double))
                        WorldReflect.SetMember(rb2, "angularVelocity", 0f);
                }
            }
            finally
            {
                // 5. 始终恢复 CharacterController.enabled 原值
                for (int i = 0; i < savedControllers.Count; ++i)
                {
                    try
                    {
                        if (host.IsAlive(savedControllers[i].Key))
                            WorldReflect.SetMember(savedControllers[i].Key, "enabled", savedControllers[i].Value);
                    }
                    catch { }
                }
            }

            // 6. 读回校验
            var afterPosObj = WorldReflect.GetMember(transform, "position");
            float ax = bx, ay = by, az = bz;
            WorldReflect.TryReadVector3(afterPosObj, out ax, out ay, out az);
            float dx = ax - x, dy = ay - y, dz = az - z;
            bool verified = (dx * dx + dy * dy + dz * dz) <= 0.25f;

            var name = WorldReflect.GetString(go, "name");
            if (recordHistory)
            {
                lock (_gate)
                {
                    _history.Add(new HistoryEntry
                    {
                        ObjectId = objectId ?? "",
                        GameObject = go,
                        Name = name,
                        BeforeX = bx, BeforeY = by, BeforeZ = bz,
                        AfterX = ax, AfterY = ay, AfterZ = az
                    });
                    if (_history.Count > MaxHistory) _history.RemoveAt(0);
                }
            }

            return new JSONObject
            {
                ["objectId"] = objectId ?? "",
                ["name"] = name,
                ["before"] = WorldReflect.VecJson(bx, by, bz),
                ["target"] = WorldReflect.VecJson(x, y, z),
                ["after"] = WorldReflect.VecJson(ax, ay, az),
                ["characterControllerToggled"] = ccToggled,
                ["navMeshWarped"] = navWarped,
                ["rigidbodyZeroed"] = rbZeroed,
                ["historyDepth"] = HistoryDepth,
                ["state"] = verified ? "verified" : "executed-unverified"
            };
        }
    }

    // 一步式玩家与世界诊断（POST /world/inspect，4 ms 帧预算协作让出）
    public static class WorldInspector
    {
        private sealed class ScoredRow
        {
            public int Score;
            public float Distance;
            public JSONObject Row;
            public object Obj;
            public List<object> Behaviours;
            public MethodInfo Method;
        }

        private static readonly string[] PlayerNameTokens = { "player", "hero", "protagonist", "avatar", "mainchar", "chara", "shujinko" };
        private static readonly string[] PlayerScriptTokens = { "playercontroller", "playermovement", "playermotor", "herocontroller", "actorcontroller", "firstperson", "thirdperson", "playerstatus", "playerhealth", "playerstats", "playercombat", "player" };
        private static readonly string[] NonPlayerPenaltyTokens = { "enemy", "boss", "npc", "mob", "monster", "camera", "canvas", "panel", "ui", "hud", "audio", "bgm", "sound", "light", "manager", "spawner", "spawnpoint", "trigger", "collider" };
        private static readonly string[] LandmarkTokens = {
            "spawn", "checkpoint", "save", "portal", "warp", "teleport", "door", "gate", "exit", "entrance",
            "shop", "store", "merchant", "vendor", "npc", "boss", "chest", "treasure", "loot", "goal",
            "finish", "shrine", "bonfire", "camp", "inn", "guild", "quest", "waypoint", "landmark",
            "elevator", "stair", "switch", "lever", "key", "altar", "bed"
        };
        private static readonly string[] CombatMethodTokens = {
            "takedamage", "applydamage", "receivedamage", "ondamage", "damage", "hurt", "hit", "die", "kill",
            "death", "losehp", "subhp", "reducehp", "isdead", "cantakedamage", "isinvincible", "getdamage", "computedamage"
        };
        private static readonly string[] ConsumeMethodTokens = {
            "consume", "spend", "useitem", "useskill", "usemp", "usestamina", "useammo", "deduct", "pay",
            "submoney", "removeitem", "hasenough", "canafford", "canuse", "isoncooldown", "startcooldown", "decrease", "cost"
        };
        private static readonly string[] GateMethodTokens = {
            "isunlocked", "haskey", "canenter", "checkcondition", "iscleared", "isavailable"
        };

        public static IEnumerable<JSONNode> InspectFrames(JSONNode args, WorldHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            var query = args == null ? "" : (args["query"].Value ?? "").Trim();
            int landmarkLimit = args != null && args["landmarkLimit"].AsInt > 0 ? Math.Min(args["landmarkLimit"].AsInt, 100) : 25;
            int methodLimit = args != null && args["methodLimit"].AsInt > 0 ? Math.Min(args["methodLimit"].AsInt, 100) : 25;

            var playerRows = new List<ScoredRow>();
            var landmarkRows = new List<ScoredRow>();
            var methodRows = new List<ScoredRow>();
            var seenPlayerGos = new List<object>();
            var seenMethods = new HashSet<RuntimeMethodHandle>();

            int gameObjectCount = 0;
            int behaviourCount = 0;
            var clock = Stopwatch.StartNew();

            // 1. 先检查 Player 标签（若宿主提供）
            if (host.FindObjectsByTag != null)
            {
                foreach (var raw in host.FindObjectsByTag("Player"))
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    var go = WorldReflect.ResolveGameObject(raw, host);
                    if (go == null || ContainsSame(seenPlayerGos, go, host)) continue;
                    seenPlayerGos.Add(go);
                    EvaluatePlayerCandidate(go, query, true, host, playerRows);
                }
            }

            // 2. 扫描场景 GameObject（定位玩家候选 + 场景地标）
            if (host.FindGameObjects != null)
            {
                foreach (var raw in host.FindGameObjects())
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    var go = WorldReflect.ResolveGameObject(raw, host);
                    if (go == null) continue;
                    ++gameObjectCount;
                    if (!ContainsSame(seenPlayerGos, go, host))
                        EvaluatePlayerCandidate(go, query, false, host, playerRows);
                    EvaluateLandmark(go, query, host, landmarkRows);
                }
            }

            playerRows.Sort((a, b) => b.Score.CompareTo(a.Score));
            object topPlayer = playerRows.Count > 0 ? playerRows[0].Obj : null;
            bool hasPlayerPos = false;
            float px = 0f, py = 0f, pz = 0f;
            if (topPlayer != null)
            {
                var tr = WorldReflect.GetMember(topPlayer, "transform");
                if (tr != null && host.IsAlive(tr))
                    hasPlayerPos = WorldReflect.TryReadVector3(WorldReflect.GetMember(tr, "position"), out px, out py, out pz);
            }

            // 计算地标到玩家的距离并排序
            for (int i = 0; i < landmarkRows.Count; ++i)
            {
                var row = landmarkRows[i];
                if (topPlayer != null && host.SameObject(row.Obj, topPlayer))
                {
                    row.Score = -999;
                    continue;
                }
                if (hasPlayerPos)
                {
                    var pos = row.Row["position"];
                    float dx = pos["x"].AsFloat - px;
                    float dy = pos["y"].AsFloat - py;
                    float dz = pos["z"].AsFloat - pz;
                    row.Distance = (float)Math.Sqrt(dx * dx + dy * dy + dz * dz);
                    row.Row["distanceToPlayer"] = (float)Math.Round(row.Distance, 2);
                }
            }
            landmarkRows.RemoveAll(r => r.Score <= 0);
            landmarkRows.Sort((a, b) => {
                int cmp = b.Score.CompareTo(a.Score);
                if (cmp != 0) return cmp;
                return a.Distance.CompareTo(b.Distance);
            });

            // 3. 扫描战斗/消耗/判定方法候选（先扫玩家自身脚本，避免敌方同类型实例先占用 seenMethods 丢失 onPlayer 加权）
            var scannedPlayerBehaviours = new List<object>();
            if (topPlayer != null && host.GetAllComponents != null)
            {
                foreach (var raw in host.GetAllComponents(topPlayer))
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    try
                    {
                        var mb = host.Project(raw);
                        if (!host.IsAlive(mb)) continue;
                        var type = mb.GetType();
                        if (!WorldReflect.IsGameType(type)) continue;
                        scannedPlayerBehaviours.Add(mb);
                        CollectCheatMethods(mb, topPlayer, type, true, query, seenMethods, methodRows);
                    }
                    catch { }
                }
            }
            if (host.FindMonoBehaviours != null)
            {
                foreach (var raw in host.FindMonoBehaviours())
                {
                    if (clock.ElapsedMilliseconds >= 4) { yield return null; clock = Stopwatch.StartNew(); }
                    try
                    {
                        var mb = host.Project(raw);
                        if (!host.IsAlive(mb)) continue;
                        ++behaviourCount;
                        if (ContainsSame(scannedPlayerBehaviours, mb, host)) continue;
                        var type = mb.GetType();
                        if (!WorldReflect.IsGameType(type)) continue;
                        var go = WorldReflect.ResolveGameObject(mb, host);
                        bool onPlayer = topPlayer != null && go != null && host.SameObject(go, topPlayer);
                        CollectCheatMethods(mb, go, type, onPlayer, query, seenMethods, methodRows);
                    }
                    catch { }
                }
            }

            methodRows.Sort((a, b) => b.Score.CompareTo(a.Score));

            // 仅对最终截断返回的 Top-K 对象与方法调用 host.Register / host.RegisterMethod，避免向 IL2CPP references 泄漏废弃强引用
            var playerCandidates = new JSONArray();
            for (int i = 0; i < playerRows.Count && i < 5; ++i)
            {
                var p = playerRows[i];
                if (!host.IsAlive(p.Obj)) continue;
                p.Row["objectId"] = host.Register(p.Obj);
                var bArr = new JSONArray();
                if (p.Behaviours != null)
                {
                    for (int b = 0; b < p.Behaviours.Count; ++b)
                    {
                        var comp = p.Behaviours[b];
                        if (!host.IsAlive(comp)) continue;
                        var ct = comp.GetType();
                        bArr.Add(new JSONObject
                        {
                            ["objectId"] = host.Register(comp),
                            ["type"] = ct.AssemblyQualifiedName,
                            ["name"] = ct.Name
                        });
                    }
                }
                p.Row["behaviours"] = bArr;
                playerCandidates.Add(p.Row);
            }

            var landmarks = new JSONArray();
            for (int i = 0; i < landmarkRows.Count && i < landmarkLimit; ++i)
            {
                var lm = landmarkRows[i];
                if (!host.IsAlive(lm.Obj)) continue;
                lm.Row["objectId"] = host.Register(lm.Obj);
                landmarks.Add(lm.Row);
            }

            var combatMethods = new JSONArray();
            var ownerIds = new List<KeyValuePair<object, string>>();
            for (int i = 0; i < methodRows.Count && combatMethods.Count < methodLimit; ++i)
            {
                var mr = methodRows[i];
                if (mr.Method == null || !host.IsAlive(mr.Obj)) continue;
                string ownerId = null;
                for (int o = 0; o < ownerIds.Count; ++o)
                {
                    if (host.SameObject(ownerIds[o].Key, mr.Obj)) { ownerId = ownerIds[o].Value; break; }
                }
                if (ownerId == null)
                {
                    ownerId = host.Register(mr.Obj);
                    ownerIds.Add(new KeyValuePair<object, string>(mr.Obj, ownerId));
                }
                var methodId = host.RegisterMethod != null ? host.RegisterMethod(ownerId, mr.Method) : "";
                if (String.IsNullOrEmpty(methodId)) continue;
                mr.Row["objectId"] = ownerId;
                mr.Row["methodId"] = methodId;
                combatMethods.Add(mr.Row);
            }

            var overview = host.SceneSummary != null ? host.SceneSummary() : new JSONObject();
            overview["runtime"] = host.Runtime ?? "mono";
            overview["gameObjectCount"] = gameObjectCount;
            overview["monoBehaviourCount"] = behaviourCount;

            var activeCheats = BuildActiveCheats(host);

            var result = new JSONObject
            {
                ["sceneOverview"] = overview,
                ["player"] = playerCandidates.Count > 0 ? playerCandidates[0] : (JSONNode)JSONNull.CreateOrGet(),
                ["playerCandidates"] = playerCandidates,
                ["landmarks"] = landmarks,
                ["combatMethods"] = combatMethods,
                ["activeCheats"] = activeCheats
            };
            yield return result;
        }

        internal static JSONObject BuildActiveCheats(WorldHost host)
        {
            return new JSONObject
            {
                ["freezes"] = host.Freezer != null ? host.Freezer.List() : new JSONArray(),
                ["noclip"] = host.Noclip != null ? host.Noclip.Status() : new JSONArray(),
                ["hooks"] = MethodHooks.List()["hooks"],
                ["teleportHistoryDepth"] = host.Teleport != null ? host.Teleport.HistoryDepth : 0
            };
        }

        private static bool ContainsSame(List<object> list, object item, WorldHost host)
        {
            for (int i = 0; i < list.Count; ++i)
                if (host.SameObject(list[i], item)) return true;
            return false;
        }

        private static void EvaluatePlayerCandidate(object go, string query, bool fromTagLookup, WorldHost host, List<ScoredRow> playerRows)
        {
            var name = WorldReflect.GetString(go, "name");
            var lowerName = name.ToLowerInvariant();
            var tag = WorldReflect.GetString(go, "tag");
            int score = 0;
            var signals = new JSONArray();

            if (fromTagLookup || StringComparer.OrdinalIgnoreCase.Equals(tag, "Player"))
            {
                score += 100;
                signals.Add("tag:Player");
            }

            if (ContainsAny(lowerName, PlayerNameTokens))
            {
                score += lowerName == "player" || lowerName == "hero" ? 45 : 25;
                signals.Add("name:" + name);
            }

            var ccs = WorldReflect.FindComponents(go, WorldPhysicsTypes.CharacterControllerName, false, host);
            var rbs3d = WorldReflect.FindComponents(go, WorldPhysicsTypes.RigidbodyName, false, host);
            var rbs2d = WorldReflect.FindComponents(go, WorldPhysicsTypes.Rigidbody2DName, false, host);
            var navs = WorldReflect.FindComponents(go, WorldPhysicsTypes.NavMeshAgentName, false, host);

            if (ccs.Count > 0) { score += 45; signals.Add("CharacterController"); }
            if (rbs3d.Count > 0) { score += 12; signals.Add("Rigidbody"); }
            if (rbs2d.Count > 0) { score += 12; signals.Add("Rigidbody2D"); }
            if (navs.Count > 0) { score += 10; signals.Add("NavMeshAgent"); }

            var behaviourObjs = new List<object>();
            if (host.GetAllComponents != null)
            {
                foreach (var raw in host.GetAllComponents(go))
                {
                    var comp = host.Project(raw);
                    if (!host.IsAlive(comp)) continue;
                    var t = comp.GetType();
                    if (!WorldReflect.IsGameType(t)) continue;
                    var tLower = (t.Name ?? "").ToLowerInvariant();
                    if (ContainsAny(tLower, PlayerScriptTokens))
                    {
                        score += 50;
                        signals.Add("script:" + t.Name);
                    }
                    behaviourObjs.Add(comp);
                }
            }

            if (!String.IsNullOrEmpty(query) && lowerName.IndexOf(query.ToLowerInvariant(), StringComparison.Ordinal) >= 0)
            {
                score += 30;
                signals.Add("query:" + query);
            }

            if (ContainsAny(lowerName, NonPlayerPenaltyTokens) && String.IsNullOrEmpty(query))
                score -= 60;

            if (score < 25) return;

            // 仅对通过初筛的玩家候选扫描子节点 Collider / Collider2D
            var cols3d = WorldReflect.FindComponents(go, WorldPhysicsTypes.ColliderName, true, host);
            var cols2d = WorldReflect.FindComponents(go, WorldPhysicsTypes.Collider2DName, true, host);

            var tr = WorldReflect.GetMember(go, "transform");
            float x = 0f, y = 0f, z = 0f;
            if (tr != null && host.IsAlive(tr))
                WorldReflect.TryReadVector3(WorldReflect.GetMember(tr, "position"), out x, out y, out z);

            var physics = new JSONObject
            {
                ["hasCharacterController"] = ccs.Count > 0,
                ["hasCollider"] = cols3d.Count > 0,
                ["hasCollider2D"] = cols2d.Count > 0,
                ["hasRigidbody"] = rbs3d.Count > 0,
                ["hasRigidbody2D"] = rbs2d.Count > 0,
                ["hasNavMeshAgent"] = navs.Count > 0,
                ["colliderCount"] = cols3d.Count,
                ["collider2DCount"] = cols2d.Count
            };

            var row = new JSONObject
            {
                ["name"] = name,
                ["tag"] = tag,
                ["path"] = WorldReflect.HierarchyPath(go, host),
                ["scene"] = WorldReflect.ScenePath(go),
                ["activeSelf"] = WorldReflect.GetBool(go, "activeSelf", true),
                ["position"] = WorldReflect.VecJson(x, y, z),
                ["physics"] = physics,
                ["score"] = score,
                ["signals"] = signals
            };

            playerRows.Add(new ScoredRow { Score = score, Row = row, Obj = go, Behaviours = behaviourObjs });
        }

        private static void EvaluateLandmark(object go, string query, WorldHost host, List<ScoredRow> landmarkRows)
        {
            var name = WorldReflect.GetString(go, "name");
            if (String.IsNullOrEmpty(name)) return;
            var lower = name.ToLowerInvariant();
            if (lower.Contains("canvas") || lower.Contains("camera") || lower.Contains("light") || lower.Contains("audio") || lower.Contains("eventsystem"))
                return;

            int score = 0;
            string matched = null;
            if (!String.IsNullOrEmpty(query) && lower.IndexOf(query.ToLowerInvariant(), StringComparison.Ordinal) >= 0)
            {
                score += 60;
                matched = "query";
            }
            for (int i = 0; i < LandmarkTokens.Length; ++i)
            {
                if (lower.Contains(LandmarkTokens[i]))
                {
                    score += 35;
                    if (matched == null) matched = LandmarkTokens[i];
                    break;
                }
            }
            if (score <= 0) return;

            var tr = WorldReflect.GetMember(go, "transform");
            float x = 0f, y = 0f, z = 0f;
            if (tr == null || !host.IsAlive(tr) || !WorldReflect.TryReadVector3(WorldReflect.GetMember(tr, "position"), out x, out y, out z))
                return;

            var row = new JSONObject
            {
                ["name"] = name,
                ["tag"] = WorldReflect.GetString(go, "tag"),
                ["path"] = WorldReflect.HierarchyPath(go, host),
                ["scene"] = WorldReflect.ScenePath(go),
                ["category"] = matched ?? "landmark",
                ["position"] = WorldReflect.VecJson(x, y, z),
                ["score"] = score
            };
            landmarkRows.Add(new ScoredRow { Score = score, Row = row, Obj = go });
        }

        private static void CollectCheatMethods(object mb, object go, Type type, bool onPlayer, string query,
            HashSet<RuntimeMethodHandle> seenMethods, List<ScoredRow> methodRows)
        {
            var members = TypeSearch.CollectHierarchyMembers(type, false);
            var lowerQuery = (query ?? "").ToLowerInvariant();

            for (int i = 0; i < members.Count; ++i)
            {
                var method = members[i] as MethodInfo;
                if (method == null || method.IsSpecialName || method.ContainsGenericParameters) continue;
                if (!WorldReflect.IsGameType(method.DeclaringType) || !WorldReflect.SafeType(method.ReturnType)) continue;
                if (seenMethods.Contains(method.MethodHandle)) continue;

                var mLower = (method.Name ?? "").ToLowerInvariant();
                string category = null;
                int score = 0;
                if (ContainsAny(mLower, CombatMethodTokens)) { category = "combat"; score += 50; }
                else if (ContainsAny(mLower, ConsumeMethodTokens)) { category = "consume"; score += 45; }
                else if (ContainsAny(mLower, GateMethodTokens)) { category = "gate"; score += 35; }
                if (lowerQuery.Length > 0 && mLower.Contains(lowerQuery))
                {
                    if (category == null) category = "query";
                    score += 30;
                }
                if (score <= 0) continue;

                var parameters = method.GetParameters();
                bool safeParams = true;
                var paramArr = new JSONArray();
                for (int p = 0; p < parameters.Length; ++p)
                {
                    if (parameters[p].IsOut || !WorldReflect.SafeType(parameters[p].ParameterType)) { safeParams = false; break; }
                    paramArr.Add(parameters[p].ParameterType.AssemblyQualifiedName);
                }
                if (!safeParams) continue;

                seenMethods.Add(method.MethodHandle);
                if (onPlayer) score += 35;
                if (MethodHooks.SupportsConstantReturn(method.ReturnType)) score += 10;

                var row = new JSONObject
                {
                    ["ownerName"] = go == null ? type.Name : WorldReflect.GetString(go, "name"),
                    ["type"] = type.AssemblyQualifiedName,
                    ["declaringType"] = method.DeclaringType.AssemblyQualifiedName,
                    ["name"] = method.Name,
                    ["returnType"] = method.ReturnType.FullName ?? method.ReturnType.Name,
                    ["supportsConstantReturn"] = MethodHooks.SupportsConstantReturn(method.ReturnType),
                    ["parameters"] = paramArr,
                    ["static"] = method.IsStatic,
                    ["onPlayer"] = onPlayer,
                    ["category"] = category,
                    ["score"] = score
                };
                methodRows.Add(new ScoredRow { Score = score, Row = row, Obj = mb, Method = method });
            }
        }

        private static bool ContainsAny(string text, string[] tokens)
        {
            if (String.IsNullOrEmpty(text)) return false;
            for (int i = 0; i < tokens.Length; ++i)
                if (text.Contains(tokens[i])) return true;
            return false;
        }
    }

    // 单确认卡批量作弊执行器（POST /cheats/apply）
    // 支持动作：batch-write, freeze, unfreeze, hook, noclip, teleport, teleport-back, clear-all
    public static class CheatExecutor
    {
        public static JSONNode Apply(JSONNode args, WorldHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            var actions = args == null ? null : args["actions"].AsArray;
            if (actions == null || actions.Count == 0)
                return new JSONObject { ["state"] = "not-executed", ["error"] = "cheat-actions-required", ["applied"] = 0, ["verified"] = 0, ["failed"] = 0 };

            var results = new JSONArray();
            int applied = 0, verified = 0, failed = 0;

            for (int i = 0; i < actions.Count; ++i)
            {
                var action = actions[i];
                var type = ((action["type"].Value ?? action["mode"].Value) ?? "").Trim().ToLowerInvariant();
                var row = new JSONObject { ["index"] = i, ["type"] = type };

                try
                {
                    var outcome = ExecuteOne(type, action, host);
                    var st = outcome["state"].Value;
                    if (st == "not-executed" || (!String.IsNullOrEmpty(outcome["error"].Value) && st != "executed-unverified"))
                    {
                        MergeInto(row, outcome);
                        row["state"] = "not-executed";
                        ++failed;
                    }
                    else
                    {
                        MergeInto(row, outcome);
                        ++applied;
                        if (st == "verified" || st == "completed" || String.IsNullOrEmpty(st))
                        {
                            row["state"] = String.IsNullOrEmpty(st) ? "verified" : st;
                            ++verified;
                        }
                        else
                        {
                            row["state"] = "executed-unverified";
                        }
                    }
                }
                catch (Exception error)
                {
                    row["state"] = "not-executed";
                    row["error"] = (error.InnerException ?? error).Message;
                    ++failed;
                }
                results.Add(row);
            }

            string overall;
            if (applied == 0) overall = "not-executed";
            else if (failed == 0 && verified == applied) overall = "verified";
            else if (verified > 0) overall = "partial";
            else overall = "executed-unverified";

            return new JSONObject
            {
                ["state"] = overall,
                ["applied"] = applied,
                ["verified"] = verified,
                ["failed"] = failed,
                ["results"] = results,
                ["activeCheats"] = WorldInspector.BuildActiveCheats(host)
            };
        }

        private static JSONNode ExecuteOne(string type, JSONNode action, WorldHost host)
        {
            if (type == "batch-write")
            {
                if (host.ExecuteWrite == null) throw new InvalidOperationException("write-host-unavailable");
                var writeArgs = new JSONObject
                {
                    ["objectId"] = action["objectId"].Value ?? "",
                    ["operation"] = String.IsNullOrEmpty(action["operation"].Value) ? "set" : action["operation"].Value
                };
                var path = NormalizePath(action);
                if (path != null && path.Count > 0) writeArgs["path"] = path;
                writeArgs["value"] = NormalizeWriteValue(action["value"]);
                return host.ExecuteWrite(writeArgs);
            }

            if (type == "freeze")
            {
                if (host.Freezer == null) throw new InvalidOperationException("freezer-unavailable");
                var objectId = action["objectId"].Value ?? "";
                var target = host.Resolve == null ? null : host.Resolve(objectId);
                var path = NormalizePath(action);
                var mode = action["freezeMode"] != null && !action["freezeMode"].IsNull ? action["freezeMode"].Value
                    : (action["mode"] != null && !action["mode"].IsNull && action["type"] != null ? action["mode"].Value : "exact");
                return host.Freezer.Add(objectId, target, path, mode, action["value"]);
            }

            if (type == "unfreeze")
            {
                if (host.Freezer == null) throw new InvalidOperationException("freezer-unavailable");
                var freezeId = action["freezeId"].Value;
                var objectId = action["objectId"].Value;
                var target = String.IsNullOrEmpty(objectId) || host.Resolve == null ? null : host.Resolve(objectId);
                var path = NormalizePath(action);
                var all = action["all"].AsBool;
                int removed = host.Freezer.RemoveMatching(freezeId, objectId, path, all, target);
                return new JSONObject { ["state"] = "verified", ["removed"] = removed, ["activeCount"] = host.Freezer.Count };
            }

            if (type == "hook")
            {
                if (host.ResolveHookTarget == null) throw new InvalidOperationException("hook-resolver-unavailable");
                var hookArgs = new JSONObject
                {
                    ["objectId"] = action["objectId"].Value ?? "",
                    ["methodId"] = action["methodId"].Value ?? "",
                    ["enabled"] = action["enabled"] == null || action["enabled"].IsNull ? true : action["enabled"].AsBool
                };
                if (action["returnValue"] != null && !action["returnValue"].IsNull)
                    hookArgs["returnValue"] = action["returnValue"];
                var res = MethodHooks.Set(hookArgs, host.ResolveHookTarget);
                if (res["state"].Value == "not-executed") return res;
                res["state"] = "verified";
                return res;
            }

            if (type == "noclip")
            {
                if (host.Noclip == null) throw new InvalidOperationException("noclip-unavailable");
                var objectId = action["objectId"].Value ?? "";
                bool enabled = action["enabled"] == null || action["enabled"].IsNull ? true : action["enabled"].AsBool;
                var target = String.IsNullOrEmpty(objectId) || host.Resolve == null ? null : host.Resolve(objectId);
                return host.Noclip.Set(objectId, target, enabled, host);
            }

            if (type == "teleport")
            {
                if (host.Teleport == null) throw new InvalidOperationException("teleport-unavailable");
                var objectId = action["objectId"].Value ?? "";
                var target = host.Resolve == null ? null : host.Resolve(objectId);
                var destId = action["targetObjectId"].Value;
                if (!String.IsNullOrEmpty(destId))
                {
                    var dest = host.Resolve == null ? null : host.Resolve(destId);
                    var offset = action["offset"];
                    float ox = offset != null && offset["x"] != null ? offset["x"].AsFloat : 0f;
                    float oy = offset != null && offset["y"] != null ? offset["y"].AsFloat : 0f;
                    float oz = offset != null && offset["z"] != null ? offset["z"].AsFloat : 0f;
                    return host.Teleport.TeleportToTarget(objectId, target, destId, dest, ox, oy, oz, host);
                }
                var pos = action["position"] != null && action["position"].IsObject ? action["position"] : action;
                if (pos["x"] == null || pos["y"] == null || pos["z"] == null)
                    throw new InvalidOperationException("teleport-position-required");
                return host.Teleport.Teleport(objectId, target, pos["x"].AsFloat, pos["y"].AsFloat, pos["z"].AsFloat, host);
            }

            if (type == "teleport-back")
            {
                if (host.Teleport == null) throw new InvalidOperationException("teleport-unavailable");
                return host.Teleport.TeleportBack(action["objectId"].Value, host);
            }

            if (type == "clear-all")
            {
                int freezesBefore = host.Freezer != null ? host.Freezer.Count : 0;
                int noclipRestored = host.Noclip != null ? host.Noclip.ClearAll(host) : 0;
                int hooksBefore = MethodHooks.List()["hooks"].Count;
                if (host.Freezer != null) host.Freezer.ClearAll();
                if (host.Teleport != null) host.Teleport.ClearAll();
                MethodHooks.ClearAll();
                return new JSONObject
                {
                    ["state"] = "verified",
                    ["clearedFreezes"] = freezesBefore,
                    ["restoredNoclipProperties"] = noclipRestored,
                    ["clearedHooks"] = hooksBefore
                };
            }

            throw new InvalidOperationException("unknown-cheat-action:" + type);
        }

        private static JSONArray NormalizePath(JSONNode action)
        {
            if (action["path"] != null && action["path"].IsArray && action["path"].Count > 0)
                return action["path"].AsArray;
            if (!String.IsNullOrEmpty(action["member"].Value))
            {
                var arr = new JSONArray();
                arr.Add(action["member"].Value);
                return arr;
            }
            return null;
        }

        private static JSONNode NormalizeWriteValue(JSONNode node)
        {
            if (node == null) throw new InvalidOperationException("value-required");
            if (node.IsObject && (node["text"] != null || node["null"] != null || node["objectId"] != null))
                return node;
            if (node.IsNull) return new JSONObject { ["null"] = true };
            return new JSONObject { ["text"] = node.Value };
        }

        private static void MergeInto(JSONObject target, JSONNode source)
        {
            if (source == null || !source.IsObject) return;
            foreach (var kv in source.AsObject)
                target[kv.Key] = kv.Value;
        }
    }
}
