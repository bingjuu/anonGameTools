using System;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    // 实时去马赛克批量执行器（7 种模式 + 读回校验 + 会话级 Undo 栈）
    public static class LiveDemosaic
    {
        private sealed class UndoEntry
        {
            public string Mode;
            public string ObjectId;
            public object Target;
            public Action<MosaicHost> Undo;
            public Func<MosaicHost, bool> VerifyUndo;
        }

        private sealed class UndoBatch
        {
            public string BatchId;
            public readonly List<UndoEntry> Entries = new List<UndoEntry>();
        }

        private static readonly object Gate = new object();
        private static readonly List<UndoBatch> UndoStack = new List<UndoBatch>();
        private static int _batchSeq;

        public static int UndoStackDepth
        {
            get { lock (Gate) return UndoStack.Count; }
        }

        public static void ClearUndoHistory()
        {
            lock (Gate) UndoStack.Clear();
        }

        public static JSONNode Apply(JSONNode args, MosaicHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            var actions = args == null ? null : args["actions"].AsArray;
            if (actions == null || actions.Count == 0)
                return new JSONObject { ["state"] = "not-executed", ["error"] = "actions-required", ["applied"] = 0, ["verified"] = 0, ["failed"] = 0 };

            int seq;
            lock (Gate) seq = ++_batchSeq;
            var batch = new UndoBatch { BatchId = "batch-" + seq };
            var results = new JSONArray();
            int applied = 0, verified = 0, failed = 0;

            for (int i = 0; i < actions.Count; ++i)
            {
                var action = actions[i];
                var mode = (action["mode"].Value ?? "").Trim();
                var objectId = action["objectId"].Value ?? "";
                var row = new JSONObject { ["index"] = i, ["mode"] = mode, ["objectId"] = objectId };

                try
                {
                    var target = host.Resolve == null ? null : host.Resolve(objectId);
                    if (target == null || !host.IsAlive(target))
                    {
                        row["state"] = "not-executed";
                        row["error"] = "stale-reference";
                        ++failed;
                        results.Add(row);
                        continue;
                    }
                    target = host.Project(target);

                    UndoEntry undo;
                    bool ok = ExecuteOne(mode, target, objectId, action, host, row, out undo);
                    ++applied;
                    if (ok) { row["state"] = "verified"; ++verified; }
                    else { row["state"] = "executed-unverified"; }
                    if (undo != null) batch.Entries.Add(undo);
                }
                catch (Exception error)
                {
                    row["state"] = "not-executed";
                    row["error"] = (error.InnerException ?? error).Message;
                    ++failed;
                }
                results.Add(row);
            }

            int depth;
            lock (Gate)
            {
                if (batch.Entries.Count > 0) UndoStack.Add(batch);
                depth = UndoStack.Count;
            }

            string overall;
            if (applied == 0) overall = "not-executed";
            else if (failed == 0 && verified == applied) overall = "verified";
            else if (verified > 0) overall = "partial";
            else overall = "executed-unverified";

            return new JSONObject
            {
                ["batchId"] = batch.Entries.Count > 0 ? batch.BatchId : "",
                ["state"] = overall,
                ["applied"] = applied,
                ["verified"] = verified,
                ["failed"] = failed,
                ["results"] = results,
                ["undoStackDepth"] = depth
            };
        }

        public static JSONNode RevertRequest(JSONNode args, MosaicHost host)
        {
            if (args != null && args["all"].AsBool) return RevertAll(host);
            var batchId = args == null ? null : args["batchId"].Value;
            return Revert(batchId, host);
        }

        public static JSONNode Revert(string batchId, MosaicHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            UndoBatch batch = null;
            lock (Gate)
            {
                if (UndoStack.Count == 0)
                    return new JSONObject { ["state"] = "not-executed", ["error"] = "nothing-to-revert", ["reverted"] = 0, ["undoStackDepth"] = 0 };
                if (String.IsNullOrEmpty(batchId))
                {
                    batch = UndoStack[UndoStack.Count - 1];
                    UndoStack.RemoveAt(UndoStack.Count - 1);
                }
                else
                {
                    for (int i = UndoStack.Count - 1; i >= 0; --i)
                    {
                        if (UndoStack[i].BatchId == batchId)
                        {
                            batch = UndoStack[i];
                            UndoStack.RemoveAt(i);
                            break;
                        }
                    }
                    if (batch == null)
                        return new JSONObject { ["state"] = "not-executed", ["error"] = "batch-not-found", ["reverted"] = 0, ["undoStackDepth"] = UndoStack.Count };
                }
            }
            return RunRevertBatches(new List<UndoBatch> { batch }, host);
        }

        public static JSONNode RevertAll(MosaicHost host)
        {
            if (host == null) throw new ArgumentNullException("host");
            List<UndoBatch> batches;
            lock (Gate)
            {
                if (UndoStack.Count == 0)
                    return new JSONObject { ["state"] = "not-executed", ["error"] = "nothing-to-revert", ["reverted"] = 0, ["undoStackDepth"] = 0 };
                batches = new List<UndoBatch>(UndoStack);
                UndoStack.Clear();
            }
            batches.Reverse();
            return RunRevertBatches(batches, host);
        }

        private static JSONNode RunRevertBatches(List<UndoBatch> batches, MosaicHost host)
        {
            var revertedBatches = new JSONArray();
            var results = new JSONArray();
            int reverted = 0, failed = 0;

            for (int b = 0; b < batches.Count; ++b)
            {
                var batch = batches[b];
                revertedBatches.Add(batch.BatchId);
                for (int i = batch.Entries.Count - 1; i >= 0; --i)
                {
                    var entry = batch.Entries[i];
                    var row = new JSONObject { ["batchId"] = batch.BatchId, ["mode"] = entry.Mode, ["objectId"] = entry.ObjectId };
                    try
                    {
                        if (!host.IsAlive(entry.Target))
                        {
                            row["state"] = "stale";
                            row["error"] = "target-destroyed";
                            ++failed;
                        }
                        else
                        {
                            entry.Undo(host);
                            bool ok = entry.VerifyUndo == null || entry.VerifyUndo(host);
                            row["state"] = ok ? "verified" : "executed-unverified";
                            ++reverted;
                        }
                    }
                    catch (Exception error)
                    {
                        row["state"] = "failed";
                        row["error"] = (error.InnerException ?? error).Message;
                        ++failed;
                    }
                    results.Add(row);
                }
            }

            return new JSONObject
            {
                ["state"] = "completed",
                ["revertedBatches"] = revertedBatches,
                ["reverted"] = reverted,
                ["failed"] = failed,
                ["results"] = results,
                ["undoStackDepth"] = UndoStackDepth
            };
        }

        private static bool ExecuteOne(string mode, object target, string objectId, JSONNode action, MosaicHost host,
            JSONObject row, out UndoEntry undo)
        {
            undo = null;
            if (mode == "disable-renderer" || mode == "disable-camera-effect")
            {
                object beforeObj;
                if (!MosaicReflect.TryGetMember(target, "enabled", out beforeObj) || !(beforeObj is bool))
                    throw new InvalidOperationException("enabled-member-missing");
                bool before = (bool)beforeObj;
                if (!MosaicReflect.SetMember(target, "enabled", false))
                    throw new InvalidOperationException("enabled-not-writable");
                bool after = MosaicReflect.GetBool(target, "enabled", true);
                row["before"] = before ? "True" : "False";
                row["after"] = after ? "True" : "False";
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = target,
                    Undo = h => MosaicReflect.SetMember(target, "enabled", before),
                    VerifyUndo = h => MosaicReflect.GetBool(target, "enabled", !before) == before
                };
                return !after;
            }

            if (mode == "disable-object")
            {
                var go = MosaicReflect.GetGameObject(target);
                if (go == null || !host.IsAlive(go)) throw new InvalidOperationException("gameobject-missing");
                var setActive = go.GetType().GetMethod("SetActive", MosaicReflect.InstanceFlags, null, new[] { typeof(bool) }, null);
                if (setActive == null || !UnsafeInteropGuard.IsSafe(setActive)) throw new InvalidOperationException("setactive-missing");
                bool before = MosaicReflect.GetBool(go, "activeSelf", true);
                object ignored;
                if (!UnsafeInteropGuard.TryInvoke(setActive, go, new object[] { false }, out ignored))
                    throw new InvalidOperationException("setactive-missing");
                bool after = MosaicReflect.GetBool(go, "activeSelf", true);
                row["before"] = before ? "True" : "False";
                row["after"] = after ? "True" : "False";
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = go,
                    Undo = h => { object u; UnsafeInteropGuard.TryInvoke(setActive, go, new object[] { before }, out u); },
                    VerifyUndo = h => MosaicReflect.GetBool(go, "activeSelf", !before) == before
                };
                return !after;
            }

            if (mode == "transparent-slot")
            {
                int slot = action["materialIndex"] != null ? action["materialIndex"].AsInt
                    : (action["slot"] != null ? action["slot"].AsInt : 0);
                object rawMats;
                bool hasShared = MosaicReflect.TryGetMember(target, "sharedMaterials", out rawMats);
                if (hasShared && rawMats != null)
                {
                    int count = MosaicReflect.CollectionCount(rawMats);
                    if (slot < 0 || slot >= count) throw new InvalidOperationException("material-index-out-of-range");
                    var prevMat = MosaicReflect.GetIndexed(rawMats, slot);
                    var prevAlive = prevMat != null && host.IsAlive(prevMat);
                    var beforeName = prevAlive ? MosaicReflect.GetString(prevMat, "name") : "";
                    var transMat = host.CreateTransparentMaterial == null ? null : host.CreateTransparentMaterial(prevAlive ? prevMat : null);
                    if (transMat == null || !host.IsAlive(transMat)) throw new InvalidOperationException("transparent-material-unavailable");

                    WriteMaterialSlot(target, rawMats, slot, transMat);

                    object afterRaw;
                    MosaicReflect.TryGetMember(target, "sharedMaterials", out afterRaw);
                    var afterMat = afterRaw == null ? null : MosaicReflect.GetIndexed(afterRaw, slot);
                    var afterAlive = afterMat != null && host.IsAlive(afterMat);
                    row["materialIndex"] = slot;
                    row["before"] = beforeName;
                    row["after"] = afterAlive ? MosaicReflect.GetString(afterMat, "name") : "";
                    undo = new UndoEntry
                    {
                        Mode = mode, ObjectId = objectId, Target = target,
                        Undo = h => {
                            object cur;
                            if (MosaicReflect.TryGetMember(target, "sharedMaterials", out cur) && cur != null
                                && slot < MosaicReflect.CollectionCount(cur))
                                WriteMaterialSlot(target, cur, slot, prevMat);
                        },
                        VerifyUndo = h => {
                            object cur;
                            if (!MosaicReflect.TryGetMember(target, "sharedMaterials", out cur) || cur == null || slot >= MosaicReflect.CollectionCount(cur)) return false;
                            return h.SameObject(MosaicReflect.GetIndexed(cur, slot), prevMat);
                        }
                    };
                    return afterAlive && host.SameObject(afterMat, transMat);
                }
                else
                {
                    var prevMat = MosaicReflect.GetMember(target, "material");
                    var prevAlive = prevMat != null && host.IsAlive(prevMat);
                    var beforeName = prevAlive ? MosaicReflect.GetString(prevMat, "name") : "";
                    var transMat = host.CreateTransparentMaterial == null ? null : host.CreateTransparentMaterial(prevAlive ? prevMat : null);
                    if (transMat == null || !host.IsAlive(transMat)) throw new InvalidOperationException("transparent-material-unavailable");
                    if (!MosaicReflect.SetMember(target, "material", transMat))
                        throw new InvalidOperationException("material-not-writable");
                    var afterMat = MosaicReflect.GetMember(target, "material");
                    var afterAlive = afterMat != null && host.IsAlive(afterMat);
                    row["before"] = beforeName;
                    row["after"] = afterAlive ? MosaicReflect.GetString(afterMat, "name") : "";
                    undo = new UndoEntry
                    {
                        Mode = mode, ObjectId = objectId, Target = target,
                        Undo = h => MosaicReflect.SetMember(target, "material", prevMat),
                        VerifyUndo = h => h.SameObject(MosaicReflect.GetMember(target, "material"), prevMat)
                    };
                    return afterAlive && host.SameObject(afterMat, transMat);
                }
            }

            if (mode == "zero-shader-prop")
            {
                var propName = (action["property"].Value ?? "").Trim();
                if (propName.Length == 0) throw new InvalidOperationException("property-required");
                float targetVal = action["value"] != null && !action["value"].IsNull ? action["value"].AsFloat : 0f;
                var mat = ResolveMaterial(target, action, propName, null, host);
                if (mat == null) throw new InvalidOperationException("material-not-found");
                if (!MosaicReflect.HasProperty(mat, propName)) throw new InvalidOperationException("shader-property-not-found");
                float before = MosaicReflect.GetFloat(mat, propName);
                MosaicReflect.SetFloat(mat, propName, targetVal);
                float after = MosaicReflect.GetFloat(mat, propName);
                row["property"] = propName;
                row["before"] = before.ToString(CultureInfo.InvariantCulture);
                row["after"] = after.ToString(CultureInfo.InvariantCulture);
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = mat,
                    Undo = h => MosaicReflect.SetFloat(mat, propName, before),
                    VerifyUndo = h => Math.Abs(MosaicReflect.GetFloat(mat, propName) - before) < 1e-4f
                };
                return Math.Abs(after - targetVal) < 1e-4f;
            }

            if (mode == "disable-keyword")
            {
                var keyword = (action["keyword"].Value ?? "").Trim();
                if (keyword.Length == 0) throw new InvalidOperationException("keyword-required");
                var mat = ResolveMaterial(target, action, null, keyword, host);
                if (mat == null) throw new InvalidOperationException("material-not-found");
                bool before = MosaicReflect.IsKeywordEnabled(mat, keyword);
                MosaicReflect.DisableKeyword(mat, keyword);
                bool after = MosaicReflect.IsKeywordEnabled(mat, keyword);
                row["keyword"] = keyword;
                row["before"] = before ? "True" : "False";
                row["after"] = after ? "True" : "False";
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = mat,
                    Undo = h => { if (before) MosaicReflect.EnableKeyword(mat, keyword); else MosaicReflect.DisableKeyword(mat, keyword); },
                    VerifyUndo = h => MosaicReflect.IsKeywordEnabled(mat, keyword) == before
                };
                return !after;
            }

            if (mode == "set-switch")
            {
                var memberName = (action["member"].Value ?? "").Trim();
                if (memberName.Length == 0) throw new InvalidOperationException("member-required");
                MemberInfo member = FindHierarchyMember(target.GetType(), memberName);
                if (member == null) throw new InvalidOperationException("member-not-found");
                var field = member as FieldInfo;
                var prop = member as PropertyInfo;
                if (field != null && (field.IsInitOnly || field.IsLiteral)) throw new InvalidOperationException("readonly-member");
                if (prop != null && !prop.CanWrite) throw new InvalidOperationException("readonly-member");
                if (prop != null && !UnsafeInteropGuard.IsSafeProperty(prop, true, true)) throw new InvalidOperationException("unsafe-interop-member");

                var declaredType = field != null ? field.FieldType : prop.PropertyType;
                object before;
                if (field != null) before = field.GetValue(target);
                else if (!UnsafeInteropGuard.TryGetPropertyValue(prop, target, null, out before)) throw new InvalidOperationException("unsafe-interop-member");
                object desired = ConvertSwitchValue(action["value"], declaredType);

                if (field != null) field.SetValue(target, desired);
                else if (!UnsafeInteropGuard.TrySetPropertyValue(prop, target, desired, null)) throw new InvalidOperationException("unsafe-interop-member");

                object after;
                if (field != null) after = field.GetValue(target);
                else if (!UnsafeInteropGuard.TryGetPropertyValue(prop, target, null, out after)) throw new InvalidOperationException("unsafe-interop-member");
                row["member"] = memberName;
                row["before"] = before == null ? "null" : Convert.ToString(before, CultureInfo.InvariantCulture);
                row["after"] = after == null ? "null" : Convert.ToString(after, CultureInfo.InvariantCulture);
                undo = new UndoEntry
                {
                    Mode = mode, ObjectId = objectId, Target = target,
                    Undo = h => { if (field != null) field.SetValue(target, before); else UnsafeInteropGuard.TrySetPropertyValue(prop, target, before, null); },
                    VerifyUndo = h => {
                        object curVal;
                        if (field != null) curVal = field.GetValue(target);
                        else if (!UnsafeInteropGuard.TryGetPropertyValue(prop, target, null, out curVal)) return false;
                        return ValuesEqual(curVal, before);
                    }
                };
                return ValuesEqual(after, desired);
            }

            throw new InvalidOperationException("unknown-demosaic-mode:" + mode);
        }

        private static void WriteMaterialSlot(object renderer, object rawMats, int slot, object newMat)
        {
            var arr = rawMats as Array;
            if (arr != null)
            {
                var copy = (Array)arr.Clone();
                copy.SetValue(newMat, slot);
                if (!MosaicReflect.SetMember(renderer, "sharedMaterials", copy))
                    throw new InvalidOperationException("shared-materials-not-writable");
            }
            else
            {
                if (!MosaicReflect.SetIndexed(rawMats, slot, newMat))
                    throw new InvalidOperationException("material-slot-not-writable");
                if (!MosaicReflect.SetMember(renderer, "sharedMaterials", rawMats))
                    throw new InvalidOperationException("shared-materials-not-writable");
            }
        }

        private static object ResolveMaterial(object target, JSONNode action, string requiredProp, string preferredKeyword, MosaicHost host)
        {
            if (target == null || !host.IsAlive(target)) return null;
            // Direct Material target
            if (target.GetType().GetMethod("HasProperty", MosaicReflect.InstanceFlags, null, new[] { typeof(string) }, null) != null
                || target.GetType().GetMethod("DisableKeyword", MosaicReflect.InstanceFlags, null, new[] { typeof(string) }, null) != null)
                return target;

            object rawMats;
            bool hasShared = MosaicReflect.TryGetMember(target, "sharedMaterials", out rawMats);
            var mats = MosaicReflect.ReadMaterialList(target, hasShared, out rawMats);
            if (mats.Count == 0) return null;

            bool explicitIdx = action["materialIndex"] != null || action["slot"] != null;
            if (explicitIdx)
            {
                int idx = action["materialIndex"] != null ? action["materialIndex"].AsInt : action["slot"].AsInt;
                return idx >= 0 && idx < mats.Count && mats[idx] != null && host.IsAlive(mats[idx]) ? mats[idx] : null;
            }
            if (!String.IsNullOrEmpty(requiredProp))
            {
                for (int i = 0; i < mats.Count; ++i)
                    if (mats[i] != null && host.IsAlive(mats[i]) && MosaicReflect.HasProperty(mats[i], requiredProp)) return mats[i];
            }
            if (!String.IsNullOrEmpty(preferredKeyword))
            {
                for (int i = 0; i < mats.Count; ++i)
                    if (mats[i] != null && host.IsAlive(mats[i]) && MosaicReflect.IsKeywordEnabled(mats[i], preferredKeyword)) return mats[i];
            }
            for (int i = 0; i < mats.Count; ++i)
                if (mats[i] != null && host.IsAlive(mats[i])) return mats[i];
            return null;
        }

        private static MemberInfo FindHierarchyMember(Type type, string name)
        {
            var members = TypeSearch.CollectHierarchyMembers(type, false);
            for (int i = 0; i < members.Count; ++i)
            {
                var m = members[i];
                if ((m is FieldInfo || (m is PropertyInfo && ((PropertyInfo)m).GetIndexParameters().Length == 0))
                    && StringComparer.Ordinal.Equals(m.Name, name))
                    return m;
            }
            return null;
        }

        private static object ConvertSwitchValue(JSONNode node, Type targetType)
        {
            var actual = Nullable.GetUnderlyingType(targetType) ?? targetType;
            if (node == null || node.IsNull)
            {
                if (actual == typeof(bool)) return false;
                if (actual.IsPrimitive) return Convert.ChangeType(0, actual, CultureInfo.InvariantCulture);
                return null;
            }
            string text = node.IsObject && node["text"] != null ? node["text"].Value : node.Value;
            if (actual == typeof(bool))
            {
                if (node.IsBoolean) return node.AsBool;
                if (text == "0") return false;
                if (text == "1") return true;
                return Boolean.Parse(text);
            }
            if (actual.IsEnum) return Enum.Parse(actual, text, true);
            if (actual == typeof(string)) return text;
            return Convert.ChangeType(text, actual, CultureInfo.InvariantCulture);
        }

        private static bool ValuesEqual(object a, object b)
        {
            if (a == null || b == null) return a == b;
            if (a is float && b is float) return Math.Abs((float)a - (float)b) < 1e-4f;
            if (a is double && b is double) return Math.Abs((double)a - (double)b) < 1e-6;
            return Equals(a, b);
        }
    }
}
