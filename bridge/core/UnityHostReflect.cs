using System;
using System.Collections.Concurrent;
using System.Globalization;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    // Host-ABI reflection boundary for UnityEngine core types and operations.
    // Strict BCL-only (zero compile-time UnityEngine.* or Il2CppInterop.* references),
    // shared identically by Mono and IL2CPP bridges with O(1) lazy static caching.
    public static class UnityHostReflect
    {
        public const int HideFlagsHideAndDontSave = 61;

        private const BindingFlags StaticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
        private const BindingFlags InstanceFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance;
        private static readonly object[] EmptyObjects = new object[0];
        private static readonly string[] TransparentShaderCandidates = new[]
        {
            "Hidden/Internal-Colored", "Sprites/Default", "UI/Default", "Unlit/Transparent", "Standard"
        };

        public sealed class TestOverrides
        {
            public Type UnityObjectType, MonoBehaviourType, ComponentType, GameObjectType, TransformType;
            public Type ScriptableObjectType, TextAssetType, RendererType, CameraType;
            public Type SceneManagerType, SceneType, MaterialType, ShaderType, ColorType, HideFlagsType, TimeType;
            public Type Il2CppObjectBaseType;
        }

        private static readonly object _initLock = new object();
        private static readonly ConcurrentDictionary<Type, MethodInfo> _tryCastCache = new ConcurrentDictionary<Type, MethodInfo>();
        private static TestOverrides _overrides;

        private static volatile bool _typesResolved;
        private static Type _unityObjectType, _monoBehaviourType, _componentType, _gameObjectType, _transformType;
        private static Type _scriptableObjectType, _textAssetType, _rendererType, _cameraType;
        private static Type _sceneManagerType, _sceneType, _materialType, _shaderType, _colorType, _hideFlagsType, _timeType;
        private static Type _il2cppObjectBaseType;

        private static volatile bool _il2cppBaseResolved;
        private static MethodInfo _il2cppGetWasCollected, _il2cppGetPointer, _il2cppTryCastGenericDef;

        private static volatile bool _objectResolved;
        private static MethodInfo _objOpImplicit, _objOpInequality, _objGetName, _objSetName, _objSetHideFlags;

        private static volatile bool _timeResolved;
        private static Func<float> _getTimeScaleDelegate, _getRealtimeDelegate;
        private static Action<float> _setTimeScaleDelegate;
        private static MethodInfo _getTimeScaleMethod, _setTimeScaleMethod, _getRealtimeMethod;

        private static volatile bool _hierarchyResolved;
        private static MethodInfo _compGetGameObject, _compGetTransform;
        private static MethodInfo _goGetActiveInHierarchy, _goGetTransform, _goGetScene, _goFindWithTag;
        private static MethodInfo _goGetComponentsSystem, _goGetComponentsIl2Cpp;
        private static MethodInfo _goGetComponentsInChildrenSystem, _goGetComponentsInChildrenIl2Cpp;
        private static MethodInfo _goGetComponentsInChildren1System, _goGetComponentsInChildren1Il2Cpp;
        private static MethodInfo _trGetParent, _trGetChildCount, _trGetChild, _trGetGameObject;

        private static volatile bool _sceneResolved;
        private static MethodInfo _smGetSceneCount, _smGetActiveScene, _smGetSceneAt;
        private static MethodInfo _sceneGetIsLoaded, _sceneGetPath, _sceneGetHandle;

        private static volatile bool _materialResolved;
        private static MethodInfo _shaderFind, _materialGetShader, _materialHasProperty, _materialSetColor, _materialSetRenderQueue;
        private static ConstructorInfo _materialShaderCtor, _colorCtor4;
        private static object _transparentMaterial;

        public static void ConfigureOverridesForTests(TestOverrides overrides)
        {
            lock (_initLock)
            {
                _overrides = overrides;
                _tryCastCache.Clear();
                _typesResolved = _il2cppBaseResolved = _objectResolved = _timeResolved = _hierarchyResolved = _sceneResolved = _materialResolved = false;
                _unityObjectType = _monoBehaviourType = _componentType = _gameObjectType = _transformType = null;
                _scriptableObjectType = _textAssetType = _rendererType = _cameraType = null;
                _sceneManagerType = _sceneType = _materialType = _shaderType = _colorType = _hideFlagsType = _timeType = _il2cppObjectBaseType = null;
                _il2cppGetWasCollected = _il2cppGetPointer = _il2cppTryCastGenericDef = null;
                _objOpImplicit = _objOpInequality = _objGetName = _objSetName = _objSetHideFlags = null;
                _getTimeScaleDelegate = _getRealtimeDelegate = null;
                _setTimeScaleDelegate = null;
                _getTimeScaleMethod = _setTimeScaleMethod = _getRealtimeMethod = null;
                _compGetGameObject = _compGetTransform = null;
                _goGetActiveInHierarchy = _goGetTransform = _goGetScene = _goFindWithTag = null;
                _goGetComponentsSystem = _goGetComponentsIl2Cpp = null;
                _goGetComponentsInChildrenSystem = _goGetComponentsInChildrenIl2Cpp = null;
                _goGetComponentsInChildren1System = _goGetComponentsInChildren1Il2Cpp = null;
                _trGetParent = _trGetChildCount = _trGetChild = _trGetGameObject = null;
                _smGetSceneCount = _smGetActiveScene = _smGetSceneAt = null;
                _sceneGetIsLoaded = _sceneGetPath = _sceneGetHandle = null;
                _shaderFind = _materialGetShader = _materialHasProperty = _materialSetColor = _materialSetRenderQueue = null;
                _materialShaderCtor = _colorCtor4 = null;
                _transparentMaterial = null;
            }
        }

        public static void ResetForTests() { ConfigureOverridesForTests(null); }

        private static Type ResolveType(Type overrideType, string fullName)
        {
            return overrideType ?? UnityCoreReflect.FindUnityType(fullName);
        }

        private static void EnsureTypes()
        {
            if (_typesResolved) return;
            lock (_initLock)
            {
                if (_typesResolved) return;
                var ov = _overrides;
                _unityObjectType = ResolveType(ov != null ? ov.UnityObjectType : null, "UnityEngine.Object");
                _monoBehaviourType = ResolveType(ov != null ? ov.MonoBehaviourType : null, "UnityEngine.MonoBehaviour");
                _componentType = ResolveType(ov != null ? ov.ComponentType : null, "UnityEngine.Component");
                _gameObjectType = ResolveType(ov != null ? ov.GameObjectType : null, "UnityEngine.GameObject");
                _transformType = ResolveType(ov != null ? ov.TransformType : null, "UnityEngine.Transform");
                _scriptableObjectType = ResolveType(ov != null ? ov.ScriptableObjectType : null, "UnityEngine.ScriptableObject");
                _textAssetType = ResolveType(ov != null ? ov.TextAssetType : null, "UnityEngine.TextAsset");
                _rendererType = ResolveType(ov != null ? ov.RendererType : null, "UnityEngine.Renderer");
                _cameraType = ResolveType(ov != null ? ov.CameraType : null, "UnityEngine.Camera");
                _sceneManagerType = ResolveType(ov != null ? ov.SceneManagerType : null, "UnityEngine.SceneManagement.SceneManager");
                _sceneType = ResolveType(ov != null ? ov.SceneType : null, "UnityEngine.SceneManagement.Scene");
                _materialType = ResolveType(ov != null ? ov.MaterialType : null, "UnityEngine.Material");
                _shaderType = ResolveType(ov != null ? ov.ShaderType : null, "UnityEngine.Shader");
                _colorType = ResolveType(ov != null ? ov.ColorType : null, "UnityEngine.Color");
                _hideFlagsType = ResolveType(ov != null ? ov.HideFlagsType : null, "UnityEngine.HideFlags");
                _timeType = ResolveType(ov != null ? ov.TimeType : null, "UnityEngine.Time");
                _il2cppObjectBaseType = ResolveType(ov != null ? ov.Il2CppObjectBaseType : null, "Il2CppInterop.Runtime.InteropTypes.Il2CppObjectBase");
                _typesResolved = true;
            }
        }

        public static Type UnityObjectType { get { EnsureTypes(); return _unityObjectType; } }
        public static Type MonoBehaviourType { get { EnsureTypes(); return _monoBehaviourType; } }
        public static Type ComponentType { get { EnsureTypes(); return _componentType; } }
        public static Type GameObjectType { get { EnsureTypes(); return _gameObjectType; } }
        public static Type TransformType { get { EnsureTypes(); return _transformType; } }
        public static Type ScriptableObjectType { get { EnsureTypes(); return _scriptableObjectType; } }
        public static Type TextAssetType { get { EnsureTypes(); return _textAssetType; } }
        public static Type RendererType { get { EnsureTypes(); return _rendererType; } }
        public static Type CameraType { get { EnsureTypes(); return _cameraType; } }
        public static Type SceneManagerType { get { EnsureTypes(); return _sceneManagerType; } }
        public static Type SceneType { get { EnsureTypes(); return _sceneType; } }
        public static Type MaterialType { get { EnsureTypes(); return _materialType; } }
        public static Type ShaderType { get { EnsureTypes(); return _shaderType; } }
        public static Type ColorType { get { EnsureTypes(); return _colorType; } }
        public static Type HideFlagsType { get { EnsureTypes(); return _hideFlagsType; } }
        public static Type TimeType { get { EnsureTypes(); return _timeType; } }

        private static MethodInfo ResolveGetter(Type type, string propName, BindingFlags flags)
        {
            if (type == null) return null;
            var direct = type.GetMethod("get_" + propName, flags, null, Type.EmptyTypes, null);
            if (direct != null && UnsafeInteropGuard.IsSafe(direct)) return direct;
            var prop = type.GetProperty(propName, flags);
            var gm = prop != null ? prop.GetGetMethod(true) : null;
            return gm != null && UnsafeInteropGuard.IsSafe(gm) ? gm : null;
        }

        private static MethodInfo ResolveSetter(Type type, string propName, Type valueType, BindingFlags flags)
        {
            if (type == null) return null;
            if (valueType != null)
            {
                var direct = type.GetMethod("set_" + propName, flags, null, new[] { valueType }, null);
                if (direct != null && UnsafeInteropGuard.IsSafe(direct)) return direct;
            }
            var prop = type.GetProperty(propName, flags);
            var sm = prop != null ? prop.GetSetMethod(true) : null;
            return sm != null && UnsafeInteropGuard.IsSafe(sm) ? sm : null;
        }

        private static object InvokeSafe(MethodInfo method, object target, object[] args = null)
        {
            if (method == null || !UnsafeInteropGuard.IsSafe(method)) return null;
            try { return method.Invoke(target, args); }
            catch { return null; }
        }

        private static bool InvokeBoolSafe(MethodInfo method, object target, object[] args = null, bool fallback = false)
        {
            if (method == null || !UnsafeInteropGuard.IsSafe(method)) return fallback;
            try
            {
                var raw = method.Invoke(target, args);
                return raw is bool ? (bool)raw : fallback;
            }
            catch { return fallback; }
        }

        private static bool IsInstanceOf(object value, Type type)
        {
            return value != null && type != null && type.IsInstanceOfType(value);
        }

        private static void EnsureIl2CppBaseMembers()
        {
            if (_il2cppBaseResolved) return;
            EnsureTypes();
            lock (_initLock)
            {
                if (_il2cppBaseResolved) return;
                if (_il2cppObjectBaseType != null)
                {
                    _il2cppGetWasCollected = ResolveGetter(_il2cppObjectBaseType, "WasCollected", InstanceFlags);
                    _il2cppGetPointer = ResolveGetter(_il2cppObjectBaseType, "Pointer", InstanceFlags);
                    foreach (var m in _il2cppObjectBaseType.GetMethods(InstanceFlags))
                    {
                        if (m.Name == "TryCast" && m.IsGenericMethodDefinition && m.GetParameters().Length == 0)
                        {
                            _il2cppTryCastGenericDef = m;
                            break;
                        }
                    }
                }
                _il2cppBaseResolved = true;
            }
        }

        private static bool IsCollectedIl2CppObject(object value)
        {
            if (value == null) return false;
            EnsureIl2CppBaseMembers();
            if (!IsInstanceOf(value, _il2cppObjectBaseType)) return false;
            return _il2cppGetWasCollected != null && InvokeBoolSafe(_il2cppGetWasCollected, value, null, true);
        }

        private static void EnsureObjectMembers()
        {
            if (_objectResolved) return;
            EnsureTypes();
            lock (_initLock)
            {
                if (_objectResolved) return;
                if (_unityObjectType != null)
                {
                    _objOpImplicit = _unityObjectType.GetMethod("op_Implicit", StaticFlags, null, new[] { _unityObjectType }, null);
                    _objOpInequality = _unityObjectType.GetMethod("op_Inequality", StaticFlags, null, new[] { _unityObjectType, _unityObjectType }, null);
                    _objGetName = ResolveGetter(_unityObjectType, "name", InstanceFlags);
                    _objSetName = ResolveSetter(_unityObjectType, "name", typeof(string), InstanceFlags);
                    _objSetHideFlags = ResolveSetter(_unityObjectType, "hideFlags", _hideFlagsType, InstanceFlags);
                }
                _objectResolved = true;
            }
        }

        public static bool IsUnityObject(object value) { EnsureTypes(); return IsInstanceOf(value, _unityObjectType); }
        public static bool IsComponent(object value) { EnsureTypes(); return IsInstanceOf(value, _componentType); }
        public static bool IsGameObject(object value) { EnsureTypes(); return IsInstanceOf(value, _gameObjectType); }
        public static bool IsRenderer(object value) { EnsureTypes(); return IsInstanceOf(value, _rendererType); }
        public static bool IsCamera(object value) { EnsureTypes(); return IsInstanceOf(value, _cameraType); }
        public static bool IsMaterial(object value) { EnsureTypes(); return IsInstanceOf(value, _materialType); }

        public static bool IsUnityAlive(object value)
        {
            if (value == null || IsCollectedIl2CppObject(value)) return false;
            EnsureObjectMembers();
            if (!IsInstanceOf(value, _unityObjectType)) return true;

            if (_objOpImplicit != null) return InvokeBoolSafe(_objOpImplicit, null, new[] { value }, false);
            if (_objOpInequality != null) return InvokeBoolSafe(_objOpInequality, null, new object[] { value, null }, false);
            if (_il2cppGetPointer != null && IsInstanceOf(value, _il2cppObjectBaseType))
            {
                var rawPtr = InvokeSafe(_il2cppGetPointer, value);
                if (rawPtr is IntPtr) return ((IntPtr)rawPtr) != IntPtr.Zero;
            }
            return true;
        }

        public static object TryAsType(object value, Type targetType)
        {
            if (value == null || targetType == null) return null;
            if (targetType.IsInstanceOfType(value)) return value;
            EnsureIl2CppBaseMembers();
            if (_il2cppTryCastGenericDef == null || !IsInstanceOf(value, _il2cppObjectBaseType) || IsCollectedIl2CppObject(value))
                return null;

            MethodInfo closed;
            if (!_tryCastCache.TryGetValue(targetType, out closed))
            {
                try { closed = _il2cppTryCastGenericDef.MakeGenericMethod(targetType); }
                catch { closed = null; }
                _tryCastCache.TryAdd(targetType, closed);
            }
            return InvokeSafe(closed, value);
        }

        public static object TryAsComponent(object value) { return TryAsType(value, ComponentType); }
        public static object TryAsGameObject(object value) { return TryAsType(value, GameObjectType); }
        public static object TryAsRenderer(object value) { return TryAsType(value, RendererType); }
        public static object TryAsCamera(object value) { return TryAsType(value, CameraType); }
        public static object TryAsMaterial(object value) { return TryAsType(value, MaterialType); }
        public static object TryAsTextAsset(object value) { return TryAsType(value, TextAssetType); }

        public static string GetObjectName(object value)
        {
            EnsureObjectMembers();
            if (!IsInstanceOf(value, _unityObjectType)) return null;
            return InvokeSafe(_objGetName, value) as string;
        }

        public static bool SetObjectName(object value, string name)
        {
            EnsureObjectMembers();
            if (_objSetName == null || !UnsafeInteropGuard.IsSafe(_objSetName) || !IsInstanceOf(value, _unityObjectType)) return false;
            try { _objSetName.Invoke(value, new object[] { name }); return true; }
            catch { return false; }
        }

        public static bool SetHideFlags(object value, int flags)
        {
            EnsureObjectMembers();
            if (_objSetHideFlags == null || !UnsafeInteropGuard.IsSafe(_objSetHideFlags) || !IsInstanceOf(value, _unityObjectType)) return false;
            try
            {
                var arg = _hideFlagsType != null && _hideFlagsType.IsEnum ? Enum.ToObject(_hideFlagsType, flags) : (object)flags;
                _objSetHideFlags.Invoke(value, new[] { arg });
                return true;
            }
            catch { return false; }
        }

        private static TDelegate TryCreateDelegate<TDelegate>(MethodInfo method) where TDelegate : class
        {
            if (method == null || !UnsafeInteropGuard.IsSafe(method)) return null;
            try { return Delegate.CreateDelegate(typeof(TDelegate), method, false) as TDelegate; }
            catch { return null; }
        }

        private static void EnsureTimeMembers()
        {
            if (_timeResolved) return;
            EnsureTypes();
            lock (_initLock)
            {
                if (_timeResolved) return;
                if (_timeType != null)
                {
                    _getTimeScaleMethod = ResolveGetter(_timeType, "timeScale", StaticFlags);
                    _setTimeScaleMethod = ResolveSetter(_timeType, "timeScale", typeof(float), StaticFlags);
                    _getRealtimeMethod = ResolveGetter(_timeType, "realtimeSinceStartup", StaticFlags);
                    _getTimeScaleDelegate = TryCreateDelegate<Func<float>>(_getTimeScaleMethod);
                    _setTimeScaleDelegate = TryCreateDelegate<Action<float>>(_setTimeScaleMethod);
                    _getRealtimeDelegate = TryCreateDelegate<Func<float>>(_getRealtimeMethod);
                }
                _timeResolved = true;
            }
        }

        public static bool HasTimeScale { get { EnsureTimeMembers(); return _getTimeScaleMethod != null && _setTimeScaleMethod != null; } }
        public static bool HasRealtimeSinceStartup { get { EnsureTimeMembers(); return _getRealtimeMethod != null; } }

        public static float GetTimeScale(float fallback = 1f)
        {
            EnsureTimeMembers();
            var fast = _getTimeScaleDelegate;
            if (fast != null) { try { return fast(); } catch { return fallback; } }
            var raw = InvokeSafe(_getTimeScaleMethod, null);
            return raw == null ? fallback : Convert.ToSingle(raw, CultureInfo.InvariantCulture);
        }

        public static bool TrySetTimeScale(float value)
        {
            EnsureTimeMembers();
            var fast = _setTimeScaleDelegate;
            if (fast != null) { try { fast(value); return true; } catch { return false; } }
            if (_setTimeScaleMethod == null || !UnsafeInteropGuard.IsSafe(_setTimeScaleMethod)) return false;
            try { _setTimeScaleMethod.Invoke(null, new object[] { value }); return true; }
            catch { return false; }
        }

        public static float GetRealtimeSinceStartup(float fallback = 0f)
        {
            EnsureTimeMembers();
            var fast = _getRealtimeDelegate;
            if (fast != null) { try { return fast(); } catch { return fallback; } }
            var raw = InvokeSafe(_getRealtimeMethod, null);
            return raw == null ? fallback : Convert.ToSingle(raw, CultureInfo.InvariantCulture);
        }

        private static bool IsIl2CppTypeParam(Type paramType)
        {
            if (paramType == null) return false;
            var sys = UnityCoreReflect.Il2CppSystemType;
            return (sys != null && paramType == sys) || String.Equals(paramType.FullName, "Il2CppSystem.Type", StringComparison.Ordinal);
        }

        private static void EnsureHierarchyMembers()
        {
            if (_hierarchyResolved) return;
            EnsureTypes();
            lock (_initLock)
            {
                if (_hierarchyResolved) return;
                if (_componentType != null)
                {
                    _compGetGameObject = ResolveGetter(_componentType, "gameObject", InstanceFlags);
                    _compGetTransform = ResolveGetter(_componentType, "transform", InstanceFlags);
                }
                if (_gameObjectType != null)
                {
                    _goGetActiveInHierarchy = ResolveGetter(_gameObjectType, "activeInHierarchy", InstanceFlags);
                    _goGetTransform = ResolveGetter(_gameObjectType, "transform", InstanceFlags);
                    _goGetScene = ResolveGetter(_gameObjectType, "scene", InstanceFlags);
                    _goFindWithTag = _gameObjectType.GetMethod("FindGameObjectsWithTag", StaticFlags, null, new[] { typeof(string) }, null);
                    foreach (var m in _gameObjectType.GetMethods(InstanceFlags))
                    {
                        if (m.IsGenericMethodDefinition) continue;
                        var ps = m.GetParameters();
                        if (m.Name == "GetComponents" && ps.Length == 1)
                        {
                            if (ps[0].ParameterType == typeof(Type) && _goGetComponentsSystem == null) _goGetComponentsSystem = m;
                            else if (IsIl2CppTypeParam(ps[0].ParameterType) && _goGetComponentsIl2Cpp == null) _goGetComponentsIl2Cpp = m;
                        }
                        else if (m.Name == "GetComponentsInChildren" && ps.Length == 2 && ps[1].ParameterType == typeof(bool))
                        {
                            if (ps[0].ParameterType == typeof(Type) && _goGetComponentsInChildrenSystem == null) _goGetComponentsInChildrenSystem = m;
                            else if (IsIl2CppTypeParam(ps[0].ParameterType) && _goGetComponentsInChildrenIl2Cpp == null) _goGetComponentsInChildrenIl2Cpp = m;
                        }
                        else if (m.Name == "GetComponentsInChildren" && ps.Length == 1)
                        {
                            if (ps[0].ParameterType == typeof(Type) && _goGetComponentsInChildren1System == null) _goGetComponentsInChildren1System = m;
                            else if (IsIl2CppTypeParam(ps[0].ParameterType) && _goGetComponentsInChildren1Il2Cpp == null) _goGetComponentsInChildren1Il2Cpp = m;
                        }
                    }
                }
                if (_transformType != null)
                {
                    _trGetParent = ResolveGetter(_transformType, "parent", InstanceFlags);
                    _trGetChildCount = ResolveGetter(_transformType, "childCount", InstanceFlags);
                    _trGetChild = _transformType.GetMethod("GetChild", InstanceFlags, null, new[] { typeof(int) }, null);
                    _trGetGameObject = ResolveGetter(_transformType, "gameObject", InstanceFlags);
                }
                _hierarchyResolved = true;
            }
        }

        public static object GetComponentGameObject(object component)
        {
            EnsureHierarchyMembers();
            var target = IsComponent(component) ? component : TryAsComponent(component);
            return target != null ? InvokeSafe(_compGetGameObject, target) : null;
        }

        public static object GetComponentTransform(object component)
        {
            EnsureHierarchyMembers();
            var target = IsComponent(component) ? component : TryAsComponent(component);
            return target != null ? InvokeSafe(_compGetTransform, target) : null;
        }

        public static bool IsGameObjectActiveInHierarchy(object gameObject)
        {
            EnsureHierarchyMembers();
            var target = IsGameObject(gameObject) ? gameObject : TryAsGameObject(gameObject);
            return target != null && InvokeBoolSafe(_goGetActiveInHierarchy, target);
        }

        public static object GetGameObjectTransform(object gameObject)
        {
            EnsureHierarchyMembers();
            var target = IsGameObject(gameObject) ? gameObject : TryAsGameObject(gameObject);
            return target != null ? InvokeSafe(_goGetTransform, target) : null;
        }

        public static object GetGameObjectScene(object gameObject)
        {
            EnsureHierarchyMembers();
            var target = IsGameObject(gameObject) ? gameObject : TryAsGameObject(gameObject);
            return target != null ? InvokeSafe(_goGetScene, target) : null;
        }

        public static object GetGameObjectOf(object value)
        {
            if (value == null || IsCollectedIl2CppObject(value)) return null;
            if (IsGameObject(value)) return value;
            var comp = TryAsComponent(value);
            return comp != null ? GetComponentGameObject(comp) : TryAsGameObject(value);
        }

        public static object GetTransformParent(object transform)
        {
            EnsureHierarchyMembers();
            return IsInstanceOf(transform, _transformType) ? InvokeSafe(_trGetParent, transform) : null;
        }

        public static int GetTransformChildCount(object transform)
        {
            EnsureHierarchyMembers();
            if (!IsInstanceOf(transform, _transformType)) return 0;
            var raw = InvokeSafe(_trGetChildCount, transform);
            return raw == null ? 0 : Convert.ToInt32(raw, CultureInfo.InvariantCulture);
        }

        public static object GetTransformChild(object transform, int index)
        {
            if (index < 0) return null;
            EnsureHierarchyMembers();
            return IsInstanceOf(transform, _transformType) ? InvokeSafe(_trGetChild, transform, new object[] { index }) : null;
        }

        public static object GetTransformGameObject(object transform)
        {
            EnsureHierarchyMembers();
            if (_trGetGameObject != null && IsInstanceOf(transform, _transformType))
                return InvokeSafe(_trGetGameObject, transform);
            return GetComponentGameObject(transform);
        }

        public static string GetHierarchyPath(object gameObject)
        {
            if (!IsUnityAlive(gameObject)) return "";
            var path = GetObjectName(gameObject) ?? "";
            var tr = GetGameObjectTransform(gameObject);
            int guard = 0;
            while (tr != null && IsUnityAlive(tr) && ++guard < 64)
            {
                var parent = GetTransformParent(tr);
                if (parent == null || !IsUnityAlive(parent)) break;
                var parentName = GetObjectName(parent);
                if (!String.IsNullOrEmpty(parentName))
                    path = String.IsNullOrEmpty(path) ? parentName : (parentName + "/" + path);
                tr = parent;
            }
            return path;
        }

        private static object[] InvokeComponentQuery(object go, Type targetType, MethodInfo sysMethod, MethodInfo il2cppMethod, bool withBool, bool boolVal)
        {
            if (sysMethod != null)
            {
                var args = withBool ? new object[] { targetType, boolVal } : new object[] { targetType };
                var raw = InvokeSafe(sysMethod, go, args);
                if (raw != null) return UnityCoreReflect.MaterializeCollection(raw);
            }
            if (il2cppMethod != null)
            {
                var nativeType = UnityCoreReflect.ToIl2CppType(targetType);
                if (nativeType != null)
                {
                    var args = withBool ? new object[] { nativeType, boolVal } : new object[] { nativeType };
                    var raw = InvokeSafe(il2cppMethod, go, args);
                    if (raw != null) return UnityCoreReflect.MaterializeCollection(raw);
                }
            }
            return null;
        }

        public static object[] GetGameObjectComponents(object gameObject, Type compType = null)
        {
            if (!IsUnityAlive(gameObject)) return EmptyObjects;
            EnsureHierarchyMembers();
            var go = IsGameObject(gameObject) ? gameObject : TryAsGameObject(gameObject);
            var targetType = compType ?? _componentType;
            if (go == null || targetType == null) return EmptyObjects;
            return InvokeComponentQuery(go, targetType, _goGetComponentsSystem, _goGetComponentsIl2Cpp, false, false) ?? EmptyObjects;
        }

        public static object[] GetGameObjectComponentsInChildren(object gameObject, Type compType, bool includeInactive)
        {
            if (!IsUnityAlive(gameObject)) return EmptyObjects;
            EnsureHierarchyMembers();
            var go = IsGameObject(gameObject) ? gameObject : TryAsGameObject(gameObject);
            var targetType = compType ?? _componentType;
            if (go == null || targetType == null) return EmptyObjects;
            return InvokeComponentQuery(go, targetType, _goGetComponentsInChildrenSystem, _goGetComponentsInChildrenIl2Cpp, true, includeInactive)
                ?? InvokeComponentQuery(go, targetType, _goGetComponentsInChildren1System, _goGetComponentsInChildren1Il2Cpp, false, false)
                ?? EmptyObjects;
        }

        public static object[] FindGameObjectsWithTag(string tag)
        {
            if (String.IsNullOrEmpty(tag)) return EmptyObjects;
            EnsureHierarchyMembers();
            var raw = InvokeSafe(_goFindWithTag, null, new object[] { tag });
            return raw != null ? UnityCoreReflect.MaterializeCollection(raw) : EmptyObjects;
        }

        private static void EnsureSceneMembers()
        {
            if (_sceneResolved) return;
            EnsureTypes();
            lock (_initLock)
            {
                if (_sceneResolved) return;
                if (_sceneManagerType != null)
                {
                    _smGetSceneCount = ResolveGetter(_sceneManagerType, "sceneCount", StaticFlags);
                    _smGetActiveScene = _sceneManagerType.GetMethod("GetActiveScene", StaticFlags, null, Type.EmptyTypes, null);
                    _smGetSceneAt = _sceneManagerType.GetMethod("GetSceneAt", StaticFlags, null, new[] { typeof(int) }, null);
                }
                if (_sceneType != null)
                {
                    _sceneGetIsLoaded = ResolveGetter(_sceneType, "isLoaded", InstanceFlags);
                    _sceneGetPath = ResolveGetter(_sceneType, "path", InstanceFlags);
                    _sceneGetHandle = ResolveGetter(_sceneType, "handle", InstanceFlags);
                }
                _sceneResolved = true;
            }
        }

        public static bool HasSceneManager
        {
            get { EnsureSceneMembers(); return _smGetSceneCount != null && _smGetActiveScene != null && _smGetSceneAt != null; }
        }

        public static int GetSceneCount()
        {
            EnsureSceneMembers();
            var raw = InvokeSafe(_smGetSceneCount, null);
            return raw == null ? 0 : Convert.ToInt32(raw, CultureInfo.InvariantCulture);
        }

        public static object GetActiveScene() { EnsureSceneMembers(); return InvokeSafe(_smGetActiveScene, null); }
        public static object GetSceneAt(int index) { if (index < 0) return null; EnsureSceneMembers(); return InvokeSafe(_smGetSceneAt, null, new object[] { index }); }

        public static bool IsSceneLoaded(object scene)
        {
            if (scene == null) return false;
            EnsureSceneMembers();
            if (_sceneGetIsLoaded != null && IsInstanceOf(scene, _sceneType))
                return InvokeBoolSafe(_sceneGetIsLoaded, scene);
            try { return MosaicReflect.GetBool(scene, "isLoaded", false); }
            catch { return false; }
        }

        public static string GetScenePath(object scene)
        {
            if (scene == null) return "";
            EnsureSceneMembers();
            if (_sceneGetPath != null && IsInstanceOf(scene, _sceneType))
                return InvokeSafe(_sceneGetPath, scene) as string ?? "";
            try { return MosaicReflect.GetString(scene, "path"); }
            catch { return ""; }
        }

        public static int GetSceneHandle(object scene)
        {
            if (scene == null) return 0;
            EnsureSceneMembers();
            object val = null;
            if (_sceneGetHandle != null && IsInstanceOf(scene, _sceneType))
                val = InvokeSafe(_sceneGetHandle, scene);
            else
                try { MosaicReflect.TryGetMember(scene, "handle", out val); } catch { return 0; }
            if (val == null) return 0;
            return val is int ? (int)val : val.GetHashCode();
        }

        public static bool IsGameObjectInLoadedScene(object gameObject)
        {
            var res = SafeRuntimeReader.TryCheckBool(
                () => IsUnityAlive(gameObject) && IsSceneLoaded(GetGameObjectScene(gameObject)),
                null, "root", "GameObject.scene.isLoaded");
            return res.Ok && res.Value;
        }

        public static bool IsObjectInLoadedScene(object unityObj)
        {
            var res = SafeRuntimeReader.TryCheckBool(() =>
            {
                if (!IsUnityAlive(unityObj)) return false;
                var go = GetGameObjectOf(unityObj);
                return go != null && IsUnityAlive(go) && IsSceneLoaded(GetGameObjectScene(go));
            }, null, "root", "Object.scene.isLoaded");
            return res.Ok && res.Value;
        }

        public static JSONObject BuildSceneSummary()
        {
            var scenes = new JSONArray();
            var active = GetActiveScene();
            int count = GetSceneCount();
            for (int i = 0; i < count; ++i)
            {
                var s = GetSceneAt(i);
                if (s != null && IsSceneLoaded(s))
                {
                    var path = GetScenePath(s);
                    scenes.Add(String.IsNullOrEmpty(path) ? UnityCoreReflect.GetSceneName(s, path) : path);
                }
            }
            var activePath = active != null ? GetScenePath(active) : "";
            return new JSONObject
            {
                ["activeScene"] = active != null ? UnityCoreReflect.GetSceneName(active, activePath) : "",
                ["loadedScenes"] = scenes
            };
        }

        private static void EnsureMaterialMembers()
        {
            if (_materialResolved) return;
            EnsureTypes();
            lock (_initLock)
            {
                if (_materialResolved) return;
                if (_shaderType != null)
                    _shaderFind = _shaderType.GetMethod("Find", StaticFlags, null, new[] { typeof(string) }, null);
                if (_materialType != null)
                {
                    if (_shaderType != null)
                        _materialShaderCtor = _materialType.GetConstructor(InstanceFlags, null, new[] { _shaderType }, null);
                    _materialGetShader = ResolveGetter(_materialType, "shader", InstanceFlags);
                    _materialHasProperty = _materialType.GetMethod("HasProperty", InstanceFlags, null, new[] { typeof(string) }, null);
                    if (_colorType != null)
                        _materialSetColor = _materialType.GetMethod("SetColor", InstanceFlags, null, new[] { typeof(string), _colorType }, null);
                    _materialSetRenderQueue = ResolveSetter(_materialType, "renderQueue", typeof(int), InstanceFlags);
                }
                if (_colorType != null)
                    _colorCtor4 = _colorType.GetConstructor(InstanceFlags, null, new[] { typeof(float), typeof(float), typeof(float), typeof(float) }, null);
                _materialResolved = true;
            }
        }

        public static bool HasMaterialShaderFactory
        {
            get { EnsureMaterialMembers(); return _shaderFind != null && _materialShaderCtor != null; }
        }

        public static object FindShader(string name)
        {
            if (String.IsNullOrEmpty(name)) return null;
            EnsureMaterialMembers();
            var s = InvokeSafe(_shaderFind, null, new object[] { name });
            return IsUnityAlive(s) ? s : null;
        }

        public static object CreateMaterial(object shader)
        {
            if (shader == null) return null;
            EnsureMaterialMembers();
            if (_materialShaderCtor == null || !UnsafeInteropGuard.IsSafe(_materialShaderCtor)) return null;
            try { return _materialShaderCtor.Invoke(new[] { shader }); }
            catch { return null; }
        }

        public static object GetMaterialShader(object material)
        {
            EnsureMaterialMembers();
            var mat = IsMaterial(material) ? material : TryAsMaterial(material);
            var s = mat != null ? InvokeSafe(_materialGetShader, mat) : null;
            return IsUnityAlive(s) ? s : null;
        }

        public static string GetShaderName(object shader)
        {
            if (shader == null) return "";
            var name = GetObjectName(shader);
            if (name != null) return name;
            try { return MosaicReflect.GetString(shader, "name"); }
            catch { return ""; }
        }

        public static bool MaterialHasProperty(object material, string prop)
        {
            if (String.IsNullOrEmpty(prop)) return false;
            EnsureMaterialMembers();
            return IsInstanceOf(material, _materialType) && InvokeBoolSafe(_materialHasProperty, material, new object[] { prop });
        }

        public static bool MaterialSetColor(object material, string prop, float r, float g, float b, float a)
        {
            if (String.IsNullOrEmpty(prop)) return false;
            EnsureMaterialMembers();
            if (_materialSetColor == null || _colorCtor4 == null || !UnsafeInteropGuard.IsSafe(_materialSetColor) || !UnsafeInteropGuard.IsSafe(_colorCtor4) || !IsInstanceOf(material, _materialType)) return false;
            try
            {
                var color = _colorCtor4.Invoke(new object[] { r, g, b, a });
                _materialSetColor.Invoke(material, new[] { prop, color });
                return true;
            }
            catch { return false; }
        }

        public static bool MaterialSetRenderQueue(object material, int queue)
        {
            EnsureMaterialMembers();
            if (_materialSetRenderQueue == null || !UnsafeInteropGuard.IsSafe(_materialSetRenderQueue) || !IsInstanceOf(material, _materialType)) return false;
            try { _materialSetRenderQueue.Invoke(material, new object[] { queue }); return true; }
            catch { return false; }
        }

        public static object GetOrCreateTransparentMaterial(object originalObj = null)
        {
            if (_transparentMaterial != null && IsUnityAlive(_transparentMaterial))
                return _transparentMaterial;

            object shader = null;
            for (int i = 0; i < TransparentShaderCandidates.Length; ++i)
            {
                shader = FindShader(TransparentShaderCandidates[i]);
                if (shader != null) break;
            }
            if (shader == null && originalObj != null)
                shader = GetMaterialShader(originalObj);
            if (shader == null) return null;

            var mat = CreateMaterial(shader);
            if (mat == null) return null;
            SetObjectName(mat, "UnityTools_Transparent");
            SetHideFlags(mat, HideFlagsHideAndDontSave);
            if (MaterialHasProperty(mat, "_Color")) MaterialSetColor(mat, "_Color", 0f, 0f, 0f, 0f);
            if (MaterialHasProperty(mat, "_BaseColor")) MaterialSetColor(mat, "_BaseColor", 0f, 0f, 0f, 0f);
            MaterialSetRenderQueue(mat, 3000);
            _transparentMaterial = mat;
            return mat;
        }
    }
}
