// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/SettingsSchemaInternal.h"
#include "app_ui/MainWindow.h"
#include "llm/LlmApi.h"

#include <QHash>
#include <limits>

namespace {

using agt::uikit::SettingControlType;
using agt::uikit::SettingOption;
using agt::uikit::SettingSpec;

struct LangEntry {
    const char *value;
    const char *zh;
    const char *en;
    const char *xuatCode;
};

constexpr LangEntry kSourceLanguages[] = {
    {"auto", "自动识别", "Detect", "auto"},
    {"日语", "日语", "Japanese", "ja"},
    {"英语", "英语", "English", "en"},
    {"中文", "中文", "Chinese", "zh"},
    {"韩语", "韩语", "Korean", "ko"},
    {"俄语", "俄语", "Russian", "ru"},
};

constexpr LangEntry kTargetLanguages[] = {
    {"简体中文", "简体中文", "Simplified Chinese", "zh-CN"},
    {"繁體中文", "繁體中文", "Traditional Chinese", "zh-TW"},
    {"English", "English", "English", "en"},
    {"日语", "日语", "Japanese", "ja"},
    {"韩语", "韩语", "Korean", "ko"},
    {"俄语", "俄语", "Russian", "ru"},
};

QVector<SettingOption> toOptions(const LangEntry *entries, size_t count)
{
    QVector<SettingOption> out;
    out.reserve(int(count));
    for (size_t i = 0; i < count; ++i) {
        out.append({entries[i].value, entries[i].zh, entries[i].en});
    }
    return out;
}

QVector<SettingOption> apiFormatOptions()
{
    return {
        {"chat", "Chat Completions", "Chat Completions"},
        {"responses", "Responses", "Responses"},
        {"anthropic", "Anthropic Messages", "Anthropic Messages"},
        {"gemini", "Gemini", "Gemini"},
    };
}

QVector<SettingOption> fontOptions()
{
    return {
        {"Maple Mono NF CN", "Maple Mono NF CN（内置）", "Maple Mono NF CN (built-in)"},
        {"Microsoft YaHei", "Microsoft YaHei", "Microsoft YaHei"},
        {"SimHei", "SimHei", "SimHei"},
        {"Noto Sans SC", "Noto Sans SC", "Noto Sans SC"},
        {"DengXian", "DengXian", "DengXian"},
    };
}

QVector<SettingOption> translationSourceOptions()
{
    return {
        {"api", "外部接口", "External API"},
        {"local", "本地模型", "Local model"},
    };
}

QVector<SettingOption> reasoningEffortOptions()
{
    return {
        {"default", "默认（不指定）", "Default (omit)"},
        {"none", "关闭 (none)", "Off (none)"},
        {"minimal", "极简 (minimal)", "Minimal"},
        {"low", "低 (low)", "Low"},
        {"medium", "中 (medium)", "Medium"},
        {"high", "高 (high)", "High"},
        {"xhigh", "极高 (xhigh)", "Extra High (xhigh)"},
        {"max", "最大 (max)", "Max"},
    };
}

QVector<SettingOption> proxyTypeOptions()
{
    return {
        {"http", "HTTP", "HTTP"},
        {"socks5", "SOCKS5", "SOCKS5"},
    };
}

QVector<SettingSpec> buildSpecs()
{
    QVector<SettingSpec> specs;
    specs.reserve(38);

    // ---- Translation: Model Endpoint ----
    specs.append(SettingSpec{
        "Settings/translation_enabled", "translation", "api",
        SettingControlType::Switch, "translationEnabled",
        "默认启动翻译", "Enable translation by default",
        "启动游戏时默认开启实时翻译；关闭时仍保留插件但默认走直通。",
        "Enable live translation by default when launching a game; off keeps plugins installed in passthrough mode.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.translation_enabled; },
        [](AppConfig &c, const QVariant &v) { c.translation_enabled = v.toBool(); },
    });

    specs.append(SettingSpec{
        "Hijack/from_lang", "translation", "api",
        SettingControlType::ComboBox, "srcLangCombo",
        "游戏语言", "From",
        "游戏原文语言；自动识别由模型自行判断。",
        "Original language of the game; Detect lets the model infer it.",
        "", "", "", "", "", toOptions(kSourceLanguages, std::size(kSourceLanguages)), 0, 0, 1, 0,
        [](const AppConfig &c) { return c.hijack_from_lang; },
        [](AppConfig &c, const QVariant &v) { c.hijack_from_lang = v.toString(); },
    });

    specs.append(SettingSpec{
        "Hijack/to_lang", "translation", "api",
        SettingControlType::ComboBox, "dstLangCombo",
        "翻译为", "to",
        "目标译文语言，同步写入游戏配置与翻译提示词。",
        "Target translation language, written to the game config and translation prompt.",
        "", "", "", "", "", toOptions(kTargetLanguages, std::size(kTargetLanguages)), 0, 0, 1, 0,
        [](const AppConfig &c) { return c.hijack_to_lang; },
        [](AppConfig &c, const QVariant &v) { c.hijack_to_lang = v.toString(); },
    });

    specs.append(SettingSpec{
        "Settings/translation_source", "translation", "api",
        SettingControlType::ComboBox, "translationSourceCombo",
        "接口来源", "Endpoint source",
        "选择使用外部大模型接口，或使用本地翻译模型。切换时保留外部接口地址与密钥。",
        "Choose between an external LLM API or a local translation model. Switching preserves your external URL and API key.",
        "", "", "", "", "", translationSourceOptions(), 0, 0, 1, 0,
        [](const AppConfig &c) { return c.translation_source.trimmed().toLower(); },
        [](AppConfig &c, const QVariant &v) { c.translation_source = v.toString(); },
    });

    specs.append(SettingSpec{
        "Settings/api_address", "translation", "api",
        SettingControlType::EditableComboBox, "apiAddressCombo",
        "接口地址", "Endpoint URL",
        "填写接口地址，或从列表里选一个常用服务商。\n地址没写版本号时，按接口格式补上 /v1（Gemini 补 /v1beta）。",
        "Type an endpoint URL or pick a known provider.\nIf the URL has no version segment, /v1 is appended for the chosen format (/v1beta for Gemini).",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        nullptr, nullptr,
    });

    specs.append(SettingSpec{
        "Settings/api_format", "translation", "api",
        SettingControlType::ComboBox, "apiFormat",
        "接口格式", "API format",
        "选择翻译接口协议（Chat Completions / Responses / Anthropic Messages / Gemini）。",
        "Choose the LLM API protocol (Chat Completions / Responses / Anthropic Messages / Gemini).",
        "", "", "", "", "", apiFormatOptions(), 0, 0, 1, 0,
        [](const AppConfig &c) { return llm::formatKey(llm::formatFromKey(c.api_format)); },
        [](AppConfig &c, const QVariant &v) { c.api_format = v.toString(); },
    });

    specs.append(SettingSpec{
        "Settings/api_key", "translation", "api",
        SettingControlType::LineEdit, "apiKeyEdit",
        "密钥", "API key",
        "外部翻译接口密钥；多把密钥可用英文逗号分隔自动轮换。",
        "API key for the external translation endpoint; separate multiple keys with commas to rotate.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.api_key; },
        [](AppConfig &c, const QVariant &v) { c.api_key = v.toString(); },
    });

    specs.append(SettingSpec{
        "Settings/model_name", "translation", "api",
        SettingControlType::EditableComboBox, "modelCombo",
        "模型", "Model",
        "输入模型名称，或点击「拉取列表」从当前接口获取可用模型。",
        "Type a model ID or click List models to fetch available models from the endpoint.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.model_name; },
        [](AppConfig &c, const QVariant &v) { c.model_name = v.toString(); },
    });

    // ---- Translation: Request Parameters ----
    specs.append(SettingSpec{
        "Settings/port", "translation", "params",
        SettingControlType::SpinBox, "portEdit",
        "本地端口", "Local port",
        "本工具的翻译服务在本机监听的端口。\n启动游戏时写进游戏 AutoTranslatorConfig.ini 的 [Custom] Url，下次启动服务和游戏后生效。",
        "The local port this tool's translation service listens on.\nIt is written into the game's AutoTranslatorConfig.ini [Custom] Url at launch and applies from the next service start and game launch.",
        "", "", "", "", "", {}, 1, 65535, 1, 0,
        [](const AppConfig &c) { return c.port; },
        [](AppConfig &c, const QVariant &v) { c.port = v.toInt(); },
    });

    specs.append(SettingSpec{
        "Settings/temperature", "translation", "params",
        SettingControlType::DoubleSpinBox, "tempSpin",
        "采样温度", "Temperature",
        "数值越低译文越稳定，越高越多变。\n0–0.3 稳妥 · 0.7–1.0 常规 · 1 以上发散",
        "Lower values give steadier output, higher ones more varied.\n0–0.3 steady · 0.7–1.0 typical · above 1 loose",
        "", "", "", "", "", {}, 0.0, 2.0, 0.1, 2,
        [](const AppConfig &c) { return c.temperature; },
        [](AppConfig &c, const QVariant &v) { c.temperature = v.toDouble(); },
    });

    specs.append(SettingSpec{
        "Settings/context_num", "translation", "params",
        SettingControlType::SpinBox, "contextSpin",
        "历史轮数", "History turns",
        "每次请求附带多少轮之前的翻译作为参考。\n轮数越多越连贯，也越费 token。",
        "How many earlier exchanges each request carries as reference.\nMore turns read more consistently but cost more tokens.",
        "", "", "", "", "", {}, 0, 100, 1, 0,
        [](const AppConfig &c) { return c.context_num; },
        [](AppConfig &c, const QVariant &v) { c.context_num = v.toInt(); },
    });

    specs.append(SettingSpec{
        "Settings/max_retries", "translation", "params",
        SettingControlType::SpinBox, "retrySpin",
        "重试次数", "Retries",
        "单次翻译请求遇到瞬时错误或限流时的最大重试次数。",
        "Maximum retry attempts when a translation request hits transient errors or rate limits.",
        "", "", "", "", "", {}, 1, 10, 1, 0,
        [](const AppConfig &c) { return c.max_retries; },
        [](AppConfig &c, const QVariant &v) { c.max_retries = v.toInt(); },
    });

    specs.append(SettingSpec{
        "Settings/max_concurrency", "translation", "params",
        SettingControlType::SpinBox, "concSpin",
        "并发数", "Concurrency",
        "XUAT 同时发出的翻译请求数（写进游戏 ini 的 MaxConcurrentTranslations）。本机模型 4–8 即可；云端接口可以更高，太高可能被限流。",
        "How many translation requests XUAT keeps in flight (MaxConcurrentTranslations in the game ini). 4–8 suits a local model; cloud APIs can go higher, but too high may hit rate limits.",
        "", "", "", "", "", {}, 1, double(std::numeric_limits<int>::max()), 1, 0,
        [](const AppConfig &c) { return c.max_concurrency; },
        [](AppConfig &c, const QVariant &v) { c.max_concurrency = v.toInt(); },
    });

    specs.append(SettingSpec{
        "Settings/max_batch_lines", "translation", "params",
        SettingControlType::SpinBox, "batchSpin",
        "每批行数", "Lines per batch",
        "每个翻译请求打包的文本行数（写进游戏 ini 的 MaxTranslationsPerRequest）。10 与 Sakura 推荐的批量一致；行数太多可能被截断。",
        "Lines packed into each translation request (MaxTranslationsPerRequest in the game ini). 10 matches Sakura's recommended batch; too many lines may get truncated.",
        "", "", "", "", "", {}, 1, double(std::numeric_limits<int>::max()), 1, 0,
        [](const AppConfig &c) { return c.max_batch_lines; },
        [](AppConfig &c, const QVariant &v) { c.max_batch_lines = v.toInt(); },
    });

    specs.append(SettingSpec{
        "Settings/timeout_ms", "translation", "params",
        SettingControlType::SpinBox, "timeoutSpin",
        "超时（秒）", "Timeout (s)",
        "单次翻译请求的超时时间（秒）。",
        "Timeout in seconds for a single translation request.",
        "", "", "", "", "", {}, 5, 300, 1, 0,
        [](const AppConfig &c) { return c.timeout_ms / 1000; },
        [](AppConfig &c, const QVariant &v) { c.timeout_ms = v.toInt() * 1000; },
    });

    specs.append(SettingSpec{
        "Settings/stream", "translation", "params",
        SettingControlType::Switch, "streamEnabled",
        "流式传输", "Streaming",
        "模型回复边生成边接收（SSE）；关闭则等完整回复。对翻译、AnonAgent 与测试按钮生效。",
        "Receive model replies as they are generated (SSE); off waits for the full reply. Applies to translation, AnonAgent and the Test buttons.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.stream_enabled; },
        [](AppConfig &c, const QVariant &v) { c.stream_enabled = v.toBool(); },
    });

    // ---- Translation: Prompt ----
    specs.append(SettingSpec{
        "Settings/system_prompt", "translation", "prompt",
        SettingControlType::TextEdit, "systemPromptEdit",
        "系统提示词", "System instructions",
        "每次翻译请求发送给模型的系统指令，控制语气、格式和术语风格。",
        "System prompt sent with every translation request to control tone, formatting, and style.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        nullptr, nullptr,
    });

    specs.append(SettingSpec{
        "Settings/lock_system_prompt", "translation", "prompt",
        SettingControlType::Switch, "lockSystemPrompt",
        "导入配置时保留提示词", "Keep this prompt when importing a config",
        "开启后，导入其他配置文件时保留这里的系统提示词。",
        "When on, importing another config file keeps the system prompt here.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        nullptr, nullptr,
    });

    // ---- Translation: Glossary & Dictionary ----
    specs.append(SettingSpec{
        "Settings/enable_glossary", "translation", "glossary",
        SettingControlType::Switch, "enableGlossary",
        "写入提示词", "Add to prompt",
        "只影响提示词：翻译时，把外部术语表和内置术语表里命中当前句子的词条写进提示词。\n关掉后两者都不再写入；游戏内的词典替换由下面的词典开关单独管理。",
        "Prompt only: while translating, entries from the external glossary and the built-in glossary that match the line are added to the prompt.\nTurn off to add neither; in-game dictionary replacement has its own switch below.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.enable_glossary; },
        [](AppConfig &c, const QVariant &v) { c.enable_glossary = v.toBool(); },
    });

    specs.append(SettingSpec{
        "Settings/glossary_path", "translation", "glossary",
        SettingControlType::Custom, "glossaryCombo",
        "导入的术语表", "Imported glossary",
        "只影响提示词：翻译时，把外部术语表和内置术语表里命中当前句子的词条写进提示词。\n关掉后两者都不再写入；游戏内的词典替换由下面的词典开关单独管理。",
        "Prompt only: while translating, entries from the external glossary and the built-in glossary that match the line are added to the prompt.\nTurn off to add neither; in-game dictionary replacement has its own switch below.",
        "未选择文件", "No file chosen", "", "", "", {}, 0, 0, 1, 0,
        nullptr, nullptr,
    });

    specs.append(SettingSpec{
        "Settings/glossary_prompt_seed", "translation", "glossary",
        SettingControlType::ComboBox, "glossaryPromptCombo",
        "内置术语表", "Built-in glossary",
        "按游戏类型预置的内置术语（只读）：命中当前句子的词条写进提示词，引导用词。可与导入的术语表叠加，同名词以导入的为准。",
        "Built-in prompt terms preset per game genre (read-only): entries matching the line are added to the prompt to steer word choice. Stacks with the imported glossary; the imported one wins on duplicates.",
        "", "", "", "", "", agt::appui::settings_schema::seedListOptions(), 0, 0, 1, 0,
        [](const AppConfig &c) { return c.glossary_prompt_seed; },
        [](AppConfig &c, const QVariant &v) { c.glossary_prompt_seed = v.toString(); },
    });

    specs.append(SettingSpec{
        "Settings/enable_dictionary", "translation", "glossary",
        SettingControlType::Switch, "enableDictionary",
        "启动时写入游戏", "Apply at launch",
        "游戏内直接替换：启动游戏时，把导入的词典文件和内置词典编译进游戏的 _Substitutions.txt，下次启动游戏生效。\n关闭：以上都不写入，你手写的条目保留。",
        "Replaced inside the game: at launch, the imported dictionary file and the built-in dictionary are compiled into the game's _Substitutions.txt; takes effect from the next launch.\nOff: none of them is written; your own hand-written lines are kept.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.enable_dictionary; },
        [](AppConfig &c, const QVariant &v) { c.enable_dictionary = v.toBool(); },
    });

    specs.append(SettingSpec{
        "Settings/dictionary_path", "translation", "glossary",
        SettingControlType::Custom, "dictionaryCombo",
        "游戏内词典", "In-game dictionary",
        "游戏内直接替换：启动游戏时，把导入的词典文件和内置词典编译进游戏的 _Substitutions.txt，下次启动游戏生效。\n关闭：以上都不写入，你手写的条目保留。",
        "Replaced inside the game: at launch, the imported dictionary file and the built-in dictionary are compiled into the game's _Substitutions.txt; takes effect from the next launch.\nOff: none of them is written; your own hand-written lines are kept.",
        "未选择文件", "No file chosen", "", "", "", {}, 0, 0, 1, 0,
        nullptr, nullptr,
    });

    specs.append(SettingSpec{
        "Settings/glossary_seed", "translation", "glossary",
        SettingControlType::ComboBox, "glossarySeedCombo",
        "内置词典", "Built-in dictionary",
        "启动游戏时编译进游戏词典的内置词库：人名、称谓、场景词按游戏类型预置，在游戏里直接替换。",
        "Built-in word list compiled into the game's dictionary at launch: names, forms of address and scene words preset per genre, replaced directly in game.",
        "", "", "", "", "", agt::appui::settings_schema::seedListOptions(), 0, 0, 1, 0,
        [](const AppConfig &c) { return c.glossary_seed; },
        [](AppConfig &c, const QVariant &v) { c.glossary_seed = v.toString(); },
    });

    // ---- Translation: Font ----
    specs.append(SettingSpec{
        "Settings/font_name", "translation", "font",
        SettingControlType::ComboBox, "fontNameCombo",
        "游戏字体", "Game font",
        "启动时通过 UNITYTOOLS_FONT_NAME 传给 UnityToolsBridge 运行时多引擎字体引擎，自动按链注入 TMP、UGUI 与 UI Toolkit（不再写入易触发 IL2CPP 崩溃的 XUAT OverrideFont / FallbackFontTextMeshPro）。建议「管理员安装」内置 Maple 字体以优先命中纯 ASCII 路径；未安装时也会自动回退到游戏内副本与微软雅黑等系统多语字体链。",
        "Passed at launch via UNITYTOOLS_FONT_NAME to UnityToolsBridge's runtime multi-engine font injector for TMP, UGUI, and UI Toolkit (no longer writes XUAT OverrideFont / FallbackFontTextMeshPro that crash stripped IL2CPP games). Installing the built-in Maple font as admin enables pure-ASCII fast-path loading; otherwise it automatically falls back to the bundled copy and system CJK/symbol chain.",
        "", "", "", "", "", fontOptions(), 0, 0, 1, 0,
        [](const AppConfig &c) { return c.font_name; },
        [](AppConfig &c, const QVariant &v) { c.font_name = v.toString(); },
    });

    // ---- AnonAgent: Model Endpoint & Request Parameters (ALL 10 settings with full ZH/EN labels & tooltips) ----
    specs.append(SettingSpec{
        "Agent/api_address", "agent", "agentApi",
        SettingControlType::LineEdit, "agentApiAddress",
        "接口地址", "Endpoint URL",
        "AnonAgent 专用的模型接口地址（与翻译接口相互独立）；未写版本段时按接口格式自动补全。",
        "Dedicated endpoint URL for AnonAgent (independent of the translation endpoint); missing version segments are completed per API format.",
        "https://api.example.com/provider", "https://api.example.com/provider", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.agent_api_address; },
        [](AppConfig &c, const QVariant &v) { c.agent_api_address = v.toString().trimmed(); },
    });

    specs.append(SettingSpec{
        "Agent/api_format", "agent", "agentApi",
        SettingControlType::ComboBox, "agentApiFormat",
        "接口格式", "API format",
        "AnonAgent 请求所使用的模型协议格式（Chat Completions / Responses / Anthropic Messages / Gemini）。",
        "Protocol format used by AnonAgent (Chat Completions / Responses / Anthropic Messages / Gemini).",
        "", "", "", "", "", apiFormatOptions(), 0, 0, 1, 0,
        [](const AppConfig &c) { return llm::formatKey(llm::formatFromKey(c.agent_api_format)); },
        [](AppConfig &c, const QVariant &v) { c.agent_api_format = v.toString(); },
    });

    specs.append(SettingSpec{
        "Agent/api_key", "agent", "agentApi",
        SettingControlType::PasswordEdit, "agentApiKey",
        "密钥", "API key",
        "AnonAgent 接口访问密钥（以密文显示，日志自动脱敏；免鉴权本地服务可留空）。",
        "API key for AnonAgent (masked and automatically redacted from logs; leave empty for keyless local endpoints).",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.agent_api_key; },
        [](AppConfig &c, const QVariant &v) { c.agent_api_key = v.toString(); },
    });

    specs.append(SettingSpec{
        "Agent/model", "agent", "agentApi",
        SettingControlType::EditableComboBox, "agentModel",
        "模型", "Model",
        "AnonAgent 使用的模型名称；可直接手填，或点击「拉取列表」从接口获取。",
        "Model ID used by AnonAgent; type directly or click List models to fetch from the endpoint.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.agent_model; },
        [](AppConfig &c, const QVariant &v) { c.agent_model = v.toString().trimmed(); },
    });

    specs.append(SettingSpec{
        "Agent/context_window", "agent", "agentParams",
        SettingControlType::Custom, "agentContextWindow",
        "上下文窗口", "Context window",
        "模型的上下文窗口容量（token）；对话估算达到 80% 时自动触发上下文压缩。",
        "Model context window size in tokens; automatic context compaction triggers near 80% utilization.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        nullptr, nullptr,
    });

    specs.append(SettingSpec{
        "Agent/temperature", "agent", "agentParams",
        SettingControlType::DoubleSpinBox, "agentTemperature",
        "温度", "Temperature",
        "AnonAgent 推理采样温度（0–2）；仅在开启「发送温度参数」时随请求发送。",
        "Sampling temperature for AnonAgent (0–2); sent only when Send temperature is enabled.",
        "", "", "", "", "", {}, 0.0, 2.0, 0.1, 2,
        [](const AppConfig &c) { return c.agent_temperature; },
        [](AppConfig &c, const QVariant &v) { c.agent_temperature = v.toDouble(); },
    });

    specs.append(SettingSpec{
        "Agent/send_temperature", "agent", "agentParams",
        SettingControlType::Switch, "agentSendTemperature",
        "发送温度参数", "Send temperature",
        "开启后在请求体中附带 temperature 字段；部分推理模型不支持该参数，默认关闭以保兼容。",
        "Include the temperature field in requests; off by default because some reasoning models reject it.",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.agent_send_temperature; },
        [](AppConfig &c, const QVariant &v) { c.agent_send_temperature = v.toBool(); },
    });

    specs.append(SettingSpec{
        "Agent/timeout_ms", "agent", "agentParams",
        SettingControlType::SpinBox, "agentTimeout",
        "超时（毫秒）", "Timeout (ms)",
        "单轮 AnonAgent 模型请求的超时毫秒数；设为 0 表示不限超时。",
        "Per-turn request timeout in milliseconds for AnonAgent; set to 0 for no limit.",
        "", "", "不限", "No limit", "", {}, 0, double(std::numeric_limits<int>::max()), 1000, 0,
        [](const AppConfig &c) { return c.agent_timeout_ms; },
        [](AppConfig &c, const QVariant &v) { c.agent_timeout_ms = v.toInt(); },
    });

    specs.append(SettingSpec{
        "Agent/vision", "agent", "agentParams",
        SettingControlType::Switch, "agentVision",
        "视觉截屏", "Vision capture",
        "开启后，游戏运行时 Agent 可截取游戏窗口画面辅助排查界面与马赛克（需要支持视觉的模型；若模型拒收图片会自动退回纯文本重试）。",
        "When on, the Agent can capture the running game window to inspect UI and mosaics (requires a vision-capable model; automatically falls back to text-only if rejected).",
        "", "", "", "", "", {}, 0, 0, 1, 0,
        [](const AppConfig &c) { return c.agent_vision; },
        [](AppConfig &c, const QVariant &v) { c.agent_vision = v.toBool(); },
    });

    specs.append(SettingSpec{
        "Agent/reasoning_effort", "agent", "agentParams",
        SettingControlType::ComboBox, "agentReasoningEffortCombo",
        "推理强度", "Reasoning effort",
        "控制 Agent 模型的思考深度；「默认（不指定）」不发送推理参数，保持非推理与本地模型兼容。",
        "Controls how deeply the Agent model reasons; \"Default (omit)\" sends no reasoning parameters to stay compatible with non-reasoning and local models.",
        "", "", "", "", "", reasoningEffortOptions(), 0, 0, 1, 0,
        [](const AppConfig &c) { return llm::normalizeReasoningEffort(c.agent_reasoning_effort); },
        [](AppConfig &c, const QVariant &v) { c.agent_reasoning_effort = v.toString(); },
    });

    // ---- General: Network Proxy ----
    specs.append(SettingSpec{
        "Network/proxy_mode", "general", "network",
        SettingControlType::ComboBox, "proxyModeCombo",
        "网络代理", "Network proxy",
        "模型接口、拉取列表、检查更新与下载组件的请求走这里的代理，改完即生效。\n系统代理 = Windows 代理设置（Clash 等的「系统代理」写在这里）；本机地址始终直连。",
        "Model requests, model lists, update checks and component downloads use this proxy; changes apply at once.\nSystem proxy = the Windows proxy settings (where Clash and similar tools put theirs); local addresses always connect directly.",
        "", "", "", "", "", agt::appui::settings_schema::proxyModeOptions(), 0, 0, 1, 0,
        nullptr, nullptr,
    });

    specs.append(SettingSpec{
        "Network/proxy_type", "general", "network",
        SettingControlType::ComboBox, "proxyTypeCombo",
        "代理类型", "Proxy type",
        "自定义代理协议类型（HTTP 或 SOCKS5）。",
        "Custom proxy protocol type (HTTP or SOCKS5).",
        "", "", "", "", "", proxyTypeOptions(), 0, 0, 1, 0,
        nullptr, nullptr,
    });

    specs.append(SettingSpec{
        "Network/proxy_address", "general", "network",
        SettingControlType::LineEdit, "proxyAddressEdit",
        "代理地址", "Proxy address",
        "主机:端口，如 127.0.0.1:7890",
        "host:port, e.g. 127.0.0.1:7890",
        "127.0.0.1:7890", "127.0.0.1:7890", "", "", "", {}, 0, 0, 1, 0,
        nullptr, nullptr,
    });

    // ---- General: Appearance & LocalModel metadata specs (for single-source labels) ----
    specs.append(SettingSpec{
        "UI/is_dark", "general", "appearance",
        SettingControlType::Custom, "themeBtn",
        "主题", "Theme", "", "", "", "", "", "", "", {}, 0, 0, 1, 0, nullptr, nullptr,
    });
    specs.append(SettingSpec{
        "Settings/language", "general", "appearance",
        SettingControlType::Custom, "langBtn",
        "语言", "Language", "", "", "", "", "", "", "", {}, 0, 0, 1, 0, nullptr, nullptr,
    });
    specs.append(SettingSpec{
        "LocalModel/model_path", "translation", "local",
        SettingControlType::Custom, "localModelCombo",
        "模型", "Model", "", "", "", "", "", "", "", {}, 0, 0, 1, 0, nullptr, nullptr,
    });
    specs.append(SettingSpec{
        "LocalModel/vlm_model_path", "translation", "vlm",
        SettingControlType::Custom, "localVlmModelCombo",
        "视觉小模型", "Vision model", "", "", "", "", "", "", "", {}, 0, 0, 1, 0, nullptr, nullptr,
    });
    specs.append(SettingSpec{
        "LocalModel/port", "translation", "local",
        SettingControlType::Custom, "localModelPortSpin",
        "本地端口", "Local port", "", "", "", "", "", "", "", {}, 0, 0, 1, 0, nullptr, nullptr,
    });
    specs.append(SettingSpec{
        "LocalModel/gpu_enabled", "translation", "local",
        SettingControlType::Custom, "localModelGpuSwitch",
        "GPU 加速", "GPU acceleration", "", "", "", "", "", "", "", {}, 0, 0, 1, 0, nullptr, nullptr,
    });
    specs.append(SettingSpec{
        "LocalModel/auto_start_on_launch", "translation", "local",
        SettingControlType::Custom, "localModelAutoStartSwitch",
        "启动游戏时自动启动", "Auto-start on game launch", "", "", "", "", "", "", "", {}, 0, 0, 1, 0, nullptr, nullptr,
    });

    return specs;
}

} // namespace

QString xuatLanguageCode(const QString &value, bool target)
{
    const auto lookup = [&](const LangEntry *entries, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            if (value == QString::fromUtf8(entries[i].value)) {
                return QString::fromUtf8(entries[i].xuatCode);
            }
        }
        return value;
    };
    return target
        ? lookup(kTargetLanguages, std::size(kTargetLanguages))
        : lookup(kSourceLanguages, std::size(kSourceLanguages));
}

namespace agt::appui::settings_schema {

const QVector<SettingOption> &proxyModeOptions()
{
    static const QVector<SettingOption> opts{
        {"none", "不使用代理", "No proxy"},
        {"system", "使用系统代理", "Use system proxy"},
        {"custom", "自定义代理", "Custom proxy"},
    };
    return opts;
}

const QVector<SettingOption> &seedListOptions()
{
    static const QVector<SettingOption> opts{
        {"", "无", "None"},
        {"galgame", "Galgame（恋爱剧情）", "Galgame (romance)"},
        {"adult", "Adult（成人向）", "Adult"},
        {"standard", "Standard（通用 UI）", "Standard (general UI)"},
    };
    return opts;
}

const QVector<SettingSpec> &allSettingSpecs()
{
    static const QVector<SettingSpec> specs = buildSpecs();
    return specs;
}

const SettingSpec &specByKey(const char *key)
{
    static const QHash<QString, int> indexMap = []() {
        QHash<QString, int> map;
        const auto &all = allSettingSpecs();
        for (int i = 0; i < all.size(); ++i) {
            map.insert(QString::fromUtf8(all[i].key), i);
        }
        return map;
    }();
    static const SettingSpec kEmpty{};
    const auto it = indexMap.constFind(QString::fromUtf8(key));
    return it == indexMap.constEnd() ? kEmpty : allSettingSpecs()[it.value()];
}

} // namespace agt::appui::settings_schema
