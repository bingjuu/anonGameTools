#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QVector>

#include <atomic>
#include <cstdint>

namespace parsers::godot {

enum class PckStatus : uint8_t {
    Ok = 0,
    IoError,
    InvalidMagic,
    EncryptedDirectory,
    UnsupportedVersion,
    CorruptArchive,
    Cancelled
};

struct PckHeader {
    uint32_t formatVersion = 0;
    uint32_t engineMajor = 0;
    uint32_t engineMinor = 0;
    uint32_t enginePatch = 0;
    uint32_t flags = 0;
    uint64_t fileBase = 0;
    uint64_t directoryOffset = 0;
    uint64_t embeddedStartOffset = 0;
    bool isEmbeddedExe = false;
};

struct PckEntry {
    QString resPath;        // Normalized relative path (stripped trailing NULs, '/' separators)
    QByteArray rawPath;     // Exact original UTF-8 path (without trailing NUL padding) for rebuild
    uint64_t offset = 0;    // Effective absolute byte offset in the file
    uint64_t size = 0;      // Entry payload size in bytes
    QByteArray md5;         // 16-byte MD5 digest
    uint32_t flags = 0;     // Per-file entry flags (fmtVer >= 2)
};

class GodotPck {
public:
    static PckStatus open(const QString &path, GodotPck &out, QString *errorOut = nullptr);

    const PckHeader &header() const { return m_header; }
    const QVector<PckEntry> &entries() const { return m_entries; }
    const QString &filePath() const { return m_filePath; }

    PckStatus readEntry(const PckEntry &entry, QByteArray &outBytes, QString *errorOut = nullptr) const;

    static PckStatus rebuildWithReplacements(const QString &srcPckPath,
                                             const QString &destPckPath,
                                             const QHash<QString, QByteArray> &replacements,
                                             const std::atomic<bool> &cancelFlag,
                                             QString *errorOut = nullptr);

private:
    QString m_filePath;
    PckHeader m_header;
    QVector<PckEntry> m_entries;
};

} // namespace parsers::godot
