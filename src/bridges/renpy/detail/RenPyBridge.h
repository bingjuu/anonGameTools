#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <functional>
#include "net/HttpTransport.h"

class QNetworkReply;
class QTimer;

// Lightweight loopback HTTP bridge for Ren'Py 7 (Python 2.7) and Ren'Py 8 (Python 3.x).
class RenPyBridge : public QObject
{
    Q_OBJECT
public:
    explicit RenPyBridge(QObject *parent = nullptr);
    ~RenPyBridge() override;

    static QString bridgeScriptPath(const QString &gameDir);
    static QString compiledScriptPath(const QString &gameDir);
    static QString loadBridgeScript();
    static bool cleanupBridgeScript(const QString &gameDir);
    static QString pendingCleanupRegistryPath();
    static bool recordPendingCleanup(const QString &gameDir);
    static bool clearPendingCleanup(const QString &gameDir);
    static int sweepPendingCleanups();

    bool deployBridgeScript(const QString &gameDir, QString *errorOut = nullptr);

    void startHandshakePolling(const QString &handshakePath,
                               const QString &expectedSessionId,
                               const QString &token,
                               int timeoutMs = 20000);
    bool connectFromHandshake(const QString &handshakePath,
                              const QString &expectedSessionId,
                              const QString &token);
    void disconnectBridge();

    bool isConnected() const { return m_connected; }
    quint16 port() const { return m_port; }
    qint64 pid() const { return m_pid; }
    QString sessionId() const { return m_sessionId; }
    QJsonObject capabilities() const { return m_capabilities; }

    void request(const QString &method,
                 const QString &path,
                 const QJsonObject &body,
                 std::function<void(const QJsonObject &)> cb,
                 int timeoutMs = 10000);
    QJsonObject requestSync(const QString &method,
                            const QString &path,
                            const QJsonObject &body,
                            int timeoutMs = 10000);

    void setSpeed(double scale,
                  std::function<void(const QJsonObject &)> cb = {},
                  int timeoutMs = 5000);
    QJsonObject setSpeedSync(double scale, int timeoutMs = 5000);

signals:
    void connected(const QJsonObject &capabilities);
    void disconnected();
    void logMessage(const QString &msg);

private:
    void pollHandshakeOnce();
    void stopHandshakePolling();

    agt::net::AsyncHttpClient m_nam;
    QTimer *m_pollTimer = nullptr;
    QTimer *m_pollDeadlineTimer = nullptr;

    quint64 m_generation = 0;
    bool m_connected = false;
    bool m_connectedEmitted = false;
    quint16 m_port = 0;
    qint64 m_pid = 0;
    QString m_sessionId;
    QString m_token;
    QJsonObject m_capabilities;

    QString m_pollHandshakePath;
    QString m_pollExpectedSessionId;
    QString m_pollToken;

    QHash<QNetworkReply *, std::function<void(const QJsonObject &)>> m_pendingReplies;
};
