#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include "detect/EngineDetector.h"

namespace imgtr {

struct ScannedImageItem {
    QString relPath;
    QString absPath;
    QString stagingPreviewRel;
    bool isEncryptedRpgMaker = false;
    bool likelyLogo = false;
    bool formatSupported = true;
    engine::EngineKind engineHint = engine::EngineKind::Unknown;
    qint64 fileSize = 0;
    qint64 mtimeMs = 0;
    QString warning;
};

struct ImageScanResult {
    engine::EngineKind engineKind = engine::EngineKind::Unknown;
    QString rootDir;
    QByteArray rpgMakerKey16;
    QVector<ScannedImageItem> items;
    int skippedUnsupportedFormatCount = 0;
    QStringList warnings;
    qint64 elapsedMs = 0;
    bool cancelled = false;
};

class GameImageScanner
{
public:
    static ImageScanResult scan(const engine::EngineProfile &profile,
                                const QString &customDirOverride,
                                const std::atomic<bool> &cancelFlag);
};

} // namespace imgtr
