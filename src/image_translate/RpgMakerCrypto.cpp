#include "image_translate/RpgMakerCrypto.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include <cstring>

namespace imgtr {
namespace {

constexpr unsigned char kRpgmvHeader[16] = {
    0x52, 0x50, 0x47, 0x4D, 0x56, 0x00, 0x00, 0x00,
    0x00, 0x03, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00
};

constexpr unsigned char kPngSig[8] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A
};

bool isAsciiHexDigit(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

} // namespace

QByteArray RpgMakerCrypto::standardHeader16()
{
    return QByteArray(reinterpret_cast<const char *>(kRpgmvHeader), 16);
}

bool RpgMakerCrypto::isRpgMakerEncryptedImage(const QByteArray &bytes)
{
    return bytes.size() >= 32 && std::memcmp(bytes.constData(), kRpgmvHeader, 16) == 0;
}

bool RpgMakerCrypto::hasPngSignature(const QByteArray &bytes)
{
    return bytes.size() >= 8 && std::memcmp(bytes.constData(), kPngSig, 8) == 0;
}

bool RpgMakerCrypto::readEncryptionKeyFromGameDir(const QString &gameDir,
                                                  QByteArray &outKey16,
                                                  QString *errorOut)
{
    outKey16.clear();
    if (gameDir.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty game directory");
        return false;
    }

    const QDir dir(gameDir);
    const QString candidates[] = {
        dir.filePath(QStringLiteral("www/data/System.json")),
        dir.filePath(QStringLiteral("data/System.json"))
    };

    QString sysPath;
    for (const QString &cand : candidates) {
        if (QFile::exists(cand)) {
            sysPath = cand;
            break;
        }
    }
    if (sysPath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("System.json not found under www/data/ or data/");
        return false;
    }

    QFile f(sysPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open System.json: %1").arg(f.errorString());
        return false;
    }
    QByteArray raw = f.readAll();
    if (raw.startsWith("\xEF\xBB\xBF"))
        raw.remove(0, 3);

    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid System.json: %1").arg(parseErr.errorString());
        return false;
    }

    const QString hexKey = doc.object().value(QStringLiteral("encryptionKey")).toString().trimmed();
    if (hexKey.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("System.json does not contain an encryptionKey");
        return false;
    }

    const QByteArray asciiHex = hexKey.toLatin1();
    if (asciiHex.size() != 32) {
        if (errorOut) {
            *errorOut = QStringLiteral("Invalid RPG Maker encryptionKey length (%1, expected 32 hex chars)")
                            .arg(asciiHex.size());
        }
        return false;
    }
    for (const char c : asciiHex) {
        if (!isAsciiHexDigit(c)) {
            if (errorOut) *errorOut = QStringLiteral("Invalid non-hex character in RPG Maker encryptionKey");
            return false;
        }
    }

    const QByteArray decoded = QByteArray::fromHex(asciiHex);
    if (decoded.size() != 16) {
        if (errorOut) *errorOut = QStringLiteral("Failed to decode 16-byte RPG Maker encryptionKey");
        return false;
    }
    outKey16 = decoded;
    return true;
}

QByteArray RpgMakerCrypto::readEncryptionKey(const QString &gameDir, QString *errorOut)
{
    QByteArray key;
    if (!readEncryptionKeyFromGameDir(gameDir, key, errorOut))
        return {};
    return key;
}

bool RpgMakerCrypto::decryptBytes(const QByteArray &encryptedBytes,
                                  const QByteArray &key16,
                                  QByteArray &outPngBytes,
                                  QByteArray *outOriginalHeader16,
                                  QString *errorOut)
{
    outPngBytes.clear();
    if (outOriginalHeader16) outOriginalHeader16->clear();

    if (key16.size() != 16) {
        if (errorOut) *errorOut = QStringLiteral("RPG Maker decryption requires a 16-byte key");
        return false;
    }
    if (encryptedBytes.size() < 32) {
        if (errorOut) *errorOut = QStringLiteral("Encrypted RPG Maker image is too short (%1 bytes)").arg(encryptedBytes.size());
        return false;
    }
    if (!isRpgMakerEncryptedImage(encryptedBytes)) {
        if (errorOut) *errorOut = QStringLiteral("Invalid RPG Maker RPGMV 16-byte header");
        return false;
    }

    if (outOriginalHeader16) {
        *outOriginalHeader16 = encryptedBytes.left(16);
    }

    QByteArray png;
    png.resize(encryptedBytes.size() - 16);
    const char *src = encryptedBytes.constData() + 16;
    const char *k = key16.constData();
    char *dst = png.data();
    for (int i = 0; i < 16; ++i) {
        dst[i] = static_cast<char>(static_cast<unsigned char>(src[i]) ^ static_cast<unsigned char>(k[i]));
    }
    if (encryptedBytes.size() > 32) {
        std::memcpy(dst + 16, src + 16, static_cast<size_t>(encryptedBytes.size() - 32));
    }

    if (!hasPngSignature(png)) {
        if (errorOut) *errorOut = QStringLiteral("Decrypted payload does not start with a valid PNG signature");
        return false;
    }

    outPngBytes = std::move(png);
    return true;
}

QByteArray RpgMakerCrypto::decryptImage(const QByteArray &encryptedBytes,
                                        const QByteArray &key16,
                                        QString *errorOut)
{
    QByteArray png;
    if (!decryptBytes(encryptedBytes, key16, png, nullptr, errorOut))
        return {};
    return png;
}

bool RpgMakerCrypto::encryptBytes(const QByteArray &pngBytes,
                                  const QByteArray &key16,
                                  QByteArray &outEncryptedBytes,
                                  const QByteArray &header16,
                                  QString *errorOut)
{
    outEncryptedBytes.clear();
    if (key16.size() != 16) {
        if (errorOut) *errorOut = QStringLiteral("RPG Maker encryption requires a 16-byte key");
        return false;
    }
    if (pngBytes.size() < 16 || !hasPngSignature(pngBytes)) {
        if (errorOut) *errorOut = QStringLiteral("Input bytes are not a valid PNG payload (>= 16 bytes)");
        return false;
    }
    if (!header16.isEmpty() && header16.size() != 16) {
        if (errorOut) *errorOut = QStringLiteral("Custom RPGMV header must be exactly 16 bytes");
        return false;
    }

    const QByteArray hdr = header16.isEmpty() ? standardHeader16() : header16;
    QByteArray out;
    out.resize(16 + pngBytes.size());
    std::memcpy(out.data(), hdr.constData(), 16);

    const char *src = pngBytes.constData();
    const char *k = key16.constData();
    char *dst = out.data() + 16;
    for (int i = 0; i < 16; ++i) {
        dst[i] = static_cast<char>(static_cast<unsigned char>(src[i]) ^ static_cast<unsigned char>(k[i]));
    }
    if (pngBytes.size() > 16) {
        std::memcpy(dst + 16, src + 16, static_cast<size_t>(pngBytes.size() - 16));
    }

    outEncryptedBytes = std::move(out);
    return true;
}

QByteArray RpgMakerCrypto::encryptImage(const QByteArray &pngBytes,
                                        const QByteArray &key16,
                                        const QByteArray &header16,
                                        QString *errorOut)
{
    QByteArray enc;
    if (!encryptBytes(pngBytes, key16, enc, header16, errorOut))
        return {};
    return enc;
}

bool RpgMakerCrypto::decodeGameImage(const QString &fullPath,
                                     bool isEncryptedRpgMaker,
                                     const QByteArray &key16,
                                     QImage &outImage,
                                     QByteArray *outOriginalHeader16,
                                     QString *errorOut)
{
    outImage = QImage();
    if (outOriginalHeader16) outOriginalHeader16->clear();

    QFile f(fullPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open image file: %1").arg(f.errorString());
        return false;
    }
    const QByteArray rawBytes = f.readAll();
    f.close();
    if (rawBytes.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Image file is empty");
        return false;
    }

    QByteArray imageBytes;
    const QByteArray *payloadPtr = &rawBytes;
    if (isEncryptedRpgMaker) {
        if (!decryptBytes(rawBytes, key16, imageBytes, outOriginalHeader16, errorOut))
            return false;
        payloadPtr = &imageBytes;
    }

    QBuffer buf;
    buf.setData(*payloadPtr);
    if (!buf.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open image buffer");
        return false;
    }

    QImageReader reader(&buf);
    if (isEncryptedRpgMaker)
        reader.setFormat("PNG");

    const QSize declaredSize = reader.size();
    if (declaredSize.isValid()) {
        const qint64 w = declaredSize.width();
        const qint64 h = declaredSize.height();
        if (w <= 0 || h <= 0 || w > kMaxImageDimension || h > kMaxImageDimension || w * h > kMaxImagePixels) {
            if (errorOut) {
                *errorOut = QStringLiteral("Image dimensions %1x%2 exceed safety limit (%3x%3)")
                                .arg(w).arg(h).arg(kMaxImageDimension);
            }
            return false;
        }
    }

    QImage img = reader.read();
    if (img.isNull()) {
        if (errorOut) *errorOut = QStringLiteral("Image decode failed: %1").arg(reader.errorString());
        return false;
    }
    if (img.width() <= 0 || img.height() <= 0
        || img.width() > kMaxImageDimension || img.height() > kMaxImageDimension
        || qint64(img.width()) * qint64(img.height()) > kMaxImagePixels) {
        if (errorOut) {
            *errorOut = QStringLiteral("Decoded image dimensions %1x%2 exceed safety limit (%3x%3)")
                            .arg(img.width()).arg(img.height()).arg(kMaxImageDimension);
        }
        return false;
    }

    outImage = std::move(img);
    return true;
}

} // namespace imgtr
