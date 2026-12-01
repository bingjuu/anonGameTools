#include "WebCdpBridge.h"
#include "bridge_runtime_js.h"

#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTimer>
#include <QUuid>
#include <QtEndian>
#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

// Escape U+2028/U+2029 so compact UTF-8 JSON is always valid inside a JS expression literal.
QString jsonToJsLiteral(const QByteArray &compactJson)
{
    QString s = QString::fromUtf8(compactJson);
    s.replace(QChar(0x2028), QStringLiteral("\\u2028"));
    s.replace(QChar(0x2029), QStringLiteral("\\u2029"));
    return s;
}

QString jsStringLiteral(const QString &value)
{
    const QByteArray arr = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    // Strip outer '[' and ']' to obtain a valid JSON/JS quoted string literal
    return jsonToJsLiteral(arr.mid(1, arr.size() - 2));
}

bool isIgnoredTargetUrl(const QString &url)
{
    return url.startsWith(QLatin1String("devtools://"), Qt::CaseInsensitive)
        || url.startsWith(QLatin1String("chrome://"), Qt::CaseInsensitive)
        || url.startsWith(QLatin1String("edge://"), Qt::CaseInsensitive)
        || url.contains(QLatin1String("_generated_background_page"), Qt::CaseInsensitive);
}

bool isExtensionTargetUrl(const QString &url)
{
    return url.startsWith(QLatin1String("chrome-extension://"), Qt::CaseInsensitive)
        || url.startsWith(QLatin1String("extension://"), Qt::CaseInsensitive);
}

#ifdef Q_OS_WIN
QString queryRegDefaultString(HKEY rootKey, const wchar_t *subKey, DWORD flags)
{
    DWORD sizeBytes = 0;
    LONG rc = RegGetValueW(rootKey, subKey, nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | flags,
                           nullptr, nullptr, &sizeBytes);
    if (rc != ERROR_SUCCESS || sizeBytes < sizeof(wchar_t)) return {};
    QByteArray buf(static_cast<qsizetype>(sizeBytes), '\0');
    rc = RegGetValueW(rootKey, subKey, nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | flags,
                      nullptr, buf.data(), &sizeBytes);
    if (rc != ERROR_SUCCESS) return {};
    QString out = QString::fromWCharArray(reinterpret_cast<const wchar_t *>(buf.constData())).trimmed();
    if (out.size() >= 2 && out.front() == QLatin1Char('"') && out.back() == QLatin1Char('"')) {
        out = out.mid(1, out.size() - 2);
    }
    return out;
}
#endif

} // namespace

// ============================================================================
// LocalWebSocketClient (RFC 6455 loopback client over QTcpSocket)
// ============================================================================

LocalWebSocketClient::LocalWebSocketClient(QObject *parent)
    : QObject(parent)
{
}

LocalWebSocketClient::~LocalWebSocketClient()
{
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
}

QByteArray LocalWebSocketClient::computeAcceptKey(const QByteArray &secWebSocketKey)
{
    static const QByteArray kGuid = QByteArrayLiteral("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return QCryptographicHash::hash(secWebSocketKey + kGuid, QCryptographicHash::Sha1).toBase64();
}

bool LocalWebSocketClient::isConnected() const
{
    return m_state == State::Open && m_socket && m_socket->state() == QAbstractSocket::ConnectedState;
}

void LocalWebSocketClient::connectToUrl(const QUrl &wsUrl)
{
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket->deleteLater();
        m_socket = nullptr;
    }

    m_url = wsUrl;
    m_readBuffer.clear();
    m_fragmentBuffer.clear();
    m_inFragment = false;
    m_fragmentOpcode = 0;

    if (wsUrl.scheme().compare(QStringLiteral("ws"), Qt::CaseInsensitive) != 0
        || wsUrl.host().isEmpty()
        || wsUrl.port() <= 0) {
        m_state = State::Disconnected;
        emit errorOccurred(QStringLiteral("Invalid WebSocket URL: %1").arg(wsUrl.toString()));
        return;
    }

    m_socket = new QTcpSocket(this);
    m_socket->setProxy(QNetworkProxy::NoProxy);
    connect(m_socket, &QTcpSocket::connected, this, &LocalWebSocketClient::onSocketConnected);
    connect(m_socket, &QTcpSocket::readyRead, this, &LocalWebSocketClient::onSocketReadyRead);
    connect(m_socket, &QTcpSocket::disconnected, this, &LocalWebSocketClient::onSocketDisconnected);
    connect(m_socket, &QTcpSocket::errorOccurred, this, &LocalWebSocketClient::onSocketError);

    m_state = State::ConnectingTcp;
    m_socket->connectToHost(wsUrl.host(), static_cast<quint16>(wsUrl.port()));
}

void LocalWebSocketClient::close(quint16 code, const QString &reason)
{
    if (!m_socket) {
        m_state = State::Disconnected;
        return;
    }
    if (m_state == State::Open) {
        QByteArray payload;
        const quint16 beCode = qToBigEndian(code);
        payload.append(reinterpret_cast<const char *>(&beCode), 2);
        if (!reason.isEmpty()) payload.append(reason.toUtf8().left(123));
        sendFrame(0x8, payload);
        m_state = State::Closing;
        m_socket->flush();
        m_socket->disconnectFromHost();
        return;
    }
    m_state = State::Disconnected;
    m_socket->abort();
}

bool LocalWebSocketClient::sendTextMessage(const QString &message)
{
    if (!isConnected()) return false;
    return sendFrame(0x1, message.toUtf8());
}

void LocalWebSocketClient::onSocketConnected()
{
    quint32 rawKey[4] = {};
    QRandomGenerator::global()->fillRange(rawKey, 4);
    m_wsKey = QByteArray(reinterpret_cast<const char *>(rawKey), 16).toBase64();
    m_expectedAccept = computeAcceptKey(m_wsKey);

    QString pathAndQuery = m_url.path(QUrl::FullyEncoded);
    if (pathAndQuery.isEmpty()) pathAndQuery = QStringLiteral("/");
    if (m_url.hasQuery()) {
        pathAndQuery += QLatin1Char('?') + m_url.query(QUrl::FullyEncoded);
    }

    const QByteArray req = "GET " + pathAndQuery.toUtf8() + " HTTP/1.1\r\n"
                           "Host: " + m_url.host().toUtf8() + ":" + QByteArray::number(m_url.port()) + "\r\n"
                           "Upgrade: websocket\r\n"
                           "Connection: Upgrade\r\n"
                           "Sec-WebSocket-Key: " + m_wsKey + "\r\n"
                           "Sec-WebSocket-Version: 13\r\n\r\n";

    m_state = State::Handshaking;
    m_socket->write(req);
    m_socket->flush();
}

void LocalWebSocketClient::onSocketReadyRead()
{
    if (!m_socket) return;
    QPointer<LocalWebSocketClient> guard(this);
    m_readBuffer.append(m_socket->readAll());

    if (m_state == State::Handshaking) {
        processHandshake();
        if (!guard) return;
    }
    if (m_state == State::Open) {
        processFrames();
    }
}

void LocalWebSocketClient::onSocketDisconnected()
{
    const bool wasOpenOrClosing = (m_state == State::Open || m_state == State::Closing);
    m_state = State::Disconnected;
    m_readBuffer.clear();
    m_fragmentBuffer.clear();
    m_inFragment = false;
    if (wasOpenOrClosing) {
        emit disconnected();
    }
}

void LocalWebSocketClient::onSocketError(QAbstractSocket::SocketError socketError)
{
    if (m_state == State::Closing && socketError == QAbstractSocket::RemoteHostClosedError) {
        return;
    }
    const QString msg = m_socket ? m_socket->errorString() : QStringLiteral("WebSocket TCP error");
    failAndClose(msg);
}

void LocalWebSocketClient::failAndClose(const QString &error)
{
    QPointer<LocalWebSocketClient> guard(this);
    const bool wasOpen = (m_state == State::Open);
    m_state = State::Disconnected;
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    emit errorOccurred(error);
    if (!guard) return;
    if (wasOpen) {
        emit disconnected();
    }
}

void LocalWebSocketClient::processHandshake()
{
    const qsizetype hdrEnd = m_readBuffer.indexOf("\r\n\r\n");
    if (hdrEnd < 0) {
        if (m_readBuffer.size() > 65536) {
            failAndClose(QStringLiteral("WebSocket handshake header too large"));
        }
        return;
    }

    const QByteArray headerBlock = m_readBuffer.left(hdrEnd);
    m_readBuffer.remove(0, hdrEnd + 4);

    const QList<QByteArray> lines = headerBlock.split('\n');
    if (lines.isEmpty()) {
        failAndClose(QStringLiteral("Empty WebSocket handshake response"));
        return;
    }
    const QByteArray statusLine = lines[0].trimmed();
    if (!statusLine.startsWith("HTTP/1.1 101") && !statusLine.startsWith("HTTP/1.0 101")) {
        failAndClose(QStringLiteral("Unexpected WebSocket status: %1").arg(QString::fromUtf8(statusLine)));
        return;
    }

    QHash<QByteArray, QByteArray> headers;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines[i].trimmed();
        const qsizetype colon = line.indexOf(':');
        if (colon > 0) {
            headers.insert(line.left(colon).trimmed().toLower(), line.mid(colon + 1).trimmed());
        }
    }

    if (headers.value("upgrade").toLower() != "websocket"
        || !headers.value("connection").toLower().contains("upgrade")
        || headers.value("sec-websocket-accept") != m_expectedAccept) {
        failAndClose(QStringLiteral("WebSocket handshake Sec-WebSocket-Accept mismatch"));
        return;
    }

    m_state = State::Open;
    QPointer<LocalWebSocketClient> guard(this);
    emit connected();
    if (!guard) return;
}

void LocalWebSocketClient::processFrames()
{
    QStringList completedMessages;
    bool receivedClose = false;
    QByteArray closePayload;

    qsizetype off = 0;
    const qsizetype total = m_readBuffer.size();
    while (total - off >= 2) {
        const quint8 b0 = static_cast<quint8>(m_readBuffer[off]);
        const quint8 b1 = static_cast<quint8>(m_readBuffer[off + 1]);
        const bool fin = (b0 & 0x80) != 0;
        const quint8 opcode = b0 & 0x0F;
        const bool masked = (b1 & 0x80) != 0;
        quint64 payloadLen = b1 & 0x7F;
        qsizetype hdrLen = 2;

        if (payloadLen == 126) {
            if (total - off < hdrLen + 2) break;
            quint16 be16 = 0;
            std::memcpy(&be16, m_readBuffer.constData() + off + hdrLen, 2);
            payloadLen = qFromBigEndian(be16);
            hdrLen += 2;
        } else if (payloadLen == 127) {
            if (total - off < hdrLen + 8) break;
            quint64 be64 = 0;
            std::memcpy(&be64, m_readBuffer.constData() + off + hdrLen, 8);
            payloadLen = qFromBigEndian(be64);
            hdrLen += 8;
        }

        quint8 maskKey[4] = {};
        if (masked) {
            if (total - off < hdrLen + 4) break;
            std::memcpy(maskKey, m_readBuffer.constData() + off + hdrLen, 4);
            hdrLen += 4;
        }

        const quint64 avail = static_cast<quint64>(total - off - hdrLen);
        if (avail < payloadLen) break;

        QByteArray payload(m_readBuffer.constData() + off + hdrLen, static_cast<qsizetype>(payloadLen));
        if (masked) {
            for (qsizetype i = 0; i < payload.size(); ++i) {
                payload[i] = static_cast<char>(static_cast<quint8>(payload[i]) ^ maskKey[i & 3]);
            }
        }
        off += hdrLen + static_cast<qsizetype>(payloadLen);

        // RFC 6455 §5.4: control frames (opcode >= 0x8) may arrive between data fragments.
        if (opcode == 0x9) {
            // Ping -> immediately reply with masked Pong containing the exact same payload
            sendFrame(0xA, payload);
            continue;
        }
        if (opcode == 0xA) {
            // Pong -> ignore
            continue;
        }
        if (opcode == 0x8) {
            // Close
            receivedClose = true;
            closePayload = payload.left(2);
            break;
        }

        if (opcode == 0x1 || opcode == 0x2) {
            if (fin) {
                if (opcode == 0x1) completedMessages.append(QString::fromUtf8(payload));
            } else {
                m_inFragment = true;
                m_fragmentOpcode = opcode;
                m_fragmentBuffer = payload;
            }
        } else if (opcode == 0x0 && m_inFragment) {
            m_fragmentBuffer.append(payload);
            if (fin) {
                if (m_fragmentOpcode == 0x1) {
                    completedMessages.append(QString::fromUtf8(m_fragmentBuffer));
                }
                m_fragmentBuffer.clear();
                m_inFragment = false;
                m_fragmentOpcode = 0;
            }
        }
    }

    if (off > 0) {
        m_readBuffer.remove(0, off);
    }

    QPointer<LocalWebSocketClient> guard(this);
    for (const QString &msg : std::as_const(completedMessages)) {
        emit textMessageReceived(msg);
        if (!guard || m_state != State::Open) return;
    }

    if (receivedClose && m_state == State::Open) {
        sendFrame(0x8, closePayload);
        m_state = State::Closing;
        if (m_socket) {
            m_socket->flush();
            m_socket->disconnectFromHost();
        }
    }
}

bool LocalWebSocketClient::sendFrame(quint8 opcode, const QByteArray &payload)
{
    if (!m_socket || m_socket->state() != QAbstractSocket::ConnectedState) return false;

    const quint64 len = static_cast<quint64>(payload.size());
    QByteArray frame;
    frame.reserve(static_cast<qsizetype>(len) + 14);
    frame.append(static_cast<char>(0x80 | (opcode & 0x0F)));

    if (len <= 125) {
        frame.append(static_cast<char>(0x80 | static_cast<quint8>(len)));
    } else if (len <= 65535) {
        frame.append(static_cast<char>(0x80 | 126));
        const quint16 be16 = qToBigEndian(static_cast<quint16>(len));
        frame.append(reinterpret_cast<const char *>(&be16), 2);
    } else {
        frame.append(static_cast<char>(0x80 | 127));
        const quint64 be64 = qToBigEndian(len);
        frame.append(reinterpret_cast<const char *>(&be64), 8);
    }

    const quint32 randMask = QRandomGenerator::global()->generate();
    quint8 mask[4] = {};
    std::memcpy(mask, &randMask, 4);
    frame.append(reinterpret_cast<const char *>(mask), 4);

    const qsizetype payloadOffset = frame.size();
    frame.resize(payloadOffset + payload.size());
    const char *src = payload.constData();
    char *dst = frame.data() + payloadOffset;
    for (qsizetype i = 0; i < payload.size(); ++i) {
        dst[i] = static_cast<char>(static_cast<quint8>(src[i]) ^ mask[i & 3]);
    }

    const qint64 written = m_socket->write(frame);
    m_socket->flush();
    return written == frame.size();
}

// ============================================================================
// WebCdpBridge
// ============================================================================

WebCdpBridge::WebCdpBridge(QObject *parent)
    : QObject(parent)
{
    m_nam.setProxy(QNetworkProxy::NoProxy);
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(200);
    connect(m_pollTimer, &QTimer::timeout, this, &WebCdpBridge::pollTargets);

    m_attachDeadlineTimer = new QTimer(this);
    m_attachDeadlineTimer->setSingleShot(true);
    connect(m_attachDeadlineTimer, &QTimer::timeout, this, [this]() {
        if (m_attaching) {
            finishAttach(false, QStringLiteral("Timed out waiting for CDP target on port %1").arg(m_cdpPort));
        }
    });
}

WebCdpBridge::~WebCdpBridge()
{
    detach();
}

QString WebCdpBridge::findInstalledBrowser()
{
#ifdef Q_OS_WIN
    static const wchar_t *kRegSubKeys[] = {
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\msedge.exe",
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\chrome.exe",
    };
    const HKEY roots[] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
    const DWORD viewFlags[] = {0, KEY_WOW64_64KEY, KEY_WOW64_32KEY};
    for (const wchar_t *subKey : kRegSubKeys) {
        for (HKEY rootKey : roots) {
            for (DWORD flag : viewFlags) {
                const QString path = queryRegDefaultString(rootKey, subKey, flag);
                if (!path.isEmpty() && QFileInfo(path).isFile()) {
                    return QDir::toNativeSeparators(path);
                }
            }
        }
    }

    const QString pf86 = qEnvironmentVariable("ProgramFiles(x86)");
    const QString pf = qEnvironmentVariable("ProgramFiles");
    const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
    const QStringList candidates = {
        pf86 + QStringLiteral("\\Microsoft\\Edge\\Application\\msedge.exe"),
        pf + QStringLiteral("\\Microsoft\\Edge\\Application\\msedge.exe"),
        localApp + QStringLiteral("\\Microsoft\\Edge\\Application\\msedge.exe"),
        pf + QStringLiteral("\\Google\\Chrome\\Application\\chrome.exe"),
        pf86 + QStringLiteral("\\Google\\Chrome\\Application\\chrome.exe"),
        localApp + QStringLiteral("\\Google\\Chrome\\Application\\chrome.exe"),
    };
    for (const QString &c : candidates) {
        if (!c.isEmpty() && QFileInfo(c).isFile()) {
            return QDir::toNativeSeparators(c);
        }
    }
#endif
    return {};
}

quint16 WebCdpBridge::allocateFreeLoopbackPort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0)) {
        return 0;
    }
    const quint16 port = probe.serverPort();
    probe.close();
    return port;
}

QString WebCdpBridge::loadRuntimeScript()
{
    return QString::fromUtf8(reinterpret_cast<const char *>(kBridgeRuntimeJsBytes),
                             static_cast<qsizetype>(kBridgeRuntimeJsSize));
}

QString WebCdpBridge::browserProfileDirForGame(const QString &targetPath)
{
    const QString norm = QDir::cleanPath(QFileInfo(targetPath).absoluteFilePath()).toLower();
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(norm.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return QDir::cleanPath(base + QStringLiteral("/web_profiles/") + hash);
}

bool WebCdpBridge::patchPackageJsonChromiumArgs(const QString &gameDir,
                                                quint16 cdpPort,
                                                QString *backupPathOut,
                                                QString *errorOut,
                                                bool muteAudio)
{
    const QString pkgPath = QDir(gameDir).filePath(QStringLiteral("package.json"));
    QFile inFile(pkgPath);
    if (!inFile.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open %1").arg(pkgPath);
        return false;
    }
    const QByteArray originalBytes = inFile.readAll();
    inFile.close();

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(originalBytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid package.json: %1").arg(parseErr.errorString());
        return false;
    }

    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const QString backupDir = QDir::cleanPath(base + QStringLiteral("/runtime"));
    if (!QDir().mkpath(backupDir)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create backup dir: %1").arg(backupDir);
        return false;
    }
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(QDir::cleanPath(pkgPath).toLower().toUtf8(), QCryptographicHash::Sha256).toHex().left(12));
    const QString backupPath = backupDir + QStringLiteral("/nwjs-pkg-%1-%2.bak")
                                               .arg(hash, QUuid::createUuid().toString(QUuid::Id128).left(8));

    QSaveFile bakFile(backupPath);
    if (!bakFile.open(QIODevice::WriteOnly) || bakFile.write(originalBytes) != originalBytes.size() || !bakFile.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Cannot write package.json backup: %1").arg(backupPath);
        return false;
    }

    QJsonObject obj = doc.object();
    QString args = obj.value(QStringLiteral("chromium-args")).toString();
    args.remove(QRegularExpression(QStringLiteral(R"(--remote-debugging-port=\d+)")));
    args.remove(QRegularExpression(QStringLiteral(R"((?:^|\s)--disable-devtools(?=\s|$))")));
    args = args.simplified();
    if (!args.isEmpty()) args += QLatin1Char(' ');
    args += QStringLiteral("--remote-debugging-port=%1").arg(cdpPort);
    if (muteAudio && !args.contains(QLatin1String("--mute-audio"))) {
        args += QStringLiteral(" --mute-audio");
    }
    obj.insert(QStringLiteral("chromium-args"), args);

    const QByteArray patchedBytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    QSaveFile outFile(pkgPath);
    if (!outFile.open(QIODevice::WriteOnly) || outFile.write(patchedBytes) != patchedBytes.size() || !outFile.commit()) {
        QFile::remove(backupPath);
        if (errorOut) *errorOut = QStringLiteral("Cannot write patched package.json: %1").arg(pkgPath);
        return false;
    }

    if (backupPathOut) *backupPathOut = backupPath;
    return true;
}

bool WebCdpBridge::restorePackageJson(const QString &gameDir,
                                      const QString &backupPath,
                                      QString *errorOut)
{
    if (gameDir.isEmpty() || backupPath.isEmpty()) return true;
    QFile bakFile(backupPath);
    if (!bakFile.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open package.json backup: %1").arg(backupPath);
        return false;
    }
    const QByteArray originalBytes = bakFile.readAll();
    bakFile.close();

    const QString pkgPath = QDir(gameDir).filePath(QStringLiteral("package.json"));
    QSaveFile outFile(pkgPath);
    if (!outFile.open(QIODevice::WriteOnly) || outFile.write(originalBytes) != originalBytes.size() || !outFile.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Cannot restore package.json: %1").arg(pkgPath);
        return false;
    }
    QFile::remove(backupPath);
    return true;
}

void WebCdpBridge::setTranslationEndpoint(const QString &baseUrl, const QString &sessionId, const QString &token)
{
    QString trimmed = baseUrl.trimmed();
    while (trimmed.endsWith(QLatin1Char('/'))) trimmed.chop(1);
    m_translationBaseUrl = trimmed;
    m_translationSessionId = sessionId;
    m_translationToken = token;
}

void WebCdpBridge::setRuntimeConfig(bool translationEnabled, bool demosaicEnabled)
{
    m_translationEnabled = translationEnabled;
    m_demosaicEnabled = demosaicEnabled;
    if (!m_capabilities.isEmpty()) {
        m_capabilities.insert(QStringLiteral("translationEnabled"), m_translationEnabled);
        m_capabilities.insert(QStringLiteral("demosaicEnabled"), m_demosaicEnabled);
    }
    if (isConnected()) {
        pushRuntimeConfigUpdate();
    }
}

void WebCdpBridge::setTranslationEnabled(bool enabled)
{
    m_translationEnabled = enabled;
    if (!m_capabilities.isEmpty()) {
        m_capabilities.insert(QStringLiteral("translationEnabled"), m_translationEnabled);
    }
    if (isConnected()) {
        pushRuntimeConfigUpdate();
    }
}

void WebCdpBridge::setDemosaicEnabled(bool enabled)
{
    m_demosaicEnabled = enabled;
    if (!m_capabilities.isEmpty()) {
        m_capabilities.insert(QStringLiteral("demosaicEnabled"), m_demosaicEnabled);
    }
    if (isConnected()) {
        pushRuntimeConfigUpdate();
    }
}

void WebCdpBridge::pushRuntimeConfigUpdate()
{
    const QJsonObject cfg{
        {QStringLiteral("engineHint"), m_engineHint},
        {QStringLiteral("translationEnabled"), m_translationEnabled},
        {QStringLiteral("demosaicEnabled"), m_demosaicEnabled}
    };
    const QString expr = QStringLiteral("window.__agtUpdateConfig && window.__agtUpdateConfig(%1)")
                             .arg(jsonToJsLiteral(QJsonDocument(cfg).toJson(QJsonDocument::Compact)));
    sendCdpCommand(QStringLiteral("Runtime.evaluate"),
                   QJsonObject{{QStringLiteral("expression"), expr}, {QStringLiteral("returnByValue"), true}},
                   {},
                   5000);
}

QString WebCdpBridge::buildBootstrapScript() const
{
    const QJsonObject cfg{
        {QStringLiteral("engineHint"), m_engineHint},
        {QStringLiteral("translationEnabled"), m_translationEnabled},
        {QStringLiteral("demosaicEnabled"), m_demosaicEnabled}
    };
    const QString cfgJson = jsonToJsLiteral(QJsonDocument(cfg).toJson(QJsonDocument::Compact));
    return QStringLiteral("(function(){window.__agtBootstrapConfig=%1;\n%2\n})();")
        .arg(cfgJson, loadRuntimeScript());
}

bool WebCdpBridge::isConnected() const
{
    return m_connected && m_ws && m_ws->isConnected();
}

void WebCdpBridge::attachAsync(quint16 cdpPort,
                               qint64 pid,
                               const QString &engineHint,
                               int timeoutMs,
                               std::function<void(bool ok, const QString &error)> onDone)
{
    detach();

    m_cdpPort = cdpPort;
    m_pid = pid;
    m_engineHint = engineHint;
    m_attaching = true;
    m_connected = false;
    m_pollInFlight = false;
    m_capabilities = QJsonObject{};
    m_attachCallback = std::move(onDone);

    if (cdpPort == 0) {
        finishAttach(false, QStringLiteral("Invalid CDP port 0"));
        return;
    }

    m_attachDeadlineTimer->start(qMax(500, timeoutMs));
    m_pollTimer->start();
    pollTargets();
}

bool WebCdpBridge::attach(quint16 cdpPort, qint64 pid, const QString &engineHint, int timeoutMs)
{
    bool done = false;
    bool resultOk = false;
    QEventLoop loop;
    QPointer<WebCdpBridge> guard(this);

    attachAsync(cdpPort, pid, engineHint, timeoutMs, [&](bool ok, const QString &) {
        done = true;
        resultOk = ok;
        if (loop.isRunning()) loop.quit();
    });

    if (!done && guard) {
        QTimer safety;
        safety.setSingleShot(true);
        connect(&safety, &QTimer::timeout, &loop, &QEventLoop::quit);
        safety.start(qMax(1000, timeoutMs + 1000));
        loop.exec();
    }
    return guard && resultOk;
}

void WebCdpBridge::failAllPendingCdp(const QString &reason)
{
    auto pending = std::move(m_pendingCdp);
    m_pendingCdp.clear();
    for (auto it = pending.begin(); it != pending.end(); ++it) {
        if (it->timer) {
            it->timer->stop();
            it->timer->deleteLater();
        }
        if (it->callback) {
            it->callback(QJsonObject{{QStringLiteral("error"), QJsonObject{{QStringLiteral("message"), reason}}}});
        }
    }
}

void WebCdpBridge::detach()
{
    ++m_generation;
    const bool wasConnected = m_connected;
    m_connected = false;
    m_pollInFlight = false;

    if (m_pollTimer) m_pollTimer->stop();
    if (m_attachDeadlineTimer) m_attachDeadlineTimer->stop();

    // Cancel any in-flight HTTP replies safely
    const QList<QNetworkReply *> replies = m_inflightReplies.values();
    m_inflightReplies.clear();
    for (QNetworkReply *reply : replies) {
        if (reply) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }

    // Fail any pending CDP calls cleanly
    failAllPendingCdp(QStringLiteral("detached"));

    if (m_ws) {
        m_ws->disconnect(this);
        m_ws->close();
        m_ws->deleteLater();
        m_ws = nullptr;
    }

    if (m_attaching) {
        m_attaching = false;
        auto cb = std::move(m_attachCallback);
        m_attachCallback = nullptr;
        if (cb) cb(false, QStringLiteral("detached"));
    }

    m_capabilities = QJsonObject{};
    m_cdpPort = 0;
    m_pid = 0;

    if (wasConnected) {
        emit disconnected();
    }
}

void WebCdpBridge::finishAttach(bool ok, const QString &error)
{
    if (!m_attaching) return;
    m_attaching = false;
    m_pollTimer->stop();
    m_attachDeadlineTimer->stop();
    auto cb = std::move(m_attachCallback);
    m_attachCallback = nullptr;
    if (ok) {
        m_connected = true;
        emit connected(m_capabilities);
    } else {
        m_connected = false;
        failAllPendingCdp(error.isEmpty() ? QStringLiteral("attach-failed") : error);
        if (m_ws) {
            m_ws->disconnect(this);
            m_ws->close();
            m_ws->deleteLater();
            m_ws = nullptr;
        }
        if (!error.isEmpty()) {
            emit logMessage(QStringLiteral("WebCdpBridge attach failed: %1").arg(error));
        }
    }
    if (cb) cb(ok, error);
}

void WebCdpBridge::pollTargets()
{
    if (!m_attaching || m_pollInFlight || m_ws) return;
    m_pollInFlight = true;
    const quint64 gen = m_generation;

    QNetworkRequest req(QUrl(QStringLiteral("http://127.0.0.1:%1/json/list").arg(m_cdpPort)));
    req.setTransferTimeout(1500);
    QNetworkReply *reply = m_nam.get(req);
    m_inflightReplies.insert(reply);

    connect(reply, &QNetworkReply::finished, this, [this, reply, gen]() {
        m_inflightReplies.remove(reply);
        reply->deleteLater();
        if (gen != m_generation || !m_attaching) return;
        m_pollInFlight = false;

        if (reply->error() != QNetworkReply::NoError) return;

        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        if (!doc.isArray()) return;

        QString fallbackWs;
        QString nwjsExtWs;
        QString bestWs;
        const QJsonArray arr = doc.array();
        for (const QJsonValue &val : arr) {
            const QJsonObject obj = val.toObject();
            const QString type = obj.value(QStringLiteral("type")).toString();
            const QString url = obj.value(QStringLiteral("url")).toString();
            const QString wsUrl = obj.value(QStringLiteral("webSocketDebuggerUrl")).toString();
            const bool isRenderTarget = (type == QLatin1String("page") || type == QLatin1String("app"));
            if (wsUrl.isEmpty() || !isRenderTarget || isIgnoredTargetUrl(url)) {
                continue;
            }
            if (isExtensionTargetUrl(url)) {
                // NW.js (RPG Maker MV/MZ) hosts the main game index.html under chrome-extension://<id>/.
                if (nwjsExtWs.isEmpty()) nwjsExtWs = wsUrl;
                continue;
            }
            if (url != QLatin1String("about:blank")) {
                bestWs = wsUrl;
                break;
            }
            if (fallbackWs.isEmpty()) fallbackWs = wsUrl;
        }
        const QString chosen = !bestWs.isEmpty() ? bestWs : (!nwjsExtWs.isEmpty() ? nwjsExtWs : fallbackWs);
        if (!chosen.isEmpty()) {
            m_pollTimer->stop();
            connectWebSocket(QUrl(chosen));
        }
    });
}

void WebCdpBridge::connectWebSocket(const QUrl &wsUrl)
{
    const quint64 gen = m_generation;
    m_ws = new LocalWebSocketClient(this);
    connect(m_ws, &LocalWebSocketClient::connected, this, [this, gen]() {
        if (gen != m_generation) return;
        initializeCdpSession();
    });
    connect(m_ws, &LocalWebSocketClient::textMessageReceived, this, [this, gen](const QString &msg) {
        if (gen != m_generation) return;
        handleWsMessage(msg);
    });
    connect(m_ws, &LocalWebSocketClient::errorOccurred, this, [this, gen](const QString &err) {
        if (gen != m_generation) return;
        if (m_attaching) {
            finishAttach(false, err);
        } else {
            emit logMessage(QStringLiteral("WebCdpBridge WebSocket error: %1").arg(err));
        }
    });
    connect(m_ws, &LocalWebSocketClient::disconnected, this, [this, gen]() {
        if (gen != m_generation) return;
        if (m_attaching) {
            finishAttach(false, QStringLiteral("WebSocket disconnected during attach"));
        } else if (m_connected) {
            m_connected = false;
            failAllPendingCdp(QStringLiteral("ws-disconnected"));
            emit disconnected();
        }
    });
    m_ws->connectToUrl(wsUrl);
}

void WebCdpBridge::initializeCdpSession()
{
    const quint64 gen = m_generation;
    const QString bootstrap = buildBootstrapScript();

    sendCdpCommand(QStringLiteral("Runtime.enable"), QJsonObject{}, {}, 5000);
    sendCdpCommand(QStringLiteral("Page.enable"), QJsonObject{}, {}, 5000);
    sendCdpCommand(QStringLiteral("Runtime.addBinding"),
                   QJsonObject{{QStringLiteral("name"), QStringLiteral("__agtTranslateBatch")}},
                   {},
                   5000);
    sendCdpCommand(QStringLiteral("Page.addScriptToEvaluateOnNewDocument"),
                   QJsonObject{{QStringLiteral("source"), bootstrap}},
                   {},
                   5000);
    sendCdpCommand(QStringLiteral("Runtime.evaluate"),
                   QJsonObject{
                       {QStringLiteral("expression"), bootstrap},
                       {QStringLiteral("returnByValue"), true}
                   },
                   [this, gen](const QJsonObject &resp) {
                       if (gen != m_generation || !m_attaching) return;
                       if (resp.contains(QStringLiteral("error"))) {
                           finishAttach(false, QStringLiteral("Failed to inject bridge_runtime.js"));
                           return;
                       }
                       // Query capabilities from installed runtime (request() already allows m_attaching)
                       request(QStringLiteral("capabilities"), QJsonObject{}, [this, gen](const QJsonObject &capResp) {
                           if (gen != m_generation || !m_attaching) return;
                           if (capResp.value(QStringLiteral("ok")).toBool()) {
                               m_capabilities = capResp.value(QStringLiteral("result")).toObject();
                               finishAttach(true, QString());
                           } else {
                               finishAttach(false, capResp.value(QStringLiteral("error")).toString(QStringLiteral("capabilities-failed")));
                           }
                       }, 5000);
                   },
                   8000);
}

void WebCdpBridge::sendCdpCommand(const QString &method,
                                  const QJsonObject &params,
                                  std::function<void(const QJsonObject &)> cb,
                                  int timeoutMs)
{
    if (!m_ws || !m_ws->isConnected()) {
        if (cb) cb(QJsonObject{{QStringLiteral("error"), QJsonObject{{QStringLiteral("message"), QStringLiteral("not-connected")}}}});
        return;
    }

    const int id = m_nextCdpId++;
    const QJsonObject payload{
        {QStringLiteral("id"), id},
        {QStringLiteral("method"), method},
        {QStringLiteral("params"), params}
    };

    if (cb) {
        auto *timer = new QTimer(this);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, [this, id]() {
            auto it = m_pendingCdp.find(id);
            if (it == m_pendingCdp.end()) return;
            auto callback = std::move(it->callback);
            if (it->timer) it->timer->deleteLater();
            m_pendingCdp.erase(it);
            if (callback) {
                callback(QJsonObject{{QStringLiteral("error"), QJsonObject{{QStringLiteral("message"), QStringLiteral("cdp-timeout")}}}});
            }
        });
        timer->start(qMax(500, timeoutMs));
        m_pendingCdp.insert(id, PendingCdpCall{std::move(cb), timer});
    }

    const QString text = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    if (!m_ws->sendTextMessage(text)) {
        auto it = m_pendingCdp.find(id);
        if (it != m_pendingCdp.end()) {
            auto callback = std::move(it->callback);
            if (it->timer) {
                it->timer->stop();
                it->timer->deleteLater();
            }
            m_pendingCdp.erase(it);
            if (callback) {
                callback(QJsonObject{{QStringLiteral("error"), QJsonObject{{QStringLiteral("message"), QStringLiteral("ws-send-failed")}}}});
            }
        }
    }
}

void WebCdpBridge::handleWsMessage(const QString &msg)
{
    const QJsonDocument doc = QJsonDocument::fromJson(msg.toUtf8());
    if (!doc.isObject()) return;
    const QJsonObject obj = doc.object();

    if (obj.contains(QStringLiteral("id"))) {
        const int id = obj.value(QStringLiteral("id")).toInt();
        auto it = m_pendingCdp.find(id);
        if (it != m_pendingCdp.end()) {
            auto callback = std::move(it->callback);
            if (it->timer) {
                it->timer->stop();
                it->timer->deleteLater();
            }
            m_pendingCdp.erase(it);
            if (callback) callback(obj);
        }
        return;
    }

    const QString method = obj.value(QStringLiteral("method")).toString();
    if (method == QLatin1String("Runtime.bindingCalled")) {
        handleBindingCalled(obj.value(QStringLiteral("params")).toObject());
    }
}

void WebCdpBridge::handleBindingCalled(const QJsonObject &params)
{
    if (params.value(QStringLiteral("name")).toString() != QLatin1String("__agtTranslateBatch")) {
        return;
    }
    const QJsonObject payload = QJsonDocument::fromJson(params.value(QStringLiteral("payload")).toString().toUtf8()).object();
    const QString requestId = payload.value(QStringLiteral("requestId")).toString();
    const QJsonArray texts = payload.value(QStringLiteral("texts")).toArray();

    if (requestId.isEmpty()) return;
    if (texts.isEmpty()) {
        resolveJsTranslation(requestId, QJsonArray{}, QString());
        return;
    }
    if (m_translationBaseUrl.isEmpty()) {
        resolveJsTranslation(requestId, QJsonValue::Null, QStringLiteral("translation-endpoint-not-configured"));
        return;
    }

    const quint64 gen = m_generation;
    QNetworkRequest req(QUrl(m_translationBaseUrl + QStringLiteral("/batch")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json; charset=utf-8"));
    if (!m_translationSessionId.isEmpty()) {
        req.setRawHeader("X-UnityTools-Translation-Session", m_translationSessionId.toUtf8());
    }
    if (!m_translationToken.isEmpty()) {
        req.setRawHeader("X-UnityTools-Translation-Token", m_translationToken.toUtf8());
    }
    req.setTransferTimeout(15000);

    const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("texts"), texts}}).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = m_nam.post(req, body);
    m_inflightReplies.insert(reply);

    connect(reply, &QNetworkReply::finished, this, [this, reply, gen, requestId]() {
        m_inflightReplies.remove(reply);
        reply->deleteLater();
        if (gen != m_generation || !m_ws || !m_ws->isConnected()) return;

        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status != 200) {
            resolveJsTranslation(requestId, QJsonValue::Null,
                                 QStringLiteral("http-%1: %2").arg(status).arg(reply->errorString()));
            return;
        }
        const QJsonObject respObj = QJsonDocument::fromJson(reply->readAll()).object();
        const QJsonValue translations = respObj.value(QStringLiteral("translations"));
        if (!translations.isArray()) {
            resolveJsTranslation(requestId, QJsonValue::Null, QStringLiteral("invalid-translation-response"));
            return;
        }
        resolveJsTranslation(requestId, translations, QString());
    });
}

void WebCdpBridge::resolveJsTranslation(const QString &requestId, const QJsonValue &translations, const QString &error)
{
    if (!m_ws || !m_ws->isConnected()) return;
    const QString reqLit = jsStringLiteral(requestId);
    const QString trLit = translations.isArray()
                              ? jsonToJsLiteral(QJsonDocument(translations.toArray()).toJson(QJsonDocument::Compact))
                              : QStringLiteral("null");
    const QString errLit = error.isEmpty() ? QStringLiteral("null") : jsStringLiteral(error);
    const QString expr = QStringLiteral("window.__agtResolveTranslate && window.__agtResolveTranslate(%1, %2, %3)")
                             .arg(reqLit, trLit, errLit);
    sendCdpCommand(QStringLiteral("Runtime.evaluate"),
                   QJsonObject{{QStringLiteral("expression"), expr}, {QStringLiteral("returnByValue"), true}},
                   {},
                   5000);
}

void WebCdpBridge::request(const QString &action,
                           const QJsonObject &args,
                           std::function<void(const QJsonObject &)> cb,
                           int timeoutMs)
{
    if (!m_ws || !m_ws->isConnected() || (!m_connected && !m_attaching)) {
        if (cb) cb(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("not-connected")}});
        return;
    }

    const QString actionLit = jsStringLiteral(action);
    const QString argsLit = jsonToJsLiteral(QJsonDocument(args).toJson(QJsonDocument::Compact));
    const QString expr = QStringLiteral(
                             "(function(){"
                             "if(typeof window.__agtDispatch!=='function')return JSON.stringify({ok:false,state:'error',error:'runtime-not-installed'});"
                             "try{return JSON.stringify(window.__agtDispatch(%1,%2));}"
                             "catch(e){return JSON.stringify({ok:false,state:'error',error:String(e&&e.message?e.message:e)});}"
                             "})()")
                             .arg(actionLit, argsLit);

    sendCdpCommand(QStringLiteral("Runtime.evaluate"),
                   QJsonObject{
                       {QStringLiteral("expression"), expr},
                       {QStringLiteral("returnByValue"), true},
                       {QStringLiteral("awaitPromise"), true}
                   },
                   [cb = std::move(cb)](const QJsonObject &cdpResp) {
                       if (!cb) return;
                       if (cdpResp.contains(QStringLiteral("error"))) {
                           const QString msg = cdpResp.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
                           cb(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("state"), QStringLiteral("error")}, {QStringLiteral("error"), msg}});
                           return;
                       }
                       const QJsonObject resObj = cdpResp.value(QStringLiteral("result")).toObject();
                       if (resObj.contains(QStringLiteral("exceptionDetails"))) {
                           const QString desc = resObj.value(QStringLiteral("exceptionDetails")).toObject()
                                                    .value(QStringLiteral("text")).toString(QStringLiteral("js-exception"));
                           cb(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("state"), QStringLiteral("error")}, {QStringLiteral("error"), desc}});
                           return;
                       }
                       const QString rawJson = resObj.value(QStringLiteral("result")).toObject().value(QStringLiteral("value")).toString();
                       const QJsonDocument parsed = QJsonDocument::fromJson(rawJson.toUtf8());
                       if (!parsed.isObject()) {
                           cb(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("state"), QStringLiteral("error")}, {QStringLiteral("error"), QStringLiteral("invalid-rpc-payload")}});
                           return;
                       }
                       cb(parsed.object());
                   },
                   timeoutMs);
}

QJsonObject WebCdpBridge::requestSync(const QString &action, const QJsonObject &args, int timeoutMs)
{
    bool done = false;
    QJsonObject result{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("timeout")}};
    QEventLoop loop;
    QPointer<WebCdpBridge> guard(this);

    request(action, args, [&](const QJsonObject &resp) {
        done = true;
        result = resp;
        if (loop.isRunning()) loop.quit();
    }, timeoutMs);

    if (!done && guard) {
        QTimer safety;
        safety.setSingleShot(true);
        connect(&safety, &QTimer::timeout, &loop, &QEventLoop::quit);
        safety.start(qMax(1000, timeoutMs + 1000));
        loop.exec();
    }
    return result;
}
