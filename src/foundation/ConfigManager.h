#pragma once
#include <QString>
#include <QSettings>
#include <QStringList>
#include <QMap>

// 全部持久化选项（config.ini）。字段缺省值即首次运行/旧 ini 缺键时的取值；
// 字段名与 ini 键名属于兼容契约，旧配置原样可读，不做迁移
struct AppConfig
{
    // [Settings] 翻译接口
    QString translation_source = "api"; // api / local；未知值按 api
    QString api_address = "https://api.openai.com";
    QString api_key = "sk-xxxxxxxx"; // 逗号分隔可放多把，按请求轮换
    QString model_name = "gpt-3.5-turbo";
    QString api_format = "chat"; // chat / responses / anthropic / gemini；未知值按 chat
    bool stream_enabled = true;  // 翻译、Agent 与连通性测试共用
    QStringList custom_api_urls; // 用户收藏的接口地址

    // [LocalModel] 内置本地翻译模型
    QString local_model_path;         // 空 = 默认内置 4B 模型
    QString local_vlm_model_path;     // 空 = 默认内置 VLM 预设 (PaddleOCR-VL-1.5.gguf)
    int local_model_port = 8080;      // 本地 llama-server 监听端口
    bool local_model_gpu = true;      // 是否启用 Vulkan GPU 加速
    bool local_model_auto_start = true; // 启动游戏且启用翻译时自动拉起

    // [Settings] 本地代理与请求行为
    int port = 6800;
    int max_retries = 3;
    int timeout_ms = 30000;
    int context_num = 3;      // 称谓/人称一致性 vs 污染的折衷
    double temperature = 0.3; // 翻译需确定性（业界 0~0.3）
    int max_concurrency = 8;  // XUAT 端点插件从游戏 ini 实时读取：并发请求数
    int max_batch_lines = 10; //                                每请求打包行数
    bool translation_enabled = true; // false = 保留 XUAT，下次启动游戏改走 Passthrough

    // [Settings] 提示词
    QString system_prompt = "\xe4\xbd\xa0\xe6\x98\xaf\xe4\xb8\x93\xe4\xb8\x9a\xe7\x9a\x84\xe6\xb8\xb8\xe6\x88\x8f\xe6\x96\x87\xe6\x9c\xac\xe7\xbf\xbb\xe8\xaf\x91\xe5\xbc\x95\xe6\x93\x8e\xe3\x80\x82"
                      "\xe8\xa7\x84\xe8\x8c\x83\xef\xbc\x9a"
                      "1. \xe5\x8f\xaa\xe8\xbe\x93\xe5\x87\xba\xe8\xaf\x91\xe6\x96\x87\xef\xbc\x8c\xe7\xa6\x81\xe6\xad\xa2\xe8\xa7\xa3\xe9\x87\x8a\xe3\x80\x81\xe6\xb3\xa8\xe9\x87\x8a\xe3\x80\x81\xe4\xbb\xbb\xe4\xbd\x95\xe5\x89\x8d\xe7\xbc\x80\xe3\x80\x82"
                      "2. \xe8\xbe\x93\xe5\x85\xa5\xe5\x87\xa0\xe8\xa1\x8c\xe5\xb0\xb1\xe8\xbe\x93\xe5\x87\xba\xe5\x87\xa0\xe8\xa1\x8c\xef\xbc\x8c\xe4\xbf\x9d\xe7\x95\x99\xe6\x8d\xa2\xe8\xa1\x8c\xe7\xbb\x93\xe6\x9e\x84\xe3\x80\x82"
                      "3. \xe5\x8d\xa0\xe4\xbd\x8d\xe7\xac\xa6\xe3\x80\x81Ruby \xe6\xa0\x87\xe7\xad\xbe\xe3\x80\x81HTML/\xe6\xa0\xbc\xe5\xbc\x8f\xe6\xa0\x87\xe8\xae\xb0\xe3\x80\x81\xe6\x95\xb0\xe5\xad\x97\xe4\xb8\x8e\xe7\xac\xa6\xe5\x8f\xb7\xe5\x8e\x9f\xe6\xa0\xb7\xe4\xbf\x9d\xe7\x95\x99\xe3\x80\x82"
                      "4. \xe6\x9c\xaf\xe8\xaf\xad\xe8\xa1\xa8\xef\xbc\x88\xe8\x8b\xa5\xe6\x8f\x90\xe4\xbe\x9b\xef\xbc\x89\xe4\xb8\xad\xe7\x9a\x84\xe4\xba\xba\xe5\x90\x8d/\xe4\xb8\x93\xe6\x9c\x89\xe5\x90\x8d\xe8\xaf\x8d\xe6\x8c\x89\xe8\xa1\xa8\xe7\xbf\xbb\xe8\xaf\x91\xe3\x80\x82"
                      "5. \xe8\xaf\x91\xe6\x96\x87\xe5\x8f\xa3\xe8\xaf\xad\xe3\x80\x81\xe8\x87\xaa\xe7\x84\xb6\xe3\x80\x81\xe8\xb4\xb4\xe5\x90\x88\xe8\xa7\x92\xe8\x89\xb2\xe8\xaf\xad\xe5\xa2\x83\xef\xbc\x9b\xe4\xb8\x8d\xe5\xa2\x9e\xe8\xaf\x91\xe4\xb8\x8d\xe5\x87\x8f\xe8\xaf\x91\xef\xbc\x9b\xe4\xb8\x8d\xe7\xa1\xae\xe5\xae\x9a\xe6\x97\xb6\xe7\xbb\x99\xe6\x9c\x80\xe6\x8e\xa5\xe8\xbf\x91\xe7\x9a\x84\xe5\x90\x88\xe7\x90\x86\xe8\xaf\x91\xe6\x96\x87\xef\xbc\x8c\xe7\xbb\x9d\xe4\xb8\x8d\xe7\x95\x99\xe7\xa9\xba\xe3\x80\x82";
    bool lock_system_prompt = false;

    // [Settings] 术语与词典
    bool enable_glossary = true;      // 提示词术语注入
    QString glossary_path = "";       // 提示词术语导入文件（source=target 行）
    QStringList glossary_history;     // 最近用过的术语文件
    QString glossary_prompt_seed = ""; // 注入提示词的内置术语：空=无 / galgame / adult / standard（只读）
    bool enable_dictionary = true;    // 启动游戏时把 导入词典 + 内置词典 + 全局表 编译进 _Substitutions.txt
    QString dictionary_path = "";     // 导入词典（XUAT 替换行 source=target）
    QString glossary_seed = "";       // 编译进词典的内置种子：空=无 / galgame / adult / standard

    // [Settings] 界面与游戏字体
    int language = 1; // 0 = English, 1 = 简体中文
    // 写入 XUAT [Behaviour] OverrideFont/FallbackFontTextMeshPro；默认内置 Maple，
    // 未以管理员装入机器级时部署自动兜底为系统自带 CJK 字体
    QString font_name = "Maple Mono NF CN";

    // [UI]
    bool is_dark = true;
    bool is_rounded = true; // 仅运行期，不落盘

    // [Hijack] 源/目标语言，写入游戏 ini 并注入提示词
    QString hijack_from_lang = "auto"; // auto=提示词内"源语言自动识别"
    QString hijack_to_lang = "简体中文"; // 值=自然语言名（写入 ini 并注入提示词）

    // [Agent] 与翻译配置相互独立
    QString agent_api_address;
    QString agent_api_key;
    QString agent_model;
    QString agent_api_format = "chat";
    int agent_context_window = 128000; // 模型上下文窗口（token）；旧键 Agent/context_num 不再读取
    double agent_temperature = 0.2;
    int agent_timeout_ms = 120000;
    bool agent_send_temperature = false;
    bool agent_vision = false;
    QString agent_reasoning_effort = QStringLiteral("default");

    // [Network] 出站请求的代理（同 Telegram）：none / system / custom；未知模式按 system
    QString proxy_mode = "system";
    QString proxy_type = "http"; // http / socks5（仅 custom）
    QString proxy_address;       // 主机:端口（仅 custom）
};

// config.ini 读写（无状态，每次调用各自打开 ini）。iniPath 缺省为工作目录下的 config.ini（main 启动即把工作目录设为程序目录）
namespace ConfigManager {

inline constexpr const char *kIniFile = "config.ini";

AppConfig loadConfig(const QString &iniPath = kIniFile);
void saveConfig(const AppConfig &cfg, const QString &iniPath = kIniFile);
// 按 ini 键（如 "Agent/model"）读写单个落盘字段，与 load/save 同一张表；applySetting 没有该键时返回 false
QVariantMap settingValues(const AppConfig &cfg);
bool applySetting(AppConfig &cfg, const QString &key, const QVariant &value);

// 按接口地址记忆的条目（键 = 去掉首尾空白与末尾 / 后百分号编码的地址；地址为空时读返回空串、写/删忽略）
// [ApiKeysByBaseUrl] 密钥
QString loadApiKeyForBaseUrl(const QString &url, const QString &iniPath = kIniFile);
void saveApiKeyForBaseUrl(const QString &url, const QString &key, const QString &iniPath = kIniFile);
void removeApiKeyForBaseUrl(const QString &url, const QString &iniPath = kIniFile);
// [ModelByBaseUrl] 模型名
QString loadModelForBaseUrl(const QString &url, const QString &iniPath = kIniFile);
void saveModelForBaseUrl(const QString &url, const QString &model, const QString &iniPath = kIniFile);
void removeModelForBaseUrl(const QString &url, const QString &iniPath = kIniFile);
// [PresetNameByBaseUrl] 用户给地址起的显示名
QString loadPresetNameForBaseUrl(const QString &url, const QString &iniPath = kIniFile);
void savePresetNameForBaseUrl(const QString &url, const QString &name, const QString &iniPath = kIniFile);
void removePresetNameForBaseUrl(const QString &url, const QString &iniPath = kIniFile);

// 按游戏目录记忆去马赛克模块（[DemosaicModulesByGame]，逗号分隔）；缺键返回 defaults
QStringList loadDemosaicModulesForGame(const QString &gameDir, const QStringList &defaults, const QString &iniPath = kIniFile);
void saveDemosaicModulesForGame(const QString &gameDir, const QStringList &modules, const QString &iniPath = kIniFile);

// 测试辅助：统计磁盘实际解析次数与显式失效内存缓存（空路径 = 清空全部路径缓存）
quint64 diskReadCountForTest();
void invalidateCacheForTest(const QString &iniPath = QString());

} // namespace ConfigManager
