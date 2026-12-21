// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "foundation/SafeFs.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUuid>

#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <winioctl.h>
#else
#include <unistd.h>
#endif

namespace agt::fs {

namespace {

#ifdef Q_OS_WIN

QString formatWin32Error(DWORD code, const QString &context)
{
    wchar_t *msgBuf = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        code,
        0,
        reinterpret_cast<LPWSTR>(&msgBuf),
        0,
        nullptr);
    QString detail;
    if (len > 0 && msgBuf) {
        detail = QString::fromWCharArray(msgBuf, int(len)).trimmed();
        LocalFree(msgBuf);
    }
    if (detail.isEmpty())
        return QStringLiteral("%1 (Win32 error %2)").arg(context).arg(code);
    return QStringLiteral("%1 (Win32 %2: %3)").arg(context).arg(code).arg(detail);
}

std::wstring toWin32WidePath(const QString &path)
{
    const QString cleaned = path.startsWith(QStringLiteral("\\\\?\\")) ? path : QDir::cleanPath(path);
    const QString native = QDir::toNativeSeparators(cleaned);
    std::wstring w(reinterpret_cast<const wchar_t *>(native.utf16()), size_t(native.size()));
    if (w.size() >= 248 && w.rfind(L"\\\\?\\", 0) != 0) {
        if (w.rfind(L"\\\\", 0) == 0) {
            w = L"\\\\?\\UNC\\" + w.substr(2);
        } else if (w.size() >= 2 && w[1] == L':') {
            w = L"\\\\?\\" + w;
        }
    }
    return w;
}

QString normalizeFinalWin32Path(std::wstring raw)
{
    if (raw.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        raw = L"\\\\" + raw.substr(8);
    } else if (raw.rfind(L"\\\\?\\", 0) == 0) {
        raw = raw.substr(4);
    }
    QString out = QString::fromWCharArray(raw.c_str(), int(raw.size()));
    out.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (out.size() > 3 && out.endsWith(QLatin1Char('/')))
        out.chop(1);
    return out;
}

bool resolveFinalPathWin32(const QString &existingPath, QString *outFinal)
{
    const std::wstring wide = toWin32WidePath(existingPath);
    HANDLE h = CreateFileW(
        wide.c_str(),
        0, // metadata-only handle: works on directories and locked/read-only files
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;

    const DWORD needed = GetFinalPathNameByHandleW(h, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (needed == 0) {
        CloseHandle(h);
        return false;
    }
    std::wstring buf(needed, L'\0');
    const DWORD written = GetFinalPathNameByHandleW(h, buf.data(), needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (written == 0 || written >= needed)
        return false;
    buf.resize(written);
    if (outFinal)
        *outFinal = normalizeFinalWin32Path(std::move(buf));
    return true;
}

struct MountPointReparseData {
    DWORD ReparseTag;
    WORD ReparseDataLength;
    WORD Reserved;
    WORD SubstituteNameOffset;
    WORD SubstituteNameLength;
    WORD PrintNameOffset;
    WORD PrintNameLength;
    WCHAR PathBuffer[1];
};

#endif

} // namespace

// =========================================================================
// AtomicTempFile (O(1) streaming atomic writer)
// =========================================================================

namespace {

std::atomic<quint64> g_atomicTempSeq{0};

} // namespace

AtomicTempFile::AtomicTempFile(const QString &targetPath)
    : m_targetPath(targetPath)
{
}

AtomicTempFile::~AtomicTempFile()
{
    if (!m_committed) {
        closeAndRemoveTemp();
    }
}

bool AtomicTempFile::open(QString *err)
{
    closeAndRemoveTemp();
    m_lastError.clear();
    m_committed = false;

    if (m_targetPath.isEmpty()) {
        m_lastError = QStringLiteral("Empty target path");
        if (err) *err = m_lastError;
        return false;
    }

    const QFileInfo fi(m_targetPath);
    m_absTargetPath = fi.absoluteFilePath();
    const QString parentDir = fi.absolutePath();
    if (!QDir().mkpath(parentDir)) {
        m_lastError = QStringLiteral("Cannot create parent directory: %1").arg(parentDir);
        if (err) *err = m_lastError;
        return false;
    }
    const QFileInfo parentFi(parentDir);
    if (!parentFi.exists() || !parentFi.isDir()) {
        m_lastError = QStringLiteral("Parent path is not a directory: %1").arg(parentDir);
        if (err) *err = m_lastError;
        return false;
    }

    const quint64 seq = g_atomicTempSeq.fetch_add(1, std::memory_order_relaxed) + 1;
#ifdef Q_OS_WIN
    const DWORD pid = GetCurrentProcessId();
    const QString tmpName = QLatin1Char('.') + fi.fileName()
                          + QStringLiteral(".%1.%2.%3.tmp")
                                .arg(pid)
                                .arg(seq)
                                .arg(QUuid::createUuid().toString(QUuid::Id128));
    const QString tmpPath = QDir(parentDir).filePath(tmpName);
    const std::wstring tmpW = toWin32WidePath(tmpPath);

    HANDLE h = CreateFileW(
        tmpW.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        m_lastError = formatWin32Error(GetLastError(), QStringLiteral("Cannot create temp file for %1").arg(m_targetPath));
        if (err) *err = m_lastError;
        return false;
    }

    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDWR | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        DeleteFileW(tmpW.c_str());
        m_lastError = QStringLiteral("Cannot wrap OS handle for %1").arg(m_targetPath);
        if (err) *err = m_lastError;
        return false;
    }

    if (!m_file.open(fd, QIODevice::WriteOnly, QFileDevice::AutoCloseHandle)) {
        _close(fd); // also closes underlying Win32 HANDLE
        DeleteFileW(tmpW.c_str());
        m_lastError = m_file.errorString();
        if (err) *err = m_lastError;
        return false;
    }
    m_nativeHandle = h;
    m_tempPath = tmpPath;
    m_open = true;
    return true;
#else
    const QString tmpName = QLatin1Char('.') + fi.fileName()
                          + QStringLiteral(".%1.%2.tmp")
                                .arg(seq)
                                .arg(QUuid::createUuid().toString(QUuid::Id128));
    const QString tmpPath = QDir(parentDir).filePath(tmpName);
    m_file.setFileName(tmpPath);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_lastError = m_file.errorString();
        if (err) *err = m_lastError;
        return false;
    }
    m_tempPath = tmpPath;
    m_open = true;
    return true;
#endif
}

qint64 AtomicTempFile::write(const char *data, qint64 len)
{
    if (!m_open)
        return -1;
    const qint64 written = m_file.write(data, len);
    if (written < 0) {
        m_lastError = m_file.errorString();
    }
    return written;
}

qint64 AtomicTempFile::write(const QByteArray &data)
{
    return write(data.constData(), data.size());
}

bool AtomicTempFile::seek(qint64 pos)
{
    if (!m_open)
        return false;
    const bool ok = m_file.seek(pos);
    if (!ok) {
        m_lastError = m_file.errorString();
    }
    return ok;
}

qint64 AtomicTempFile::pos() const
{
    return m_open ? m_file.pos() : -1;
}

bool AtomicTempFile::commit(QString *err)
{
    if (!m_open) {
        if (m_lastError.isEmpty())
            m_lastError = QStringLiteral("AtomicTempFile is not open");
        if (err) *err = m_lastError;
        return false;
    }

    if (!m_file.flush()) {
        m_lastError = m_file.errorString();
        closeAndRemoveTemp();
        if (err) *err = m_lastError;
        return false;
    }

#ifdef Q_OS_WIN
    if (m_nativeHandle != nullptr) {
        if (!FlushFileBuffers(static_cast<HANDLE>(m_nativeHandle))) {
            m_lastError = formatWin32Error(GetLastError(), QStringLiteral("FlushFileBuffers failed for %1").arg(m_targetPath));
            closeAndRemoveTemp();
            if (err) *err = m_lastError;
            return false;
        }
    }
    m_nativeHandle = nullptr;
#endif
    m_file.close();
    m_open = false;

    const QString absTarget = m_absTargetPath.isEmpty() ? QFileInfo(m_targetPath).absoluteFilePath() : m_absTargetPath;
    if (!replaceFileAtomic(m_tempPath, absTarget, &m_lastError)) {
        removeFileIfExists(m_tempPath);
        m_tempPath.clear();
        if (err) *err = m_lastError;
        return false;
    }
    m_tempPath.clear();
    m_committed = true;
    return true;
}

void AtomicTempFile::cancelWriting() noexcept
{
    closeAndRemoveTemp();
}

QString AtomicTempFile::errorString() const
{
    if (!m_lastError.isEmpty())
        return m_lastError;
    return m_file.errorString();
}

void AtomicTempFile::closeAndRemoveTemp() noexcept
{
    m_nativeHandle = nullptr;
    if (m_file.isOpen()) {
        m_file.close();
    }
    m_open = false;
    if (!m_tempPath.isEmpty()) {
        removeFileIfExists(m_tempPath);
        m_tempPath.clear();
    }
}

// =========================================================================
// ScopedFileLock
// =========================================================================

ScopedFileLock::ScopedFileLock(const QString &lockPath, bool createParent)
{
    *this = acquire(lockPath, createParent, false);
}

ScopedFileLock::~ScopedFileLock()
{
    unlock();
}

ScopedFileLock::ScopedFileLock(ScopedFileLock &&other) noexcept
    : m_handle(other.m_handle), m_locked(other.m_locked)
{
    other.m_handle = nullptr;
    other.m_locked = false;
}

ScopedFileLock &ScopedFileLock::operator=(ScopedFileLock &&other) noexcept
{
    if (this != &other) {
        unlock();
        m_handle = other.m_handle;
        m_locked = other.m_locked;
        other.m_handle = nullptr;
        other.m_locked = false;
    }
    return *this;
}

ScopedFileLock ScopedFileLock::tryLock(const QString &lockPath, bool createParent)
{
    return acquire(lockPath, createParent, true);
}

ScopedFileLock ScopedFileLock::acquire(const QString &lockPath, bool createParent, bool nonBlocking)
{
    ScopedFileLock guard;
    if (lockPath.isEmpty())
        return guard;

    const QString parentDir = QFileInfo(lockPath).absolutePath();
    if (createParent)
        QDir().mkpath(parentDir);
    if (!QDir(parentDir).exists())
        return guard;

#ifdef Q_OS_WIN
    const std::wstring wide = toWin32WidePath(QFileInfo(lockPath).absoluteFilePath());
    HANDLE h = CreateFileW(
        wide.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return guard;

    OVERLAPPED ov{};
    const DWORD flags = LOCKFILE_EXCLUSIVE_LOCK | (nonBlocking ? LOCKFILE_FAIL_IMMEDIATELY : 0u);
    if (!LockFileEx(h, flags, 0, MAXDWORD, MAXDWORD, &ov)) {
        CloseHandle(h);
        return guard;
    }
    guard.m_handle = h;
    guard.m_locked = true;
#else
    Q_UNUSED(nonBlocking);
    guard.m_locked = true;
#endif
    return guard;
}

void ScopedFileLock::unlock() noexcept
{
#ifdef Q_OS_WIN
    if (m_handle != nullptr && m_handle != INVALID_HANDLE_VALUE) {
        HANDLE h = static_cast<HANDLE>(m_handle);
        if (m_locked) {
            OVERLAPPED ov{};
            UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov);
        }
        CloseHandle(h);
    }
#endif
    m_handle = nullptr;
    m_locked = false;
}

// =========================================================================
// Atomic file replacement & write
// =========================================================================

bool replaceFileAtomic(const QString &srcPath, const QString &dstPath, QString *err)
{
    if (srcPath.isEmpty() || dstPath.isEmpty()) {
        if (err) *err = QStringLiteral("Empty source or destination path");
        return false;
    }
#ifdef Q_OS_WIN
    const std::wstring srcW = toWin32WidePath(QFileInfo(srcPath).absoluteFilePath());
    const std::wstring dstW = toWin32WidePath(QFileInfo(dstPath).absoluteFilePath());
    if (MoveFileExW(srcW.c_str(), dstW.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    const DWORD code = GetLastError();
    if (err) *err = formatWin32Error(code, QStringLiteral("MoveFileExW failed for %1").arg(dstPath));
    return false;
#else
    if (QFile::exists(dstPath))
        QFile::remove(dstPath);
    if (QFile::rename(srcPath, dstPath))
        return true;
    if (err) *err = QStringLiteral("Failed to replace %1").arg(dstPath);
    return false;
#endif
}

bool writeAtomic(const QString &path, const QByteArray &bytes, QString *err)
{
    if (path.isEmpty()) {
        if (err) *err = QStringLiteral("Empty target path");
        return false;
    }
    const QFileInfo fi(path);
    const QString parentDir = fi.absolutePath();
    if (!QDir().mkpath(parentDir)) {
        if (err) *err = QStringLiteral("Cannot create parent directory: %1").arg(parentDir);
        return false;
    }
    const QFileInfo parentFi(parentDir);
    if (!parentFi.exists() || !parentFi.isDir()) {
        if (err) *err = QStringLiteral("Parent path is not a directory: %1").arg(parentDir);
        return false;
    }

#ifdef Q_OS_WIN
    const QString tmpName = QLatin1Char('.') + fi.fileName() + QLatin1Char('.')
                          + QUuid::createUuid().toString(QUuid::Id128) + QStringLiteral(".tmp");
    const QString tmpPath = QDir(parentDir).filePath(tmpName);
    const std::wstring tmpW = toWin32WidePath(tmpPath);

    HANDLE h = CreateFileW(
        tmpW.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (err) *err = formatWin32Error(code, QStringLiteral("Cannot create temp file for %1").arg(path));
        return false;
    }

    const char *cursor = bytes.constData();
    qsizetype remaining = bytes.size();
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(remaining > 0x40000000 ? 0x40000000 : remaining);
        DWORD written = 0;
        if (!WriteFile(h, cursor, chunk, &written, nullptr) || written == 0) {
            const DWORD code = GetLastError();
            CloseHandle(h);
            DeleteFileW(tmpW.c_str());
            if (err) *err = formatWin32Error(code, QStringLiteral("WriteFile failed for %1").arg(path));
            return false;
        }
        cursor += written;
        remaining -= written;
    }

    if (!FlushFileBuffers(h)) {
        const DWORD code = GetLastError();
        CloseHandle(h);
        DeleteFileW(tmpW.c_str());
        if (err) *err = formatWin32Error(code, QStringLiteral("FlushFileBuffers failed for %1").arg(path));
        return false;
    }
    CloseHandle(h);

    if (!replaceFileAtomic(tmpPath, fi.absoluteFilePath(), err)) {
        DeleteFileW(tmpW.c_str());
        return false;
    }
    return true;
#else
    AtomicTempFile tf(path);
    if (!tf.open(err))
        return false;
    if (!bytes.isEmpty() && tf.write(bytes) != bytes.size()) {
        if (err) *err = tf.errorString();
        tf.cancelWriting();
        return false;
    }
    return tf.commit(err);
#endif
}

// =========================================================================
// Streaming SHA-256
// =========================================================================

QString fileSha256(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    char buf[65536];
    qint64 n = 0;
    while ((n = file.read(buf, sizeof(buf))) > 0) {
        hash.addData(QByteArrayView(buf, n));
    }
    if (n < 0)
        return QString();
    return QString::fromLatin1(hash.result().toHex());
}

// =========================================================================
// Path safety & canonical root containment
// =========================================================================

bool isSafeRelativePath(const QString &rel)
{
    if (rel.isEmpty())
        return false;
    for (const QChar ch : rel) {
        const ushort u = ch.unicode();
        if (u < 0x20u || u == 0x7Fu || ch == QLatin1Char(':'))
            return false;
    }

    QString norm = rel;
    norm.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (norm.startsWith(QLatin1Char('/')) || QDir::isAbsolutePath(norm))
        return false;

    while (norm.startsWith(QLatin1String("./")))
        norm.remove(0, 2);
    if (norm.isEmpty() || norm.startsWith(QLatin1Char('/')))
        return false;

    if (norm.endsWith(QLatin1Char('/')))
        norm.chop(1);
    if (norm.isEmpty())
        return false;

    const QStringList parts = norm.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    for (const QString &part : parts) {
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String(".."))
            return false;
    }
    return true;
}

bool canonicalInsideRoot(const QString &root, const QString &candidate, QString *resolvedOut)
{
    if (resolvedOut)
        resolvedOut->clear();
    if (root.isEmpty() || candidate.isEmpty())
        return false;

    for (const QChar ch : candidate) {
        const ushort u = ch.unicode();
        if (u < 0x20u || u == 0x7Fu)
            return false;
    }
    // Reject NTFS alternate data streams and drive-relative paths:
    // Only allow a single ':' forming a valid absolute Windows drive prefix ("X:/" or "X:\").
    const qsizetype firstColon = candidate.indexOf(QLatin1Char(':'));
    if (firstColon >= 0) {
        const bool validDrivePrefix = (firstColon == 1)
            && candidate.size() >= 3
            && candidate[0].isLetter()
            && (candidate[2] == QLatin1Char('/') || candidate[2] == QLatin1Char('\\'))
            && candidate.indexOf(QLatin1Char(':'), 2) < 0;
        if (!validDrivePrefix)
            return false;
    }

#ifdef Q_OS_WIN
    QString finalRoot;
    if (!resolveFinalPathWin32(QFileInfo(root).absoluteFilePath(), &finalRoot))
        return false;

    QString cur = QDir::cleanPath(QDir(root).absoluteFilePath(candidate));
    QStringList missingTail;
    QString finalAncestor;

    for (;;) {
        const std::wstring wide = toWin32WidePath(cur);
        const DWORD attrs = GetFileAttributesW(wide.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            // Entry exists (including dangling junctions/symlinks): resolve final path or fail closed
            if (!resolveFinalPathWin32(cur, &finalAncestor))
                return false;
            break;
        }
        const DWORD gle = GetLastError();
        if (gle != ERROR_FILE_NOT_FOUND && gle != ERROR_PATH_NOT_FOUND)
            return false;

        const QFileInfo cfi(cur);
        const QString seg = cfi.fileName();
        const QString parent = QDir::cleanPath(cfi.path());
        if (seg.isEmpty() || seg == QLatin1String(".") || seg == QLatin1String("..")
            || seg.contains(QLatin1Char(':')) || parent == cur) {
            return false;
        }
        missingTail.prepend(seg);
        cur = parent;
    }

    QString resolved = finalAncestor;
    for (const QString &seg : missingTail) {
        if (!resolved.endsWith(QLatin1Char('/')))
            resolved += QLatin1Char('/');
        resolved += seg;
    }

    const QString prefix = finalRoot.endsWith(QLatin1Char('/')) ? finalRoot : (finalRoot + QLatin1Char('/'));
    const bool inside = (resolved.compare(finalRoot, Qt::CaseInsensitive) == 0)
                     || resolved.startsWith(prefix, Qt::CaseInsensitive);
    if (inside && resolvedOut)
        *resolvedOut = resolved;
    return inside;
#else
    const QString finalRoot = QFileInfo(root).canonicalFilePath();
    if (finalRoot.isEmpty())
        return false;
    QString cur = QDir::cleanPath(QDir(root).absoluteFilePath(candidate));
    QStringList missingTail;
    QString finalAncestor;
    for (;;) {
        const QFileInfo cfi(cur);
        if (cfi.exists() || cfi.isSymLink()) {
            finalAncestor = cfi.canonicalFilePath();
            if (finalAncestor.isEmpty())
                return false;
            break;
        }
        const QString seg = cfi.fileName();
        const QString parent = QDir::cleanPath(cfi.path());
        if (seg.isEmpty() || seg == QLatin1String(".") || seg == QLatin1String("..") || parent == cur)
            return false;
        missingTail.prepend(seg);
        cur = parent;
    }
    QString resolved = finalAncestor;
    for (const QString &seg : missingTail)
        resolved += QLatin1Char('/') + seg;
    const QString prefix = finalRoot.endsWith(QLatin1Char('/')) ? finalRoot : (finalRoot + QLatin1Char('/'));
    const bool inside = (resolved == finalRoot) || resolved.startsWith(prefix);
    if (inside && resolvedOut)
        *resolvedOut = resolved;
    return inside;
#endif
}

// =========================================================================
// Native NTFS junction
// =========================================================================

bool createJunction(const QString &linkPath, const QString &targetDir, QString *err)
{
#ifndef Q_OS_WIN
    Q_UNUSED(linkPath);
    Q_UNUSED(targetDir);
    if (err) *err = QStringLiteral("NTFS junctions are only supported on Windows");
    return false;
#else
    if (linkPath.isEmpty() || targetDir.isEmpty()) {
        if (err) *err = QStringLiteral("Empty junction link or target path");
        return false;
    }

    const QString nativeTargetIn = QDir::toNativeSeparators(QFileInfo(targetDir).absoluteFilePath());
    std::wstring targetWide(reinterpret_cast<const wchar_t *>(nativeTargetIn.utf16()), size_t(nativeTargetIn.size()));
    const DWORD needed = GetFullPathNameW(targetWide.c_str(), 0, nullptr, nullptr);
    if (needed == 0) {
        if (err) *err = formatWin32Error(GetLastError(), QStringLiteral("GetFullPathNameW failed"));
        return false;
    }
    std::wstring fullTarget(needed, L'\0');
    const DWORD written = GetFullPathNameW(targetWide.c_str(), needed, fullTarget.data(), nullptr);
    if (written == 0 || written >= needed) {
        if (err) *err = formatWin32Error(GetLastError(), QStringLiteral("GetFullPathNameW failed"));
        return false;
    }
    fullTarget.resize(written);
    while (fullTarget.size() > 3 && fullTarget.back() == L'\\')
        fullTarget.pop_back();

    const DWORD attrs = GetFileAttributesW(fullTarget.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        if (err) *err = QStringLiteral("Junction target is not an existing directory: %1").arg(targetDir);
        return false;
    }

    const std::wstring substituteName = (fullTarget.rfind(L"\\??\\", 0) == 0) ? fullTarget : (L"\\??\\" + fullTarget);
    const std::wstring &printName = fullTarget;

    const size_t subBytes = substituteName.size() * sizeof(wchar_t);
    const size_t printBytes = printName.size() * sizeof(wchar_t);
    const size_t pathBytes = subBytes + sizeof(wchar_t) + printBytes + sizeof(wchar_t);
    const size_t dataLen = 4 * sizeof(WORD) + pathBytes;
    const size_t totalSize = offsetof(MountPointReparseData, SubstituteNameOffset) + dataLen;
    if (totalSize > MAXIMUM_REPARSE_DATA_BUFFER_SIZE || dataLen > 0xFFFFu) {
        if (err) *err = QStringLiteral("Junction target path exceeds MAXIMUM_REPARSE_DATA_BUFFER_SIZE");
        return false;
    }

    const std::wstring linkW = toWin32WidePath(QFileInfo(linkPath).absoluteFilePath());
    if (!CreateDirectoryW(linkW.c_str(), nullptr)) {
        if (err) *err = formatWin32Error(GetLastError(), QStringLiteral("CreateDirectoryW failed for %1").arg(linkPath));
        return false;
    }

    HANDLE hDir = CreateFileW(
        linkW.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (hDir == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        RemoveDirectoryW(linkW.c_str());
        if (err) *err = formatWin32Error(code, QStringLiteral("CreateFileW failed for junction %1").arg(linkPath));
        return false;
    }

    std::vector<BYTE> buffer(totalSize, 0);
    auto *rd = reinterpret_cast<MountPointReparseData *>(buffer.data());
    rd->ReparseTag = IO_REPARSE_TAG_MOUNT_POINT;
    rd->ReparseDataLength = static_cast<WORD>(dataLen);
    rd->Reserved = 0;
    rd->SubstituteNameOffset = 0;
    rd->SubstituteNameLength = static_cast<WORD>(subBytes);
    rd->PrintNameOffset = static_cast<WORD>(subBytes + sizeof(wchar_t));
    rd->PrintNameLength = static_cast<WORD>(printBytes);
    auto *dst = reinterpret_cast<BYTE *>(rd->PathBuffer);
    std::memcpy(dst, substituteName.data(), subBytes);
    std::memcpy(dst + subBytes + sizeof(wchar_t), printName.data(), printBytes);

    DWORD bytesReturned = 0;
    const BOOL ok = DeviceIoControl(
        hDir,
        FSCTL_SET_REPARSE_POINT,
        buffer.data(),
        static_cast<DWORD>(totalSize),
        nullptr,
        0,
        &bytesReturned,
        nullptr);
    const DWORD ioctlErr = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(hDir);
    if (!ok) {
        RemoveDirectoryW(linkW.c_str());
        if (err) *err = formatWin32Error(ioctlErr, QStringLiteral("FSCTL_SET_REPARSE_POINT failed for %1").arg(linkPath));
        return false;
    }
    return true;
#endif
}

bool removeFileIfExists(const QString &path)
{
    if (path.isEmpty())
        return true;
    const QFileInfo fi(path);
    if (!fi.exists() && !fi.isSymLink() && !fi.isJunction())
        return true;
    if (QFile::remove(path))
        return true;
    QFile::setPermissions(path, fi.permissions() | QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return QFile::remove(path) || !QFileInfo::exists(path);
}

bool flushFileDescriptor(int fd)
{
    if (fd < 0)
        return false;
#ifdef Q_OS_WIN
    const intptr_t raw = _get_osfhandle(fd);
    if (raw == -1)
        return false;
    HANDLE h = reinterpret_cast<HANDLE>(raw);
    if (h == INVALID_HANDLE_VALUE || h == nullptr)
        return false;
    return FlushFileBuffers(h) != 0;
#else
    return ::fsync(fd) == 0;
#endif
}

} // namespace agt::fs
