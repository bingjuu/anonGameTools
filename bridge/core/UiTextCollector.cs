using System;
using System.Collections.Generic;
using System.Reflection;

namespace UnityTools
{
    // Mono / IL2CPP 共享 UI 文本采集骨架（仅依赖公共 BCL 与 UiTextEntry，零 UnityEngine / Il2CppInterop 编译期引用）。
    public static class UiTextCollector
    {
        public const int MaxUiTexts = 500;

        public delegate bool UiComponentMetadataReader(
            object rawItem,
            out object component,
            out string objectName,
            out string parentName,
            out object parentKey);

        private static readonly object TypeGate = new object();
        private static volatile bool _uiTextTypesResolved;
        private static Type _tmpTextType;
        private static Type _uiTextType;
        private static PropertyInfo _tmpTextProp;
        private static PropertyInfo _uiTextProp;

        public static Type TmpTextType { get { EnsureUiTextTypes(); return _tmpTextType; } }
        public static Type UiTextType { get { EnsureUiTextTypes(); return _uiTextType; } }
        public static PropertyInfo TmpTextProperty { get { EnsureUiTextTypes(); return _tmpTextProp; } }
        public static PropertyInfo UiTextProperty { get { EnsureUiTextTypes(); return _uiTextProp; } }

        public static void EnsureUiTextTypes()
        {
            if (_uiTextTypesResolved) return;
            lock (TypeGate)
            {
                if (_uiTextTypesResolved) return;
                Type tmpType = null;
                Type uiType = null;
                try { tmpType = Type.GetType("TMPro.TMP_Text, Unity.TextMeshPro"); } catch { }
                try { uiType = Type.GetType("UnityEngine.UI.Text, UnityEngine.UI"); } catch { }
                if (tmpType == null || uiType == null)
                {
                    foreach (var asm in AppDomain.CurrentDomain.GetAssemblies())
                    {
                        if (tmpType != null && uiType != null) break;
                        try
                        {
                            if (tmpType == null) tmpType = asm.GetType("TMPro.TMP_Text", false);
                            if (uiType == null) uiType = asm.GetType("UnityEngine.UI.Text", false);
                        }
                        catch { }
                    }
                }
                PropertyInfo tmpProp = null;
                PropertyInfo uiProp = null;
                if (tmpType != null)
                {
                    try { tmpProp = tmpType.GetProperty("text", BindingFlags.Instance | BindingFlags.Public); } catch { }
                }
                if (uiType != null)
                {
                    try { uiProp = uiType.GetProperty("text", BindingFlags.Instance | BindingFlags.Public); } catch { }
                }
                _tmpTextType = tmpType;
                _uiTextType = uiType;
                _tmpTextProp = tmpProp;
                _uiTextProp = uiProp;
                _uiTextTypesResolved = true;
            }
        }

        public static List<UiTextEntry> CollectUiTexts(
            Func<Type, IEnumerable<object>> finder,
            UiComponentMetadataReader metadataReader,
            Func<object, Type, string, PropertyInfo, string> textReader,
            int maxCount = MaxUiTexts)
        {
            EnsureUiTextTypes();
            var list = new List<UiTextEntry>();
            CollectForType(_tmpTextType, "m_text", _tmpTextProp, finder, metadataReader, textReader, list, maxCount);
            CollectForType(_uiTextType, "m_Text", _uiTextProp, finder, metadataReader, textReader, list, maxCount);
            return list;
        }

        public static void CollectForType(
            Type textType,
            string nativeFieldName,
            PropertyInfo textProp,
            Func<Type, IEnumerable<object>> finder,
            UiComponentMetadataReader metadataReader,
            Func<object, Type, string, PropertyInfo, string> textReader,
            List<UiTextEntry> list,
            int maxCount)
        {
            if (textType == null || finder == null || metadataReader == null || textReader == null || list == null || list.Count >= maxCount)
                return;
            try
            {
                var items = finder(textType);
                if (items == null) return;
                foreach (var rawItem in items)
                {
                    if (list.Count >= maxCount) break;
                    try
                    {
                        object comp;
                        string objectName;
                        string parentName;
                        object parentKey;
                        if (!metadataReader(rawItem, out comp, out objectName, out parentName, out parentKey))
                            continue;
                        string text = textReader(comp, textType, nativeFieldName, textProp);
                        if (String.IsNullOrWhiteSpace(text)) continue;
                        list.Add(new UiTextEntry
                        {
                            Component = comp,
                            ObjectName = objectName ?? "",
                            ParentName = parentName ?? "",
                            ParentKey = parentKey,
                            Text = text
                        });
                    }
                    catch { }
                }
            }
            catch { }
        }
    }
}
