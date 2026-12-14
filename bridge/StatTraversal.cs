using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;

namespace UnityTools
{
    // 有界对象图/字典/列表递归遍历、成员反射缓存与二次收窄路径重查器。
    internal sealed class StatTraversal
    {
        private const int MaxDictEntriesPerNode = 128;
        private const int MaxListEntriesPerNode = 32;
        private const int MaxNodesPerRoot = 256;

        private readonly Dictionary<Type, List<MemberInfo>> _instanceMemberCache = new Dictionary<Type, List<MemberInfo>>();
        private readonly Dictionary<Type, List<MemberInfo>> _staticMemberCache = new Dictionary<Type, List<MemberInfo>>();

        internal void ClearCaches()
        {
            _instanceMemberCache.Clear();
            _staticMemberCache.Clear();
        }

        internal List<MemberInfo> GetFieldMembers(Type type, bool staticOnly, StatHost host)
        {
            var cache = staticOnly ? _staticMemberCache : _instanceMemberCache;
            List<MemberInfo> cached;
            if (cache.TryGetValue(type, out cached)) return cached;

            var list = new List<MemberInfo>();
            var all = TypeSearch.CollectHierarchyMembers(type, staticOnly);
            for (int i = 0; i < all.Count; ++i)
            {
                var m = all[i];
                if (host.IsField != null && !host.IsField(m)) continue;
                var f = m as FieldInfo;
                var p = m as PropertyInfo;
                if (f == null && p == null) continue;
                if (staticOnly)
                {
                    if (f != null && !f.IsStatic) continue;
                    if (p != null)
                    {
                        var getter = p.GetGetMethod(true);
                        if (getter == null || !getter.IsStatic) continue;
                    }
                }
                else
                {
                    if (f != null && f.IsStatic) continue;
                    if (p != null)
                    {
                        var getter = p.GetGetMethod(true);
                        if (getter == null || getter.IsStatic) continue;
                    }
                }
                list.Add(m);
            }
            cache[type] = list;
            return list;
        }

        internal void ScanRoot(
            object raw,
            string source,
            StatQuerySpec spec,
            StatHost host,
            HashSet<object> seenRoots,
            List<StatHitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            if (truncated || checkDeadline()) { truncated = true; return; }
            object root;
            try
            {
                root = raw is Type ? raw : host.Project(raw);
                if (root == null) return;
                if (!(root is Type) && !host.IsAlive(root)) return;
            }
            catch { return; }

            var rootType = root as Type ?? root.GetType();
            if (rootType.IsEnum || !StatDecoder.IsGameType(rootType)) return;
            var rootKey = StatDecoder.IdentityOf(root, host);
            if (!seenRoots.Add(rootKey)) return;

            var visited = new HashSet<object>(StatObjectIdentityComparer.Instance);
            if (!(root is Type) && !rootType.IsValueType) visited.Add(rootKey);
            int nodeBudget = MaxNodesPerRoot;
            var path = new List<StatPathStep>(4);
            ScanObject(root, source, root, root is Type, path, 0, true, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
        }

        private void ScanObject(
            object root,
            string source,
            object current,
            bool isStaticTarget,
            List<StatPathStep> path,
            int depth,
            bool parentChainWritable,
            StatQuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<StatHitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            if (truncated || nodeBudget <= 0 || current == null) return;
            if (checkDeadline()) { truncated = true; return; }
            --nodeBudget;

            var currentType = isStaticTarget ? (Type)current : current.GetType();
            if (currentType.IsEnum) return;

            var members = GetFieldMembers(currentType, isStaticTarget, host);
            var instanceOwner = isStaticTarget ? null : current;

            for (int i = 0; i < members.Count && nodeBudget > 0 && !truncated; ++i)
            {
                if ((i & 7) == 0 && checkDeadline()) { truncated = true; break; }
                var member = members[i];
                var memberName = member.Name ?? "";
                if (StatDecoder.ShouldSkipMemberName(memberName)) continue;
                if (member.DeclaringType != null && !StatDecoder.IsGameType(member.DeclaringType) && !currentType.IsValueType) continue;

                var declaredType = StatDecoder.MemberType(member);
                if (declaredType == null || declaredType.IsPointer || declaredType.IsByRef || declaredType == typeof(IntPtr) || declaredType == typeof(UIntPtr)) continue;
                if (typeof(Delegate).IsAssignableFrom(declaredType) || typeof(MemberInfo).IsAssignableFrom(declaredType) || typeof(Assembly).IsAssignableFrom(declaredType)) continue;

                bool memberWritable = StatDecoder.IsMemberWritable(member) && parentChainWritable;
                object rawVal;
                try
                {
                    if (host.TryReadMember == null || !host.TryReadMember(current, member, out rawVal))
                        rawVal = StatDecoder.ReadMember(member, instanceOwner);
                }
                catch { continue; }

                string nativeMemberName = null;
                if (host.NativeMemberName != null)
                {
                    try { nativeMemberName = host.NativeMemberName(current, member); }
                    catch { nativeMemberName = null; }
                }

                path.Add(StatPathStep.ForMember(member, nativeMemberName));
                try
                {
                    InspectValue(root, source, current, memberName, rawVal, declaredType, path, depth + 1, memberWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                }
                finally
                {
                    path.RemoveAt(path.Count - 1);
                }
            }
        }

        private void InspectValue(
            object root,
            string source,
            object parentObj,
            string parentExcludeKey,
            object rawVal,
            Type declaredType,
            List<StatPathStep> path,
            int depth,
            bool leafWritable,
            StatQuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<StatHitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            if (truncated || rawVal == null) return;

            object decoded;
            Type decodedType;
            string obscuredLabel;
            if (StatDecoder.TryDecodeObscured(rawVal, out decoded, out decodedType, out obscuredLabel))
            {
                StatScorer.EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, decoded, decodedType,
                    writable: false, isObscured: true, obscuredLabel: obscuredLabel, unwrappedLabel: null, spec: spec, hits: hits);
                return;
            }

            var actualType = rawVal.GetType();
            if (StatDecoder.IsPlainScalar(actualType))
            {
                if (actualType.IsEnum && !StatDecoder.AllowEnumField(path, spec)) return;
                StatScorer.EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, rawVal, actualType,
                    writable: leafWritable, isObscured: false, obscuredLabel: null, unwrappedLabel: null, spec: spec, hits: hits);
                return;
            }

            object val;
            try
            {
                val = host.Project(rawVal);
                if (val == null || !host.IsAlive(val)) return;
            }
            catch { return; }

            actualType = val.GetType();
            if (StatDecoder.IsUnityObjectType(actualType)) return;

            object nullableInner;
            Type nullableInnerType;
            bool hasNullableValue;
            if (NullableValue.TryUnwrap(val, declaredType, out nullableInner, out nullableInnerType, out hasNullableValue))
            {
                if (!hasNullableValue || nullableInner == null) return;
                object obsDecoded;
                Type obsType;
                string obsLabel;
                if (StatDecoder.TryDecodeObscured(nullableInner, out obsDecoded, out obsType, out obsLabel))
                {
                    StatScorer.EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, obsDecoded, obsType,
                        writable: false, isObscured: true, obscuredLabel: obsLabel, unwrappedLabel: null, spec: spec, hits: hits);
                }
                else if (StatDecoder.IsPlainScalar(nullableInner.GetType()))
                {
                    if (!nullableInner.GetType().IsEnum || StatDecoder.AllowEnumField(path, spec))
                    {
                        StatScorer.EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, nullableInner, nullableInner.GetType(),
                            writable: leafWritable, isObscured: false, obscuredLabel: null, unwrappedLabel: null, spec: spec, hits: hits);
                    }
                }
                return;
            }

            MemberInfo innerMember;
            object innerVal;
            string wrapperLabel;
            if (StatDecoder.TryUnwrapWrapper(val, host, this, out innerMember, out innerVal, out wrapperLabel))
            {
                if (innerVal != null)
                {
                    path.Add(StatPathStep.ForMember(innerMember));
                    try
                    {
                        var innerWritable = StatDecoder.IsMemberWritable(innerMember) && (!actualType.IsValueType || leafWritable);
                        object obsDecoded;
                        Type obsType;
                        string obsLabel;
                        if (StatDecoder.TryDecodeObscured(innerVal, out obsDecoded, out obsType, out obsLabel))
                        {
                            StatScorer.EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, obsDecoded, obsType,
                                writable: false, isObscured: true, obscuredLabel: obsLabel, unwrappedLabel: wrapperLabel, spec: spec, hits: hits);
                        }
                        else if (StatDecoder.IsPlainScalar(innerVal.GetType()))
                        {
                            if (!innerVal.GetType().IsEnum || StatDecoder.AllowEnumField(path, spec))
                            {
                                StatScorer.EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, innerVal, innerVal.GetType(),
                                    writable: innerWritable, isObscured: false, obscuredLabel: null, unwrappedLabel: wrapperLabel, spec: spec, hits: hits);
                            }
                        }
                    }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
                return;
            }

            if (depth >= spec.MaxDepth || nodeBudget <= 0) return;

            if (!actualType.IsValueType && !visited.Add(StatDecoder.IdentityOf(val, host))) return;

            if (StatDecoder.IsDictionary(val, actualType) || (declaredType != null && StatDecoder.IsDictionary(val, declaredType)))
            {
                ScanDictionary(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                return;
            }

            if (StatDecoder.IsTraversableList(val, actualType) || (declaredType != null && StatDecoder.IsTraversableList(val, declaredType)))
            {
                ScanList(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                return;
            }

            if (StatDecoder.IsGameType(actualType))
            {
                bool chainWritable = !actualType.IsValueType || leafWritable;
                ScanObject(root, source, val, false, path, depth, chainWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
            }
        }

        private void ScanDictionary(
            object root,
            string source,
            object dictObj,
            List<StatPathStep> path,
            int depth,
            StatQuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<StatHitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            var idict = dictObj as IDictionary;
            if (idict != null)
            {
                bool writable = !idict.IsReadOnly;
                int seen = 0;
                foreach (DictionaryEntry entry in idict)
                {
                    if (truncated || ++seen > MaxDictEntriesPerNode || nodeBudget <= 0) break;
                    if (checkDeadline()) { truncated = true; break; }
                    if (entry.Key == null || entry.Value == null) continue;
                    var keyText = Convert.ToString(entry.Key, CultureInfo.InvariantCulture) ?? "";
                    path.Add(StatPathStep.ForKey(entry.Key, keyText));
                    try
                    {
                        InspectValue(root, source, dictObj, keyText, entry.Value, entry.Value.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                    }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
                return;
            }

            if (host.TryReadDictionary != null)
            {
                var nativeEntries = host.TryReadDictionary(dictObj, MaxDictEntriesPerNode);
                if (nativeEntries != null)
                {
                    var indexer = StatDecoder.FindIndexer(dictObj.GetType());
                    bool writable = indexer != null && indexer.CanWrite;
                    for (int i = 0; i < nativeEntries.Count && nodeBudget > 0 && !truncated; ++i)
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        var kv = nativeEntries[i];
                        if (kv.Key == null || kv.Value == null) continue;
                        var keyText = Convert.ToString(kv.Key, CultureInfo.InvariantCulture) ?? "";
                        path.Add(StatPathStep.ForKey(kv.Key, keyText));
                        try
                        {
                            InspectValue(root, source, dictObj, keyText, kv.Value, kv.Value.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                        }
                        finally
                        {
                            path.RemoveAt(path.Count - 1);
                        }
                    }
                    return;
                }
            }

            try
            {
                var type = dictObj.GetType();
                var keysProp = type.GetProperty("Keys", BindingFlags.Instance | BindingFlags.Public);
                var indexer = StatDecoder.FindIndexer(type);
                if (keysProp == null || indexer == null) return;
                var keys = keysProp.GetValue(dictObj, null);
                if (keys == null) return;
                bool writable = indexer.CanWrite;
                int seen = 0;
                foreach (var key in StatDecoder.EnumerateDynamic(keys))
                {
                    if (truncated || ++seen > MaxDictEntriesPerNode || nodeBudget <= 0) break;
                    if (checkDeadline()) { truncated = true; break; }
                    if (key == null) continue;
                    object val;
                    try { val = indexer.GetValue(dictObj, new[] { key }); }
                    catch { continue; }
                    if (val == null) continue;
                    var keyText = Convert.ToString(key, CultureInfo.InvariantCulture) ?? "";
                    path.Add(StatPathStep.ForKey(key, keyText));
                    try
                    {
                        InspectValue(root, source, dictObj, keyText, val, val.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                    }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
            }
            catch { }
        }

        private void ScanList(
            object root,
            string source,
            object listObj,
            List<StatPathStep> path,
            int depth,
            StatQuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<StatHitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            var ilist = listObj as IList;
            if (ilist == null && host.TryReadList != null)
            {
                var nativeItems = host.TryReadList(listObj, MaxListEntriesPerNode);
                if (nativeItems == null) return;
                var indexer = StatDecoder.FindIndexer(listObj.GetType());
                bool nativeWritable = indexer != null && indexer.CanWrite;
                for (int i = 0; i < nativeItems.Count && nodeBudget > 0 && !truncated; ++i)
                {
                    if (checkDeadline()) { truncated = true; break; }
                    var elem = nativeItems[i];
                    if (elem == null) continue;
                    var elemType = elem.GetType();
                    if (StatDecoder.IsPlainScalar(elemType) && !spec.HasCurrentValue && !StatDecoder.PathMatchesAnyKeyword(path, spec)) continue;
                    path.Add(StatPathStep.ForIndex(i));
                    try
                    {
                        InspectValue(root, source, listObj, i.ToString(CultureInfo.InvariantCulture), elem, elemType, path, depth + 1, nativeWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                    }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
                return;
            }
            if (ilist == null) return;
            bool writable = !ilist.IsReadOnly;
            int count = Math.Min(ilist.Count, MaxListEntriesPerNode);
            for (int i = 0; i < count && nodeBudget > 0 && !truncated; ++i)
            {
                if (checkDeadline()) { truncated = true; break; }
                object elem;
                try { elem = ilist[i]; }
                catch { continue; }
                if (elem == null) continue;
                var elemType = elem.GetType();
                if (StatDecoder.IsPlainScalar(elemType) && !spec.HasCurrentValue && !StatDecoder.PathMatchesAnyKeyword(path, spec)) continue;
                path.Add(StatPathStep.ForIndex(i));
                try
                {
                    InspectValue(root, source, listObj, i.ToString(CultureInfo.InvariantCulture), elem, elemType, path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                }
                finally
                {
                    path.RemoveAt(path.Count - 1);
                }
            }
        }

        internal void RecheckHit(StatHitRecord prev, StatQuerySpec spec, StatHost host, List<StatHitRecord> hits)
        {
            try
            {
                var root = prev.Root;
                if (root == null) return;
                if (!(root is Type) && !host.IsAlive(root)) return;

                object current = root;
                object parentObj = root;
                string parentExcludeKey = prev.SiblingExcludeKey;

                for (int i = 0; i < prev.Path.Count; ++i)
                {
                    var step = prev.Path[i];
                    if (i == prev.Path.Count - 1)
                    {
                        parentObj = current;
                        parentExcludeKey = step.MatchName;
                    }
                    current = StepGet(current, step, host);
                    if (current == null) return;
                    if (i < prev.Path.Count - 1)
                    {
                        current = host.Project(current);
                        if (current == null || !host.IsAlive(current)) return;
                    }
                }

                if (!String.IsNullOrEmpty(prev.UnwrappedLabel) && prev.SiblingOwner != null && host.IsAlive(prev.SiblingOwner))
                {
                    parentObj = prev.SiblingOwner;
                    parentExcludeKey = prev.SiblingExcludeKey;
                }

                object value = current;
                Type valueType = current.GetType();
                object nullableVal;
                Type nullableType;
                bool hasNullable;
                if (NullableValue.TryUnwrap(current, valueType, out nullableVal, out nullableType, out hasNullable))
                {
                    if (!hasNullable || nullableVal == null) return;
                    value = nullableVal;
                    valueType = nullableVal.GetType();
                }
                if (prev.IsObscured)
                {
                    object decoded;
                    Type decType;
                    string label;
                    if (!StatDecoder.TryDecodeObscured(value, out decoded, out decType, out label)) return;
                    value = decoded;
                    valueType = decType;
                }

                StatScorer.EvaluateCandidate(prev.Root, prev.Source, parentObj, parentExcludeKey, prev.Path, value, valueType,
                    prev.Writable, prev.IsObscured, prev.ObscuredLabel, prev.UnwrappedLabel, spec, hits, isNarrowRecheck: true);
            }
            catch { }
        }

        private static object StepGet(object parent, StatPathStep step, StatHost host)
        {
            if (step.Member != null)
            {
                object nativeVal;
                if (host != null && host.TryReadMember != null && host.TryReadMember(parent, step.Member, out nativeVal))
                    return nativeVal;
                return StatDecoder.ReadMember(step.Member, parent is Type ? null : parent);
            }
            if (step.IsKey)
            {
                var idict = parent as IDictionary;
                if (idict != null) return idict.Contains(step.DictKey) ? idict[step.DictKey] : null;
                if (host != null && host.TryReadDictionary != null)
                {
                    var nativeEntries = host.TryReadDictionary(parent, MaxDictEntriesPerNode);
                    if (nativeEntries != null)
                    {
                        for (int i = 0; i < nativeEntries.Count; ++i)
                        {
                            var kv = nativeEntries[i];
                            if (Equals(kv.Key, step.DictKey)) return kv.Value;
                            var kt = kv.Key == null ? "" : (Convert.ToString(kv.Key, CultureInfo.InvariantCulture) ?? "");
                            if (StringComparer.Ordinal.Equals(kt, step.KeyText)) return kv.Value;
                        }
                        return null;
                    }
                }
                var indexer = StatDecoder.FindIndexer(parent.GetType());
                return indexer == null ? null : indexer.GetValue(parent, new[] { step.DictKey });
            }
            if (step.IsIndex)
            {
                var ilist = parent as IList;
                if (ilist != null && step.Index >= 0 && step.Index < ilist.Count) return ilist[step.Index];
                if (host != null && host.TryReadList != null && step.Index >= 0)
                {
                    var nativeItems = host.TryReadList(parent, step.Index + 1);
                    if (nativeItems != null && step.Index < nativeItems.Count) return nativeItems[step.Index];
                }
            }
            return null;
        }
    }
}
