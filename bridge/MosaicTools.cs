using System;
using System.Collections;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    // Mono / IL2CPP 双运行时共享适配器：零 UnityEngine / Il2CppInterop 编译期引用，便于双运行时复用与无引擎单元测试。
    public sealed class MosaicHost
    {
        public string Runtime = "mono";
        public bool PreProjected;
        public Func<string, object> Resolve;
        public Func<object, string> Register;
        public Func<object, object> Project = value => value;
        public Func<object, bool> IsAlive = value => value != null;
        public Func<object, object, bool> SameObject = (a, b) => ReferenceEquals(a, b);
        public Func<MemberInfo, bool> IsField = member => member is FieldInfo && !((FieldInfo)member).IsLiteral;
        public StatHost.TryReadMemberFunc TryReadMember;
        public Func<IEnumerable<object>> FindRenderers;
        public Func<IEnumerable<object>> FindGraphics;
        public Func<IEnumerable<object>> FindCameras;
        public Func<IEnumerable<object>> FindMonoBehaviours;
        public Func<object, IEnumerable<object>> GetCameraEffects;
        public Func<JSONObject> SceneSummary;
        public Func<object, object> CreateTransparentMaterial;
    }

    internal static class MosaicReflect
    {
        internal const BindingFlags InstanceFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance;

        private struct MemberKey : IEquatable<MemberKey>
        {
            public readonly Type Type;
            public readonly string Name;
            public MemberKey(Type type, string name) { Type = type; Name = name; }
            public bool Equals(MemberKey other) { return Type == other.Type && String.Equals(Name, other.Name, StringComparison.Ordinal); }
            public override bool Equals(object obj) { return obj is MemberKey && Equals((MemberKey)obj); }
            public override int GetHashCode() { return ((Type != null ? Type.GetHashCode() : 0) * 397) ^ (Name != null ? StringComparer.Ordinal.GetHashCode(Name) : 0); }
        }

        private static readonly ConcurrentDictionary<MemberKey, MemberInfo> _readMemberCache = new ConcurrentDictionary<MemberKey, MemberInfo>();
        private static readonly ConcurrentDictionary<MemberKey, MemberInfo> _writeMemberCache = new ConcurrentDictionary<MemberKey, MemberInfo>();

        internal static int ReadMemberCacheCount { get { return _readMemberCache.Count; } }
        internal static void ClearMemberCacheForTests() { _readMemberCache.Clear(); _writeMemberCache.Clear(); }

        private static MemberInfo ResolveMember(Type type, string name, bool forWrite)
        {
            if (type == null || String.IsNullOrEmpty(name)) return null;
            var cache = forWrite ? _writeMemberCache : _readMemberCache;
            var key = new MemberKey(type, name);
            MemberInfo cached;
            if (cache.TryGetValue(key, out cached)) return cached;

            MemberInfo found = null;
            for (var current = type; current != null; current = current.BaseType)
            {
                var prop = current.GetProperty(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.GetIndexParameters().Length == 0 && (forWrite ? prop.CanWrite : prop.CanRead))
                {
                    found = prop;
                    break;
                }
                var field = current.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null && (!forWrite || (!field.IsInitOnly && !field.IsLiteral)))
                {
                    found = field;
                    break;
                }
            }
            cache.TryAdd(key, found); // 命中与未命中（null 负缓存）统一缓存，消除沿 BaseType 链重复扫描
            return found;
        }

        internal static object GetMember(object obj, string name)
        {
            object value;
            return TryGetMember(obj, name, out value) ? value : null;
        }

        internal static bool TryGetMember(object obj, string name, out object value)
        {
            value = null;
            if (obj == null || String.IsNullOrEmpty(name)) return false;
            var member = ResolveMember(obj.GetType(), name, false);
            if (member == null) return false;
            var prop = member as PropertyInfo;
            if (prop != null)
                return UnsafeInteropGuard.TryGetPropertyValue(prop, obj, null, out value);
            value = ((FieldInfo)member).GetValue(obj);
            return true;
        }

        internal static bool SetMember(object obj, string name, object value)
        {
            if (obj == null || String.IsNullOrEmpty(name)) return false;
            var member = ResolveMember(obj.GetType(), name, true);
            if (member == null) return false;
            var prop = member as PropertyInfo;
            if (prop != null)
                return UnsafeInteropGuard.TrySetPropertyValue(prop, obj, value, null);
            ((FieldInfo)member).SetValue(obj, value);
            return true;
        }

        internal static string GetString(object obj, string name)
        {
            var val = GetMember(obj, name);
            return val as string ?? "";
        }

        internal static bool GetBool(object obj, string name, bool fallback = false)
        {
            object val;
            if (TryGetMember(obj, name, out val) && val is bool) return (bool)val;
            return fallback;
        }

        internal static object GetGameObject(object obj)
        {
            if (obj == null) return null;
            if (obj.GetType().GetMethod("SetActive", InstanceFlags, null, new[] { typeof(bool) }, null) != null)
                return obj;
            return GetMember(obj, "gameObject");
        }

        internal static string HierarchyPath(object gameObject)
        {
            if (gameObject == null) return "";
            var path = GetString(gameObject, "name");
            var transform = GetMember(gameObject, "transform");
            int guard = 0;
            while (transform != null && ++guard < 64)
            {
                var parent = GetMember(transform, "parent");
                if (parent == null) break;
                var parentName = GetString(parent, "name");
                if (!String.IsNullOrEmpty(parentName)) path = parentName + "/" + path;
                transform = parent;
            }
            return path;
        }

        internal static string ParentName(object gameObject)
        {
            if (gameObject == null) return "";
            var transform = GetMember(gameObject, "transform");
            var parent = transform == null ? null : GetMember(transform, "parent");
            return parent == null ? "" : GetString(parent, "name");
        }

        internal static string ScenePath(object gameObject)
        {
            if (gameObject == null) return "";
            var scene = GetMember(gameObject, "scene");
            if (scene == null) return "";
            var path = GetString(scene, "path");
            return !String.IsNullOrEmpty(path) ? path : GetString(scene, "name");
        }

        internal static object ReadFieldOnly(object obj, string name)
        {
            if (obj == null || String.IsNullOrEmpty(name)) return null;
            for (var current = obj.GetType(); current != null; current = current.BaseType)
            {
                var field = current.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null)
                {
                    try { return field.GetValue(obj); }
                    catch { return null; }
                }
            }
            return null;
        }

        // Strictly read-only: NEVER touches cloning Renderer.materials or Graphic.material getters!
        internal static List<object> ReadMaterialList(object component, bool isRenderer, out object rawCollection, MosaicHost host = null)
        {
            rawCollection = null;
            var list = new List<object>();
            if (component == null) return list;
            if (isRenderer)
            {
                rawCollection = GetMember(component, "sharedMaterials");
                if (rawCollection == null)
                {
                    var singleShared = GetMember(component, "sharedMaterial");
                    if (singleShared != null) list.Add(singleShared);
                    return list;
                }
                var enumerable = rawCollection as IEnumerable;
                if (enumerable != null)
                {
                    foreach (var item in enumerable) list.Add(item);
                    return list;
                }
                int count = CollectionCount(rawCollection);
                for (int i = 0; i < count; ++i) list.Add(GetIndexed(rawCollection, i));
                return list;
            }
            // Graphic: prefer sharedMaterial, then backing field m_Material (FieldInfo on Mono, SafeNativeMemory on IL2CPP).
            var graphicShared = GetMember(component, "sharedMaterial");
            if (graphicShared != null) { list.Add(graphicShared); return list; }
            var graphicField = ReadFieldOnly(component, "m_Material");
            if (graphicField != null) { list.Add(graphicField); return list; }
            if (host != null && host.TryReadMember != null)
            {
                for (var cur = component.GetType(); cur != null; cur = cur.BaseType)
                {
                    MemberInfo m = (MemberInfo)cur.GetField("m_Material", InstanceFlags | BindingFlags.DeclaredOnly)
                        ?? cur.GetProperty("m_Material", InstanceFlags | BindingFlags.DeclaredOnly);
                    if (m == null) continue;
                    object nativeMat;
                    if (host.TryReadMember(component, m, out nativeMat) && nativeMat != null)
                    {
                        list.Add(nativeMat);
                        return list;
                    }
                    break;
                }
            }
            return list;
        }

        internal static int CollectionCount(object collection)
        {
            if (collection == null) return 0;
            var arr = collection as Array;
            if (arr != null) return arr.Length;
            var icoll = collection as ICollection;
            if (icoll != null) return icoll.Count;
            var prop = collection.GetType().GetProperty("Length", InstanceFlags) ?? collection.GetType().GetProperty("Count", InstanceFlags);
            object countObj;
            if (prop == null || !UnsafeInteropGuard.TryGetPropertyValue(prop, collection, null, out countObj) || countObj == null)
                return 0;
            return Convert.ToInt32(countObj, CultureInfo.InvariantCulture);
        }

        internal static object GetIndexed(object collection, int index)
        {
            var arr = collection as Array;
            if (arr != null) return arr.GetValue(index);
            var list = collection as IList;
            if (list != null) return list[index];
            var getter = collection.GetType().GetMethod("get_Item", InstanceFlags, null, new[] { typeof(int) }, null);
            return getter == null || !UnsafeInteropGuard.IsSafe(getter) ? null : getter.Invoke(collection, new object[] { index });
        }

        internal static bool SetIndexed(object collection, int index, object value)
        {
            var arr = collection as Array;
            if (arr != null) { arr.SetValue(value, index); return true; }
            var list = collection as IList;
            if (list != null) { list[index] = value; return true; }
            MethodInfo setter = null;
            foreach (var m in collection.GetType().GetMethods(InstanceFlags))
            {
                if (m.Name != "set_Item") continue;
                var p = m.GetParameters();
                if (p.Length == 2 && p[0].ParameterType == typeof(int)) { setter = m; break; }
            }
            if (setter == null || !UnsafeInteropGuard.IsSafe(setter)) return false;
            setter.Invoke(collection, new[] { (object)index, value });
            return true;
        }

        internal static bool HasProperty(object material, string propName)
        {
            if (material == null || String.IsNullOrEmpty(propName)) return false;
            var m = material.GetType().GetMethod("HasProperty", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null || !UnsafeInteropGuard.IsSafe(m)) return false;
            return (bool)m.Invoke(material, new object[] { propName });
        }

        internal static float GetFloat(object material, string propName)
        {
            var m = material.GetType().GetMethod("GetFloat", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null || !UnsafeInteropGuard.IsSafe(m)) throw new InvalidOperationException("material-getfloat-unavailable");
            return Convert.ToSingle(m.Invoke(material, new object[] { propName }), CultureInfo.InvariantCulture);
        }

        internal static void SetFloat(object material, string propName, float value)
        {
            var m = material.GetType().GetMethod("SetFloat", InstanceFlags, null, new[] { typeof(string), typeof(float) }, null);
            if (m == null || !UnsafeInteropGuard.IsSafe(m)) throw new InvalidOperationException("material-setfloat-unavailable");
            m.Invoke(material, new object[] { propName, value });
        }

        internal static bool IsKeywordEnabled(object material, string keyword)
        {
            var m = material.GetType().GetMethod("IsKeywordEnabled", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m != null && UnsafeInteropGuard.IsSafe(m)) return (bool)m.Invoke(material, new object[] { keyword });
            var kws = GetKeywords(material);
            for (int i = 0; i < kws.Count; ++i)
                if (StringComparer.Ordinal.Equals(kws[i], keyword)) return true;
            return false;
        }

        internal static void DisableKeyword(object material, string keyword)
        {
            var m = material.GetType().GetMethod("DisableKeyword", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null || !UnsafeInteropGuard.IsSafe(m)) throw new InvalidOperationException("material-disablekeyword-unavailable");
            m.Invoke(material, new object[] { keyword });
        }

        internal static void EnableKeyword(object material, string keyword)
        {
            var m = material.GetType().GetMethod("EnableKeyword", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null || !UnsafeInteropGuard.IsSafe(m)) throw new InvalidOperationException("material-enablekeyword-unavailable");
            m.Invoke(material, new object[] { keyword });
        }

        internal static List<string> GetKeywords(object material)
        {
            var result = new List<string>();
            if (material == null) return result;
            var raw = GetMember(material, "shaderKeywords");
            if (raw == null) return result;
            var enumerable = raw as IEnumerable;
            if (enumerable != null)
            {
                foreach (var item in enumerable)
                {
                    var s = item as string;
                    if (!String.IsNullOrEmpty(s)) result.Add(s);
                }
                return result;
            }
            int count = CollectionCount(raw);
            for (int i = 0; i < count; ++i)
            {
                var s = GetIndexed(raw, i) as string;
                if (!String.IsNullOrEmpty(s)) result.Add(s);
            }
            return result;
        }

        internal static bool IsGameBehaviourType(Type type)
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
    }
}
