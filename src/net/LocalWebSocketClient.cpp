#include "net/LocalWebSocketClient.h"

#include <QCryptographicHash>
#include <QNetworkProxy>
#include <QPointer>
#include <QRandomGenerator>
#include <QTcpSocket>
#include <QtEndian>
#include <cstring>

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
    m_readOffset = 0;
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
        QPointer<LocalWebSocketClient> guard(this);
        QByteArray payload;
        const quint16 beCode = qToBigEndian(code);
        payload.append(reinterpret_cast<const char *>(&beCode), 2);
        if (!reason.isEmpty()) payload.append(reason.toUtf8().left(123));
        m_state = State::Closing;
        sendFrame(0x8, payload);
        if (guard && m_socket) {
            m_socket->flush();
            if (guard && m_socket) {
                m_socket->disconnectFromHost();
            }
        }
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
    m_readOffset = 0;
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

qsizetype LocalWebSocketClient::advanceAndCompactReadBuffer(QByteArray &buf, qsizetype &offset, qsizetype consumed)
{
    if (consumed > 0)
        offset += consumed;
    if (offset >= buf.size()) {
        buf.clear();
        offset = 0;
        return 0;
    }
    if (offset >= 65536 && offset * 2 >= buf.size()) {
        const qsizetype remain = buf.size() - offset;
        std::memmove(buf.data(), buf.constData() + offset, static_cast<size_t>(remain));
        buf.resize(remain);
        offset = 0;
        return remain;
    }
    return 0;
}

void LocalWebSocketClient::processHandshake()
{
    const qsizetype hdrEnd = m_readBuffer.indexOf("\r\n\r\n", m_readOffset);
    if (hdrEnd < 0) {
        if (m_readBuffer.size() - m_readOffset > 65536) {
            failAndClose(QStringLiteral("WebSocket handshake header too large"));
        }
        return;
    }

    const QByteArray headerBlock = m_readBuffer.mid(m_readOffset, hdrEnd - m_readOffset);
    advanceAndCompactReadBuffer(m_readBuffer, m_readOffset, (hdrEnd + 4) - m_readOffset);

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

    constexpr quint64 kMaxWebSocketFrameBytes = 16ULL * 1024ULL * 1024ULL;
    qsizetype off = m_readOffset;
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

        if (payloadLen > kMaxWebSocketFrameBytes) {
            failAndClose(QStringLiteral("websocket-frame-too-large"));
            return;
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
            if (static_cast<quint64>(m_fragmentBuffer.size()) + payloadLen > kMaxWebSocketFrameBytes) {
                m_fragmentBuffer.clear();
                m_inFragment = false;
                m_fragmentOpcode = 0;
                failAndClose(QStringLiteral("websocket-message-too-large"));
                return;
            }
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

    if (off > m_readOffset) {
        advanceAndCompactReadBuffer(m_readBuffer, m_readOffset, off - m_readOffset);
    }

    QPointer<LocalWebSocketClient> guard(this);
    for (const QString &msg : std::as_const(completedMessages)) {
        emit textMessageReceived(msg);
        if (!guard || m_state != State::Open) return;
    }

    if (receivedClose && m_state == State::Open) {
        m_state = State::Closing;
        sendFrame(0x8, closePayload);
        if (guard && m_socket) {
            m_socket->flush();
            if (guard && m_socket) {
                m_socket->disconnectFromHost();
            }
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

    QPointer<LocalWebSocketClient> guard(this);
    const qint64 written = m_socket->write(frame);
    if (guard && m_socket) {
        m_socket->flush();
    }
    return written == frame.size();
}
