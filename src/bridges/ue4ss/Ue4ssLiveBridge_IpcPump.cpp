// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Host-side file-queue IPC proxy for UE4SS cooperative live translation.

#include "detail/Ue4ssLiveBridgeInternal.h"
#include "foundation/SafeFs.h"
#include "net/HttpTransport.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <atomic>
#include <memory>

namespace ue4ss_detail {

QString normalizeDirKey(const QString &path)
{
    if (path.isEmpty()) return {};
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toLower();
}

bool removeFileIfExists(const QString &path)
{
    return agt::fs::removeFileIfExists(path);
}

bool writeBytesAtomic(const QString &path, const QByteArray &bytes, QString *errorOut)
{
    return agt::fs::writeAtomic(path, bytes, errorOut);
}

namespace {

class Ue4ssIpcPump : public QObject {
    Q_OBJECT
public:
    Ue4ssIpcPump(const QString &ipcDir,
                 quint16 serverPort,
                 const QString &sessionId,
                 const QString &translationToken)
        : QObject(nullptr),
          m_ipcDir(QDir::cleanPath(ipcDir)),
          m_serverPort(serverPort),
          m_sessionId(sessionId),
          m_token(translationToken)
    {
    }

    ~Ue4ssIpcPump() override
    {
        if (QThread::currentThread() == thread()) {
            stop();
        }
    }

    void requestStop()
    {
        m_stopped.store(true, std::memory_order_release);
    }

public slots:
    void start()
    {
        if (m_stopped.load(std::memory_order_acquire)) return;
        if (!m_nam) {
            m_nam = std::make_unique<agt::net::AsyncHttpClient>();
            m_nam->setNoProxy();
        }
        if (!m_timer) {
            m_timer = std::make_unique<QTimer>();
            m_timer->setInterval(kIpcPollIntervalMs);
            connect(m_timer.get(), &QTimer::timeout, this, &Ue4ssIpcPump::pollOnce);
            m_timer->start();
        }
    }

    void stop()
    {
        m_stopped.store(true, std::memory_order_release);
        if (m_timer) {
            m_timer->stop();
            m_timer.reset();
        }
        const auto replies = m_activeReplies;
        m_activeReplies.clear();
        for (const QPointer<QNetworkReply> &r : replies) {
            if (r) {
                r->disconnect(this);
                r->abort();
                delete r.data();
            }
        }
        m_nam.reset();
        m_inFlightFiles.clear();
    }

signals:
    void batchStatus(const QString &seq, bool ok, const QString &error);

private:
    static constexpr qint64 kMaxIpcRequestBytes = 4 * 1024 * 1024;

    void pollOnce()
    {
        if (m_stopped.load(std::memory_order_acquire) || m_ipcDir.isEmpty() || m_serverPort == 0) return;
        const QDir dir(m_ipcDir);
        if (!dir.exists()) return;

        static const QRegularExpression kReqRe(QStringLiteral("^req_(\\d+)\\.json$"));
        const QStringList files = dir.entryList({QStringLiteral("req_*.json")}, QDir::Files, QDir::Name);
        for (const QString &fname : files) {
            if (m_stopped.load(std::memory_order_acquire)) return;
            if (m_inFlightFiles.contains(fname)) continue;
            const QRegularExpressionMatch m = kReqRe.match(fname);
            if (!m.hasMatch()) continue;

            const QString seqStr = m.captured(1);
            const QString reqPath = dir.filePath(fname);
            const QFileInfo fi(reqPath);
            if (fi.size() > kMaxIpcRequestBytes) {
                removeFileIfExists(reqPath);
                continue;
            }
            QFile f(reqPath);
            if (!f.open(QIODevice::ReadOnly)) continue;
            if (f.size() > kMaxIpcRequestBytes) {
                f.close();
                removeFileIfExists(reqPath);
                continue;
            }
            const QByteArray raw = f.read(kMaxIpcRequestBytes + 1);
            f.close();
            if (raw.size() > kMaxIpcRequestBytes) {
                removeFileIfExists(reqPath);
                continue;
            }

            const QJsonDocument doc = QJsonDocument::fromJson(raw);
            if (!doc.isObject()) {
                removeFileIfExists(reqPath);
                continue;
            }
            const QJsonObject obj = doc.object();
            const QJsonArray texts = obj.value(QStringLiteral("texts")).toArray();
            if (texts.isEmpty()) {
                writeResponseAtomic(seqStr, QJsonArray(), true);
                removeFileIfExists(reqPath);
                continue;
            }

            m_inFlightFiles.insert(fname);
            dispatchBatch(fname, reqPath, seqStr, texts);
        }
    }

    void writeResponseAtomic(const QString &seqStr, const QJsonArray &translations, bool isError)
    {
        if (m_stopped.load(std::memory_order_acquire) || !QDir(m_ipcDir).exists()) return;
        QJsonObject resp{
            {QStringLiteral("seq"), seqStr.toLongLong()},
            {QStringLiteral("translations"), translations}
        };
        if (isError) resp.insert(QStringLiteral("error"), true);
        const QByteArray payload = QJsonDocument(resp).toJson(QJsonDocument::Compact);

        const QString finalPath = QDir(m_ipcDir).filePath(QStringLiteral("res_%1.json").arg(seqStr));
        writeBytesAtomic(finalPath, payload, nullptr);
    }

    void dispatchBatch(const QString &fname,
                       const QString &reqPath,
                       const QString &seqStr,
                       const QJsonArray &texts)
    {
        if (m_stopped.load(std::memory_order_acquire) || !m_nam) return;

        QNetworkRequest req(QUrl(QStringLiteral("http://127.0.0.1:%1/batch").arg(m_serverPort)));
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json; charset=utf-8"));
        if (!m_sessionId.isEmpty()) {
            req.setRawHeader("X-UnityTools-Translation-Session", m_sessionId.toUtf8());
        }
        if (!m_token.isEmpty()) {
            req.setRawHeader("X-UnityTools-Translation-Token", m_token.toUtf8());
        }
        req.setTransferTimeout(50000);

        const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("texts"), texts}}).toJson(QJsonDocument::Compact);
        QNetworkReply *reply = m_nam->post(req, body);
        m_activeReplies.append(reply);

        connect(reply, &QNetworkReply::finished, this, [this, reply, fname, reqPath, seqStr]() {
            m_activeReplies.removeAll(reply);
            const auto guard = qScopeGuard([reply]() { reply->deleteLater(); });
            if (m_stopped.load(std::memory_order_acquire)) return;

            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray respBytes = reply->readAll();
            bool ok = (reply->error() == QNetworkReply::NoError && status == 200);
            QString errMsg;
            if (!ok) {
                errMsg = reply->errorString();
            }
            QJsonArray translations;
            if (ok) {
                const QJsonDocument doc = QJsonDocument::fromJson(respBytes);
                if (doc.isObject() && doc.object().value(QStringLiteral("translations")).isArray()) {
                    translations = doc.object().value(QStringLiteral("translations")).toArray();
                } else if (doc.isArray()) {
                    translations = doc.array();
                } else {
                    ok = false;
                    errMsg = QStringLiteral("invalid-batch-json");
                }
            }

            writeResponseAtomic(seqStr, translations, !ok);
            removeFileIfExists(reqPath);
            m_inFlightFiles.remove(fname);
            emit batchStatus(seqStr, ok, errMsg);
        });
    }

    QString m_ipcDir;
    quint16 m_serverPort = 0;
    QString m_sessionId;
    QString m_token;
    std::unique_ptr<agt::net::AsyncHttpClient> m_nam;
    std::unique_ptr<QTimer> m_timer;
    QSet<QString> m_inFlightFiles;
    QList<QPointer<QNetworkReply>> m_activeReplies;
    std::atomic<bool> m_stopped{false};
};

struct PumpHandle {
    QThread *thread = nullptr;
    QPointer<Ue4ssIpcPump> pump;
};

struct IpcPumpRegistry {
    QMutex mutex;
    QHash<QString, PumpHandle> pumps;
    bool quitHooked = false;
};

IpcPumpRegistry &ipcPumpRegistry()
{
    static IpcPumpRegistry reg;
    return reg;
}

void shutdownPumpHandle(PumpHandle &handle)
{
    QThread *thread = handle.thread;
    Ue4ssIpcPump *pump = handle.pump.data();
    handle.thread = nullptr;
    handle.pump.clear();

    if (pump) {
        pump->requestStop();
        if (thread && thread->isRunning()) {
            if (QThread::currentThread() == thread) {
                pump->stop();
                delete pump;
                thread->quit();
                return;
            }
            QMetaObject::invokeMethod(pump, [pump]() {
                pump->stop();
                delete pump;
            }, Qt::BlockingQueuedConnection);
        } else {
            pump->stop();
            delete pump;
        }
    }

    if (thread) {
        thread->quit();
        if (QThread::currentThread() != thread) {
            thread->wait();
        }
        delete thread;
    }
}

} // namespace

void stopIpcPumpForDir(const QString &ipcDir)
{
    if (ipcDir.isEmpty()) return;
    const QString key = normalizeDirKey(ipcDir);
    PumpHandle handle;
    {
        QMutexLocker locker(&ipcPumpRegistry().mutex);
        handle = ipcPumpRegistry().pumps.take(key);
    }
    shutdownPumpHandle(handle);
}

void startIpcPumpForSession(const Ue4ssMountSession &session)
{
    if (session.ipcDir.isEmpty() || session.serverPort == 0) return;
    QCoreApplication *app = QCoreApplication::instance();
    if (!app) return;

    stopIpcPumpForDir(session.ipcDir);
    const QString key = normalizeDirKey(session.ipcDir);

    auto *thread = new QThread;
    thread->setObjectName(QStringLiteral("Ue4ssIpcWorker"));
    auto *pump = new Ue4ssIpcPump(session.ipcDir, session.serverPort, session.sessionId, session.translationToken);
    pump->moveToThread(thread);
    QObject::connect(thread, &QThread::started, pump, &Ue4ssIpcPump::start);

    {
        QMutexLocker locker(&ipcPumpRegistry().mutex);
        ipcPumpRegistry().pumps.insert(key, PumpHandle{thread, pump});
        if (!ipcPumpRegistry().quitHooked) {
            ipcPumpRegistry().quitHooked = true;
            QObject::connect(app, &QCoreApplication::aboutToQuit, app, []() {
                QList<PumpHandle> all;
                {
                    QMutexLocker l(&ipcPumpRegistry().mutex);
                    all = ipcPumpRegistry().pumps.values();
                    ipcPumpRegistry().pumps.clear();
                }
                for (PumpHandle &h : all) {
                    shutdownPumpHandle(h);
                }
            });
        }
        thread->start();
    }
}

} // namespace ue4ss_detail

#include "Ue4ssLiveBridge_IpcPump.moc"
