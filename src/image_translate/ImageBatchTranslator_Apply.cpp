#include "ImageBatchTranslator.h"
#include "ImageBatchTranslatorInternal.h"

#include "Deployment.h"
#include "image_translate/RpgMakerCrypto.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QScopeGuard>

namespace imgtr {

using namespace batch_detail;

bool ImageBatchTranslator::saveStagedPng(const QString &stagedRoot,
                                         const ScannedImageItem &item,
                                         const QImage &image,
                                         QString &outPath,
                                         QString *errorOut)
{
    if (stagedRoot.trimmed().isEmpty() || image.isNull()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid staged output arguments");
        return false;
    }
    const QString relPreview = item.stagingPreviewRel.isEmpty()
        ? (item.relPath + QStringLiteral(".png"))
        : item.stagingPreviewRel;
    if (!isSafeRelPath(relPreview)) {
        if (errorOut) *errorOut = QStringLiteral("Unsafe staged relative path: %1").arg(relPreview);
        return false;
    }
    if (!QDir().mkpath(stagedRoot)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create staged root directory");
        return false;
    }
    const QFileInfo rootFi(stagedRoot);
    if (!rootFi.exists() || !rootFi.isDir() || rootFi.isSymLink() || rootFi.isJunction()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid staged root directory");
        return false;
    }
    const QString rootCanon = cleanCanonicalPath(rootFi);

    QString cleanRel = relPreview;
    cleanRel.replace(QLatin1Char('\\'), QLatin1Char('/'));
    cleanRel = QDir::cleanPath(cleanRel);
    outPath = QDir(stagedRoot).filePath(cleanRel);

    const QFileInfo fi(outPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create staged directory");
        return false;
    }
    const QFileInfo dirFi(fi.absolutePath());
    if (!hasNoLinkAncestor(QDir(stagedRoot), fi.absolutePath())
        || !isInsideCanonicalRoot(rootCanon, cleanCanonicalPath(dirFi), true)) {
        outPath.clear();
        if (errorOut) *errorOut = QStringLiteral("Staged path escapes staged root");
        return false;
    }
    if (fi.exists() && (fi.isSymLink() || fi.isJunction() || fi.isDir())) {
        outPath.clear();
        if (errorOut) *errorOut = QStringLiteral("Staged target path is not a regular file");
        return false;
    }

    QSaveFile sf(outPath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = sf.errorString();
        return false;
    }
    if (!image.save(&sf, "PNG") || !sf.commit()) {
        sf.cancelWriting();
        if (errorOut) *errorOut = sf.errorString();
        return false;
    }
    return true;
}

bool ImageBatchTranslator::applyStagedToGame(const QString &gameDir,
                                               const ImageScanResult &scan,
                                               QString *errorOut,
                                               int *appliedCountOut) const
{
    if (appliedCountOut)
        *appliedCountOut = 0;

    if (m_running.load()) {
        if (errorOut) *errorOut = QStringLiteral("Cannot apply staged translations while batch is running");
        return false;
    }
    if (gameDir.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Game directory is empty");
        return false;
    }

    QString expectedGameDir;
    QString stagedDir;
    std::unordered_map<std::string, ImageJobRecord> recordsCopy;
    {
        std::lock_guard<std::mutex> lk(m_stateMutex);
        expectedGameDir = m_gameDir;
        stagedDir = m_stagedDir;
        recordsCopy = m_records;
    }

    if (!expectedGameDir.trimmed().isEmpty()
        && normalizeDirKey(expectedGameDir) != normalizeDirKey(gameDir)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Target game directory (%1) does not match staged batch directory (%2)")
                            .arg(gameDir, expectedGameDir);
        }
        return false;
    }

    struct PendingWrite {
        ScannedImageItem item;
        QString stagedPng;
    };
    QVector<PendingWrite> pending;
    QStringList targetPaths;

    for (const ScannedImageItem &item : scan.items) {
        const auto it = recordsCopy.find(toUtf8Std(item.relPath));
        if (it == recordsCopy.end())
            continue;
        const ImageJobRecord &rec = it->second;
        if (rec.status != ImageJobStatus::Translated)
            continue;

        if (!isSafeRelativeToGame(gameDir, item.absPath, item.relPath)) {
            if (errorOut) *errorOut = QStringLiteral("Unsafe target image path outside game directory: %1").arg(item.relPath);
            return false;
        }
        if (!isSafeStagedFile(stagedDir, rec.stagedPngPath)) {
            if (errorOut) *errorOut = QStringLiteral("Missing or unsafe staged PNG for %1").arg(item.relPath);
            return false;
        }
        const QString currentSha = fileSha256Hex(item.absPath);
        if (rec.sourceSha256.isEmpty() || currentSha.isEmpty() || currentSha != rec.sourceSha256) {
            if (errorOut) *errorOut = QStringLiteral("Source image was modified after staging: %1").arg(item.relPath);
            return false;
        }
        pending.push_back({item, rec.stagedPngPath});
        targetPaths.append(item.absPath);
    }

    if (pending.isEmpty())
        return true;

    if (!deployment::backupPaths(gameDir, targetPaths, errorOut))
        return false;

    int applied = 0;
    const auto finalizeGuard = qScopeGuard([&]() {
        deployment::finishRestorePoint(gameDir,
                                       QStringLiteral("图片翻译写回"),
                                       QStringLiteral("Image translation apply"));
        if (appliedCountOut)
            *appliedCountOut = applied;
    });

    for (const PendingWrite &pw : pending) {
        QFile stagedFile(pw.stagedPng);
        if (!stagedFile.open(QIODevice::ReadOnly)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to read staged PNG: %1").arg(stagedFile.errorString());
            return false;
        }
        const QByteArray stagedPngBytes = stagedFile.readAll();
        stagedFile.close();

        QByteArray outBytes;
        const QString ext = QFileInfo(pw.item.absPath).suffix().toLower();
        if (pw.item.isEncryptedRpgMaker) {
            QByteArray origHeader16;
            QFile origFile(pw.item.absPath);
            if (origFile.open(QIODevice::ReadOnly)) {
                const QByteArray head = origFile.read(16);
                if (head.size() == 16)
                    origHeader16 = head;
            }
            if (!RpgMakerCrypto::encryptBytes(stagedPngBytes, scan.rpgMakerKey16, outBytes, origHeader16, errorOut))
                return false;
        } else if (ext == QLatin1String("png")) {
            outBytes = stagedPngBytes;
        } else {
            const char *fmt = nullptr;
            int quality = -1;
            if (ext == QLatin1String("bmp")) {
                fmt = "BMP";
            } else if (ext == QLatin1String("jpg") || ext == QLatin1String("jpeg")) {
                fmt = "JPG";
                quality = 95;
            } else if (ext == QLatin1String("webp")) {
                if (!supportsWebpWrite()) {
                    if (errorOut) *errorOut = QStringLiteral("Current Qt imageformats lacks WEBP write support for %1").arg(pw.item.relPath);
                    return false;
                }
                fmt = "WEBP";
                quality = 95;
            } else {
                if (errorOut) *errorOut = QStringLiteral("Unsupported target image format '%1' for %2").arg(ext, pw.item.relPath);
                return false;
            }

            QImage img;
            if (!img.loadFromData(stagedPngBytes, "PNG")) {
                if (errorOut) *errorOut = QStringLiteral("Failed to decode staged PNG for %1").arg(pw.item.relPath);
                return false;
            }
            QSaveFile sf(pw.item.absPath);
            if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                if (errorOut) *errorOut = sf.errorString();
                return false;
            }
            if (!img.save(&sf, fmt, quality) || !sf.commit()) {
                sf.cancelWriting();
                if (errorOut) *errorOut = sf.errorString();
                return false;
            }
            ++applied;
            continue;
        }

        QSaveFile sf(pw.item.absPath);
        if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = sf.errorString();
            return false;
        }
        if (sf.write(outBytes) != outBytes.size() || !sf.commit()) {
            sf.cancelWriting();
            if (errorOut) *errorOut = sf.errorString();
            return false;
        }
        ++applied;
    }

    return true;
}

} // namespace imgtr
