using System;
using System.Collections.Generic;
using BepInEx.Logging;

namespace UnityTools
{
    // Ruling 31：命令调用期间临时挂 BepInEx 日志监听（Unity 日志也经 BepInEx 转发），返回期间捕获的日志行。
    public static class BepInExLogCapture
    {
        private static readonly object ListenersGate = new object();

        private sealed class CaptureListener : ILogListener
        {
            public readonly List<string> Lines = new List<string>();
#if IL2CPP
            public LogLevel LogLevelFilter { get { return LogLevel.All; } }
#endif
            public void LogEvent(object sender, LogEventArgs eventArgs)
            {
                if (eventArgs == null) return;
                var line = Convert.ToString(eventArgs.Data);
                lock (Lines) Lines.Add(line);
            }

            public void Dispose() { }
        }

        public static string[] CaptureOutput(Action run)
        {
            if (run == null) return new string[0];
            var listener = new CaptureListener();
            var listeners = BepInEx.Logging.Logger.Listeners;
            if (listeners != null)
            {
                lock (ListenersGate)
                {
                    listeners.Add(listener);
                }
            }
            try
            {
                run();
            }
            finally
            {
                if (listeners != null)
                {
                    lock (ListenersGate)
                    {
                        listeners.Remove(listener);
                    }
                }
            }
            lock (listener.Lines)
            {
                return listener.Lines.ToArray();
            }
        }
    }
}
