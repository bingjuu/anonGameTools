using System;
using System.Collections.Concurrent;
using System.Diagnostics;

namespace UnityTools
{
    // Mono / IL2CPP 双运行时共享主线程 4 ms 帧预算泵：排空主线程请求队列并按需推进变速、冻结与安全去马赛克。
    public static class BridgeFramePump
    {
        public const long DefaultFrameBudgetMs = 4;

        public static int PumpFrame(
            ConcurrentQueue<Action> mainQueue,
            BridgeProtocol protocol,
            GameSpeed speed,
            ValueFreeze freeze,
            Action applySpeed,
            Action tickDemosaic = null,
            long budgetMs = DefaultFrameBudgetMs)
        {
            bool hasQueue = mainQueue != null && !mainQueue.IsEmpty;
            bool hasPending = protocol != null && protocol.HasPendingFrames;
            bool speedActive = speed != null && speed.Active;
            bool freezeActive = freeze != null && freeze.Active;
            bool demosaicActive = tickDemosaic != null && SafeRendererDemosaic.IsActive;
            if (!hasQueue && !hasPending && !speedActive && !freezeActive && !demosaicActive)
                return 0;

            int executed = 0;
            if ((hasQueue || hasPending) && mainQueue != null && budgetMs > 0)
            {
                long startTicks = Stopwatch.GetTimestamp();
                long budgetTicks = (long)((double)budgetMs * Stopwatch.Frequency / 1000.0);
                if (budgetTicks < 1) budgetTicks = 1;
                Action action;
                while ((Stopwatch.GetTimestamp() - startTicks) < budgetTicks && mainQueue.TryDequeue(out action))
                {
                    if (action != null)
                    {
                        action();
                        ++executed;
                    }
                }
            }

            if (speed != null && speed.Active && applySpeed != null)
                applySpeed();
            if (freeze != null && freeze.Active)
                freeze.Tick();
            if (tickDemosaic != null && SafeRendererDemosaic.IsActive)
                tickDemosaic();
            return executed;
        }

        public static void ApplySpeed(GameSpeed speed, Func<float> getTimeScale, Action<float, float> writeTime)
        {
            if (speed == null || getTimeScale == null || writeTime == null) return;
            var frame = speed.Tick(getTimeScale());
            if (frame == null) return;
            writeTime(frame.Value.timeScale, frame.Value.fixedDelta);
        }
    }
}
