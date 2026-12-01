// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "RenPyBridge.h"
#include "Deployment.h"
#include "renpy_bridge_rpy.h"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <memory>
#include <utility>

namespace {

bool removeFileIfExists(const QString &path)
{
    if (!QFileInfo::exists(path)) return true;
    if (QFile::remove(path)) return true;
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser | QFileDevice::WriteUser);
    return QFile::remove(path) || !QFileInfo::exists(path);
}

QString normalizeGameDir(const QString &gameDir)
{
    if (gameDir.isEmpty()) return QString();
    return QDir::cleanPath(QFileInfo(gameDir).absoluteFilePath());
}

QStringList readPendingCleanupList(const QString &registryPath)
{
    QFile file(registryPath);
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("gameDirs")).toArray();
    }
    QStringList out;
    for (const QJsonValue &v : arr) {
        const QString dir = v.toString();
        if (!dir.isEmpty()) out.append(dir);
    }
    return out;
}

bool writePendingCleanupList(const QString &registryPath, const QStringList &dirs)
{
    if (dirs.isEmpty()) {
        return removeFileIfExists(registryPath);
    }
    const QFileInfo fi(registryPath);
    QDir().mkpath(fi.absolutePath());
    QJsonArray arr;
    for (const QString &d : dirs) arr.append(d);
    QSaveFile file(registryPath);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QByteArray payload = QJsonDocument(QJsonObject{{QStringLiteral("gameDirs"), arr}})
                                   .toJson(QJsonDocument::Compact);
    return file.write(payload) == payload.size() && file.commit();
}

QJsonObject makeErrorResponse(const QString &error, int httpStatus = 0)
{
    QJsonObject obj{
        {QStringLiteral("ok"), false},
        {QStringLiteral("state"), QStringLiteral("error")},
        {QStringLiteral("error"), error},
    };
    if (httpStatus > 0) {
        obj.insert(QStringLiteral("httpStatus"), httpStatus);
    }
    return obj;
}

} // namespace

RenPyBridge::RenPyBridge(QObject *parent)
    : QObject(parent)
{
    m_nam.setProxy(QNetworkProxy::NoProxy);

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(200);
    connect(m_pollTimer, &QTimer::timeout, this, &RenPyBridge::pollHandshakeOnce);

    m_pollDeadlineTimer = new QTimer(this);
    m_pollDeadlineTimer->setSingleShot(true);
    connect(m_pollDeadlineTimer, &QTimer::timeout, this, [this]() {
        if (!m_connected) {
            stopHandshakePolling();
            emit logMessage(QStringLiteral("⚠ Ren'Py bridge handshake timed out"));
        }
    });
}

RenPyBridge::~RenPyBridge()
{
    disconnectBridge();
}

QString RenPyBridge::bridgeScriptPath(const QString &gameDir)
{
    return QDir(gameDir).filePath(QStringLiteral("game/_anongametools_bridge.rpy"));
}

QString RenPyBridge::compiledScriptPath(const QString &gameDir)
{
    return QDir(gameDir).filePath(QStringLiteral("game/_anongametools_bridge.rpyc"));
}

QString RenPyBridge::loadBridgeScript()
{
    return QString::fromUtf8(reinterpret_cast<const char *>(kRenPyBridgeRpyBytes),
                             static_cast<qsizetype>(kRenPyBridgeRpySize));
}

bool RenPyBridge::deployBridgeScript(const QString &gameDir, QString *errorOut)
{
    if (gameDir.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty Ren'Py game directory");
        return false;
    }
    const QDir gameSubDir(QDir(gameDir).filePath(QStringLiteral("game")));
    if (!gameSubDir.exists()) {
        if (errorOut) *errorOut = QStringLiteral("Ren'Py game/ directory not found in %1").arg(gameDir);
        return false;
    }

    // Remove stale compiled .rpyc and any pre-existing (possibly read-only) .rpy so QSaveFile::commit() succeeds cleanly.
    const QString scriptPath = bridgeScriptPath(gameDir);
    removeFileIfExists(scriptPath);
    removeFileIfExists(compiledScriptPath(gameDir));

    QSaveFile file(scriptPath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open %1 for writing: %2").arg(scriptPath, file.errorString());
        return false;
    }
    const QByteArray bytes = loadBridgeScript().toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to write %1: %2").arg(scriptPath, file.errorString());
        return false;
    }
    return true;
}

bool RenPyBridge::cleanupBridgeScript(const QString &gameDir)
{
    if (gameDir.isEmpty()) return true;
    const bool okRpy = removeFileIfExists(bridgeScriptPath(gameDir));
    const bool okRpyc = removeFileIfExists(compiledScriptPath(gameDir));
    return okRpy && okRpyc;
}

QString RenPyBridge::pendingCleanupRegistryPath()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return QDir(base).filePath(QStringLiteral("runtime/renpy_pending_cleanup.json"));
}

bool RenPyBridge::recordPendingCleanup(const QString &gameDir)
{
    const QString norm = normalizeGameDir(gameDir);
    if (norm.isEmpty()) return false;
    const QString registryPath = pendingCleanupRegistryPath();
    QStringList dirs = readPendingCleanupList(registryPath);
    for (const QString &existing : dirs) {
        if (existing.compare(norm, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    dirs.append(norm);
    return writePendingCleanupList(registryPath, dirs);
}

bool RenPyBridge::clearPendingCleanup(const QString &gameDir)
{
    const QString norm = normalizeGameDir(gameDir);
    if (norm.isEmpty()) return true;
    const QString registryPath = pendingCleanupRegistryPath();
    if (!QFileInfo::exists(registryPath)) return true;
    const QStringList dirs = readPendingCleanupList(registryPath);
    QStringList remaining;
    for (const QString &existing : dirs) {
        if (existing.compare(norm, Qt::CaseInsensitive) != 0) {
            remaining.append(existing);
        }
    }
    return writePendingCleanupList(registryPath, remaining);
}

int RenPyBridge::sweepPendingCleanups()
{
    const QString registryPath = pendingCleanupRegistryPath();
    if (!QFileInfo::exists(registryPath)) return 0;
    const QStringList dirs = readPendingCleanupList(registryPath);
    QStringList remaining;
    int cleanedCount = 0;
    for (const QString &dir : dirs) {
        if (cleanupBridgeScript(dir)) {
            deployment::finishRestorePoint(dir, QStringLiteral("Ren'Py 桥接"), QStringLiteral("Ren'Py bridge"));
            ++cleanedCount;
        } else {
            remaining.append(dir);
        }
    }
    writePendingCleanupList(registryPath, remaining);
    return cleanedCount;
}

void RenPyBridge::stopHandshakePolling()
{
    if (m_pollTimer) m_pollTimer->stop();
    if (m_pollDeadlineTimer) m_pollDeadlineTimer->stop();
    m_pollHandshakePath.clear();
    m_pollExpectedSessionId.clear();
    m_pollToken.clear();
}

void RenPyBridge::startHandshakePolling(const QString &handshakePath,
                                        const QString &expectedSessionId,
                                        const QString &token,
                                        int timeoutMs)
{
    disconnectBridge();
    m_pollHandshakePath = handshakePath;
    m_pollExpectedSessionId = expectedSessionId;
    m_pollToken = token;

    m_pollTimer->start();
    m_pollDeadlineTimer->start(qMax(1000, timeoutMs));
    QTimer::singleShot(0, this, &RenPyBridge::pollHandshakeOnce);
}

void RenPyBridge::pollHandshakeOnce()
{
    if (m_connected || m_pollHandshakePath.isEmpty()) {
        stopHandshakePolling();
        return;
    }
    const QString path = m_pollHandshakePath;
    const QString expectedSid = m_pollExpectedSessionId;
    const QString tok = m_pollToken;
    if (!connectFromHandshake(path, expectedSid, tok)) {
        return;
    }

    stopHandshakePolling();
    const quint64 gen = m_generation;
    QPointer<RenPyBridge> self(this);
    request(QStringLiteral("GET"), QStringLiteral("/capabilities"), QJsonObject{},
            [self, gen](const QJsonObject &resp) {
                if (!self || gen != self->m_generation || !self->m_connected) return;
                if (resp.value(QStringLiteral("ok")).toBool()) {
                    self->m_capabilities = resp.value(QStringLiteral("result")).toObject();
                    self->m_connectedEmitted = true;
                    emit self->connected(self->m_capabilities);
                } else {
                    emit self->logMessage(QStringLiteral("⚠ Ren'Py bridge capabilities probe failed: %1")
                                              .arg(resp.value(QStringLiteral("error")).toString()));
                    if (self) self->disconnectBridge();
                }
            },
            5000);
}

bool RenPyBridge::connectFromHandshake(const QString &handshakePath,
                                       const QString &expectedSessionId,
                                       const QString &token)
{
    if (handshakePath.isEmpty() || token.isEmpty()) return false;
    QFile file(handshakePath);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) return false;

    const QJsonObject obj = doc.object();
    const QString proto = obj.value(QStringLiteral("protocolVersion")).toString();
    const QString sid = obj.value(QStringLiteral("sessionId")).toString();
    const QString runtime = obj.value(QStringLiteral("runtime")).toString();
    const qint64 pid = obj.value(QStringLiteral("pid")).toInteger();
    const qint64 port = obj.value(QStringLiteral("port")).toInteger();

    if (proto != QLatin1String("1") || runtime != QLatin1String("renpy") || pid <= 0 || port <= 0 || port > 65535) {
        return false;
    }
    if (!expectedSessionId.isEmpty() && sid != expectedSessionId) {
        return false;
    }

    m_sessionId = sid;
    m_token = token;
    m_pid = pid;
    m_port = static_cast<quint16>(port);
    m_connected = true;
    m_connectedEmitted = false;
    m_capabilities = QJsonObject{};
    return true;
}

void RenPyBridge::disconnectBridge()
{
    QPointer<RenPyBridge> self(this);
    ++m_generation;
    stopHandshakePolling();

    const bool shouldEmitDisconnected = m_connectedEmitted;
    m_connected = false;
    m_connectedEmitted = false;
    m_port = 0;
    m_pid = 0;
    m_sessionId.clear();
    m_token.clear();
    m_capabilities = QJsonObject{};

    auto pending = std::exchange(m_pendingReplies, {});
    for (auto it = pending.begin(); it != pending.end(); ++it) {
        QNetworkReply *reply = it.key();
        if (reply) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }
    for (auto it = pending.begin(); it != pending.end(); ++it) {
        auto cb = std::move(it.value());
        if (cb) {
            cb(makeErrorResponse(QStringLiteral("disconnected")));
        }
    }

    if (shouldEmitDisconnected && self) {
        emit disconnected();
    }
}

void RenPyBridge::request(const QString &method,
                          const QString &path,
                          const QJsonObject &body,
                          std::function<void(const QJsonObject &)> cb,
                          int timeoutMs)
{
    if (!m_connected || m_port == 0) {
        if (cb) cb(makeErrorResponse(QStringLiteral("not-connected")));
        return;
    }

    const QString normPath = path.startsWith(QLatin1Char('/')) ? path : (QLatin1Char('/') + path);
    const QUrl url(QStringLiteral("http://127.0.0.1:%1%2").arg(m_port).arg(normPath));
    QNetworkRequest req(url);
    req.setTransferTimeout(qMax(500, timeoutMs));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json; charset=utf-8"));
    req.setRawHeader("X-UnityTools-Token", m_token.toUtf8());
    if (!m_sessionId.isEmpty()) {
        req.setRawHeader("X-UnityTools-Session", m_sessionId.toUtf8());
    }

    const QByteArray upperMethod = method.trimmed().toUpper().toUtf8();
    QNetworkReply *reply = nullptr;
    if (upperMethod == "GET") {
        reply = m_nam.get(req);
    } else {
        const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
        reply = m_nam.sendCustomRequest(req, upperMethod.isEmpty() ? QByteArrayLiteral("POST") : upperMethod, payload);
    }

    m_pendingReplies.insert(reply, std::move(cb));
    const quint64 gen = m_generation;
    const QJsonObject reqBody = (normPath == QLatin1String("/config/update")) ? body : QJsonObject{};
    connect(reply, &QNetworkReply::finished, this, [this, reply, normPath, reqBody, gen]() {
        auto it = m_pendingReplies.find(reply);
        if (it == m_pendingReplies.end()) {
            reply->deleteLater();
            return;
        }
        auto callback = std::move(it.value());
        m_pendingReplies.erase(it);

        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = reply->isOpen() ? reply->readAll() : QByteArray();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();

        if (gen != m_generation) {
            if (callback) callback(makeErrorResponse(QStringLiteral("session-changed"), httpStatus));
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
            out = makeErrorResponse(errStr, httpStatus);
        } else {
            out = makeErrorResponse(QStringLiteral("invalid-json-response"), httpStatus);
        }

        if (out.value(QStringLiteral("ok")).toBool()) {
            if (normPath == QLatin1String("/capabilities")) {
                m_capabilities = out.value(QStringLiteral("result")).toObject();
            } else if (normPath == QLatin1String("/config/update")) {
                const QJsonObject res = out.value(QStringLiteral("result")).toObject();
                const auto mergeFlag = [&](const QString &key) {
                    if (res.contains(key)) {
                        m_capabilities.insert(key, res.value(key));
                    } else if (reqBody.contains(key)) {
                        m_capabilities.insert(key, reqBody.value(key));
                    }
                };
                mergeFlag(QStringLiteral("translationEnabled"));
                mergeFlag(QStringLiteral("demosaicEnabled"));
            }
        }
        if (callback) callback(out);
    });
}

QJsonObject RenPyBridge::requestSync(const QString &method,
                                     const QString &path,
                                     const QJsonObject &body,
                                     int timeoutMs)
{
    if (!m_connected || m_port == 0) {
        return makeErrorResponse(QStringLiteral("not-connected"));
    }

    struct SyncState {
        QJsonObject result = makeErrorResponse(QStringLiteral("timeout"));
        bool done = false;
        bool timedOut = false;
        QPointer<QEventLoop> loop;
    };
    auto state = std::make_shared<SyncState>();

    QEventLoop loop;
    state->loop = &loop;
    QTimer guard;
    guard.setSingleShot(true);
    connect(&guard, &QTimer::timeout, &loop, [state]() {
        state->timedOut = true;
        if (state->loop && state->loop->isRunning()) {
            state->loop->quit();
        }
    });

    QPointer<RenPyBridge> self(this);
    request(method, path, body, [state](const QJsonObject &resp) {
        if (state->timedOut) return;
        state->result = resp;
        state->done = true;
        if (state->loop && state->loop->isRunning()) {
            state->loop->quit();
        }
    }, timeoutMs);

    if (!state->done && !state->timedOut && self) {
        guard.start(qMax(1000, timeoutMs + 500));
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    }
    guard.stop();
    state->loop.clear();
    return state->result;
}

void RenPyBridge::setSpeed(double scale,
                           std::function<void(const QJsonObject &)> cb,
                           int timeoutMs)
{
    request(QStringLiteral("POST"),
            QStringLiteral("/speed/set"),
            QJsonObject{{QStringLiteral("scale"), scale}},
            std::move(cb),
            timeoutMs);
}

QJsonObject RenPyBridge::setSpeedSync(double scale, int timeoutMs)
{
    return requestSync(QStringLiteral("POST"),
                       QStringLiteral("/speed/set"),
                       QJsonObject{{QStringLiteral("scale"), scale}},
                       timeoutMs);
}
