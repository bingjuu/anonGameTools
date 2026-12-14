#include "gamedata/GameHostInspector.h"
#include "foundation/AppPaths.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QStringDecoder>
#include <algorithm>
#include <cstring>
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace hostinspect {

namespace {

QString stripUnityHashSuffix(const QString &rawName)
{
    static const QRegularExpression re(QStringLiteral("_h\\d+$"));
    QString out = rawName;
    out.remove(re);
    return out;
}

bool isInternalUnityPrefKey(const QString &key)
{
    return key.startsWith(QStringLiteral("Screenmanager "), Qt::CaseInsensitive)
        || key.startsWith(QStringLiteral("unity."), Qt::CaseInsensitive)
        || key.startsWith(QStringLiteral("UnityGraphicsQuality"), Qt::CaseInsensitive);
}

bool isMostlyPrintableText(const QString &s)
{
    if (s.isEmpty()) return true;
    int control = 0;
    const int n = qMin<int>(s.size(), 4096);
    for (int i = 0; i < n; ++i) {
        const ushort u = s[i].unicode();
        if (u == 0) return false;
        if (u < 0x09 || (u >= 0x0E && u < 0x20)) ++control;
    }
    return control * 20 <= n;
}

bool tryDecodeUtf8Text(const QByteArray &bytes, QString *out)
{
    if (bytes.contains('\0')) return false;
    QStringDecoder decoder(QStringDecoder::Utf8);
    const QString decoded = decoder.decode(bytes);
    if (decoder.hasError() || !isMostlyPrintableText(decoded)) return false;
    *out = decoded;
    return true;
}

bool hasBinaryMagicHeader(const QByteArray &head)
{
    if (head.startsWith("UnityFS") || head.startsWith("UnityWeb") || head.startsWith("UnityRaw"))
        return true;
    if (head.startsWith("\x89PNG") || head.startsWith("PK\x03\x04") || head.startsWith("OggS")
        || head.startsWith("RIFF") || head.startsWith("MZ") || head.startsWith("\x1f\x8b")
        || head.startsWith("SQLite format 3") || head.startsWith("FSB5") || head.startsWith("fLaC")
        || head.startsWith("\xFF\xD8\xFF"))
        return true;
    return false;
}

bool isKnownBinaryExtension(const QString &ext)
{
    static const QSet<QString> binaryExts = {
        QStringLiteral("dll"), QStringLiteral("exe"), QStringLiteral("pdb"), QStringLiteral("so"),
        QStringLiteral("assets"), QStringLiteral("ress"), QStringLiteral("resource"), QStringLiteral("unity3d"),
        QStringLiteral("bundle"), QStringLiteral("ab"), QStringLiteral("png"), QStringLiteral("jpg"),
        QStringLiteral("jpeg"), QStringLiteral("webp"), QStringLiteral("bmp"), QStringLiteral("tga"),
        QStringLiteral("dds"), QStringLiteral("ogg"), QStringLiteral("wav"), QStringLiteral("mp3"),
        QStringLiteral("mp4"), QStringLiteral("webm"), QStringLiteral("avi"), QStringLiteral("mov"),
        QStringLiteral("bank"), QStringLiteral("fsb"), QStringLiteral("ttf"), QStringLiteral("otf"),
        QStringLiteral("woff"), QStringLiteral("woff2"), QStringLiteral("zip"), QStringLiteral("7z"),
        QStringLiteral("rar"), QStringLiteral("pak"), QStringLiteral("sqlite"), QStringLiteral("db"),
        QStringLiteral("bin"), QStringLiteral("ico"), QStringLiteral("cur")
    };
    return binaryExts.contains(ext);
}

QString buildPreview(const QString &text, const QString &query, int maxChars, bool *truncated)
{
    if (text.size() <= maxChars) {
        *truncated = false;
        return text;
    }
    *truncated = true;
    if (!query.isEmpty()) {
        const int pos = text.indexOf(query, 0, Qt::CaseInsensitive);
        if (pos > maxChars / 2) {
            const int start = qMax(0, pos - maxChars / 3);
            const int len = qMin(maxChars, int(text.size()) - start);
            return (start > 0 ? QStringLiteral("…") : QString())
                + text.mid(start, len)
                + (start + len < text.size() ? QStringLiteral("…") : QString());
        }
    }
    return text.left(maxChars) + QStringLiteral("…");
}

} // namespace

UnityAppInfo readUnityAppInfo(const QString &gameDir)
{
    UnityAppInfo info;
    if (gameDir.isEmpty()) return info;

    const QDir dir(gameDir);
    if (!dir.exists()) return info;

    for (const QFileInfo &di : dir.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        const QString appInfoPath = di.absoluteFilePath() + QStringLiteral("/app.info");
        QFile f(appInfoPath);
        if (!f.exists() || !f.open(QIODevice::ReadOnly)) continue;
        QByteArray raw = f.read(4096);
        if (raw.startsWith("\xEF\xBB\xBF")) raw.remove(0, 3);
        const QString text = QString::fromUtf8(raw);
        const QStringList lines = text.split(QRegularExpression(QStringLiteral("\\r?\\n")));
        QStringList clean;
        for (const QString &line : lines) {
            const QString trimmed = line.trimmed();
            if (!trimmed.isEmpty()) clean << trimmed;
            if (clean.size() >= 2) break;
        }
        if (clean.size() >= 2) {
            info.company = clean[0];
            info.product = clean[1];
            info.appInfoPath = appInfoPath;
            return info;
        }
    }

    const QString exe = agt::paths::findGameExe(gameDir);
    if (!exe.isEmpty()) {
        info.company = agt::paths::exeVersionString(exe, QStringLiteral("CompanyName")).trimmed();
        info.product = agt::paths::exeVersionString(exe, QStringLiteral("ProductName")).trimmed();
    }
    return info;
}

QJsonObject readPlayerPrefs(const QString &company,
                            const QString &product,
                            const QString &query,
                            int limit,
                            const QString &regRootOverride)
{
    const int boundedLimit = limit > 0 ? qMin(limit, 500) : 100;
    const QString root = regRootOverride.trimmed().isEmpty() ? QStringLiteral("Software") : regRootOverride.trimmed();
    QJsonObject result{
        {"registryPath", QString()},
        {"exists", false},
        {"total", 0},
        {"matched", 0},
        {"entries", QJsonArray{}}
    };
    if (company.trimmed().isEmpty() || product.trimmed().isEmpty())
        return result;

    const QString subKey = root + QLatin1Char('\\') + company.trimmed() + QLatin1Char('\\') + product.trimmed();
    result["registryPath"] = QStringLiteral("HKCU\\") + subKey;

#ifdef Q_OS_WIN
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t *>(subKey.utf16()), 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return result;
    auto closeKey = qScopeGuard([hKey] { RegCloseKey(hKey); });

    DWORD valueCount = 0;
    DWORD maxNameLen = 0;
    DWORD maxDataLen = 0;
    if (RegQueryInfoKeyW(hKey, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                         &valueCount, &maxNameLen, &maxDataLen, nullptr, nullptr) != ERROR_SUCCESS)
        return result;

    result["exists"] = true;
    result["total"] = int(valueCount);

    const DWORD cappedBufLen = DWORD(qMin<quint64>(quint64(maxDataLen) + 4ULL, 65536ULL));
    std::vector<wchar_t> nameBuf(maxNameLen + 2, 0);
    std::vector<BYTE> dataBuf(cappedBufLen, 0);

    struct PrefItem {
        bool isInternal = false;
        QJsonObject obj;
    };
    std::vector<PrefItem> collected;
    collected.reserve(qMin<DWORD>(valueCount, 1024u));

    const QString needle = query.trimmed();

    for (DWORD i = 0; i < valueCount; ++i) {
        DWORD nameLen = DWORD(nameBuf.size());
        DWORD dataLen = DWORD(dataBuf.size());
        DWORD regType = 0;
        const LONG st = RegEnumValueW(hKey, i, nameBuf.data(), &nameLen, nullptr, &regType, dataBuf.data(), &dataLen);
        if (st == ERROR_MORE_DATA) {
            // Giant binary value (> 64 KB): still surface metadata without unbounded allocation
            nameLen = DWORD(nameBuf.size());
            DWORD metaLen = 0;
            if (RegEnumValueW(hKey, i, nameBuf.data(), &nameLen, nullptr, &regType, nullptr, &metaLen) != ERROR_SUCCESS)
                continue;
            const QString rawName = QString::fromWCharArray(nameBuf.data(), int(nameLen));
            const QString key = stripUnityHashSuffix(rawName);
            const QString valStr = QStringLiteral("<binary %1 bytes>").arg(metaLen);
            if (!needle.isEmpty() && !key.contains(needle, Qt::CaseInsensitive)) continue;
            QJsonObject entry{{"key", key}, {"value", valStr}, {"type", QStringLiteral("binary")}};
            if (rawName != key) entry["rawKey"] = rawName;
            collected.push_back({isInternalUnityPrefKey(key), entry});
            continue;
        }
        if (st != ERROR_SUCCESS) continue;

        const QString rawName = QString::fromWCharArray(nameBuf.data(), int(nameLen));
        const QString key = stripUnityHashSuffix(rawName);
        QString decodedVal;
        QString valType = QStringLiteral("unknown");
        bool truncated = false;

        if (regType == REG_DWORD) {
            if (dataLen == 4) {
                qint32 v = 0;
                std::memcpy(&v, dataBuf.data(), sizeof(v));
                decodedVal = QString::number(v);
                valType = QStringLiteral("int");
            } else if (dataLen == 8) {
                // Unity on Windows writes PlayerPrefs.SetFloat as an 8-byte IEEE-754 double under REG_DWORD
                double d = 0.0;
                std::memcpy(&d, dataBuf.data(), sizeof(d));
                decodedVal = QString::number(d, 'g', 9);
                valType = QStringLiteral("float");
            } else {
                decodedVal = QStringLiteral("<dword %1 bytes>").arg(dataLen);
                valType = QStringLiteral("binary");
            }
        } else if (regType == REG_QWORD && dataLen == 8) {
            qint64 v = 0;
            std::memcpy(&v, dataBuf.data(), sizeof(v));
            decodedVal = QString::number(v);
            valType = QStringLiteral("int64");
        } else if (regType == REG_SZ || regType == REG_EXPAND_SZ) {
            int wcharCount = int(dataLen / sizeof(wchar_t));
            while (wcharCount > 0 && reinterpret_cast<const wchar_t *>(dataBuf.data())[wcharCount - 1] == L'\0')
                --wcharCount;
            decodedVal = QString::fromWCharArray(reinterpret_cast<const wchar_t *>(dataBuf.data()), wcharCount);
            valType = QStringLiteral("string");
        } else if (regType == REG_BINARY) {
            int byteCount = int(dataLen);
            while (byteCount > 0 && dataBuf[byteCount - 1] == 0)
                --byteCount;
            const QByteArray slice(reinterpret_cast<const char *>(dataBuf.data()), byteCount);
            QString utf8Text;
            if (tryDecodeUtf8Text(slice, &utf8Text)) {
                decodedVal = utf8Text;
                valType = QStringLiteral("string");
            } else {
                decodedVal = QStringLiteral("<binary %1 bytes>").arg(dataLen);
                valType = QStringLiteral("binary");
            }
        } else {
            decodedVal = QStringLiteral("<regType %1, %2 bytes>").arg(regType).arg(dataLen);
        }

        if (!needle.isEmpty() && !key.contains(needle, Qt::CaseInsensitive) && !decodedVal.contains(needle, Qt::CaseInsensitive))
            continue;

        if (decodedVal.size() > 2000) {
            decodedVal = buildPreview(decodedVal, needle, 2000, &truncated);
        }

        QJsonObject entry{{"key", key}, {"value", decodedVal}, {"type", valType}};
        if (rawName != key) entry["rawKey"] = rawName;
        if (truncated) entry["truncated"] = true;
        collected.push_back({isInternalUnityPrefKey(key), entry});
    }

    // Put game keys ahead of Unity internal Screenmanager / unity.* keys so they aren't pushed past limit
    std::stable_sort(collected.begin(), collected.end(), [](const PrefItem &a, const PrefItem &b) {
        return !a.isInternal && b.isInternal;
    });

    QJsonArray entries;
    const int count = qMin<int>(int(collected.size()), boundedLimit);
    for (int i = 0; i < count; ++i)
        entries.append(collected[i].obj);

    result["matched"] = int(collected.size());
    result["entries"] = entries;
#else
    Q_UNUSED(boundedLimit);
    Q_UNUSED(query);
#endif
    return result;
}

QJsonObject listReadableSaveFiles(const QString &gameDir,
                                  const QString &company,
                                  const QString &product,
                                  const QString &query,
                                  int limit)
{
    const int boundedLimit = limit > 0 ? qMin(limit, 50) : 20;
    const QString needle = query.trimmed();

    struct ScanRoot {
        QString path;
        QString source;
    };
    QList<ScanRoot> roots;
    QSet<QString> seenRoots;
    auto addRoot = [&roots, &seenRoots](const QString &path, const QString &source) {
        if (path.isEmpty() || !QDir(path).exists()) return;
        const QString canon = QFileInfo(path).canonicalFilePath().toLower();
        if (canon.isEmpty() || seenRoots.contains(canon)) return;
        seenRoots.insert(canon);
        roots.append({path, source});
    };

    if (!company.trimmed().isEmpty() && !product.trimmed().isEmpty()) {
        addRoot(QDir::homePath() + QStringLiteral("/AppData/LocalLow/") + company.trimmed() + QLatin1Char('/') + product.trimmed(),
                QStringLiteral("localLow"));
    }
    if (!gameDir.isEmpty() && QDir(gameDir).exists()) {
        const QDir gdir(gameDir);
        addRoot(gdir.absoluteFilePath(QStringLiteral("StreamingAssets")), QStringLiteral("streamingAssets"));
        for (const QFileInfo &di : gdir.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
            addRoot(di.absoluteFilePath() + QStringLiteral("/StreamingAssets"), QStringLiteral("streamingAssets"));
        }
        for (const char *sub : {"Save", "save", "Saves", "saves", "SaveData", "Savedata"}) {
            addRoot(gdir.absoluteFilePath(QLatin1String(sub)), QStringLiteral("gameSaveDir"));
        }
    }

    QJsonArray rootArr;
    for (const auto &r : roots)
        rootArr.append(QJsonObject{{"path", r.path}, {"source", r.source}});

    constexpr int maxFilesInspected = 400;
    constexpr int maxDepth = 4;
    constexpr qint64 maxFileSize = 4LL * 1024 * 1024;
    constexpr qint64 readWindowBytes = 8192;
    constexpr int previewChars = 1500;

    int totalScanned = 0;
    int matchedCount = 0;
    QJsonArray filesArr;

    struct DirItem {
        QString dirPath;
        QString rootPath;
        QString source;
        int depth;
    };
    QList<DirItem> queue;
    for (const auto &r : roots)
        queue.append({r.path, r.path, r.source, 0});

    while (!queue.isEmpty() && totalScanned < maxFilesInspected) {
        const DirItem cur = queue.takeFirst();
        const QDir d(cur.dirPath);
        const auto entries = d.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &fi : entries) {
            if (totalScanned >= maxFilesInspected) break;
            if (fi.isSymLink()) continue;
            if (fi.isDir()) {
                if (cur.depth < maxDepth)
                    queue.append({fi.absoluteFilePath(), cur.rootPath, cur.source, cur.depth + 1});
                continue;
            }
            if (!fi.isFile()) continue;
            const QString ext = fi.suffix().toLower();
            if (isKnownBinaryExtension(ext)) continue;
            if (fi.size() <= 0 || fi.size() > maxFileSize) continue;

            ++totalScanned;
            QFile f(fi.absoluteFilePath());
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QByteArray head = f.read(readWindowBytes);
            if (head.isEmpty() || hasBinaryMagicHeader(head) || head.contains('\0')) continue;

            QString text;
            if (!tryDecodeUtf8Text(head, &text)) continue;

            const QString rel = QDir(cur.rootPath).relativeFilePath(fi.absoluteFilePath());
            if (!needle.isEmpty()
                && !rel.contains(needle, Qt::CaseInsensitive)
                && !text.contains(needle, Qt::CaseInsensitive)) {
                continue;
            }

            ++matchedCount;
            if (filesArr.size() < boundedLimit) {
                bool truncated = fi.size() > head.size();
                bool previewTrunc = false;
                const QString preview = buildPreview(text, needle, previewChars, &previewTrunc);
                filesArr.append(QJsonObject{
                    {"path", fi.absoluteFilePath()},
                    {"relativePath", rel},
                    {"source", cur.source},
                    {"size", fi.size()},
                    {"preview", preview},
                    {"truncated", truncated || previewTrunc}
                });
            }
        }
    }

    return QJsonObject{
        {"roots", rootArr},
        {"totalScanned", totalScanned},
        {"matched", matchedCount},
        {"files", filesArr}
    };
}

namespace {

quint32 readU32LE(const uchar *p)
{
    return quint32(p[0])
        | (quint32(p[1]) << 8)
        | (quint32(p[2]) << 16)
        | (quint32(p[3]) << 24);
}

QString findIl2CppGlobalMetadataPath(const QString &gameDir)
{
    if (gameDir.isEmpty()) return {};
    const QDir dir(gameDir);
    if (!dir.exists()) return {};
    for (const QFileInfo &di : dir.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        const QString p = di.absoluteFilePath() + QStringLiteral("/il2cpp_data/Metadata/global-metadata.dat");
        if (QFileInfo::exists(p)) return p;
    }
    const QString direct = dir.absoluteFilePath(QStringLiteral("il2cpp_data/Metadata/global-metadata.dat"));
    if (QFileInfo::exists(direct)) return direct;
    return {};
}

} // namespace

QJsonObject searchIl2CppMetadataStrings(const QString &gameDir,
                                        const QString &query,
                                        int limit,
                                        int offset)
{
    const int boundedLimit = limit > 0 ? qMin(limit, 100) : 25;
    const int boundedOffset = qMax(0, offset);
    const QString needle = query.trimmed();

    QJsonObject empty{
        {"exists", false},
        {"metadataPath", QString()},
        {"metadataVersion", 0},
        {"totalLiterals", 0},
        {"matched", 0},
        {"offset", boundedOffset},
        {"limit", boundedLimit},
        {"hasMore", false},
        {"matches", QJsonArray{}}
    };

    if (needle.isEmpty()) {
        empty["error"] = QStringLiteral("query-required");
        return empty;
    }

    const QString metaPath = findIl2CppGlobalMetadataPath(gameDir);
    if (metaPath.isEmpty())
        return empty;
    empty["metadataPath"] = metaPath;

    QFile file(metaPath);
    if (!file.open(QIODevice::ReadOnly))
        return empty;

    const qint64 fileSize = file.size();
    if (fileSize < 32)
        return empty;

    const QByteArray hdr = file.read(32);
    if (hdr.size() < 32)
        return empty;

    const auto *hp = reinterpret_cast<const uchar *>(hdr.constData());
    const quint32 magic = readU32LE(hp + 0);
    if (magic != 0xFAB11BAFu)
        return empty;

    const qint32 version = static_cast<qint32>(readU32LE(hp + 4));
    if (version < 16 || version > 1000)
        return empty;

    quint32 u[6] = {
        readU32LE(hp + 8),
        readU32LE(hp + 12),
        readU32LE(hp + 16),
        readU32LE(hp + 20),
        readU32LE(hp + 24),
        readU32LE(hp + 28)
    };

    const quint64 uFileSize = quint64(fileSize);
    constexpr quint64 maxTableBytes = 64ULL * 1024ULL * 1024ULL;
    constexpr quint64 maxDataBytes = 128ULL * 1024ULL * 1024ULL;

    quint64 slOff = 0, slSize = 0, sldOff = 0, sldSize = 0;
    const bool isV35Plus = (version >= 35);
    bool headerValid = false;

    if (!isV35Plus) {
        // v24-v34: pair header { stringLiteralOffset, stringLiteralCount(bytes), stringLiteralDataOffset, stringLiteralDataCount(bytes) }
        slOff = u[0];
        slSize = u[1];
        sldOff = u[2];
        sldSize = u[3];
        headerValid = (slOff >= 24 && (slSize % 8ULL) == 0
                       && slSize <= maxTableBytes && sldSize <= maxDataBytes
                       && slOff <= uFileSize && slSize <= uFileSize - slOff
                       && sldOff <= uFileSize && sldSize <= uFileSize - sldOff);
    } else {
        // v39 / v108 triple header: { slOff, slSize, slCount (= slSize/4), sldOff, sldSize, sldCount }
        const bool looksTriple = (u[0] >= 32u && u[1] >= 4u && (u[1] % 4u) == 0u && u[2] == (u[1] / 4u)
                                  && quint64(u[0]) + quint64(u[1]) <= quint64(u[3])
                                  && quint64(u[1]) <= maxTableBytes && quint64(u[4]) <= maxDataBytes
                                  && quint64(u[0]) <= uFileSize && quint64(u[1]) <= uFileSize - quint64(u[0])
                                  && quint64(u[3]) <= uFileSize && quint64(u[4]) <= uFileSize - quint64(u[3]));
        if (looksTriple) {
            slOff = u[0];
            slSize = u[1];
            sldOff = u[3];
            sldSize = u[4];
            headerValid = true;
        } else {
            // v35-v38 pair header with 4-byte uint32 offsets
            const bool looksPair = (u[0] >= 24u && u[1] >= 4u && (u[1] % 4u) == 0u
                                    && quint64(u[1]) <= maxTableBytes && quint64(u[3]) <= maxDataBytes
                                    && quint64(u[0]) <= uFileSize && quint64(u[1]) <= uFileSize - quint64(u[0])
                                    && quint64(u[2]) <= uFileSize && quint64(u[3]) <= uFileSize - quint64(u[2]));
            if (looksPair) {
                slOff = u[0];
                slSize = u[1];
                sldOff = u[2];
                sldSize = u[3];
                headerValid = true;
            }
        }
    }

    if (!headerValid)
        return empty;

    if (!file.seek(qint64(slOff)))
        return empty;
    const QByteArray tableBytes = file.read(qint64(slSize));
    if (quint64(tableBytes.size()) != slSize)
        return empty;

    if (!file.seek(qint64(sldOff)))
        return empty;
    const QByteArray dataBytes = file.read(qint64(sldSize));
    if (quint64(dataBytes.size()) != sldSize)
        return empty;

    const auto *tp = reinterpret_cast<const uchar *>(tableBytes.constData());
    const char *dp = dataBytes.constData();

    int literalCount = 0;
    bool hasSentinel = false;
    if (!isV35Plus) {
        literalCount = int(slSize / 8ULL);
    } else {
        const int rawCount = int(slSize / 4ULL);
        if (rawCount >= 2 && quint64(readU32LE(tp + (rawCount - 1) * 4)) == sldSize) {
            literalCount = rawCount - 1;
            hasSentinel = true;
        } else {
            literalCount = rawCount;
        }
    }

    auto readLiteralAt = [&](int idx, QString *out) -> bool {
        if (idx < 0 || idx >= literalCount) return false;
        quint64 start = 0, len = 0;
        if (!isV35Plus) {
            const uchar *entry = tp + qint64(idx) * 8;
            len = readU32LE(entry);
            start = readU32LE(entry + 4);
        } else {
            start = readU32LE(tp + qint64(idx) * 4);
            const quint64 end = (hasSentinel || idx + 1 < literalCount)
                ? quint64(readU32LE(tp + qint64(idx + 1) * 4))
                : sldSize;
            if (end < start || end > sldSize) return false;
            len = end - start;
        }
        if (start > sldSize || len > sldSize - start) return false;
        if (len == 0) {
            *out = QString();
            return true;
        }
        const int cappedLen = int(qMin<quint64>(len, 4096ULL));
        *out = QString::fromUtf8(dp + start, cappedLen);
        return true;
    };

    auto clipPreview = [](const QString &s, int maxChars) -> QString {
        if (s.size() <= maxChars) return s;
        return s.left(maxChars) + QStringLiteral("…");
    };

    int matchedCount = 0;
    QJsonArray matchesArr;
    QString current;

    for (int i = 0; i < literalCount; ++i) {
        if (!readLiteralAt(i, &current) || current.isEmpty()) continue;
        if (!current.contains(needle, Qt::CaseInsensitive)) continue;

        const int matchIdx = matchedCount++;
        if (matchIdx < boundedOffset || matchesArr.size() >= boundedLimit)
            continue;

        QJsonArray neighbors;
        const int nbStart = qMax(0, i - 3);
        const int nbEnd = qMin(literalCount - 1, i + 3);
        for (int j = nbStart; j <= nbEnd; ++j) {
            if (j == i) continue;
            QString nb;
            if (!readLiteralAt(j, &nb) || nb.isEmpty()) continue;
            if (!isMostlyPrintableText(nb)) continue;
            neighbors.append(QJsonObject{
                {"index", j},
                {"value", clipPreview(nb, 200)}
            });
        }

        matchesArr.append(QJsonObject{
            {"index", i},
            {"value", clipPreview(current, 512)},
            {"neighbors", neighbors}
        });
    }

    return QJsonObject{
        {"exists", true},
        {"metadataPath", metaPath},
        {"metadataVersion", version},
        {"totalLiterals", literalCount},
        {"matched", matchedCount},
        {"offset", boundedOffset},
        {"limit", boundedLimit},
        {"hasMore", boundedOffset + matchesArr.size() < matchedCount},
        {"matches", matchesArr}
    };
}

} // namespace hostinspect
