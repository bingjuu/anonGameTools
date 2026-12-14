// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "net/HttpTransport.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QHostAddress>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <chrono>

namespace agt::net {

namespace {

std::atomic<quint64> g_transportProxyEpoch{1};

bool isAborted(const std::atomic<bool> *abortFlag, const std::function<bool()> &extraCancelCheck)
{
    return (abortFlag && abortFlag->load(std::memory_order_acquire))
        || (extraCancelCheck && extraCancelCheck());
}

} // namespace

QNetworkAccessManager &WorkerHttpSlot::ensureManager(quint64 currentProxyEpoch, qint64 idleResetMs)
{
    if (!nam || proxyEpoch != currentProxyEpoch) {
        nam = std::make_unique<QNetworkAccessManager>();
        proxyEpoch = currentProxyEpoch;
        idleTimer.start();
    } else if (idleResetMs > 0 && idleTimer.isValid() && idleTimer.elapsed() > idleResetMs) {
        nam->clearConnectionCache();
    }
    return *nam;
}

void WorkerHttpSlot::markUsed()
{
    if (nam) {
        idleTimer.restart();
    }
}

AsyncHttpClient::AsyncHttpClient() = default;

AsyncHttpClient::~AsyncHttpClient() = default;

QNetworkAccessManager &AsyncHttpClient::ensure()
{
    if (!m_nam) {
        m_nam = std::make_unique<QNetworkAccessManager>();
    }
    return *m_nam;
}

void AsyncHttpClient::setNoProxy()
{
    ensure().setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
}

void AsyncHttpClient::setProxy(const QNetworkProxy &proxy)
{
    QNetworkAccessManager &nam = ensure();
    if (nam.proxy() != proxy) {
        nam.setProxy(proxy);
    }
}

QNetworkProxy AsyncHttpClient::proxy() const
{
    return m_nam ? m_nam->proxy() : QNetworkProxy(QNetworkProxy::DefaultProxy);
}

void AsyncHttpClient::applyResolvedProxy(const QUrl &url, const AppConfig *proxyConfig, bool forceNoProxy)
{
    setProxy(HttpTransport::resolveProxy(url, proxyConfig, forceNoProxy));
}

void AsyncHttpClient::clearConnectionCache()
{
    if (m_nam) {
        m_nam->clearConnectionCache();
    }
}

QNetworkReply *AsyncHttpClient::get(const QNetworkRequest &request)
{
    return ensure().get(request);
}

QNetworkReply *AsyncHttpClient::post(const QNetworkRequest &request, const QByteArray &data)
{
    return ensure().post(request, data);
}

QNetworkReply *AsyncHttpClient::sendCustomRequest(const QNetworkRequest &request,
                                                  const QByteArray &verb,
                                                  const QByteArray &data)
{
    return ensure().sendCustomRequest(request, verb, data);
}

void HttpTransport::notifyProxyChanged()
{
    g_transportProxyEpoch.fetch_add(1, std::memory_order_release);
}

quint64 HttpTransport::proxyEpoch()
{
    return g_transportProxyEpoch.load(std::memory_order_acquire);
}

bool HttpTransport::isLoopbackUrl(const QUrl &url)
{
    if (!url.isValid()) {
        return false;
    }
    QString host = url.host().trimmed();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')) && host.size() > 2) {
        host = host.mid(1, host.size() - 2);
    }
    if (host.isEmpty()) {
        return false;
    }
    if (host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0) {
        return true;
    }
    const QHostAddress addr(host);
    return !addr.isNull() && addr.isLoopback();
}

bool HttpTransport::isLoopbackUrl(const QString &url)
{
    const QString trimmed = url.trimmed();
    if (trimmed.isEmpty()) {
        return false;
    }
    return isLoopbackUrl(QUrl::fromUserInput(trimmed));
}

QNetworkProxy HttpTransport::resolveProxy(const QUrl &url,
                                          const AppConfig *proxyConfig,
                                          bool forceNoProxy)
{
    if (forceNoProxy || isLoopbackUrl(url)) {
        return QNetworkProxy(QNetworkProxy::NoProxy);
    }
    if (!proxyConfig) {
        return QNetworkProxy(QNetworkProxy::DefaultProxy);
    }

    const QString mode = proxyConfig->proxy_mode.trimmed().toLower();
    if (mode == QLatin1String("none")) {
        return QNetworkProxy(QNetworkProxy::NoProxy);
    }
    if (mode == QLatin1String("custom")) {
        const QString addr = proxyConfig->proxy_address.trimmed();
        if (addr.isEmpty()) {
            return QNetworkProxy(QNetworkProxy::NoProxy);
        }
        const QUrl parsed(addr.contains(QStringLiteral("://")) ? addr : (QStringLiteral("http://") + addr));
        if (!parsed.isValid() || parsed.host().isEmpty() || parsed.port() <= 0 || parsed.port() > 65535) {
            return QNetworkProxy(QNetworkProxy::NoProxy);
        }
        const QNetworkProxy::ProxyType ptype =
            (proxyConfig->proxy_type.trimmed().compare(QLatin1String("socks5"), Qt::CaseInsensitive) == 0)
                ? QNetworkProxy::Socks5Proxy
                : QNetworkProxy::HttpProxy;
        return QNetworkProxy(ptype, parsed.host(), static_cast<quint16>(parsed.port()));
    }
    return QNetworkProxy(QNetworkProxy::DefaultProxy);
}

HttpTransport::Response HttpTransport::executeSyncPost(QNetworkAccessManager &nam,
                                                       const RequestSpec &spec,
                                                       const std::atomic<bool> *abortFlag,
                                                       const std::function<bool()> &extraCancelCheck)
{
    Response resp;
    QElapsedTimer total;
    total.start();

    if (isAborted(abortFlag, extraCancelCheck)) {
        resp.cancelled = true;
        resp.qtNetError = int(QNetworkReply::OperationCanceledError);
        resp.elapsedMs = total.elapsed();
        return resp;
    }

    const QNetworkProxy desiredProxy = resolveProxy(spec.url, spec.proxyConfig, spec.forceNoProxy);
    if (nam.proxy() != desiredProxy) {
        nam.setProxy(desiredProxy);
    }

    QNetworkRequest request(spec.url);
    if (spec.useAuthHeader) {
        llm::applyAuth(spec.apiFormat, request, spec.apiKey);
    } else {
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json; charset=utf-8"));
    }
    for (const auto &hdr : spec.extraHeaders) {
        request.setRawHeader(hdr.first, hdr.second);
    }
    const int effectiveTimeoutMs = std::max(100, spec.timeoutMs);
    request.setTransferTimeout(std::chrono::milliseconds(effectiveTimeoutMs));

    // Rule 6 strict destruction order: reply is destroyed before executeSyncPost returns
    // (and strictly before caller's QNetworkAccessManager leaves scope).
    llm::SseAccumulator stream(spec.apiFormat);
    const std::unique_ptr<QNetworkReply> reply(nam.post(request, spec.body));
    if (!reply) {
        resp.qtNetError = int(QNetworkReply::UnknownNetworkError);
        resp.errorString = QStringLiteral("Failed to allocate QNetworkReply");
        resp.elapsedMs = total.elapsed();
        return resp;
    }

    if (spec.streamSse) {
        QObject::connect(reply.get(), &QNetworkReply::metaDataChanged, [&stream, r = reply.get()]() {
            stream.setEventStream(
                r->header(QNetworkRequest::ContentTypeHeader).toString()
                    .contains(QLatin1String("text/event-stream"), Qt::CaseInsensitive));
        });
    }

    QElapsedTimer idle;
    idle.start();
    bool idleTimeout = false;
    bool aborted = false;
    const qint64 idleLimitMs = static_cast<qint64>(effectiveTimeoutMs) + std::max<qint64>(0, spec.idleGraceMs);

    QEventLoop loop;
    QTimer watchdog;
    watchdog.setInterval(20);
    if (spec.streamSse) {
        QObject::connect(reply.get(), &QNetworkReply::readyRead, [&]() {
            stream.feed(reply->readAll());
            idle.restart();
        });
    } else {
        QObject::connect(reply.get(), &QNetworkReply::readyRead, [&idle]() {
            idle.restart();
        });
    }
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&watchdog, &QTimer::timeout, [&]() {
        if (isAborted(abortFlag, extraCancelCheck)) {
            aborted = true;
            reply->abort();
            nam.clearAccessCache();
            nam.clearConnectionCache();
        } else if (idle.elapsed() > idleLimitMs) {
            idleTimeout = true;
            reply->abort();
        }
    });

    watchdog.start();
    if (!reply->isFinished()) {
        const auto *app = QCoreApplication::instance();
        const bool onGuiThread = app && (QThread::currentThread() == app->thread());
        loop.exec(onGuiThread ? QEventLoop::ExcludeUserInputEvents : QEventLoop::AllEvents);
    }
    watchdog.stop();

    resp.elapsedMs = total.elapsed();
    if (aborted || isAborted(abortFlag, extraCancelCheck)) {
        resp.cancelled = true;
        resp.qtNetError = int(QNetworkReply::OperationCanceledError);
        return resp;
    }

    resp.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    resp.qtNetError = int(reply->error());
    resp.errorString = reply->errorString();
    resp.retryAfterHeader = reply->rawHeader("Retry-After");

    // Qt 6 setTransferTimeout() aborts the reply internally and may report OperationCanceledError
    // instead of TimeoutError; explicit caller abort/cancel was already returned above, so any
    // remaining OperationCanceledError / TimeoutError / idleTimeout is a transport timeout.
    if (idleTimeout
        || reply->error() == QNetworkReply::TimeoutError
        || reply->error() == QNetworkReply::OperationCanceledError) {
        resp.timedOut = true;
        nam.clearConnectionCache();
        return resp;
    }

    if (reply->error() == QNetworkReply::RemoteHostClosedError) {
        nam.clearConnectionCache();
    }

    const QByteArray tail = reply->isOpen() ? reply->readAll() : QByteArray();
    if (spec.streamSse) {
        if (!tail.isEmpty()) {
            stream.feed(tail);
        }
        resp.body = stream.finish();
    } else {
        resp.body = tail;
    }
    return resp;
}

HttpTransport::Response HttpTransport::executeSyncPost(WorkerHttpSlot *slot,
                                                       const RequestSpec &spec,
                                                       const std::atomic<bool> *abortFlag,
                                                       const std::function<bool()> &extraCancelCheck,
                                                       qint64 idleResetMs)
{
    if (slot) {
        QNetworkAccessManager &nam = slot->ensureManager(proxyEpoch(), idleResetMs);
        Response resp = executeSyncPost(nam, spec, abortFlag, extraCancelCheck);
        slot->markUsed();
        return resp;
    }
    QNetworkAccessManager localNam;
    return executeSyncPost(localNam, spec, abortFlag, extraCancelCheck);
}

HttpTransport::Response HttpTransport::executeSyncPost(const RequestSpec &spec,
                                                       const std::atomic<bool> *abortFlag,
                                                       const std::function<bool()> &extraCancelCheck)
{
    QNetworkAccessManager localNam;
    return executeSyncPost(localNam, spec, abortFlag, extraCancelCheck);
}

HttpTransport::Response HttpTransport::executeSyncGet(const GetRequestSpec &spec,
                                                      const std::atomic<bool> *abortFlag,
                                                      const std::function<bool()> &extraCancelCheck)
{
    Response resp;
    QElapsedTimer total;
    total.start();

    if (isAborted(abortFlag, extraCancelCheck)) {
        resp.cancelled = true;
        resp.qtNetError = int(QNetworkReply::OperationCanceledError);
        resp.elapsedMs = total.elapsed();
        return resp;
    }

    QNetworkAccessManager nam;
    const QNetworkProxy desiredProxy = resolveProxy(spec.url, spec.proxyConfig, spec.forceNoProxy);
    if (nam.proxy() != desiredProxy) {
        nam.setProxy(desiredProxy);
    }

    QNetworkRequest req(spec.url);
    if (spec.followSafeRedirects) {
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    }
    for (const auto &hdr : spec.extraHeaders) {
        req.setRawHeader(hdr.first, hdr.second);
    }
    const int effectiveTimeoutMs = std::max(100, spec.timeoutMs);
    req.setTransferTimeout(std::chrono::milliseconds(effectiveTimeoutMs));

    const std::unique_ptr<QNetworkReply> reply(nam.get(req));
    if (!reply) {
        resp.qtNetError = int(QNetworkReply::UnknownNetworkError);
        resp.errorString = QStringLiteral("Failed to allocate QNetworkReply");
        resp.elapsedMs = total.elapsed();
        return resp;
    }

    QEventLoop loop;
    QTimer watchdog;
    watchdog.setInterval(20);
    bool timedOut = false;
    bool aborted = false;

    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&watchdog, &QTimer::timeout, [&]() {
        if (isAborted(abortFlag, extraCancelCheck)) {
            aborted = true;
            reply->abort();
        } else if (total.elapsed() >= effectiveTimeoutMs) {
            timedOut = true;
            reply->abort();
        }
    });

    watchdog.start();
    if (!reply->isFinished()) {
        const auto *app = QCoreApplication::instance();
        const bool onGuiThread = app && (QThread::currentThread() == app->thread());
        loop.exec(onGuiThread ? QEventLoop::ExcludeUserInputEvents : QEventLoop::AllEvents);
    }
    watchdog.stop();

    resp.elapsedMs = total.elapsed();
    if (aborted || isAborted(abortFlag, extraCancelCheck)) {
        resp.cancelled = true;
        resp.qtNetError = int(QNetworkReply::OperationCanceledError);
        return resp;
    }

    resp.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    resp.qtNetError = int(reply->error());
    resp.errorString = reply->errorString();
    resp.retryAfterHeader = reply->rawHeader("Retry-After");

    if (timedOut
        || reply->error() == QNetworkReply::TimeoutError
        || reply->error() == QNetworkReply::OperationCanceledError) {
        resp.timedOut = true;
        return resp;
    }
    if (reply->isOpen()) {
        resp.body = reply->readAll();
    }
    return resp;
}

} // namespace agt::net
