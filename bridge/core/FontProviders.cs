using System;
using System.Collections.Generic;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text;

namespace UnityTools
{
    public sealed class FontChainNode
    {
        public FontCandidate Candidate;
        public object Asset;
        public string Tier;
        public FontProbeResult Probe;
    }

    public sealed class FontChainRecord
    {
        public string Role;
        public string File;
        public int FaceIndex;
        public string Tier;
        public bool Verified;
        public string Reason;
    }

    // 多 UI 引擎字体提供器（TMP / UGUI / UI Toolkit）与 O(1) 缓存成员访问。
    // 严格零 UnityEngine.* / TMPro.* / UIElements.* 编译期引用，零 partial 类；Harmony 钩子拆于 FontHooks.cs。
    internal static class FontProviders
    {
        private const int MaxTrackedIl2CppPtrs = 4096;

        private sealed class TmpTextRefreshMembers
        {
            public Func<object, object> GetFont;
            public MethodInfo ForceMeshUpdate0;
            public MethodInfo ForceMeshUpdate2;
            public MethodInfo SetAllDirty;
        }

        private sealed class UguiTextMembers
        {
            public MethodInfo GetFont;
            public MethodInfo SetFont;
            public MethodInfo GetText;
        }

        private sealed class FontCoverageMembers
        {
            public MethodInfo RequestChars1;
            public MethodInfo HasCharacter;
            public MethodInfo GetCharacterInfo2;
        }

        private static readonly object _attachedLock = new object();
        private static readonly HashSet<long> _attachedIl2CppFontPtrs = new HashSet<long>();
        private static readonly HashSet<long> _attachedIl2CppPanelPtrs = new HashSet<long>();
        private static ConditionalWeakTable<object, object> _managedFontTracker = new ConditionalWeakTable<object, object>();
        private static ConditionalWeakTable<object, object> _managedPanelTracker = new ConditionalWeakTable<object, object>();
        private static readonly object _seenMarker = new object();

        private static readonly object _cacheLock = new object();
        private static readonly Dictionary<Type, TmpTextRefreshMembers> _tmpRefreshCache = new Dictionary<Type, TmpTextRefreshMembers>();
        private static readonly Dictionary<Type, UguiTextMembers> _uguiTextMemberCache = new Dictionary<Type, UguiTextMembers>();
        private static readonly Dictionary<Type, FontCoverageMembers> _fontCoverageCache = new Dictionary<Type, FontCoverageMembers>();
        private static readonly Dictionary<Type, MethodInfo> _shaderFindCache = new Dictionary<Type, MethodInfo>();

        private static readonly List<FontChainNode> _uiToolkitChain = new List<FontChainNode>();
        private static bool _uiToolkitBuilt;
        private static bool _uiToolkitActive;
        private static int _attachedUiToolkitPanels;

        private static readonly Dictionary<string, object> _uguiFontsByPath = new Dictionary<string, object>(StringComparer.OrdinalIgnoreCase);
        private static readonly HashSet<string> _uguiFailedPaths = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        private static bool _uguiActive;
        private static int _uguiSwapCount;

        internal static bool UiToolkitActive { get { return _uiToolkitActive; } }
        internal static int AttachedUiToolkitPanels { get { return _attachedUiToolkitPanels; } }
        internal static bool UguiActive { get { return _uguiActive; } }
        internal static int UguiSwapCount { get { return _uguiSwapCount; } }

        internal static void MarkUguiActive() { _uguiActive = true; }

        internal static void ResetForTests()
        {
            FontHooks.ResetForTests();
            lock (_attachedLock)
            {
                _attachedIl2CppFontPtrs.Clear();
                _attachedIl2CppPanelPtrs.Clear();
                _managedFontTracker = new ConditionalWeakTable<object, object>();
                _managedPanelTracker = new ConditionalWeakTable<object, object>();
            }

            lock (_cacheLock)
            {
                _tmpRefreshCache.Clear();
                _uguiTextMemberCache.Clear();
                _fontCoverageCache.Clear();
                _shaderFindCache.Clear();
            }

            _uiToolkitChain.Clear();
            _uiToolkitBuilt = false;
            _uiToolkitActive = false;
            _attachedUiToolkitPanels = 0;

            _uguiFontsByPath.Clear();
            _uguiFailedPaths.Clear();
            _uguiActive = false;
            _uguiSwapCount = 0;
        }

        internal static bool IsFontAttached(object font)
        {
            if (font == null) return false;
            var ptr = FontReflectionOps.TryGetIl2CppPointer(font);
            lock (_attachedLock)
            {
                if (ptr != IntPtr.Zero) return _attachedIl2CppFontPtrs.Contains(ptr.ToInt64());
                object marker;
                return _managedFontTracker.TryGetValue(font, out marker);
            }
        }

        internal static bool MarkFontAttached(object font)
        {
            return MarkTracked(font, _attachedIl2CppFontPtrs, _managedFontTracker);
        }

        private static bool MarkPanelAttached(object panel)
        {
            return MarkTracked(panel, _attachedIl2CppPanelPtrs, _managedPanelTracker);
        }

        private static bool MarkTracked(object item, HashSet<long> ptrSet, ConditionalWeakTable<object, object> managedTable)
        {
            if (item == null) return false;
            var ptr = FontReflectionOps.TryGetIl2CppPointer(item);
            lock (_attachedLock)
            {
                if (ptr != IntPtr.Zero)
                {
                    if (ptrSet.Count >= MaxTrackedIl2CppPtrs) ptrSet.Clear();
                    return ptrSet.Add(ptr.ToInt64());
                }
                object marker;
                if (managedTable.TryGetValue(item, out marker)) return false;
                managedTable.Add(item, _seenMarker);
                return true;
            }
        }

        internal static bool IsChainAsset(List<FontChainNode> chain, object target)
        {
            if (chain == null || target == null) return false;
            for (int i = 0; i < chain.Count; ++i)
                if (FontReflectionOps.SameObject(chain[i].Asset, target)) return true;
            return false;
        }

        // ---- Hook Read Helpers (used by FontHooks) ----
        internal static object GetTmpTextFont(object tmpText)
        {
            if (FontReflectionOps.IsUnityNull(tmpText)) return null;
            var members = GetTmpTextRefreshMembers(tmpText.GetType());
            if (members == null || members.GetFont == null) return null;
            try { return members.GetFont(tmpText); } catch { return null; }
        }

        internal static string GetUguiTextValue(object uguiText)
        {
            if (FontReflectionOps.IsUnityNull(uguiText)) return null;
            var members = GetUguiTextMembers(uguiText.GetType());
            if (members == null || members.GetText == null) return null;
            try
            {
                object raw;
                return UnsafeInteropGuard.TryInvoke(members.GetText, uguiText, null, out raw) ? raw as string : null;
            }
            catch { return null; }
        }

        // ---- SDF Shader Fidelity ----
        internal static bool EnsureMaterialShader(object fallbackAsset, IEnumerable<object> liveFonts, Type materialType, Type shaderType, Action<string> log)
        {
            try
            {
                if (FontReflectionOps.IsUnityNull(fallbackAsset)) return false;
                var material = FontReflectionOps.GetMemberValue(fallbackAsset, "material");
                var shader = FontReflectionOps.IsUnityNull(material) ? null : FontReflectionOps.GetMemberValue(material, "shader");
                if (!FontReflectionOps.IsUnityNull(material) && !FontReflectionOps.IsUnityNull(shader)) return true;

                object resolvedShader = FindPreferredSdfShader(shaderType);
                if (FontReflectionOps.IsUnityNull(resolvedShader))
                    resolvedShader = BorrowSdfDonorShader(fallbackAsset, liveFonts);
                if (FontReflectionOps.IsUnityNull(resolvedShader)) return false;

                if (FontReflectionOps.IsUnityNull(material))
                {
                    var matType = materialType ?? FontReflectionOps.GetMemberDeclaredType(fallbackAsset.GetType(), "material");
                    material = FontReflectionOps.ConstructMaterial(matType, resolvedShader);
                    if (FontReflectionOps.IsUnityNull(material)) return false;
                    FontReflectionOps.SetMemberValue(fallbackAsset, "material", material);
                    FontReflectionOps.SetDontUnloadUnusedAsset(material);
                }
                else
                {
                    FontReflectionOps.SetMemberValue(material, "shader", resolvedShader);
                }

                var atlasTex = FontReflectionOps.GetAtlasTexture(fallbackAsset);
                if (!FontReflectionOps.IsUnityNull(atlasTex))
                    FontReflectionOps.InvokeMaterialSetter(material, "SetTexture", "_MainTex", atlasTex);

                var atlasWidth = FontReflectionOps.GetIntMember(fallbackAsset, "atlasWidth", FontAssetFactory.DefaultAtlasSize);
                var atlasHeight = FontReflectionOps.GetIntMember(fallbackAsset, "atlasHeight", FontAssetFactory.DefaultAtlasSize);
                var atlasPadding = FontReflectionOps.GetIntMember(fallbackAsset, "atlasPadding", FontAssetFactory.DefaultAtlasPadding);
                FontReflectionOps.InvokeMaterialSetter(material, "SetFloat", "_TextureWidth", (float)atlasWidth);
                FontReflectionOps.InvokeMaterialSetter(material, "SetFloat", "_TextureHeight", (float)atlasHeight);
                FontReflectionOps.InvokeMaterialSetter(material, "SetFloat", "_GradientScale", (float)(atlasPadding + 1));
                FontReflectionOps.InvokeMaterialSetter(material, "SetFloat", "_ScaleRatioA", 1f);
                FontReflectionOps.InvokeMaterialSetter(material, "SetFloat", "_ScaleRatioB", 1f);
                FontReflectionOps.InvokeMaterialSetter(material, "SetFloat", "_ScaleRatioC", 1f);
                return true;
            }
            catch (Exception error)
            {
                FontReflectionOps.SafeLog(log, "font fallback: shader setup failed: " + FontReflectionOps.Unwrap(error).Message);
                return false;
            }
        }

        private static object FindPreferredSdfShader(Type shaderType)
        {
            var names = new[] { "TextMeshPro/Mobile/Distance Field", "TextMeshPro/Distance Field" };
            for (int i = 0; i < names.Length; ++i)
            {
                var found = UnityHostReflect.FindShader(names[i]);
                if (!FontReflectionOps.IsUnityNull(found)) return found;
            }
            if (shaderType == null) return null;

            MethodInfo findMethod;
            lock (_cacheLock)
            {
                if (!_shaderFindCache.TryGetValue(shaderType, out findMethod))
                {
                    findMethod = shaderType.GetMethod("Find", FontReflectionOps.StaticFlags, null, new[] { typeof(string) }, null);
                    _shaderFindCache[shaderType] = findMethod;
                }
            }
            if (findMethod == null) return null;
            for (int i = 0; i < names.Length; ++i)
            {
                try
                {
                    object found;
                    if (UnsafeInteropGuard.TryInvoke(findMethod, null, new object[] { names[i] }, out found) && !FontReflectionOps.IsUnityNull(found))
                        return found;
                }
                catch { }
            }
            return null;
        }

        private static object BorrowSdfDonorShader(object fallbackAsset, IEnumerable<object> liveFonts)
        {
            if (liveFonts == null) return null;
            foreach (var candidate in liveFonts)
            {
                if (FontReflectionOps.IsUnityNull(candidate) || FontReflectionOps.SameObject(candidate, fallbackAsset)) continue;
                var candMat = FontReflectionOps.GetMemberValue(candidate, "material");
                if (FontReflectionOps.IsUnityNull(candMat)) continue;
                var candShader = FontReflectionOps.GetMemberValue(candMat, "shader");
                if (FontReflectionOps.IsUnityNull(candShader)) continue;

                bool hasPropMethod;
                bool hasGradientScale = FontReflectionOps.HasMaterialProperty(candMat, "_GradientScale", out hasPropMethod);
                if (hasPropMethod)
                {
                    if (!hasGradientScale) continue;
                    return candShader;
                }

                var shaderName = FontReflectionOps.GetStringMember(candShader, "name") ?? "";
                if (shaderName.IndexOf("Bitmap", StringComparison.OrdinalIgnoreCase) >= 0) continue;
                return candShader;
            }
            return null;
        }

        // ---- TMP Attachment + Legacy Table + Negative Cache Invalidation + Refresh ----
        internal static bool AttachSingleFallbackToFont(object targetFontAsset, object fallbackFontAsset, out bool present)
        {
            present = false;
            try
            {
                if (FontReflectionOps.IsUnityNull(targetFontAsset) || FontReflectionOps.IsUnityNull(fallbackFontAsset)) return false;
                if (FontReflectionOps.SameObject(targetFontAsset, fallbackFontAsset)) return false;

                var t = targetFontAsset.GetType();
                bool hasModernMember = FontReflectionOps.GetMemberDeclaredType(t, "fallbackFontAssetTable") != null
                    || FontReflectionOps.GetMemberDeclaredType(t, "m_FallbackFontAssetTable") != null;
                bool hasLegacyMember = FontReflectionOps.GetMemberDeclaredType(t, "fallbackFontAssets") != null;

                bool addedModern = false;
                bool presentModern = false;
                if (hasModernMember)
                    presentModern = AttachToNamedListMember(targetFontAsset, "fallbackFontAssetTable", "m_FallbackFontAssetTable", fallbackFontAsset, out addedModern);

                bool addedLegacy = false;
                bool presentLegacy = false;
                if (hasLegacyMember)
                    presentLegacy = AttachToNamedListMember(targetFontAsset, "fallbackFontAssets", null, fallbackFontAsset, out addedLegacy);

                present = hasModernMember ? presentModern : (hasLegacyMember && presentLegacy);
                return addedModern || addedLegacy;
            }
            catch
            {
                present = false;
                return false;
            }
        }

        internal static bool AttachChainToFont(object targetFontAsset, List<FontChainNode> chain, out bool chainComplete)
        {
            chainComplete = false;
            if (FontReflectionOps.IsUnityNull(targetFontAsset) || chain == null || chain.Count == 0) return false;
            if (IsChainAsset(chain, targetFontAsset)) return false;

            bool anyAdded = false;
            bool allPresent = true;
            int aliveCount = 0;
            for (int i = 0; i < chain.Count; ++i)
            {
                var nodeAsset = chain[i].Asset;
                if (FontReflectionOps.IsUnityNull(nodeAsset)) continue;
                ++aliveCount;
                bool nodePresent;
                if (AttachSingleFallbackToFont(targetFontAsset, nodeAsset, out nodePresent))
                    anyAdded = true;
                if (!nodePresent) allPresent = false;
            }
            chainComplete = aliveCount > 0 && allPresent;
            return anyAdded;
        }

        internal static bool AttachChainToTmpSettings(
            FontFallback.RuntimeEnv env,
            object settingsInstance,
            List<FontChainNode> chain,
            List<object> newlyUpdatedFonts,
            List<object> completedFonts)
        {
            if (env == null || env.TmpSettingsType == null || FontReflectionOps.IsUnityNull(settingsInstance) || chain == null || chain.Count == 0)
                return false;

            bool addedAny = false;
            for (int i = 0; i < chain.Count; ++i)
            {
                if (FontReflectionOps.AttachToTmpSettings(env.TmpSettingsType, settingsInstance, chain[i].Asset))
                    addedAny = true;
            }

            var defaultFont = GetTmpDefaultFontAsset(env.TmpSettingsType, settingsInstance);
            if (!FontReflectionOps.IsUnityNull(defaultFont) && !IsChainAsset(chain, defaultFont))
            {
                bool chainComplete;
                if (AttachChainToFont(defaultFont, chain, out chainComplete))
                {
                    addedAny = true;
                    if (newlyUpdatedFonts != null && !ContainsSameObject(newlyUpdatedFonts, defaultFont))
                        newlyUpdatedFonts.Add(defaultFont);
                }
                if (chainComplete && completedFonts != null && !ContainsSameObject(completedFonts, defaultFont))
                    completedFonts.Add(defaultFont);
            }
            return addedAny;
        }

        internal static void InvalidateFontNegativeCache(FontFallback.RuntimeEnv env, object targetFont, bool clearStaticLookup = true)
        {
            if (FontReflectionOps.IsUnityNull(targetFont)) return;
            var missingSet = FontReflectionOps.GetMemberValue(targetFont, "m_MissingUnicodesFromFontFile");
            if (missingSet != null) FontReflectionOps.ClearCollection(missingSet);
            ClearLookupTablesAndNotify(env, targetFont, clearStaticLookup);
        }

        internal static bool RemoveMissingUnicode(object targetFont, uint codepoint)
        {
            if (FontReflectionOps.IsUnityNull(targetFont)) return false;
            var missingSet = FontReflectionOps.GetMemberValue(targetFont, "m_MissingUnicodesFromFontFile");
            if (missingSet == null) return false;
            bool methodFound;
            FontReflectionOps.RemoveFromCollection(missingSet, codepoint, out methodFound);
            return methodFound || FontReflectionOps.ClearCollection(missingSet);
        }

        internal static void InvalidateFontMissingGlyph(FontFallback.RuntimeEnv env, object targetFont, uint codepoint)
        {
            if (FontReflectionOps.IsUnityNull(targetFont)) return;
            RemoveMissingUnicode(targetFont, codepoint);
            ClearLookupTablesAndNotify(env, targetFont, clearStaticLookup: true);
        }

        private static void ClearLookupTablesAndNotify(FontFallback.RuntimeEnv env, object targetFont, bool clearStaticLookup)
        {
            ClearLookupMember(targetFont, "FallbackSearchQueryLookup");
            if (clearStaticLookup) ClearLookupMember(targetFont, "k_SearchedFontAssetLookup");
            if (env == null) return;
            ClearStaticLookupMember(env.TmpFontAssetType, "FallbackSearchQueryLookup");
            ClearStaticLookupMember(env.TmpFontAssetUtilitiesType, "FallbackSearchQueryLookup");
            if (clearStaticLookup)
            {
                ClearStaticLookupMember(env.TmpFontAssetType, "k_SearchedFontAssetLookup");
                ClearStaticLookupMember(env.TmpFontAssetUtilitiesType, "k_SearchedFontAssetLookup");
            }
            FireOnFontAssetChanged(env.TmpEventManagerType, targetFont);
        }

        internal static void RefreshActiveTmpTexts(FontFallback.RuntimeEnv env, List<object> updatedFonts)
        {
            if (env == null || env.TmpTextType == null || updatedFonts == null || updatedFonts.Count == 0) return;
            var texts = FontReflectionOps.FindLiveObjectsOfType(env, env.TmpTextType);
            if (texts.Count == 0) return;

            for (int i = 0; i < texts.Count; ++i)
            {
                var txt = texts[i];
                if (FontReflectionOps.IsUnityNull(txt)) continue;
                var members = GetTmpTextRefreshMembers(txt.GetType());
                if (members == null || members.GetFont == null) continue;
                object txtFont;
                try { txtFont = members.GetFont(txt); } catch { continue; }
                if (!ContainsSameObject(updatedFonts, txtFont)) continue;

                bool isActive = IsTmpTextActiveInHierarchy(txt);
                InvokeTmpTextRefresh(txt, members, isActive);
            }
        }

        private static bool IsTmpTextActiveInHierarchy(object txt)
        {
            try
            {
                var go = UnityHostReflect.GetComponentGameObject(txt);
                if (go != null) return UnityHostReflect.IsGameObjectActiveInHierarchy(go);
            }
            catch { }
            return true;
        }

        private static void InvokeTmpTextRefresh(object txt, TmpTextRefreshMembers members, bool isActive)
        {
            try
            {
                object ignored;
                if (!isActive)
                {
                    if (members.SetAllDirty != null) UnsafeInteropGuard.TryInvoke(members.SetAllDirty, txt, null, out ignored);
                    return;
                }
                if (members.ForceMeshUpdate0 != null && UnsafeInteropGuard.TryInvoke(members.ForceMeshUpdate0, txt, null, out ignored)) return;
                if (members.ForceMeshUpdate2 != null && UnsafeInteropGuard.TryInvoke(members.ForceMeshUpdate2, txt, new object[] { false, false }, out ignored)) return;
                if (members.SetAllDirty != null) UnsafeInteropGuard.TryInvoke(members.SetAllDirty, txt, null, out ignored);
            }
            catch { }
        }

        private static object GetTmpDefaultFontAsset(Type tmpSettingsType, object settingsInstance)
        {
            try
            {
                var staticProp = tmpSettingsType.GetProperty("defaultFontAsset", FontReflectionOps.StaticFlags);
                object val;
                if (staticProp != null && UnsafeInteropGuard.TryGetPropertyValue(staticProp, null, null, out val) && !FontReflectionOps.IsUnityNull(val))
                    return val;
            }
            catch { }
            return FontReflectionOps.GetMemberValue(settingsInstance, "m_defaultFontAsset")
                ?? FontReflectionOps.GetMemberValue(settingsInstance, "defaultFontAsset");
        }

        private static bool AttachToNamedListMember(object target, string primaryName, string altName, object item, out bool added)
        {
            added = false;
            var table = FontReflectionOps.GetMemberValue(target, primaryName)
                ?? (altName != null ? FontReflectionOps.GetMemberValue(target, altName) : null);
            if (table == null)
            {
                var memberType = FontReflectionOps.GetMemberDeclaredType(target.GetType(), primaryName)
                    ?? (altName != null ? FontReflectionOps.GetMemberDeclaredType(target.GetType(), altName) : null);
                if (memberType != null)
                {
                    try { table = Activator.CreateInstance(memberType); } catch { }
                    if (table != null)
                    {
                        bool wrote = false;
                        try { wrote = FontReflectionOps.SetMemberValue(target, primaryName, table); } catch { wrote = false; }
                        if (!wrote && altName != null)
                        {
                            try { wrote = FontReflectionOps.SetMemberValue(target, altName, table); } catch { wrote = false; }
                        }
                        if (!wrote) return false;
                    }
                }
            }
            return table != null && FontReflectionOps.ListContainsOrAddUnique(table, item, out added);
        }

        private static void ClearLookupMember(object target, string memberName)
        {
            var val = FontReflectionOps.GetMemberValue(target, memberName);
            if (val != null) FontReflectionOps.ClearCollection(val);
        }

        private static void ClearStaticLookupMember(Type type, string memberName)
        {
            if (type == null) return;
            try
            {
                var field = type.GetField(memberName, FontReflectionOps.StaticFlags);
                if (field != null)
                {
                    var val = field.GetValue(null);
                    if (val != null) FontReflectionOps.ClearCollection(val);
                    return;
                }
                var prop = type.GetProperty(memberName, FontReflectionOps.StaticFlags);
                object propVal;
                if (prop != null && UnsafeInteropGuard.TryGetPropertyValue(prop, null, null, out propVal) && propVal != null)
                    FontReflectionOps.ClearCollection(propVal);
            }
            catch { }
        }

        private static void FireOnFontAssetChanged(Type eventManagerType, object targetFont)
        {
            if (eventManagerType == null || FontReflectionOps.IsUnityNull(targetFont)) return;
            try
            {
                object evObj = null;
                var field = eventManagerType.GetField("ON_FONT_ASSET_CHANGED", FontReflectionOps.StaticFlags);
                if (field != null) evObj = field.GetValue(null);
                else
                {
                    var prop = eventManagerType.GetProperty("ON_FONT_ASSET_CHANGED", FontReflectionOps.StaticFlags);
                    if (prop != null) UnsafeInteropGuard.TryGetPropertyValue(prop, null, null, out evObj);
                }
                if (evObj == null) return;
                foreach (var m in evObj.GetType().GetMethods(FontReflectionOps.InstanceFlags))
                {
                    if (m.Name != "Call") continue;
                    var p = m.GetParameters();
                    if (p.Length == 2 && p[0].ParameterType == typeof(bool) && p[1].ParameterType.IsInstanceOfType(targetFont))
                    {
                        object ignored;
                        if (UnsafeInteropGuard.TryInvoke(m, evObj, new[] { (object)true, targetFont }, out ignored))
                            return;
                    }
                }
            }
            catch { }
        }

        private static bool ContainsSameObject(List<object> list, object target)
        {
            if (list == null || target == null) return false;
            for (int i = 0; i < list.Count; ++i)
                if (FontReflectionOps.SameObject(list[i], target)) return true;
            return false;
        }

        // ---- UGUI Multi-Font Chain On-Demand Fallback Provider ----
        internal static bool EnsureUguiTextFont(
            FontFallback.RuntimeEnv env,
            List<FontCandidate> candidates,
            string configuredFont,
            Action<string> log,
            object textComponent,
            string text)
        {
            if (String.IsNullOrEmpty(text) || FontReflectionOps.IsPureAscii(text))
                return false;
            if (FontReflectionOps.IsUnityNull(textComponent) || candidates == null || candidates.Count == 0)
                return false;

            // Collect distinct non-ASCII BMP characters (safely skipping UTF-16 surrogate halves!)
            var nonAscii = ExtractNonAsciiBmpChars(text);
            if (nonAscii.Count == 0) return false;

            var members = GetUguiTextMembers(textComponent.GetType());
            if (members == null || members.GetFont == null || members.SetFont == null) return false;

            object currentFont;
            try
            {
                if (!UnsafeInteropGuard.TryInvoke(members.GetFont, textComponent, null, out currentFont))
                    return false;
            }
            catch { return false; }

            var probeStr = new string(nonAscii.ToArray());
            List<char> missingChars;
            if (FontReflectionOps.IsUnityNull(currentFont))
            {
                missingChars = nonAscii;
            }
            else
            {
                bool hasCoverageApi;
                missingChars = FindMissingChars(currentFont, nonAscii, probeStr, out hasCoverageApi);
                if (!hasCoverageApi || missingChars.Count == 0)
                    return false;
            }

            // Walk the full multi-font chain lazily until we find a font covering the missing glyphs!
            var missingProbe = new string(missingChars.ToArray());
            object bestFallback = null;
            int bestCovered = 0;
            for (int i = 0; i < candidates.Count; ++i)
            {
                var candFont = GetOrCreateUguiFontForCandidate(env, candidates[i], configuredFont, log);
                if (FontReflectionOps.IsUnityNull(candFont) || FontReflectionOps.SameObject(candFont, currentFont))
                    continue;

                bool candHasApi;
                var stillMissing = FindMissingChars(candFont, missingChars, missingProbe, out candHasApi);
                if (!candHasApi)
                {
                    if (bestFallback == null) bestFallback = candFont;
                    break;
                }
                int covered = missingChars.Count - stillMissing.Count;
                if (covered == missingChars.Count)
                {
                    bestFallback = candFont;
                    bestCovered = covered;
                    break;
                }
                if (covered > bestCovered)
                {
                    bestCovered = covered;
                    bestFallback = candFont;
                }
            }

            if (FontReflectionOps.IsUnityNull(bestFallback)) return false;

            try
            {
                object ignored;
                if (!UnsafeInteropGuard.TryInvoke(members.SetFont, textComponent, new[] { bestFallback }, out ignored))
                    return false;
                ++_uguiSwapCount;
                return true;
            }
            catch
            {
                return false;
            }
        }

        private static List<char> ExtractNonAsciiBmpChars(string text)
        {
            var list = new List<char>();
            for (int i = 0; i < text.Length; ++i)
            {
                char ch = text[i];
                if (ch <= 0x7F || Char.IsSurrogate(ch)) continue;
                bool dup = false;
                for (int j = 0; j < list.Count; ++j)
                    if (list[j] == ch) { dup = true; break; }
                if (!dup) list.Add(ch);
            }
            return list;
        }

        private static List<char> FindMissingChars(object font, List<char> chars, string probeString, out bool hasCoverageApi)
        {
            hasCoverageApi = false;
            var missing = new List<char>();
            var cov = GetFontCoverageMembers(font.GetType());
            bool canHasChar = cov != null && cov.HasCharacter != null && UnsafeInteropGuard.IsSafe(cov.HasCharacter);
            bool canGetInfo = cov != null && cov.GetCharacterInfo2 != null && UnsafeInteropGuard.IsSafe(cov.GetCharacterInfo2);
            if (!canHasChar && !canGetInfo)
                return missing;

            hasCoverageApi = true;
            if (cov.RequestChars1 != null)
            {
                object ignored;
                try { UnsafeInteropGuard.TryInvoke(cov.RequestChars1, font, new object[] { probeString }, out ignored); } catch { }
            }

            if (canHasChar)
            {
                var arg = new object[1];
                for (int i = 0; i < chars.Count; ++i)
                {
                    arg[0] = chars[i];
                    try
                    {
                        object ok;
                        if (!UnsafeInteropGuard.TryInvoke(cov.HasCharacter, font, arg, out ok) || !(ok is bool) || !(bool)ok)
                            missing.Add(chars[i]);
                    }
                    catch
                    {
                        missing.Add(chars[i]);
                    }
                }
                return missing;
            }

            var outArgs = new object[2];
            for (int i = 0; i < chars.Count; ++i)
            {
                outArgs[0] = chars[i];
                outArgs[1] = null;
                try
                {
                    object ok;
                    if (!UnsafeInteropGuard.TryInvoke(cov.GetCharacterInfo2, font, outArgs, out ok) || !(ok is bool) || !(bool)ok)
                        missing.Add(chars[i]);
                }
                catch
                {
                    missing.Add(chars[i]);
                }
            }
            return missing;
        }

        private static object GetOrCreateUguiFontForCandidate(
            FontFallback.RuntimeEnv env,
            FontCandidate candidate,
            string configuredFont,
            Action<string> log)
        {
            if (env == null || env.UnityFontType == null || candidate == null || String.IsNullOrEmpty(candidate.Path))
                return null;

            object cached;
            if (_uguiFontsByPath.TryGetValue(candidate.Path, out cached))
            {
                if (!FontReflectionOps.IsUnityNull(cached)) return cached;
                _uguiFontsByPath.Remove(candidate.Path);
            }
            if (_uguiFailedPaths.Contains(candidate.Path)) return null;

            var font = FontAssetFactory.CreateUnityFont(env, candidate.Path, candidate.Role, configuredFont, log);
            if (!FontReflectionOps.IsUnityNull(font))
            {
                FontReflectionOps.MarkPersistent(env, font);
                _uguiFontsByPath[candidate.Path] = font;
                _uguiActive = true;
                return font;
            }
            _uguiFailedPaths.Add(candidate.Path);
            return null;
        }

        // ---- UI Toolkit Provider (deferred until live PanelTextSettings or TextCore.Text.FontAsset exist!) ----
        internal static bool TryAttachUiToolkit(
            FontFallback.RuntimeEnv env,
            List<FontCandidate> candidates,
            string configuredFont,
            Action<string> log)
        {
            if (env == null || env.TextCoreFontAssetType == null || env.PanelTextSettingsType == null)
                return false;
            if (candidates == null || candidates.Count == 0)
                return false;

            var panels = FontReflectionOps.FindLiveObjectsOfType(env, env.PanelTextSettingsType);
            var liveTextCoreFonts = FontReflectionOps.FindLiveObjectsOfType(env, env.TextCoreFontAssetType);

            // Pure TMP / UGUI Unity 2021+/6 game with UIElementsModule present but unused:
            // defer allocation completely (zero TextCore.Text.FontAsset created, uiToolkit stays false)!
            if (!_uiToolkitBuilt && panels.Count == 0 && liveTextCoreFonts.Count == 0)
                return false;

            if (!_uiToolkitBuilt)
            {
                _uiToolkitBuilt = true;
                for (int i = 0; i < candidates.Count; ++i)
                {
                    var cand = candidates[i];
                    string tier;
                    FontProbeResult probe;
                    var asset = FontAssetFactory.CreateFallbackAssetForType(env, env.TextCoreFontAssetType, cand, configuredFont, log, out tier, out probe);
                    if (!FontReflectionOps.IsUnityNull(asset))
                    {
                        FontReflectionOps.MarkPersistent(env, asset);
                        _uiToolkitChain.Add(new FontChainNode { Candidate = cand, Asset = asset, Tier = tier, Probe = probe });
                    }
                }
            }

            if (_uiToolkitChain.Count == 0) return false;
            _uiToolkitActive = true;

            for (int i = 0; i < panels.Count; ++i)
            {
                var panel = panels[i];
                if (FontReflectionOps.IsUnityNull(panel)) continue;
                bool addedAny = false;
                for (int j = 0; j < _uiToolkitChain.Count; ++j)
                {
                    bool added;
                    AttachToNamedListMember(panel, "fallbackFontAssets", "m_FallbackFontAssets", _uiToolkitChain[j].Asset, out added);
                    if (added) addedAny = true;
                }
                if (addedAny && MarkPanelAttached(panel))
                    ++_attachedUiToolkitPanels;
            }

            for (int i = 0; i < liveTextCoreFonts.Count; ++i)
            {
                var font = liveTextCoreFonts[i];
                if (FontReflectionOps.IsUnityNull(font) || IsChainAsset(_uiToolkitChain, font)) continue;
                for (int j = 0; j < _uiToolkitChain.Count; ++j)
                {
                    bool added;
                    AttachToNamedListMember(font, "fallbackFontAssetTable", "m_FallbackFontAssetTable", _uiToolkitChain[j].Asset, out added);
                }
            }
            return true;
        }

        // ---- Cached Member Lookup Helpers (O(1) steady-state) ----
        internal static Func<object, object> BuildGetter(Type type, params string[] names)
        {
            for (int i = 0; i < names.Length; ++i)
            {
                var prop = type.GetProperty(names[i], FontReflectionOps.InstanceFlags);
                if (prop != null && prop.GetIndexParameters().Length == 0 && UnsafeInteropGuard.IsSafeProperty(prop, true, false))
                    return target => { object v; return UnsafeInteropGuard.TryGetPropertyValue(prop, target, null, out v) ? v : null; };
                var field = type.GetField(names[i], FontReflectionOps.InstanceFlags);
                if (field != null)
                    return target => field.GetValue(target);
            }
            return null;
        }

        private static TmpTextRefreshMembers GetTmpTextRefreshMembers(Type type)
        {
            lock (_cacheLock)
            {
                TmpTextRefreshMembers cached;
                if (_tmpRefreshCache.TryGetValue(type, out cached)) return cached;
                MethodInfo fmu0 = null, fmu2 = null, dirty = null;
                foreach (var m in type.GetMethods(FontReflectionOps.InstanceFlags))
                {
                    if (m.Name == "ForceMeshUpdate")
                    {
                        var p = m.GetParameters();
                        if (p.Length == 0) fmu0 = m;
                        else if (p.Length == 2 && p[0].ParameterType == typeof(bool) && p[1].ParameterType == typeof(bool)) fmu2 = m;
                    }
                    else if (m.Name == "SetAllDirty" && m.GetParameters().Length == 0)
                    {
                        dirty = m;
                    }
                }
                cached = new TmpTextRefreshMembers
                {
                    GetFont = BuildGetter(type, "font", "m_fontAsset"),
                    ForceMeshUpdate0 = fmu0,
                    ForceMeshUpdate2 = fmu2,
                    SetAllDirty = dirty
                };
                _tmpRefreshCache[type] = cached;
                return cached;
            }
        }

        private static UguiTextMembers GetUguiTextMembers(Type type)
        {
            lock (_cacheLock)
            {
                UguiTextMembers cached;
                if (_uguiTextMemberCache.TryGetValue(type, out cached)) return cached;
                var fontProp = type.GetProperty("font", FontReflectionOps.InstanceFlags);
                var textProp = type.GetProperty("text", FontReflectionOps.InstanceFlags);
                cached = new UguiTextMembers
                {
                    GetFont = fontProp != null ? fontProp.GetGetMethod(true) : type.GetMethod("get_font", FontReflectionOps.InstanceFlags, null, Type.EmptyTypes, null),
                    SetFont = fontProp != null ? fontProp.GetSetMethod(true) : type.GetMethod("set_font", FontReflectionOps.InstanceFlags),
                    GetText = textProp != null ? textProp.GetGetMethod(true) : type.GetMethod("get_text", FontReflectionOps.InstanceFlags, null, Type.EmptyTypes, null)
                };
                _uguiTextMemberCache[type] = cached;
                return cached;
            }
        }

        private static FontCoverageMembers GetFontCoverageMembers(Type fontType)
        {
            lock (_cacheLock)
            {
                FontCoverageMembers cached;
                if (_fontCoverageCache.TryGetValue(fontType, out cached)) return cached;
                MethodInfo req1 = fontType.GetMethod("RequestCharactersInTexture", FontReflectionOps.InstanceFlags, null, new[] { typeof(string) }, null);
                MethodInfo hasChar = fontType.GetMethod("HasCharacter", FontReflectionOps.InstanceFlags, null, new[] { typeof(char) }, null);
                MethodInfo getInfo2 = null;
                foreach (var m in fontType.GetMethods(FontReflectionOps.InstanceFlags))
                {
                    if (m.Name != "GetCharacterInfo" || m.ReturnType != typeof(bool)) continue;
                    var p = m.GetParameters();
                    if (p.Length == 2 && p[0].ParameterType == typeof(char) && p[1].ParameterType.IsByRef)
                    {
                        getInfo2 = m;
                        break;
                    }
                }
                cached = new FontCoverageMembers { RequestChars1 = req1, HasCharacter = hasChar, GetCharacterInfo2 = getInfo2 };
                _fontCoverageCache[fontType] = cached;
                return cached;
            }
        }
    }
}
