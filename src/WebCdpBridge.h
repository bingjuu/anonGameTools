#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTcpSocket>
#include <QUrl>
#include <cstdint>
#include <functional>

class QNetworkReply;
class QTimer;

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

// Chrome DevTools Protocol (CDP) bridge for Chromium / NW.js / Electron / Edge-Chrome Web games.
class WebCdpBridge : public QObject
{
    Q_OBJECT
public:
    enum class TransportMode : uint8_t {
        CdpWebSocket = 0,
        NwjsPluginHttp
    };

    explicit WebCdpBridge(QObject *parent = nullptr);
    ~WebCdpBridge() override;

    static QString findInstalledBrowser();
    static quint16 allocateFreeLoopbackPort();
    static QString loadRuntimeScript();
    static QString browserProfileDirForGame(const QString &targetPath);
    static bool patchPackageJsonChromiumArgs(const QString &gameDir,
                                             quint16 cdpPort,
                                             QString *backupPathOut = nullptr,
                                             QString *errorOut = nullptr,
                                             bool muteAudio = false);
    static bool restorePackageJson(const QString &gameDir,
                                   const QString &backupPath,
                                   QString *errorOut = nullptr);

    void setTranslationEndpoint(const QString &baseUrl, const QString &sessionId, const QString &token);
    void setRuntimeConfig(bool translationEnabled, bool demosaicEnabled, const QString &targetLang = QString());
    void setTargetLang(const QString &targetLang);
    void setTranslationEnabled(bool enabled);
    void setDemosaicEnabled(bool enabled);

    void attachAsync(quint16 cdpPort,
                     qint64 pid,
                     const QString &engineHint,
                     int timeoutMs = 15000,
                     std::function<void(bool ok, const QString &error)> onDone = {});
    void attachNwjsPluginAsync(const QString &handshakePath,
                               const QString &expectedSessionId,
                               const QString &token,
                               qint64 pid,
                               const QString &engineHint,
                               int timeoutMs = 15000,
                               std::function<void(bool ok, const QString &error)> onDone = {});
    bool attach(quint16 cdpPort, qint64 pid, const QString &engineHint, int timeoutMs = 15000);
    void detach();

    bool isConnected() const;
    TransportMode transportMode() const { return m_transportMode; }
    quint16 cdpPort() const { return m_cdpPort; }
    quint16 pluginPort() const { return m_pluginPort; }
    quint16 activePort() const
    {
        return m_transportMode == TransportMode::NwjsPluginHttp ? m_pluginPort : m_cdpPort;
    }
    qint64 pid() const { return m_pid; }
    QString engineHint() const { return m_engineHint; }
    QJsonObject capabilities() const { return m_capabilities; }

    void request(const QString &action,
                 const QJsonObject &args,
                 std::function<void(const QJsonObject &)> cb,
                 int timeoutMs = 10000);
    QJsonObject requestSync(const QString &action, const QJsonObject &args, int timeoutMs = 10000);

signals:
    void connected(const QJsonObject &capabilities);
    void disconnected();
    void logMessage(const QString &msg);

private:
    struct PendingCdpCall {
        std::function<void(const QJsonObject &)> callback;
        QTimer *timer = nullptr;
    };

    void pollTargets();
    void pollNwjsHandshake();
    void sendPluginHttpRequest(const QString &method,
                               const QString &path,
                               const QJsonObject &body,
                               std::function<void(const QJsonObject &)> cb,
                               int timeoutMs = 10000);
    void connectWebSocket(const QUrl &wsUrl);
    void initializeCdpSession();
    void sendCdpCommand(const QString &method,
                        const QJsonObject &params,
                        std::function<void(const QJsonObject &)> cb,
                        int timeoutMs = 10000);
    void handleWsMessage(const QString &msg);
    void handleBindingCalled(const QJsonObject &params);
    void resolveJsTranslation(const QString &requestId, const QJsonValue &translations, const QString &error);
    void finishAttach(bool ok, const QString &error);
    void failAllPendingCdp(const QString &reason);
    void pushRuntimeConfigUpdate();
    QString buildBootstrapScript() const;

    QNetworkAccessManager m_nam;
    LocalWebSocketClient *m_ws = nullptr;
    QTimer *m_pollTimer = nullptr;
    QTimer *m_attachDeadlineTimer = nullptr;

    quint64 m_generation = 0;
    TransportMode m_transportMode = TransportMode::CdpWebSocket;
    quint16 m_cdpPort = 0;
    quint16 m_pluginPort = 0;
    qint64 m_pid = 0;
    QString m_engineHint;
    QString m_pluginHandshakePath;
    QString m_pluginExpectedSessionId;
    QString m_pluginSessionId;
    QString m_pluginToken;
    bool m_attaching = false;
    bool m_connected = false;
    bool m_pollInFlight = false;
    bool m_translationEnabled = true;
    bool m_demosaicEnabled = false;

    QString m_translationBaseUrl;
    QString m_translationSessionId;
    QString m_translationToken;
    QString m_targetLang;

    QJsonObject m_capabilities;
    int m_nextCdpId = 1;
    QHash<int, PendingCdpCall> m_pendingCdp;
    QHash<QNetworkReply *, std::function<void(const QJsonObject &)>> m_pendingPluginHttp;
    QSet<QNetworkReply *> m_inflightReplies;
    std::function<void(bool, const QString &)> m_attachCallback;
};
