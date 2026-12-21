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
    //   Resources.FindObjectsOfTypeAll<T>/Resources.FindObjectsOfTypeAll(Type|Il2CppSystem.Type),
    //   Renderer.sharedMaterials, Scene.name.
    // Strict BCL-only (zero compile-time UnityEngine / Il2CppInterop references), shared by Mono & IL2CPP bridges.
    public static class UnityCoreReflect
    {
        private const BindingFlags StaticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
        private const BindingFlags InstanceFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance;
        private static readonly object[] EmptyObjects = new object[0];
        private static readonly object[] BoxedTrue = new object[] { true };
        private static readonly object[] BoxedFalse = new object[] { false };
        private static readonly string[] CoreAssemblyCandidates = new[] { "UnityEngine.CoreModule", "UnityEngine" };
        private static readonly object NullSentinel = new object();

        private static readonly object _initLock = new object();
        private static readonly ConcurrentDictionary<string, Type> _typeCache = new ConcurrentDictionary<string, Type>(StringComparer.Ordinal);
        private static readonly ConcurrentDictionary<Type, MethodInfo> _genericFindCache = new ConcurrentDictionary<Type, MethodInfo>();
        private static readonly ConcurrentDictionary<Type, object> _il2cppTypeCache = new ConcurrentDictionary<Type, object>();

        private static Type _appTypeOverride;
        private static Type _timeTypeOverride;
        private static Type _resourcesTypeOverride;
        private static Type _objectTypeOverride;
        private static Type _rendererTypeOverride;
        private static Type _il2cppTypeClassOverride;
        private static Type _il2cppSystemTypeOverride;

        private static volatile bool _appResolved;
        private static MethodInfo _getRunInBg;
        private static MethodInfo _setRunInBg;
        private static MethodInfo _addQuitting;
        private static MethodInfo _addLogReceived;
        private static MethodInfo _removeLogReceived;
        private static PropertyInfo _logReceivedProp;
        private static Type _logHandlerType;
        private static Type _logTypeArg;
        private static readonly object _logLock = new object();
        private static readonly List<Action<string, string, int>> _logCallbacks = new List<Action<string, string, int>>();
        private static bool _logHookInstalled;
        private static object _installedLogHandler;

        private static volatile bool _timeResolved;
        private static MethodInfo _getFixedDelta;
        private static MethodInfo _setFixedDelta;

        private static volatile bool _il2cppTypeResolved;
        private static Type _il2cppSystemType;
        private static MethodInfo _il2cppTypeFromWithThrow;
        private static MethodInfo _il2cppTypeFromBasic;

        private static volatile bool _findResolved;
        private static MethodInfo _resFindNonGeneric;
        private static MethodInfo _resFindIl2Cpp;
        private static MethodInfo _resFindGenericDef;
        private static MethodInfo _objFindAllIl2Cpp;
        private static MethodInfo _objFindWithInactive;
        private static MethodInfo _objFindIl2CppWithInactive;
        private static MethodInfo _objFindBasic;
        private static MethodInfo _objFindIl2CppBasic;

        private static volatile bool _rendererResolved;
        private static bool _hasRendererSharedMaterials;
        private static readonly ConcurrentDictionary<string, OverrideFindPlan> _overrideFindCache = new ConcurrentDictionary<string, OverrideFindPlan>(StringComparer.Ordinal);

        private sealed class OverrideFindPlan
        {
            public MethodInfo Method;
            public object Arg;
            public bool TakesArg;
        }

        public static void ConfigureOverridesForTests(
            Type appType = null,
            Type timeType = null,
            Type resourcesType = null,
            Type objectType = null,
            Type rendererType = null,
            Type il2cppTypeClass = null,
            Type il2cppSystemType = null)
        {
            lock (_initLock)
            {
                _appTypeOverride = appType;
                _timeTypeOverride = timeType;
                _resourcesTypeOverride = resourcesType;
                _objectTypeOverride = objectType;
                _rendererTypeOverride = rendererType;
                _il2cppTypeClassOverride = il2cppTypeClass;
                _il2cppSystemTypeOverride = il2cppSystemType;
                _typeCache.Clear();
                _genericFindCache.Clear();
                _il2cppTypeCache.Clear();
                _overrideFindCache.Clear();
                DetachLogHookLocked();
                _appResolved = false;
                _getRunInBg = null;
                _setRunInBg = null;
                _addQuitting = null;
                _addLogReceived = null;
                _removeLogReceived = null;
                _logReceivedProp = null;
                _logHandlerType = null;
                _logTypeArg = null;
                _timeResolved = false;
                _getFixedDelta = null;
                _setFixedDelta = null;
                _il2cppTypeResolved = false;
                _il2cppSystemType = null;
                _il2cppTypeFromWithThrow = null;
                _il2cppTypeFromBasic = null;
                _findResolved = false;
                _resFindNonGeneric = null;
                _resFindIl2Cpp = null;
                _resFindGenericDef = null;
                _objFindAllIl2Cpp = null;
                _objFindWithInactive = null;
                _objFindIl2CppWithInactive = null;
                _objFindBasic = null;
                _objFindIl2CppBasic = null;
                _rendererResolved = false;
                _hasRendererSharedMaterials = false;
            }
        }

        public static void ResetForTests()
        {
            ConfigureOverridesForTests(null, null, null, null, null, null, null);
        }

        public static bool HasRunInBackground
        {
            get { EnsureAppMembers(); return _getRunInBg != null || _setRunInBg != null; }
        }

        public static bool HasApplicationQuitting
        {
            get { EnsureAppMembers(); return _addQuitting != null; }
        }

        public static bool HasApplicationLogMessageReceived
        {
            get
            {
                EnsureAppMembers();
                return _logHandlerType != null
                    && _logTypeArg != null
                    && (_addLogReceived != null || (_logReceivedProp != null && _logReceivedProp.CanWrite));
            }
        }

        public static bool HasFixedDeltaTime
        {
            get { EnsureTimeMembers(); return _getFixedDelta != null && _setFixedDelta != null; }
        }

        public static bool HasFindObjectsOfTypeAll
        {
            get
            {
                EnsureFindMembers();
                bool hasIl2CppConv = _il2cppTypeFromWithThrow != null || _il2cppTypeFromBasic != null;
                return _resFindNonGeneric != null
                    || _resFindGenericDef != null
                    || _objFindWithInactive != null
                    || _objFindBasic != null
                    || (hasIl2CppConv && (_resFindIl2Cpp != null
                        || _objFindAllIl2Cpp != null
                        || _objFindIl2CppWithInactive != null
                        || _objFindIl2CppBasic != null));
            }
        }

        public static bool HasRendererSharedMaterials
        {
            get
            {
                EnsureRendererMembers();
                return _hasRendererSharedMaterials;
            }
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

        private static void EnsureIl2CppTypeConverter()
        {
            if (_il2cppTypeResolved) return;
            lock (_initLock)
            {
                if (_il2cppTypeResolved) return;
                _il2cppSystemType = _il2cppSystemTypeOverride ?? FindUnityType("Il2CppSystem.Type");
                var convType = _il2cppTypeClassOverride ?? FindUnityType("Il2CppInterop.Runtime.Il2CppType");
                if (convType != null)
                {
                    _il2cppTypeFromWithThrow = SafeMethod(convType.GetMethod("From", StaticFlags, null, new[] { typeof(Type), typeof(bool) }, null));
                    _il2cppTypeFromBasic = SafeMethod(convType.GetMethod("From", StaticFlags, null, new[] { typeof(Type) }, null));
                    if (_il2cppSystemType == null)
                    {
                        var sample = _il2cppTypeFromWithThrow ?? _il2cppTypeFromBasic;
                        if (sample != null) _il2cppSystemType = sample.ReturnType;
                    }
                }
                _il2cppTypeResolved = true;
            }
        }

        internal static Type Il2CppSystemType
        {
            get { EnsureIl2CppTypeConverter(); return _il2cppSystemType; }
        }

        internal static object ToIl2CppType(Type managedType)
        {
            if (managedType == null) return null;
            EnsureIl2CppTypeConverter();
            if (_il2cppTypeFromWithThrow == null && _il2cppTypeFromBasic == null) return null;

            object cached;
            if (_il2cppTypeCache.TryGetValue(managedType, out cached))
                return ReferenceEquals(cached, NullSentinel) ? null : cached;

            object converted = null;
            try
            {
                if (_il2cppTypeFromWithThrow != null && UnsafeInteropGuard.IsSafe(_il2cppTypeFromWithThrow))
                    converted = _il2cppTypeFromWithThrow.Invoke(null, new object[] { managedType, false });
                else if (_il2cppTypeFromBasic != null && UnsafeInteropGuard.IsSafe(_il2cppTypeFromBasic))
                    converted = _il2cppTypeFromBasic.Invoke(null, new object[] { managedType });
            }
            catch
            {
                converted = null;
            }
            _il2cppTypeCache.TryAdd(managedType, converted ?? NullSentinel);
            return converted;
        }

        private static void EnsureRendererMembers()
        {
            if (_rendererResolved) return;
            lock (_initLock)
            {
                if (_rendererResolved) return;
                var rType = _rendererTypeOverride ?? FindUnityType("UnityEngine.Renderer");
                if (rType != null)
                {
                    var pArr = rType.GetProperty("sharedMaterials", InstanceFlags);
                    var pSingle = rType.GetProperty("sharedMaterial", InstanceFlags);
                    _hasRendererSharedMaterials = (pArr != null && pArr.CanRead) || (pSingle != null && pSingle.CanRead);
                }
                _rendererResolved = true;
            }
        }

        private static MethodInfo SafeMethod(MethodInfo method)
        {
            return method != null && UnsafeInteropGuard.IsSafe(method) ? method : null;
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
                    _getRunInBg = SafeMethod(appType.GetMethod("get_runInBackground", StaticFlags, null, Type.EmptyTypes, null)
                        ?? (prop != null ? prop.GetGetMethod(true) : null));
                    _setRunInBg = SafeMethod(appType.GetMethod("set_runInBackground", StaticFlags, null, new[] { typeof(bool) }, null)
                        ?? (prop != null ? prop.GetSetMethod(true) : null));

                    var addQ = SafeMethod(appType.GetMethod("add_quitting", StaticFlags, null, new[] { typeof(Action) }, null));
                    if (addQ == null)
                    {
                        var ev = appType.GetEvent("quitting", StaticFlags);
                        var evAdd = SafeMethod(ev != null ? ev.GetAddMethod(true) : null);
                        if (evAdd != null)
                        {
                            var ps = evAdd.GetParameters();
                            if (ps.Length == 1 && ps[0].ParameterType == typeof(Action))
                                addQ = evAdd;
                        }
                    }
                    _addQuitting = addQ;

                    MethodInfo addLog = null;
                    MethodInfo removeLog = null;
                    var logEv = appType.GetEvent("logMessageReceived", StaticFlags);
                    if (logEv != null)
                    {
                        addLog = SafeMethod(logEv.GetAddMethod(true));
                        removeLog = SafeMethod(logEv.GetRemoveMethod(true));
                    }
                    if (addLog == null) addLog = SafeMethod(appType.GetMethod("add_logMessageReceived", StaticFlags));
                    if (removeLog == null) removeLog = SafeMethod(appType.GetMethod("remove_logMessageReceived", StaticFlags));
                    var logProp = appType.GetProperty("logMessageReceived", StaticFlags);
                    if (logProp != null && (!UnsafeInteropGuard.IsSafe(logProp.GetGetMethod(true)) || !UnsafeInteropGuard.IsSafe(logProp.GetSetMethod(true))))
                        logProp = null;

                    Type logHandlerType = null;
                    if (addLog != null && addLog.GetParameters().Length == 1)
                        logHandlerType = addLog.GetParameters()[0].ParameterType;
                    else if (logProp != null && logProp.CanWrite)
                        logHandlerType = logProp.PropertyType;

                    Type logTypeArg = null;
                    if (logHandlerType != null)
                    {
                        var invoke = logHandlerType.GetMethod("Invoke", InstanceFlags);
                        if (invoke != null)
                        {
                            var ps = invoke.GetParameters();
                            if (ps.Length == 3 && ps[0].ParameterType == typeof(string) && ps[1].ParameterType == typeof(string))
                                logTypeArg = ps[2].ParameterType;
                        }
                    }

                    _addLogReceived = addLog;
                    _removeLogReceived = removeLog;
                    _logReceivedProp = logProp;
                    _logHandlerType = logTypeArg != null ? logHandlerType : null;
                    _logTypeArg = logTypeArg;
                }
                _appResolved = true;
            }
        }

        private static void DetachLogHookLocked()
        {
            object handler;
            MethodInfo removeMethod;
            lock (_logLock)
            {
                handler = _installedLogHandler;
                removeMethod = _removeLogReceived;
                _installedLogHandler = null;
                _logHookInstalled = false;
                _logCallbacks.Clear();
            }
            if (handler != null && removeMethod != null && UnsafeInteropGuard.IsSafe(removeMethod))
            {
                try { removeMethod.Invoke(null, new[] { handler }); } catch { }
            }
        }

        private static void OnApplicationLogMessageReceived<TLogType>(string condition, string stackTrace, TLogType type)
        {
            Action<string, string, int>[] snapshot;
            lock (_logLock)
            {
                if (_logCallbacks.Count == 0) return;
                snapshot = _logCallbacks.ToArray();
            }
            int typeCode = 0;
            try { typeCode = Convert.ToInt32(type, CultureInfo.InvariantCulture); } catch { }
            for (int i = 0; i < snapshot.Length; ++i)
            {
                try { snapshot[i](condition, stackTrace, typeCode); } catch { }
            }
        }

        internal static object ConvertLogDelegateForIl2Cpp(Type targetHandlerType, Delegate clrDelegate)
        {
            var delegateSupport = FindUnityType("Il2CppInterop.Runtime.DelegateSupport");
            if (delegateSupport != null)
            {
                foreach (var method in delegateSupport.GetMethods(StaticFlags))
                {
                    if (method.Name == "ConvertDelegate" && method.IsGenericMethodDefinition && method.GetParameters().Length == 1)
                    {
                        try
                        {
                            var closed = method.MakeGenericMethod(targetHandlerType);
                            if (UnsafeInteropGuard.IsSafe(closed))
                                return closed.Invoke(null, new object[] { clrDelegate });
                        }
                        catch { }
                    }
                }
            }
            var implicitOp = SafeMethod(targetHandlerType.GetMethod("op_Implicit", StaticFlags, null, new[] { clrDelegate.GetType() }, null));
            if (implicitOp != null)
            {
                try { return implicitOp.Invoke(null, new object[] { clrDelegate }); } catch { }
            }
            return null;
        }

        public static bool TryHookApplicationLogMessageReceived(Action<string, string, int> callback)
        {
            if (callback == null) return false;
            EnsureAppMembers();
            var handlerType = _logHandlerType;
            var logTypeArg = _logTypeArg;
            var addMethod = _addLogReceived;
            var prop = _logReceivedProp;
            if (handlerType == null || logTypeArg == null || (addMethod == null && (prop == null || !prop.CanWrite)))
                return false;

            lock (_logLock)
            {
                if (!_logHookInstalled)
                {
                    object handlerArg;
                    try
                    {
                        var open = typeof(UnityCoreReflect).GetMethod("OnApplicationLogMessageReceived", StaticFlags);
                        var closed = open.MakeGenericMethod(logTypeArg);
                        if (typeof(Delegate).IsAssignableFrom(handlerType))
                        {
                            handlerArg = Delegate.CreateDelegate(handlerType, closed);
                        }
                        else
                        {
                            var clrActionType = typeof(Action<,,>).MakeGenericType(typeof(string), typeof(string), logTypeArg);
                            var clrDelegate = Delegate.CreateDelegate(clrActionType, closed);
                            handlerArg = ConvertLogDelegateForIl2Cpp(handlerType, clrDelegate);
                        }
                    }
                    catch
                    {
                        return false;
                    }
                    if (handlerArg == null) return false;

                    bool subscribed = false;
                    if (addMethod != null && UnsafeInteropGuard.IsSafe(addMethod))
                    {
                        try
                        {
                            addMethod.Invoke(null, new[] { handlerArg });
                            subscribed = true;
                        }
                        catch { }
                    }
                    if (!subscribed && prop != null && prop.CanWrite)
                    {
                        var propGet = prop.GetGetMethod(true);
                        var propSet = prop.GetSetMethod(true);
                        if (propSet != null && UnsafeInteropGuard.IsSafe(propSet) && (propGet == null || UnsafeInteropGuard.IsSafe(propGet)))
                        {
                            try
                            {
                                var current = prop.CanRead && propGet != null ? prop.GetValue(null, null) : null;
                                object combined = null;
                                if (current == null) combined = handlerArg;
                                else if (current is Delegate && handlerArg is Delegate) combined = Delegate.Combine((Delegate)current, (Delegate)handlerArg);
                                else
                                {
                                    var addOp = SafeMethod(handlerType.GetMethod("op_Addition", StaticFlags, null, new[] { handlerType, handlerType }, null));
                                    if (addOp != null) combined = addOp.Invoke(null, new[] { current, handlerArg });
                                    if (combined == null)
                                    {
                                        var il2cppDel = FindUnityType("Il2CppSystem.Delegate");
                                        var combine = il2cppDel != null ? SafeMethod(il2cppDel.GetMethod("Combine", StaticFlags, null, new[] { il2cppDel, il2cppDel }, null)) : null;
                                        if (combine != null)
                                        {
                                            var merged = combine.Invoke(null, new[] { current, handlerArg });
                                            combined = merged != null && handlerType.IsInstanceOfType(merged) ? merged : null;
                                        }
                                    }
                                }
                                if (combined != null)
                                {
                                    prop.SetValue(null, combined, null);
                                    subscribed = true;
                                }
                            }
                            catch { }
                        }
                    }
                    if (!subscribed) return false;
                    _installedLogHandler = handlerArg;
                    _logHookInstalled = true;
                }

                if (!_logCallbacks.Contains(callback))
                    _logCallbacks.Add(callback);
                return true;
            }
        }

        public static bool TryGetRunInBackground(out bool value)
        {
            value = false;
            EnsureAppMembers();
            var getter = _getRunInBg;
            if (getter == null || !UnsafeInteropGuard.IsSafe(getter)) return false;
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
            if (setter == null || !UnsafeInteropGuard.IsSafe(setter)) return false;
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
            if (addMethod == null || !UnsafeInteropGuard.IsSafe(addMethod)) return false;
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
                    _getFixedDelta = SafeMethod(timeType.GetMethod("get_fixedDeltaTime", StaticFlags, null, Type.EmptyTypes, null)
                        ?? (prop != null ? prop.GetGetMethod(true) : null));
                    _setFixedDelta = SafeMethod(timeType.GetMethod("set_fixedDeltaTime", StaticFlags, null, new[] { typeof(float) }, null)
                        ?? (prop != null ? prop.GetSetMethod(true) : null));
                }
                _timeResolved = true;
            }
        }

        public static bool TryGetFixedDeltaTime(out float value)
        {
            value = 0.02f;
            EnsureTimeMembers();
            var getter = _getFixedDelta;
            if (getter == null || !UnsafeInteropGuard.IsSafe(getter)) return false;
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
            if (setter == null || !UnsafeInteropGuard.IsSafe(setter)) return false;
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

        private static bool IsIl2CppTypeParam(Type paramType, Type il2cppSysType)
        {
            if (paramType == null) return false;
            if (il2cppSysType != null && paramType == il2cppSysType) return true;
            return String.Equals(paramType.FullName, "Il2CppSystem.Type", StringComparison.Ordinal);
        }

        private static void EnsureFindMembers()
        {
            if (_findResolved) return;
            EnsureIl2CppTypeConverter();
            lock (_initLock)
            {
                if (_findResolved) return;
                var il2cppSys = _il2cppSystemType;
                var resType = _resourcesTypeOverride ?? FindUnityType("UnityEngine.Resources");
                if (resType != null)
                {
                    _resFindNonGeneric = SafeMethod(resType.GetMethod("FindObjectsOfTypeAll", StaticFlags, null, new[] { typeof(Type) }, null));
                    foreach (var m in resType.GetMethods(StaticFlags))
                    {
                        if (m.Name != "FindObjectsOfTypeAll" || !UnsafeInteropGuard.IsSafe(m)) continue;
                        if (m.IsGenericMethodDefinition && m.GetParameters().Length == 0 && _resFindGenericDef == null)
                        {
                            _resFindGenericDef = m;
                            continue;
                        }
                        if (!m.IsGenericMethodDefinition)
                        {
                            var ps = m.GetParameters();
                            if (ps.Length == 1 && IsIl2CppTypeParam(ps[0].ParameterType, il2cppSys) && _resFindIl2Cpp == null)
                                _resFindIl2Cpp = m;
                        }
                    }
                }
                var objType = _objectTypeOverride ?? FindUnityType("UnityEngine.Object");
                if (objType != null)
                {
                    _objFindWithInactive = SafeMethod(objType.GetMethod("FindObjectsOfType", StaticFlags, null, new[] { typeof(Type), typeof(bool) }, null));
                    _objFindBasic = SafeMethod(objType.GetMethod("FindObjectsOfType", StaticFlags, null, new[] { typeof(Type) }, null));
                    foreach (var m in objType.GetMethods(StaticFlags))
                    {
                        if (m.IsGenericMethodDefinition || !UnsafeInteropGuard.IsSafe(m)) continue;
                        var ps = m.GetParameters();
                        if (m.Name == "FindObjectsOfTypeAll" && ps.Length == 1 && IsIl2CppTypeParam(ps[0].ParameterType, il2cppSys) && _objFindAllIl2Cpp == null)
                            _objFindAllIl2Cpp = m;
                        else if (m.Name == "FindObjectsOfType" && ps.Length == 2 && IsIl2CppTypeParam(ps[0].ParameterType, il2cppSys) && ps[1].ParameterType == typeof(bool) && _objFindIl2CppWithInactive == null)
                            _objFindIl2CppWithInactive = m;
                        else if (m.Name == "FindObjectsOfType" && ps.Length == 1 && IsIl2CppTypeParam(ps[0].ParameterType, il2cppSys) && _objFindIl2CppBasic == null)
                            _objFindIl2CppBasic = m;
                    }
                }
                _findResolved = true;
            }
        }

        internal static object[] MaterializeCollection(object raw)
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

            if (_resFindNonGeneric != null && UnsafeInteropGuard.IsSafe(_resFindNonGeneric))
            {
                try { return MaterializeCollection(_resFindNonGeneric.Invoke(null, new object[] { targetType })); }
                catch { }
            }

            if (_resFindIl2Cpp != null && UnsafeInteropGuard.IsSafe(_resFindIl2Cpp))
            {
                var nativeType = ToIl2CppType(targetType);
                if (nativeType != null)
                {
                    try { return MaterializeCollection(_resFindIl2Cpp.Invoke(null, new object[] { nativeType })); }
                    catch { }
                }
            }

            if (_objFindAllIl2Cpp != null && UnsafeInteropGuard.IsSafe(_objFindAllIl2Cpp))
            {
                var nativeType = ToIl2CppType(targetType);
                if (nativeType != null)
                {
                    try { return MaterializeCollection(_objFindAllIl2Cpp.Invoke(null, new object[] { nativeType })); }
                    catch { }
                }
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
                if (closed != null && UnsafeInteropGuard.IsSafe(closed))
                {
                    try { return MaterializeCollection(closed.Invoke(null, null)); }
                    catch { }
                }
            }

            if (_objFindWithInactive != null && UnsafeInteropGuard.IsSafe(_objFindWithInactive))
            {
                try { return MaterializeCollection(_objFindWithInactive.Invoke(null, new object[] { targetType, true })); }
                catch { }
            }

            if (_objFindIl2CppWithInactive != null && UnsafeInteropGuard.IsSafe(_objFindIl2CppWithInactive))
            {
                var nativeType = ToIl2CppType(targetType);
                if (nativeType != null)
                {
                    try { return MaterializeCollection(_objFindIl2CppWithInactive.Invoke(null, new object[] { nativeType, true })); }
                    catch { }
                }
            }

            if (_objFindBasic != null && UnsafeInteropGuard.IsSafe(_objFindBasic))
            {
                try { return MaterializeCollection(_objFindBasic.Invoke(null, new object[] { targetType })); }
                catch { }
            }

            if (_objFindIl2CppBasic != null && UnsafeInteropGuard.IsSafe(_objFindIl2CppBasic))
            {
                var nativeType = ToIl2CppType(targetType);
                if (nativeType != null)
                {
                    try { return MaterializeCollection(_objFindIl2CppBasic.Invoke(null, new object[] { nativeType })); }
                    catch { }
                }
            }

            return EmptyObjects;
        }

        internal static void ClearOverrideFindCacheForTests()
        {
            _overrideFindCache.Clear();
        }

        // Override-aware FindObjectsOfTypeAll for RuntimeIndex (caches Il2CppType.From & MethodInfo once per key).
        internal static object[] FindObjectsOfTypeAll(Type targetType, Type resourcesTypeOverride, Type il2cppTypeHelperOverride)
        {
            if (targetType == null) return EmptyObjects;
            if (resourcesTypeOverride == null) return FindObjectsOfTypeAll(targetType);

            var cacheKey = (resourcesTypeOverride.AssemblyQualifiedName ?? resourcesTypeOverride.FullName ?? "")
                + "|" + (il2cppTypeHelperOverride != null ? (il2cppTypeHelperOverride.AssemblyQualifiedName ?? il2cppTypeHelperOverride.FullName ?? "") : "")
                + "|" + (targetType.AssemblyQualifiedName ?? targetType.FullName ?? "");

            OverrideFindPlan plan;
            if (!_overrideFindCache.TryGetValue(cacheKey, out plan))
            {
                plan = ResolveOverrideFindPlan(targetType, resourcesTypeOverride, il2cppTypeHelperOverride);
                _overrideFindCache.TryAdd(cacheKey, plan);
            }
            if (plan == null || plan.Method == null || !UnsafeInteropGuard.IsSafe(plan.Method))
                return FindObjectsOfTypeAll(targetType);
            try
            {
                var raw = plan.Method.Invoke(null, plan.TakesArg ? new[] { plan.Arg } : null);
                return raw != null ? MaterializeCollection(raw) : EmptyObjects;
            }
            catch
            {
                return EmptyObjects;
            }
        }

        private static OverrideFindPlan ResolveOverrideFindPlan(Type targetType, Type resourcesType, Type il2cppTypeHelper)
        {
            var plan = new OverrideFindPlan();
            var monoMethod = SafeMethod(resourcesType.GetMethod("FindObjectsOfTypeAll", StaticFlags, null, new[] { typeof(Type) }, null));
            if (monoMethod != null)
            {
                plan.Method = monoMethod;
                plan.Arg = targetType;
                plan.TakesArg = true;
                return plan;
            }
            if (il2cppTypeHelper != null)
            {
                var fromMethod = SafeMethod(il2cppTypeHelper.GetMethod("From", StaticFlags, null, new[] { typeof(Type) }, null));
                if (fromMethod != null && UnsafeInteropGuard.IsSafe(fromMethod))
                {
                    object il2cppType = null;
                    try { il2cppType = fromMethod.Invoke(null, new object[] { targetType }); } catch { il2cppType = null; }
                    if (il2cppType != null)
                    {
                        var il2cppMethod = SafeMethod(resourcesType.GetMethod("FindObjectsOfTypeAll", StaticFlags, null, new[] { il2cppType.GetType() }, null));
                        if (il2cppMethod == null)
                        {
                            foreach (var m in resourcesType.GetMethods(StaticFlags))
                            {
                                if (m.Name != "FindObjectsOfTypeAll" || m.IsGenericMethodDefinition) continue;
                                var mp = m.GetParameters();
                                if (mp.Length == 1 && mp[0].ParameterType.IsInstanceOfType(il2cppType) && UnsafeInteropGuard.IsSafe(m))
                                { il2cppMethod = m; break; }
                            }
                        }
                        if (il2cppMethod != null)
                        {
                            plan.Method = il2cppMethod;
                            plan.Arg = il2cppType;
                            plan.TakesArg = true;
                            return plan;
                        }
                    }
                }
            }
            foreach (var m in resourcesType.GetMethods(StaticFlags))
            {
                if (m.Name == "FindObjectsOfTypeAll" && m.IsGenericMethodDefinition && m.GetParameters().Length == 0 && UnsafeInteropGuard.IsSafe(m))
                {
                    try
                    {
                        var closed = m.MakeGenericMethod(targetType);
                        if (UnsafeInteropGuard.IsSafe(closed)) { plan.Method = closed; plan.TakesArg = false; return plan; }
                    }
                    catch { }
                }
            }
            return plan;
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
