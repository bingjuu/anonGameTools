#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>
#include <functional>

namespace parsers::wolf {

struct WolfDbRow {
    int id = 0;
    QString name;
    QVector<int32_t> ints;
    QStringList strings;
};

struct WolfDbType {
    int index = 0;
    QString name;
    QString description;
    QStringList fieldNames;
    QVector<WolfDbRow> rows;
};

struct WolfCommonEvent {
    int id = 0;
    QString name;
    QString description;
    int condOp = 0;
    int condVar = 0;
    int condVal = 0;
    QVector<int> varReads;
    QVector<int> varWrites;
    QStringList pictures;
};

struct WolfParseResult {
    bool hasLooseData = false;
    bool hasPackedArchive = false;
    QVector<WolfDbType> sysTypes;
    QVector<WolfDbType> userTypes;
    QVector<WolfDbType> changeableTypes;
    QVector<WolfCommonEvent> commonEvents;
    QStringList warnings;
};

bool parseDatabaseFile(const QString &datPath,
                       const QString &projectPath,
                       QVector<WolfDbType> &outTypes,
                       QString *errorOut = nullptr);

bool parseCommonEventFile(const QString &datPath,
                          QVector<WolfCommonEvent> &outEvents,
                          QString *errorOut = nullptr);

bool parseBasicDataDir(const QString &gameDir, WolfParseResult &out);

enum class WolfTextEncoding : uint8_t {
    Utf8 = 0,
    Cp936,
    Cp932,
    SystemAcp
};

struct WolfStringSpan {
    uint32_t byteOffset = 0;
    uint32_t byteLength = 0;
    QString text;
    QString contextKey;
    QString category;
};

bool extractDatStringSpans(const QByteArray &rawBytes,
                           const QString &relPath,
                           QVector<WolfStringSpan> &outSpans,
                           bool *isUtf8Out = nullptr,
                           QString *errorOut = nullptr);

bool extractMpsStringSpans(const QByteArray &rawBytes,
                           const QString &relPath,
                           QVector<WolfStringSpan> &outSpans,
                           bool *isUtf8Out = nullptr,
                           QString *errorOut = nullptr);

bool rewriteBinaryWithSpans(const QByteArray &originalBytes,
                            const QVector<WolfStringSpan> &spans,
                            const std::function<bool(const QString &, QString &)> &lookupFn,
                            WolfTextEncoding targetEncoding,
                            QByteArray &outBytes,
                            int *replacedCountOut = nullptr,
                            QString *errorOut = nullptr);

} // namespace parsers::wolf
