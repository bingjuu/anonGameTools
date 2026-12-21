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
        public delegate bool NativeTryRead(object target, MemberInfo member, out object value);
        public delegate bool NativeTryWrite(object target, MemberInfo member, object value);

        private enum FreezeMode { Exact, Min, Max }
        private enum StepKind { Member, DictKey, ListIndex }
        private enum LeafKind { Other, Int32, Int64, Single, Double, Bool, OtherNumeric }

        private sealed class ResolvedStep
        {
            public StepKind Kind;
            public string MemberName;
            public JSONNode KeyNode;
            public int Index;

            public Type CachedParentType;
            public MemberInfo CachedMember;
            public FieldInfo CachedField;
            public PropertyInfo CachedProperty;
            public PropertyInfo CachedIndexer;
            public bool CachedIsIDictionary;
            public bool CachedIsIList;
            public object CachedKey;
            public object[] CachedArgs;
            public Type CachedDeclaredType;
        }

        private sealed class FreezeEntry
        {
            public int EntryIndex = -1;
            public string FreezeId;
            public string ObjectId;
            public object Root;
            public string TargetTypeName;
            public string PathKey;
            public ResolvedStep[] Steps;
            public object[] Chain;
            public FreezeMode Mode;
            public string ModeName;
            public Type LeafType;
            public LeafKind Kind;
            public bool IsIl2CppNullable;
            public object TargetValue;
            public object TargetScalar;
            public string TargetText;
            public bool IsFloat;
            public int TargetInt;
            public long TargetLong;
            public bool TargetBool;
            public double TargetDouble;
            public decimal TargetDecimal;
        }

        private const BindingFlags MemberFlags = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        private readonly object _gate = new object();
        private readonly List<FreezeEntry> _entries = new List<FreezeEntry>();
        private readonly List<FreezeEntry> _tickSnapshot = new List<FreezeEntry>();
        private volatile int _activeCount;
        private int _seq;
        private int _memberResolveCount;

        public Func<object, bool> IsAlive = value => value != null;
        public Func<object, object> Project = value => value;
        public Func<object, object, bool> SameObject = (a, b) => ReferenceEquals(a, b);
        public NativeTryRead TryReadMember;
        public NativeTryWrite TryWriteMember;

        public bool Active
        {
            get { return _activeCount > 0; }
        }

        public int Count
        {
            get { lock (_gate) return _entries.Count; }
        }

        public int MemberResolveCount
        {
            get { return _memberResolveCount; }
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
            var steps = BuildSteps(pathCopy);
            var chain = new object[steps.Length];

            object before;
            Type declaredType;
            ResolveChain(target, steps, chain, out before, out declaredType);

            var leafParent = chain[steps.Length - 1];
            var leafStep = steps[steps.Length - 1];
            EnsureWritable(leafParent, leafStep);
            for (int i = steps.Length - 2; i >= 0 && MustWriteBack(chain[i + 1]); --i)
                EnsureWritable(chain[i], steps[i]);

            var actualType = (declaredType == typeof(object) || declaredType.FullName == "Il2CppSystem.Object") && before != null
                ? before.GetType()
                : declaredType;
            var desired = ConvertValue(valueNode, actualType);
            object desiredScalar = desired;
            object unwrappedDesired;
            Type unwrappedDesiredType;
            bool desiredHasVal;
            if (NullableValue.TryUnwrap(desired, actualType, out unwrappedDesired, out unwrappedDesiredType, out desiredHasVal))
                desiredScalar = desiredHasVal ? unwrappedDesired : null;
            bool isNumeric = IsNumericType(actualType);
            if ((mode == FreezeMode.Min || mode == FreezeMode.Max) && !isNumeric)
                throw new InvalidOperationException("freeze-mode-requires-numeric");

            var underlying = NullableValue.UnderlyingType(actualType) ?? actualType;
            LeafKind kind = LeafKind.Other;
            if (underlying == typeof(int)) kind = LeafKind.Int32;
            else if (underlying == typeof(long)) kind = LeafKind.Int64;
            else if (underlying == typeof(float)) kind = LeafKind.Single;
            else if (underlying == typeof(double)) kind = LeafKind.Double;
            else if (underlying == typeof(bool)) kind = LeafKind.Bool;
            else if (isNumeric) kind = LeafKind.OtherNumeric;

            var entry = new FreezeEntry
            {
                ObjectId = objectId ?? "",
                Root = target,
                TargetTypeName = (target as Type ?? target.GetType()).FullName ?? "",
                PathKey = pathKey,
                Steps = steps,
                Chain = chain,
                Mode = mode,
                ModeName = modeName,
                LeafType = actualType,
                Kind = kind,
                IsIl2CppNullable = NullableValue.IsIl2CppNullableType(actualType),
                TargetValue = desired,
                TargetScalar = desiredScalar,
                TargetText = FormatValue(desiredScalar),
                IsFloat = underlying == typeof(float) || underlying == typeof(double)
            };
            if (desiredScalar != null)
            {
                if (kind == LeafKind.Int32) entry.TargetInt = (int)desiredScalar;
                else if (kind == LeafKind.Int64) entry.TargetLong = (long)desiredScalar;
                else if (kind == LeafKind.Bool) entry.TargetBool = (bool)desiredScalar;
                if (isNumeric)
                {
                    if (entry.IsFloat) entry.TargetDouble = Convert.ToDouble(desiredScalar, CultureInfo.InvariantCulture);
                    else entry.TargetDecimal = Convert.ToDecimal(desiredScalar, CultureInfo.InvariantCulture);
                }
            }

            // 立刻执行一次，确保同帧即生效并校验读回
            object after;
            bool wrote = EnforceEntry(entry, true, out before, out after);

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
                        existing.EntryIndex = -1;
                        entry.FreezeId = existing.FreezeId;
                        entry.EntryIndex = i;
                        _entries[i] = entry;
                        break;
                    }
                }
                if (existing == null)
                {
                    entry.FreezeId = "fz-" + (++_seq);
                    entry.EntryIndex = _entries.Count;
                    _entries.Add(entry);
                }
                _activeCount = _entries.Count;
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

        private void SwapRemoveAt(int index)
        {
            int last = _entries.Count - 1;
            _entries[index].EntryIndex = -1;
            if (index < last)
            {
                var moved = _entries[last];
                _entries[index] = moved;
                moved.EntryIndex = index;
            }
            _entries.RemoveAt(last);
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
                        SwapRemoveAt(i);
                        _activeCount = _entries.Count;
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
                    for (int i = 0; i < n; ++i) _entries[i].EntryIndex = -1;
                    _entries.Clear();
                    _activeCount = 0;
                    return n;
                }
                if (!String.IsNullOrEmpty(freezeId))
                {
                    for (int i = 0; i < _entries.Count; ++i)
                    {
                        if (_entries[i].FreezeId == freezeId)
                        {
                            SwapRemoveAt(i);
                            _activeCount = _entries.Count;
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
                        SwapRemoveAt(i);
                        ++removed;
                    }
                }
                _activeCount = _entries.Count;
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
            if (_activeCount == 0) return 0;

            _tickSnapshot.Clear();
            lock (_gate)
            {
                if (_entries.Count == 0)
                {
                    _activeCount = 0;
                    return 0;
                }
                for (int i = 0; i < _entries.Count; ++i)
                    _tickSnapshot.Add(_entries[i]);
            }

            List<FreezeEntry> dead = null;
            int enforced = 0;

            for (int i = 0; i < _tickSnapshot.Count; ++i)
            {
                var entry = _tickSnapshot[i];
                try
                {
                    if (entry.Root == null || (!(entry.Root is Type) && !IsAlive(entry.Root)))
                    {
                        if (dead == null) dead = new List<FreezeEntry>();
                        dead.Add(entry);
                        continue;
                    }
                    object before, after;
                    if (EnforceEntry(entry, false, out before, out after)) ++enforced;
                }
                catch
                {
                    if (dead == null) dead = new List<FreezeEntry>();
                    dead.Add(entry);
                }
            }
            _tickSnapshot.Clear();

            if (dead != null)
            {
                lock (_gate)
                {
                    for (int i = 0; i < dead.Count; ++i)
                    {
                        var d = dead[i];
                        int idx = d.EntryIndex;
                        if (idx >= 0 && idx < _entries.Count && ReferenceEquals(_entries[idx], d))
                            SwapRemoveAt(idx);
                    }
                    _activeCount = _entries.Count;
                }
            }
            return enforced;
        }

        public void ClearAll()
        {
            lock (_gate)
            {
                for (int i = 0; i < _entries.Count; ++i) _entries[i].EntryIndex = -1;
                _entries.Clear();
                _activeCount = 0;
            }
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

        private static ResolvedStep[] BuildSteps(JSONArray path)
        {
            var steps = new ResolvedStep[path.Count];
            for (int i = 0; i < path.Count; ++i)
            {
                var node = path[i];
                if (node.IsString)
                    steps[i] = new ResolvedStep { Kind = StepKind.Member, MemberName = node.Value };
                else if (node["key"] != null)
                    steps[i] = new ResolvedStep { Kind = StepKind.DictKey, KeyNode = node["key"] };
                else
                    steps[i] = new ResolvedStep { Kind = StepKind.ListIndex, Index = node["index"].AsInt };
            }
            return steps;
        }

        private bool EnforceEntry(FreezeEntry entry, bool readAfter, out object before, out object after)
        {
            Type declared;
            ResolveChain(entry.Root, entry.Steps, entry.Chain, out before, out declared);
            if (!NeedsWrite(entry, before))
            {
                after = before;
                return false;
            }
            int lastIdx = entry.Steps.Length - 1;
            var leafParent = entry.Chain[lastIdx];
            var leafStep = entry.Steps[lastIdx];
            var valueToWrite = entry.IsIl2CppNullable
                ? (leafStep.Kind == StepKind.Member && TryWriteMember != null
                    ? entry.TargetScalar
                    : WrapIl2CppNullable(entry.LeafType, entry.TargetScalar, entry.TargetScalar == null))
                : entry.TargetValue;
            bool handledByStore = entry.Steps.Length == 2
                && entry.Steps[0].Kind == StepKind.Member
                && entry.Steps[1].Kind == StepKind.DictKey
                && entry.Steps[1].CachedKey != null
                && VariableStoreRegistry.TryWrite(
                    entry.Root,
                    entry.Steps[0].MemberName,
                    Convert.ToString(entry.Steps[1].CachedKey, CultureInfo.InvariantCulture),
                    valueToWrite);
            if (!handledByStore)
            {
                SetStep(leafParent, leafStep, valueToWrite);
                object current = leafParent;
                for (int i = lastIdx - 1; i >= 0 && MustWriteBack(current); --i)
                {
                    SetStep(entry.Chain[i], entry.Steps[i], current);
                    current = entry.Chain[i];
                }
            }
            if (readAfter)
                ResolveChain(entry.Root, entry.Steps, entry.Chain, out after, out declared);
            else
                after = entry.TargetValue;
            return true;
        }

        private static bool NeedsWrite(FreezeEntry entry, object current)
        {
            object unwrapped;
            Type unwrappedType;
            bool hasVal;
            if (NullableValue.TryUnwrap(current, entry.LeafType, out unwrapped, out unwrappedType, out hasVal))
                current = hasVal ? unwrapped : null;

            if (current == null) return entry.TargetScalar != null;
            if (entry.TargetScalar == null) return true;

            switch (entry.Kind)
            {
                case LeafKind.Int32:
                    if (current is int)
                    {
                        int v = (int)current;
                        if (entry.Mode == FreezeMode.Exact) return v != entry.TargetInt;
                        return entry.Mode == FreezeMode.Min ? v < entry.TargetInt : v > entry.TargetInt;
                    }
                    break;
                case LeafKind.Int64:
                    if (current is long)
                    {
                        long v = (long)current;
                        if (entry.Mode == FreezeMode.Exact) return v != entry.TargetLong;
                        return entry.Mode == FreezeMode.Min ? v < entry.TargetLong : v > entry.TargetLong;
                    }
                    break;
                case LeafKind.Single:
                    if (current is float)
                    {
                        float fv = (float)current;
                        if (Single.IsNaN(fv)) return true;
                        double v = fv;
                        if (entry.Mode == FreezeMode.Exact) return Math.Abs(v - entry.TargetDouble) > 1e-5;
                        return entry.Mode == FreezeMode.Min ? v < entry.TargetDouble - 1e-5 : v > entry.TargetDouble + 1e-5;
                    }
                    break;
                case LeafKind.Double:
                    if (current is double)
                    {
                        double v = (double)current;
                        if (Double.IsNaN(v)) return true;
                        if (entry.Mode == FreezeMode.Exact) return Math.Abs(v - entry.TargetDouble) > 1e-9;
                        return entry.Mode == FreezeMode.Min ? v < entry.TargetDouble - 1e-5 : v > entry.TargetDouble + 1e-5;
                    }
                    break;
                case LeafKind.Bool:
                    if (current is bool)
                        return (bool)current != entry.TargetBool;
                    break;
            }

            if (entry.Mode == FreezeMode.Exact)
            {
                if (entry.IsFloat)
                {
                    var cur = Convert.ToDouble(current, CultureInfo.InvariantCulture);
                    if (Double.IsNaN(cur)) return true;
                    var underlying = NullableValue.UnderlyingType(entry.LeafType) ?? entry.LeafType;
                    return Math.Abs(cur - entry.TargetDouble) > (underlying == typeof(float) ? 1e-5 : 1e-9);
                }
                if (IsNumericType(entry.LeafType))
                    return Convert.ToDecimal(current, CultureInfo.InvariantCulture) != entry.TargetDecimal;
                return !Equals(current, entry.TargetScalar);
            }
            if (entry.IsFloat)
            {
                var cur = Convert.ToDouble(current, CultureInfo.InvariantCulture);
                if (Double.IsNaN(cur)) return true;
                return entry.Mode == FreezeMode.Min ? cur < entry.TargetDouble - 1e-5 : cur > entry.TargetDouble + 1e-5;
            }
            var curDec = Convert.ToDecimal(current, CultureInfo.InvariantCulture);
            return entry.Mode == FreezeMode.Min ? curDec < entry.TargetDecimal : curDec > entry.TargetDecimal;
        }

        private void ResolveChain(object root, ResolvedStep[] steps, object[] chain, out object leafValue, out Type declaredType)
        {
            chain[0] = root;
            object current = root;
            int lastIdx = steps.Length - 1;
            for (int i = 0; i < lastIdx; ++i)
            {
                current = Project(GetStep(current, steps[i]));
                if (current == null || !IsAlive(current)) throw new InvalidOperationException("stale-reference");
                chain[i + 1] = current;
            }
            var leaf = steps[lastIdx];
            EnsureStepResolved(current, leaf);
            declaredType = leaf.CachedDeclaredType;
            leafValue = GetStepResolved(current, leaf);
        }

        private static Type RuntimeType(object target) { return target as Type ?? target.GetType(); }
        private static object Instance(object target) { return target is Type ? null : target; }

        private void EnsureStepResolved(object parent, ResolvedStep step)
        {
            if (parent == null) throw new InvalidOperationException("null-parent");
            var rt = RuntimeType(parent);
            if (step.CachedParentType == rt) return;

            if (step.Kind == StepKind.Member)
            {
                var member = FindMember(rt, step.MemberName);
                ++_memberResolveCount;
                var field = member as FieldInfo;
                var prop = member as PropertyInfo;
                step.CachedMember = member;
                step.CachedField = field;
                step.CachedProperty = prop;
                step.CachedDeclaredType = field != null ? field.FieldType : prop.PropertyType;
                step.CachedParentType = rt;
                return;
            }

            if (step.Kind == StepKind.DictKey)
            {
                var isDict = parent is IDictionary;
                var indexer = FindIndexer(rt);
                if (isDict)
                {
                    step.CachedIsIDictionary = true;
                    step.CachedKey = ConvertKey(parent, step.KeyNode);
                    step.CachedIndexer = indexer;
                    step.CachedArgs = null;
                    step.CachedDeclaredType = indexer == null ? typeof(object) : indexer.PropertyType;
                }
                else
                {
                    if (indexer == null) throw new InvalidOperationException("unsupported-dictionary");
                    step.CachedIsIDictionary = false;
                    step.CachedIndexer = indexer;
                    step.CachedKey = ConvertValue(step.KeyNode, indexer.GetIndexParameters()[0].ParameterType);
                    step.CachedArgs = new[] { step.CachedKey };
                    step.CachedDeclaredType = indexer.PropertyType;
                }
                step.CachedParentType = rt;
                return;
            }

            var isList = parent is IList;
            var listIndexer = rt.IsArray ? null : FindIndexer(rt);
            if (!isList && listIndexer == null) throw new InvalidOperationException("unsupported-list");
            step.CachedIsIList = isList;
            step.CachedIndexer = listIndexer;
            step.CachedArgs = isList ? null : new object[] { step.Index };
            step.CachedDeclaredType = rt.IsArray ? rt.GetElementType() : (listIndexer == null ? typeof(object) : listIndexer.PropertyType);
            step.CachedParentType = rt;
        }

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

        private void EnsureWritable(object parent, ResolvedStep step)
        {
            EnsureStepResolved(parent, step);
            if (step.Kind == StepKind.Member)
            {
                if (step.CachedField != null)
                {
                    if (step.CachedField.IsInitOnly || step.CachedField.IsLiteral) throw new InvalidOperationException("readonly-member");
                    return;
                }
                if (!step.CachedProperty.CanWrite) throw new InvalidOperationException("readonly-member");
                return;
            }
            if (step.CachedParentType.IsArray) return;
            if (step.CachedIndexer != null && !step.CachedIndexer.CanWrite) throw new InvalidOperationException("readonly-member");
        }

        private object GetStep(object parent, ResolvedStep step)
        {
            EnsureStepResolved(parent, step);
            return GetStepResolved(parent, step);
        }

        private object GetStepResolved(object parent, ResolvedStep step)
        {
            if (step.Kind == StepKind.Member)
            {
                if (TryReadMember != null)
                {
                    object nativeVal;
                    if (TryReadMember(parent, step.CachedMember, out nativeVal)) return nativeVal;
                }
                if (step.CachedField != null)
                    return step.CachedField.GetValue(Instance(parent));
                object propVal;
                if (!UnsafeInteropGuard.TryGetPropertyValue(step.CachedProperty, Instance(parent), null, out propVal))
                    throw new InvalidOperationException("unsafe-interop-member");
                return propVal;
            }
            if (step.Kind == StepKind.DictKey)
            {
                if (step.CachedIsIDictionary)
                {
                    var dict = (IDictionary)parent;
                    if (!dict.Contains(step.CachedKey)) throw new InvalidOperationException("missing-key");
                    return dict[step.CachedKey];
                }
                object keyedVal;
                if (!UnsafeInteropGuard.TryGetPropertyValue(step.CachedIndexer, parent, step.CachedArgs, out keyedVal))
                    throw new InvalidOperationException("unsafe-interop-member");
                return keyedVal;
            }
            if (step.CachedIsIList)
            {
                var list = (IList)parent;
                if (step.Index < 0 || step.Index >= list.Count) throw new InvalidOperationException("index-out-of-range");
                return list[step.Index];
            }
            object idxVal;
            if (!UnsafeInteropGuard.TryGetPropertyValue(step.CachedIndexer, parent, step.CachedArgs, out idxVal))
                throw new InvalidOperationException("unsafe-interop-member");
            return idxVal;
        }

        private void SetStep(object parent, ResolvedStep step, object value)
        {
            EnsureStepResolved(parent, step);
            if (step.Kind == StepKind.Member)
            {
                if (TryWriteMember != null && TryWriteMember(parent, step.CachedMember, value))
                    return;
                var managedVal = value;
                if (step.CachedDeclaredType != null && NullableValue.IsIl2CppNullableType(step.CachedDeclaredType)
                    && (managedVal == null || !step.CachedDeclaredType.IsInstanceOfType(managedVal)))
                {
                    managedVal = WrapIl2CppNullable(step.CachedDeclaredType, managedVal, managedVal == null);
                }
                if (step.CachedField != null) step.CachedField.SetValue(Instance(parent), managedVal);
                else if (!UnsafeInteropGuard.TrySetPropertyValue(step.CachedProperty, Instance(parent), managedVal, null))
                    throw new InvalidOperationException("unsafe-interop-member");
                return;
            }
            if (step.Kind == StepKind.DictKey)
            {
                if (step.CachedIsIDictionary)
                {
                    var dict = (IDictionary)parent;
                    if (!dict.Contains(step.CachedKey)) throw new InvalidOperationException("missing-key");
                    dict[step.CachedKey] = value;
                    return;
                }
                if (!UnsafeInteropGuard.TrySetPropertyValue(step.CachedIndexer, parent, value, step.CachedArgs))
                    throw new InvalidOperationException("unsafe-interop-member");
                return;
            }
            if (step.CachedIsIList)
            {
                var list = (IList)parent;
                if (step.Index < 0 || step.Index >= list.Count) throw new InvalidOperationException("index-out-of-range");
                list[step.Index] = value;
                return;
            }
            if (!UnsafeInteropGuard.TrySetPropertyValue(step.CachedIndexer, parent, value, step.CachedArgs))
                throw new InvalidOperationException("unsafe-interop-member");
        }

        private object ConvertKey(object dictObj, JSONNode keyNode)
        {
            foreach (var iface in dictObj.GetType().GetInterfaces())
            {
                if (iface.IsGenericType && iface.GetGenericTypeDefinition() == typeof(IDictionary<,>))
                    return ConvertValue(keyNode, iface.GetGenericArguments()[0]);
            }
            return keyNode.IsObject && keyNode["text"] != null ? keyNode["text"].Value : keyNode.Value;
        }

        private object ConvertValue(JSONNode node, Type target)
        {
            if (node == null) throw new InvalidCastException("value-required");
            bool isNull = node.IsNull || (node.IsObject && node["null"].AsBool);
            if (NullableValue.IsIl2CppNullableType(target))
            {
                var innerType = NullableValue.UnderlyingType(target);
                object innerVal = isNull ? null : ConvertValue(node, innerType);
                if (TryWriteMember != null) return innerVal;
                return WrapIl2CppNullable(target, innerVal, isNull);
            }
            if (isNull)
            {
                if (target.IsValueType && Nullable.GetUnderlyingType(target) == null)
                    throw new InvalidCastException("null-for-value-type");
                return null;
            }
            var actual = NullableValue.UnderlyingType(target) ?? target;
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

        private static object WrapIl2CppNullable(Type target, object inner, bool isNull)
        {
            if (isNull) return Activator.CreateInstance(target);
            const BindingFlags instFlags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            var hasProp = target.GetProperty("hasValue", instFlags) ?? target.GetProperty("has_value", instFlags);
            var valProp = target.GetProperty("value", instFlags);
            if (hasProp != null && hasProp.GetIndexParameters().Length == 0 && UnsafeInteropGuard.IsSafeProperty(hasProp, false, true)
                && valProp != null && valProp.GetIndexParameters().Length == 0 && UnsafeInteropGuard.IsSafeProperty(valProp, false, true))
            {
                var boxed = Activator.CreateInstance(target);
                if (UnsafeInteropGuard.TrySetPropertyValue(valProp, boxed, inner, null)
                    && UnsafeInteropGuard.TrySetPropertyValue(hasProp, boxed, true, null))
                    return boxed;
            }
            var hasField = target.GetField("hasValue", instFlags) ?? target.GetField("has_value", instFlags);
            var valField = target.GetField("value", instFlags);
            if (hasField != null && !hasField.IsInitOnly && valField != null && !valField.IsInitOnly)
            {
                var boxed = Activator.CreateInstance(target);
                valField.SetValue(boxed, inner);
                hasField.SetValue(boxed, true);
                return boxed;
            }
            return Activator.CreateInstance(target, inner);
        }

        private static bool MustWriteBack(object value)
        {
            if (value == null) return false;
            var t = value.GetType();
            if (t.IsValueType || t.Namespace == "Il2CppInterop.Runtime.InteropTypes.Arrays") return true;
            for (var b = t.BaseType; b != null; b = b.BaseType)
            {
                if (b.FullName == "Il2CppSystem.ValueType") return true;
            }
            return false;
        }

        private static bool IsNumericType(Type type)
        {
            var t = NullableValue.UnderlyingType(type) ?? type;
            return t == typeof(byte) || t == typeof(sbyte) || t == typeof(short) || t == typeof(ushort)
                || t == typeof(int) || t == typeof(uint) || t == typeof(long) || t == typeof(ulong)
                || t == typeof(float) || t == typeof(double) || t == typeof(decimal);
        }

        private static string FormatValue(object value)
        {
            if (value == null) return "null";
            object unwrapped;
            Type unwrappedType;
            bool hasVal;
            if (NullableValue.TryUnwrap(value, value.GetType(), out unwrapped, out unwrappedType, out hasVal))
                value = hasVal ? unwrapped : null;
            return value == null ? "null" : Convert.ToString(value, CultureInfo.InvariantCulture);
        }
    }
}
