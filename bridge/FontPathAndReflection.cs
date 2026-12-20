using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Reflection;

namespace UnityTools
{
    // 有序字体候选描述（角色: primary / cjk-wide / script-jp / script-kr / symbols）
    public sealed class FontCandidate
    {
        public string Path;
        public int FaceIndex;
        public string Role;
    }

    // 纯反射 TMP/Unity 对象发现、缓存列表追加、材质/Shader 读写与 IL2CPP 指针判空辅助。
    internal static class FontReflectionOps
    {
        internal const BindingFlags StaticFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static;
        internal const BindingFlags InstanceFlags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance;
        internal const int HideFlagsDontUnloadUnusedAsset = 32;

        private struct TypePair : IEquatable<TypePair>
        {
            public readonly Type Source;
            public readonly Type Target;
            public TypePair(Type source, Type target) { Source = source; Target = target; }
            public bool Equals(TypePair other) { return Source == other.Source && Target == other.Target; }
            public override bool Equals(object obj) { return obj is TypePair && Equals((TypePair)obj); }
            public override int GetHashCode() { return ((Source != null ? Source.GetHashCode() : 0) * 397) ^ (Target != null ? Target.GetHashCode() : 0); }
        }

        private sealed class ListAccessors
        {
            public PropertyInfo CountProp;
            public MethodInfo GetItem;
            public MethodInfo AddMethod;
        }

        private static readonly Dictionary<TypePair, MethodInfo> _castMethodCache = new Dictionary<TypePair, MethodInfo>();
        private static readonly Dictionary<TypePair, ListAccessors> _listAccessCache = new Dictionary<TypePair, ListAccessors>();
        private static readonly Dictionary<Type, PropertyInfo> _pointerPropCache = new Dictionary<Type, PropertyInfo>();
        private static readonly Dictionary<Type, MethodInfo> _unityEqCache = new Dictionary<Type, MethodInfo>();
        private static readonly Dictionary<Type, MethodInfo> _clearMethodCache = new Dictionary<Type, MethodInfo>();
        private static readonly Dictionary<Type, MethodInfo> _removeUintMethodCache = new Dictionary<Type, MethodInfo>();
        private static readonly Dictionary<Type, MethodInfo> _hasPropMethodCache = new Dictionary<Type, MethodInfo>();
        private static readonly Dictionary<Type, PropertyInfo> _countPropCache = new Dictionary<Type, PropertyInfo>();

        internal static int CastCacheCount { get { return _castMethodCache.Count; } }
        internal static int ListCacheCount { get { return _listAccessCache.Count; } }

        internal static void ResetCaches()
        {
            _castMethodCache.Clear();
            _listAccessCache.Clear();
            _pointerPropCache.Clear();
            _unityEqCache.Clear();
            _clearMethodCache.Clear();
            _removeUintMethodCache.Clear();
            _hasPropMethodCache.Clear();
            _countPropCache.Clear();
        }

        internal static List<object> FindLiveFontAssets(FontFallback.RuntimeEnv env)
        {
            return env == null ? new List<object>() : FindLiveObjectsOfType(env, env.TmpFontAssetType);
        }

        internal static List<object> FindLiveObjectsOfType(FontFallback.RuntimeEnv env, Type targetType)
        {
            var result = new List<object>();
            if (env == null || targetType == null) return result;

            object raw = null;
            bool invoked = false;
            if (env.ResourcesType != null)
            {
                var monoMethod = env.ResourcesType.GetMethod("FindObjectsOfTypeAll", StaticFlags, null, new[] { typeof(Type) }, null);
                if (monoMethod != null)
                {
                    invoked = true;
                    try { raw = monoMethod.Invoke(null, new object[] { targetType }); } catch { raw = null; }
                }
                else if (env.Il2CppTypeHelper != null)
                {
                    var fromMethod = env.Il2CppTypeHelper.GetMethod("From", StaticFlags, null, new[] { typeof(Type) }, null);
                    if (fromMethod != null)
                    {
                        var il2cppType = fromMethod.Invoke(null, new object[] { targetType });
                        if (il2cppType != null)
                        {
                            var il2cppMethod = env.ResourcesType.GetMethod("FindObjectsOfTypeAll", StaticFlags, null, new[] { il2cppType.GetType() }, null);
                            if (il2cppMethod == null)
                            {
                                foreach (var m in env.ResourcesType.GetMethods(StaticFlags))
                                {
                                    if (m.Name != "FindObjectsOfTypeAll" || m.IsGenericMethodDefinition) continue;
                                    var mp = m.GetParameters();
                                    if (mp.Length == 1 && mp[0].ParameterType.IsInstanceOfType(il2cppType)) { il2cppMethod = m; break; }
                                }
                            }
                            if (il2cppMethod != null)
                            {
                                invoked = true;
                                try { raw = il2cppMethod.Invoke(null, new[] { il2cppType }); } catch { raw = null; }
                            }
                        }
                    }
                }

                if (raw == null && !invoked)
                {
                    foreach (var m in env.ResourcesType.GetMethods(StaticFlags))
                    {
                        if (m.Name == "FindObjectsOfTypeAll" && m.IsGenericMethodDefinition && m.GetParameters().Length == 0)
                        {
                            invoked = true;
                            try { raw = m.MakeGenericMethod(targetType).Invoke(null, null); } catch { raw = null; }
                            break;
                        }
                    }
                }
            }

            if (raw == null)
            {
                raw = UnityCoreReflect.FindObjectsOfTypeAll(targetType);
            }

            if (raw == null) return result;
            foreach (var item in EnumerateAny(raw))
            {
                var projected = CastToType(item, targetType);
                if (!IsUnityNull(projected) && targetType.IsInstanceOfType(projected))
                    result.Add(projected);
            }
            return result;
        }

        internal static bool ClearCollection(object collection)
        {
            if (collection == null) return false;
            var type = collection.GetType();
            MethodInfo clearMethod;
            if (!_clearMethodCache.TryGetValue(type, out clearMethod))
            {
                clearMethod = type.GetMethod("Clear", InstanceFlags, null, Type.EmptyTypes, null);
                _clearMethodCache[type] = clearMethod;
            }
            if (clearMethod == null) return false;
            try
            {
                clearMethod.Invoke(collection, null);
                return true;
            }
            catch
            {
                return false;
            }
        }

        internal static bool RemoveFromCollection(object collection, uint value, out bool methodFound)
        {
            methodFound = false;
            if (collection == null) return false;
            var type = collection.GetType();
            MethodInfo removeMethod;
            if (!_removeUintMethodCache.TryGetValue(type, out removeMethod))
            {
                removeMethod = type.GetMethod("Remove", InstanceFlags, null, new[] { typeof(uint) }, null)
                    ?? type.GetMethod("Remove", InstanceFlags, null, new[] { typeof(int) }, null);
                _removeUintMethodCache[type] = removeMethod;
            }
            if (removeMethod == null) return false;
            methodFound = true;
            try
            {
                var arg = removeMethod.GetParameters()[0].ParameterType == typeof(uint) ? (object)value : (object)(int)value;
                var res = removeMethod.Invoke(collection, new[] { arg });
                return !(res is bool) || (bool)res;
            }
            catch
            {
                return false;
            }
        }

        internal static int GetCollectionCount(object collection)
        {
            if (collection == null) return -1;
            var arr = collection as Array;
            if (arr != null) return arr.Length;
            var type = collection.GetType();
            PropertyInfo countProp;
            if (!_countPropCache.TryGetValue(type, out countProp))
            {
                countProp = type.GetProperty("Count", InstanceFlags) ?? type.GetProperty("Length", InstanceFlags);
                _countPropCache[type] = countProp;
            }
            if (countProp == null || !countProp.CanRead) return -1;
            try { return Convert.ToInt32(countProp.GetValue(collection, null)); }
            catch { return -1; }
        }

        internal static bool HasMaterialProperty(object material, string propertyName, out bool hasMethod)
        {
            hasMethod = false;
            if (IsUnityNull(material) || String.IsNullOrEmpty(propertyName)) return false;
            var type = material.GetType();
            MethodInfo method;
            if (!_hasPropMethodCache.TryGetValue(type, out method))
            {
                method = type.GetMethod("HasProperty", InstanceFlags, null, new[] { typeof(string) }, null);
                _hasPropMethodCache[type] = method;
            }
            if (method == null) return false;
            hasMethod = true;
            try
            {
                var res = method.Invoke(material, new object[] { propertyName });
                return res is bool && (bool)res;
            }
            catch
            {
                return false;
            }
        }

        internal static string GetStringMember(object target, string name)
        {
            return GetMemberValue(target, name) as string;
        }

        internal static bool IsPureAscii(string text)
        {
            if (String.IsNullOrEmpty(text)) return false;
            for (int i = 0; i < text.Length; ++i)
            {
                if (text[i] > 0x7F) return false;
            }
            return true;
        }

        internal static bool AttachToTmpSettings(Type tmpSettingsType, object settingsInstance, object fallbackAsset)
        {
            if (tmpSettingsType == null || IsUnityNull(settingsInstance) || IsUnityNull(fallbackAsset)) return false;
            object list = null;
            var staticProp = tmpSettingsType.GetProperty("fallbackFontAssets", StaticFlags);
            if (staticProp != null && staticProp.CanRead) list = staticProp.GetValue(null, null);
            if (list == null) list = GetMemberValue(settingsInstance, "m_fallbackFontAssets") ?? GetMemberValue(settingsInstance, "fallbackFontAssets");
            if (list == null)
            {
                var listType = GetMemberDeclaredType(settingsInstance.GetType(), "m_fallbackFontAssets")
                    ?? GetMemberDeclaredType(settingsInstance.GetType(), "fallbackFontAssets")
                    ?? (staticProp != null ? staticProp.PropertyType : null);
                if (listType != null)
                {
                    try { list = Activator.CreateInstance(listType); } catch { }
                    if (list != null)
                    {
                        if (!SetMemberValue(settingsInstance, "m_fallbackFontAssets", list))
                        {
                            if (!SetMemberValue(settingsInstance, "fallbackFontAssets", list)
                                && staticProp != null && staticProp.CanWrite)
                            {
                                try { staticProp.SetValue(null, list, null); } catch { }
                            }
                        }
                    }
                }
            }
            if (list == null) return false;
            return ListAddUnique(list, fallbackAsset);
        }

        internal static bool ListAddUnique(object list, object item)
        {
            bool added;
            ListContainsOrAddUnique(list, item, out added);
            return added;
        }

        internal static bool ListContainsOrAddUnique(object list, object item, out bool added)
        {
            added = false;
            if (list == null || IsUnityNull(item)) return false;
            var listType = list.GetType();
            var itemType = item.GetType();
            var key = new TypePair(listType, itemType);
            ListAccessors acc;
            if (!_listAccessCache.TryGetValue(key, out acc))
            {
                var countProp = listType.GetProperty("Count", InstanceFlags);
                var getItem = listType.GetMethod("get_Item", InstanceFlags, null, new[] { typeof(int) }, null);
                MethodInfo addMethod = null;
                foreach (var m in listType.GetMethods(InstanceFlags))
                {
                    if (m.Name != "Add") continue;
                    var p = m.GetParameters();
                    if (p.Length == 1 && p[0].ParameterType.IsAssignableFrom(itemType)) { addMethod = m; break; }
                }
                acc = (countProp != null && getItem != null && addMethod != null)
                    ? new ListAccessors { CountProp = countProp, GetItem = getItem, AddMethod = addMethod }
                    : null;
                _listAccessCache[key] = acc;
            }
            if (acc == null) return false;

            var count = (int)acc.CountProp.GetValue(list, null);
            for (int i = 0; i < count; ++i)
            {
                var existing = acc.GetItem.Invoke(list, new object[] { i });
                if (SameObject(existing, item)) return true;
            }
            acc.AddMethod.Invoke(list, new[] { item });
            added = true;
            return true;
        }

        internal static void MarkPersistent(FontFallback.RuntimeEnv env, object obj)
        {
            if (IsUnityNull(obj)) return;
            SetDontUnloadUnusedAsset(obj);
            if (env != null && env.UnityObjectType != null)
            {
                try
                {
                    MethodInfo dontDestroy = null;
                    foreach (var m in env.UnityObjectType.GetMethods(StaticFlags))
                    {
                        if (m.Name != "DontDestroyOnLoad") continue;
                        var p = m.GetParameters();
                        if (p.Length == 1 && p[0].ParameterType.IsInstanceOfType(obj)) { dontDestroy = m; break; }
                    }
                    if (dontDestroy != null) dontDestroy.Invoke(null, new[] { obj });
                }
                catch { }
            }
        }

        internal static void SetDontUnloadUnusedAsset(object obj)
        {
            if (IsUnityNull(obj)) return;
            try
            {
                var prop = obj.GetType().GetProperty("hideFlags", InstanceFlags);
                if (prop == null || !prop.CanRead || !prop.CanWrite) return;
                var current = Convert.ToInt32(prop.GetValue(obj, null));
                var updated = current | HideFlagsDontUnloadUnusedAsset;
                prop.SetValue(obj, prop.PropertyType.IsEnum ? Enum.ToObject(prop.PropertyType, updated) : (object)updated, null);
            }
            catch { }
        }

        internal static object GetTmpSettingsInstance(Type tmpSettingsType)
        {
            if (tmpSettingsType == null) return null;
            try
            {
                var prop = tmpSettingsType.GetProperty("instance", StaticFlags);
                if (prop != null && prop.CanRead) return prop.GetValue(null, null);
                var field = tmpSettingsType.GetField("s_Instance", StaticFlags) ?? tmpSettingsType.GetField("instance", StaticFlags);
                if (field != null) return field.GetValue(null);
            }
            catch { }
            return null;
        }

        internal static object ConstructMaterial(Type materialType, object shader)
        {
            if (materialType == null || shader == null) return null;
            foreach (var ctor in materialType.GetConstructors(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance))
            {
                var p = ctor.GetParameters();
                if (p.Length == 1 && p[0].ParameterType.IsInstanceOfType(shader))
                    return ctor.Invoke(new[] { shader });
            }
            return null;
        }

        internal static object GetAtlasTexture(object fontAsset)
        {
            var tex = GetMemberValue(fontAsset, "atlasTexture");
            if (!IsUnityNull(tex)) return tex;
            var textures = GetMemberValue(fontAsset, "atlasTextures");
            if (textures != null)
            {
                foreach (var item in EnumerateAny(textures))
                    if (!IsUnityNull(item)) return item;
            }
            return GetMemberValue(fontAsset, "atlas");
        }

        internal static void InvokeMaterialSetter(object material, string methodName, string propName, object value)
        {
            if (IsUnityNull(material) || value == null) return;
            foreach (var m in material.GetType().GetMethods(InstanceFlags))
            {
                if (m.Name != methodName) continue;
                var p = m.GetParameters();
                if (p.Length == 2 && p[0].ParameterType == typeof(string) && p[1].ParameterType.IsInstanceOfType(value))
                {
                    try { m.Invoke(material, new[] { propName, value }); } catch { }
                    return;
                }
            }
        }

        internal static int GetIntMember(object target, string name, int defaultValue)
        {
            var val = GetMemberValue(target, name);
            if (val == null) return defaultValue;
            try { return Convert.ToInt32(val); } catch { return defaultValue; }
        }

        internal static object GetMemberValue(object target, string name)
        {
            if (target == null) return null;
            var type = target.GetType();
            var prop = type.GetProperty(name, InstanceFlags);
            if (prop != null && prop.CanRead && prop.GetIndexParameters().Length == 0)
            {
                try { return prop.GetValue(target, null); } catch { return null; }
            }
            var field = type.GetField(name, InstanceFlags);
            if (field != null)
            {
                try { return field.GetValue(target); } catch { return null; }
            }
            return null;
        }

        internal static bool SetMemberValue(object target, string name, object value)
        {
            if (target == null) return false;
            var type = target.GetType();
            var prop = type.GetProperty(name, InstanceFlags);
            if (prop != null && prop.CanWrite && prop.GetIndexParameters().Length == 0)
            {
                prop.SetValue(target, value, null);
                return true;
            }
            var field = type.GetField(name, InstanceFlags);
            if (field != null)
            {
                field.SetValue(target, value);
                return true;
            }
            return false;
        }

        internal static Type GetMemberDeclaredType(Type type, string name)
        {
            if (type == null) return null;
            var prop = type.GetProperty(name, InstanceFlags);
            if (prop != null) return prop.PropertyType;
            var field = type.GetField(name, InstanceFlags);
            return field != null ? field.FieldType : null;
        }

        internal static object CastToType(object obj, Type targetType)
        {
            if (obj == null || targetType == null || targetType.IsInstanceOfType(obj)) return obj;
            var srcType = obj.GetType();
            var key = new TypePair(srcType, targetType);
            MethodInfo closed;
            if (!_castMethodCache.TryGetValue(key, out closed))
            {
                closed = null;
                foreach (var m in srcType.GetMethods(InstanceFlags))
                {
                    if (m.Name == "TryCast" && m.IsGenericMethodDefinition && m.GetParameters().Length == 0)
                    {
                        try { closed = m.MakeGenericMethod(targetType); } catch { closed = null; }
                        break;
                    }
                }
                _castMethodCache[key] = closed;
            }
            if (closed == null) return obj;
            try { return closed.Invoke(obj, null); } catch { return obj; }
        }

        internal static IEnumerable<object> EnumerateAny(object collection)
        {
            if (collection == null) yield break;
            var enumerable = collection as IEnumerable;
            if (enumerable != null)
            {
                foreach (var item in enumerable) yield return item;
                yield break;
            }
            var type = collection.GetType();
            var countProp = type.GetProperty("Count", InstanceFlags) ?? type.GetProperty("Length", InstanceFlags);
            var getItem = type.GetMethod("get_Item", InstanceFlags, null, new[] { typeof(int) }, null);
            if (countProp == null || getItem == null) yield break;
            var count = Convert.ToInt32(countProp.GetValue(collection, null));
            for (int i = 0; i < count; ++i) yield return getItem.Invoke(collection, new object[] { i });
        }

        internal static bool IsUnityNull(object obj)
        {
            if (obj == null) return true;
            var type = obj.GetType();
            var ptrProp = GetPointerProperty(type);
            if (ptrProp != null)
            {
                try
                {
                    if ((IntPtr)ptrProp.GetValue(obj, null) == IntPtr.Zero) return true;
                }
                catch { }
            }
            MethodInfo eq;
            if (!_unityEqCache.TryGetValue(type, out eq))
            {
                eq = FindUnityEqualityOperator(type);
                _unityEqCache[type] = eq;
            }
            if (eq != null)
            {
                try { return (bool)eq.Invoke(null, new object[] { obj, null }); } catch { }
            }
            return false;
        }

        private static PropertyInfo GetPointerProperty(Type type)
        {
            PropertyInfo prop;
            if (!_pointerPropCache.TryGetValue(type, out prop))
            {
                var candidate = type.GetProperty("Pointer", InstanceFlags);
                prop = (candidate != null && candidate.PropertyType == typeof(IntPtr)) ? candidate : null;
                _pointerPropCache[type] = prop;
            }
            return prop;
        }

        private static MethodInfo FindUnityEqualityOperator(Type type)
        {
            for (var t = type; t != null; t = t.BaseType)
            {
                foreach (var eq in t.GetMethods(StaticFlags | BindingFlags.DeclaredOnly))
                {
                    if (eq.Name != "op_Equality") continue;
                    var p = eq.GetParameters();
                    if (p.Length == 2 && p[0].ParameterType.IsAssignableFrom(type) && p[1].ParameterType.IsAssignableFrom(type))
                        return eq;
                }
            }
            return null;
        }

        internal static bool SameObject(object a, object b)
        {
            if (ReferenceEquals(a, b)) return true;
            if (a == null || b == null) return false;
            var ptrA = TryGetIl2CppPointer(a);
            var ptrB = TryGetIl2CppPointer(b);
            if (ptrA != IntPtr.Zero && ptrB != IntPtr.Zero) return ptrA == ptrB;
            return Equals(a, b);
        }

        internal static IntPtr TryGetIl2CppPointer(object obj)
        {
            if (obj == null) return IntPtr.Zero;
            var prop = GetPointerProperty(obj.GetType());
            if (prop != null)
            {
                try { return (IntPtr)prop.GetValue(obj, null); } catch { }
            }
            return IntPtr.Zero;
        }

        internal static object ParseEnum(Type enumType, string name, int fallbackValue)
        {
            if (enumType == null) return fallbackValue;
            if (enumType.IsEnum)
            {
                try { return Enum.Parse(enumType, name, true); } catch { }
                return Enum.ToObject(enumType, fallbackValue);
            }
            return fallbackValue;
        }

        internal static Type FindType(string fullName, params string[] assemblyHints)
        {
            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
            {
                try
                {
                    var found = assembly.GetType(fullName, false);
                    if (found != null) return found;
                }
                catch { }
            }
            if (assemblyHints != null)
            {
                for (int i = 0; i < assemblyHints.Length; ++i)
                {
                    if (String.IsNullOrEmpty(assemblyHints[i])) continue;
                    try
                    {
                        var found = Type.GetType(fullName + ", " + assemblyHints[i], false);
                        if (found != null) return found;
                    }
                    catch { }
                }
            }
            return null;
        }

        internal static Exception Unwrap(Exception error)
        {
            while (error is TargetInvocationException && error.InnerException != null)
                error = error.InnerException;
            return error;
        }

        internal static void SafeLog(Action<string> log, string message)
        {
            if (log == null) return;
            try { log(message); } catch { }
        }
    }

    // 游戏根目录、UNITYTOOLS_FONT_NAME / XUAT OverrideFont 配置与纯 ASCII 优先多字体链定位。
    internal static class FontPathResolver
    {
        internal static string ResolvePreferredFontName(string gameRoot, string configuredFontName = null)
        {
            var envFont = TrimOrEmpty(Environment.GetEnvironmentVariable("UNITYTOOLS_FONT_NAME"));
            if (envFont.Length > 0) return envFont;
            var argFont = TrimOrEmpty(configuredFontName);
            if (argFont.Length > 0) return argFont;
            var iniFont = TrimOrEmpty(ReadConfiguredOverrideFont(gameRoot));
            return iniFont.Length > 0 ? iniFont : null;
        }

        internal static List<FontCandidate> ResolveFontChain(string gameRoot, string configuredFontName = null, string osFontsDir = null)
        {
            var chain = new List<FontCandidate>();
            try
            {
                // osFontsDir == null -> 使用系统字体目录；显式传 "" -> 仅扫描 gameRoot（供隔离单测确定性运行）
                var fontsDir = osFontsDir;
                if (fontsDir == null)
                {
                    try { fontsDir = Environment.GetFolderPath(Environment.SpecialFolder.Fonts); } catch { }
                    if (String.IsNullOrEmpty(fontsDir)) fontsDir = @"C:\Windows\Fonts";
                }

                var envFont = TrimOrEmpty(Environment.GetEnvironmentVariable("UNITYTOOLS_FONT_NAME"));
                var argFont = TrimOrEmpty(configuredFontName);
                var iniFont = (envFont.Length == 0 && argFont.Length == 0) ? TrimOrEmpty(ReadConfiguredOverrideFont(gameRoot)) : "";
                var preferred = envFont.Length > 0 ? envFont : (argFont.Length > 0 ? argFont : iniFont);
                var explicitCustom = (envFont.Length > 0 || argFont.Length > 0) && preferred.Length > 0 && !IsMapleFontName(preferred);
                var legacyCustom = !explicitCustom && iniFont.Length > 0 && !IsMapleFontName(iniFont);

                var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

                // 1. primary: 用户显式配置的非 Maple 字体优先；否则纯 ASCII OS 路径 MapleMono 优先于非 ASCII <gameRoot>\fonts\MapleMono
                if (explicitCustom)
                {
                    var customPath = ResolveConfiguredFontFile(preferred, fontsDir);
                    AddCandidateIfExists(chain, seen, customPath, 0, "primary");
                }

                if (chain.Count == 0)
                {
                    var osMaple = !String.IsNullOrEmpty(fontsDir) ? Path.Combine(fontsDir, "MapleMono-NF-CN-Regular.ttf") : null;
                    var bundledMaple = !String.IsNullOrEmpty(gameRoot)
                        ? Path.Combine(Path.Combine(gameRoot, "fonts"), "MapleMono-NF-CN-Regular.ttf")
                        : null;

                    if (FontReflectionOps.IsPureAscii(osMaple) && File.Exists(osMaple))
                        AddCandidateIfExists(chain, seen, osMaple, 0, "primary");
                    if (chain.Count == 0 && FontReflectionOps.IsPureAscii(bundledMaple) && File.Exists(bundledMaple))
                        AddCandidateIfExists(chain, seen, bundledMaple, 0, "primary");
                    if (chain.Count == 0 && !String.IsNullOrEmpty(osMaple) && File.Exists(osMaple))
                        AddCandidateIfExists(chain, seen, osMaple, 0, "primary");
                    if (chain.Count == 0 && !String.IsNullOrEmpty(bundledMaple) && File.Exists(bundledMaple))
                        AddCandidateIfExists(chain, seen, bundledMaple, 0, "primary");
                    if (chain.Count == 0 && legacyCustom)
                    {
                        var legacyPath = ResolveConfiguredFontFile(iniFont, fontsDir);
                        AddCandidateIfExists(chain, seen, legacyPath, 0, "primary");
                    }
                }

                if (!String.IsNullOrEmpty(fontsDir) && Directory.Exists(fontsDir))
                {
                    // 2. cjk-wide: msyh.ttc (0) -> msyhbd.ttc (0) -> Deng.ttf (0) -> simhei.ttf (0)
                    if (!AddFirstExisting(chain, seen, fontsDir, "cjk-wide", 0,
                        "msyh.ttc", "msyh.ttf", "msyhbd.ttc", "Deng.ttf", "Deng.ttc", "simhei.ttf")
                        && chain.Count == 0)
                    {
                        if (!AddFirstExisting(chain, seen, fontsDir, "cjk-wide", 0, "simsun.ttc", "simsun.ttf"))
                        {
                            var noto = MatchFontInDirectory(fontsDir, "NotoSansSC");
                            AddCandidateIfExists(chain, seen, noto, 0, "cjk-wide");
                        }
                    }

                    // 3. script-jp: YuGothR.ttc (0) -> meiryo.ttc (0)
                    AddFirstExisting(chain, seen, fontsDir, "script-jp", 0, "YuGothR.ttc", "YuGothM.ttc", "meiryo.ttc");

                    // 4. script-kr: malgun.ttf (0)
                    AddFirstExisting(chain, seen, fontsDir, "script-kr", 0, "malgun.ttf");

                    // 5. symbols: seguisym.ttf (0) — 补全 MapleMono 缺失的 ♡ ★ ☆ ♪ ♫
                    AddFirstExisting(chain, seen, fontsDir, "symbols", 0, "seguisym.ttf");
                }
            }
            catch { }
            return chain;
        }

        internal static string ResolveFontPath(string gameRoot, string configuredFontName = null, string osFontsDir = null)
        {
            var chain = ResolveFontChain(gameRoot, configuredFontName, osFontsDir);
            return chain.Count > 0 ? chain[0].Path : null;
        }

        internal static string MapFileNameToOsFontName(string fontPath)
        {
            if (String.IsNullOrEmpty(fontPath)) return null;
            var file = Path.GetFileName(fontPath);
            if (String.IsNullOrEmpty(file)) return null;
            var lower = file.ToLowerInvariant();
            if (lower.StartsWith("maplemono", StringComparison.Ordinal)) return "Maple Mono NF CN";
            if (lower == "msyh.ttc" || lower == "msyh.ttf" || lower == "msyhbd.ttc") return "Microsoft YaHei";
            if (lower == "deng.ttf" || lower == "deng.ttc" || lower == "dengb.ttf") return "DengXian";
            if (lower == "simhei.ttf") return "SimHei";
            if (lower == "simsun.ttc" || lower == "simsun.ttf") return "SimSun";
            if (lower == "yugothr.ttc" || lower == "yugothm.ttc") return "Yu Gothic";
            if (lower == "meiryo.ttc") return "Meiryo";
            if (lower == "malgun.ttf") return "Malgun Gothic";
            if (lower == "seguisym.ttf") return "Segoe UI Symbol";
            return null;
        }

        private static string ResolveConfiguredFontFile(string custom, string fontsDir)
        {
            if (String.IsNullOrEmpty(custom)) return null;
            if (File.Exists(custom)) return custom;
            return MatchFontInDirectory(fontsDir, custom);
        }

        private static bool AddFirstExisting(List<FontCandidate> chain, HashSet<string> seen, string fontsDir, string role, int faceIndex, params string[] fileNames)
        {
            for (int i = 0; i < fileNames.Length; ++i)
            {
                var full = Path.Combine(fontsDir, fileNames[i]);
                if (!File.Exists(full)) continue;
                // File exists on disk: add if not already present, and stop role search to avoid duplicating
                // sibling variants of the same font family (e.g. msyh.ttc already primary -> don't add msyhbd.ttc).
                AddCandidateIfExists(chain, seen, full, faceIndex, role);
                return true;
            }
            return false;
        }

        private static bool AddCandidateIfExists(List<FontCandidate> chain, HashSet<string> seen, string path, int faceIndex, string role)
        {
            if (String.IsNullOrEmpty(path) || !File.Exists(path)) return false;
            string norm;
            try { norm = Path.GetFullPath(path); } catch { norm = path; }
            if (!seen.Add(norm)) return false;
            chain.Add(new FontCandidate { Path = path, FaceIndex = faceIndex, Role = role });
            return true;
        }

        private static bool IsMapleFontName(string fontName)
        {
            var key = NormalizeFontKey(fontName);
            return key == "maplemononfcn" || key == "maplemono" || key == "maplemononfcnregular";
        }

        private static string TrimOrEmpty(string value)
        {
            return value == null ? "" : value.Trim();
        }

        internal static string ResolveGameRoot(string gameRootOverride)
        {
            if (!String.IsNullOrEmpty(gameRootOverride)) return gameRootOverride;
            try
            {
                var pathsType = FontReflectionOps.FindType("BepInEx.Paths");
                if (pathsType != null)
                {
                    var prop = pathsType.GetProperty("GameRootPath", FontReflectionOps.StaticFlags);
                    var val = prop != null ? prop.GetValue(null, null) as string : null;
                    if (!String.IsNullOrEmpty(val)) return val;
                }
            }
            catch { }
            try
            {
                var loc = typeof(FontFallback).Assembly.Location;
                if (!String.IsNullOrEmpty(loc))
                {
                    var dir = Path.GetDirectoryName(loc);
                    if (!String.IsNullOrEmpty(dir))
                    {
                        var parent = Directory.GetParent(dir);
                        var grand = parent != null ? parent.Parent : null;
                        if (grand != null && String.Equals(parent.Name, "BepInEx", StringComparison.OrdinalIgnoreCase))
                            return grand.FullName;
                    }
                }
            }
            catch { }
            return Environment.CurrentDirectory;
        }

        internal static string ReadConfiguredOverrideFont(string gameRoot)
        {
            if (String.IsNullOrEmpty(gameRoot)) return null;
            var ini = Path.Combine(Path.Combine(Path.Combine(gameRoot, "BepInEx"), "config"), "AutoTranslatorConfig.ini");
            if (!File.Exists(ini)) return null;
            try
            {
                var inBehaviour = false;
                foreach (var raw in File.ReadAllLines(ini))
                {
                    var line = raw.Trim();
                    if (line.Length == 0 || line[0] == ';' || line[0] == '#') continue;
                    if (line[0] == '[' && line[line.Length - 1] == ']')
                    {
                        inBehaviour = String.Equals(line, "[Behaviour]", StringComparison.OrdinalIgnoreCase);
                        continue;
                    }
                    if (!inBehaviour) continue;
                    var eq = line.IndexOf('=');
                    if (eq <= 0) continue;
                    if (String.Equals(line.Substring(0, eq).Trim(), "OverrideFont", StringComparison.OrdinalIgnoreCase))
                        return line.Substring(eq + 1).Trim();
                }
            }
            catch { }
            return null;
        }

        private static string MatchFontInDirectory(string fontsDir, string fontName)
        {
            if (String.IsNullOrEmpty(fontsDir) || !Directory.Exists(fontsDir)) return null;

            string[] mappedFiles = KnownFontFiles(fontName);
            if (mappedFiles != null)
            {
                foreach (var file in mappedFiles)
                {
                    var full = Path.Combine(fontsDir, file);
                    if (File.Exists(full)) return full;
                }
            }

            foreach (var candidate in new[] { fontName, fontName + ".ttf", fontName + ".ttc", fontName + ".otf" })
            {
                var full = Path.Combine(fontsDir, candidate);
                if (File.Exists(full)) return full;
            }

            var targetNorm = NormalizeFontKey(fontName);
            if (targetNorm.Length == 0) return null;

            string prefixHit = null;
            string containsHit = null;
            foreach (var file in Directory.GetFiles(fontsDir))
            {
                var ext = Path.GetExtension(file);
                if (!String.Equals(ext, ".ttf", StringComparison.OrdinalIgnoreCase)
                    && !String.Equals(ext, ".ttc", StringComparison.OrdinalIgnoreCase)
                    && !String.Equals(ext, ".otf", StringComparison.OrdinalIgnoreCase))
                    continue;
                var stemNorm = NormalizeFontKey(Path.GetFileNameWithoutExtension(file));
                if (stemNorm == targetNorm) return file;
                if (prefixHit == null && stemNorm.StartsWith(targetNorm, StringComparison.Ordinal)) prefixHit = file;
                else if (containsHit == null && stemNorm.IndexOf(targetNorm, StringComparison.Ordinal) >= 0) containsHit = file;
            }
            return prefixHit ?? containsHit;
        }

        private static string PickFallbackOsFont(string fontsDir)
        {
            if (String.IsNullOrEmpty(fontsDir) || !Directory.Exists(fontsDir)) return null;
            foreach (var file in new[] { "MapleMono-NF-CN-Regular.ttf", "msyh.ttc", "msyh.ttf", "msyhbd.ttc", "simhei.ttf", "Deng.ttf", "Deng.ttc", "simsun.ttc" })
            {
                var full = Path.Combine(fontsDir, file);
                if (File.Exists(full)) return full;
            }
            return MatchFontInDirectory(fontsDir, "NotoSansSC");
        }

        private static string[] KnownFontFiles(string fontName)
        {
            var key = NormalizeFontKey(fontName);
            if (key == "maplemononfcn" || key == "maplemono" || key == "maplemononfcnregular")
                return new[] { "MapleMono-NF-CN-Regular.ttf" };
            if (key == "microsoftyahei" || key == "微软雅黑" || key == "msyh")
                return new[] { "msyh.ttc", "msyh.ttf", "msyhbd.ttc" };
            if (key == "simhei" || key == "黑体")
                return new[] { "simhei.ttf" };
            if (key == "simsun" || key == "宋体")
                return new[] { "simsun.ttc", "simsun.ttf" };
            if (key == "dengxian" || key == "等线")
                return new[] { "Deng.ttf", "Deng.ttc", "Dengb.ttf" };
            if (key == "meiryo")
                return new[] { "meiryo.ttc" };
            if (key == "yugothic")
                return new[] { "YuGothR.ttc", "YuGothM.ttc" };
            if (key == "malgungothic" || key == "malgun")
                return new[] { "malgun.ttf" };
            if (key == "segoeuisymbol" || key == "seguisym")
                return new[] { "seguisym.ttf" };
            return null;
        }

        private static string NormalizeFontKey(string text)
        {
            if (String.IsNullOrEmpty(text)) return "";
            var chars = new char[text.Length];
            int n = 0;
            for (int i = 0; i < text.Length; ++i)
            {
                var c = text[i];
                if (c == ' ' || c == '-' || c == '_' || c == '\t') continue;
                chars[n++] = Char.ToLowerInvariant(c);
            }
            return new string(chars, 0, n);
        }
    }
}
