// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTcpSocket>
#include <QUrl>

// Lightweight RFC 6455 loopback WebSocket client built directly on Qt6::Network (QTcpSocket).
class LocalWebSocketClient : public QObject
{
    Q_OBJECT
public:
    explicit LocalWebSocketClient(QObject *parent = nullptr);
    ~LocalWebSocketClient() override;

    void connectToUrl(const QUrl &wsUrl);
    void close(quint16 code = 1000, const QString &reason = QString());
    bool isConnected() const;
    bool sendTextMessage(const QString &message);

    static QByteArray computeAcceptKey(const QByteArray &secWebSocketKey);
    static qsizetype advanceAndCompactReadBuffer(QByteArray &buf, qsizetype &offset, qsizetype consumed);

signals:
    void connected();
    void textMessageReceived(const QString &message);
    void disconnected();
    void errorOccurred(const QString &error);

private:
    enum class State {
        Disconnected,
        ConnectingTcp,
        Handshaking,
        Open,
        Closing
    };

    void onSocketConnected();
    void onSocketReadyRead();
    void onSocketDisconnected();
    void onSocketError(QAbstractSocket::SocketError socketError);
    void processHandshake();
    void processFrames();
    bool sendFrame(quint8 opcode, const QByteArray &payload);
    void failAndClose(const QString &error);

    QTcpSocket *m_socket = nullptr;
    State m_state = State::Disconnected;
    QUrl m_url;
    QByteArray m_wsKey;
    QByteArray m_expectedAccept;
    QByteArray m_readBuffer;
    qsizetype m_readOffset = 0;
    bool m_inFragment = false;
    quint8 m_fragmentOpcode = 0;
    QByteArray m_fragmentBuffer;
};
