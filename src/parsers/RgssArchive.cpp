#include "parsers/RgssArchive.h"

#include <QFile>
#include <cstring>

namespace parsers::rgss {
namespace {

constexpr uint32_t kMaxEntries = 200000;
constexpr uint32_t kMaxNameLen = 4096;
constexpr uint32_t kMaxExtractBytes = 128u * 1024u * 1024u;

bool readU32LE(QFile &f, uint32_t &out)
{
    uint8_t b[4] = {};
    if (f.read(reinterpret_cast<char *>(b), 4) != 4) return false;
    out = uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
    return true;
}

QString normalizeEntryPath(const QString &raw)
{
    QString p = raw;
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    for (;;) {
        if (p.startsWith(QLatin1String("./"))) {
            p.remove(0, 2);
        } else if (p.startsWith(QLatin1Char('/'))) {
            p.remove(0, 1);
        } else {
            break;
        }
    }
    return p;
}

void decryptPayload(std::vector<uint8_t> &buf, uint32_t initialKey)
{
    uint32_t k = initialKey;
    for (size_t i = 0; i < buf.size(); ++i) {
        buf[i] ^= static_cast<uint8_t>((k >> (8 * (i & 3))) & 0xFF);
        if ((i & 3) == 3) {
            k = k * 7u + 3u;
        }
    }
}

} // namespace

bool RgssArchive::open(const QString &archivePath, QString *errorOut)
{
    m_archivePath.clear();
    m_fileSize = 0;
    m_version = 0;
    m_entries.clear();
    m_indexByLowerPath.clear();

    QFile f(archivePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open RGSS archive: %1").arg(archivePath);
        return false;
    }
    const qint64 signedSize = f.size();
    if (signedSize < 12) {
        if (errorOut) *errorOut = QStringLiteral("RGSS archive too small");
        return false;
    }
    m_fileSize = static_cast<uint64_t>(signedSize);

    char hdr[8] = {};
    if (f.read(hdr, 8) != 8 || std::memcmp(hdr, "RGSSAD\0", 7) != 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid or custom-encrypted RGSS archive magic");
        return false;
    }

    const uint8_t ver = static_cast<uint8_t>(hdr[7]);
    if (ver != 1 && ver != 3) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported RGSS archive version: %1").arg(int(ver));
        return false;
    }

    if (ver == 3) {
        uint32_t seed = 0;
        if (!readU32LE(f, seed)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated RGSS3A header seed");
            return false;
        }
        const uint32_t key = seed * 9u + 3u;
        while (!f.atEnd()) {
            uint32_t off = 0, sz = 0, ekey = 0, nameLen = 0;
            if (!readU32LE(f, off) || !readU32LE(f, sz) || !readU32LE(f, ekey) || !readU32LE(f, nameLen)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated RGSS3A directory entry");
                return false;
            }
            off ^= key;
            if (off == 0) {
                break; // end of table
            }
            sz ^= key;
            ekey ^= key;
            nameLen ^= key;
            if (nameLen == 0 || nameLen > kMaxNameLen) {
                if (errorOut) *errorOut = QStringLiteral("Invalid RGSS3A entry name length (possible custom encryption)");
                return false;
            }
            if (uint64_t(off) >= m_fileSize || uint64_t(off) + uint64_t(sz) > m_fileSize) {
                if (errorOut) *errorOut = QStringLiteral("RGSS3A entry bounds exceed archive file size");
                return false;
            }
            QByteArray rawName = f.read(nameLen);
            if (static_cast<uint32_t>(rawName.size()) != nameLen) {
                if (errorOut) *errorOut = QStringLiteral("Truncated RGSS3A entry filename");
                return false;
            }
            for (uint32_t i = 0; i < nameLen; ++i) {
                rawName[int(i)] = char(static_cast<uint8_t>(rawName[int(i)])
                                       ^ static_cast<uint8_t>((key >> (8 * (i & 3))) & 0xFF));
            }
            if (rawName.contains('\0')) {
                if (errorOut) *errorOut = QStringLiteral("Invalid embedded NUL in RGSS3A entry filename");
                return false;
            }
            Entry e;
            e.path = normalizeEntryPath(QString::fromUtf8(rawName));
            e.offset = off;
            e.size = sz;
            e.key = ekey;
            if (m_entries.size() >= int(kMaxEntries)) {
                if (errorOut) *errorOut = QStringLiteral("RGSS3A entry count cap exceeded");
                return false;
            }
            m_indexByLowerPath.insert(e.path.toLower(), m_entries.size());
            m_entries.push_back(std::move(e));
        }
    } else {
        // RGSSAD v1 (RPG Maker XP & VX)
        uint32_t key = 0xDEADCAFEu;
        while (static_cast<uint64_t>(f.pos()) < m_fileSize) {
            uint32_t nameLen = 0;
            if (!readU32LE(f, nameLen)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated RGSSAD v1 entry header");
                return false;
            }
            nameLen ^= key;
            key = key * 7u + 3u;
            if (nameLen == 0 || nameLen > kMaxNameLen) {
                if (errorOut) *errorOut = QStringLiteral("Invalid RGSSAD v1 filename length (possible custom encryption)");
                return false;
            }
            QByteArray rawName = f.read(nameLen);
            if (static_cast<uint32_t>(rawName.size()) != nameLen) {
                if (errorOut) *errorOut = QStringLiteral("Truncated RGSSAD v1 filename");
                return false;
            }
            for (uint32_t i = 0; i < nameLen; ++i) {
                rawName[int(i)] = char(static_cast<uint8_t>(rawName[int(i)]) ^ static_cast<uint8_t>(key & 0xFF));
                key = key * 7u + 3u;
            }
            if (rawName.contains('\0')) {
                if (errorOut) *errorOut = QStringLiteral("Invalid embedded NUL in RGSSAD v1 entry filename");
                return false;
            }
            uint32_t sz = 0;
            if (!readU32LE(f, sz)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated RGSSAD v1 data size");
                return false;
            }
            sz ^= key;
            key = key * 7u + 3u;
            const uint64_t dataPos = static_cast<uint64_t>(f.pos());
            if (dataPos + uint64_t(sz) > m_fileSize) {
                if (errorOut) *errorOut = QStringLiteral("RGSSAD v1 entry data exceeds file size");
                return false;
            }
            Entry e;
            e.path = normalizeEntryPath(QString::fromUtf8(rawName));
            e.offset = dataPos;
            e.size = sz;
            e.key = key;
            if (m_entries.size() >= int(kMaxEntries)) {
                if (errorOut) *errorOut = QStringLiteral("RGSSAD v1 entry count cap exceeded");
                return false;
            }
            m_indexByLowerPath.insert(e.path.toLower(), m_entries.size());
            m_entries.push_back(std::move(e));
            if (!f.seek(static_cast<qint64>(dataPos + sz))) {
                if (errorOut) *errorOut = QStringLiteral("Failed to seek past RGSSAD v1 entry");
                return false;
            }
        }
    }

    m_archivePath = archivePath;
    m_version = int(ver);
    return true;
}

bool RgssArchive::extractEntry(const Entry &entry, std::vector<uint8_t> &outBytes, QString *errorOut) const
{
    outBytes.clear();
    if (!isOpen()) {
        if (errorOut) *errorOut = QStringLiteral("RGSS archive is not open");
        return false;
    }
    if (entry.size > kMaxExtractBytes) {
        if (errorOut) *errorOut = QStringLiteral("RGSS entry exceeds single-file extraction cap");
        return false;
    }
    if (entry.offset > m_fileSize || entry.offset + uint64_t(entry.size) > m_fileSize) {
        if (errorOut) *errorOut = QStringLiteral("RGSS entry offset/size out of bounds");
        return false;
    }
    QFile f(m_archivePath);
    if (!f.open(QIODevice::ReadOnly) || !f.seek(static_cast<qint64>(entry.offset))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to seek RGSS archive for extraction");
        return false;
    }
    outBytes.resize(entry.size);
    if (entry.size > 0) {
        const qint64 got = f.read(reinterpret_cast<char *>(outBytes.data()), entry.size);
        if (got != static_cast<qint64>(entry.size)) {
            outBytes.clear();
            if (errorOut) *errorOut = QStringLiteral("Short read extracting RGSS entry");
            return false;
        }
        decryptPayload(outBytes, entry.key);
    }
    return true;
}

bool RgssArchive::extractByPath(const QString &normalizedPath, std::vector<uint8_t> &outBytes, QString *errorOut) const
{
    const QString key = normalizeEntryPath(normalizedPath).toLower();
    const auto it = m_indexByLowerPath.constFind(key);
    if (it == m_indexByLowerPath.constEnd()) {
        if (errorOut) *errorOut = QStringLiteral("RGSS archive entry not found: %1").arg(normalizedPath);
        return false;
    }
    return extractEntry(m_entries[it.value()], outBytes, errorOut);
}

} // namespace parsers::rgss
