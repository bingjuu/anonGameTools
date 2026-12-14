#include "detail/WebCdpBridge.h"
#include "detail/WebCdpBridgeInternal.h"
#include "bridge_runtime_js.h"
#include "bridge_spi/PendingMountRegistry.h"
#include "foundation/AppPaths.h"
#include "foundation/ProcessSupervisor.h"
#include "foundation/SafeFs.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTimer>
#include <QUuid>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace webcdp_detail;

namespace {

#ifdef Q_OS_WIN
QString queryRegDefaultString(HKEY rootKey, const wchar_t *subKey, DWORD flags)
{
    DWORD sizeBytes = 0;
    LONG rc = RegGetValueW(rootKey, subKey, nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | flags,
                           nullptr, nullptr, &sizeBytes);
    if (rc != ERROR_SUCCESS || sizeBytes < sizeof(wchar_t)) return {};
    QByteArray buf(static_cast<qsizetype>(sizeBytes), '\0');
    rc = RegGetValueW(rootKey, subKey, nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | flags,
                      nullptr, buf.data(), &sizeBytes);
    if (rc != ERROR_SUCCESS) return {};
    QString out = QString::fromWCharArray(reinterpret_cast<const wchar_t *>(buf.constData())).trimmed();
    if (out.size() >= 2 && out.front() == QLatin1Char('"') && out.back() == QLatin1Char('"')) {
        out = out.mid(1, out.size() - 2);
    }
    return out;
}
#endif

} // namespace

// ============================================================================
// WebCdpBridge
// ============================================================================

WebCdpBridge::WebCdpBridge(QObject *parent)
    : QObject(parent)
{
    m_nam.setProxy(QNetworkProxy::NoProxy);
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(200);
    connect(m_pollTimer, &QTimer::timeout, this, &WebCdpBridge::pollTargets);

    m_attachDeadlineTimer = new QTimer(this);
    m_attachDeadlineTimer->setSingleShot(true);
    connect(m_attachDeadlineTimer, &QTimer::timeout, this, [this]() {
        if (m_attaching) {
            if (m_transportMode == TransportMode::NwjsPluginHttp) {
                finishAttach(false, QStringLiteral("Timed out waiting for NW.js plugin bridge handshake"));
            } else {
                finishAttach(false, QStringLiteral("Timed out waiting for CDP target on port %1").arg(m_cdpPort));
            }
        }
    });
}

WebCdpBridge::~WebCdpBridge()
{
    detach();
}

QString WebCdpBridge::findInstalledBrowser()
{
#ifdef Q_OS_WIN
    static const wchar_t *kRegSubKeys[] = {
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\msedge.exe",
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\chrome.exe",
    };
    const HKEY roots[] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
    const DWORD viewFlags[] = {0, KEY_WOW64_64KEY, KEY_WOW64_32KEY};
    for (const wchar_t *subKey : kRegSubKeys) {
        for (HKEY rootKey : roots) {
            for (DWORD flag : viewFlags) {
                const QString path = queryRegDefaultString(rootKey, subKey, flag);
                if (!path.isEmpty() && QFileInfo(path).isFile()) {
                    return QDir::toNativeSeparators(path);
                }
            }
        }
    }

    const QString pf86 = qEnvironmentVariable("ProgramFiles(x86)");
    const QString pf = qEnvironmentVariable("ProgramFiles");
    const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
    const QStringList candidates = {
        pf86 + QStringLiteral("\\Microsoft\\Edge\\Application\\msedge.exe"),
        pf + QStringLiteral("\\Microsoft\\Edge\\Application\\msedge.exe"),
        localApp + QStringLiteral("\\Microsoft\\Edge\\Application\\msedge.exe"),
        pf + QStringLiteral("\\Google\\Chrome\\Application\\chrome.exe"),
        pf86 + QStringLiteral("\\Google\\Chrome\\Application\\chrome.exe"),
        localApp + QStringLiteral("\\Google\\Chrome\\Application\\chrome.exe"),
    };
    for (const QString &c : candidates) {
        if (!c.isEmpty() && QFileInfo(c).isFile()) {
            return QDir::toNativeSeparators(c);
        }
    }
#endif
    return {};
}

quint16 WebCdpBridge::allocateFreeLoopbackPort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0)) {
        return 0;
    }
    const quint16 port = probe.serverPort();
    probe.close();
    return port;
}

QString WebCdpBridge::loadRuntimeScript()
{
    return QString::fromUtf8(reinterpret_cast<const char *>(kBridgeRuntimeJsBytes),
                             static_cast<qsizetype>(kBridgeRuntimeJsSize));
}

QString WebCdpBridge::browserProfileDirForGame(const QString &targetPath)
{
    const QString norm = QDir::cleanPath(QFileInfo(targetPath).absoluteFilePath()).toLower();
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(norm.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return QDir::cleanPath(base + QStringLiteral("/web_profiles/") + hash);
}

bool WebCdpBridge::patchPackageJsonChromiumArgs(const QString &gameDir,
                                                quint16 cdpPort,
                                                QString *backupPathOut,
                                                QString *errorOut,
                                                bool muteAudio)
{
    const QString pkgPath = QDir(gameDir).filePath(QStringLiteral("package.json"));
    QFile inFile(pkgPath);
    if (!inFile.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open %1").arg(pkgPath);
        return false;
    }
    const QByteArray originalBytes = inFile.readAll();
    inFile.close();

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(originalBytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid package.json: %1").arg(parseErr.errorString());
        return false;
    }

    const QString backupDir = agt::paths::runtimeDir();
    if (!QDir().mkpath(backupDir)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create backup dir: %1").arg(backupDir);
        return false;
    }
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(QDir::cleanPath(pkgPath).toLower().toUtf8(), QCryptographicHash::Sha256).toHex().left(12));
    const QString backupPath = backupDir + QStringLiteral("/nwjs-pkg-%1-%2.bak")
                                               .arg(hash, QUuid::createUuid().toString(QUuid::Id128).left(8));

    QString writeErr;
    if (!agt::fs::writeAtomic(backupPath, originalBytes, &writeErr)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot write package.json backup: %1 (%2)").arg(backupPath, writeErr);
        return false;
    }

    agt::session::PendingMountRegistry reg;
    agt::session::PendingMountEntry mountEntry;
    mountEntry.kind = QStringLiteral("web_pkg");
    mountEntry.gameDir = QDir::cleanPath(QFileInfo(gameDir).absoluteFilePath());
    mountEntry.backupPath = backupPath;
    mountEntry.pid = QCoreApplication::applicationPid();
    mountEntry.createdUtcMs = QDateTime::currentMSecsSinceEpoch();
    reg.record(mountEntry);

    QJsonObject obj = doc.object();
    QString args = obj.value(QStringLiteral("chromium-args")).toString();
    args.remove(QRegularExpression(QStringLiteral(R"(--remote-debugging-port=\d+)")));
    args.remove(QRegularExpression(QStringLiteral(R"((?:^|\s)--disable-devtools(?=\s|$))")));
    args = args.simplified();
    if (!args.isEmpty()) args += QLatin1Char(' ');
    args += QStringLiteral("--remote-debugging-port=%1").arg(cdpPort);
    if (muteAudio && !args.contains(QLatin1String("--mute-audio"))) {
        args += QStringLiteral(" --mute-audio");
    }
    obj.insert(QStringLiteral("chromium-args"), args);

    const QByteArray patchedBytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (!agt::fs::writeAtomic(pkgPath, patchedBytes, &writeErr)) {
        agt::fs::removeFileIfExists(backupPath);
        reg.removeByKey(QStringLiteral("web_pkg"), gameDir);
        if (errorOut) *errorOut = QStringLiteral("Cannot write patched package.json: %1 (%2)").arg(pkgPath, writeErr);
        return false;
    }

    if (backupPathOut) *backupPathOut = backupPath;
    return true;
}

bool WebCdpBridge::restorePackageJson(const QString &gameDir,
                                      const QString &backupPath,
                                      QString *errorOut)
{
    if (gameDir.isEmpty() || backupPath.isEmpty()) return true;
    QFile bakFile(backupPath);
    if (!bakFile.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open package.json backup: %1").arg(backupPath);
        return false;
    }
    const QByteArray originalBytes = bakFile.readAll();
    bakFile.close();

    const QString pkgPath = QDir(gameDir).filePath(QStringLiteral("package.json"));
    QString writeErr;
    if (!agt::fs::writeAtomic(pkgPath, originalBytes, &writeErr)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot restore package.json: %1 (%2)").arg(pkgPath, writeErr);
        return false;
    }
    agt::fs::removeFileIfExists(backupPath);
    agt::session::PendingMountRegistry reg;
    reg.removeByKey(QStringLiteral("web_pkg"), gameDir);
    return true;
}

int WebCdpBridge::sweepPendingPackageBackups()
{
    agt::session::PendingMountRegistry reg;
    const QList<agt::session::PendingMountEntry> entries = reg.entriesForKind(QStringLiteral("web_pkg"));
    int cleanedCount = 0;
    for (const agt::session::PendingMountEntry &e : entries) {
        if (agt::proc::isAnyProcessRunningInDir(e.gameDir)) continue;
        if (!e.backupPath.isEmpty() && QFileInfo::exists(e.backupPath)) {
            if (restorePackageJson(e.gameDir, e.backupPath, nullptr)) {
                ++cleanedCount;
            }
        } else {
            reg.removeByKey(QStringLiteral("web_pkg"), e.gameDir);
        }
    }
    return cleanedCount;
}

void WebCdpBridge::setTranslationEndpoint(const QString &baseUrl, const QString &sessionId, const QString &token)
{
    QString trimmed = baseUrl.trimmed();
    while (trimmed.endsWith(QLatin1Char('/'))) trimmed.chop(1);
    m_translationBaseUrl = trimmed;
    m_translationSessionId = sessionId;
    m_translationToken = token;
}

void WebCdpBridge::setRuntimeConfig(bool translationEnabled, bool demosaicEnabled, const QString &targetLang)
{
    m_translationEnabled = translationEnabled;
    m_demosaicEnabled = demosaicEnabled;
    if (!targetLang.isNull()) {
        m_targetLang = targetLang;
    }
    if (!m_capabilities.isEmpty()) {
        m_capabilities.insert(QStringLiteral("translationEnabled"), m_translationEnabled);
        m_capabilities.insert(QStringLiteral("demosaicEnabled"), m_demosaicEnabled);
    }
    if (isConnected()) {
        pushRuntimeConfigUpdate();
    }
}

void WebCdpBridge::setTargetLang(const QString &targetLang)
{
    m_targetLang = targetLang;
    if (isConnected()) {
        pushRuntimeConfigUpdate();
    }
}

void WebCdpBridge::setTranslationEnabled(bool enabled)
{
    m_translationEnabled = enabled;
    if (!m_capabilities.isEmpty()) {
        m_capabilities.insert(QStringLiteral("translationEnabled"), m_translationEnabled);
    }
    if (isConnected()) {
        pushRuntimeConfigUpdate();
    }
}

void WebCdpBridge::setDemosaicEnabled(bool enabled)
{
    m_demosaicEnabled = enabled;
    if (!m_capabilities.isEmpty()) {
        m_capabilities.insert(QStringLiteral("demosaicEnabled"), m_demosaicEnabled);
    }
    if (isConnected()) {
        pushRuntimeConfigUpdate();
    }
}

void WebCdpBridge::pushRuntimeConfigUpdate()
{
    QJsonObject cfg{
        {QStringLiteral("engineHint"), m_engineHint},
        {QStringLiteral("translationEnabled"), m_translationEnabled},
        {QStringLiteral("demosaicEnabled"), m_demosaicEnabled},
        {QStringLiteral("targetLang"), m_targetLang}
    };
    if (m_transportMode == TransportMode::NwjsPluginHttp) {
        if (!m_translationBaseUrl.isEmpty()) {
            cfg.insert(QStringLiteral("translationUrl"), m_translationBaseUrl + QStringLiteral("/batch"));
            cfg.insert(QStringLiteral("translationSession"), m_translationSessionId);
            cfg.insert(QStringLiteral("translationToken"), m_translationToken);
        }
        sendPluginHttpRequest(QStringLiteral("POST"), QStringLiteral("/config/update"), cfg, {}, 5000);
        return;
    }
    const QString expr = QStringLiteral("window.__agtUpdateConfig && window.__agtUpdateConfig(%1)")
                             .arg(jsonToJsLiteral(QJsonDocument(cfg).toJson(QJsonDocument::Compact)));
    sendCdpCommand(QStringLiteral("Runtime.evaluate"),
                   QJsonObject{{QStringLiteral("expression"), expr}, {QStringLiteral("returnByValue"), true}},
                   {},
                   5000);
}

QString WebCdpBridge::buildBootstrapScript() const
{
    const QJsonObject cfg{
        {QStringLiteral("engineHint"), m_engineHint},
        {QStringLiteral("translationEnabled"), m_translationEnabled},
        {QStringLiteral("demosaicEnabled"), m_demosaicEnabled},
        {QStringLiteral("targetLang"), m_targetLang}
    };
    const QString cfgJson = jsonToJsLiteral(QJsonDocument(cfg).toJson(QJsonDocument::Compact));
    return QStringLiteral("(function(){window.__agtBootstrapConfig=%1;\n%2\n})();")
        .arg(cfgJson, loadRuntimeScript());
}

bool WebCdpBridge::isConnected() const
{
    if (m_transportMode == TransportMode::NwjsPluginHttp) {
        return m_connected && m_pluginPort > 0;
    }
    return m_connected && m_ws && m_ws->isConnected();
}

void WebCdpBridge::attachAsync(quint16 cdpPort,
                               qint64 pid,
                               const QString &engineHint,
                               int timeoutMs,
                               std::function<void(bool ok, const QString &error)> onDone)
{
    detach();

    m_transportMode = TransportMode::CdpWebSocket;
    m_cdpPort = cdpPort;
    m_pid = pid;
    m_engineHint = engineHint;
    m_attaching = true;
    m_connected = false;
    m_pollInFlight = false;
    m_capabilities = QJsonObject{};
    m_attachCallback = std::move(onDone);

    if (cdpPort == 0) {
        finishAttach(false, QStringLiteral("Invalid CDP port 0"));
        return;
    }

    m_attachDeadlineTimer->start(qMax(500, timeoutMs));
    m_pollTimer->start();
    pollTargets();
}

void WebCdpBridge::attachNwjsPluginAsync(const QString &handshakePath,
                                         const QString &expectedSessionId,
                                         const QString &token,
                                         qint64 pid,
                                         const QString &engineHint,
                                         int timeoutMs,
                                         std::function<void(bool ok, const QString &error)> onDone)
{
    detach();

    m_transportMode = TransportMode::NwjsPluginHttp;
    m_pluginHandshakePath = handshakePath;
    m_pluginExpectedSessionId = expectedSessionId;
    m_pluginSessionId = expectedSessionId;
    m_pluginToken = token;
    m_pluginPort = 0;
    m_pid = pid;
    m_engineHint = engineHint;
    m_attaching = true;
    m_connected = false;
    m_pollInFlight = false;
    m_capabilities = QJsonObject{};
    m_attachCallback = std::move(onDone);

    if (handshakePath.isEmpty() || token.isEmpty()) {
        finishAttach(false, QStringLiteral("Invalid NW.js plugin handshake parameters"));
        return;
    }

    m_attachDeadlineTimer->start(qMax(500, timeoutMs));
    m_pollTimer->start();
    pollNwjsHandshake();
}

bool WebCdpBridge::attach(quint16 cdpPort, qint64 pid, const QString &engineHint, int timeoutMs)
{
    bool done = false;
    bool resultOk = false;
    QEventLoop loop;
    QPointer<WebCdpBridge> guard(this);

    attachAsync(cdpPort, pid, engineHint, timeoutMs, [&](bool ok, const QString &) {
        done = true;
        resultOk = ok;
        if (loop.isRunning()) loop.quit();
    });

    if (!done && guard) {
        QTimer safety;
        safety.setSingleShot(true);
        connect(&safety, &QTimer::timeout, &loop, &QEventLoop::quit);
        safety.start(qMax(1000, timeoutMs + 1000));
        loop.exec();
    }
    return guard && resultOk;
}

void WebCdpBridge::failAllPendingCdp(const QString &reason)
{
    auto pending = std::move(m_pendingCdp);
    m_pendingCdp.clear();
    for (auto it = pending.begin(); it != pending.end(); ++it) {
        if (it->timer) {
            it->timer->stop();
            it->timer->deleteLater();
        }
        if (it->callback) {
            it->callback(QJsonObject{{QStringLiteral("error"), QJsonObject{{QStringLiteral("message"), reason}}}});
        }
    }
}

void WebCdpBridge::detach()
{
    QPointer<WebCdpBridge> guard(this);
    ++m_generation;
    const bool wasConnected = m_connected;
    const bool wasAttaching = m_attaching;

    if (m_pollTimer) m_pollTimer->stop();
    if (m_attachDeadlineTimer) m_attachDeadlineTimer->stop();

    // Move out all callbacks and reset ALL session fields BEFORE invoking any callback or signal,
    // so re-entrant attachAsync()/attachNwjsPluginAsync() inside a callback is never clobbered.
    const QList<QNetworkReply *> replies = m_inflightReplies.values();
    m_inflightReplies.clear();
    auto pendingHttp = std::move(m_pendingPluginHttp);
    m_pendingPluginHttp.clear();
    auto attachCb = std::move(m_attachCallback);
    m_attachCallback = nullptr;
    auto pendingCdp = std::move(m_pendingCdp);
    m_pendingCdp.clear();

    LocalWebSocketClient *ws = m_ws;
    m_ws = nullptr;

    m_connected = false;
    m_attaching = false;
    m_pollInFlight = false;
    m_capabilities = QJsonObject{};
    m_cdpPort = 0;
    m_pluginPort = 0;
    m_pluginHandshakePath.clear();
    m_pluginExpectedSessionId.clear();
    m_pluginSessionId.clear();
    m_pluginToken.clear();
    m_transportMode = TransportMode::CdpWebSocket;
    m_pid = 0;

    for (QNetworkReply *reply : replies) {
        if (reply) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }
    if (ws) {
        ws->disconnect(this);
        ws->close();
        ws->deleteLater();
    }

    for (auto it = pendingHttp.begin(); it != pendingHttp.end(); ++it) {
        if (it.value()) {
            it.value()(QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("state"), QStringLiteral("error")},
                                   {QStringLiteral("error"), QStringLiteral("detached")}});
        }
        if (!guard) return;
    }

    for (auto it = pendingCdp.begin(); it != pendingCdp.end(); ++it) {
        if (it->timer) {
            it->timer->stop();
            it->timer->deleteLater();
        }
        if (it->callback) {
            it->callback(QJsonObject{{QStringLiteral("error"), QJsonObject{{QStringLiteral("message"), QStringLiteral("detached")}}}});
        }
        if (!guard) return;
    }

    if (wasAttaching && attachCb) {
        attachCb(false, QStringLiteral("detached"));
        if (!guard) return;
    }

    if (wasConnected) {
        emit disconnected();
    }
}

void WebCdpBridge::finishAttach(bool ok, const QString &error)
{
    if (!m_attaching) return;
    m_attaching = false;
    m_pollInFlight = false;
    m_pollTimer->stop();
    m_attachDeadlineTimer->stop();
    auto cb = std::move(m_attachCallback);
    m_attachCallback = nullptr;
    if (ok) {
        m_connected = true;
        emit connected(m_capabilities);
    } else {
        m_connected = false;
        m_pluginPort = 0;
        failAllPendingCdp(error.isEmpty() ? QStringLiteral("attach-failed") : error);
        if (m_ws) {
            m_ws->disconnect(this);
            m_ws->close();
            m_ws->deleteLater();
            m_ws = nullptr;
        }
        if (!error.isEmpty()) {
            emit logMessage(QStringLiteral("WebCdpBridge attach failed: %1").arg(error));
        }
    }
    if (cb) cb(ok, error);
}
