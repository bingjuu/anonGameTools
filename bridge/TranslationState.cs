using System;
using System.IO;
using System.Reflection;
using SimpleJSON;

namespace UnityTools
{
    // 当前会话的实时翻译闸门：默认值来自启动环境 UNITYTOOLS_TRANSLATION_DEFAULT，
    // /translation/set 即时切换；XUAT 侧的挡与放见 TranslationSuppressor（patched=false 如实上报不支持）。
    public static class TranslationGate
    {
        private static bool _initialized;
        private static bool _open = true;
        private static long _epoch = 1;

        public static void InitializeFromEnvironment()
        {
            if (_initialized) return;
            _initialized = true;
            var raw = Environment.GetEnvironmentVariable("UNITYTOOLS_TRANSLATION_DEFAULT");
            _open = string.IsNullOrEmpty(raw) || raw == "1" || raw.Equals("true", StringComparison.OrdinalIgnoreCase);
        }

        public static bool IsOpen { get { InitializeFromEnvironment(); return _open; } }
        public static long Epoch { get { InitializeFromEnvironment(); return _epoch; } }

        public static JSONNode State()
        {
            InitializeFromEnvironment();
            var result = new JSONObject();
            result["scope"] = "live";
            result["actual"] = _open ? "on" : "off";
            result["epoch"] = Convert.ToString(_epoch);
            result["patched"] = TranslationSuppressor.EnsurePatched(); // 显示抑制挂钩真值；失败原因见 suppressor
            if (!result["patched"].AsBool && !string.IsNullOrEmpty(TranslationSuppressor.PatchError))
                result["patchError"] = TranslationSuppressor.PatchError;
            return result;
        }

        public static JSONNode Set(bool enabled)
        {
            InitializeFromEnvironment();
            if (_open != enabled) { _open = enabled; ++_epoch; }
            TranslationSuppressor.EnsurePatched(); // 成员只解析一次
            if (enabled)
            {
                TranslationSuppressor.Reopen(); // 每次开启都做：已毒化的会话也恢复
                FontFallback.EnsureAttachedNow(); // 若启动时因翻译关闭而跳过 TMP 字体挂载，开启时立即补挂
            }
            else TranslationSuppressor.DropQueuedJobs();
            return State();
        }
    }

    public static class TranslationState
    {
        public static bool UsesAnonGameToolsEndpoint(string gameDir)
        {
            if (string.IsNullOrEmpty(gameDir)) return false;
            var ini = Path.Combine(Path.Combine(Path.Combine(gameDir, "BepInEx"), "config"), "AutoTranslatorConfig.ini");
            if (!File.Exists(ini)) return false;
            try
            {
                var inService = false;
                string endpoint = null;
                using (var reader = new StreamReader(ini))
                {
                    string raw;
                    while ((raw = reader.ReadLine()) != null)
                    {
                        var line = raw.Trim();
                        if (line.Length == 0 || line[0] == ';' || line[0] == '#') continue;
                        if (line[0] == '[' && line[line.Length - 1] == ']')
                        {
                            var section = line.Substring(1, line.Length - 2).Trim();
                            inService = string.Equals(section, "Service", StringComparison.OrdinalIgnoreCase);
                            continue;
                        }
                        if (!inService) continue;
                        var eq = line.IndexOf('=');
                        if (eq <= 0) continue;
                        if (string.Equals(line.Substring(0, eq).Trim(), "Endpoint", StringComparison.OrdinalIgnoreCase))
                            endpoint = line.Substring(eq + 1).Trim();
                    }
                }
                return string.Equals(endpoint, "anonGameToolsTranslate", StringComparison.OrdinalIgnoreCase);
            }
            catch
            {
                return false;
            }
        }

        public static bool ApplyStandaloneSuppressionIfConfigured(string gameDir, Action<string> infoLog, Action<string> warnLog = null)
        {
            if (!UsesAnonGameToolsEndpoint(gameDir)) return false;
            if (warnLog != null) TranslationSuppressor.Log = warnLog;
            TranslationSuppressor.AllowCachedApply = true;
            TranslationGate.Set(false);
            TranslationSuppressor.EnsurePatched();
            if (infoLog != null)
                infoLog("standalone launch with anonGameToolsTranslate: suppressing offline translation requests");
            return true;
        }

        public static bool HasXuat()
        {
            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
            {
                if (assembly.GetName().Name == "XUnity.AutoTranslator.Plugin.Core") return true;
            }
            return false;
        }

        public static JSONObject Read()
        {
            var result = new JSONObject();
            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
            {
                if (assembly.GetName().Name != "XUnity.AutoTranslator.Plugin.Core") continue;
                if (!TranslationSuppressor.Running) { result["reason"] = "xuat-not-running"; break; } // 请求在主线程处理：此时插件加载已结束
                result["deployed"] = true;
                var inner = TranslationGate.State();
                result["scope"] = "live";
                result["actual"] = inner["actual"].Value;
                result["epoch"] = inner["epoch"].Value;
                result["patched"] = inner["patched"].AsBool;
                result["enabled"] = inner["actual"].Value == "on";
                return result;
            }
            result["deployed"] = false;
            result["state"] = "unknown";
            return result;
        }

        public static JSONObject Set(JSONNode args)
        {
            if (!args["enabled"].IsBoolean)
                return new JSONObject { ["state"] = "not-executed", ["error"] = "enabled-must-be-boolean" };
            var result = Read();
            result["requested"] = args["enabled"].AsBool;
            if (result["deployed"].AsBool)
            {
                var inner = TranslationGate.Set(args["enabled"].AsBool);
                result["actual"] = inner["actual"].Value;
                result["epoch"] = inner["epoch"].Value;
                result["enabled"] = inner["actual"].Value == "on";
                result["state"] = "completed";
                if (!inner["patched"].AsBool)
                    result["warning"] = TranslationSuppressor.ControlReason;
            }
            else
            {
                result["state"] = "not-executed";
                result["error"] = "translator-not-loaded";
            }
            return result;
        }
    }
}
