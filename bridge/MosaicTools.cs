using System;
using System.Collections;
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
        public Func<string, object> Resolve;
        public Func<object, string> Register;
        public Func<object, object> Project = value => value;
        public Func<object, bool> IsAlive = value => value != null;
        public Func<object, object, bool> SameObject = (a, b) => ReferenceEquals(a, b);
        public Func<MemberInfo, bool> IsField = member => member is FieldInfo && !((FieldInfo)member).IsLiteral;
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

        internal static object GetMember(object obj, string name)
        {
            if (obj == null) return null;
            for (var type = obj.GetType(); type != null; type = type.BaseType)
            {
                var prop = type.GetProperty(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.CanRead && prop.GetIndexParameters().Length == 0)
                    return prop.GetValue(obj, null);
                var field = type.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null)
                    return field.GetValue(obj);
            }
            return null;
        }

        internal static bool TryGetMember(object obj, string name, out object value)
        {
            value = null;
            if (obj == null) return false;
            for (var type = obj.GetType(); type != null; type = type.BaseType)
            {
                var prop = type.GetProperty(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.CanRead && prop.GetIndexParameters().Length == 0)
                {
                    value = prop.GetValue(obj, null);
                    return true;
                }
                var field = type.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null)
                {
                    value = field.GetValue(obj);
                    return true;
                }
            }
            return false;
        }

        internal static bool SetMember(object obj, string name, object value)
        {
            if (obj == null) return false;
            for (var type = obj.GetType(); type != null; type = type.BaseType)
            {
                var prop = type.GetProperty(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (prop != null && prop.CanWrite && prop.GetIndexParameters().Length == 0)
                {
                    prop.SetValue(obj, value, null);
                    return true;
                }
                var field = type.GetField(name, InstanceFlags | BindingFlags.DeclaredOnly);
                if (field != null && !field.IsInitOnly && !field.IsLiteral)
                {
                    field.SetValue(obj, value);
                    return true;
                }
            }
            return false;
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

        internal static List<object> ReadMaterialList(object component, bool isRenderer, out object rawCollection)
        {
            rawCollection = null;
            var list = new List<object>();
            if (component == null) return list;
            if (isRenderer)
            {
                rawCollection = GetMember(component, "sharedMaterials") ?? GetMember(component, "materials");
                if (rawCollection == null) return list;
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
            var single = GetMember(component, "material");
            if (single != null) list.Add(single);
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
            return prop == null ? 0 : Convert.ToInt32(prop.GetValue(collection, null), CultureInfo.InvariantCulture);
        }

        internal static object GetIndexed(object collection, int index)
        {
            var arr = collection as Array;
            if (arr != null) return arr.GetValue(index);
            var list = collection as IList;
            if (list != null) return list[index];
            var getter = collection.GetType().GetMethod("get_Item", InstanceFlags, null, new[] { typeof(int) }, null);
            return getter == null ? null : getter.Invoke(collection, new object[] { index });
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
            if (setter == null) return false;
            setter.Invoke(collection, new[] { (object)index, value });
            return true;
        }

        internal static bool HasProperty(object material, string propName)
        {
            if (material == null || String.IsNullOrEmpty(propName)) return false;
            var m = material.GetType().GetMethod("HasProperty", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null) return false;
            return (bool)m.Invoke(material, new object[] { propName });
        }

        internal static float GetFloat(object material, string propName)
        {
            var m = material.GetType().GetMethod("GetFloat", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null) throw new InvalidOperationException("material-getfloat-unavailable");
            return Convert.ToSingle(m.Invoke(material, new object[] { propName }), CultureInfo.InvariantCulture);
        }

        internal static void SetFloat(object material, string propName, float value)
        {
            var m = material.GetType().GetMethod("SetFloat", InstanceFlags, null, new[] { typeof(string), typeof(float) }, null);
            if (m == null) throw new InvalidOperationException("material-setfloat-unavailable");
            m.Invoke(material, new object[] { propName, value });
        }

        internal static bool IsKeywordEnabled(object material, string keyword)
        {
            var m = material.GetType().GetMethod("IsKeywordEnabled", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m != null) return (bool)m.Invoke(material, new object[] { keyword });
            var kws = GetKeywords(material);
            for (int i = 0; i < kws.Count; ++i)
                if (StringComparer.Ordinal.Equals(kws[i], keyword)) return true;
            return false;
        }

        internal static void DisableKeyword(object material, string keyword)
        {
            var m = material.GetType().GetMethod("DisableKeyword", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null) throw new InvalidOperationException("material-disablekeyword-unavailable");
            m.Invoke(material, new object[] { keyword });
        }

        internal static void EnableKeyword(object material, string keyword)
        {
            var m = material.GetType().GetMethod("EnableKeyword", InstanceFlags, null, new[] { typeof(string) }, null);
            if (m == null) throw new InvalidOperationException("material-enablekeyword-unavailable");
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
