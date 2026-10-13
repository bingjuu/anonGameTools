using System;

namespace UnityTools
{
    // UUD v1.7 默认 "Mozaic search strings"：名称（材质/着色器/物体/类型）不区分大小写包含任一即疑似马赛克
    public static class MosaicNames
    {
        private static readonly string[] Needles = { "mozaic", "mosaic", "censor", "pixelate" };

        public static bool Matches(string name)
        {
            if (String.IsNullOrEmpty(name)) return false;
            foreach (var needle in Needles)
                if (name.IndexOf(needle, StringComparison.OrdinalIgnoreCase) >= 0) return true;
            return false;
        }
    }
}
