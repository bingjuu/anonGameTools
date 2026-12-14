// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Unified Qt HTTP transport strictly enforcing AGENTS.md Rule 6:
// QNetworkAccessManager MUST live on the request or worker-loop stack frame
// and be destroyed BEFORE worker thread exit (ZERO thread_local QNAM).

#pragma once

#include "foundation/ConfigManager.h"
#include "llm/LlmApi.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QList>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QPair>
#include <QString>
#include <QUrl>
#include <QtGlobal>

#include <atomic>
#include <functional>
#include <memory>

class QNetworkReply;
class QNetworkRequest;

namespace agt::net {

// Stack-scoped per-worker QNetworkAccessManager slot (Rule 6 compliant).
// Must be declared inside a worker thread's loop function so ~WorkerHttpSlot()
// destroys the QNetworkAccessManager before the OS thread exits.
struct WorkerHttpSlot {
    std::unique_ptr<QNetworkAccessManager> nam;
    quint64 proxyEpoch = 0;
    QElapsedTimer idleTimer;

    QNetworkAccessManager &ensureManager(quint64 currentProxyEpoch, qint64 idleResetMs = 15000);
    void markUsed();
};

// Event-loop owned async HTTP client wrapping QNetworkAccessManager for UI/session/bridge callers.
// Never put this in thread_local storage on std::thread workers (Rule 6).
class AsyncHttpClient {
public:
    AsyncHttpClient();
    ~AsyncHttpClient();

    AsyncHttpClient(const AsyncHttpClient &) = delete;
    AsyncHttpClient &operator=(const AsyncHttpClient &) = delete;

    void setNoProxy();
    void setProxy(const QNetworkProxy &proxy);
    QNetworkProxy proxy() const;
    void applyResolvedProxy(const QUrl &url, const AppConfig *proxyConfig = nullptr, bool forceNoProxy = false);
    void clearConnectionCache();

    QNetworkReply *get(const QNetworkRequest &request);
    QNetworkReply *post(const QNetworkRequest &request, const QByteArray &data);
    QNetworkReply *sendCustomRequest(const QNetworkRequest &request,
                                     const QByteArray &verb,
                                     const QByteArray &data = {});

private:
    QNetworkAccessManager &ensure();

    std::unique_ptr<QNetworkAccessManager> m_nam;
};

class HttpTransport {
public:
    struct GetRequestSpec {
        QUrl url;
        int timeoutMs = 30000;
        bool followSafeRedirects = true;
        bool forceNoProxy = false;
        const AppConfig *proxyConfig = nullptr;
        QList<QPair<QByteArray, QByteArray>> extraHeaders;
    };

    struct RequestSpec {
        QUrl url;
        QByteArray body;
        llm::ApiFormat apiFormat = llm::ApiFormat::Chat;
        QString apiKey;
        int timeoutMs = 30000;
        int idleGraceMs = 5000;
        bool streamSse = false;
        bool forceNoProxy = false;
        bool useAuthHeader = true;
        const AppConfig *proxyConfig = nullptr;
        QList<QPair<QByteArray, QByteArray>> extraHeaders;
    };

    struct Response {
        QByteArray body;
        int httpStatus = 0;
        int qtNetError = 0;
        QString errorString;
        QByteArray retryAfterHeader;
        bool timedOut = false;
        bool cancelled = false;
        qint64 elapsedMs = 0;
    };

    static void notifyProxyChanged();
    static quint64 proxyEpoch();

    static bool isLoopbackUrl(const QUrl &url);
    static bool isLoopbackUrl(const QString &url);

    // Resolves effective proxy for url:
    // - Loopback or forceNoProxy -> always QNetworkProxy::NoProxy;
    // - AppConfig::proxy_mode == "none" -> NoProxy;
    // - AppConfig::proxy_mode == "custom" -> parsed HTTP/SOCKS5 proxy (or NoProxy if invalid);
    // - Otherwise -> QNetworkProxy::DefaultProxy (honoring application/system proxy).
    static QNetworkProxy resolveProxy(const QUrl &url,
                                      const AppConfig *proxyConfig = nullptr,
                                      bool forceNoProxy = false);

    // Executes a single synchronous POST request on the caller-provided stack/worker
    // QNetworkAccessManager (reply is always destroyed before returning).
    static Response executeSyncPost(QNetworkAccessManager &nam,
                                    const RequestSpec &spec,
                                    const std::atomic<bool> *abortFlag = nullptr,
                                    const std::function<bool()> &extraCancelCheck = {});

    // Executes a single synchronous POST using an optional stack-scoped WorkerHttpSlot
    // (or a fresh request-scoped QNetworkAccessManager when slot is nullptr).
    static Response executeSyncPost(WorkerHttpSlot *slot,
                                    const RequestSpec &spec,
                                    const std::atomic<bool> *abortFlag = nullptr,
                                    const std::function<bool()> &extraCancelCheck = {},
                                    qint64 idleResetMs = 15000);

    // Executes a single synchronous POST using a fresh request-scoped QNetworkAccessManager.
    static Response executeSyncPost(const RequestSpec &spec,
                                    const std::atomic<bool> *abortFlag = nullptr,
                                    const std::function<bool()> &extraCancelCheck = {});

    // Executes a single synchronous GET using a fresh request-scoped QNetworkAccessManager.
    static Response executeSyncGet(const GetRequestSpec &spec,
                                   const std::atomic<bool> *abortFlag = nullptr,
                                   const std::function<bool()> &extraCancelCheck = {});
};

} // namespace agt::net
