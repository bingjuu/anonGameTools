#include "detail/MToolTranslationStoreInternal.h"

#include "json.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QStandardPaths>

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

MToolDictionary::EntryList MToolDictionary::snapshotEntries() const
{
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    EntryList snap;
    snap.reserve(m_exact.size());
    for (const auto &kv : m_exact)
        snap.emplace_back(kv.first, kv.second);
    return snap;
}

void MToolDictionary::forEachEntry(const std::function<void(const std::string &, const std::string &)> &fn) const
{
    if (!fn)
        return;
    const EntryList snap = snapshotEntries();
    for (const auto &kv : snap)
        fn(kv.first, kv.second);
}

void MToolDictionary::debugHashStats(double *loadFactorOut, size_t *maxBucketDepthOut) const
{
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    if (loadFactorOut)
        *loadFactorOut = static_cast<double>(m_exact.load_factor());
    if (maxBucketDepthOut) {
        size_t maxDepth = 0;
        const size_t nb = m_exact.bucket_count();
        for (size_t i = 0; i < nb; ++i) {
            const size_t sz = m_exact.bucket_size(i);
            if (sz > maxDepth)
                maxDepth = sz;
        }
        *maxBucketDepthOut = maxDepth;
    }
}

size_t MToolDictionary::bucketDepthForUtf8(const std::string &source) const
{
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    if (m_exact.bucket_count() == 0)
        return 0;
    return m_exact.bucket_size(m_exact.bucket(source));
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

    mtool_detail::replayNdjsonJournal(ndjsonJournalPath, *result.dictionary, result.skippedUntranslated);

    result.entryCount = result.dictionary->size();
    result.elapsedMs = timer.elapsed();
    if (!errors.isEmpty())
        result.error = errors.join(QStringLiteral("; "));
    return result;
}
