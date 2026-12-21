using System;
using System.Collections.Generic;
using System.Globalization;
using SimpleJSON;

namespace UnityTools
{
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
                    if (warp != null && warp.GetParameters().Length == 1 && UnsafeInteropGuard.IsSafe(warp))
                    {
                        var paramType = warp.GetParameters()[0].ParameterType;
                        var warpArg = paramType.IsInstanceOfType(targetVec) ? targetVec : WorldReflect.MakeVector(paramType, x, y, z);
                        object ignored;
                        try { if (UnsafeInteropGuard.TryInvoke(warp, agent, new[] { warpArg }, out ignored)) navWarped = true; } catch { }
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
}
