#pragma once

#include <QHash>
#include <QString>
#include <QVector>
#include <cstdint>
#include <vector>

namespace parsers::rgss {

struct Entry {
    QString path; // Normalized forward-slash path (e.g. "Data/System.rvdata2")
    uint64_t offset = 0;
    uint32_t size = 0;
    uint32_t key = 0;
};

// Read-only extractor for standard RPG Maker RGSSAD v1 / RGSS2A / RGSS3A archives.
class RgssArchive {
public:
    bool open(const QString &archivePath, QString *errorOut = nullptr);
    bool isOpen() const { return !m_archivePath.isEmpty() && m_version > 0; }
    int version() const { return m_version; }
    const QVector<Entry> &entries() const { return m_entries; }

    bool extractEntry(const Entry &entry, std::vector<uint8_t> &outBytes, QString *errorOut = nullptr) const;
    bool extractByPath(const QString &normalizedPath, std::vector<uint8_t> &outBytes, QString *errorOut = nullptr) const;

private:
    QString m_archivePath;
    uint64_t m_fileSize = 0;
    int m_version = 0;
    QVector<Entry> m_entries;
    QHash<QString, int> m_indexByLowerPath;
};

} // namespace parsers::rgss
