#pragma once

#include <QHash>
#include <QString>
#include <QVector>

#include <cstdint>

namespace parsers::gamemaker {

enum class DataWinStatus : uint8_t {
    Ok = 0,
    IoError,
    InvalidMagic,
    MissingStrg,
    UnsupportedChunkAfterStrg,
    CorruptArchive
};

struct StrgEntry {
    uint32_t index = 0;
    uint32_t tableFileOffset = 0; // File offset of strgOffsets[index]
    uint32_t payloadOffset = 0;   // File offset of {uint32_t len, bytes, '\0'}
    QString text;
    bool translatable = false;
};

bool isTranslatableString(const QString &text);

bool extractStrgEntries(const QString &dataWinPath,
                        QVector<StrgEntry> &outEntries,
                        DataWinStatus *statusOut = nullptr,
                        QString *errorOut = nullptr);

bool rewriteDataWinAppendTail(const QString &srcPath,
                              const QString &destPath,
                              const QHash<uint32_t, QString> &indexTranslations,
                              int *replacedCountOut = nullptr,
                              DataWinStatus *statusOut = nullptr,
                              QString *errorOut = nullptr);

} // namespace parsers::gamemaker
