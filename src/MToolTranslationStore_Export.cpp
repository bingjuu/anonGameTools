#include "MToolTranslationStoreInternal.h"

#include "Deployment.h"
#include "json.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QSaveFile>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace mtool_detail {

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

} // namespace mtool_detail

namespace {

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

    {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        if (m_writerStop)
            return false;
        m_recordQueue.push_back(PendingRecord{std::move(journalPath), source, translated});
        m_recordedCount.fetch_add(1, std::memory_order_relaxed);
        ensureWriterStartedLocked();
    }
    m_recordCv.notify_one();
    if (!m_recordedNotifyPending.exchange(true, std::memory_order_acq_rel)) {
        QMetaObject::invokeMethod(
            this,
            [this]() {
                m_recordedNotifyPending.exchange(false, std::memory_order_seq_cst);
                emit recordedCountChanged(m_recordedCount.load(std::memory_order_acquire));
            },
            Qt::QueuedConnection);
    }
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
    mtool_detail::replayNdjsonJournal(journalPath, *merged.dictionary, skipped);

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
