#include "GameImageScanner.h"

#include "ImageLogoFilter.h"
#include "RpgMakerCrypto.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QSet>
#include <algorithm>

namespace imgtr {
namespace {

bool isSafeRelPath(const QString &rel)
{
    if (rel.isEmpty() || QDir::isAbsolutePath(rel))
        return false;
    const QString norm = QString(rel).replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (norm.startsWith(QLatin1Char('/')) || (norm.size() >= 2 && norm[1] == QLatin1Char(':')))
        return false;
    const QStringList parts = norm.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.isEmpty())
        return false;
    for (const QString &p : parts) {
        if (p == QLatin1String(".") || p == QLatin1String(".."))
            return false;
    }
    const QString clean = QDir::cleanPath(norm);
    return !clean.isEmpty() && clean != QLatin1String("..") && !clean.startsWith(QLatin1String("../"));
}

QString cleanCanonicalPath(const QFileInfo &fi)
{
    const QString c = fi.canonicalFilePath();
    return c.isEmpty() ? QString() : QDir::cleanPath(c);
}

bool isInsideCanonicalRoot(const QString &rootCanon, const QString &targetCanon, bool allowEqual)
{
    if (rootCanon.isEmpty() || targetCanon.isEmpty())
        return false;
    const Qt::CaseSensitivity cs =
#ifdef Q_OS_WIN
        Qt::CaseInsensitive;
#else
        Qt::CaseSensitive;
#endif
    if (allowEqual && targetCanon.compare(rootCanon, cs) == 0)
        return true;
    QString prefix = rootCanon;
    if (!prefix.endsWith(QLatin1Char('/')))
        prefix += QLatin1Char('/');
    return targetCanon.startsWith(prefix, cs);
}

bool hasNoLinkAncestor(const QDir &root, const QString &absPath)
{
    QString rel = root.relativeFilePath(absPath);
    rel.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (rel.isEmpty() || rel == QLatin1String("."))
        return true;
    if (!isSafeRelPath(rel))
        return false;
    const QStringList parts = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString cur = root.absolutePath();
    for (const QString &part : parts) {
        cur += QLatin1Char('/') + part;
        const QFileInfo fi(cur);
        if (fi.isSymLink() || fi.isJunction())
            return false;
    }
    return true;
}

bool supportsWebp()
{
    const auto hasWebp = [](const QList<QByteArray> &fmts) {
        for (const QByteArray &f : fmts) {
            if (f.toLower() == "webp")
                return true;
        }
        return false;
    };
    return hasWebp(QImageReader::supportedImageFormats())
           && hasWebp(QImageWriter::supportedImageFormats());
}

int unityLangPriority(const QString &langName)
{
    const QString lower = langName.toLower();
    if (lower == QLatin1String("zh-cn") || lower == QLatin1String("zh_cn"))
        return 0;
    if (lower == QLatin1String("zh") || lower == QLatin1String("zh-hans"))
        return 1;
    if (lower == QLatin1String("en"))
        return 2;
    return 3;
}

int rpgMakerSubdirPriority(const QString &relLower)
{
    if (relLower.contains(QLatin1String("/pictures/")))
        return 0;
    if (relLower.contains(QLatin1String("/system/")))
        return 1;
    if (relLower.contains(QLatin1String("/parallaxes/")))
        return 2;
    if (relLower.contains(QLatin1String("/titles1/")) || relLower.contains(QLatin1String("/titles2/")))
        return 3;
    return 4;
}

struct ScanCollector {
    QDir root;
    QString rootCanon;
    engine::EngineKind engineHint = engine::EngineKind::Unknown;
    bool allowEncryptedRpg = false;
    bool allowBmp = false;
    bool webpSupported = false;
    QSet<QString> seenRelLower;
    ImageScanResult &result;

    void scanDirectory(const QString &dirPath, const std::atomic<bool> &cancelFlag)
    {
        if (cancelFlag.load()) {
            result.cancelled = true;
            return;
        }
        const QFileInfo dirInfo(dirPath);
        if (!dirInfo.exists() || !dirInfo.isDir() || dirInfo.isSymLink() || dirInfo.isJunction())
            return;
        if (!hasNoLinkAncestor(root, dirPath))
            return;
        const QString dirCanon = cleanCanonicalPath(dirInfo);
        if (!isInsideCanonicalRoot(rootCanon, dirCanon, true))
            return;

        QDirIterator it(dirPath, QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot);
        while (it.hasNext()) {
            if (cancelFlag.load()) {
                result.cancelled = true;
                return;
            }
            const QString abs = it.next();
            const QFileInfo fi = it.fileInfo();
            if (fi.isSymLink() || fi.isJunction())
                continue;
            if (fi.isDir()) {
                scanDirectory(abs, cancelFlag);
                continue;
            }
            if (!fi.isFile())
                continue;
            const QString fileCanon = cleanCanonicalPath(fi);
            if (!isInsideCanonicalRoot(rootCanon, fileCanon, false))
                continue;

            QString rel = root.relativeFilePath(abs);
            rel.replace(QLatin1Char('\\'), QLatin1Char('/'));
            if (!isSafeRelPath(rel))
                continue;

            const QString relLower = rel.toLower();
            if (seenRelLower.contains(relLower))
                continue;

            const QString ext = fi.suffix().toLower();
            const bool isRpgEnc = (ext == QLatin1String("rpgmvp") || ext == QLatin1String("png_"));
            const bool isStandardImg = (ext == QLatin1String("png")
                                        || ext == QLatin1String("jpg")
                                        || ext == QLatin1String("jpeg")
                                        || (allowBmp && ext == QLatin1String("bmp")));
            const bool isWebp = (ext == QLatin1String("webp"));

            if (isWebp && !webpSupported) {
                seenRelLower.insert(relLower);
                ++result.skippedUnsupportedFormatCount;
                continue;
            }
            if (!(isStandardImg || isWebp || (allowEncryptedRpg && isRpgEnc)))
                continue;

            seenRelLower.insert(relLower);

            ScannedImageItem item;
            item.relPath = rel;
            item.absPath = QDir::cleanPath(abs);
            item.isEncryptedRpgMaker = isRpgEnc;
            item.stagingPreviewRel = isRpgEnc ? (rel + QStringLiteral(".png")) : rel;
            item.likelyLogo = ImageLogoFilter::checkPathHint(rel).isSkipped;
            item.formatSupported = true;
            item.engineHint = engineHint;
            item.fileSize = fi.size();
            item.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
            result.items.append(std::move(item));
        }
    }
};

} // namespace

ImageScanResult GameImageScanner::scan(const engine::EngineProfile &profile,
                                        const QString &customDirOverride,
                                        const std::atomic<bool> &cancelFlag)
{
    QElapsedTimer timer;
    timer.start();

    ImageScanResult result;
    result.engineKind = profile.kind;
    const QString custom = customDirOverride.trimmed();
    result.rootDir = QDir::cleanPath(custom.isEmpty() ? profile.gameDir : custom);

    if (cancelFlag.load()) {
        result.cancelled = true;
        result.elapsedMs = timer.elapsed();
        return result;
    }

    const QFileInfo rootInfo(result.rootDir);
    if (result.rootDir.isEmpty() || !rootInfo.exists() || !rootInfo.isDir()) {
        result.warnings.append(QStringLiteral("Target image root directory does not exist: %1").arg(result.rootDir));
        result.elapsedMs = timer.elapsed();
        return result;
    }

    const QString rootCanon = cleanCanonicalPath(rootInfo);
    const QDir root(result.rootDir);
    const bool webpOk = supportsWebp();

    if (!custom.isEmpty()) {
        ScanCollector col{root, rootCanon, profile.kind, false, true, webpOk, {}, result};
        col.scanDirectory(result.rootDir, cancelFlag);
    } else {
        switch (profile.kind) {
        case engine::EngineKind::RpgMakerMv:
        case engine::EngineKind::RpgMakerMz: {
            ScanCollector col{root, rootCanon, profile.kind, true, false, false, {}, result};
            QStringList imgRoots;
            if (QFileInfo(root.filePath(QStringLiteral("www/img"))).isDir())
                imgRoots << root.filePath(QStringLiteral("www/img"));
            if (QFileInfo(root.filePath(QStringLiteral("img"))).isDir())
                imgRoots << root.filePath(QStringLiteral("img"));

            // Scan text-bearing panels & titles; skip sprite sheets (characters/tilesets/faces/animations/etc.)
            static const char *const kRpgSubdirs[] = {
                "pictures", "system", "parallaxes", "titles1", "titles2"
            };
            for (const QString &imgBase : imgRoots) {
                const QDir imgDir(imgBase);
                for (const char *sub : kRpgSubdirs) {
                    col.scanDirectory(imgDir.filePath(QLatin1String(sub)), cancelFlag);
                    if (cancelFlag.load())
                        break;
                }
                if (cancelFlag.load())
                    break;
            }

            bool hasEncrypted = false;
            for (const ScannedImageItem &it : result.items) {
                if (it.isEncryptedRpgMaker) {
                    hasEncrypted = true;
                    break;
                }
            }
            QString keyErr;
            if (!RpgMakerCrypto::readEncryptionKeyFromGameDir(result.rootDir, result.rpgMakerKey16, &keyErr)) {
                if (hasEncrypted) {
                    result.warnings.append(
                        QStringLiteral("Encrypted RPG Maker images found, but encryptionKey could not be read: %1").arg(keyErr));
                }
            }
            break;
        }
        case engine::EngineKind::UnityMono:
        case engine::EngineKind::UnityIl2Cpp: {
            ScanCollector col{root, rootCanon, profile.kind, false, false, webpOk, {}, result};
            const QDir trDir(root.filePath(QStringLiteral("BepInEx/Translation")));
            if (trDir.exists()) {
                QStringList langDirs = trDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
                std::sort(langDirs.begin(), langDirs.end(), [](const QString &a, const QString &b) {
                    const int pa = unityLangPriority(a);
                    const int pb = unityLangPriority(b);
                    if (pa != pb)
                        return pa < pb;
                    return a.compare(b, Qt::CaseInsensitive) < 0;
                });
                for (const QString &lang : langDirs) {
                    col.scanDirectory(trDir.filePath(lang + QStringLiteral("/Texture")), cancelFlag);
                    if (cancelFlag.load())
                        break;
                }
            }
            if (result.items.isEmpty() && !result.cancelled) {
                result.warnings.append(
                    QStringLiteral("No dumped textures found under BepInEx/Translation/*/Texture/; enable XUAT texture dumping or pick a custom folder."));
            }
            break;
        }
        case engine::EngineKind::RenPy: {
            ScanCollector col{root, rootCanon, profile.kind, false, false, webpOk, {}, result};
            col.scanDirectory(root.filePath(QStringLiteral("game/images")), cancelFlag);
            col.scanDirectory(root.filePath(QStringLiteral("game/gui")), cancelFlag);
            if (result.items.isEmpty() && !result.cancelled) {
                const QDir gameSub(root.filePath(QStringLiteral("game")));
                if (gameSub.exists() && !gameSub.entryList({QStringLiteral("*.rpa")}, QDir::Files).isEmpty()) {
                    result.warnings.append(
                        QStringLiteral("Only .rpa archives detected in game/; loose images under game/images/ or game/gui/ are required."));
                }
            }
            break;
        }
        case engine::EngineKind::Tyrano: {
            ScanCollector col{root, rootCanon, profile.kind, false, false, webpOk, {}, result};
            col.scanDirectory(root.filePath(QStringLiteral("data/bgimage")), cancelFlag);
            col.scanDirectory(root.filePath(QStringLiteral("data/fgimage")), cancelFlag);
            col.scanDirectory(root.filePath(QStringLiteral("data/image")), cancelFlag);
            break;
        }
        case engine::EngineKind::WolfRpg: {
            ScanCollector col{root, rootCanon, profile.kind, false, true, webpOk, {}, result};
            const QDir dataDir(root.filePath(QStringLiteral("Data")));
            if (dataDir.exists()) {
                QStringList picDirs = dataDir.entryList({QStringLiteral("Picture*")}, QDir::Dirs | QDir::NoDotAndDotDot);
                std::sort(picDirs.begin(), picDirs.end(), [](const QString &a, const QString &b) {
                    return a.compare(b, Qt::CaseInsensitive) < 0;
                });
                for (const QString &pd : picDirs) {
                    col.scanDirectory(dataDir.filePath(pd), cancelFlag);
                    if (cancelFlag.load())
                        break;
                }
            }
            col.scanDirectory(root.filePath(QStringLiteral("Picture")), cancelFlag);
            if (result.items.isEmpty() && !result.cancelled) {
                const bool hasWolfArchive = !root.entryList({QStringLiteral("*.wolf")}, QDir::Files).isEmpty()
                                            || (dataDir.exists() && !dataDir.entryList({QStringLiteral("*.wolf")}, QDir::Files).isEmpty());
                if (hasWolfArchive) {
                    result.warnings.append(
                        QStringLiteral("Only packed .wolf archives found; loose images under Data/Picture*/ are required."));
                }
            }
            break;
        }
        default: {
            ScanCollector col{root, rootCanon, profile.kind, false, true, webpOk, {}, result};
            col.scanDirectory(result.rootDir, cancelFlag);
            break;
        }
        }
    }

    if (result.skippedUnsupportedFormatCount > 0) {
        result.warnings.append(
            QStringLiteral("Skipped %1 .webp image(s): current Qt imageformats lacks webp decoder (qwebp.dll).")
                .arg(result.skippedUnsupportedFormatCount));
    }

    std::sort(result.items.begin(), result.items.end(), [kind = result.engineKind](const ScannedImageItem &a, const ScannedImageItem &b) {
        if (a.likelyLogo != b.likelyLogo)
            return !a.likelyLogo && b.likelyLogo;
        if (kind == engine::EngineKind::RpgMakerMv || kind == engine::EngineKind::RpgMakerMz) {
            const int pa = rpgMakerSubdirPriority(a.relPath.toLower());
            const int pb = rpgMakerSubdirPriority(b.relPath.toLower());
            if (pa != pb)
                return pa < pb;
        } else if (kind == engine::EngineKind::UnityMono || kind == engine::EngineKind::UnityIl2Cpp) {
            auto langOf = [](const QString &rel) -> QString {
                const QStringList parts = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
                // BepInEx/Translation/<lang>/Texture/...
                if (parts.size() >= 4
                    && parts[0].compare(QLatin1String("BepInEx"), Qt::CaseInsensitive) == 0
                    && parts[1].compare(QLatin1String("Translation"), Qt::CaseInsensitive) == 0) {
                    return parts[2];
                }
                return {};
            };
            const int pa = unityLangPriority(langOf(a.relPath));
            const int pb = unityLangPriority(langOf(b.relPath));
            if (pa != pb)
                return pa < pb;
        }
        const int cmp = a.relPath.compare(b.relPath, Qt::CaseInsensitive);
        if (cmp != 0)
            return cmp < 0;
        return a.relPath < b.relPath;
    });

    result.elapsedMs = timer.elapsed();
    return result;
}

} // namespace imgtr
