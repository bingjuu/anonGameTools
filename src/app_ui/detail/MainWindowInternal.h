#pragma once

#include "app_ui/ClassicPresetDialog.h"
#include "foundation/ConfigManager.h"
#include "detect/EngineDescriptor.h"
#include "detect/EngineDetector.h"
#include "gamedata/GameDataIndex.h"
#include "mtool/MToolTranslationStore.h"

#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QString>
#include <algorithm>

namespace mainwindow_detail {

// 按地址记忆密钥 / 模型时的地址写法，与 ConfigManager 的键一致：去首尾空白与末尾的 /
inline QString addressKey(const QString &address)
{
    QString key = address.trimmed();
    while (key.endsWith(u'/')) key.chop(1);
    return key;
}

inline bool isBuiltInAddress(const QString &address)
{
    return std::any_of(std::begin(kApiPresets), std::end(kApiPresets),
                       [&](const ApiPreset &preset) { return address == preset.url; });
}

// Agent 看到的密钥：只给有没有、轮换几把，不给任何片段
inline QJsonObject keyPresence(const QString &keys)
{
    qsizetype count = 0;
    for (const QString &part : keys.split(',')) count += !part.trimmed().isEmpty();
    return {{"set", count > 0}, {"count", count}};
}

// llm::httpErrorText 的状态码：传输超时记作 999
inline int replyStatus(const QNetworkReply *reply)
{
    if (reply->error() == QNetworkReply::TimeoutError) return 999;
    return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
}

inline QString formatByteSize(qint64 bytes)
{
    if (bytes < 0) return QStringLiteral("?");
    const double gb = double(bytes) / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 1.0) return QStringLiteral("%1 GB").arg(gb, 0, 'f', 1);
    const double mb = double(bytes) / (1024.0 * 1024.0);
    if (mb >= 1.0) return QStringLiteral("%1 MB").arg(mb, 0, 'f', 1);
    const double kb = double(bytes) / 1024.0;
    if (kb >= 1.0) return QStringLiteral("%1 KB").arg(kb, 0, 'f', 0);
    return QStringLiteral("%1 B").arg(bytes);
}

inline QString gameDataKeyForProfile(const engine::EngineProfile &profile)
{
    const auto *desc = agt::detect::findEngineDescriptorForProfile(profile);
    if (desc && desc->gameDataKeyUsesTargetPath && !profile.targetPath.isEmpty()) {
        return MToolTranslationStore::normalizeGameDir(profile.targetPath);
    }
    return MToolTranslationStore::normalizeGameDir(profile.gameDir);
}

inline QString gameDataKeyForDb(const gamedata::GameDatabase &db)
{
    const auto *desc = agt::detect::findEngineDescriptor(db.engineKind);
    if (desc && desc->gameDataKeyUsesTargetPath && !db.targetPath.isEmpty()) {
        return MToolTranslationStore::normalizeGameDir(db.targetPath);
    }
    return MToolTranslationStore::normalizeGameDir(db.gameDir);
}

} // namespace mainwindow_detail
