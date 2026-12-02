#include "ConfigManager.h"
#include <QDir>
#include <QUrl>
#include <optional>

namespace {

QString percentEncoded(const QString &text)
{
    return QString::fromUtf8(QUrl::toPercentEncoding(text));
}

// 接口地址在记忆表里的键：去首尾空白和全部末尾 '/' 后整体百分号编码（不含 '/'，不会被当成子组）；空地址没有键
QString urlKey(const QString &url)
{
    QString base = url.trimmed();
    while (base.endsWith('/'))
        base.chop(1);
    return base.isEmpty() ? QString() : percentEncoded(base);
}

QString readUrlMemo(const char *group, const QString &url, const QString &iniPath)
{
    const QString key = urlKey(url);
    if (key.isEmpty())
        return QString();
    return QSettings(iniPath, QSettings::IniFormat).value(QLatin1String(group) + '/' + key).toString();
}

// value 为空 = 删除该地址的记忆
void writeUrlMemo(const char *group, const QString &url, const std::optional<QString> &value, const QString &iniPath)
{
    const QString key = urlKey(url);
    if (key.isEmpty())
        return;
    QSettings ini(iniPath, QSettings::IniFormat);
    const QString path = QLatin1String(group) + '/' + key;
    if (value)
        ini.setValue(path, *value);
    else
        ini.remove(path);
    ini.sync();
}

constexpr const char *kKeyMemo = "ApiKeysByBaseUrl";
constexpr const char *kModelMemo = "ModelByBaseUrl";
constexpr const char *kPresetMemo = "PresetNameByBaseUrl";

void assignFrom(const QVariant &v, QString &field) { field = v.toString(); }
void assignFrom(const QVariant &v, QStringList &field) { field = v.toStringList(); }
void assignFrom(const QVariant &v, int &field) { bool ok = false; const int n = v.toInt(&ok); if (ok) field = n; } // 非数字保持默认值
void assignFrom(const QVariant &v, double &field) { field = v.toDouble(); }
void assignFrom(const QVariant &v, bool &field) { field = v.toBool(); }

// 每个落盘字段一行：ini 键 ↔ AppConfig 成员，load/save 共用。键名是兼容契约，不得改动
// （is_rounded 只在运行期使用，不在表内）
template <typename Config, typename Visit>
void forEachPersisted(Config &c, Visit &&visit)
{
    visit("Settings/translation_source", c.translation_source);
    visit("Settings/api_address", c.api_address);
    visit("Settings/api_key", c.api_key);
    visit("Settings/model_name", c.model_name);
    visit("Settings/port", c.port);
    visit("Settings/system_prompt", c.system_prompt);
    visit("Settings/context_num", c.context_num);
    visit("Settings/temperature", c.temperature);
    visit("Settings/language", c.language);
    visit("Settings/custom_api_urls", c.custom_api_urls);
    visit("Settings/enable_glossary", c.enable_glossary);
    visit("Settings/enable_dictionary", c.enable_dictionary);
    visit("Settings/dictionary_path", c.dictionary_path);
    visit("Settings/glossary_seed", c.glossary_seed);
    visit("Settings/glossary_prompt_seed", c.glossary_prompt_seed);
    visit("Settings/font_name", c.font_name);
    visit("Settings/max_concurrency", c.max_concurrency);
    visit("Settings/max_batch_lines", c.max_batch_lines);
    visit("Settings/translation_enabled", c.translation_enabled);
    visit("Settings/api_format", c.api_format);
    visit("Settings/stream", c.stream_enabled);
    visit("Settings/glossary_path", c.glossary_path);
    visit("Settings/glossary_history", c.glossary_history);
    visit("Settings/lock_system_prompt", c.lock_system_prompt);
    visit("Settings/max_retries", c.max_retries);
    visit("Settings/timeout_ms", c.timeout_ms);
    visit("Agent/api_address", c.agent_api_address);
    visit("Agent/api_key", c.agent_api_key);
    visit("Agent/model", c.agent_model);
    visit("Agent/context_window", c.agent_context_window);
    visit("Agent/temperature", c.agent_temperature);
    visit("Agent/timeout_ms", c.agent_timeout_ms);
    visit("Agent/send_temperature", c.agent_send_temperature);
    visit("Agent/vision", c.agent_vision);
    visit("Agent/reasoning_effort", c.agent_reasoning_effort);
    visit("Agent/api_format", c.agent_api_format);
    visit("UI/is_dark", c.is_dark);
    visit("Hijack/from_lang", c.hijack_from_lang);
    visit("Hijack/to_lang", c.hijack_to_lang);
    visit("Network/proxy_mode", c.proxy_mode);
    visit("Network/proxy_type", c.proxy_type);
    visit("Network/proxy_address", c.proxy_address);
    visit("LocalModel/model_path", c.local_model_path);
    visit("LocalModel/vlm_model_path", c.local_vlm_model_path);
    visit("LocalModel/port", c.local_model_port);
    visit("LocalModel/gpu_enabled", c.local_model_gpu);
    visit("LocalModel/auto_start_on_launch", c.local_model_auto_start);
}

} // namespace

AppConfig ConfigManager::loadConfig(const QString &iniPath)
{
    AppConfig cfg; // 缺键 = 结构体缺省值
    const QSettings ini(iniPath, QSettings::IniFormat);
    forEachPersisted(cfg, [&ini](const char *key, auto &field) { assignFrom(ini.value(key, QVariant(field)), field); });
    // 当前地址若有单独记忆的密钥/模型，以记忆为准
    if (const QString remembered = loadApiKeyForBaseUrl(cfg.api_address, iniPath); !remembered.isEmpty())
        cfg.api_key = remembered;
    if (const QString remembered = loadModelForBaseUrl(cfg.api_address, iniPath); !remembered.isEmpty())
        cfg.model_name = remembered;
    return cfg;
}

void ConfigManager::saveConfig(const AppConfig &cfg, const QString &iniPath)
{
    QSettings ini(iniPath, QSettings::IniFormat);
    forEachPersisted(cfg, [&ini](const char *key, const auto &field) { ini.setValue(key, field); });
    saveApiKeyForBaseUrl(cfg.api_address, cfg.api_key, iniPath);
    saveModelForBaseUrl(cfg.api_address, cfg.model_name, iniPath);
    ini.sync();
}

QVariantMap ConfigManager::settingValues(const AppConfig &cfg)
{
    QVariantMap values;
    forEachPersisted(cfg, [&values](const char *key, const auto &field) { values.insert(key, QVariant(field)); });
    return values;
}

bool ConfigManager::applySetting(AppConfig &cfg, const QString &key, const QVariant &value)
{
    bool found = false;
    forEachPersisted(cfg, [&](const char *name, auto &field) {
        if (key != QLatin1String(name)) return;
        assignFrom(value, field);
        found = true;
    });
    return found;
}

QString ConfigManager::loadApiKeyForBaseUrl(const QString &url, const QString &iniPath) { return readUrlMemo(kKeyMemo, url, iniPath); }
void ConfigManager::saveApiKeyForBaseUrl(const QString &url, const QString &key, const QString &iniPath) { writeUrlMemo(kKeyMemo, url, key, iniPath); }
void ConfigManager::removeApiKeyForBaseUrl(const QString &url, const QString &iniPath) { writeUrlMemo(kKeyMemo, url, std::nullopt, iniPath); }

QString ConfigManager::loadModelForBaseUrl(const QString &url, const QString &iniPath) { return readUrlMemo(kModelMemo, url, iniPath); }
void ConfigManager::saveModelForBaseUrl(const QString &url, const QString &model, const QString &iniPath) { writeUrlMemo(kModelMemo, url, model, iniPath); }
void ConfigManager::removeModelForBaseUrl(const QString &url, const QString &iniPath) { writeUrlMemo(kModelMemo, url, std::nullopt, iniPath); }

QString ConfigManager::loadPresetNameForBaseUrl(const QString &url, const QString &iniPath) { return readUrlMemo(kPresetMemo, url, iniPath); }
void ConfigManager::savePresetNameForBaseUrl(const QString &url, const QString &name, const QString &iniPath) { writeUrlMemo(kPresetMemo, url, name, iniPath); }
void ConfigManager::removePresetNameForBaseUrl(const QString &url, const QString &iniPath) { writeUrlMemo(kPresetMemo, url, std::nullopt, iniPath); }

QStringList ConfigManager::loadDemosaicModulesForGame(const QString &gameDir, const QStringList &defaults, const QString &iniPath)
{
    QSettings settings(iniPath, QSettings::IniFormat);
    const QString key = "DemosaicModulesByGame/" + percentEncoded(QDir::cleanPath(gameDir));
    return settings.contains(key) ? settings.value(key).toString().split(',', Qt::SkipEmptyParts) : defaults;
}

void ConfigManager::saveDemosaicModulesForGame(const QString &gameDir, const QStringList &modules, const QString &iniPath)
{
    QSettings settings(iniPath, QSettings::IniFormat);
    settings.setValue("DemosaicModulesByGame/" + percentEncoded(QDir::cleanPath(gameDir)), modules.join(','));
    settings.sync();
}
