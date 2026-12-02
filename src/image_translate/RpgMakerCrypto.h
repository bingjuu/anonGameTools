#pragma once

#include <QByteArray>
#include <QImage>
#include <QString>

namespace imgtr {

class RpgMakerCrypto
{
public:
    static constexpr int kMaxImageDimension = 16384;
    static constexpr qint64 kMaxImagePixels = 16384LL * 16384LL;

    static QByteArray standardHeader16();
    static bool isRpgMakerEncryptedImage(const QByteArray &bytes);
    static bool hasPngSignature(const QByteArray &bytes);

    static bool readEncryptionKeyFromGameDir(const QString &gameDir,
                                             QByteArray &outKey16,
                                             QString *errorOut = nullptr);
    static QByteArray readEncryptionKey(const QString &gameDir, QString *errorOut = nullptr);

    static bool decryptBytes(const QByteArray &encryptedBytes,
                             const QByteArray &key16,
                             QByteArray &outPngBytes,
                             QByteArray *outOriginalHeader16 = nullptr,
                             QString *errorOut = nullptr);
    static QByteArray decryptImage(const QByteArray &encryptedBytes,
                                   const QByteArray &key16,
                                   QString *errorOut = nullptr);

    static bool encryptBytes(const QByteArray &pngBytes,
                             const QByteArray &key16,
                             QByteArray &outEncryptedBytes,
                             const QByteArray &header16 = {},
                             QString *errorOut = nullptr);
    static QByteArray encryptImage(const QByteArray &pngBytes,
                                   const QByteArray &key16,
                                   const QByteArray &header16 = {},
                                   QString *errorOut = nullptr);

    static bool decodeGameImage(const QString &fullPath,
                                bool isEncryptedRpgMaker,
                                const QByteArray &key16,
                                QImage &outImage,
                                QByteArray *outOriginalHeader16 = nullptr,
                                QString *errorOut = nullptr);
};

} // namespace imgtr
