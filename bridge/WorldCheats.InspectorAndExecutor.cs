using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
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
