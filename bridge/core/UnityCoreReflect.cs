using System;
using System.Collections;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Reflection;

namespace UnityTools
{
    // Strip-proof cached reflection helpers for UnityEngine.CoreModule APIs
    // frequently removed by managed code stripping in retail Unity games:
    //   Application.runInBackground, Application.quitting, Time.fixedDeltaTime,
    //   Resources.FindObjectsOfTypeAll<T>/Resources.FindObjectsOfTypeAll(Type),
    //   Renderer.sharedMaterials, Scene.name.
    // Strict BCL-only (zero compile-time UnityEngine references), shared by Mono & IL2CPP bridges.
    public static class UnityCoreReflect
    {
        private const BindingFlags StaticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
        private static readonly object[] EmptyObjects = new object[0];
        private static readonly object[] BoxedTrue = new object[] { true };
        private static readonly object[] BoxedFalse = new object[] { false };
        private static readonly string[] CoreAssemblyCandidates = new[] { "UnityEngine.CoreModule", "UnityEngine" };

        private static readonly object _initLock = new object();
        private static readonly ConcurrentDictionary<string, Type> _typeCache = new ConcurrentDictionary<string, Type>(StringComparer.Ordinal);
        private static readonly ConcurrentDictionary<Type, MethodInfo> _genericFindCache = new ConcurrentDictionary<Type, MethodInfo>();

        private static Type _appTypeOverride;
        private static Type _timeTypeOverride;
        private static Type _resourcesTypeOverride;
        private static Type _objectTypeOverride;

        private static volatile bool _appResolved;
        private static MethodInfo _getRunInBg;
        private static MethodInfo _setRunInBg;
        private static MethodInfo _addQuitting;

        private static volatile bool _timeResolved;
        private static MethodInfo _getFixedDelta;
        private static MethodInfo _setFixedDelta;

        private static volatile bool _findResolved;
        private static MethodInfo _resFindNonGeneric;
        private static MethodInfo _resFindGenericDef;
        private static MethodInfo _objFindWithInactive;
        private static MethodInfo _objFindBasic;

        public static void ConfigureOverridesForTests(
            Type appType = null,
            Type timeType = null,
            Type resourcesType = null,
            Type objectType = null)
        {
            lock (_initLock)
            {
                _appTypeOverride = appType;
                _timeTypeOverride = timeType;
                _resourcesTypeOverride = resourcesType;
                _objectTypeOverride = objectType;
                _typeCache.Clear();
                _genericFindCache.Clear();
                _appResolved = false;
                _getRunInBg = null;
                _setRunInBg = null;
                _addQuitting = null;
                _timeResolved = false;
                _getFixedDelta = null;
                _setFixedDelta = null;
                _findResolved = false;
                _resFindNonGeneric = null;
                _resFindGenericDef = null;
                _objFindWithInactive = null;
                _objFindBasic = null;
            }
        }

        public static void ResetForTests()
        {
            ConfigureOverridesForTests(null, null, null, null);
        }

        internal static Type FindUnityType(string fullName)
        {
            if (String.IsNullOrEmpty(fullName)) return null;
            Type cached;
            if (_typeCache.TryGetValue(fullName, out cached)) return cached;

            Type found = null;
            for (int i = 0; i < CoreAssemblyCandidates.Length; ++i)
            {
                found = Type.GetType(fullName + ", " + CoreAssemblyCandidates[i], false);
                if (found != null) break;
            }
            if (found == null)
            {
                var assemblies = AppDomain.CurrentDomain.GetAssemblies();
                for (int i = 0; i < assemblies.Length; ++i)
                {
                    try
                    {
                        found = assemblies[i].GetType(fullName, false);
                        if (found != null) break;
                    }
                    catch { }
                }
            }
            _typeCache.TryAdd(fullName, found);
            return found;
        }

        private static void EnsureAppMembers()
        {
            if (_appResolved) return;
            lock (_initLock)
            {
                if (_appResolved) return;
                var appType = _appTypeOverride ?? FindUnityType("UnityEngine.Application");
                if (appType != null)
                {
                    var prop = appType.GetProperty("runInBackground", StaticFlags);
                    _getRunInBg = appType.GetMethod("get_runInBackground", StaticFlags, null, Type.EmptyTypes, null)
                        ?? (prop != null ? prop.GetGetMethod(true) : null);
                    _setRunInBg = appType.GetMethod("set_runInBackground", StaticFlags, null, new[] { typeof(bool) }, null)
                        ?? (prop != null ? prop.GetSetMethod(true) : null);

                    var addQ = appType.GetMethod("add_quitting", StaticFlags, null, new[] { typeof(Action) }, null);
                    if (addQ == null)
                    {
                        var ev = appType.GetEvent("quitting", StaticFlags);
                        var evAdd = ev != null ? ev.GetAddMethod(true) : null;
                        if (evAdd != null)
                        {
                            var ps = evAdd.GetParameters();
                            if (ps.Length == 1 && ps[0].ParameterType == typeof(Action))
                                addQ = evAdd;
                        }
                    }
                    _addQuitting = addQ;
                }
                _appResolved = true;
            }
        }

        public static bool TryGetRunInBackground(out bool value)
        {
            value = false;
            EnsureAppMembers();
            var getter = _getRunInBg;
            if (getter == null) return false;
            try
            {
                var raw = getter.Invoke(null, null);
                if (raw is bool)
                {
                    value = (bool)raw;
                    return true;
                }
                return false;
            }
            catch
            {
                return false;
            }
        }

        public static bool TrySetRunInBackground(bool value)
        {
            EnsureAppMembers();
            var setter = _setRunInBg;
            if (setter == null) return false;
            try
            {
                setter.Invoke(null, value ? BoxedTrue : BoxedFalse);
                return true;
            }
            catch
            {
                return false;
            }
        }

        public static bool TryHookApplicationQuitting(Action handler)
        {
            if (handler == null) return false;
            EnsureAppMembers();
            var addMethod = _addQuitting;
            if (addMethod == null) return false;
            try
            {
                addMethod.Invoke(null, new object[] { handler });
                return true;
            }
            catch
            {
                return false;
            }
        }

        private static void EnsureTimeMembers()
        {
            if (_timeResolved) return;
            lock (_initLock)
            {
                if (_timeResolved) return;
                var timeType = _timeTypeOverride ?? FindUnityType("UnityEngine.Time");
                if (timeType != null)
                {
                    var prop = timeType.GetProperty("fixedDeltaTime", StaticFlags);
                    _getFixedDelta = timeType.GetMethod("get_fixedDeltaTime", StaticFlags, null, Type.EmptyTypes, null)
                        ?? (prop != null ? prop.GetGetMethod(true) : null);
                    _setFixedDelta = timeType.GetMethod("set_fixedDeltaTime", StaticFlags, null, new[] { typeof(float) }, null)
                        ?? (prop != null ? prop.GetSetMethod(true) : null);
                }
                _timeResolved = true;
            }
        }

        public static bool TryGetFixedDeltaTime(out float value)
        {
            value = 0.02f;
            EnsureTimeMembers();
            var getter = _getFixedDelta;
            if (getter == null) return false;
            try
            {
                var raw = getter.Invoke(null, null);
                if (raw == null) return false;
                value = Convert.ToSingle(raw, CultureInfo.InvariantCulture);
                return true;
            }
            catch
            {
                return false;
            }
        }

        public static float GetFixedDeltaTime(float fallback = 0.02f)
        {
            float value;
            return TryGetFixedDeltaTime(out value) ? value : fallback;
        }

        public static bool TrySetFixedDeltaTime(float value)
        {
            EnsureTimeMembers();
            var setter = _setFixedDelta;
            if (setter == null) return false;
            try
            {
                setter.Invoke(null, new object[] { value });
                return true;
            }
            catch
            {
                return false;
            }
        }

        private static void EnsureFindMembers()
        {
            if (_findResolved) return;
            lock (_initLock)
            {
                if (_findResolved) return;
                var resType = _resourcesTypeOverride ?? FindUnityType("UnityEngine.Resources");
                if (resType != null)
                {
                    _resFindNonGeneric = resType.GetMethod("FindObjectsOfTypeAll", StaticFlags, null, new[] { typeof(Type) }, null);
                    foreach (var m in resType.GetMethods(StaticFlags))
                    {
                        if (m.Name == "FindObjectsOfTypeAll" && m.IsGenericMethodDefinition && m.GetParameters().Length == 0)
                        {
                            _resFindGenericDef = m;
                            break;
                        }
                    }
                }
                var objType = _objectTypeOverride ?? FindUnityType("UnityEngine.Object");
                if (objType != null)
                {
                    _objFindWithInactive = objType.GetMethod("FindObjectsOfType", StaticFlags, null, new[] { typeof(Type), typeof(bool) }, null);
                    _objFindBasic = objType.GetMethod("FindObjectsOfType", StaticFlags, null, new[] { typeof(Type) }, null);
                }
                _findResolved = true;
            }
        }

        private static object[] MaterializeCollection(object raw)
        {
            if (raw == null) return EmptyObjects;
            var objArr = raw as object[];
            if (objArr != null) return objArr;
            var arr = raw as Array;
            if (arr != null)
            {
                int len = arr.Length;
                if (len == 0) return EmptyObjects;
                var copy = new object[len];
                for (int i = 0; i < len; ++i) copy[i] = arr.GetValue(i);
                return copy;
            }
            var enumerable = raw as IEnumerable;
            if (enumerable != null)
            {
                var list = new List<object>();
                foreach (var item in enumerable) list.Add(item);
                return list.Count == 0 ? EmptyObjects : list.ToArray();
            }
            int count = MosaicReflect.CollectionCount(raw);
            if (count <= 0) return EmptyObjects;
            var result = new object[count];
            for (int i = 0; i < count; ++i) result[i] = MosaicReflect.GetIndexed(raw, i);
            return result;
        }

        public static object[] FindObjectsOfTypeAll(Type targetType)
        {
            if (targetType == null) return EmptyObjects;
            EnsureFindMembers();

            if (_resFindNonGeneric != null)
            {
                try { return MaterializeCollection(_resFindNonGeneric.Invoke(null, new object[] { targetType })); }
                catch { }
            }

            if (_resFindGenericDef != null)
            {
                MethodInfo closed;
                if (!_genericFindCache.TryGetValue(targetType, out closed))
                {
                    try { closed = _resFindGenericDef.MakeGenericMethod(targetType); }
                    catch { closed = null; }
                    _genericFindCache.TryAdd(targetType, closed);
                }
                if (closed != null)
                {
                    try { return MaterializeCollection(closed.Invoke(null, null)); }
                    catch { }
                }
            }

            if (_objFindWithInactive != null)
            {
                try { return MaterializeCollection(_objFindWithInactive.Invoke(null, new object[] { targetType, true })); }
                catch { }
            }

            if (_objFindBasic != null)
            {
                try { return MaterializeCollection(_objFindBasic.Invoke(null, new object[] { targetType })); }
                catch { }
            }

            return EmptyObjects;
        }

        public static T[] FindObjectsOfTypeAll<T>() where T : class
        {
            var raw = FindObjectsOfTypeAll(typeof(T));
            if (raw == null || raw.Length == 0) return new T[0];
            var result = new List<T>(raw.Length);
            for (int i = 0; i < raw.Length; ++i)
            {
                var typed = raw[i] as T;
                if (typed != null) result.Add(typed);
            }
            return result.ToArray();
        }

        // Strictly read-only: reads sharedMaterials -> falls back to sharedMaterial -> empty.
        // Never touches cloning material/materials getters.
        public static object[] GetRendererSharedMaterials(object renderer)
        {
            if (renderer == null) return EmptyObjects;
            object raw;
            try
            {
                if (MosaicReflect.TryGetMember(renderer, "sharedMaterials", out raw) && raw != null)
                    return MaterializeCollection(raw);
            }
            catch { }

            object single;
            try
            {
                if (MosaicReflect.TryGetMember(renderer, "sharedMaterial", out single) && single != null)
                    return new[] { single };
            }
            catch { }

            return EmptyObjects;
        }

        public static string GetSceneName(object scene, string scenePath = null)
        {
            if (scene != null)
            {
                object rawName;
                try
                {
                    if (MosaicReflect.TryGetMember(scene, "name", out rawName))
                    {
                        var name = rawName as string;
                        if (!String.IsNullOrEmpty(name)) return name;
                    }
                }
                catch { }
            }

            var path = scenePath;
            if (String.IsNullOrEmpty(path) && scene != null)
            {
                try { path = MosaicReflect.GetString(scene, "path"); }
                catch { path = ""; }
            }
            if (!String.IsNullOrEmpty(path))
            {
                try
                {
                    var fromPath = Path.GetFileNameWithoutExtension(path);
                    if (!String.IsNullOrEmpty(fromPath)) return fromPath;
                }
                catch { }
            }
            return "";
        }
    }
}
