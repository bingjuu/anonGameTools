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

        internal List<MemberInfo> GetFieldMembers(Type type, bool staticOnly, StatHost host, ScanDiagnostics diag = null)
        {
            if (type == null) return new List<MemberInfo>();
            var cache = staticOnly ? _staticMemberCache : _instanceMemberCache;
            List<MemberInfo> cached;
            if (cache.TryGetValue(type, out cached)) return cached;

            var list = new List<MemberInfo>();
            var all = TypeSearch.CollectHierarchyMembers(type, staticOnly, diag);
            for (int i = 0; i < all.Count; ++i)
            {
                var m = all[i];
                if (m == null) continue;
                try
                {
                    if (host != null && host.IsField != null && !host.IsField(m)) continue;
                    var f = m as FieldInfo;
                    var p = m as PropertyInfo;
                    if (f == null && p == null) continue;
                    // T1 Fields-Only: on Mono (no native TryReadMember) never enumerate PropertyInfo; on IL2CPP only FieldBacked read via SafeNativeMemory.
                    if (p != null && (host == null || host.TryReadMember == null)) continue;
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
                catch (Exception error)
                {
                    if (diag != null) diag.RecordMemberFault(error, m.Name);
                }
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
            ref bool truncated,
            ScanDiagnostics diag = null)
        {
            if (truncated || checkDeadline()) { truncated = true; return; }
            if (raw == null) return;
            object root;
            try
            {
                root = raw is Type ? raw : host.Project(raw);
                if (root == null) return;
                if (!(root is Type) && !host.IsAlive(root)) return;
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordRootFault(error, source);
                return;
            }

            Type rootType;
            bool isEnum;
            try
            {
                rootType = root as Type ?? root.GetType();
                isEnum = rootType.IsEnum;
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordRootFault(error, source);
                return;
            }

            if (isEnum || !StatDecoder.IsGameType(rootType, diag)) return;
            var rootKey = StatDecoder.IdentityOf(root, host);
            if (rootKey == null || !seenRoots.Add(rootKey)) return;

            var visited = new HashSet<object>(StatObjectIdentityComparer.Instance);
            if (!(root is Type) && !rootType.IsValueType) visited.Add(rootKey);
            int nodeBudget = MaxNodesPerRoot;
            var path = new List<StatPathStep>(4);
            ScanObject(root, source, root, root is Type, path, 0, true, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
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
            ref bool truncated,
            ScanDiagnostics diag)
        {
            if (truncated || nodeBudget <= 0 || current == null) return;
            if (checkDeadline()) { truncated = true; return; }
            --nodeBudget;

            Type currentType;
            bool isEnum;
            try
            {
                currentType = isStaticTarget ? (Type)current : current.GetType();
                isEnum = currentType.IsEnum;
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordTypeFault(error, source);
                return;
            }
            if (isEnum) return;

            var members = GetFieldMembers(currentType, isStaticTarget, host, diag);
            var instanceOwner = isStaticTarget ? null : current;

            for (int i = 0; i < members.Count && nodeBudget > 0 && !truncated; ++i)
            {
                if ((i & 7) == 0 && checkDeadline()) { truncated = true; break; }
                var member = members[i];
                var memberName = member.Name ?? "";
                if (StatDecoder.ShouldSkipMemberName(memberName)) continue;

                Type declaringType = null;
                try { declaringType = member.DeclaringType; }
                catch (Exception error) { if (diag != null) diag.RecordMemberFault(error, memberName); continue; }
                if (declaringType != null && !StatDecoder.IsGameType(declaringType, diag) && !currentType.IsValueType) continue;

                var declaredRes = SafeRuntimeReader.TryGetMemberType(member, diag);
                if (!declaredRes.Ok) continue;
                var declaredType = declaredRes.Value;
                if (declaredType == null || declaredType.IsPointer || declaredType.IsByRef || declaredType == typeof(IntPtr) || declaredType == typeof(UIntPtr)) continue;

                var isDel = SafeRuntimeReader.TryIsAssignableFrom(typeof(Delegate), declaredType, diag);
                var isMem = SafeRuntimeReader.TryIsAssignableFrom(typeof(MemberInfo), declaredType, diag);
                var isAsm = SafeRuntimeReader.TryIsAssignableFrom(typeof(Assembly), declaredType, diag);
                if (!isDel.Ok || isDel.Value || !isMem.Ok || isMem.Value || !isAsm.Ok || isAsm.Value) continue;

                var writableRes = SafeRuntimeReader.TryIsMemberWritable(member, diag);
                bool memberWritable = writableRes.Ok && writableRes.Value && parentChainWritable;
                object rawVal;
                try
                {
                    if (host.TryReadMember == null || !host.TryReadMember(current, member, out rawVal))
                        rawVal = StatDecoder.ReadMember(member, instanceOwner);
                }
                catch (Exception error)
                {
                    if (diag != null) diag.RecordMemberFault(error, memberName);
                    continue;
                }

                string nativeMemberName = null;
                if (host.NativeMemberName != null)
                {
                    try { nativeMemberName = host.NativeMemberName(current, member); }
                    catch { nativeMemberName = null; }
                }

                path.Add(StatPathStep.ForMember(member, nativeMemberName));
                try
                {
                    InspectValue(root, source, current, memberName, rawVal, declaredType, path, depth + 1, memberWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
                }
                catch (Exception error)
                {
                    if (diag != null) diag.RecordMemberFault(error, memberName);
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
            ref bool truncated,
            ScanDiagnostics diag)
        {
            if (truncated || rawVal == null) return;

            object decoded;
            Type decodedType;
            string obscuredLabel;
            if (StatDecoder.TryDecodeObscured(rawVal, out decoded, out decodedType, out obscuredLabel, diag, host))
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
            catch (Exception error)
            {
                if (diag != null) diag.RecordMemberFault(error, parentExcludeKey);
                return;
            }

            actualType = val.GetType();
            if (StatDecoder.IsUnityObjectType(actualType, diag)) return;

            object nullableInner;
            Type nullableInnerType;
            bool hasNullableValue;
            if (NullableValue.TryUnwrap(val, declaredType, out nullableInner, out nullableInnerType, out hasNullableValue))
            {
                if (!hasNullableValue || nullableInner == null) return;
                object obsDecoded;
                Type obsType;
                string obsLabel;
                if (StatDecoder.TryDecodeObscured(nullableInner, out obsDecoded, out obsType, out obsLabel, diag, host))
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
            if (StatDecoder.TryUnwrapWrapper(val, host, this, out innerMember, out innerVal, out wrapperLabel, diag))
            {
                if (innerVal != null)
                {
                    path.Add(StatPathStep.ForMember(innerMember));
                    try
                    {
                        var innerWritableRes = SafeRuntimeReader.TryIsMemberWritable(innerMember, diag);
                        var innerWritable = innerWritableRes.Ok && innerWritableRes.Value && (!actualType.IsValueType || leafWritable);
                        object obsDecoded;
                        Type obsType;
                        string obsLabel;
                        if (StatDecoder.TryDecodeObscured(innerVal, out obsDecoded, out obsType, out obsLabel, diag, host))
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

            if (StatDecoder.IsDictionary(val, actualType, diag) || (declaredType != null && StatDecoder.IsDictionary(val, declaredType, diag)))
            {
                ScanDictionary(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
                return;
            }

            if (StatDecoder.IsTraversableList(val, actualType, diag) || (declaredType != null && StatDecoder.IsTraversableList(val, declaredType, diag)))
            {
                ScanList(root, source, val, path, depth, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
                return;
            }

            if (StatDecoder.IsGameType(actualType, diag))
            {
                bool chainWritable = !actualType.IsValueType || leafWritable;
                ScanObject(root, source, val, false, path, depth, chainWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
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
            ref bool truncated,
            ScanDiagnostics diag)
        {
            var idict = dictObj as IDictionary;
            if (idict != null)
            {
                bool isReadOnly;
                var entriesRes = SafeRuntimeReader.TryReadDictionaryEntries(idict, MaxDictEntriesPerNode, diag, out isReadOnly);
                if (!entriesRes.Ok || entriesRes.Value == null) return;
                bool writable = !isReadOnly;
                var entries = entriesRes.Value;
                for (int i = 0; i < entries.Count && nodeBudget > 0 && !truncated; ++i)
                {
                    if (checkDeadline()) { truncated = true; break; }
                    var entry = entries[i];
                    if (entry.Key == null || entry.Value == null) continue;
                    string keyText;
                    try { keyText = Convert.ToString(entry.Key, CultureInfo.InvariantCulture) ?? ""; }
                    catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, "IDictionary.Key.ToString"); continue; }
                    path.Add(StatPathStep.ForKey(entry.Key, keyText));
                    try
                    {
                        InspectValue(root, source, dictObj, keyText, entry.Value, entry.Value.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
                    }
                    catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, keyText); }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
                return;
            }

            if (host.TryReadDictionary != null)
            {
                var nativeRes = SafeRuntimeReader.TryRead(() => host.TryReadDictionary(dictObj, MaxDictEntriesPerNode), diag, "entry", "TryReadDictionary");
                var nativeEntries = nativeRes.Ok ? nativeRes.Value : null;
                if (nativeEntries != null)
                {
                    var indexer = StatDecoder.FindIndexer(dictObj.GetType(), diag);
                    var canWriteRes = SafeRuntimeReader.TryIsMemberWritable(indexer, diag);
                    bool writable = canWriteRes.Ok && canWriteRes.Value;
                    for (int i = 0; i < nativeEntries.Count && nodeBudget > 0 && !truncated; ++i)
                    {
                        if (checkDeadline()) { truncated = true; break; }
                        var kv = nativeEntries[i];
                        if (kv.Key == null || kv.Value == null) continue;
                        string keyText;
                        try { keyText = Convert.ToString(kv.Key, CultureInfo.InvariantCulture) ?? ""; }
                        catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, "NativeDict.Key.ToString"); continue; }
                        path.Add(StatPathStep.ForKey(kv.Key, keyText));
                        try
                        {
                            InspectValue(root, source, dictObj, keyText, kv.Value, kv.Value.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
                        }
                        catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, keyText); }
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
                var keysGetter = type.GetMethod("get_Keys", BindingFlags.Instance | BindingFlags.Public, null, Type.EmptyTypes, null);
                var indexer = StatDecoder.FindIndexer(type, diag);
                var idxGetter = indexer != null ? indexer.GetGetMethod(true) : null;
                if (keysGetter == null || idxGetter == null || !UnsafeInteropGuard.IsSafe(keysGetter) || !UnsafeInteropGuard.IsSafe(idxGetter)) return;
                var keys = keysGetter.Invoke(dictObj, null);
                if (keys == null) return;
                var canWriteRes = SafeRuntimeReader.TryIsMemberWritable(indexer, diag);
                bool writable = canWriteRes.Ok && canWriteRes.Value;
                int seen = 0;
                foreach (var key in StatDecoder.EnumerateDynamic(keys, diag))
                {
                    if (truncated || ++seen > MaxDictEntriesPerNode || nodeBudget <= 0) break;
                    if (checkDeadline()) { truncated = true; break; }
                    if (key == null) continue;
                    object val;
                    try { val = idxGetter.Invoke(dictObj, new[] { key }); }
                    catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, "DictIndexer"); continue; }
                    if (val == null) continue;
                    string keyText;
                    try { keyText = Convert.ToString(key, CultureInfo.InvariantCulture) ?? ""; }
                    catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, "DictKey.ToString"); continue; }
                    path.Add(StatPathStep.ForKey(key, keyText));
                    try
                    {
                        InspectValue(root, source, dictObj, keyText, val, val.GetType(), path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
                    }
                    catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, keyText); }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordEntryFault(error, "ScanDictionary");
            }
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
            ref bool truncated,
            ScanDiagnostics diag)
        {
            var ilist = listObj as IList;
            if (ilist == null && host.TryReadList != null)
            {
                var nativeRes = SafeRuntimeReader.TryRead(() => host.TryReadList(listObj, MaxListEntriesPerNode), diag, "entry", "TryReadList");
                var nativeItems = nativeRes.Ok ? nativeRes.Value : null;
                if (nativeItems == null) return;
                var indexer = StatDecoder.FindIndexer(listObj.GetType(), diag);
                var canWriteRes = SafeRuntimeReader.TryIsMemberWritable(indexer, diag);
                bool nativeWritable = canWriteRes.Ok && canWriteRes.Value;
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
                        InspectValue(root, source, listObj, i.ToString(CultureInfo.InvariantCulture), elem, elemType, path, depth + 1, nativeWritable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
                    }
                    catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, "NativeList[" + i + "]"); }
                    finally
                    {
                        path.RemoveAt(path.Count - 1);
                    }
                }
                return;
            }
            if (ilist == null) return;
            var roCheck = SafeRuntimeReader.TryCheckBool(() => ilist.IsReadOnly, diag, "entry", "IList.IsReadOnly");
            bool writable = roCheck.Ok && !roCheck.Value;
            var countRes = SafeRuntimeReader.TryReadListCount(ilist, diag);
            if (!countRes.Ok || countRes.Value <= 0) return;
            int count = Math.Min(countRes.Value, MaxListEntriesPerNode);
            for (int i = 0; i < count && nodeBudget > 0 && !truncated; ++i)
            {
                if (checkDeadline()) { truncated = true; break; }
                var elemRes = SafeRuntimeReader.TryReadListItem(ilist, i, diag);
                if (!elemRes.Ok || elemRes.Value == null) continue;
                var elem = elemRes.Value;
                var elemType = elem.GetType();
                if (StatDecoder.IsPlainScalar(elemType) && !spec.HasCurrentValue && !StatDecoder.PathMatchesAnyKeyword(path, spec)) continue;
                path.Add(StatPathStep.ForIndex(i));
                try
                {
                    InspectValue(root, source, listObj, i.ToString(CultureInfo.InvariantCulture), elem, elemType, path, depth + 1, writable, spec, host, visited, ref nodeBudget, hits, checkDeadline, ref truncated, diag);
                }
                catch (Exception error) { if (diag != null) diag.RecordEntryFault(error, "IList[" + i + "]"); }
                finally
                {
                    path.RemoveAt(path.Count - 1);
                }
            }
        }

        internal void RecheckHit(StatHitRecord prev, StatQuerySpec spec, StatHost host, List<StatHitRecord> hits, ScanDiagnostics diag = null)
        {
            try
            {
                var reg = spec.HitHandles ?? WeakHandleRegistry.Shared;
                var root = prev.ResolveRoot(reg);
                if (root == null) return;
                if (!(root is Type))
                {
                    var aliveRes = SafeRuntimeReader.TryCheckBool(() => host.IsAlive(root), diag, "root", "RecheckHit.IsAlive");
                    if (!aliveRes.Ok || !aliveRes.Value) return;
                }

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
                    current = StepGet(current, step, host, diag);
                    if (current == null) return;
                    if (i < prev.Path.Count - 1)
                    {
                        current = host.Project(current);
                        if (current == null || !host.IsAlive(current)) return;
                    }
                }

                if (!String.IsNullOrEmpty(prev.UnwrappedLabel))
                {
                    var prevSib = prev.SiblingOwnerHandle != null ? prev.ResolveSiblingOwner(reg) : root;
                    if (prevSib != null && host.IsAlive(prevSib))
                    {
                        parentObj = prevSib;
                        parentExcludeKey = prev.SiblingExcludeKey;
                    }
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
                    if (!StatDecoder.TryDecodeObscured(value, out decoded, out decType, out label, diag, host)) return;
                    value = decoded;
                    valueType = decType;
                }

                StatScorer.EvaluateCandidate(root, prev.Source, parentObj, parentExcludeKey, prev.Path, value, valueType,
                    prev.Writable, prev.IsObscured, prev.ObscuredLabel, prev.UnwrappedLabel, spec, hits, isNarrowRecheck: true);
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordRootFault(error, "RecheckHit");
            }
        }

        private static object StepGet(object parent, StatPathStep step, StatHost host, ScanDiagnostics diag)
        {
            if (step.Member == null && !String.IsNullOrEmpty(step.MemberName) && parent != null)
            {
                var pType = parent as Type ?? parent.GetType();
                const BindingFlags flags = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
                for (var cur = pType; cur != null; )
                {
                    var fieldRes = SafeRuntimeReader.TryRead(() => cur.GetField(step.MemberName, flags), diag, "type", step.MemberName);
                    if (fieldRes.Ok && fieldRes.Value != null) { step.Member = fieldRes.Value; break; }
                    var propRes = SafeRuntimeReader.TryRead(() => cur.GetProperty(step.MemberName, flags), diag, "type", step.MemberName);
                    if (propRes.Ok && propRes.Value != null)
                    {
                        var idxLen = SafeRuntimeReader.TryGetIndexParametersLength(propRes.Value, diag);
                        if (idxLen.Ok && idxLen.Value == 0) { step.Member = propRes.Value; break; }
                    }
                    var baseRes = SafeRuntimeReader.TryGetBaseType(cur, diag);
                    if (!baseRes.Ok) break;
                    cur = baseRes.Value;
                }
            }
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
                var indexer = StatDecoder.FindIndexer(parent.GetType(), diag);
                var idxGetter = indexer != null ? indexer.GetGetMethod(true) : null;
                return idxGetter != null && UnsafeInteropGuard.IsSafe(idxGetter) ? idxGetter.Invoke(parent, new[] { step.DictKey }) : null;
            }
            if (step.IsIndex)
            {
                var ilist = parent as IList;
                if (ilist != null)
                {
                    var countRes = SafeRuntimeReader.TryReadListCount(ilist, diag);
                    if (countRes.Ok && step.Index >= 0 && step.Index < countRes.Value)
                    {
                        var itemRes = SafeRuntimeReader.TryReadListItem(ilist, step.Index, diag);
                        return itemRes.Ok ? itemRes.Value : null;
                    }
                }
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
