#pragma once

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QString>

namespace nwjs_detail {

inline bool removeFileIfExists(const QString &path)
{
    if (path.isEmpty() || !QFileInfo::exists(path)) return true;
    if (QFile::remove(path)) return true;
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser | QFileDevice::WriteUser);
    return QFile::remove(path) || !QFileInfo::exists(path);
}

inline bool writeBytesAtomic(const QString &path, const QByteArray &bytes, QString *errorOut = nullptr)
{
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create directory: %1").arg(fi.absolutePath());
        return false;
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open %1 for writing: %2").arg(path, f.errorString());
        return false;
    }
    if (f.write(bytes) != bytes.size() || !f.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to commit %1: %2").arg(path, f.errorString());
        return false;
    }
    return true;
}

inline QString normalizeDirKey(const QString &path)
{
    if (path.isEmpty()) return {};
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toLower();
}

inline QJsonObject readJsonObjectFile(const QString &path)
{
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    return doc.isObject() ? doc.object() : QJsonObject{};
}

inline QJsonArray readJsonArrayFile(const QString &path)
{
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    return doc.isArray() ? doc.array() : QJsonArray{};
}

inline QString runtimeDirPath()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return QDir::cleanPath(base + QStringLiteral("/runtime"));
}

} // namespace nwjs_detail
