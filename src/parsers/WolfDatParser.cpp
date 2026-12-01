#include "WolfDatParser.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace parsers::wolf {
namespace {

constexpr uint32_t kMaxTypes = 4096;
constexpr uint32_t kMaxFields = 4096;
constexpr uint32_t kMaxRows = 200000;
constexpr size_t kMaxTotalRows = 250000;
constexpr size_t kMaxZeroFieldRowsDefault = 8192;
constexpr uint32_t kMaxEvents = 200000;
constexpr uint32_t kMaxStringBytes = 4u * 1024u * 1024u;
constexpr qint64 kMaxFileBytes = 128LL * 1024LL * 1024LL;

bool isValidUtf8Bytes(const char *data, size_t n)
{
    const auto *s = reinterpret_cast<const uint8_t *>(data);
    size_t i = 0;
    while (i < n) {
        const uint8_t c = s[i];
        if (c < 0x80) {
            ++i;
        } else if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= n || (s[i + 1] & 0xC0) != 0x80 || c < 0xC2) return false;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= n || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80) return false;
            if (c == 0xE0 && s[i + 1] < 0xA0) return false;
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= n || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80 || (s[i + 3] & 0xC0) != 0x80) return false;
            if (c > 0xF4 || (c == 0xF0 && s[i + 1] < 0x90) || (c == 0xF4 && s[i + 1] > 0x8F)) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

QString decodeWolfText(const char *data, size_t len, bool preferUtf8)
{
    while (len > 0 && data[len - 1] == '\0') --len;
    if (len == 0) return {};
    if (preferUtf8 && isValidUtf8Bytes(data, len)) {
        return QString::fromUtf8(data, static_cast<int>(len));
    }
    if (!preferUtf8 && isValidUtf8Bytes(data, len)) {
        // Pure ASCII or unambiguous UTF-8
        bool hasHigh = false;
        for (size_t i = 0; i < len; ++i) {
            if (static_cast<uint8_t>(data[i]) >= 0x80) {
                hasHigh = true;
                break;
            }
        }
        if (!hasHigh) return QString::fromUtf8(data, static_cast<int>(len));
    }
#ifdef _WIN32
    const int wlen = MultiByteToWideChar(932, 0, data, static_cast<int>(len), nullptr, 0);
    if (wlen > 0) {
        QString out(wlen, Qt::Uninitialized);
        MultiByteToWideChar(932, 0, data, static_cast<int>(len),
                            reinterpret_cast<LPWSTR>(out.data()), wlen);
        return out;
    }
#endif
    return QString::fromUtf8(data, static_cast<int>(len));
}

struct BinCursor {
    const uint8_t *data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    bool preferUtf8 = true;

    size_t remaining() const { return pos <= size ? (size - pos) : 0; }

    bool skip(size_t n)
    {
        if (n > remaining()) return false;
        pos += n;
        return true;
    }

    bool readU8(uint8_t &out)
    {
        if (remaining() < 1) return false;
        out = data[pos++];
        return true;
    }

    bool readU32(uint32_t &out)
    {
        if (remaining() < 4) return false;
        out = uint32_t(data[pos])
            | (uint32_t(data[pos + 1]) << 8)
            | (uint32_t(data[pos + 2]) << 16)
            | (uint32_t(data[pos + 3]) << 24);
        pos += 4;
        return true;
    }

    bool readI32(int32_t &out)
    {
        uint32_t u = 0;
        if (!readU32(u)) return false;
        out = static_cast<int32_t>(u);
        return true;
    }

    bool readString(QString &out)
    {
        uint32_t len = 0;
        if (!readU32(len)) return false;
        if (len > kMaxStringBytes || len > remaining()) return false;
        out = decodeWolfText(reinterpret_cast<const char *>(data + pos), len, preferUtf8);
        pos += len;
        return true;
    }

    bool skipString()
    {
        uint32_t len = 0;
        if (!readU32(len)) return false;
        if (len > kMaxStringBytes || len > remaining()) return false;
        pos += len;
        return true;
    }
};

struct ProjectTypeMeta {
    QString name;
    QString description;
    QStringList fieldNames;
    QStringList dataNames;
};

bool parseProjectFile(const QString &projectPath, bool preferUtf8, QVector<ProjectTypeMeta> &outMeta)
{
    outMeta.clear();
    QFile f(projectPath);
    if (!f.open(QIODevice::ReadOnly)) return false;
    if (f.size() > kMaxFileBytes) return false;
    const QByteArray bytes = f.readAll();
    if (bytes.size() < 4) return false;

    BinCursor cur{reinterpret_cast<const uint8_t *>(bytes.constData()), static_cast<size_t>(bytes.size()), 0, preferUtf8};
    uint32_t typeCount = 0;
    if (!cur.readU32(typeCount) || typeCount > kMaxTypes) return false;

    outMeta.reserve(int(std::min<uint32_t>(typeCount, 1024)));
    size_t totalNames = 0;
    for (uint32_t t = 0; t < typeCount; ++t) {
        ProjectTypeMeta meta;
        if (!cur.readString(meta.name)) return false;

        uint32_t fieldCount = 0;
        if (!cur.readU32(fieldCount) || fieldCount > kMaxFields || size_t(fieldCount) * 4 > cur.remaining()) return false;
        meta.fieldNames.reserve(int(std::min<uint32_t>(fieldCount, 1024)));
        for (uint32_t i = 0; i < fieldCount; ++i) {
            QString fn;
            if (!cur.readString(fn)) return false;
            meta.fieldNames.push_back(std::move(fn));
        }

        uint32_t dataCount = 0;
        if (!cur.readU32(dataCount) || dataCount > kMaxRows || size_t(dataCount) * 4 > cur.remaining()
            || totalNames + dataCount > kMaxTotalRows) {
            return false;
        }
        totalNames += dataCount;
        meta.dataNames.reserve(int(std::min<uint32_t>(dataCount, 4096)));
        for (uint32_t i = 0; i < dataCount; ++i) {
            QString dn;
            if (!cur.readString(dn)) return false;
            meta.dataNames.push_back(std::move(dn));
        }

        if (!cur.readString(meta.description)) return false;

        // Special field settings (5 sections in WOLF .project)
        uint32_t sc1 = 0;
        if (!cur.readU32(sc1) || !cur.skip(sc1)) return false;

        uint32_t sc2 = 0;
        if (!cur.readU32(sc2) || sc2 > kMaxFields) return false;
        for (uint32_t i = 0; i < sc2; ++i) {
            if (!cur.skipString()) return false;
        }

        uint32_t sc3 = 0;
        if (!cur.readU32(sc3) || sc3 > kMaxFields) return false;
        for (uint32_t i = 0; i < sc3; ++i) {
            uint32_t sub = 0;
            if (!cur.readU32(sub) || sub > kMaxFields) return false;
            for (uint32_t j = 0; j < sub; ++j) {
                if (!cur.skipString()) return false;
            }
        }

        uint32_t sc4 = 0;
        if (!cur.readU32(sc4) || sc4 > kMaxFields) return false;
        for (uint32_t i = 0; i < sc4; ++i) {
            uint32_t sub = 0;
            if (!cur.readU32(sub) || sub > kMaxFields || !cur.skip(size_t(sub) * 4)) return false;
        }

        uint32_t sc5 = 0;
        if (!cur.readU32(sc5) || sc5 > kMaxFields || !cur.skip(size_t(sc5) * 4)) return false;

        outMeta.push_back(std::move(meta));
    }
    return true;
}

} // namespace

bool parseDatabaseFile(const QString &datPath,
                       const QString &projectPath,
                       QVector<WolfDbType> &outTypes,
                       QString *errorOut)
{
    outTypes.clear();
    QFile f(datPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open WOLF database: %1").arg(datPath);
        return false;
    }
    if (f.size() > kMaxFileBytes) {
        if (errorOut) *errorOut = QStringLiteral("WOLF database exceeds 128MB safety cap: %1").arg(datPath);
        return false;
    }
    const QByteArray bytes = f.readAll();
    if (bytes.size() < 15) {
        if (errorOut) *errorOut = QStringLiteral("WOLF database file too small: %1").arg(datPath);
        return false;
    }

    const auto *raw = reinterpret_cast<const uint8_t *>(bytes.constData());
    const bool preferUtf8 = (raw[6] == 'U'); // 00 57 00 00 4f 4c 55 46 4d 00 c2 => UTF-8
    BinCursor cur{raw, static_cast<size_t>(bytes.size()), 11, preferUtf8};

    uint32_t typeCount = 0;
    if (!cur.readU32(typeCount) || typeCount > kMaxTypes) {
        if (errorOut) *errorOut = QStringLiteral("Invalid WOLF database type count");
        return false;
    }

    QVector<ProjectTypeMeta> projMeta;
    if (!projectPath.isEmpty() && QFileInfo::exists(projectPath)) {
        parseProjectFile(projectPath, preferUtf8, projMeta);
    }

    outTypes.reserve(int(std::min<uint32_t>(typeCount, 1024)));
    size_t totalRows = 0;
    for (uint32_t t = 0; t < typeCount; ++t) {
        if (cur.remaining() < 4) {
            if (errorOut) *errorOut = QStringLiteral("Truncated WOLF database type #%1").arg(t);
            return false;
        }
        uint32_t peek = 0;
        if (!cur.readU32(peek)) return false;
        uint32_t fieldCount = 0;
        if (peek == 0xFFFFFFFEu) {
            uint32_t mode = 0;
            if (!cur.readU32(mode) || !cur.readU32(fieldCount)) {
                if (errorOut) *errorOut = QStringLiteral("Truncated WOLF type header #%1").arg(t);
                return false;
            }
        } else {
            fieldCount = peek;
        }
        if (fieldCount > kMaxFields || size_t(fieldCount) * 4 > cur.remaining()) {
            if (errorOut) *errorOut = QStringLiteral("Excessive WOLF field count in type #%1").arg(t);
            return false;
        }

        uint32_t intFieldCount = 0;
        uint32_t strFieldCount = 0;
        for (uint32_t fi = 0; fi < fieldCount; ++fi) {
            uint32_t ft = 0;
            if (!cur.readU32(ft)) return false;
            if (ft >= 2000) {
                ++strFieldCount;
            } else if (ft >= 1000) {
                ++intFieldCount;
            }
        }

        uint32_t dataCount = 0;
        if (!cur.readU32(dataCount) || dataCount > kMaxRows) {
            if (errorOut) *errorOut = QStringLiteral("Invalid WOLF row count in type #%1").arg(t);
            return false;
        }
        if (totalRows + size_t(dataCount) > kMaxTotalRows) {
            if (errorOut) *errorOut = QStringLiteral("WOLF cumulative row cap exceeded at type #%1").arg(t);
            return false;
        }
        const size_t minRowBytes = size_t(intFieldCount) * 4 + size_t(strFieldCount) * 4;
        if (minRowBytes == 0) {
            const size_t projRowCount = (int(t) < projMeta.size()) ? size_t(projMeta[int(t)].dataNames.size()) : 0;
            const size_t zeroFieldCap = std::max<size_t>(projRowCount, kMaxZeroFieldRowsDefault);
            if (size_t(dataCount) > zeroFieldCap) {
                if (errorOut) *errorOut = QStringLiteral("WOLF zero-field row count exceeds cap at type #%1").arg(t);
                return false;
            }
        } else if (size_t(dataCount) > cur.remaining() / minRowBytes) {
            if (errorOut) *errorOut = QStringLiteral("WOLF row payload exceeds remaining buffer at type #%1").arg(t);
            return false;
        }
        totalRows += size_t(dataCount);

        WolfDbType dbType;
        dbType.index = int(t);
        if (int(t) < projMeta.size()) {
            dbType.name = projMeta[int(t)].name;
            dbType.description = projMeta[int(t)].description;
            dbType.fieldNames = projMeta[int(t)].fieldNames;
        }
        dbType.rows.reserve(int(std::min<uint32_t>(dataCount, 4096)));

        for (uint32_t d = 0; d < dataCount; ++d) {
            WolfDbRow row;
            row.id = int(d);
            if (intFieldCount > 0) {
                row.ints.resize(int(intFieldCount));
                for (uint32_t k = 0; k < intFieldCount; ++k) {
                    if (!cur.readI32(row.ints[int(k)])) {
                        if (errorOut) *errorOut = QStringLiteral("Truncated WOLF int field");
                        return false;
                    }
                }
            }
            if (strFieldCount > 0) {
                row.strings.reserve(int(strFieldCount));
                for (uint32_t k = 0; k < strFieldCount; ++k) {
                    QString s;
                    if (!cur.readString(s)) {
                        if (errorOut) *errorOut = QStringLiteral("Truncated WOLF string field");
                        return false;
                    }
                    row.strings.push_back(std::move(s));
                }
            }
            if (int(t) < projMeta.size() && int(d) < projMeta[int(t)].dataNames.size()) {
                row.name = projMeta[int(t)].dataNames[int(d)];
            }
            if (row.name.isEmpty() && !row.strings.isEmpty()) {
                row.name = row.strings.first();
            }
            dbType.rows.push_back(std::move(row));
        }

        outTypes.push_back(std::move(dbType));
    }
    return true;
}

bool parseCommonEventFile(const QString &datPath,
                          QVector<WolfCommonEvent> &outEvents,
                          QString *errorOut)
{
    outEvents.clear();
    QFile f(datPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open WOLF CommonEvent.dat: %1").arg(datPath);
        return false;
    }
    if (f.size() > kMaxFileBytes) {
        if (errorOut) *errorOut = QStringLiteral("WOLF CommonEvent.dat exceeds 128MB safety cap");
        return false;
    }
    const QByteArray bytes = f.readAll();
    if (bytes.size() < 15) {
        if (errorOut) *errorOut = QStringLiteral("WOLF CommonEvent.dat too small");
        return false;
    }

    const auto *raw = reinterpret_cast<const uint8_t *>(bytes.constData());
    const bool preferUtf8 = (raw[6] == 'U');
    BinCursor cur{raw, static_cast<size_t>(bytes.size()), 11, preferUtf8};

    uint32_t eventCount = 0;
    if (!cur.readU32(eventCount) || eventCount > kMaxEvents) {
        if (errorOut) *errorOut = QStringLiteral("Invalid WOLF CommonEvent count");
        return false;
    }

    outEvents.reserve(int(eventCount));
    for (uint32_t i = 0; i < eventCount; ++i) {
        uint8_t magic = 0;
        if (!cur.readU8(magic) || magic != 0x8Eu) {
            if (errorOut) *errorOut = QStringLiteral("WOLF CommonEvent sync mismatch at #%1").arg(i);
            return false;
        }
        WolfCommonEvent ev;
        uint32_t evId = 0;
        uint8_t condOp = 0;
        int32_t condVar = 0, condVal = 0;
        uint8_t numIntArgs = 0, numStrArgs = 0;
        if (!cur.readU32(evId) || !cur.readU8(condOp) || !cur.readI32(condVar) || !cur.readI32(condVal)
            || !cur.readU8(numIntArgs) || !cur.readU8(numStrArgs) || !cur.readString(ev.name)) {
            if (errorOut) *errorOut = QStringLiteral("Truncated WOLF CommonEvent header #%1").arg(i);
            return false;
        }
        ev.id = int(evId);
        ev.condOp = int(condOp);
        ev.condVar = int(condVar);
        ev.condVal = int(condVal);

        uint32_t cmdCount = 0;
        if (!cur.readU32(cmdCount) || cmdCount > 500000) {
            if (errorOut) *errorOut = QStringLiteral("Invalid WOLF CommonEvent command count at #%1").arg(i);
            return false;
        }
        for (uint32_t c = 0; c < cmdCount; ++c) {
            uint8_t nInts = 0;
            if (!cur.readU8(nInts)) return false;
            int32_t cmdCode = 0;
            int32_t arg1 = 0;
            for (uint8_t k = 0; k < nInts; ++k) {
                int32_t v = 0;
                if (!cur.readI32(v)) return false;
                if (k == 0) cmdCode = v;
                else if (k == 1) arg1 = v;
            }
            uint8_t indent = 0, nStrs = 0;
            if (!cur.readU8(indent) || !cur.readU8(nStrs)) return false;
            QString firstStr;
            for (uint8_t k = 0; k < nStrs; ++k) {
                QString s;
                if (!cur.readString(s)) return false;
                if (k == 0) firstStr = std::move(s);
            }
            if (cmdCode == 111 && nInts >= 2) {
                if (ev.varReads.size() < 64 && !ev.varReads.contains(arg1)) ev.varReads.push_back(arg1);
            } else if (cmdCode == 121 && nInts >= 2) {
                if (ev.varWrites.size() < 64 && !ev.varWrites.contains(arg1)) ev.varWrites.push_back(arg1);
            } else if (cmdCode == 150 && !firstStr.isEmpty()) {
                if (ev.pictures.size() < 32 && !ev.pictures.contains(firstStr)) ev.pictures.push_back(firstStr);
            }

            uint8_t hasMove = 0;
            if (!cur.readU8(hasMove)) return false;
            if (hasMove) {
                if (!cur.skip(6)) return false;
                uint32_t mc = 0;
                if (!cur.readU32(mc) || mc > 100000) return false;
                for (uint32_t m = 0; m < mc; ++m) {
                    uint8_t mCmd = 0, mNargs = 0;
                    if (!cur.readU8(mCmd) || !cur.readU8(mNargs)) return false;
                    if (!cur.skip(size_t(mNargs) * 4 + 2)) return false;
                }
            }
        }

        // Memo / description
        if (!cur.skipString()) return false;
        if (!cur.readString(ev.description)) return false;

        // 0x8F argument metadata block
        uint8_t m8f = 0;
        if (!cur.readU8(m8f) || m8f != 0x8Fu) return false;
        uint32_t c1 = 0;
        if (!cur.readU32(c1) || c1 > kMaxFields) return false;
        for (uint32_t k = 0; k < c1; ++k) {
            if (!cur.skipString()) return false;
        }
        uint32_t c2 = 0;
        if (!cur.readU32(c2) || !cur.skip(c2)) return false;
        uint32_t c3 = 0;
        if (!cur.readU32(c3) || c3 > kMaxFields) return false;
        for (uint32_t k = 0; k < c3; ++k) {
            uint32_t sub = 0;
            if (!cur.readU32(sub) || sub > kMaxFields) return false;
            for (uint32_t j = 0; j < sub; ++j) {
                if (!cur.skipString()) return false;
            }
        }
        uint32_t c4 = 0;
        if (!cur.readU32(c4) || c4 > kMaxFields) return false;
        for (uint32_t k = 0; k < c4; ++k) {
            uint32_t sub = 0;
            if (!cur.readU32(sub) || sub > kMaxFields || !cur.skip(size_t(sub) * 4)) return false;
        }
        uint32_t c5 = 0;
        if (!cur.readU32(c5) || c5 > kMaxFields || !cur.skip(size_t(c5) * 4)) return false;

        // 0x90 label color + 100 self-variable names
        uint8_t m90 = 0;
        if (!cur.readU8(m90) || m90 != 0x90u) return false;
        if (!cur.skip(4)) return false;
        for (int k = 0; k < 100; ++k) {
            if (!cur.skipString()) return false;
        }

        // 0x91 footer + optional 0x92 return value
        uint8_t m91 = 0;
        if (!cur.readU8(m91) || m91 != 0x91u) return false;
        if (!cur.skipString()) return false;
        if (cur.remaining() >= 1 && cur.data[cur.pos] == 0x92u) {
            cur.pos++;
            if (!cur.skipString()) return false;
            if (!cur.skip(4)) return false;
            if (cur.remaining() >= 1 && cur.data[cur.pos] == 0x92u) {
                cur.pos++;
            }
        }

        outEvents.push_back(std::move(ev));
    }
    return true;
}

bool parseBasicDataDir(const QString &gameDir, WolfParseResult &out)
{
    out = WolfParseResult{};
    const QDir dir(gameDir);
    const QDir dataDir(dir.filePath(QStringLiteral("Data")));
    out.hasPackedArchive = dir.exists(QStringLiteral("Data.wolf"))
        || !dataDir.entryList({QStringLiteral("*.wolf")}, QDir::Files).isEmpty();

    const QDir basicDir(dir.filePath(QStringLiteral("Data/BasicData")));
    const bool hasAnyDat = basicDir.exists()
        && (basicDir.exists(QStringLiteral("SysDatabase.dat"))
            || basicDir.exists(QStringLiteral("DataBase.dat"))
            || basicDir.exists(QStringLiteral("CDataBase.dat"))
            || basicDir.exists(QStringLiteral("CommonEvent.dat")));

    if (!hasAnyDat) {
        if (out.hasPackedArchive) {
            out.warnings.push_back(QStringLiteral("Packed .wolf archive detected; loose Data/BasicData/*.dat not present"));
        } else {
            out.warnings.push_back(QStringLiteral("No WOLF RPG Data/BasicData/*.dat files found"));
        }
        return false;
    }

    out.hasLooseData = true;
    auto tryDb = [&](const QString &baseName, QVector<WolfDbType> &dst) {
        const QString datPath = basicDir.filePath(baseName + QStringLiteral(".dat"));
        if (!QFileInfo::exists(datPath)) return;
        const QString projPath = basicDir.filePath(baseName + QStringLiteral(".project"));
        QString err;
        if (!parseDatabaseFile(datPath, projPath, dst, &err) && !err.isEmpty()) {
            out.warnings.push_back(err);
        }
    };

    tryDb(QStringLiteral("SysDatabase"), out.sysTypes);
    tryDb(QStringLiteral("DataBase"), out.userTypes);
    tryDb(QStringLiteral("CDataBase"), out.changeableTypes);

    const QString cePath = basicDir.filePath(QStringLiteral("CommonEvent.dat"));
    if (QFileInfo::exists(cePath)) {
        QString err;
        if (!parseCommonEventFile(cePath, out.commonEvents, &err) && !err.isEmpty()) {
            out.warnings.push_back(err);
        }
    }
    return true;
}

} // namespace parsers::wolf
