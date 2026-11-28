using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    // Mono / IL2CPP 双运行时共用每帧数值冻结器（零 UnityEngine 编译期引用）：
    // 在 Update() 中紧跟 GameSpeed 执行；每帧先检查 IsAlive，遇切场景或已销毁对象安全清理，绝不抛异常。
    public sealed class ValueFreeze
    {
        private enum FreezeMode { Exact, Min, Max }

        private sealed class FreezeEntry
        {
            public string FreezeId;
            public string ObjectId;
            public object Root;
            public string TargetTypeName;
            public JSONArray Path;
            public string PathKey;
            public FreezeMode Mode;
            public string ModeName;
            public Type LeafType;
            public object TargetValue;
            public string TargetText;
            public bool IsFloat;
            public double TargetDouble;
            public decimal TargetDecimal;
        }

        private const BindingFlags MemberFlags = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        private readonly object _gate = new object();
        private readonly List<FreezeEntry> _entries = new List<FreezeEntry>();
        private int _seq;

        public Func<object, bool> IsAlive = value => value != null;
        public Func<object, object> Project = value => value;
        public Func<object, object, bool> SameObject = (a, b) => ReferenceEquals(a, b);

        public bool Active
        {
            get { lock (_gate) return _entries.Count > 0; }
        }

        public int Count
        {
            get { lock (_gate) return _entries.Count; }
        }

        public JSONObject Add(string objectId, object target, JSONArray path, string modeText, JSONNode valueNode)
        {
            if (target == null) throw new InvalidOperationException("stale-reference");
            if (!(target is Type))
            {
                target = Project(target);
                if (target == null || !IsAlive(target)) throw new InvalidOperationException("stale-reference");
            }
            if (path == null || path.Count == 0) throw new InvalidOperationException("member-path-required");

            var modeName = String.IsNullOrEmpty(modeText) ? "exact" : modeText.Trim().ToLowerInvariant();
            FreezeMode mode;
            if (modeName == "exact") mode = FreezeMode.Exact;
            else if (modeName == "min") mode = FreezeMode.Min;
            else if (modeName == "max") mode = FreezeMode.Max;
            else throw new InvalidOperationException("unknown-freeze-mode:" + modeName);

            var pathCopy = JSON.Parse(path.ToString()).AsArray;
            var pathKey = pathCopy.ToString();

            object before;
            Type declaredType;
            List<object> chain;
            ResolveChain(target, pathCopy, out chain, out before, out declaredType);

            var leafParent = chain[chain.Count - 1];
            var leafStep = pathCopy[pathCopy.Count - 1];
            EnsureWritable(leafParent, leafStep);
            for (int i = pathCopy.Count - 2; i >= 0 && MustWriteBack(chain[i + 1]); --i)
                EnsureWritable(chain[i], pathCopy[i]);

            var actualType = (declaredType == typeof(object) || declaredType.FullName == "Il2CppSystem.Object") && before != null
                ? before.GetType()
                : declaredType;
            var desired = ConvertValue(valueNode, actualType);
            bool isNumeric = IsNumericType(actualType);
            if ((mode == FreezeMode.Min || mode == FreezeMode.Max) && !isNumeric)
                throw new InvalidOperationException("freeze-mode-requires-numeric");

            var entry = new FreezeEntry
            {
                ObjectId = objectId ?? "",
                Root = target,
                TargetTypeName = (target as Type ?? target.GetType()).FullName ?? "",
                Path = pathCopy,
                PathKey = pathKey,
                Mode = mode,
                ModeName = modeName,
                LeafType = actualType,
                TargetValue = desired,
                TargetText = FormatValue(desired),
                IsFloat = actualType == typeof(float) || actualType == typeof(double)
            };
            if (isNumeric)
            {
                if (entry.IsFloat) entry.TargetDouble = Convert.ToDouble(desired, CultureInfo.InvariantCulture);
                else entry.TargetDecimal = Convert.ToDecimal(desired, CultureInfo.InvariantCulture);
            }

            // 立刻执行一次，确保同帧即生效并校验读回
            bool wrote = EnforceEntry(entry, out before, out object after);

            lock (_gate)
            {
                FreezeEntry existing = null;
                for (int i = 0; i < _entries.Count; ++i)
                {
                    if (_entries[i].PathKey != entry.PathKey) continue;
                    bool sameTarget = IsAliveRoot(_entries[i].Root) && SameObject(_entries[i].Root, target);
                    bool sameId = !String.IsNullOrEmpty(entry.ObjectId) && _entries[i].ObjectId == entry.ObjectId;
                    if (sameTarget || sameId)
                    {
                        existing = _entries[i];
                        entry.FreezeId = existing.FreezeId;
                        _entries[i] = entry;
                        break;
                    }
                }
                if (existing == null)
                {
                    entry.FreezeId = "fz-" + (++_seq);
                    _entries.Add(entry);
                }
            }

            bool verified = !NeedsWrite(entry, after);
            return new JSONObject
            {
                ["freezeId"] = entry.FreezeId,
                ["objectId"] = entry.ObjectId,
                ["path"] = JSON.Parse(entry.PathKey),
                ["mode"] = entry.ModeName,
                ["target"] = entry.TargetText,
                ["before"] = FormatValue(before),
                ["after"] = FormatValue(after),
                ["wrote"] = wrote,
                ["state"] = verified ? "verified" : "executed-unverified"
            };
        }

        public bool Remove(string freezeId)
        {
            if (String.IsNullOrEmpty(freezeId)) return false;
            lock (_gate)
            {
                for (int i = 0; i < _entries.Count; ++i)
                {
                    if (_entries[i].FreezeId == freezeId)
                    {
                        _entries.RemoveAt(i);
                        return true;
                    }
                }
            }
            return false;
        }

        public int RemoveMatching(string freezeId, string objectId, JSONArray path, bool all = false, object target = null)
        {
            if (target != null && !(target is Type))
            {
                try { target = Project(target); } catch { target = null; }
                if (target != null && !IsAlive(target)) target = null;
            }
            lock (_gate)
            {
                if (all)
                {
                    int n = _entries.Count;
                    _entries.Clear();
                    return n;
                }
                if (!String.IsNullOrEmpty(freezeId))
                {
                    for (int i = 0; i < _entries.Count; ++i)
                    {
                        if (_entries[i].FreezeId == freezeId)
                        {
                            _entries.RemoveAt(i);
                            return 1;
                        }
                    }
                    return 0;
                }
                var pathKey = path != null && path.Count > 0 ? path.ToString() : null;
                bool filterByTarget = !String.IsNullOrEmpty(objectId) || target != null;
                int removed = 0;
                for (int i = _entries.Count - 1; i >= 0; --i)
                {
                    bool matchObj = !filterByTarget
                        || (target != null && IsAliveRoot(_entries[i].Root) && SameObject(_entries[i].Root, target))
                        || (!String.IsNullOrEmpty(objectId) && _entries[i].ObjectId == objectId);
                    bool matchPath = pathKey == null || _entries[i].PathKey == pathKey;
                    if (matchObj && matchPath)
                    {
                        _entries.RemoveAt(i);
                        ++removed;
                    }
                }
                return removed;
            }
        }

        private bool IsAliveRoot(object root)
        {
            return root != null && (root is Type || IsAlive(root));
        }

        // 每帧由 Update() 调用：先查存活，死对象/切场景对象安全清理，绝不抛异常。
        public int Tick()
        {
            List<FreezeEntry> snapshot;
            lock (_gate)
            {
                if (_entries.Count == 0) return 0;
                snapshot = new List<FreezeEntry>(_entries);
            }

            List<FreezeEntry> dead = null;
            int enforced = 0;

            for (int i = 0; i < snapshot.Count; ++i)
            {
                var entry = snapshot[i];
                try
                {
                    if (entry.Root == null || (!(entry.Root is Type) && !IsAlive(entry.Root)))
                    {
                        if (dead == null) dead = new List<FreezeEntry>();
                        dead.Add(entry);
                        continue;
                    }
                    object before, after;
                    if (EnforceEntry(entry, out before, out after)) ++enforced;
                }
                catch
                {
                    if (dead == null) dead = new List<FreezeEntry>();
                    dead.Add(entry);
                }
            }

            if (dead != null)
            {
                lock (_gate)
                {
                    for (int i = 0; i < dead.Count; ++i)
                        _entries.Remove(dead[i]);
                }
            }
            return enforced;
        }

        public void ClearAll()
        {
            lock (_gate) _entries.Clear();
        }

        public JSONArray List()
        {
            var rows = new JSONArray();
            lock (_gate)
            {
                for (int i = 0; i < _entries.Count; ++i)
                {
                    var e = _entries[i];
                    rows.Add(new JSONObject
                    {
                        ["freezeId"] = e.FreezeId,
                        ["objectId"] = e.ObjectId,
                        ["targetType"] = e.TargetTypeName,
                        ["path"] = JSON.Parse(e.PathKey),
                        ["mode"] = e.ModeName,
                        ["value"] = e.TargetText
                    });
                }
            }
            return rows;
        }

        private bool EnforceEntry(FreezeEntry entry, out object before, out object after)
        {
            List<object> chain;
            Type declared;
            ResolveChain(entry.Root, entry.Path, out chain, out before, out declared);
            if (!NeedsWrite(entry, before))
            {
                after = before;
                return false;
            }
            var leafParent = chain[chain.Count - 1];
            var leafStep = entry.Path[entry.Path.Count - 1];
            SetStep(leafParent, leafStep, entry.TargetValue);
            object current = leafParent;
            for (int i = entry.Path.Count - 2; i >= 0 && MustWriteBack(current); --i)
            {
                SetStep(chain[i], entry.Path[i], current);
                current = chain[i];
            }
            ResolveChain(entry.Root, entry.Path, out chain, out after, out declared);
            return true;
        }

        private static bool NeedsWrite(FreezeEntry entry, object current)
        {
            if (current == null) return entry.TargetValue != null;
            if (entry.Mode == FreezeMode.Exact)
            {
                if (entry.IsFloat)
                {
                    var cur = Convert.ToDouble(current, CultureInfo.InvariantCulture);
                    return Math.Abs(cur - entry.TargetDouble) > (entry.LeafType == typeof(float) ? 1e-5 : 1e-9);
                }
                if (IsNumericType(entry.LeafType))
                    return Convert.ToDecimal(current, CultureInfo.InvariantCulture) != entry.TargetDecimal;
                return !Equals(current, entry.TargetValue);
            }
            if (entry.IsFloat)
            {
                var cur = Convert.ToDouble(current, CultureInfo.InvariantCulture);
                return entry.Mode == FreezeMode.Min ? cur < entry.TargetDouble - 1e-5 : cur > entry.TargetDouble + 1e-5;
            }
            var curDec = Convert.ToDecimal(current, CultureInfo.InvariantCulture);
            return entry.Mode == FreezeMode.Min ? curDec < entry.TargetDecimal : curDec > entry.TargetDecimal;
        }

        private void ResolveChain(object root, JSONArray path, out List<object> chain, out object leafValue, out Type declaredType)
        {
            chain = new List<object>(path.Count) { root };
            object current = root;
            for (int i = 0; i < path.Count - 1; ++i)
            {
                current = Project(GetStep(current, path[i]));
                if (current == null || !IsAlive(current)) throw new InvalidOperationException("stale-reference");
                chain.Add(current);
            }
            var leaf = path[path.Count - 1];
            declaredType = StepType(current, leaf);
            leafValue = GetStep(current, leaf);
        }

        private static Type RuntimeType(object target) { return target as Type ?? target.GetType(); }
        private static object Instance(object target) { return target is Type ? null : target; }

        private static MemberInfo FindMember(Type type, string name)
        {
            for (var current = type; current != null; current = current.BaseType)
            {
                var field = current.GetField(name, MemberFlags | BindingFlags.DeclaredOnly);
                if (field != null) return field;
                var prop = current.GetProperty(name, MemberFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.GetIndexParameters().Length == 0) return prop;
            }
            throw new MissingMemberException(type.FullName, name);
        }

        private static PropertyInfo FindIndexer(Type type)
        {
            foreach (var p in type.GetProperties(MemberFlags))
                if (p.Name == "Item" && p.GetIndexParameters().Length == 1) return p;
            return null;
        }

        private static Type StepType(object parent, JSONNode step)
        {
            if (step.IsString)
            {
                var member = FindMember(RuntimeType(parent), step.Value);
                return member is FieldInfo ? ((FieldInfo)member).FieldType : ((PropertyInfo)member).PropertyType;
            }
            var type = parent.GetType();
            if (type.IsArray) return type.GetElementType();
            var indexer = FindIndexer(type);
            return indexer == null ? typeof(object) : indexer.PropertyType;
        }

        private static void EnsureWritable(object parent, JSONNode step)
        {
            if (step.IsString)
            {
                var member = FindMember(RuntimeType(parent), step.Value);
                var field = member as FieldInfo;
                if (field != null)
                {
                    if (field.IsInitOnly || field.IsLiteral) throw new InvalidOperationException("readonly-member");
                    return;
                }
                if (!((PropertyInfo)member).CanWrite) throw new InvalidOperationException("readonly-member");
                return;
            }
            var type = parent.GetType();
            if (type.IsArray) return;
            var indexer = FindIndexer(type);
            if (indexer != null && !indexer.CanWrite) throw new InvalidOperationException("readonly-member");
        }

        private static object GetStep(object parent, JSONNode step)
        {
            if (parent == null) throw new InvalidOperationException("null-parent");
            if (step.IsString)
            {
                var member = FindMember(RuntimeType(parent), step.Value);
                var field = member as FieldInfo;
                return field != null ? field.GetValue(Instance(parent)) : ((PropertyInfo)member).GetValue(Instance(parent), null);
            }
            if (step["key"] != null)
            {
                var dict = parent as IDictionary;
                if (dict != null)
                {
                    var k = ConvertKey(parent, step["key"]);
                    if (!dict.Contains(k)) throw new InvalidOperationException("missing-key");
                    return dict[k];
                }
                var indexer = FindIndexer(parent.GetType());
                if (indexer == null) throw new InvalidOperationException("unsupported-dictionary");
                var keyObj = ConvertValue(step["key"], indexer.GetIndexParameters()[0].ParameterType);
                return indexer.GetValue(parent, new[] { keyObj });
            }
            var list = parent as IList;
            int idx = step["index"].AsInt;
            if (list != null)
            {
                if (idx < 0 || idx >= list.Count) throw new InvalidOperationException("index-out-of-range");
                return list[idx];
            }
            var listIndexer = FindIndexer(parent.GetType());
            if (listIndexer == null) throw new InvalidOperationException("unsupported-list");
            return listIndexer.GetValue(parent, new object[] { idx });
        }

        private static void SetStep(object parent, JSONNode step, object value)
        {
            if (step.IsString)
            {
                var member = FindMember(RuntimeType(parent), step.Value);
                var field = member as FieldInfo;
                if (field != null) field.SetValue(Instance(parent), value);
                else ((PropertyInfo)member).SetValue(Instance(parent), value, null);
                return;
            }
            if (step["key"] != null)
            {
                var dict = parent as IDictionary;
                if (dict != null)
                {
                    var k = ConvertKey(parent, step["key"]);
                    if (!dict.Contains(k)) throw new InvalidOperationException("missing-key");
                    dict[k] = value;
                    return;
                }
                var indexer = FindIndexer(parent.GetType());
                if (indexer == null) throw new InvalidOperationException("unsupported-dictionary");
                var keyObj = ConvertValue(step["key"], indexer.GetIndexParameters()[0].ParameterType);
                indexer.SetValue(parent, value, new[] { keyObj });
                return;
            }
            var list = parent as IList;
            int idx = step["index"].AsInt;
            if (list != null)
            {
                if (idx < 0 || idx >= list.Count) throw new InvalidOperationException("index-out-of-range");
                list[idx] = value;
                return;
            }
            var listIndexer = FindIndexer(parent.GetType());
            if (listIndexer == null) throw new InvalidOperationException("unsupported-list");
            listIndexer.SetValue(parent, value, new object[] { idx });
        }

        private static object ConvertKey(object dictObj, JSONNode keyNode)
        {
            foreach (var iface in dictObj.GetType().GetInterfaces())
            {
                if (iface.IsGenericType && iface.GetGenericTypeDefinition() == typeof(IDictionary<,>))
                    return ConvertValue(keyNode, iface.GetGenericArguments()[0]);
            }
            return keyNode.IsObject && keyNode["text"] != null ? keyNode["text"].Value : keyNode.Value;
        }

        private static object ConvertValue(JSONNode node, Type target)
        {
            if (node == null) throw new InvalidCastException("value-required");
            if (node.IsNull || (node.IsObject && node["null"].AsBool))
            {
                if (target.IsValueType && Nullable.GetUnderlyingType(target) == null)
                    throw new InvalidCastException("null-for-value-type");
                return null;
            }
            var actual = Nullable.GetUnderlyingType(target) ?? target;
            string text = node.IsObject && node["text"] != null ? node["text"].Value : node.Value;
            if (actual == typeof(string)) return text ?? "";
            if (actual == typeof(bool))
            {
                if (node.IsBoolean) return node.AsBool;
                if (text == "1") return true;
                if (text == "0") return false;
                return Boolean.Parse(text);
            }
            if (actual.IsEnum) return Enum.Parse(actual, text, false);
            if (actual == typeof(decimal)) return NumericValue.ParseDecimalExact(text);
            if (!actual.IsPrimitive) throw new InvalidCastException("unsupported-value-type");
            return Convert.ChangeType(text, actual, CultureInfo.InvariantCulture);
        }

        private static bool MustWriteBack(object value)
        {
            if (value == null) return false;
            var t = value.GetType();
            return t.IsValueType || t.Namespace == "Il2CppInterop.Runtime.InteropTypes.Arrays";
        }

        private static bool IsNumericType(Type type)
        {
            var t = Nullable.GetUnderlyingType(type) ?? type;
            return t == typeof(byte) || t == typeof(sbyte) || t == typeof(short) || t == typeof(ushort)
                || t == typeof(int) || t == typeof(uint) || t == typeof(long) || t == typeof(ulong)
                || t == typeof(float) || t == typeof(double) || t == typeof(decimal);
        }

        private static string FormatValue(object value)
        {
            return value == null ? "null" : Convert.ToString(value, CultureInfo.InvariantCulture);
        }
    }
}
