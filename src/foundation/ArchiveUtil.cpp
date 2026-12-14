// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "foundation/ArchiveUtil.h"

#include "foundation/SafeFs.h"
#include "miniz.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <cstring>

namespace agt::archive {

namespace {

constexpr quint32 kUnixModeMask = 0xF000u;
constexpr quint32 kUnixRegular = 0x8000u;
constexpr quint32 kUnixDir = 0x4000u;
constexpr quint32 kUnixSymlink = 0xA000u;
constexpr quint32 kNtfsReparseAttr = 0x0400u;

quint16 readLe16(const QByteArray &b, qsizetype off)
{
    return quint16(quint8(b[off])) | (quint16(quint8(b[off + 1])) << 8);
}

quint32 readLe32(const QByteArray &b, qsizetype off)
{
    return quint32(quint8(b[off]))
         | (quint32(quint8(b[off + 1])) << 8)
         | (quint32(quint8(b[off + 2])) << 16)
         | (quint32(quint8(b[off + 3])) << 24);
}

QString minizErrorText(mz_zip_archive *zip, const QString &prefix)
{
    const mz_zip_error code = mz_zip_get_last_error(zip);
    const char *desc = mz_zip_get_error_string(code);
    return QStringLiteral("%1: %2").arg(prefix, QString::fromLatin1(desc ? desc : "unknown miniz error"));
}

struct FileReadCtx {
    QFile *file = nullptr;
    quint64 baseOffset = 0;
    quint64 zipSize = 0;
};

size_t qfileReadCallback(void *pOpaque, mz_uint64 file_ofs, void *pBuf, size_t n)
{
    auto *ctx = static_cast<FileReadCtx *>(pOpaque);
    if (!ctx || !ctx->file || file_ofs >= ctx->zipSize || n == 0)
        return 0;

    const quint64 avail = ctx->zipSize - quint64(file_ofs);
    const size_t toRead = static_cast<size_t>(std::min<quint64>(avail, quint64(n)));
    const qint64 absPos = qint64(ctx->baseOffset + quint64(file_ofs));
    if (ctx->file->pos() != absPos && !ctx->file->seek(absPos))
        return 0;

    size_t total = 0;
    auto *dst = static_cast<char *>(pBuf);
    while (total < toRead) {
        const qint64 got = ctx->file->read(dst + total, qint64(toRead - total));
        if (got <= 0)
            break;
        total += size_t(got);
    }
    return total;
}

struct AtomicWriteCtx {
    fs::AtomicTempFile *file = nullptr;
    bool failed = false;
};

size_t atomicTempWriteCallback(void *pOpaque, mz_uint64 file_ofs, const void *pBuf, size_t n)
{
    auto *ctx = static_cast<AtomicWriteCtx *>(pOpaque);
    if (!ctx || !ctx->file || ctx->failed)
        return 0;
    if (ctx->file->pos() != qint64(file_ofs) && !ctx->file->seek(qint64(file_ofs))) {
        ctx->failed = true;
        return 0;
    }
    const qint64 written = ctx->file->write(static_cast<const char *>(pBuf), qint64(n));
    if (written < 0 || size_t(written) != n) {
        ctx->failed = true;
        return 0;
    }
    return size_t(written);
}

struct BoundedExtractCtx {
    QIODevice *outDevice = nullptr;
    QByteArray *outBuffer = nullptr;
    const Limits *limits = nullptr;
    quint64 maxSingleBytes = 0;
    quint64 compSize = 0;
    quint64 entryWritten = 0;
    quint64 *totalWritten = nullptr;
    bool limitExceeded = false;
    bool ioFailed = false;
    QString error;
};

size_t boundedExtractCallback(void *pOpaque, mz_uint64 /*file_ofs*/, const void *pBuf, size_t n)
{
    auto *ctx = static_cast<BoundedExtractCtx *>(pOpaque);
    if (!ctx || ctx->limitExceeded || ctx->ioFailed)
        return 0;
    if (n == 0)
        return 0;

    const quint64 nextEntry = ctx->entryWritten + quint64(n);
    if (nextEntry < ctx->entryWritten || nextEntry > ctx->maxSingleBytes) {
        ctx->limitExceeded = true;
        ctx->error = QStringLiteral("Archive entry exceeded maximum uncompressed size limit");
        return 0;
    }
    if (ctx->totalWritten && ctx->limits) {
        const quint64 nextTotal = *ctx->totalWritten + quint64(n);
        if (nextTotal < *ctx->totalWritten || nextTotal > ctx->limits->maxTotalBytes) {
            ctx->limitExceeded = true;
            ctx->error = QStringLiteral("Archive exceeded maximum total uncompressed size limit");
            return 0;
        }
    }
    if (ctx->limits && nextEntry > ctx->limits->ratioCheckThresholdBytes) {
        if (ctx->compSize == 0 || (nextEntry / ctx->compSize) > ctx->limits->maxInflationRatio) {
            ctx->limitExceeded = true;
            ctx->error = QStringLiteral("Archive entry exceeded maximum inflation ratio (possible zip bomb)");
            return 0;
        }
    }

    if (ctx->outDevice) {
        const qint64 written = ctx->outDevice->write(static_cast<const char *>(pBuf), qint64(n));
        if (written < 0 || size_t(written) != n) {
            ctx->ioFailed = true;
            ctx->error = ctx->outDevice->errorString();
            return 0;
        }
    } else if (ctx->outBuffer) {
        ctx->outBuffer->append(static_cast<const char *>(pBuf), qsizetype(n));
    }

    ctx->entryWritten = nextEntry;
    if (ctx->totalWritten)
        *ctx->totalWritten += quint64(n);
    return n;
}

bool findZipBaseOffsetInTail(const QByteArray &tail,
                             quint64 fileSize,
                             quint64 tailStart,
                             const std::function<bool(quint64, quint32 &)> &readSigAt,
                             quint64 &outBaseOffset,
                             QString *err)
{
    if (fileSize < 22ULL || tail.size() < 22) {
        if (err) *err = QStringLiteral("File is too small to be a ZIP archive");
        return false;
    }

    for (qsizetype pos = tail.size() - 22; pos >= 0; --pos) {
        if (readLe32(tail, pos) != 0x06054B50u)
            continue;
        const quint16 commentLen = readLe16(tail, pos + 20);
        if (pos + 22 + qsizetype(commentLen) != tail.size())
            continue;

        const quint64 eocdAbs = tailStart + quint64(pos);
        const quint32 cdSize = readLe32(tail, pos + 12);
        const quint32 cdOffset = readLe32(tail, pos + 16);

        // ZIP64 sentinel: defer offset handling to miniz (non-fused standard ZIP64)
        if (cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu) {
            outBaseOffset = 0;
            return true;
        }
        if (quint64(cdSize) > eocdAbs)
            continue;
        const quint64 cdAbs = eocdAbs - quint64(cdSize);
        if (quint64(cdOffset) > cdAbs)
            continue;

        if (cdSize > 0) {
            quint32 sig = 0;
            if (!readSigAt(cdAbs, sig) || sig != 0x02014B50u)
                continue;
        }

        const quint64 baseOffset = cdAbs - quint64(cdOffset);
        if (baseOffset >= fileSize && !(fileSize == 22ULL && baseOffset == 0ULL))
            continue;

        outBaseOffset = baseOffset;
        return true;
    }

    if (err) *err = QStringLiteral("End of central directory signature not found");
    return false;
}

bool readEntryFullName(mz_zip_archive *zip, mz_uint idx, QString *outName, QString *err)
{
    const mz_uint needed = mz_zip_reader_get_filename(zip, idx, nullptr, 0);
    if (needed == 0 || needed > 4096u) {
        if (err) *err = QStringLiteral("Invalid or excessively long archive entry filename");
        return false;
    }
    QByteArray nameBuf(qsizetype(needed), '\0');
    const mz_uint got = mz_zip_reader_get_filename(zip, idx, nameBuf.data(), needed);
    if (got == 0) {
        if (err) *err = minizErrorText(zip, QStringLiteral("Failed reading entry filename"));
        return false;
    }
    const qsizetype strLen = qsizetype(strnlen(nameBuf.constData(), size_t(got)));
    if (strLen + 1 != qsizetype(got)) {
        if (err) *err = QStringLiteral("Archive entry filename contains embedded NUL byte (rejected)");
        return false;
    }
    *outName = QString::fromUtf8(nameBuf.constData(), strLen);
    return true;
}

} // namespace

// =========================================================================
// Public helpers
// =========================================================================

bool findZipBaseOffset(QFile &file, quint64 &outBaseOffset, QString *err)
{
    outBaseOffset = 0;
    if (!file.isOpen()) {
        if (err) *err = QStringLiteral("File is not open");
        return false;
    }
    const qint64 signedSize = file.size();
    if (signedSize < 22) {
        if (err) *err = QStringLiteral("File is too small to be a ZIP archive");
        return false;
    }
    const quint64 fileSize = quint64(signedSize);
    const quint64 tailLen = std::min<quint64>(fileSize, 65536ULL + 22ULL);
    const quint64 tailStart = fileSize - tailLen;
    if (!file.seek(qint64(tailStart))) {
        if (err) *err = file.errorString();
        return false;
    }
    const QByteArray tail = file.read(qint64(tailLen));
    auto readSigAt = [&file](quint64 offset, quint32 &sigOut) -> bool {
        if (!file.seek(qint64(offset)))
            return false;
        const QByteArray b = file.read(4);
        if (b.size() != 4)
            return false;
        sigOut = readLe32(b, 0);
        return true;
    };
    return findZipBaseOffsetInTail(tail, fileSize, tailStart, readSigAt, outBaseOffset, err);
}

bool isSafeEntryName(const QString &rawName, QString *cleanRelOut, bool *isDotRootOut)
{
    if (cleanRelOut) cleanRelOut->clear();
    if (isDotRootOut) *isDotRootOut = false;

    QString s = rawName;
    if (s.endsWith(QLatin1Char('\r')))
        s.chop(1);
    if (s.isEmpty() || s.contains(QLatin1Char('\\')))
        return false;
    for (const QChar ch : s) {
        const ushort u = ch.unicode();
        if (u < 0x20u || u == 0x7Fu || ch == QLatin1Char(':'))
            return false;
    }
    if (s == QLatin1String(".") || s == QLatin1String("./")) {
        if (isDotRootOut) *isDotRootOut = true;
        return true;
    }
    if (!fs::isSafeRelativePath(s))
        return false;

    while (s.startsWith(QLatin1String("./")))
        s.remove(0, 2);
    if (cleanRelOut)
        *cleanRelOut = s;
    return true;
}

// =========================================================================
// ZipReader
// =========================================================================

struct ZipReader::Impl {
    QFile file;
    QByteArray memoryOwner;
    FileReadCtx ioCtx;
    mz_zip_archive zip{};
    bool open = false;
    quint64 baseOffset = 0;
    Limits limits;
    QVector<EntryInfo> entries;

    void close()
    {
        if (open) {
            mz_zip_reader_end(&zip);
            open = false;
        }
        std::memset(&zip, 0, sizeof(zip));
        if (file.isOpen())
            file.close();
        memoryOwner.clear();
        ioCtx = {};
        baseOffset = 0;
        entries.clear();
    }

    bool indexAndValidateEntries(QString *err)
    {
        entries.clear();
        const mz_uint totalFiles = mz_zip_reader_get_num_files(&zip);
        if (totalFiles > limits.maxEntries) {
            if (err) {
                *err = QStringLiteral("Archive entry count (%1) exceeds limit (%2)")
                           .arg(totalFiles)
                           .arg(limits.maxEntries);
            }
            return false;
        }

        entries.reserve(qsizetype(totalFiles));
        quint64 totalUncomp = 0;
        for (mz_uint i = 0; i < totalFiles; ++i) {
            mz_zip_archive_file_stat st{};
            if (!mz_zip_reader_file_stat(&zip, i, &st)) {
                if (err) *err = minizErrorText(&zip, QStringLiteral("Failed reading archive entry stat"));
                return false;
            }
            if (st.m_is_encrypted || (st.m_bit_flag & 0x0001u) != 0) {
                if (err) *err = QStringLiteral("Archive contains encrypted entry (rejected)");
                return false;
            }
            const quint32 unixMode = (st.m_external_attr >> 16) & kUnixModeMask;
            if (unixMode == kUnixSymlink) {
                if (err) *err = QStringLiteral("Archive contains POSIX symlink entry (rejected)");
                return false;
            }
            if (unixMode != 0 && unixMode != kUnixRegular && unixMode != kUnixDir) {
                if (err) *err = QStringLiteral("Archive contains unsupported special POSIX file entry (rejected)");
                return false;
            }
            if ((st.m_external_attr & kNtfsReparseAttr) != 0) {
                if (err) *err = QStringLiteral("Archive contains NTFS reparse point entry (rejected)");
                return false;
            }

            QString rawName;
            if (!readEntryFullName(&zip, i, &rawName, err))
                return false;

            QString cleanRel;
            bool isDotRoot = false;
            if (!isSafeEntryName(rawName, &cleanRel, &isDotRoot)) {
                if (err) *err = QStringLiteral("Archive contains unsafe entry path (rejected): %1").arg(rawName);
                return false;
            }

            const bool isDir = (st.m_is_directory != 0) || isDotRoot || rawName.endsWith(QLatin1Char('/'));
            if (!isDir) {
                if (st.m_method != 0 && st.m_method != 8) {
                    if (err) {
                        *err = QStringLiteral("Archive entry uses unsupported compression method %1: %2")
                                   .arg(st.m_method)
                                   .arg(rawName);
                    }
                    return false;
                }
                if (st.m_uncomp_size > limits.maxSingleEntryBytes) {
                    if (err) {
                        *err = QStringLiteral("Archive entry '%1' uncompressed size (%2) exceeds limit (%3)")
                                   .arg(rawName)
                                   .arg(quint64(st.m_uncomp_size))
                                   .arg(limits.maxSingleEntryBytes);
                    }
                    return false;
                }
                if (quint64(st.m_uncomp_size) > limits.maxTotalBytes - totalUncomp) {
                    if (err) *err = QStringLiteral("Archive total uncompressed size exceeds safety limit");
                    return false;
                }
                totalUncomp += quint64(st.m_uncomp_size);
                if (st.m_uncomp_size > limits.ratioCheckThresholdBytes) {
                    if (st.m_comp_size == 0 || (st.m_uncomp_size / st.m_comp_size) > limits.maxInflationRatio) {
                        if (err) {
                            *err = QStringLiteral("Archive entry '%1' exceeds maximum inflation ratio (zip bomb)")
                                       .arg(rawName);
                        }
                        return false;
                    }
                }
            }

            EntryInfo info;
            info.index = i;
            info.name = cleanRel;
            if (isDir && !info.name.isEmpty() && !info.name.endsWith(QLatin1Char('/')))
                info.name += QLatin1Char('/');
            info.rawName = rawName;
            info.method = st.m_method;
            info.crc32 = st.m_crc32;
            info.compressedSize = st.m_comp_size;
            info.uncompressedSize = st.m_uncomp_size;
            info.externalAttr = st.m_external_attr;
            info.isDirectory = isDir;
            info.isEncrypted = (st.m_is_encrypted != 0);
            entries.push_back(std::move(info));
        }
        return true;
    }
};

ZipReader::ZipReader() : m_impl(std::make_unique<Impl>()) {}
ZipReader::~ZipReader() { close(); }

void ZipReader::close()
{
    if (m_impl)
        m_impl->close();
}

bool ZipReader::isOpen() const noexcept { return m_impl && m_impl->open; }
quint64 ZipReader::zipBaseOffset() const noexcept { return m_impl ? m_impl->baseOffset : 0; }

const QVector<EntryInfo> &ZipReader::entries() const noexcept
{
    static const QVector<EntryInfo> kEmpty;
    return m_impl ? m_impl->entries : kEmpty;
}

bool ZipReader::openFile(const QString &path, QString *err, const Limits &limits)
{
    close();
    m_impl->limits = limits;
    m_impl->file.setFileName(path);
    if (!m_impl->file.open(QIODevice::ReadOnly)) {
        if (err) *err = m_impl->file.errorString();
        return false;
    }

    quint64 base = 0;
    if (!findZipBaseOffset(m_impl->file, base, err)) {
        close();
        return false;
    }
    const quint64 fileSize = quint64(m_impl->file.size());
    const quint64 zipSize = fileSize - base;

    m_impl->baseOffset = base;
    m_impl->ioCtx = FileReadCtx{&m_impl->file, base, zipSize};

    mz_zip_zero_struct(&m_impl->zip);
    m_impl->zip.m_pRead = &qfileReadCallback;
    m_impl->zip.m_pIO_opaque = &m_impl->ioCtx;
    if (!mz_zip_reader_init(&m_impl->zip, zipSize, 0)) {
        if (err) *err = minizErrorText(&m_impl->zip, QStringLiteral("Failed to open ZIP archive"));
        close();
        return false;
    }
    m_impl->open = true;

    if (!m_impl->indexAndValidateEntries(err)) {
        close();
        return false;
    }
    return true;
}

bool ZipReader::openMemory(const QByteArray &bytes, QString *err, const Limits &limits)
{
    close();
    if (bytes.size() < 22) {
        if (err) *err = QStringLiteral("Buffer is too small to be a ZIP archive");
        return false;
    }
    m_impl->limits = limits;
    m_impl->memoryOwner = bytes;

    const quint64 totalSize = quint64(bytes.size());
    const quint64 tailLen = std::min<quint64>(totalSize, 65536ULL + 22ULL);
    const quint64 tailStart = totalSize - tailLen;
    const QByteArray tail = bytes.mid(qsizetype(tailStart), qsizetype(tailLen));
    auto readSigAt = [&bytes](quint64 offset, quint32 &sigOut) -> bool {
        if (offset + 4 > quint64(bytes.size()))
            return false;
        sigOut = readLe32(bytes, qsizetype(offset));
        return true;
    };
    quint64 base = 0;
    if (!findZipBaseOffsetInTail(tail, totalSize, tailStart, readSigAt, base, err)) {
        close();
        return false;
    }
    m_impl->baseOffset = base;

    mz_zip_zero_struct(&m_impl->zip);
    const char *zipPtr = m_impl->memoryOwner.constData() + base;
    const size_t zipLen = size_t(totalSize - base);
    if (!mz_zip_reader_init_mem(&m_impl->zip, zipPtr, zipLen, 0)) {
        if (err) *err = minizErrorText(&m_impl->zip, QStringLiteral("Failed to open ZIP from memory"));
        close();
        return false;
    }
    m_impl->open = true;

    if (!m_impl->indexAndValidateEntries(err)) {
        close();
        return false;
    }
    return true;
}

bool ZipReader::readEntry(quint32 index, QByteArray &outBytes, QString *err, quint64 maxBytesOverride) const
{
    outBytes.clear();
    if (!isOpen() || index >= quint32(m_impl->entries.size())) {
        if (err) *err = QStringLiteral("Invalid archive state or entry index");
        return false;
    }
    const EntryInfo &e = m_impl->entries[qsizetype(index)];
    if (e.isDirectory)
        return true;

    const quint64 maxBytes = (maxBytesOverride > 0) ? maxBytesOverride : m_impl->limits.maxSingleEntryBytes;
    if (e.uncompressedSize > maxBytes) {
        if (err) *err = QStringLiteral("Entry size exceeds extraction limit");
        return false;
    }
    outBytes.reserve(qsizetype(std::min<quint64>(e.uncompressedSize, 16ULL * 1024ULL * 1024ULL)));

    BoundedExtractCtx ctx;
    ctx.outBuffer = &outBytes;
    ctx.limits = &m_impl->limits;
    ctx.maxSingleBytes = maxBytes;
    ctx.compSize = e.compressedSize;

    // mz_zip_reader_extract_to_callback is non-const in miniz API (updates last_error)
    auto *zipMut = const_cast<mz_zip_archive *>(&m_impl->zip);
    if (!mz_zip_reader_extract_to_callback(zipMut, index, &boundedExtractCallback, &ctx, 0)) {
        outBytes.clear();
        if (err) {
            *err = !ctx.error.isEmpty()
                ? ctx.error
                : minizErrorText(zipMut, QStringLiteral("Failed extracting archive entry"));
        }
        return false;
    }
    return true;
}

bool ZipReader::readEntry(const EntryInfo &entry, QByteArray &outBytes, QString *err) const
{
    return readEntry(entry.index, outBytes, err, 0);
}

// =========================================================================
// Free functions
// =========================================================================

namespace {

bool extractOpenedReader(ZipReader &reader, const QString &destDir, const Limits &limits, QString *err)
{
    if (destDir.isEmpty()) {
        if (err) *err = QStringLiteral("Destination directory is empty");
        return false;
    }
    if (!QDir().mkpath(destDir)) {
        if (err) *err = QStringLiteral("Failed to create destination directory: %1").arg(destDir);
        return false;
    }

    const QDir dest(destDir);
    quint64 totalWritten = 0;

    for (const EntryInfo &e : reader.entries()) {
        if (e.name.isEmpty())
            continue; // harmless "." / "./" root entry

        QString targetRel = e.name;
        if (targetRel.endsWith(QLatin1Char('/')))
            targetRel.chop(1);
        if (targetRel.isEmpty())
            continue;

        const QString targetPath = dest.filePath(targetRel);
        if (!fs::canonicalInsideRoot(destDir, targetPath)) {
            if (err) *err = QStringLiteral("Extraction target escapes destination root: %1").arg(e.rawName);
            return false;
        }

        if (e.isDirectory) {
            const QFileInfo dirFi(targetPath);
            if (dirFi.isSymLink() || dirFi.isJunction()) {
                if (err) *err = QStringLiteral("Refusing to traverse symlink/junction at %1").arg(targetPath);
                return false;
            }
            if (!QDir().mkpath(targetPath)) {
                if (err) *err = QStringLiteral("Failed to create directory: %1").arg(targetPath);
                return false;
            }
            continue;
        }

        const QString parentDir = QFileInfo(targetPath).absolutePath();
        if (!fs::canonicalInsideRoot(destDir, parentDir) || !QDir().mkpath(parentDir)) {
            if (err) *err = QStringLiteral("Failed to prepare parent directory for %1").arg(e.rawName);
            return false;
        }
        // Re-verify after parent creation in case an intermediate symlink already existed
        if (!fs::canonicalInsideRoot(destDir, targetPath)) {
            if (err) *err = QStringLiteral("Extraction target escapes destination root: %1").arg(e.rawName);
            return false;
        }
        const QFileInfo targetFi(targetPath);
        if (targetFi.isSymLink() || targetFi.isJunction()) {
            if (err) *err = QStringLiteral("Refusing to overwrite symlink/junction: %1").arg(targetPath);
            return false;
        }

        fs::AtomicTempFile out(targetPath);
        if (!out.open()) {
            if (err) *err = QStringLiteral("Failed to open %1 for extraction: %2").arg(targetPath, out.errorString());
            return false;
        }

        BoundedExtractCtx ctx;
        ctx.outDevice = out.device();
        ctx.limits = &limits;
        ctx.maxSingleBytes = limits.maxSingleEntryBytes;
        ctx.compSize = e.compressedSize;
        ctx.totalWritten = &totalWritten;

        if (!mz_zip_reader_extract_to_callback(&reader.impl()->zip, e.index, &boundedExtractCallback, &ctx, 0)) {
            out.cancelWriting();
            if (err) {
                *err = !ctx.error.isEmpty()
                    ? ctx.error
                    : minizErrorText(&reader.impl()->zip, QStringLiteral("Failed extracting %1").arg(e.rawName));
            }
            return false;
        }
        if (!out.commit()) {
            if (err) *err = QStringLiteral("Failed to commit extracted file %1: %2").arg(targetPath, out.errorString());
            return false;
        }
    }
    return true;
}

} // namespace

bool listAndVerifyEntries(const QString &zipPath, QStringList *safeRelPaths, QString *err, const Limits &limits)
{
    if (safeRelPaths)
        safeRelPaths->clear();
    ZipReader reader;
    if (!reader.openFile(zipPath, err, limits))
        return false;
    if (safeRelPaths) {
        safeRelPaths->reserve(reader.entries().size());
        for (const EntryInfo &e : reader.entries()) {
            if (!e.name.isEmpty())
                safeRelPaths->append(e.name);
        }
    }
    return true;
}

bool extractFile(const QString &zipPath, const QString &destDir, QString *err, const Limits &limits)
{
    ZipReader reader;
    if (!reader.openFile(zipPath, err, limits))
        return false;
    return extractOpenedReader(reader, destDir, limits, err);
}

bool extractMemory(const QByteArray &zipBytes, const QString &destDir, QString *err, const Limits &limits)
{
    ZipReader reader;
    if (!reader.openMemory(zipBytes, err, limits))
        return false;
    return extractOpenedReader(reader, destDir, limits, err);
}

bool isValidZipBytes(const QByteArray &data, QString *err, const Limits &limits)
{
    ZipReader reader;
    return reader.openMemory(data, err, limits);
}

bool containsExtension(const QByteArray &zipBytes, const QString &extension, const Limits &limits)
{
    if (extension.isEmpty())
        return false;
    ZipReader reader;
    if (!reader.openMemory(zipBytes, nullptr, limits))
        return false;
    for (const EntryInfo &e : reader.entries()) {
        if (!e.isDirectory && e.name.endsWith(extension, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

bool rebuildWithReplacements(const QString &zipPath,
                             const QHash<QString, QByteArray> &replacements,
                             QString *err,
                             const Limits &limits)
{
    ZipReader reader;
    if (!reader.openFile(zipPath, err, limits))
        return false;
    if (reader.zipBaseOffset() > 0) {
        if (err) {
            *err = QStringLiteral("archive-fused-exe-rebuild-unsupported: cannot rebuild fused archive with base offset %1")
                       .arg(reader.zipBaseOffset());
        }
        return false;
    }

    const QString parentDir = QFileInfo(zipPath).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        if (err) *err = QStringLiteral("Failed to create parent directory for %1").arg(zipPath);
        return false;
    }

    fs::AtomicTempFile out(zipPath);
    if (!out.open()) {
        if (err) *err = QStringLiteral("Failed to open temporary output for %1: %2").arg(zipPath, out.errorString());
        return false;
    }

    AtomicWriteCtx writeCtx{&out, false};
    mz_zip_archive writer{};
    mz_zip_zero_struct(&writer);
    writer.m_pWrite = &atomicTempWriteCallback;
    writer.m_pIO_opaque = &writeCtx;

    if (!mz_zip_writer_init(&writer, 0)) {
        out.cancelWriting();
        if (err) *err = minizErrorText(&writer, QStringLiteral("Failed to initialize ZIP writer"));
        return false;
    }

    bool ok = true;
    for (const EntryInfo &e : reader.entries()) {
        auto it = replacements.constFind(e.name);
        if (it == replacements.constEnd())
            it = replacements.constFind(e.rawName);

        if (it != replacements.constEnd()) {
            const QByteArray nameUtf8 = e.rawName.toUtf8();
            const QByteArray &newBytes = it.value();
            if (!mz_zip_writer_add_mem(&writer,
                                       nameUtf8.constData(),
                                       newBytes.constData(),
                                       size_t(newBytes.size()),
                                       MZ_DEFAULT_COMPRESSION)) {
                if (err) *err = minizErrorText(&writer, QStringLiteral("Failed writing replaced entry %1").arg(e.rawName));
                ok = false;
                break;
            }
        } else {
            // Zero-recompression passthrough of untouched entries (preserves STORE/DEFLATE/CRC verbatim)
            if (!mz_zip_writer_add_from_zip_reader(&writer, &reader.impl()->zip, e.index)) {
                if (err) *err = minizErrorText(&writer, QStringLiteral("Failed copying entry %1").arg(e.rawName));
                ok = false;
                break;
            }
        }
    }

    if (ok && !mz_zip_writer_finalize_archive(&writer)) {
        if (err) *err = minizErrorText(&writer, QStringLiteral("Failed finalizing rebuilt ZIP archive"));
        ok = false;
    }
    mz_zip_writer_end(&writer);

    // Critical Windows handle ordering: close source QFile on zipPath BEFORE committing AtomicTempFile!
    reader.close();

    if (!ok || writeCtx.failed) {
        out.cancelWriting();
        return false;
    }
    if (!out.commit()) {
        if (err) *err = QStringLiteral("Failed to commit rebuilt ZIP %1: %2").arg(zipPath, out.errorString());
        return false;
    }
    return true;
}

bool createZip(const QString &zipPath, const QList<QPair<QString, QByteArray>> &entries, QString *err)
{
    const QString parentDir = QFileInfo(zipPath).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        if (err) *err = QStringLiteral("Failed to create parent directory for %1").arg(zipPath);
        return false;
    }

    fs::AtomicTempFile out(zipPath);
    if (!out.open()) {
        if (err) *err = QStringLiteral("Failed to open %1 for writing: %2").arg(zipPath, out.errorString());
        return false;
    }

    AtomicWriteCtx writeCtx{&out, false};
    mz_zip_archive writer{};
    mz_zip_zero_struct(&writer);
    writer.m_pWrite = &atomicTempWriteCallback;
    writer.m_pIO_opaque = &writeCtx;

    if (!mz_zip_writer_init(&writer, 0)) {
        out.cancelWriting();
        if (err) *err = minizErrorText(&writer, QStringLiteral("Failed to initialize ZIP writer"));
        return false;
    }

    bool ok = true;
    for (const auto &entry : entries) {
        const QByteArray nameUtf8 = entry.first.toUtf8();
        const QByteArray &data = entry.second;
        if (!mz_zip_writer_add_mem(&writer,
                                   nameUtf8.constData(),
                                   data.constData(),
                                   size_t(data.size()),
                                   MZ_DEFAULT_COMPRESSION)) {
            if (err) *err = minizErrorText(&writer, QStringLiteral("Failed adding entry %1").arg(entry.first));
            ok = false;
            break;
        }
    }

    if (ok && !mz_zip_writer_finalize_archive(&writer)) {
        if (err) *err = minizErrorText(&writer, QStringLiteral("Failed finalizing ZIP archive"));
        ok = false;
    }
    mz_zip_writer_end(&writer);

    if (!ok || writeCtx.failed) {
        out.cancelWriting();
        return false;
    }
    if (!out.commit()) {
        if (err) *err = QStringLiteral("Failed to commit ZIP %1: %2").arg(zipPath, out.errorString());
        return false;
    }
    return true;
}

} // namespace agt::archive
