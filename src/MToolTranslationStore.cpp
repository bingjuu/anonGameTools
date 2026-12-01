#include "MToolTranslationStore.h"

#include "Deployment.h"
#include "json.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

inline bool isAsciiSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

struct SliceBounds {
    size_t leadLen = 0;
    size_t trailStart = 0;
    bool hasCr = false;
};

SliceBounds analyzeWhitespaceAndCr(const std::string &s)
{
    const size_t n = s.size();
    size_t start = 0;
    while (start < n && isAsciiSpace(s[start]))
        ++start;
    size_t end = n;
    while (end > start && isAsciiSpace(s[end - 1]))
        --end;
    const bool hasCr = (end > start) && (std::memchr(s.data() + start, '\r', end - start) != nullptr);
    return {start, end, hasCr};
}

std::string buildNormalizedCore(const std::string &s, const SliceBounds &b)
{
    if (!b.hasCr)
        return s.substr(b.leadLen, b.trailStart - b.leadLen);
    std::string out;
    out.reserve(b.trailStart - b.leadLen);
    for (size_t i = b.leadLen; i < b.trailStart; ++i) {
        if (s[i] == '\r') {
            if (i + 1 < b.trailStart && s[i + 1] == '\n')
                continue;
            out.push_back('\n');
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string normalizeValueForIndex(const std::string &val)
{
    const SliceBounds b = analyzeWhitespaceAndCr(val);
    if (b.leadLen < b.trailStart)
        return buildNormalizedCore(val, b);
    // Whitespace-only value: preserve as-is with CRLF normalized
    std::string out;
    out.reserve(val.size());
    for (size_t i = 0; i < val.size(); ++i) {
        if (val[i] == '\r') {
            if (i + 1 < val.size() && val[i + 1] == '\n')
                continue;
            out.push_back('\n');
        } else {
            out.push_back(val[i]);
        }
    }
    return out;
}

class MToolSaxConsumer final : public nlohmann::json_sax<nlohmann::json>
{
public:
    explicit MToolSaxConsumer(MToolDictionary &dict) : m_dict(dict) {}

    bool null() override { clearPendingKey(); return true; }
    bool boolean(bool) override { clearPendingKey(); return true; }
    bool number_integer(number_integer_t) override { clearPendingKey(); return true; }
    bool number_unsigned(number_unsigned_t) override { clearPendingKey(); return true; }
    bool number_float(number_float_t, const string_t &) override { clearPendingKey(); return true; }
    bool binary(binary_t &) override { clearPendingKey(); return true; }

    bool string(string_t &val) override
    {
        if (m_objectDepth == 1 && m_arrayDepth == 0 && m_hasKey) {
            m_hasKey = false;
            if (m_currentKey.empty() || val.empty() || val == m_currentKey) {
                ++m_skippedUntranslated;
            } else {
                m_dict.insertOrUpdate(m_currentKey, val);
            }
            m_currentKey.clear();
        }
        return true;
    }

    bool start_object(std::size_t) override
    {
        clearPendingKey();
        if (m_objectDepth == 0 && m_arrayDepth == 0)
            m_sawRootObject = true;
        ++m_objectDepth;
        return true;
    }

    bool key(string_t &val) override
    {
        if (m_objectDepth == 1 && m_arrayDepth == 0) {
            m_currentKey = std::move(val);
            m_hasKey = true;
        }
        return true;
    }

    bool end_object() override
    {
        if (m_objectDepth > 0)
            --m_objectDepth;
        clearPendingKey();
        return true;
    }

    bool start_array(std::size_t) override
    {
        clearPendingKey();
        ++m_arrayDepth;
        return true;
    }

    bool end_array() override
    {
        if (m_arrayDepth > 0)
            --m_arrayDepth;
        return true;
    }

    bool parse_error(std::size_t, const std::string &, const nlohmann::detail::exception &ex) override
    {
        m_error = QString::fromUtf8(ex.what());
        return false;
    }

    size_t skippedUntranslated() const { return m_skippedUntranslated; }
    bool sawRootObject() const { return m_sawRootObject; }
    const QString &error() const { return m_error; }

private:
    void clearPendingKey()
    {
        if (m_objectDepth == 1 && m_arrayDepth == 0 && m_hasKey) {
            m_hasKey = false;
            m_currentKey.clear();
        }
    }

    MToolDictionary &m_dict;
    int m_objectDepth = 0;
    int m_arrayDepth = 0;
    bool m_hasKey = false;
    bool m_sawRootObject = false;
    std::string m_currentKey;
    size_t m_skippedUntranslated = 0;
    QString m_error;
};

void replayNdjsonJournal(const QString &journalPath, MToolDictionary &dict, size_t &skippedUntranslated)
{
    if (journalPath.isEmpty() || !QFileInfo::exists(journalPath))
        return;
    std::vector<char> ioBuf(64 * 1024);
    std::ifstream ifs;
    ifs.rdbuf()->pubsetbuf(ioBuf.data(), static_cast<std::streamsize>(ioBuf.size()));
    ifs.open(std::filesystem::path(journalPath.toStdWString()), std::ios::binary);
    if (!ifs.is_open())
        return;

    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        auto j = nlohmann::json::parse(line, nullptr, false);
        if (j.is_discarded() || !j.is_object())
            continue;
        const auto kit = j.find("k");
        const auto vit = j.find("v");
        if (kit == j.end() || vit == j.end() || !kit->is_string() || !vit->is_string())
            continue;
        const std::string &k = kit->get_ref<const std::string &>();
        const std::string &v = vit->get_ref<const std::string &>();
        if (k.empty() || v.empty() || k == v) {
            ++skippedUntranslated;
            continue;
        }
        dict.insertOrUpdate(k, v);
    }
}

void appendXuatEscaped(std::string &out, const std::string &in)
{
    out.reserve(out.size() + in.size() + 8);
    for (char c : in) {
        if (c == '\\') {
            out.append("\\\\");
        } else if (c == '\r') {
            out.append("\\r");
        } else if (c == '\n') {
            out.append("\\n");
        } else if (c == '=') {
            out.append("\\=");
        } else {
            out.push_back(c);
        }
    }
}

} // namespace

// ==========================================
// MToolDictionary
// ==========================================

void MToolDictionary::reserve(size_t expectedEntries)
{
    if (expectedEntries == 0)
        return;
    std::unique_lock<std::shared_mutex> lock(m_mutex);
    m_exact.reserve(expectedEntries);
}

void MToolDictionary::insertOrUpdate(const std::string &origUtf8, const std::string &transUtf8)
{
    (void)insertOrUpdateIfChanged(origUtf8, transUtf8);
}

bool MToolDictionary::insertOrUpdateIfChanged(const std::string &origUtf8, const std::string &transUtf8)
{
    if (origUtf8.empty() || transUtf8.empty() || origUtf8 == transUtf8)
        return false;

    const SliceBounds b = analyzeWhitespaceAndCr(origUtf8);
    const bool needsNormKey = (b.leadLen < b.trailStart)
                              && (b.leadLen > 0 || b.trailStart < origUtf8.size() || b.hasCr);

    std::unique_lock<std::shared_mutex> lock(m_mutex);
    auto it = m_exact.find(origUtf8);
    if (it != m_exact.end() && it->second == transUtf8)
        return false;
    m_exact[origUtf8] = transUtf8;
    if (needsNormKey) {
        m_normalized[buildNormalizedCore(origUtf8, b)] = normalizeValueForIndex(transUtf8);
    }
    return true;
}

bool MToolDictionary::lookup(const QString &source, QString &outTranslated) const
{
    const QByteArray utf8 = source.toUtf8();
    std::string found;
    if (!lookupUtf8(std::string(utf8.constData(), static_cast<size_t>(utf8.size())), found))
        return false;
    outTranslated = QString::fromUtf8(found.data(), static_cast<qsizetype>(found.size()));
    return true;
}

bool MToolDictionary::lookupUtf8(const std::string &source, std::string &outTranslated) const
{
    if (source.empty())
        return false;

    std::shared_lock<std::shared_mutex> lock(m_mutex);
    if (auto it = m_exact.find(source); it != m_exact.end()) {
        outTranslated = it->second;
        return true;
    }

    const SliceBounds b = analyzeWhitespaceAndCr(source);
    if (b.leadLen >= b.trailStart)
        return false;

    if (b.leadLen == 0 && b.trailStart == source.size() && !b.hasCr) {
        if (auto nit = m_normalized.find(source); nit != m_normalized.end()) {
            outTranslated = nit->second;
            return true;
        }
        return false;
    }

    const std::string core = buildNormalizedCore(source, b);
    const std::string *matched = nullptr;
    if (auto eit = m_exact.find(core); eit != m_exact.end()) {
        matched = &eit->second;
    } else if (auto nit = m_normalized.find(core); nit != m_normalized.end()) {
        matched = &nit->second;
    }
    if (!matched)
        return false;

    const size_t trailLen = source.size() - b.trailStart;
    outTranslated.clear();
    outTranslated.reserve(b.leadLen + matched->size() + trailLen);
    outTranslated.append(source.data(), b.leadLen);
    outTranslated.append(*matched);
    outTranslated.append(source.data() + b.trailStart, trailLen);
    return true;
}

size_t MToolDictionary::size() const
{
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    return m_exact.size();
}

void MToolDictionary::forEachEntry(const std::function<void(const std::string &, const std::string &)> &fn) const
{
    if (!fn)
        return;
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    for (const auto &kv : m_exact)
        fn(kv.first, kv.second);
}

// ==========================================
// MToolTranslationStore
// ==========================================

MToolTranslationStore::MToolTranslationStore(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<std::shared_ptr<MToolDictionary>>("std::shared_ptr<MToolDictionary>");
    initPaths({});
    loadRegistry();
}

MToolTranslationStore::MToolTranslationStore(const QString &registryPathOverride, QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<std::shared_ptr<MToolDictionary>>("std::shared_ptr<MToolDictionary>");
    initPaths(registryPathOverride);
    loadRegistry();
}

MToolTranslationStore::~MToolTranslationStore()
{
    ++m_loadGeneration;
    {
        std::vector<QFuture<void>> futures;
        {
            std::lock_guard<std::mutex> lock(m_loadFuturesMutex);
            futures.swap(m_loadFutures);
        }
        for (auto &f : futures)
            f.waitForFinished();
    }
    {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        m_writerStop = true;
    }
    m_recordCv.notify_all();
    if (m_writerThread.joinable())
        m_writerThread.join();
}

void MToolTranslationStore::initPaths(const QString &registryPathOverride)
{
    if (!registryPathOverride.isEmpty()) {
        m_registryPath = QDir::cleanPath(registryPathOverride);
        m_recordingsDir = QFileInfo(m_registryPath).absolutePath() + QStringLiteral("/mtool_recordings");
    } else {
        const QString baseDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        m_registryPath = baseDir + QStringLiteral("/mtool_imports.json");
        m_recordingsDir = baseDir + QStringLiteral("/mtool_recordings");
    }
}

QString MToolTranslationStore::normalizeGameDir(const QString &gameDir)
{
    QString norm = QDir::cleanPath(gameDir).replace(QLatin1Char('\\'), QLatin1Char('/')).toLower();
    while (norm.size() > 3 && norm.endsWith(QLatin1Char('/')))
        norm.chop(1);
    return norm;
}

QString MToolTranslationStore::gameDirHash(const QString &gameDir)
{
    const QString norm = normalizeGameDir(gameDir);
    if (norm.isEmpty())
        return {};
    return QString::fromLatin1(
        QCryptographicHash::hash(norm.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

MToolLoadResult MToolTranslationStore::loadFiles(const QStringList &jsonPaths, const QString &ndjsonJournalPath)
{
    QElapsedTimer timer;
    timer.start();

    MToolLoadResult result;
    result.dictionary = std::make_shared<MToolDictionary>();

    qint64 totalBytes = 0;
    for (const QString &path : jsonPaths) {
        const QFileInfo fi(path);
        if (fi.exists() && fi.isFile())
            totalBytes += fi.size();
    }
    if (totalBytes > 4096)
        result.dictionary->reserve(static_cast<size_t>(totalBytes / 128));

    QStringList errors;
    std::vector<char> ioBuf(256 * 1024);

    for (const QString &path : jsonPaths) {
        if (path.trimmed().isEmpty())
            continue;
        std::ifstream ifs;
        ifs.rdbuf()->pubsetbuf(ioBuf.data(), static_cast<std::streamsize>(ioBuf.size()));
        ifs.open(std::filesystem::path(path.toStdWString()), std::ios::binary);
        if (!ifs.is_open()) {
            errors << QStringLiteral("Failed to open %1").arg(path);
            continue;
        }

        // Skip UTF-8 BOM (EF BB BF) if present
        char bom[3] = {0, 0, 0};
        ifs.read(bom, 3);
        if (ifs.gcount() != 3
            || static_cast<unsigned char>(bom[0]) != 0xEF
            || static_cast<unsigned char>(bom[1]) != 0xBB
            || static_cast<unsigned char>(bom[2]) != 0xBF) {
            ifs.clear();
            ifs.seekg(0, std::ios::beg);
        }

        MToolSaxConsumer sax(*result.dictionary);
        bool ok = false;
        try {
            ok = nlohmann::json::sax_parse(ifs, &sax);
        } catch (const std::exception &ex) {
            errors << QStringLiteral("%1: %2").arg(path, QString::fromUtf8(ex.what()));
            continue;
        }
        result.skippedUntranslated += sax.skippedUntranslated();
        if (!ok) {
            errors << QStringLiteral("%1: %2").arg(path, sax.error().isEmpty() ? QStringLiteral("JSON parse error") : sax.error());
            continue;
        }
        if (!sax.sawRootObject()) {
            errors << QStringLiteral("%1: expected top-level JSON object").arg(path);
            continue;
        }
        ++result.loadedFiles;
    }

    replayNdjsonJournal(ndjsonJournalPath, *result.dictionary, result.skippedUntranslated);

    result.entryCount = result.dictionary->size();
    result.elapsedMs = timer.elapsed();
    if (!errors.isEmpty())
        result.error = errors.join(QStringLiteral("; "));
    return result;
}

void MToolTranslationStore::loadRegistry()
{
    std::lock_guard<std::mutex> lock(m_registryMutex);
    m_registry.clear();

    QFile f(m_registryPath);
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return;
    const QJsonObject root = doc.object();
    for (auto it = root.begin(); it != root.end(); ++it) {
        if (!it.value().isObject())
            continue;
        const QJsonObject obj = it.value().toObject();
        GameEntry entry;
        entry.gameDir = obj.value(QStringLiteral("gameDir")).toString();
        entry.recordingEnabled = obj.value(QStringLiteral("recordingEnabled")).toBool(false);
        const QJsonArray files = obj.value(QStringLiteral("importFiles")).toArray();
        for (const QJsonValue &v : files) {
            const QString p = v.toString().trimmed();
            if (!p.isEmpty())
                entry.importFiles.append(p);
        }
        m_registry[it.key().toStdString()] = std::move(entry);
    }
}

bool MToolTranslationStore::saveRegistryLocked(QString *errorOut) const
{
    const QFileInfo fi(m_registryPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut)
            *errorOut = QStringLiteral("Failed to create registry directory: %1").arg(fi.absolutePath());
        return false;
    }

    QJsonObject root;
    for (const auto &kv : m_registry) {
        QJsonObject obj;
        obj.insert(QStringLiteral("gameDir"), kv.second.gameDir);
        QJsonArray files;
        for (const QString &p : kv.second.importFiles)
            files.append(p);
        obj.insert(QStringLiteral("importFiles"), files);
        obj.insert(QStringLiteral("recordingEnabled"), kv.second.recordingEnabled);
        root.insert(QString::fromStdString(kv.first), obj);
    }

    QSaveFile out(m_registryPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut)
            *errorOut = out.errorString();
        return false;
    }
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (out.write(payload) != payload.size() || !out.commit()) {
        if (errorOut)
            *errorOut = out.errorString();
        return false;
    }
    return true;
}

QStringList MToolTranslationStore::gameImportFiles(const QString &gameDir) const
{
    const QString hash = gameDirHash(gameDir);
    if (hash.isEmpty())
        return {};
    std::lock_guard<std::mutex> lock(m_registryMutex);
    const auto it = m_registry.find(hash.toStdString());
    return it == m_registry.end() ? QStringList{} : it->second.importFiles;
}

bool MToolTranslationStore::setGameImportFiles(const QString &gameDir, const QStringList &paths, QString *errorOut)
{
    const QString hash = gameDirHash(gameDir);
    if (hash.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Game directory is empty");
        return false;
    }

    QStringList cleaned;
    for (const QString &raw : paths) {
        const QString p = raw.trimmed();
        if (!p.isEmpty() && !cleaned.contains(p))
            cleaned.append(p);
    }

    std::lock_guard<std::mutex> lock(m_registryMutex);
    auto &entry = m_registry[hash.toStdString()];
    entry.gameDir = gameDir;
    entry.importFiles = std::move(cleaned);
    return saveRegistryLocked(errorOut);
}

void MToolTranslationStore::clearGameImportFiles(const QString &gameDir)
{
    const QString hash = gameDirHash(gameDir);
    if (hash.isEmpty())
        return;
    ++m_loadGeneration;
    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        auto it = m_registry.find(hash.toStdString());
        if (it != m_registry.end()) {
            it->second.importFiles.clear();
            if (!it->second.recordingEnabled)
                m_registry.erase(it);
            saveRegistryLocked(nullptr);
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        if (m_activeGameHash == hash)
            m_activeDict.reset();
    }
}

QString MToolTranslationStore::recordingJournalPath(const QString &gameDir) const
{
    const QString hash = gameDirHash(gameDir);
    if (hash.isEmpty())
        return {};
    return m_recordingsDir + QLatin1Char('/') + hash + QStringLiteral(".ndjson");
}

bool MToolTranslationStore::isRecordingEnabled(const QString &gameDir) const
{
    const QString hash = gameDirHash(gameDir);
    if (hash.isEmpty())
        return false;
    std::lock_guard<std::mutex> lock(m_registryMutex);
    const auto it = m_registry.find(hash.toStdString());
    return it != m_registry.end() && it->second.recordingEnabled;
}

void MToolTranslationStore::setRecordingEnabled(const QString &gameDir, bool enabled)
{
    const QString hash = gameDirHash(gameDir);
    if (hash.isEmpty())
        return;
    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        auto &entry = m_registry[hash.toStdString()];
        entry.gameDir = gameDir;
        entry.recordingEnabled = enabled;
        if (!enabled && entry.importFiles.isEmpty())
            m_registry.erase(hash.toStdString());
        saveRegistryLocked(nullptr);
    }
    {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        if (m_activeGameHash == hash)
            m_activeRecordingEnabled = enabled;
    }
}

void MToolTranslationStore::pruneFinishedLoadsLocked()
{
    m_loadFutures.erase(
        std::remove_if(m_loadFutures.begin(), m_loadFutures.end(),
                       [](const QFuture<void> &f) { return f.isFinished(); }),
        m_loadFutures.end());
}

void MToolTranslationStore::loadForGameAsync(const QString &gameDir)
{
    const quint64 gen = ++m_loadGeneration;
    const QStringList paths = gameImportFiles(gameDir);
    const QString journal = recordingJournalPath(gameDir);

    QFuture<void> fut = QtConcurrent::run([this, gen, gameDir, paths, journal]() {
        if (m_loadGeneration.load() != gen)
            return;
        MToolLoadResult res = loadFiles(paths, journal);
        if (m_loadGeneration.load() != gen)
            return;
        QMetaObject::invokeMethod(
            this,
            [this, gen, gameDir, res = std::move(res)]() mutable {
                if (m_loadGeneration.load() != gen)
                    return;
                emit dictionaryReady(gameDir, res.dictionary, static_cast<quint64>(res.entryCount), res.error);
            },
            Qt::QueuedConnection);
    });

    std::lock_guard<std::mutex> lock(m_loadFuturesMutex);
    pruneFinishedLoadsLocked();
    m_loadFutures.push_back(std::move(fut));
}

void MToolTranslationStore::setActiveGame(const QString &gameDir, std::shared_ptr<MToolDictionary> dict, bool recordingEnabled)
{
    const QString hash = gameDirHash(gameDir);
    const QString journal = recordingJournalPath(gameDir);
    std::lock_guard<std::mutex> lock(m_recordMutex);
    if (m_activeGameHash != hash) {
        m_recordedCount.store(0, std::memory_order_relaxed);
    }
    m_activeGameHash = hash;
    m_activeJournalPath = journal;
    m_activeDict = std::move(dict);
    m_activeRecordingEnabled = recordingEnabled;
}

bool MToolTranslationStore::recordTranslation(const QString &source, const QString &translated)
{
    const QByteArray srcUtf8 = source.toUtf8();
    const QByteArray dstUtf8 = translated.toUtf8();
    return recordTranslationUtf8(std::string(srcUtf8.constData(), static_cast<size_t>(srcUtf8.size())),
                                 std::string(dstUtf8.constData(), static_cast<size_t>(dstUtf8.size())));
}

bool MToolTranslationStore::recordTranslationUtf8(const std::string &source, const std::string &translated)
{
    if (source.empty() || translated.empty() || source == translated)
        return false;

    std::shared_ptr<MToolDictionary> dict;
    QString journalPath;
    {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        if (!m_activeRecordingEnabled || m_activeJournalPath.isEmpty())
            return false;
        dict = m_activeDict;
        journalPath = m_activeJournalPath;
    }

    if (dict && !dict->insertOrUpdateIfChanged(source, translated))
        return false;

    quint64 nextCount = 0;
    {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        if (m_writerStop)
            return false;
        m_recordQueue.push_back(PendingRecord{std::move(journalPath), source, translated});
        nextCount = m_recordedCount.fetch_add(1, std::memory_order_relaxed) + 1;
        ensureWriterStartedLocked();
    }
    m_recordCv.notify_one();
    QMetaObject::invokeMethod(
        this,
        [this, nextCount]() { emit recordedCountChanged(nextCount); },
        Qt::QueuedConnection);
    return true;
}

void MToolTranslationStore::ensureWriterStartedLocked()
{
    if (!m_writerThread.joinable()) {
        m_writerThread = std::thread([this]() { writerLoop(); });
    }
}

void MToolTranslationStore::writerLoop()
{
    for (;;) {
        std::deque<PendingRecord> batch;
        {
            std::unique_lock<std::mutex> lock(m_recordMutex);
            m_recordCv.wait(lock, [this]() { return m_writerStop || !m_recordQueue.empty(); });
            if (m_recordQueue.empty()) {
                if (m_writerStop)
                    break;
                continue;
            }
            batch.swap(m_recordQueue);
            m_writerBusy = true;
        }

        std::ofstream out;
        QString openPath;
        for (const auto &rec : batch) {
            if (rec.journalPath != openPath) {
                if (out.is_open()) {
                    out.flush();
                    out.close();
                }
                openPath = rec.journalPath;
                QDir().mkpath(QFileInfo(openPath).absolutePath());
                out.open(std::filesystem::path(openPath.toStdWString()), std::ios::binary | std::ios::app);
            }
            if (out.is_open()) {
                const nlohmann::json lineObj = {{"k", rec.key}, {"v", rec.value}};
                const std::string line = lineObj.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
                out.write(line.data(), static_cast<std::streamsize>(line.size()));
                out.put('\n');
            }
        }
        if (out.is_open()) {
            out.flush();
            out.close();
        }

        {
            std::lock_guard<std::mutex> lock(m_recordMutex);
            m_writerBusy = false;
            if (m_recordQueue.empty())
                m_flushCv.notify_all();
        }
    }
}

void MToolTranslationStore::flushRecordingSync() const
{
    std::unique_lock<std::mutex> lock(m_recordMutex);
    m_flushCv.wait(lock, [this]() { return m_recordQueue.empty() && !m_writerBusy; });
}

bool MToolTranslationStore::exportMergedJson(const QString &gameDir, const QString &destJsonPath,
                                             QString *errorOut, int *exportedCount) const
{
    if (exportedCount)
        *exportedCount = 0;
    if (destJsonPath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Destination JSON path is empty");
        return false;
    }

    flushRecordingSync();

    const QString hash = gameDirHash(gameDir);
    const QStringList importFiles = gameImportFiles(gameDir);
    const QString journalPath = recordingJournalPath(gameDir);

    MToolLoadResult merged = loadFiles(importFiles);
    if (!merged.dictionary)
        merged.dictionary = std::make_shared<MToolDictionary>();

    // Overlay active in-memory dictionary if it belongs to the same game
    std::shared_ptr<MToolDictionary> activeDict;
    {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        if (!hash.isEmpty() && m_activeGameHash == hash)
            activeDict = m_activeDict;
    }
    if (activeDict) {
        activeDict->forEachEntry([&](const std::string &k, const std::string &v) {
            merged.dictionary->insertOrUpdate(k, v);
        });
    }

    // Replay journal last so recorded translations always win
    size_t skipped = 0;
    replayNdjsonJournal(journalPath, *merged.dictionary, skipped);

    const QFileInfo destFi(destJsonPath);
    if (!QDir().mkpath(destFi.absolutePath())) {
        if (errorOut)
            *errorOut = QStringLiteral("Failed to create export directory: %1").arg(destFi.absolutePath());
        return false;
    }

    QSaveFile out(destJsonPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut)
            *errorOut = out.errorString();
        return false;
    }

    std::string buf;
    buf.reserve(64 * 1024);
    buf.append("{");
    bool first = true;
    int count = 0;
    bool writeFailed = false;

    auto flushBuf = [&]() {
        if (buf.empty() || writeFailed)
            return;
        if (out.write(buf.data(), static_cast<qint64>(buf.size())) != static_cast<qint64>(buf.size()))
            writeFailed = true;
        buf.clear();
    };

    merged.dictionary->forEachEntry([&](const std::string &k, const std::string &v) {
        if (writeFailed)
            return;
        buf.append(first ? "\n  " : ",\n  ");
        first = false;
        buf.append(nlohmann::json(k).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
        buf.append(": ");
        buf.append(nlohmann::json(v).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
        ++count;
        if (buf.size() >= 60 * 1024)
            flushBuf();
    });

    buf.append(first ? "}\n" : "\n}\n");
    flushBuf();

    if (writeFailed || !out.commit()) {
        if (errorOut)
            *errorOut = out.errorString();
        return false;
    }
    if (exportedCount)
        *exportedCount = count;
    return true;
}

bool MToolTranslationStore::syncToXuatTranslationFile(const QString &gameDir, const QString &targetLang,
                                                      const std::shared_ptr<const MToolDictionary> &dict,
                                                      QString *errorOut)
{
    if (gameDir.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Game directory is empty");
        return false;
    }

    const QString lang = targetLang.trimmed().isEmpty() ? QStringLiteral("zh-CN") : targetLang.trimmed();
    const QString textDir = gameDir + QStringLiteral("/BepInEx/Translation/") + lang + QStringLiteral("/Text");
    const QString filePath = textDir + QStringLiteral("/_MToolImportedTranslations.txt");

    if (!dict || dict->size() == 0) {
        if (!QFileInfo::exists(filePath))
            return true;
        if (!deployment::backupPaths(gameDir, {filePath}, errorOut))
            return false;
        if (!QFile::remove(filePath)) {
            if (errorOut)
                *errorOut = QStringLiteral("Failed to remove %1").arg(filePath);
            return false;
        }
        return true;
    }

    if (!deployment::backupPaths(gameDir, {filePath}, errorOut))
        return false;
    if (!QDir().mkpath(textDir)) {
        if (errorOut)
            *errorOut = QStringLiteral("Failed to create XUAT translation directory: %1").arg(textDir);
        return false;
    }

    QSaveFile out(filePath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut)
            *errorOut = out.errorString();
        return false;
    }

    std::string buf;
    buf.reserve(64 * 1024);
    buf.append("// Generated by anonGameTools from imported MTool JSON\n");
    bool writeFailed = false;

    auto flushBuf = [&]() {
        if (buf.empty() || writeFailed)
            return;
        if (out.write(buf.data(), static_cast<qint64>(buf.size())) != static_cast<qint64>(buf.size()))
            writeFailed = true;
        buf.clear();
    };

    dict->forEachEntry([&](const std::string &k, const std::string &v) {
        if (writeFailed)
            return;
        appendXuatEscaped(buf, k);
        buf.push_back('=');
        appendXuatEscaped(buf, v);
        buf.push_back('\n');
        if (buf.size() >= 60 * 1024)
            flushBuf();
    });

    flushBuf();
    if (writeFailed || !out.commit()) {
        if (errorOut)
            *errorOut = out.errorString();
        return false;
    }
    return true;
}
