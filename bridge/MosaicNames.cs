using System;

namespace UnityTools
{
    // 马赛克多信号名称/属性/关键字/开关匹配器（Mono / IL2CPP 共用）。
    // Matches() 保持 UUD v1.7 高置信度兼容（score >= 3），MatchScore() 返回 0..3 分层置信度供 MosaicInspector 排序。
    public static class MosaicNames
    {
        // 词表由 tools/gen_vocab.py 从 resources/vocab/game_vocab.json 生成到 bridge/generated/MosaicVocab.g.cs
        public static readonly string[] CommonShaderProperties = MosaicVocab.CommonShaderProperties;

        public static bool IsExcludedEngineName(string name)
        {
            if (String.IsNullOrEmpty(name)) return false;
            var exclusions = MosaicVocab.EnginePostProcessExclusions;
            for (int i = 0; i < exclusions.Length; ++i)
                if (name.IndexOf(exclusions[i], StringComparison.OrdinalIgnoreCase) >= 0) return true;
            return false;
        }

        public static bool Matches(string name)
        {
            return MatchScore(name) >= 3;
        }

        public static int MatchScore(string name)
        {
            if (String.IsNullOrEmpty(name)) return 0;
            var strong = MosaicVocab.StrongNeedles;
            for (int i = 0; i < strong.Length; ++i)
                if (name.IndexOf(strong[i], StringComparison.OrdinalIgnoreCase) >= 0) return 3;
            if (IsExcludedEngineName(name)) return 0;
            var medium = MosaicVocab.MediumNeedles;
            for (int i = 0; i < medium.Length; ++i)
                if (name.IndexOf(medium[i], StringComparison.OrdinalIgnoreCase) >= 0) return 2;
            var weak = MosaicVocab.WeakNeedles;
            for (int i = 0; i < weak.Length; ++i)
                if (name.IndexOf(weak[i], StringComparison.OrdinalIgnoreCase) >= 0) return 1;
            return 0;
        }

        public static bool MatchesShaderProperty(string propName)
        {
            if (String.IsNullOrEmpty(propName)) return false;
            var propExcl = MosaicVocab.ShaderPropExclusions;
            for (int i = 0; i < propExcl.Length; ++i)
                if (propName.IndexOf(propExcl[i], StringComparison.OrdinalIgnoreCase) >= 0) return false;
            if (MatchScore(propName) >= 2) return true;
            var propSec = MosaicVocab.ShaderPropSecondary;
            for (int i = 0; i < propSec.Length; ++i)
                if (propName.IndexOf(propSec[i], StringComparison.OrdinalIgnoreCase) >= 0) return true;
            return false;
        }

        public static bool MatchesShaderKeyword(string keyword)
        {
            if (String.IsNullOrEmpty(keyword)) return false;
            if (keyword.IndexOf("pixelsnap", StringComparison.OrdinalIgnoreCase) >= 0) return false;
            return MatchScore(keyword) >= 2;
        }

        public static bool MatchesSwitchMember(string memberName)
        {
            if (String.IsNullOrEmpty(memberName)) return false;
            return MatchScore(memberName) >= 2;
        }
    }
}
