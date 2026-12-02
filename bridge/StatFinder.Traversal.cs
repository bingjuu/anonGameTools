using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;

namespace UnityTools
{
    public sealed partial class StatFinder
    {
        private void ScanRoot(
            object raw,
            string source,
            QuerySpec spec,
            StatHost host,
            HashSet<object> seenRoots,
            List<HitRecord> hits,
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
            if (rootType.IsEnum || !IsGameType(rootType)) return;
            var rootKey = IdentityOf(root, host);
            if (!seenRoots.Add(rootKey)) return;

            var visited = new HashSet<object>(ObjectIdentityComparer.Instance);
            if (!(root is Type) && !rootType.IsValueType) visited.Add(rootKey);
            int nodeBudget = MaxNodesPerRoot;
            var path = new List<PathStep>(4);
            ScanObject(root, source, root, root is Type, path, 0, true, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
        }

        private void ScanObject(
            object root,
            string source,
            object current,
            bool isStaticTarget,
            List<PathStep> path,
            int depth,
            bool parentChainWritable,
            QuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<HitRecord> hits,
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
                if (ShouldSkipMemberName(memberName)) continue;
                if (member.DeclaringType != null && !IsGameType(member.DeclaringType) && !currentType.IsValueType) continue;

                var declaredType = MemberType(member);
                if (declaredType == null || declaredType.IsPointer || declaredType.IsByRef || declaredType == typeof(IntPtr) || declaredType == typeof(UIntPtr)) continue;
                if (typeof(Delegate).IsAssignableFrom(declaredType) || typeof(MemberInfo).IsAssignableFrom(declaredType) || typeof(Assembly).IsAssignableFrom(declaredType)) continue;

                bool memberWritable = IsMemberWritable(member) && parentChainWritable;
                object rawVal;
                try
                {
                    if (host.TryReadMember == null || !host.TryReadMember(current, member, out rawVal))
                        rawVal = ReadMember(member, instanceOwner);
                }
                catch { continue; }

                string nativeMemberName = null;
                if (host.NativeMemberName != null)
                {
                    try { nativeMemberName = host.NativeMemberName(current, member); }
                    catch { nativeMemberName = null; }
                }

                path.Add(PathStep.ForMember(member, nativeMemberName));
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
            List<PathStep> path,
            int depth,
            bool leafWritable,
            QuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<HitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            if (truncated || rawVal == null) return;

            // 1. ACTk Obscured* 只读 XOR 解码
            object decoded;
            Type decodedType;
            string obscuredLabel;
            if (TryDecodeObscured(rawVal, out decoded, out decodedType, out obscuredLabel))
            {
                EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, decoded, decodedType,
                    writable: false, isObscured: true, obscuredLabel: obscuredLabel, unwrappedLabel: null, spec: spec, hits: hits);
                return;
            }

            // 2. 标量基元 / 字符串 / decimal / 枚举
            var actualType = rawVal.GetType();
            if (IsPlainScalar(actualType))
            {
                if (actualType.IsEnum && !AllowEnumField(path, spec)) return;
                EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, rawVal, actualType,
                    writable: leafWritable, isObscured: false, obscuredLabel: null, unwrappedLabel: null, spec: spec, hits: hits);
                return;
            }

            // 3. 投影 + 活体检查（防 Unity fake-null）
            object val;
            try
            {
                val = host.Project(rawVal);
                if (val == null || !host.IsAlive(val)) return;
            }
            catch { return; }

            actualType = val.GetType();
            if (IsUnityObjectType(actualType)) return;

            // 3.5 Nullable<T> 解包（System.Nullable<T> 与 Il2CppSystem.Nullable<T>）：保持路径直接指向该成员，便于读写
            object nullableInner;
            Type nullableInnerType;
            bool hasNullableValue;
            if (NullableValue.TryUnwrap(val, declaredType, out nullableInner, out nullableInnerType, out hasNullableValue))
            {
                if (!hasNullableValue || nullableInner == null) return;
                object obsDecoded;
                Type obsType;
                string obsLabel;
                if (TryDecodeObscured(nullableInner, out obsDecoded, out obsType, out obsLabel))
                {
                    EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, obsDecoded, obsType,
                        writable: false, isObscured: true, obscuredLabel: obsLabel, unwrappedLabel: null, spec: spec, hits: hits);
                }
                else if (IsPlainScalar(nullableInner.GetType()))
                {
                    if (!nullableInner.GetType().IsEnum || AllowEnumField(path, spec))
                    {
                        EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, nullableInner, nullableInner.GetType(),
                            writable: leafWritable, isObscured: false, obscuredLabel: null, unwrappedLabel: null, spec: spec, hits: hits);
                    }
                }
                return;
            }

            // 4. 包装器解包（ReactiveProperty<T> / Bindable<T> 等）：即便已在 maxDepth，也允许再剥一层叶包装
            MemberInfo innerMember;
            object innerVal;
            string wrapperLabel;
            if (TryUnwrapWrapper(val, host, out innerMember, out innerVal, out wrapperLabel))
            {
                if (innerVal != null)
                {
                    path.Add(PathStep.ForMember(innerMember));
                    try
                    {
                        var innerWritable = IsMemberWritable(innerMember) && (!actualType.IsValueType || leafWritable);
                        object obsDecoded;
                        Type obsType;
                        string obsLabel;
                        if (TryDecodeObscured(innerVal, out obsDecoded, out obsType, out obsLabel))
                        {
                            EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, obsDecoded, obsType,
                                writable: false, isObscured: true, obscuredLabel: obsLabel, unwrappedLabel: wrapperLabel, spec: spec, hits: hits);
                        }
                        else if (IsPlainScalar(innerVal.GetType()))
                        {
                            if (!innerVal.GetType().IsEnum || AllowEnumField(path, spec))
                            {
                                EvaluateCandidate(root, source, parentObj, parentExcludeKey, path, innerVal, innerVal.GetType(),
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

            // 5. 循环引用保护（IL2CPP 按原生指针去重，Mono 按托管对象引用去重）
            if (!actualType.IsValueType && !visited.Add(IdentityOf(val, host))) return;

            // 6. Dictionary 遍历（System.Collections.IDictionary + IL2CPP 反射/原生字典）
            if (IsDictionary(val, actualType) || (declaredType != null && IsDictionary(val, declaredType)))
            {
                ScanDictionary(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                return;
            }

            // 7. 有界列表/数组遍历（跳过二进制与数学向量数组）
            if (IsTraversableList(val, actualType) || (declaredType != null && IsTraversableList(val, declaredType)))
            {
                ScanList(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
                return;
            }

            // 8. 普通嵌套游戏对象/结构体
            if (IsGameType(actualType))
            {
                bool chainWritable = !actualType.IsValueType || leafWritable;
                ScanObject(root, source, val, false, path, depth, chainWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated);
            }
        }

        private void ScanDictionary(
            object root,
            string source,
            object dictObj,
            List<PathStep> path,
            int depth,
            QuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<HitRecord> hits,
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
                    path.Add(PathStep.ForKey(entry.Key, keyText));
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

            // 原生 IL2CPP 字典直读（绕过被裁剪的 Keys / GetEnumerator）
            if (host.TryReadDictionary != null)
            {
                var nativeEntries = host.TryReadDictionary(dictObj, MaxDictEntriesPerNode);
                if (nativeEntries != null)
                {
                    var indexer = FindIndexer(dictObj.GetType());
                    bool writable = indexer != null && indexer.CanWrite;
                    for (int i = 0; i < nativeEntries.Count && nodeBudget > 0 && !truncated; ++i)
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        var kv = nativeEntries[i];
                        if (kv.Key == null || kv.Value == null) continue;
                        var keyText = Convert.ToString(kv.Key, CultureInfo.InvariantCulture) ?? "";
                        path.Add(PathStep.ForKey(kv.Key, keyText));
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

            // IL2CPP 字典回退：Keys + Item 索引器
            try
            {
                var type = dictObj.GetType();
                var keysProp = type.GetProperty("Keys", BindingFlags.Instance | BindingFlags.Public);
                var indexer = FindIndexer(type);
                if (keysProp == null || indexer == null) return;
                var keys = keysProp.GetValue(dictObj, null);
                if (keys == null) return;
                bool writable = indexer.CanWrite;
                int seen = 0;
                foreach (var key in EnumerateDynamic(keys))
                {
                    if (truncated || ++seen > MaxDictEntriesPerNode || nodeBudget <= 0) break;
                    if (checkDeadline()) { truncated = true; break; }
                    if (key == null) continue;
                    object val;
                    try { val = indexer.GetValue(dictObj, new[] { key }); }
                    catch { continue; }
                    if (val == null) continue;
                    var keyText = Convert.ToString(key, CultureInfo.InvariantCulture) ?? "";
                    path.Add(PathStep.ForKey(key, keyText));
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
            List<PathStep> path,
            int depth,
            QuerySpec spec,
            StatHost host,
            HashSet<object> visited,
            ref int nodeBudget,
            List<HitRecord> hits,
            Func<bool> checkDeadline,
            ref bool truncated)
        {
            var ilist = listObj as IList;
            if (ilist == null && host.TryReadList != null)
            {
                var nativeItems = host.TryReadList(listObj, MaxListEntriesPerNode);
                if (nativeItems == null) return;
                var indexer = FindIndexer(listObj.GetType());
                bool nativeWritable = indexer != null && indexer.CanWrite;
                for (int i = 0; i < nativeItems.Count && nodeBudget > 0 && !truncated; ++i)
                {
                    if (checkDeadline()) { truncated = true; break; }
                    var elem = nativeItems[i];
                    if (elem == null) continue;
                    var elemType = elem.GetType();
                    if (IsPlainScalar(elemType) && !spec.HasCurrentValue && !PathMatchesAnyKeyword(path, spec)) continue;
                    path.Add(PathStep.ForIndex(i));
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
                // 标量列表只在父路径匹配关键词或按值搜索时检查，避免无意义的纯数字数组噪音
                if (IsPlainScalar(elemType) && !spec.HasCurrentValue && !PathMatchesAnyKeyword(path, spec)) continue;
                path.Add(PathStep.ForIndex(i));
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

        private void RecheckHit(HitRecord prev, QuerySpec spec, StatHost host, List<HitRecord> hits)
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

                // 若包装器解包，保留原 SiblingOwner（外层模型对象）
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
                    if (!TryDecodeObscured(value, out decoded, out decType, out label)) return;
                    value = decoded;
                    valueType = decType;
                }

                EvaluateCandidate(prev.Root, prev.Source, parentObj, parentExcludeKey, prev.Path, value, valueType,
                    prev.Writable, prev.IsObscured, prev.ObscuredLabel, prev.UnwrappedLabel, spec, hits, isNarrowRecheck: true);
            }
            catch { }
        }

        private static object StepGet(object parent, PathStep step, StatHost host)
        {
            if (step.Member != null)
            {
                object nativeVal;
                if (host != null && host.TryReadMember != null && host.TryReadMember(parent, step.Member, out nativeVal))
                    return nativeVal;
                return ReadMember(step.Member, parent is Type ? null : parent);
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
                var indexer = FindIndexer(parent.GetType());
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
