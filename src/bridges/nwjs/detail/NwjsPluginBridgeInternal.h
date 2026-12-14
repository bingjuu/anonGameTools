#pragma once

#include "foundation/AppPaths.h"
#include "foundation/SafeFs.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

namespace nwjs_detail {

inline bool removeFileIfExists(const QString &path)
{
    return agt::fs::removeFileIfExists(path);
}

inline bool writeBytesAtomic(const QString &path, const QByteArray &bytes, QString *errorOut = nullptr)
{
    return agt::fs::writeAtomic(path, bytes, errorOut);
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
    return agt::paths::runtimeDir();
}

} // namespace nwjs_detail
