#include "foundation/ConfigManager.h"
#include "foundation/SafeFs.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QReadWriteLock>
#include <QSet>
#include <QUrl>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

constexpr const char *kKeyMemo = "ApiKeysByBaseUrl";
constexpr const char *kModelMemo = "ModelByBaseUrl";
constexpr const char *kPresetMemo = "PresetNameByBaseUrl";
constexpr const char *kDemosaicMemo = "DemosaicModulesByGame";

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

struct FileMeta {
    bool exists = false;
    qint64 size = -1;
    quint64 mtimeNs = 0;

    bool operator==(const FileMeta &other) const
    {
        return exists == other.exists && size == other.size && mtimeNs == other.mtimeNs;
    }
    bool operator!=(const FileMeta &other) const { return !(*this == other); }
};

struct CachedIniState {
    FileMeta meta;
    AppConfig config;
    bool hasPersistedFields = false;
    QHash<QString, QString> apiKeysByUrl;
    QHash<QString, QString> modelByUrl;
    QHash<QString, QString> presetByUrl;
    QHash<QString, QString> demosaicByGame;
    QMap<QString, QVariant> extraKeys;
};

struct ResolvedPath {
    QString absPath;
    QString cacheKey;
};

ResolvedPath resolveIniPath(const QString &iniPath)
{
    const QString effective = iniPath.isEmpty() ? QString::fromLatin1(ConfigManager::kIniFile) : iniPath;
    const QString abs = QDir::cleanPath(QFileInfo(effective).absoluteFilePath());
#ifdef Q_OS_WIN
    return {abs, abs.toLower()};
#else
    return {abs, abs};
#endif
}

FileMeta statIniFile(const QString &absPath)
{
    FileMeta m;
#ifdef Q_OS_WIN
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    const std::wstring wpath = QDir::toNativeSeparators(absPath).toStdWString();
    if (!GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &fad)) {
        return m;
    }
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return m;
    }
    m.exists = true;
    m.size = (static_cast<qint64>(fad.nFileSizeHigh) << 32) | static_cast<qint64>(fad.nFileSizeLow);
    m.mtimeNs = (static_cast<quint64>(fad.ftLastWriteTime.dwHighDateTime) << 32)
              | static_cast<quint64>(fad.ftLastWriteTime.dwLowDateTime);
#else
    const QFileInfo fi(absPath);
    if (fi.exists() && fi.isFile()) {
        m.exists = true;
        m.size = fi.size();
        m.mtimeNs = static_cast<quint64>(fi.lastModified().toMSecsSinceEpoch());
    }
#endif
    return m;
}

const QSet<QString> &knownPersistedKeySet()
{
    static const QSet<QString> keys = []() {
        QSet<QString> s;
        AppConfig dummy;
        forEachPersisted(dummy, [&s](const char *key, auto &) { s.insert(QString::fromLatin1(key)); });
        return s;
    }();
    return keys;
}

std::atomic<quint64> g_diskReadCount{0};
QReadWriteLock g_cacheLock;
QHash<QString, CachedIniState> g_cache;
QHash<QString, quint64> g_writeEpochs;
quint64 g_globalInvalidateEpoch = 0;
std::mutex g_writerMapMutex;
QHash<QString, std::shared_ptr<std::mutex>> g_writerMutexes;

std::shared_ptr<std::mutex> writerMutexFor(const QString &cacheKey)
{
    std::lock_guard<std::mutex> lk(g_writerMapMutex);
    auto &mu = g_writerMutexes[cacheKey];
    if (!mu) mu = std::make_shared<std::mutex>();
    return mu;
}

CachedIniState parseFromDisk(const QString &absPath, const FileMeta &meta)
{
    CachedIniState st;
    st.meta = meta;
    if (!meta.exists) {
        return st;
    }
    g_diskReadCount.fetch_add(1, std::memory_order_relaxed);
    QSettings ini(absPath, QSettings::IniFormat);
    const QSet<QString> &persistedKeys = knownPersistedKeySet();

    forEachPersisted(st.config, [&ini, &st](const char *key, auto &field) {
        if (ini.contains(key)) {
            st.hasPersistedFields = true;
            assignFrom(ini.value(key, QVariant(field)), field);
        }
    });

    auto readGroup = [&ini](const char *group, QHash<QString, QString> &dst) {
        ini.beginGroup(QLatin1String(group));
        const QStringList childKeys = ini.childKeys();
        dst.reserve(childKeys.size());
        for (const QString &k : childKeys) {
            dst.insert(k, ini.value(k).toString());
        }
        ini.endGroup();
    };
    readGroup(kKeyMemo, st.apiKeysByUrl);
    readGroup(kModelMemo, st.modelByUrl);
    readGroup(kPresetMemo, st.presetByUrl);
    readGroup(kDemosaicMemo, st.demosaicByGame);

    const QString keyPrefix = QLatin1String(kKeyMemo) + QLatin1Char('/');
    const QString modelPrefix = QLatin1String(kModelMemo) + QLatin1Char('/');
    const QString presetPrefix = QLatin1String(kPresetMemo) + QLatin1Char('/');
    const QString demosaicPrefix = QLatin1String(kDemosaicMemo) + QLatin1Char('/');
    const QStringList allKeys = ini.allKeys();
    for (const QString &k : allKeys) {
        if (persistedKeys.contains(k)
            || k.startsWith(keyPrefix)
            || k.startsWith(modelPrefix)
            || k.startsWith(presetPrefix)
            || k.startsWith(demosaicPrefix)) {
            continue;
        }
        st.extraKeys.insert(k, ini.value(k));
    }
    return st;
}

CachedIniState readState(const QString &iniPath)
{
    const ResolvedPath rp = resolveIniPath(iniPath);
    const FileMeta fastMeta = statIniFile(rp.absPath);
    {
        QReadLocker rl(&g_cacheLock);
        const auto it = g_cache.constFind(rp.cacheKey);
        if (it != g_cache.constEnd() && it->meta == fastMeta) {
            return it.value();
        }
    }

    // Serialize cache-miss slow path with concurrent writers for this key and guard cache insertion
    // with per-key & global epochs so a stale disk parse can never overwrite a same-tick commit.
    auto writerMu = writerMutexFor(rp.cacheKey);
    std::lock_guard<std::mutex> slowGuard(*writerMu);
    const FileMeta curMeta = statIniFile(rp.absPath);
    quint64 epochBefore = 0;
    quint64 globalEpochBefore = 0;
    {
        QReadLocker rl(&g_cacheLock);
        const auto it = g_cache.constFind(rp.cacheKey);
        if (it != g_cache.constEnd() && it->meta == curMeta) {
            return it.value();
        }
        epochBefore = g_writeEpochs.value(rp.cacheKey, 0);
        globalEpochBefore = g_globalInvalidateEpoch;
    }

    CachedIniState fresh = parseFromDisk(rp.absPath, curMeta);
    {
        QWriteLocker wl(&g_cacheLock);
        if (g_globalInvalidateEpoch == globalEpochBefore
            && g_writeEpochs.value(rp.cacheKey, 0) == epochBefore) {
            g_cache.insert(rp.cacheKey, fresh);
        }
    }
    return fresh;
}

bool serializeAndCommitAtomic(const QString &absPath, const CachedIniState &st)
{
    static std::atomic<quint64> s_stageSeq{0};
    const quint64 seq = s_stageSeq.fetch_add(1, std::memory_order_relaxed);
    const QString stagePath = QDir::temp().filePath(
        QStringLiteral("agt_cfg_stage_%1_%2.ini").arg(QCoreApplication::applicationPid()).arg(seq));
    QFile::remove(stagePath);

    {
        QSettings ini(stagePath, QSettings::IniFormat);
        if (st.hasPersistedFields) {
            forEachPersisted(st.config, [&ini](const char *key, const auto &field) {
                ini.setValue(key, field);
            });
        }
        auto writeGroup = [&ini](const char *group, const QHash<QString, QString> &src) {
            if (src.isEmpty()) return;
            ini.beginGroup(QLatin1String(group));
            QStringList sortedKeys = src.keys();
            sortedKeys.sort();
            for (const QString &k : sortedKeys) {
                ini.setValue(k, src.value(k));
            }
            ini.endGroup();
        };
        writeGroup(kKeyMemo, st.apiKeysByUrl);
        writeGroup(kModelMemo, st.modelByUrl);
        writeGroup(kPresetMemo, st.presetByUrl);
        writeGroup(kDemosaicMemo, st.demosaicByGame);
        for (auto it = st.extraKeys.cbegin(); it != st.extraKeys.cend(); ++it) {
            ini.setValue(it.key(), it.value());
        }
        ini.sync();
    }

    QFile stageFile(stagePath);
    QByteArray bytes;
    const bool readOk = stageFile.open(QIODevice::ReadOnly);
    if (readOk) {
        bytes = stageFile.readAll();
        stageFile.close();
    }
    QFile::remove(stagePath);
    if (!readOk) return false;

    return agt::fs::writeAtomic(absPath, bytes);
}

template <typename Mutator>
void mutateAndWriteThrough(const QString &iniPath, Mutator &&mutator)
{
    const ResolvedPath rp = resolveIniPath(iniPath);
    auto writerMu = writerMutexFor(rp.cacheKey);
    std::lock_guard<std::mutex> writeGuard(*writerMu);
    agt::fs::ScopedFileLock fileLock(rp.absPath + QStringLiteral(".lock"), true);

    const FileMeta curMeta = statIniFile(rp.absPath);
    CachedIniState st;
    bool hit = false;
    {
        QReadLocker rl(&g_cacheLock);
        const auto it = g_cache.constFind(rp.cacheKey);
        if (it != g_cache.constEnd() && it->meta == curMeta) {
            st = it.value();
            hit = true;
        }
    }
    if (!hit) {
        st = parseFromDisk(rp.absPath, curMeta);
    }

    mutator(st);

    if (serializeAndCommitAtomic(rp.absPath, st)) {
        st.meta = statIniFile(rp.absPath);
        QWriteLocker wl(&g_cacheLock);
        ++g_writeEpochs[rp.cacheKey];
        g_cache.insert(rp.cacheKey, st);
    } else {
        QWriteLocker wl(&g_cacheLock);
        ++g_writeEpochs[rp.cacheKey];
        g_cache.remove(rp.cacheKey);
    }
}

QHash<QString, QString> &memoMapFor(CachedIniState &st, const char *group)
{
    const QLatin1String g(group);
    if (g == QLatin1String(kKeyMemo)) return st.apiKeysByUrl;
    if (g == QLatin1String(kModelMemo)) return st.modelByUrl;
    return st.presetByUrl;
}

const QHash<QString, QString> &memoMapFor(const CachedIniState &st, const char *group)
{
    const QLatin1String g(group);
    if (g == QLatin1String(kKeyMemo)) return st.apiKeysByUrl;
    if (g == QLatin1String(kModelMemo)) return st.modelByUrl;
    return st.presetByUrl;
}

QString readUrlMemo(const char *group, const QString &url, const QString &iniPath)
{
    const QString key = urlKey(url);
    if (key.isEmpty())
        return QString();
    const CachedIniState st = readState(iniPath);
    return memoMapFor(st, group).value(key);
}

// value 为空 = 删除该地址的记忆
void writeUrlMemo(const char *group, const QString &url, const std::optional<QString> &value, const QString &iniPath)
{
    const QString key = urlKey(url);
    if (key.isEmpty())
        return;
    mutateAndWriteThrough(iniPath, [group, &key, &value](CachedIniState &st) {
        auto &map = memoMapFor(st, group);
        if (value)
            map.insert(key, *value);
        else
            map.remove(key);
    });
}

} // namespace

AppConfig ConfigManager::loadConfig(const QString &iniPath)
{
    const CachedIniState st = readState(iniPath);
    AppConfig cfg = st.config; // 缺键 = 结构体缺省值
    // 当前地址若有单独记忆的密钥/模型，以记忆为准
    const QString uKey = urlKey(cfg.api_address);
    if (!uKey.isEmpty()) {
        if (const QString rememberedKey = st.apiKeysByUrl.value(uKey); !rememberedKey.isEmpty())
            cfg.api_key = rememberedKey;
        if (const QString rememberedModel = st.modelByUrl.value(uKey); !rememberedModel.isEmpty())
            cfg.model_name = rememberedModel;
    }
    return cfg;
}

void ConfigManager::saveConfig(const AppConfig &cfg, const QString &iniPath)
{
    mutateAndWriteThrough(iniPath, [&cfg](CachedIniState &st) {
        st.config = cfg;
        st.hasPersistedFields = true;
        const QString uKey = urlKey(cfg.api_address);
        if (!uKey.isEmpty()) {
            st.apiKeysByUrl.insert(uKey, cfg.api_key);
            st.modelByUrl.insert(uKey, cfg.model_name);
        }
    });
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
    const CachedIniState st = readState(iniPath);
    const QString key = percentEncoded(QDir::cleanPath(gameDir));
    const auto it = st.demosaicByGame.constFind(key);
    return (it != st.demosaicByGame.constEnd()) ? it.value().split(',', Qt::SkipEmptyParts) : defaults;
}

void ConfigManager::saveDemosaicModulesForGame(const QString &gameDir, const QStringList &modules, const QString &iniPath)
{
    const QString key = percentEncoded(QDir::cleanPath(gameDir));
    const QString joined = modules.join(',');
    mutateAndWriteThrough(iniPath, [&key, &joined](CachedIniState &st) {
        st.demosaicByGame.insert(key, joined);
    });
}

quint64 ConfigManager::diskReadCountForTest()
{
    return g_diskReadCount.load(std::memory_order_relaxed);
}

void ConfigManager::invalidateCacheForTest(const QString &iniPath)
{
    QWriteLocker wl(&g_cacheLock);
    if (iniPath.isEmpty()) {
        ++g_globalInvalidateEpoch;
        g_cache.clear();
        return;
    }
    const QString key = resolveIniPath(iniPath).cacheKey;
    ++g_writeEpochs[key];
    g_cache.remove(key);
}
