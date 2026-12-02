#include "ImageBatchTranslator.h"
#include "ImageBatchTranslatorInternal.h"

#include "GlossaryStore.h"
#include "LlmApi.h"
#include "TranslationServer.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <chrono>
#include <memory>

namespace imgtr {

using namespace batch_detail;

namespace {

QString translationConfigFingerprint(const AppConfig &cfg)
{
    const auto ep = TranslationServer::effectiveEndpoint(cfg);
    return ep.apiAddress + QLatin1Char('\0')
           + ep.modelName + QLatin1Char('\0')
           + QString::number(int(ep.format)) + QLatin1Char('\0')
           + cfg.hijack_from_lang + QLatin1Char('\0')
           + cfg.hijack_to_lang + QLatin1Char('\0')
           + cfg.system_prompt + QLatin1Char('\0')
           + (cfg.enable_glossary ? QLatin1Char('1') : QLatin1Char('0'));
}

bool requestLlmBatchSync(const QStringList &batch,
                         const AppConfig &cfg,
                         const QString &apiKey,
                         const std::atomic<bool> &cancelFlag,
                         const std::function<bool()> &shouldStop,
                         const std::function<void(int)> &sleepFn,
                         QStringList &outTranslations,
                         QString *errorOut,
                         QNetworkAccessManager *sharedNam = nullptr)
{
    const auto ep = TranslationServer::effectiveEndpoint(cfg);
    if (apiKey.isEmpty() && !ep.allowEmptyKey) {
        if (errorOut) *errorOut = QStringLiteral("No API key configured");
        return false;
    }

    Json inputArr = Json::array();
    for (const QString &s : batch) {
        inputArr.push_back(toUtf8Std(s));
    }
    const QString batchPayload = fromUtf8Std(inputArr.dump());

    QString system;
    const QString glossaryBlock = cfg.enable_glossary ? glossarystore::promptTermsFor(batchPayload) : QString();
    const QJsonArray messages = TranslationServer::buildMessages(cfg, batchPayload, {}, glossaryBlock, &system);
    QJsonObject body = llm::buildBody(ep.format, ep.modelName, system, messages, {}, cfg.temperature, cfg.stream_enabled);
    if ((ep.format == llm::ApiFormat::Chat || ep.format == llm::ApiFormat::Responses)
        && (ep.isBuiltInLocal || ep.modelName.contains(QStringLiteral("galtransl"), Qt::CaseInsensitive)
            || ep.modelName.contains(QStringLiteral("sakura"), Qt::CaseInsensitive))) {
        body[QStringLiteral("top_p")] = 0.8;
    }
    const QByteArray bodyBytes = QJsonDocument(body).toJson(QJsonDocument::Compact);

    const int maxRetries = std::clamp(cfg.max_retries, 0, 8);
    const int timeoutMs = std::clamp(cfg.timeout_ms, 1000, 120000);
    QString lastErr;
    std::unique_ptr<QNetworkAccessManager> localNam;
    QNetworkAccessManager &http = sharedNam ? *sharedNam : *(localNam = std::make_unique<QNetworkAccessManager>());

    for (int attempt = 0; attempt <= maxRetries; ++attempt) {
        if (cancelFlag.load() || (shouldStop && shouldStop())) {
            if (errorOut) *errorOut = QStringLiteral("Cancelled");
            return false;
        }

        llm::SseAccumulator stream(ep.format);

        QNetworkRequest request(llm::endpointUrl(ep.format, ep.apiAddress, ep.modelName, cfg.stream_enabled));
        llm::applyAuth(ep.format, request, apiKey);
        request.setTransferTimeout(std::chrono::milliseconds(timeoutMs));

        const std::unique_ptr<QNetworkReply> reply(http.post(request, bodyBytes));
        QObject::connect(reply.get(), &QNetworkReply::metaDataChanged, [&stream, r = reply.get()]() {
            stream.setEventStream(r->header(QNetworkRequest::ContentTypeHeader).toString()
                                      .contains(QStringLiteral("text/event-stream"), Qt::CaseInsensitive));
        });

        QElapsedTimer idle;
        idle.start();
        bool timedOut = false;
        QEventLoop loop;
        QTimer watchdog;
        watchdog.setInterval(20);
        QObject::connect(reply.get(), &QNetworkReply::readyRead, [&]() {
            stream.feed(reply->readAll());
            idle.restart();
        });
        QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&watchdog, &QTimer::timeout, [&]() {
            if (cancelFlag.load() || (shouldStop && shouldStop())) {
                reply->abort();
                http.clearAccessCache();
                http.clearConnectionCache();
            } else if (idle.elapsed() > timeoutMs + 2000) {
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

        if (cancelFlag.load() || (shouldStop && shouldStop())) {
            if (errorOut) *errorOut = QStringLiteral("Cancelled");
            return false;
        }

        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (!timedOut && reply->error() == QNetworkReply::NoError && status >= 200 && status < 300) {
            stream.feed(reply->readAll());
            const llm::Result parsed = llm::parse(ep.format, stream.finish());
            if (parsed.ok && TranslationServer::parseBatch(parsed, int(batch.size()), &outTranslations)) {
                return true;
            }
            lastErr = QStringLiteral("Invalid batch JSON response");
        } else {
            if (reply->error() == QNetworkReply::RemoteHostClosedError) {
                http.clearConnectionCache();
            }
            lastErr = timedOut
                ? QStringLiteral("Request timed out")
                : QStringLiteral("HTTP %1: %2").arg(status).arg(reply->errorString());
            if (!timedOut && status >= 400 && status < 500 && status != 429 && status != 408) {
                break;
            }
        }

        if (attempt < maxRetries && sleepFn) {
            const int jitter = int(QRandomGenerator::global()->bounded(251));
            const int delayMs = 400 * (1 << std::min(attempt, 5)) + jitter;
            sleepFn(delayMs);
        }
    }

    if (errorOut) *errorOut = lastErr;
    return false;
}

} // namespace

void ImageBatchTranslator::refreshTranslationCacheIfConfigChanged(const AppConfig &cfg)
{
    const QString fp = translationConfigFingerprint(cfg);
    std::lock_guard<std::mutex> lk(m_stateMutex);
    if (m_textCacheFingerprint != fp) {
        m_textCache.clear();
        m_textCacheFingerprint = fp;
    }
}

bool ImageBatchTranslator::translateTextsBatch(const QStringList &uniqueTexts,
                                               const AppConfig &cfg,
                                               const std::shared_ptr<const MToolDictionary> &preDict,
                                               std::unordered_map<std::string, std::string> &outMap,
                                               const std::atomic<bool> &cancelFlag,
                                               QString *errorOut,
                                               QNetworkAccessManager *sharedNam)
{
    outMap.clear();
    if (uniqueTexts.isEmpty())
        return true;

    QStringList uncached;
    for (const QString &src : uniqueTexts) {
        const std::string key = toUtf8Std(src);
        if (preDict) {
            std::string hit;
            if (preDict->lookupUtf8(key, hit) && !hit.empty()) {
                outMap[key] = std::move(hit);
                continue;
            }
        }
        {
            std::lock_guard<std::mutex> lk(m_stateMutex);
            const auto it = m_textCache.find(key);
            if (it != m_textCache.end() && !it->second.empty()) {
                outMap[key] = it->second;
                continue;
            }
        }
        uncached.append(src);
    }

    if (uncached.isEmpty())
        return true;

    auto takeKey = [this, &cfg]() -> QString {
        std::lock_guard<std::mutex> lk(m_keyMutex);
        if (m_keyRingSource != cfg.api_key) {
            m_keyRing.clear();
            m_keyCursor = 0;
            m_keyRingSource = cfg.api_key;
            for (const QString &part : cfg.api_key.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                const QString trimmed = part.trimmed();
                if (!trimmed.isEmpty())
                    m_keyRing.append(trimmed);
            }
        }
        if (m_keyRing.isEmpty())
            return {};
        const QString k = m_keyRing[m_keyCursor % m_keyRing.size()];
        ++m_keyCursor;
        return k;
    };

    auto shouldStop = [&cancelFlag]() -> bool {
        return cancelFlag.load();
    };
    auto sleepFn = [this, &cancelFlag](int ms) {
        if (ms <= 0)
            return;
        std::unique_lock<std::mutex> lk(m_sleepMutex);
        m_sleepCv.wait_for(lk, std::chrono::milliseconds(ms), [&cancelFlag]() {
            return cancelFlag.load();
        });
    };

    const int batchSize = std::clamp(cfg.max_batch_lines, 1, 50);
    const auto ep = TranslationServer::effectiveEndpoint(cfg);

    auto takeLocalKey = [this]() -> QString {
        std::function<QString()> provider;
        {
            std::lock_guard<std::mutex> lk(m_keyMutex);
            provider = m_localApiKeyProvider;
        }
        return provider ? provider().trimmed() : QString();
    };

    for (int i = 0; i < uncached.size(); i += batchSize) {
        if (cancelFlag.load() || shouldStop()) {
            if (errorOut) *errorOut = QStringLiteral("Cancelled");
            return false;
        }
        const QStringList sub = uncached.mid(i, std::min(batchSize, int(uncached.size()) - i));
        QStringList translated;
        const QString apiKey = ep.isBuiltInLocal ? takeLocalKey() : takeKey();
        if (!requestLlmBatchSync(sub, cfg, apiKey, cancelFlag, shouldStop, sleepFn, translated, errorOut, sharedNam))
            return false;
        if (translated.size() != sub.size()) {
            if (errorOut) *errorOut = QStringLiteral("Translation batch count mismatch");
            return false;
        }

        std::lock_guard<std::mutex> lk(m_stateMutex);
        for (int j = 0; j < sub.size(); ++j) {
            const std::string k = toUtf8Std(sub[j]);
            const std::string v = toUtf8Std(translated[j]);
            outMap[k] = v;
            if (!v.empty())
                m_textCache[k] = v;
        }
    }
    return true;
}

} // namespace imgtr
