#pragma once
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// A separate file remains useful when queued UI log delivery is itself blocked.
inline void shutdownDiagnostic(const QString &message)
{
    constexpr qint64 kMaxShutdownDiagBytes = 1024 * 1024;
    static QMutex mutex;
    QMutexLocker lock(&mutex);
    const QString path = qEnvironmentVariable(
        "UNITYTOOLS_SHUTDOWN_DIAG_LOG",
        QCoreApplication::applicationDirPath() + QStringLiteral("/shutdown-diagnostics.log"));
    const QByteArray payload = QStringLiteral("%1 thread=%2 %3\n")
        .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")))
        .arg(quintptr(QThread::currentThreadId()), 0, 16)
        .arg(message)
        .toUtf8();

    QIODevice::OpenMode mode = QIODevice::WriteOnly | QIODevice::Append;
    const QFileInfo fi(path);
    if (fi.exists() && fi.size() + payload.size() > kMaxShutdownDiagBytes) {
        const QString backup = path + QStringLiteral(".1");
        bool rotated = false;
#ifdef Q_OS_WIN
        const QString srcNative = QDir::toNativeSeparators(path);
        const QString dstNative = QDir::toNativeSeparators(backup);
        rotated = (MoveFileExW(reinterpret_cast<LPCWSTR>(srcNative.utf16()),
                               reinterpret_cast<LPCWSTR>(dstNative.utf16()),
                               MOVEFILE_REPLACE_EXISTING) != FALSE);
#else
        QFile::remove(backup);
        rotated = QFile::rename(path, backup);
#endif
        if (!rotated)
            mode = QIODevice::WriteOnly | QIODevice::Truncate;
    }

    QFile file(path);
    if (file.open(mode))
        file.write(payload);
}
