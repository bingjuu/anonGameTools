using SimpleJSON;

namespace UnityTools
{
    // 游戏变速纯状态机（两个运行时共用，不碰 Unity 类型）：每帧 Tick 传入当前 timeScale，返回本帧要写回的值。
    // 游戏自己改了 timeScale（暂停、慢动作）就把它当作新的基准，写回 基准×倍率；回到 1× 时还原一次后停止接管。
    public sealed class GameSpeed
    {
        // 不用 ValueTuple：老 Unity Mono 的 mscorlib 没有该类型
        public struct Frame { public float timeScale; public float fixedDelta; }

        private float lastWritten;
        private float originalFixed;
        private bool restorePending;
        public float Multiplier { get; private set; } = 1f;
        public float GameBase { get; private set; } = 1f;
        public bool Active => Multiplier != 1f || restorePending;

        public void Set(float multiplier, float currentTimeScale, float currentFixed)
        {
            var wasActive = Active;
            if (!wasActive)
            {
                GameBase = currentTimeScale;
                lastWritten = currentTimeScale;
                originalFixed = currentFixed;
            }
            Multiplier = multiplier;
            restorePending = wasActive && multiplier == 1f;
        }

        public Frame? Tick(float currentTimeScale)
        {
            if (!Active) return null;
            if (currentTimeScale != lastWritten) GameBase = currentTimeScale;
            restorePending = false;
            lastWritten = GameBase * Multiplier;
            return new Frame { timeScale = lastWritten, fixedDelta = originalFixed * (Multiplier < 1f ? Multiplier : 1f) };
        }

        public JSONNode ToJson(float currentTimeScale)
        {
            var result = new JSONObject();
            result["multiplier"] = Multiplier;
            result["gameBase"] = Active ? GameBase : currentTimeScale;
            result["timeScale"] = currentTimeScale;
            return result;
        }
    }
}
