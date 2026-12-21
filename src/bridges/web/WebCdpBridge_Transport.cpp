#include "detail/WebCdpBridge.h"
#include "detail/WebCdpBridgeInternal.h"

#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

using namespace webcdp_detail;

namespace {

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

} // namespace

void WebCdpBridge::pollTargets()
{
    if (m_transportMode == TransportMode::NwjsPluginHttp) {
        pollNwjsHandshake();
        return;
    }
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

void WebCdpBridge::pollNwjsHandshake()
{
    if (!m_attaching || m_pollInFlight || m_transportMode != TransportMode::NwjsPluginHttp) return;
    if (m_pluginHandshakePath.isEmpty()) return;

    QFile f(m_pluginHandshakePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    if (!doc.isObject()) return;

    const QJsonObject obj = doc.object();
    const QString proto = obj.value(QStringLiteral("protocolVersion")).toString();
    const QString runtime = obj.value(QStringLiteral("runtime")).toString();
    const QString sid = obj.value(QStringLiteral("sessionId")).toString();
    const qint64 pid = obj.value(QStringLiteral("pid")).toInteger();
    const qint64 port = obj.value(QStringLiteral("port")).toInteger();

    if (proto != QLatin1String("1") || runtime != QLatin1String("nwjs-plugin") || port <= 0 || port > 65535) {
        return;
    }
    if (!m_pluginExpectedSessionId.isEmpty() && sid != m_pluginExpectedSessionId) {
        return;
    }

    m_pluginPort = static_cast<quint16>(port);
    if (!sid.isEmpty()) m_pluginSessionId = sid;
    if (pid > 0 && m_pid <= 0) m_pid = pid;

    m_pollInFlight = true;
    m_pollTimer->stop();
    const quint64 gen = m_generation;

    sendPluginHttpRequest(
        QStringLiteral("GET"),
        QStringLiteral("/capabilities"),
        QJsonObject{},
        [this, gen](const QJsonObject &resp) {
            if (gen != m_generation || !m_attaching) return;
            m_pollInFlight = false;
            if (resp.value(QStringLiteral("ok")).toBool()) {
                m_capabilities = resp.value(QStringLiteral("result")).toObject();
                finishAttach(true, QString());
                return;
            }
            const int status = resp.value(QStringLiteral("httpStatus")).toInt();
            if (status == 403) {
                finishAttach(false, QStringLiteral("NW.js plugin bridge unauthorized (HTTP 403)"));
                return;
            }
            // Retry until attach deadline if server is still warming up
            m_pluginPort = 0;
            m_pollTimer->start();
        },
        5000);
}

void WebCdpBridge::sendPluginHttpRequest(const QString &method,
                                         const QString &path,
                                         const QJsonObject &body,
                                         std::function<void(const QJsonObject &)> cb,
                                         int timeoutMs)
{
    if (m_pluginPort == 0) {
        if (cb) {
            cb(QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("state"), QStringLiteral("error")},
                           {QStringLiteral("error"), QStringLiteral("not-connected")}});
        }
        return;
    }

    const QString normPath = path.startsWith(QLatin1Char('/')) ? path : (QLatin1Char('/') + path);
    QNetworkRequest req(QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(m_pluginPort).arg(normPath)));
    req.setTransferTimeout(qMax(500, timeoutMs));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json; charset=utf-8"));
    req.setRawHeader("X-UnityTools-Token", m_pluginToken.toUtf8());
    if (!m_pluginSessionId.isEmpty()) {
        req.setRawHeader("X-UnityTools-Session", m_pluginSessionId.toUtf8());
    }

    const QByteArray upperMethod = method.trimmed().toUpper().toUtf8();
    QNetworkReply *reply = nullptr;
    if (upperMethod == "GET") {
        reply = m_nam.get(req);
    } else {
        const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
        reply = m_nam.sendCustomRequest(req, upperMethod.isEmpty() ? QByteArrayLiteral("POST") : upperMethod, payload);
    }

    m_inflightReplies.insert(reply);
    if (cb) {
        m_pendingPluginHttp.insert(reply, std::move(cb));
    }
    const quint64 gen = m_generation;
    connect(reply, &QNetworkReply::finished, this, [this, reply, gen]() {
        m_inflightReplies.remove(reply);
        std::function<void(const QJsonObject &)> callback;
        auto it = m_pendingPluginHttp.find(reply);
        if (it != m_pendingPluginHttp.end()) {
            callback = std::move(it.value());
            m_pendingPluginHttp.erase(it);
        }

        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = reply->isOpen() ? reply->readAll() : QByteArray();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();

        if (gen != m_generation) {
            if (callback) {
                callback(QJsonObject{{QStringLiteral("ok"), false},
                                     {QStringLiteral("state"), QStringLiteral("error")},
                                     {QStringLiteral("error"), QStringLiteral("session-changed")},
                                     {QStringLiteral("httpStatus"), httpStatus}});
            }
            return;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(raw);
        QJsonObject out;
        if (doc.isObject()) {
            out = doc.object();
            if (httpStatus > 0 && !out.contains(QStringLiteral("httpStatus"))) {
                out.insert(QStringLiteral("httpStatus"), httpStatus);
            }
            if (httpStatus >= 400 && !out.contains(QStringLiteral("ok"))) {
                out.insert(QStringLiteral("ok"), false);
            }
        } else if (netErr != QNetworkReply::NoError) {
            out = QJsonObject{{QStringLiteral("ok"), false},
                              {QStringLiteral("state"), QStringLiteral("error")},
                              {QStringLiteral("error"), errStr},
                              {QStringLiteral("httpStatus"), httpStatus}};
        } else {
            out = QJsonObject{{QStringLiteral("ok"), false},
                              {QStringLiteral("state"), QStringLiteral("error")},
                              {QStringLiteral("error"), QStringLiteral("invalid-json-response")},
                              {QStringLiteral("httpStatus"), httpStatus}};
        }

        if (callback) callback(out);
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
    req.setTransferTimeout(50000);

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
    if (m_transportMode == TransportMode::NwjsPluginHttp) {
        if (m_pluginPort == 0 || (!m_connected && !m_attaching)) {
            if (cb) {
                cb(QJsonObject{{QStringLiteral("ok"), false},
                               {QStringLiteral("state"), QStringLiteral("error")},
                               {QStringLiteral("error"), QStringLiteral("not-connected")}});
            }
            return;
        }
        sendPluginHttpRequest(
            QStringLiteral("POST"),
            QStringLiteral("/rpc"),
            QJsonObject{{QStringLiteral("action"), action}, {QStringLiteral("args"), args}},
            std::move(cb),
            timeoutMs);
        return;
    }

    if (!m_ws || !m_ws->isConnected() || (!m_connected && !m_attaching)) {
        if (cb) cb(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("not-connected")}});
        return;
    }

    if (action == QLatin1String("object.inspect")) {
        requestCdpObjectInspect(args, std::move(cb), timeoutMs);
        return;
    }

    requestInPageRpc(action, args, std::move(cb), timeoutMs);
}

void WebCdpBridge::requestInPageRpc(const QString &action,
                                    const QJsonObject &args,
                                    std::function<void(const QJsonObject &)> cb,
                                    int timeoutMs)
{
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

namespace {
bool parseCdpInspectCursor(const QString &cursor, const QString &expectedPath, int expectedLen, int *startIndexOut)
{
    if (cursor.isEmpty()) {
        *startIndexOut = 0;
        return true;
    }
    if (!cursor.startsWith(QLatin1String("v1:"))) return false;
    const QString body = cursor.mid(3);
    const int lastSep = body.lastIndexOf(QLatin1Char(':'));
    if (lastSep <= 0 || lastSep >= body.size() - 1) return false;
    const int prevSep = body.lastIndexOf(QLatin1Char(':'), lastSep - 1);
    if (prevSep < 0) return false;
    const QString curPath = body.left(prevSep);
    bool okLen = false, okIdx = false;
    const int curLen = body.mid(prevSep + 1, lastSep - prevSep - 1).toInt(&okLen);
    const int curIdx = body.mid(lastSep + 1).toInt(&okIdx);
    if (!okLen || !okIdx || curPath != expectedPath || curLen != expectedLen || curIdx < 0) return false;
    *startIndexOut = curIdx;
    return true;
}

QString formatJsMemberPath(const QString &basePath, const QString &key, bool isArray)
{
    if (isArray) {
        bool okIdx = false;
        const int idx = key.toInt(&okIdx);
        if (okIdx) return basePath.isEmpty() ? QStringLiteral("[%1]").arg(idx) : QStringLiteral("%1[%2]").arg(basePath).arg(idx);
    }
    static const QRegularExpression kIdent(QStringLiteral("^[A-Za-z_$][A-Za-z0-9_$]*$"));
    if (kIdent.match(key).hasMatch()) {
        return basePath.isEmpty() ? key : (basePath + QLatin1Char('.') + key);
    }
    QString esc = key;
    esc.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    esc.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return basePath.isEmpty() ? QStringLiteral("[\"%1\"]").arg(esc) : QStringLiteral("%1[\"%2\"]").arg(basePath, esc);
}

bool isSkippedCdpGlobal(const QString &name)
{
    if (name.startsWith(QLatin1String("__agt"))) return true;
    static const QSet<QString> kSkip = {
        QStringLiteral("window"), QStringLiteral("self"), QStringLiteral("document"), QStringLiteral("location"),
        QStringLiteral("navigator"), QStringLiteral("history"), QStringLiteral("screen"), QStringLiteral("frames"),
        QStringLiteral("parent"), QStringLiteral("top"), QStringLiteral("opener"), QStringLiteral("console"),
        QStringLiteral("performance"), QStringLiteral("crypto"), QStringLiteral("localStorage"),
        QStringLiteral("sessionStorage"), QStringLiteral("indexedDB"), QStringLiteral("caches"),
        QStringLiteral("chrome"), QStringLiteral("nw"), QStringLiteral("globalThis")
    };
    return kSkip.contains(name);
}

QJsonValue summarizeCdpRemoteValue(const QJsonObject &valObj, QString *typeOut)
{
    const QString cdpType = valObj.value(QStringLiteral("type")).toString();
    const QString subtype = valObj.value(QStringLiteral("subtype")).toString();
    if (subtype == QLatin1String("null")) {
        *typeOut = QStringLiteral("null");
        return QJsonValue::Null;
    }
    if (cdpType == QLatin1String("number") || cdpType == QLatin1String("boolean") || cdpType == QLatin1String("string")) {
        *typeOut = cdpType;
        if (valObj.contains(QStringLiteral("value"))) {
            const QJsonValue v = valObj.value(QStringLiteral("value"));
            if (v.isString()) {
                const QString s = v.toString();
                return s.size() > 200 ? (s.left(200) + QStringLiteral("...")) : s;
            }
            return v;
        }
        return valObj.value(QStringLiteral("unserializableValue")).toString(valObj.value(QStringLiteral("description")).toString());
    }
    if (cdpType == QLatin1String("undefined")) {
        *typeOut = QStringLiteral("undefined");
        return QStringLiteral("[undefined]");
    }
    *typeOut = cdpType.isEmpty() ? QStringLiteral("object") : cdpType;
    const QString desc = valObj.value(QStringLiteral("description")).toString();
    if (!desc.isEmpty()) return QStringLiteral("[%1]").arg(desc);
    const QString cls = valObj.value(QStringLiteral("className")).toString(QStringLiteral("Object"));
    return QStringLiteral("[%1]").arg(cls);
}
} // namespace

void WebCdpBridge::requestCdpObjectInspect(const QJsonObject &args,
                                           std::function<void(const QJsonObject &)> cb,
                                           int timeoutMs)
{
    const QString path = args.value(QStringLiteral("path")).toString();
    int pageSize = args.value(QStringLiteral("pageSize")).toInt(32);
    if (pageSize < 1) pageSize = 1;
    if (pageSize > 256) pageSize = 256;
    const QString cursor = args.value(QStringLiteral("cursor")).toString().trimmed();

    const QString pathLit = jsStringLiteral(path);
    const QString expr = QStringLiteral("(typeof window.__agtResolveObject==='function'?window.__agtResolveObject(%1):undefined)").arg(pathLit);
    QPointer<WebCdpBridge> guard(this);

    sendCdpCommand(QStringLiteral("Runtime.evaluate"),
                   QJsonObject{
                       {QStringLiteral("expression"), expr},
                       {QStringLiteral("returnByValue"), false},
                       {QStringLiteral("silent"), true}
                   },
                   [guard, args, path, pageSize, cursor, timeoutMs, cb = std::move(cb)](const QJsonObject &evalResp) mutable {
                       if (!guard || !cb) return;
                       if (evalResp.contains(QStringLiteral("error"))) {
                           guard->requestInPageRpc(QStringLiteral("object.inspect"), args, std::move(cb), timeoutMs);
                           return;
                       }
                       const QJsonObject resObj = evalResp.value(QStringLiteral("result")).toObject();
                       if (resObj.contains(QStringLiteral("exceptionDetails"))) {
                           guard->requestInPageRpc(QStringLiteral("object.inspect"), args, std::move(cb), timeoutMs);
                           return;
                       }
                       const QJsonObject remote = resObj.value(QStringLiteral("result")).toObject();
                       const QString objectId = remote.value(QStringLiteral("objectId")).toString();
                       const QString subtype = remote.value(QStringLiteral("subtype")).toString();
                       if (objectId.isEmpty() || subtype == QLatin1String("null")) {
                           guard->requestInPageRpc(QStringLiteral("object.inspect"), args, std::move(cb), timeoutMs);
                           return;
                       }
                       const bool isArray = (subtype == QLatin1String("array"));

                       guard->sendCdpCommand(
                           QStringLiteral("Runtime.getProperties"),
                           QJsonObject{
                               {QStringLiteral("objectId"), objectId},
                               {QStringLiteral("ownProperties"), true},
                               {QStringLiteral("accessorPropertiesOnly"), false},
                               {QStringLiteral("generatePreview"), false}
                           },
                           [guard, objectId, args, path, pageSize, cursor, isArray, timeoutMs, cb = std::move(cb)](const QJsonObject &propResp) mutable {
                               if (guard && guard->m_ws && guard->m_ws->isConnected()) {
                                   guard->sendCdpCommand(QStringLiteral("Runtime.releaseObject"),
                                                         QJsonObject{{QStringLiteral("objectId"), objectId}},
                                                         {},
                                                         3000);
                               }
                               if (!guard || !cb) return;
                               if (propResp.contains(QStringLiteral("error"))) {
                                   guard->requestInPageRpc(QStringLiteral("object.inspect"), args, std::move(cb), timeoutMs);
                                   return;
                               }
                               const QJsonArray rawProps = propResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("result")).toArray();
                               QList<QJsonObject> filtered;
                               filtered.reserve(rawProps.size());
                               for (const QJsonValue &pv : rawProps) {
                                   const QJsonObject desc = pv.toObject();
                                   // Strictly skip accessor properties (get/set without data value) — never invokes getters!
                                   if (!desc.contains(QStringLiteral("value"))) continue;
                                   if (!desc.value(QStringLiteral("enumerable")).toBool(true)) continue;
                                   const QString name = desc.value(QStringLiteral("name")).toString();
                                   if (name.isEmpty()) continue;
                                   if (path.isEmpty() && isSkippedCdpGlobal(name)) continue;
                                   const QJsonObject valObj = desc.value(QStringLiteral("value")).toObject();
                                   if (valObj.value(QStringLiteral("type")).toString() == QLatin1String("function")) continue;
                                   filtered.append(desc);
                               }

                               const int totalKnown = filtered.size();
                               int startIdx = 0;
                               if (!parseCdpInspectCursor(cursor, path, totalKnown, &startIdx)) {
                                   cb(QJsonObject{
                                       {QStringLiteral("protocolVersion"), QStringLiteral("2")},
                                       {QStringLiteral("ok"), false},
                                       {QStringLiteral("state"), QStringLiteral("error")},
                                       {QStringLiteral("error"), QStringLiteral("cursor-stale")}
                                   });
                                   return;
                               }

                               QJsonArray items;
                               const int endIdx = qMin(totalKnown, startIdx + pageSize);
                               for (int i = startIdx; i < endIdx; ++i) {
                                   const QJsonObject &desc = filtered[i];
                                   const QString name = desc.value(QStringLiteral("name")).toString();
                                   QString itemType;
                                   const QJsonValue itemVal = summarizeCdpRemoteValue(desc.value(QStringLiteral("value")).toObject(), &itemType);
                                   items.append(QJsonObject{
                                       {QStringLiteral("name"), name},
                                       {QStringLiteral("path"), formatJsMemberPath(path, name, isArray)},
                                       {QStringLiteral("type"), itemType},
                                       {QStringLiteral("value"), itemVal}
                                   });
                               }
                               const bool hasNextPage = endIdx < totalKnown;
                               const QString endCursor = hasNextPage
                                                             ? QStringLiteral("v1:%1:%2:%3").arg(path).arg(totalKnown).arg(endIdx)
                                                             : QString();
                               const QJsonObject result{
                                   {QStringLiteral("path"), path},
                                   {QStringLiteral("type"), isArray ? QStringLiteral("array") : QStringLiteral("object")},
                                   {QStringLiteral("items"), items},
                                   {QStringLiteral("pageInfo"), QJsonObject{
                                       {QStringLiteral("hasNextPage"), hasNextPage},
                                       {QStringLiteral("endCursor"), endCursor},
                                       {QStringLiteral("totalKnown"), totalKnown}
                                   }}
                               };
                               cb(QJsonObject{
                                   {QStringLiteral("protocolVersion"), QStringLiteral("2")},
                                   {QStringLiteral("ok"), true},
                                   {QStringLiteral("state"), QStringLiteral("executed")},
                                   {QStringLiteral("result"), result}
                               });
                           },
                           timeoutMs);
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
