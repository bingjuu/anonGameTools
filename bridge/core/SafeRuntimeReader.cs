using System;
using System.Collections;
using System.Collections.Generic;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    public struct ReadOutcome<T>
    {
        public bool Ok;
        public T Value;
        public string FaultReason;

        public static ReadOutcome<T> Success(T value)
        {
            return new ReadOutcome<T> { Ok = true, Value = value, FaultReason = null };
        }

        public static ReadOutcome<T> Fail(string reason)
        {
            return new ReadOutcome<T> { Ok = false, Value = default(T), FaultReason = reason ?? "read-fault" };
        }
    }

    // Bounded per-scan fault diagnostics: counts skipped items by stage and keeps up to 5 deduplicated sample strings.
    public sealed class ScanDiagnostics
    {
        public const int MaxSamples = 5;

        private readonly List<string> _samples = new List<string>(MaxSamples);
        private readonly HashSet<string> _seen = new HashSet<string>(StringComparer.Ordinal);

        public int SkippedRoots;
        public int SkippedTypes;
        public int SkippedMembers;
        public int SkippedEntries;

        public List<string> Samples { get { return _samples; } }

        public bool HasFaults
        {
            get
            {
                return SkippedRoots > 0
                    || SkippedTypes > 0
                    || SkippedMembers > 0
                    || SkippedEntries > 0
                    || _samples.Count > 0;
            }
        }

        public void RecordRootFault(Exception error, string context = null)
        {
            ++SkippedRoots;
            AddSample("root", error, context);
        }

        public void RecordTypeFault(Exception error, string context = null)
        {
            ++SkippedTypes;
            AddSample("type", error, context);
        }

        public void RecordMemberFault(Exception error, string context = null)
        {
            ++SkippedMembers;
            AddSample("member", error, context);
        }

        public void RecordEntryFault(Exception error, string context = null)
        {
            ++SkippedEntries;
            AddSample("entry", error, context);
        }

        public void RecordStageFault(string stage, Exception error, string context = null)
        {
            var normalized = String.IsNullOrEmpty(stage) ? "root" : stage;
            if (normalized.StartsWith("type", StringComparison.OrdinalIgnoreCase))
                ++SkippedTypes;
            else if (normalized.StartsWith("member", StringComparison.OrdinalIgnoreCase))
                ++SkippedMembers;
            else if (normalized.StartsWith("entry", StringComparison.OrdinalIgnoreCase))
                ++SkippedEntries;
            else
                ++SkippedRoots;
            AddSample(normalized, error, context);
        }

        public JSONObject ToJson()
        {
            var samplesArr = new JSONArray();
            for (int i = 0; i < _samples.Count; ++i)
                samplesArr.Add(_samples[i]);
            var obj = new JSONObject();
            obj["skippedRoots"] = SkippedRoots;
            obj["skippedTypes"] = SkippedTypes;
            obj["skippedMembers"] = SkippedMembers;
            obj["skippedEntries"] = SkippedEntries;
            obj["samples"] = samplesArr;
            return obj;
        }

        private void AddSample(string stage, Exception error, string context)
        {
            if (_samples.Count >= MaxSamples) return;
            var inner = error == null ? null : (error.InnerException ?? error);
            var exType = inner == null ? "Fault" : inner.GetType().Name;
            string detail = null;
            if (!String.IsNullOrEmpty(context))
                detail = Shorten(context);
            else if (inner != null && !String.IsNullOrEmpty(inner.Message) && inner.Message.Trim().Length > 0)
                detail = Shorten(inner.Message);

            var sample = String.IsNullOrEmpty(detail)
                ? (stage + ":" + exType)
                : (stage + ":" + exType + ":" + detail);
            if (_seen.Add(sample))
                _samples.Add(sample);
        }

        private static string Shorten(string text)
        {
            var s = text.Replace('\r', ' ').Replace('\n', ' ').Trim();
            return s.Length > 64 ? s.Substring(0, 64) : s;
        }
    }

    // Single owner for fault-isolating foreign game reflection and enumeration during discovery.
    // Zero UnityEngine.* compile-time references so Mono and IL2CPP share one implementation.
    public static class SafeRuntimeReader
    {
        public static string DescribeException(Exception error)
        {
            if (error == null) return "runtime-fault";
            var inner = error.InnerException ?? error;
            var message = inner.Message;
            if (!String.IsNullOrEmpty(message) && message.Trim().Length > 0)
                return message;
            return inner.GetType().Name;
        }

        public static IEnumerable<T> SafeEnumerate<T>(Func<IEnumerable<T>> producer, ScanDiagnostics diag, string stage)
        {
            if (producer == null) yield break;
            IEnumerable<T> seq;
            try { seq = producer(); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordStageFault(stage, error);
                yield break;
            }
            if (seq == null) yield break;

            IEnumerator<T> enumerator;
            try { enumerator = seq.GetEnumerator(); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordStageFault(stage, error);
                yield break;
            }
            if (enumerator == null) yield break;

            try
            {
                while (true)
                {
                    bool moved;
                    try { moved = enumerator.MoveNext(); }
                    catch (Exception error)
                    {
                        if (diag != null) diag.RecordStageFault(stage, error);
                        yield break;
                    }
                    if (!moved) yield break;

                    T current;
                    try { current = enumerator.Current; }
                    catch (Exception error)
                    {
                        if (diag != null) diag.RecordStageFault(stage, error);
                        continue;
                    }
                    yield return current;
                }
            }
            finally
            {
                try { enumerator.Dispose(); } catch { }
            }
        }

        public static ReadOutcome<T> TryRead<T>(Func<T> reader, ScanDiagnostics diag, string stage, string context = null)
        {
            if (reader == null) return ReadOutcome<T>.Fail("null-reader");
            try
            {
                return ReadOutcome<T>.Success(reader());
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordStageFault(stage, error, context);
                return ReadOutcome<T>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<bool> TryCheckBool(Func<bool> probe, ScanDiagnostics diag, string stage, string context = null)
        {
            return TryRead(probe, diag, stage, context);
        }

        public static ReadOutcome<Type> TryGetBaseType(Type type, ScanDiagnostics diag)
        {
            if (type == null) return ReadOutcome<Type>.Success(null);
            try { return ReadOutcome<Type>.Success(type.BaseType); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordTypeFault(error, SafeTypeName(type));
                return ReadOutcome<Type>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<string> TryGetAssemblyName(Type type, ScanDiagnostics diag)
        {
            if (type == null) return ReadOutcome<string>.Success("");
            try
            {
                var asm = type.Assembly;
                if (asm == null) return ReadOutcome<string>.Success("");
                var name = asm.GetName();
                return ReadOutcome<string>.Success(name != null ? (name.Name ?? "") : "");
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordTypeFault(error, SafeTypeName(type));
                return ReadOutcome<string>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<int> TryGetIndexParametersLength(PropertyInfo prop, ScanDiagnostics diag)
        {
            if (prop == null) return ReadOutcome<int>.Fail("null-property");
            try
            {
                var indexers = prop.GetIndexParameters();
                return ReadOutcome<int>.Success(indexers == null ? 0 : indexers.Length);
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordMemberFault(error, SafeMemberName(prop));
                return ReadOutcome<int>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<Type> TryGetMemberType(MemberInfo member, ScanDiagnostics diag)
        {
            if (member == null) return ReadOutcome<Type>.Success(null);
            try
            {
                var field = member as FieldInfo;
                if (field != null) return ReadOutcome<Type>.Success(field.FieldType);
                var prop = member as PropertyInfo;
                return ReadOutcome<Type>.Success(prop != null ? prop.PropertyType : null);
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordMemberFault(error, SafeMemberName(member));
                return ReadOutcome<Type>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<FieldInfo[]> TryGetFields(Type type, BindingFlags flags, ScanDiagnostics diag)
        {
            if (type == null) return ReadOutcome<FieldInfo[]>.Success(new FieldInfo[0]);
            try { return ReadOutcome<FieldInfo[]>.Success(type.GetFields(flags) ?? new FieldInfo[0]); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordTypeFault(error, SafeTypeName(type));
                return ReadOutcome<FieldInfo[]>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<PropertyInfo[]> TryGetProperties(Type type, BindingFlags flags, ScanDiagnostics diag)
        {
            if (type == null) return ReadOutcome<PropertyInfo[]>.Success(new PropertyInfo[0]);
            try { return ReadOutcome<PropertyInfo[]>.Success(type.GetProperties(flags) ?? new PropertyInfo[0]); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordTypeFault(error, SafeTypeName(type));
                return ReadOutcome<PropertyInfo[]>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<MemberInfo[]> TryGetMembers(Type type, BindingFlags flags, ScanDiagnostics diag)
        {
            if (type == null) return ReadOutcome<MemberInfo[]>.Success(new MemberInfo[0]);
            try { return ReadOutcome<MemberInfo[]>.Success(type.GetMembers(flags) ?? new MemberInfo[0]); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordTypeFault(error, SafeTypeName(type));
                return ReadOutcome<MemberInfo[]>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<bool> TryIsAssignableFrom(Type targetType, Type candidateType, ScanDiagnostics diag)
        {
            if (targetType == null || candidateType == null) return ReadOutcome<bool>.Success(false);
            try { return ReadOutcome<bool>.Success(targetType.IsAssignableFrom(candidateType)); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordTypeFault(error, SafeTypeName(candidateType));
                return ReadOutcome<bool>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<bool> TryIsMemberWritable(MemberInfo member, ScanDiagnostics diag)
        {
            if (member == null) return ReadOutcome<bool>.Success(false);
            try
            {
                var field = member as FieldInfo;
                if (field != null) return ReadOutcome<bool>.Success(!field.IsInitOnly && !field.IsLiteral);
                var prop = member as PropertyInfo;
                return ReadOutcome<bool>.Success(prop != null && prop.CanWrite);
            }
            catch (Exception error)
            {
                if (diag != null) diag.RecordMemberFault(error, SafeMemberName(member));
                return ReadOutcome<bool>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<List<KeyValuePair<object, object>>> TryReadDictionaryEntries(
            IDictionary dict, int maxEntries, ScanDiagnostics diag)
        {
            bool ignoredReadOnly;
            return TryReadDictionaryEntries(dict, maxEntries, diag, out ignoredReadOnly);
        }

        public static ReadOutcome<List<KeyValuePair<object, object>>> TryReadDictionaryEntries(
            IDictionary dict, int maxEntries, ScanDiagnostics diag, out bool isReadOnly)
        {
            isReadOnly = true;
            if (dict == null) return ReadOutcome<List<KeyValuePair<object, object>>>.Fail("null-dictionary");

            var roCheck = TryCheckBool(() => dict.IsReadOnly, diag, "entry", "IDictionary.IsReadOnly");
            isReadOnly = roCheck.Ok ? roCheck.Value : true;

            IDictionaryEnumerator enumerator;
            try { enumerator = dict.GetEnumerator(); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordEntryFault(error, "IDictionary.GetEnumerator");
                return ReadOutcome<List<KeyValuePair<object, object>>>.Fail(DescribeException(error));
            }
            if (enumerator == null) return ReadOutcome<List<KeyValuePair<object, object>>>.Success(new List<KeyValuePair<object, object>>());

            var list = new List<KeyValuePair<object, object>>();
            int maxSteps = maxEntries > 0 ? (maxEntries * 4 + 64) : 4096;
            int steps = 0;
            try
            {
                while ((maxEntries <= 0 || list.Count < maxEntries) && steps < maxSteps)
                {
                    ++steps;
                    bool moved;
                    try { moved = enumerator.MoveNext(); }
                    catch (Exception error)
                    {
                        if (diag != null) diag.RecordEntryFault(error, "IDictionary.MoveNext");
                        break;
                    }
                    if (!moved) break;

                    object key;
                    object val;
                    try
                    {
                        var entry = enumerator.Entry;
                        key = entry.Key;
                        val = entry.Value;
                    }
                    catch (Exception error)
                    {
                        if (diag != null) diag.RecordEntryFault(error, "IDictionary.Entry");
                        continue;
                    }
                    list.Add(new KeyValuePair<object, object>(key, val));
                }
            }
            finally
            {
                var disposable = enumerator as IDisposable;
                if (disposable != null)
                {
                    try { disposable.Dispose(); } catch { }
                }
            }
            return ReadOutcome<List<KeyValuePair<object, object>>>.Success(list);
        }

        public static ReadOutcome<int> TryReadListCount(IList list, ScanDiagnostics diag)
        {
            if (list == null) return ReadOutcome<int>.Fail("null-list");
            try { return ReadOutcome<int>.Success(list.Count); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordEntryFault(error, "IList.Count");
                return ReadOutcome<int>.Fail(DescribeException(error));
            }
        }

        public static ReadOutcome<object> TryReadListItem(IList list, int index, ScanDiagnostics diag)
        {
            if (list == null) return ReadOutcome<object>.Fail("null-list");
            try { return ReadOutcome<object>.Success(list[index]); }
            catch (Exception error)
            {
                if (diag != null) diag.RecordEntryFault(error, "IList[" + index + "]");
                return ReadOutcome<object>.Fail(DescribeException(error));
            }
        }

        private static string SafeTypeName(Type type)
        {
            try { return type == null ? "" : (type.Name ?? ""); }
            catch { return ""; }
        }

        private static string SafeMemberName(MemberInfo member)
        {
            try { return member == null ? "" : (member.Name ?? ""); }
            catch { return ""; }
        }
    }
}
