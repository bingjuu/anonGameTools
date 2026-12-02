using System;

namespace UnityTools
{
    // 马赛克多信号名称/属性/关键字/开关匹配器（Mono / IL2CPP 共用）。
    // Matches() 保持 UUD v1.7 高置信度兼容（score >= 3），MatchScore() 返回 0..3 分层置信度供 MosaicInspector 排序。
    public static class MosaicNames
    {
        // Tier 3（高置信度，明确马赛克标识）
        private static readonly string[] StrongNeedles =
        {
            "mozaic", "mosaic", "censor", "pixelate", "pixelize",
            "mozic", "mazic", "mozaiku", "mosaik", "modaic",
            "モザイク", "馬賽克", "马赛克"
        };

        // Tier 2（中置信度，常见缩写/特定框架补丁着色器/遮挡条）
        private static readonly string[] MediumNeedles =
        {
            "moza", "mosa", "mzk", "lidpatched", "blackbar", "bar_black",
            "pixelblock", "blocksize", "_mos", "mos_"
        };

        // Tier 1（弱启发信号，需配合其他信号或 includeAll 才展示）
        private static readonly string[] WeakNeedles =
        {
            "pixel", "blur", "dither", "bokeh", "privacy", "conceal", "keshigomu"
        };

        // 常见马赛克 Shader 数值属性（无 GetPropertyCount 的旧版/裁剪 Unity 回退探测用）
        public static readonly string[] CommonShaderProperties =
        {
            "_Mosaic", "_MosaicSize", "_MosaicScale", "_MosaicStrength", "_MosaicAmount",
            "_MosaicPower", "_MosaicEnable", "_EnableMosaic", "_UseMosaic", "_MosaicLevel",
            "_Mozaic", "_MozaicSize", "_MozaicScale", "_MozaicValue", "_MozaicLevel",
            "_Censor", "_CensorSize", "_CensorAmount", "_CensorStrength",
            "_Pixelate", "_Pixelation", "_PixelSize", "_PixelScale", "_PixelCount",
            "_BlockSize", "_CellSize", "_GridSize", "_BlurSize", "_BlurStrength", "_BlurAmount"
        };

        private static readonly string[] ShaderPropSecondary =
        {
            "blocksize", "cellsize", "gridsize",
            "pixelsize", "pixelcount", "pixelscale", "pixelwidth", "pixelheight", "pixeldensity", "pixelresolution",
            "blursize", "blurstrength", "bluramount", "blurradius", "blurpower"
        };

        private static readonly string[] ShaderPropExclusions =
        {
            "pixelsnap", "screenparams", "texelsize"
        };

        // 标准引擎后处理 / 内置 URP / 常规模糊着色器排除表，避免将抗锯齿或 UI 模糊误报为马赛克
        private static readonly string[] EnginePostProcessExclusions =
        {
            "SubpixelMorphologicalAntialiasing",
            "SeparableBlur",
            "GaussianBlur",
            "Hidden/Universal Render Pipeline/",
            "Universal Render Pipeline/"
        };

        public static bool IsExcludedEngineName(string name)
        {
            if (String.IsNullOrEmpty(name)) return false;
            for (int i = 0; i < EnginePostProcessExclusions.Length; ++i)
                if (name.IndexOf(EnginePostProcessExclusions[i], StringComparison.OrdinalIgnoreCase) >= 0) return true;
            return false;
        }

        public static bool Matches(string name)
        {
            return MatchScore(name) >= 3;
        }

        public static int MatchScore(string name)
        {
            if (String.IsNullOrEmpty(name)) return 0;
            for (int i = 0; i < StrongNeedles.Length; ++i)
                if (name.IndexOf(StrongNeedles[i], StringComparison.OrdinalIgnoreCase) >= 0) return 3;
            if (IsExcludedEngineName(name)) return 0;
            for (int i = 0; i < MediumNeedles.Length; ++i)
                if (name.IndexOf(MediumNeedles[i], StringComparison.OrdinalIgnoreCase) >= 0) return 2;
            for (int i = 0; i < WeakNeedles.Length; ++i)
                if (name.IndexOf(WeakNeedles[i], StringComparison.OrdinalIgnoreCase) >= 0) return 1;
            return 0;
        }

        public static bool MatchesShaderProperty(string propName)
        {
            if (String.IsNullOrEmpty(propName)) return false;
            for (int i = 0; i < ShaderPropExclusions.Length; ++i)
                if (propName.IndexOf(ShaderPropExclusions[i], StringComparison.OrdinalIgnoreCase) >= 0) return false;
            if (MatchScore(propName) >= 2) return true;
            for (int i = 0; i < ShaderPropSecondary.Length; ++i)
                if (propName.IndexOf(ShaderPropSecondary[i], StringComparison.OrdinalIgnoreCase) >= 0) return true;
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
