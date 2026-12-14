#pragma once

#include "image_translate/ImageBatchTranslator.h"
#include "json.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageWriter>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <string>

namespace imgtr::batch_detail {

using Json = nlohmann::json;

inline std::string toUtf8Std(const QString &s)
{
    const QByteArray ba = s.toUtf8();
    return std::string(ba.constData(), size_t(ba.size()));
}

inline QString fromUtf8Std(const std::string &s)
{
    return QString::fromUtf8(s.data(), int(s.size()));
}

inline QString resolveBaseDir(const QString &progressDirOverride)
{
    if (!progressDirOverride.trimmed().isEmpty())
        return QDir::cleanPath(progressDirOverride.trimmed());
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
           + QStringLiteral("/image_translate");
}

inline QString fileSha256Hex(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f))
        return {};
    return QString::fromLatin1(h.result().toHex());
}

inline const char *statusToWire(ImageJobStatus st)
{
    switch (st) {
    case ImageJobStatus::Pending: return "pending";
    case ImageJobStatus::Translated: return "ok";
    case ImageJobStatus::SkippedLogo: return "skipped_logo";
    case ImageJobStatus::SkippedNoText: return "skipped_notext";
    case ImageJobStatus::Failed: return "failed";
    }
    return "pending";
}

inline ImageJobStatus statusFromWire(const std::string &s)
{
    if (s == "ok") return ImageJobStatus::Translated;
    if (s == "skipped_logo") return ImageJobStatus::SkippedLogo;
    if (s == "skipped_notext") return ImageJobStatus::SkippedNoText;
    if (s == "failed") return ImageJobStatus::Failed;
    return ImageJobStatus::Pending;
}

inline bool isSafeRelPath(const QString &rel)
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

inline QString cleanCanonicalPath(const QFileInfo &fi)
{
    const QString c = fi.canonicalFilePath();
    return c.isEmpty() ? QString() : QDir::cleanPath(c);
}

inline bool isInsideCanonicalRoot(const QString &rootCanon, const QString &targetCanon, bool allowEqual)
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

inline bool hasNoLinkAncestor(const QDir &root, const QString &absPath)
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

inline bool isSafeRelativeToGame(const QString &gameDir, const QString &absPath, const QString &relPath = {})
{
    if (gameDir.trimmed().isEmpty() || absPath.trimmed().isEmpty())
        return false;
    if (!relPath.isEmpty() && !isSafeRelPath(relPath))
        return false;
    const QDir root(gameDir);
    const QString rel = root.relativeFilePath(absPath);
    if (!isSafeRelPath(rel))
        return false;
    const QFileInfo rootFi(gameDir);
    const QFileInfo fi(absPath);
    if (!rootFi.exists() || !rootFi.isDir())
        return false;
    if (!fi.exists() || !fi.isFile() || fi.isSymLink() || fi.isJunction())
        return false;
    if (!hasNoLinkAncestor(root, absPath))
        return false;
    return isInsideCanonicalRoot(cleanCanonicalPath(rootFi), cleanCanonicalPath(fi), false);
}

inline bool isSafeStagedFile(const QString &stagedRoot, const QString &stagedPath)
{
    if (stagedRoot.trimmed().isEmpty() || stagedPath.trimmed().isEmpty())
        return false;
    const QString norm = QString(stagedPath).replace(QLatin1Char('\\'), QLatin1Char('/'));
    for (const QString &seg : norm.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (seg == QLatin1String(".."))
            return false;
    }
    const QFileInfo rootFi(stagedRoot);
    if (!rootFi.exists() || !rootFi.isDir() || rootFi.isSymLink() || rootFi.isJunction())
        return false;
    const QFileInfo fi(stagedPath);
    if (!fi.exists() || !fi.isFile() || fi.isSymLink() || fi.isJunction() || fi.size() <= 0)
        return false;
    const QDir root(stagedRoot);
    if (!hasNoLinkAncestor(root, stagedPath))
        return false;
    return isInsideCanonicalRoot(cleanCanonicalPath(rootFi), cleanCanonicalPath(fi), false);
}

inline QString normalizeDirKey(const QString &dir)
{
    const QFileInfo fi(dir);
    const QString canon = fi.canonicalFilePath();
    const QString base = canon.isEmpty() ? fi.absoluteFilePath() : canon;
    return QDir::cleanPath(base).toLower();
}

inline bool supportsWebpWrite()
{
    for (const QByteArray &f : QImageWriter::supportedImageFormats()) {
        if (f.toLower() == "webp")
            return true;
    }
    return false;
}

inline QByteArray serializeNdjsonLine(const ImageJobRecord &rec, bool needsLeadingNewline)
{
    Json obj = {
        {"rel", toUtf8Std(rec.relPath)},
        {"sha256", toUtf8Std(rec.sourceSha256)},
        {"size", rec.fileSize},
        {"mtime", rec.mtimeMs},
        {"backend", rec.backend},
        {"skipLogos", rec.skipLogos},
        {"status", statusToWire(rec.status)},
        {"blocks", rec.blockCount},
        {"detail", toUtf8Std(rec.detail)},
        {"staged", toUtf8Std(rec.stagedPngPath)}
    };
    const std::string dumped = obj.dump();
    QByteArray line;
    line.reserve(int(dumped.size()) + 2);
    if (needsLeadingNewline)
        line.append('\n');
    line.append(dumped.data(), int(dumped.size()));
    line.append('\n');
    return line;
}

inline bool prepareNdjsonAppend(const QString &path, bool &needsLeadingNewlineOut)
{
    needsLeadingNewlineOut = false;
    if (path.isEmpty())
        return true;
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath()))
        return false;
    if (fi.exists() && fi.size() > 0) {
        QFile check(path);
        if (check.open(QIODevice::ReadOnly) && check.seek(check.size() - 1)) {
            char lastCh = '\n';
            if (check.read(&lastCh, 1) == 1 && lastCh != '\n')
                needsLeadingNewlineOut = true;
        }
    }
    return true;
}

} // namespace imgtr::batch_detail
