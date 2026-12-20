#pragma once
#include <QObject>
#include <QJsonObject>
#include <QNetworkReply>
#include <QHash>
#include <QSet>
#include "bridge_spi/BridgeTypes.h"
#include "net/HttpTransport.h"

class CheatBridgeClient : public QObject
{
    Q_OBJECT
public:
    explicit CheatBridgeClient(QObject *parent = nullptr);

    void openSession(const GameSession &session);
    bool openHandshake(const QString &path, qint64 expectedPid, const QString &expectedRuntime, const QString &token);
    void cancelSession();
    const GameSession &session() const { return m_session; }
    bool isConnected() const { return m_connected; }
    bool acceptResponse(const CheatResponse &response) const;
    QString request(const QString &path, const QByteArray &method, const QJsonObject &arguments = {}, int budgetMs = 15000);
    void cancelRequest(const QString &requestId);
    void releaseResources(const QStringList &objects, const QStringList &snapshots);
    void acknowledge(const QString &requestId);
    void sendControl(const GameSession &session, const QString &path, const QJsonObject &arguments); // 发后不管的 POST

signals:
    void sessionChanged();
    void completed(const QString &requestId, const QString &path, const QJsonObject &envelope);
    void failed(const QString &requestId, const QString &path, const QString &error);

private:
    bool acceptEnvelope(const QJsonObject &envelope, const QString &requestId) const;
    QString baseUrl() const;
    GameSession m_session;
    bool m_connected = false;
    agt::net::AsyncHttpClient m_network;
    QHash<QString, QNetworkReply *> m_requests;
    QSet<QString> m_cancelledRequests;
    quint64 m_sessionGeneration = 0;
};
