// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "foundation/AppPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace agt::paths {

QString exeDir()
{
    if (QCoreApplication::instance()) {
        const QString appDir = QCoreApplication::applicationDirPath();
        if (!appDir.isEmpty())
            return QDir::cleanPath(appDir);
    }
    return QDir::cleanPath(QDir::currentPath());
}

QString configIniPath()
{
    return QDir(exeDir()).filePath(QStringLiteral("config.ini"));
}

QString logsDir()
{
    const QString env = qEnvironmentVariable("UNITYTOOLS_LOGS_DIR");
    if (!env.trimmed().isEmpty())
        return QDir::cleanPath(env);
    return QDir(exeDir()).filePath(QStringLiteral("logs"));
}

QString runtimeDir()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base.isEmpty())
        return QDir(exeDir()).filePath(QStringLiteral("runtime"));
    return QDir::cleanPath(base + QStringLiteral("/runtime"));
}

QString backupsRoot()
{
    const QString env = qEnvironmentVariable("UNITYTOOLS_BACKUP_DIR");
    if (!env.trimmed().isEmpty())
        return QDir::cleanPath(env);
    return QDir(exeDir()).filePath(QStringLiteral("backups"));
}

QString modelsDir()
{
    return QDir(exeDir()).filePath(QStringLiteral("models"));
}

QString vendorDir()
{
    const QString env = QString::fromLocal8Bit(qgetenv("UNITYTOOLS_VENDOR_DIR"));
    if (!env.isEmpty() && QDir(env).exists())
        return QDir::cleanPath(env);

    QDir dir(exeDir());
    for (int i = 0; i < 6; ++i) {
        const QString candidate = dir.absoluteFilePath(QStringLiteral("vendor"));
        if (QDir(candidate).exists())
            return QDir::cleanPath(candidate);
        if (!dir.cdUp())
            break;
    }
    return QDir(exeDir()).filePath(QStringLiteral("vendor"));
}

QString findToolFile(const QString &relPath)
{
    if (relPath.isEmpty())
        return QString();
    QDir dir(exeDir());
    for (int i = 0; i < 5; ++i) {
        const QString candidate = dir.absoluteFilePath(relPath);
        if (QFile::exists(candidate))
            return candidate;
        if (!dir.cdUp())
            break;
    }
    return QString();
}

QString findGameExe(const QString &gameDir)
{
    const QDir d(gameDir);
    for (const QFileInfo &di : d.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        const QString exe = d.absoluteFilePath(di.fileName().chopped(5) + QStringLiteral(".exe"));
        if (QFile::exists(exe))
            return exe;
    }
    for (const QFileInfo &fi : d.entryInfoList(QStringList() << QStringLiteral("*.exe"), QDir::Files)) {
        const QString n = fi.fileName();
        if (n.contains(QStringLiteral("Crash"), Qt::CaseInsensitive)
            || n.startsWith(QStringLiteral("unins"), Qt::CaseInsensitive)
            || n.contains(QStringLiteral("UnityPlayer"), Qt::CaseInsensitive)) {
            continue;
        }
        return fi.absoluteFilePath();
    }
    return QString();
}

QString exeVersionString(const QString &exePath, const QString &field)
{
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(exePath);
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(reinterpret_cast<const wchar_t *>(native.utf16()), &handle);
    if (!size)
        return QString();
    QByteArray data(int(size), 0);
    if (!GetFileVersionInfoW(reinterpret_cast<const wchar_t *>(native.utf16()), 0, size, data.data()))
        return QString();

    struct LangCodePage { WORD lang; WORD codepage; } *tl = nullptr;
    UINT len = 0;
    const wchar_t *transPath = L"\\VarFileInfo\\Translation";
    if (!VerQueryValueW(data.data(), transPath, reinterpret_cast<LPVOID *>(&tl), &len) || !tl)
        return QString();
    const QString query = QStringLiteral("\\StringFileInfo\\%1%2\\%3")
                              .arg(tl->lang, 4, 16, QLatin1Char('0'))
                              .arg(tl->codepage, 4, 16, QLatin1Char('0'))
                              .arg(field);
    wchar_t *value = nullptr;
    if (!VerQueryValueW(data.data(), reinterpret_cast<const wchar_t *>(query.utf16()),
                        reinterpret_cast<LPVOID *>(&value), &len) || !value) {
        return QString();
    }
    return QString::fromWCharArray(value);
#else
    Q_UNUSED(exePath);
    Q_UNUSED(field);
    return QString();
#endif
}

} // namespace agt::paths
