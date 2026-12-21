// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>

class QIODevice;

namespace agt::fs {

// Streaming RAII atomic file writer with O(1) memory: writes to a unique sibling temp file,
// flushes OS buffers (FlushFileBuffers), closes the handle, and commits atomically via
// replaceFileAtomic (MoveFileExW REPLACE_EXISTING | WRITE_THROUGH). Auto-cleans on abort/dtor.
class AtomicTempFile {
public:
    explicit AtomicTempFile(const QString &targetPath);
    ~AtomicTempFile();

    AtomicTempFile(const AtomicTempFile &) = delete;
    AtomicTempFile &operator=(const AtomicTempFile &) = delete;

    bool open(QString *err = nullptr);
    bool isOpen() const noexcept { return m_open; }

    qint64 write(const char *data, qint64 len);
    qint64 write(const QByteArray &data);
    bool seek(qint64 pos);
    qint64 pos() const;
    QIODevice *device() noexcept { return &m_file; }

    bool commit(QString *err = nullptr);
    void cancelWriting() noexcept;
    QString errorString() const;

private:
    void closeAndRemoveTemp() noexcept;

    QString m_targetPath;
    QString m_absTargetPath;
    QString m_tempPath;
    QFile m_file;
    void *m_nativeHandle = nullptr;
    QString m_lastError;
    bool m_open = false;
    bool m_committed = false;
};

// Cross-process & cross-thread RAII exclusive file lock backed by Win32 LockFileEx.
class ScopedFileLock {
public:
    ScopedFileLock() = default;
    explicit ScopedFileLock(const QString &lockPath, bool createParent = true);
    ~ScopedFileLock();

    ScopedFileLock(const ScopedFileLock &) = delete;
    ScopedFileLock &operator=(const ScopedFileLock &) = delete;

    ScopedFileLock(ScopedFileLock &&other) noexcept;
    ScopedFileLock &operator=(ScopedFileLock &&other) noexcept;

    static ScopedFileLock tryLock(const QString &lockPath, bool createParent = true);

    bool isLocked() const noexcept { return m_locked; }
    void unlock() noexcept;

private:
    static ScopedFileLock acquire(const QString &lockPath, bool createParent, bool nonBlocking);

    void *m_handle = nullptr; // Win32 HANDLE (nullptr / INVALID_HANDLE_VALUE when closed)
    bool m_locked = false;
};

// Atomically replaces dstPath with srcPath using MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH).
bool replaceFileAtomic(const QString &srcPath, const QString &dstPath, QString *err = nullptr);

// Writes bytes to a unique sibling temp file, flushes OS buffers, and atomically replaces path.
bool writeAtomic(const QString &path, const QByteArray &bytes, QString *err = nullptr);

// Streaming 64 KiB SHA-256 returning lowercase 64-char hex, or empty string on error.
QString fileSha256(const QString &path);
inline QString fileSha256Hex(const QString &path) { return fileSha256(path); }

// Rejects empty, leading '/', Windows drive prefixes, '..', '.', NTFS ADS ':', control chars <0x20, and 0x7F.
// Accepts normalized relative paths including leading "./subdir/file".
bool isSafeRelativePath(const QString &rel);

// Resolves canonical final paths (following NTFS junctions/symlinks) and checks candidate lies inside root.
bool canonicalInsideRoot(const QString &root, const QString &candidate, QString *resolvedOut = nullptr);

// Creates a Windows NTFS directory junction via DeviceIoControl(FSCTL_SET_REPARSE_POINT).
bool createJunction(const QString &linkPath, const QString &targetDir, QString *err = nullptr);

// Removes a file if it exists (clearing read-only attribute if needed); returns true if absent afterwards.
bool removeFileIfExists(const QString &path);

// Flushes OS file buffers to storage for an open C runtime file descriptor (FlushFileBuffers on Windows, fsync on POSIX).
bool flushFileDescriptor(int fd);

} // namespace agt::fs
