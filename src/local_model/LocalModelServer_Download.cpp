#include "local_model/LocalModelServer.h"

#include "foundation/ArchiveUtil.h"
#include "foundation/SafeFs.h"
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QNetworkProxy>
#include <QNetworkRequest>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

QString computeFileSha256(const QString &filePath)
{
    return agt::fs::fileSha256(filePath);
}

bool atomicReplaceFile(const QString &srcPath, const QString &dstPath, QString *errOut)
{
    return agt::fs::replaceFileAtomic(srcPath, dstPath, errOut);
}

struct ParsedContentRange {
    bool valid = false;
    qint64 start = -1;
    qint64 end = -1;
    qint64 total = -1; // -1 when '*'
};

ParsedContentRange parseContentRange(const QByteArray &rawHeader)
{
    ParsedContentRange res;
    const QByteArray h = rawHeader.trimmed();
    if (h.size() < 6 || h.left(6).toLower() != "bytes ")
        return res;
    const QByteArray spec = h.mid(6).trimmed();
    const int slash = spec.indexOf('/');
    if (slash <= 0 || slash + 1 >= spec.size())
        return res;
    const QByteArray rangePart = spec.left(slash).trimmed();
    const QByteArray totalPart = spec.mid(slash + 1).trimmed();

    const int dash = rangePart.indexOf('-');
    if (dash <= 0 || dash + 1 >= rangePart.size())
        return res;

    bool okStart = false;
    bool okEnd = false;
    const qint64 start = rangePart.left(dash).trimmed().toLongLong(&okStart);
    const qint64 end = rangePart.mid(dash + 1).trimmed().toLongLong(&okEnd);
    if (!okStart || !okEnd || start < 0 || end < start)
        return res;

    qint64 total = -1;
    if (totalPart != "*") {
        bool okTotal = false;
        total = totalPart.toLongLong(&okTotal);
        if (!okTotal || total <= end)
            return res;
    }

    res.valid = true;
    res.start = start;
    res.end = end;
    res.total = total;
    return res;
}

bool isRedirecting(const QNetworkReply *reply)
{
    return reply && reply->attribute(QNetworkRequest::RedirectionTargetAttribute).isValid();
}

} // namespace

void LocalModelServer::cancelDownload()
{
    if (m_state != State::Downloading)
        return;

    m_downloadCancelled = true;
    m_downloadIdleTimer.stop();

    if (m_downloadReply) {
        QNetworkReply *reply = m_downloadReply;
        m_downloadReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }

    // 保留 .partial 以便下次断点续传，仅确保落盘并关闭句柄
    if (m_downloadFile.isOpen()) {
        m_downloadFile.flush();
        m_downloadFile.close();
    }

    m_needDownloadRuntime = false;
    m_needDownloadModel = false;
    m_needDownloadMmproj = false;
    emit logLine(QStringLiteral("[LocalModel] 下载已取消（已保留断点续传缓存）"));
    setState(State::Stopped, QStringLiteral("已取消下载"), QStringLiteral("Download cancelled"));
}

void LocalModelServer::startNextDownloadStage()
{
    if (m_downloadCancelled || m_state != State::Downloading)
        return;

    QPointer<LocalModelServer> self(this);

    if (m_needDownloadRuntime) {
        const QString zipDest = baseDir() + QStringLiteral("/llama-server.zip");
        setState(State::Downloading,
                 QStringLiteral("正在下载推理程序 (llama-server)…"),
                 QStringLiteral("Downloading runtime (llama-server)..."));
        if (!self || m_state != State::Downloading || m_downloadCancelled)
            return;
        beginDownloadFile(QStringLiteral("runtime"), m_runtimeUrl, zipDest);
        return;
    }

    if (m_needDownloadModel) {
        const QString fileName = normalizeModelFileName(m_activeConfig.local_model_path);
        const BuiltInModel *preset = findAnyBuiltInModel(fileName);
        if (!preset) {
            failWithError(
                QStringLiteral("未在 models 目录找到所选模型文件（%1），请将 .gguf 放入 models 目录或点击刷新").arg(fileName),
                QStringLiteral("Selected model file (%1) not found in models/; place the .gguf into models/ or click Refresh").arg(fileName));
            return;
        }
        const QString targetPath = modelsDir() + QLatin1Char('/') + QString::fromLatin1(preset->fileName);
        const QString modelUrl = m_modelUrlOverride.isEmpty()
                                     ? QString::fromUtf8(preset->downloadUrl)
                                     : m_modelUrlOverride;
        setState(State::Downloading,
                 QStringLiteral("正在下载模型 (%1)…").arg(QString::fromUtf8(preset->displayName)),
                 QStringLiteral("Downloading model (%1)...").arg(QString::fromUtf8(preset->displayName)));
        if (!self || m_state != State::Downloading || m_downloadCancelled)
            return;
        beginDownloadFile(QStringLiteral("model"), modelUrl, targetPath);
        return;
    }

    if (m_needDownloadMmproj) {
        const QString fileName = normalizeModelFileName(m_activeConfig.local_model_path);
        const BuiltInModel *preset = findBuiltInVlmModel(fileName);
        if (!preset || !preset->mmprojFileName || !preset->mmprojDownloadUrl) {
            m_needDownloadMmproj = false;
            beginLaunch();
            return;
        }
        const QString targetPath = modelsDir() + QLatin1Char('/') + QString::fromLatin1(preset->mmprojFileName);
        const QString mmprojUrl = m_mmprojUrlOverride.isEmpty()
                                      ? QString::fromUtf8(preset->mmprojDownloadUrl)
                                      : m_mmprojUrlOverride;
        setState(State::Downloading,
                 QStringLiteral("正在下载视觉投影权重 (%1 mmproj)…").arg(QString::fromUtf8(preset->displayName)),
                 QStringLiteral("Downloading vision projector (%1 mmproj)...").arg(QString::fromUtf8(preset->displayName)));
        if (!self || m_state != State::Downloading || m_downloadCancelled)
            return;
        beginDownloadFile(QStringLiteral("mmproj"), mmprojUrl, targetPath);
        return;
    }

    beginLaunch();
}

void LocalModelServer::beginDownloadFile(const QString &stage, const QString &url, const QString &targetPath)
{
    m_downloadStage = stage;
    m_downloadOriginUrl = url;
    m_downloadUrl = url;
    m_downloadTargetPath = targetPath;
    m_downloadPartialPath = targetPath + QStringLiteral(".partial");
    m_downloadRedirects = 0;
    m_downloadRetried416 = false;
    m_downloadCancelled = false;

    const QString parentDir = QFileInfo(targetPath).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        failWithError(
            QStringLiteral("无法创建目录: %1").arg(parentDir),
            QStringLiteral("Failed to create directory: %1").arg(parentDir));
        return;
    }

    emit logLine(QStringLiteral("[LocalModel] 开始下载 (%1): %2").arg(stage, url));
    startDownloadAttempt();
}

void LocalModelServer::startDownloadAttempt()
{
    if (m_downloadFile.isOpen())
        m_downloadFile.close();

    m_downloadIdleTimedOut = false;
    m_downloadDiskError.clear();
    m_downloadProtocolError.clear();
    m_downloadBytesWritten = 0;
    m_downloadTotalBytes = -1;

    const QFileInfo partialInfo(m_downloadPartialPath);
    m_downloadResumeOffset = (partialInfo.exists() && partialInfo.isFile() && partialInfo.size() > 0)
                                 ? partialInfo.size()
                                 : 0;
    m_downloadBaseOffset = 0;
    m_downloadFile.setFileName(m_downloadPartialPath);

    m_downloadNam.setProxy(m_downloadProxyDisabledForTest ? QNetworkProxy(QNetworkProxy::NoProxy)
                                                          : QNetworkProxy(QNetworkProxy::DefaultProxy));

    QNetworkRequest req{QUrl(m_downloadUrl)};
    // Use ManualRedirectPolicy so each hop gets a clean QNetworkReply and Qt 6 cannot bleed 302 Content-Length into the final 200 OK reply.
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("anonGameTools/1.0"));
    req.setRawHeader("Accept-Encoding", "identity");
    if (m_downloadResumeOffset > 0) {
        req.setRawHeader("Range", QByteArray("bytes=") + QByteArray::number(m_downloadResumeOffset) + "-");
    }

    QNetworkReply *reply = m_downloadNam.get(req);
    reply->setReadBufferSize(4 * 1024 * 1024);
    m_downloadReply = reply;
    connect(reply, &QNetworkReply::readyRead, this, &LocalModelServer::onDownloadReadyRead);
    connect(reply, &QNetworkReply::downloadProgress, this, &LocalModelServer::onDownloadProgressReply);
    connect(reply, &QNetworkReply::finished, this, &LocalModelServer::onDownloadFinished);

    m_downloadIdleTimer.start(m_downloadIdleTimeoutMs);
}

void LocalModelServer::drainDownloadReply(QNetworkReply *reply)
{
    if (!reply || isRedirecting(reply))
        return;

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 0 && status != 200 && status != 206) {
        // 丢弃错误页正文，绝不污染 .partial
        while (reply->bytesAvailable() > 0)
            reply->read(65536);
        return;
    }

    if (!m_downloadFile.isOpen()) {
        QIODevice::OpenMode mode = QIODevice::WriteOnly | QIODevice::Truncate;
        if (status == 206) {
            const QByteArray rawRange = reply->rawHeader("Content-Range");
            const ParsedContentRange cr = parseContentRange(rawRange);
            if (!cr.valid || cr.start != m_downloadResumeOffset) {
                m_downloadProtocolError = QStringLiteral("Invalid or mismatched Content-Range header (expected offset %1, got '%2')")
                                              .arg(m_downloadResumeOffset)
                                              .arg(QString::fromLatin1(rawRange));
                reply->abort();
                return;
            }
            m_downloadBaseOffset = m_downloadResumeOffset;
            mode = (m_downloadResumeOffset > 0)
                       ? (QIODevice::WriteOnly | QIODevice::Append)
                       : (QIODevice::WriteOnly | QIODevice::Truncate);
            if (cr.total > 0) {
                m_downloadTotalBytes = cr.total;
            } else {
                const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
                if (cl.isValid() && cl.toLongLong() > 0)
                    m_downloadTotalBytes = m_downloadBaseOffset + cl.toLongLong();
                else
                    m_downloadTotalBytes = cr.end + 1;
            }
        } else {
            m_downloadBaseOffset = 0;
            mode = QIODevice::WriteOnly | QIODevice::Truncate;
            const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
            if (cl.isValid() && cl.toLongLong() > 0)
                m_downloadTotalBytes = cl.toLongLong();
        }

        if (!m_downloadFile.open(mode)) {
            m_downloadDiskError = m_downloadFile.errorString();
            reply->abort();
            return;
        }
    }

    while (reply->bytesAvailable() > 0) {
        const QByteArray chunk = reply->read(65536);
        if (chunk.isEmpty())
            break;
        const qint64 written = m_downloadFile.write(chunk);
        if (written != chunk.size()) {
            m_downloadDiskError = m_downloadFile.errorString();
            reply->abort();
            return;
        }
        m_downloadBytesWritten += written;
    }

    emit downloadProgress(m_downloadStage, m_downloadBaseOffset + m_downloadBytesWritten, m_downloadTotalBytes);
}

void LocalModelServer::onDownloadReadyRead()
{
    auto *reply = qobject_cast<QNetworkReply *>(sender());
    if (!reply || reply != m_downloadReply || m_downloadCancelled)
        return;

    m_downloadIdleTimer.start(m_downloadIdleTimeoutMs);
    drainDownloadReply(reply);
}

void LocalModelServer::onDownloadProgressReply(qint64 /*bytesReceived*/, qint64 bytesTotal)
{
    auto *reply = qobject_cast<QNetworkReply *>(sender());
    if (!reply || reply != m_downloadReply || m_downloadCancelled || isRedirecting(reply))
        return;

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 200 && status != 206)
        return;

    if (status == 206) {
        const ParsedContentRange cr = parseContentRange(reply->rawHeader("Content-Range"));
        if (cr.valid && cr.start == m_downloadResumeOffset) {
            if (cr.total > 0)
                m_downloadTotalBytes = cr.total;
            else if (bytesTotal > 0)
                m_downloadTotalBytes = m_downloadResumeOffset + bytesTotal;
            else
                m_downloadTotalBytes = cr.end + 1;
        }
    } else {
        const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
        if (cl.isValid() && cl.toLongLong() > 0)
            m_downloadTotalBytes = cl.toLongLong();
        else if (bytesTotal > 0)
            m_downloadTotalBytes = bytesTotal;
    }
}

void LocalModelServer::onDownloadIdleTimeout()
{
    if (!m_downloadReply || m_downloadCancelled)
        return;

    m_downloadIdleTimedOut = true;
    m_downloadReply->abort();
}

void LocalModelServer::onDownloadFinished()
{
    auto *reply = qobject_cast<QNetworkReply *>(sender());
    if (!reply)
        return;
    if (reply != m_downloadReply) {
        reply->deleteLater();
        return;
    }

    QPointer<LocalModelServer> self(this);
    m_downloadIdleTimer.stop();
    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    const QString finalUrl = reply->url().toString();

    const QUrl redirectTarget = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
    const QUrl currentUrl = reply->url();

    if (!m_downloadCancelled && m_downloadDiskError.isEmpty() && m_downloadProtocolError.isEmpty()
        && !m_downloadIdleTimedOut
        && (netErr == QNetworkReply::NoError || netErr == QNetworkReply::RemoteHostClosedError)
        && (httpStatus == 0 || httpStatus == 200 || httpStatus == 206)) {
        drainDownloadReply(reply);
        if (!self || m_downloadReply != reply)
            return;
        if (httpStatus == 200) {
            const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
            if (cl.isValid() && cl.toLongLong() > 0)
                m_downloadTotalBytes = cl.toLongLong();
        }
    }

    m_downloadReply = nullptr;
    reply->deleteLater();

    if (!m_downloadCancelled && !m_downloadIdleTimedOut
        && (httpStatus == 301 || httpStatus == 302 || httpStatus == 303 || httpStatus == 307 || httpStatus == 308)
        && redirectTarget.isValid()) {
        if (m_downloadFile.isOpen())
            m_downloadFile.close();
        const QUrl nextUrl = currentUrl.resolved(redirectTarget);
        const QString nextScheme = nextUrl.scheme().toLower();
        const QString originScheme = QUrl(m_downloadOriginUrl).scheme().toLower();
        const QString curScheme = currentUrl.scheme().toLower();
        const bool allowedScheme = (nextScheme == QLatin1String("http") || nextScheme == QLatin1String("https"));
        const bool downgraded = (originScheme == QLatin1String("https") || curScheme == QLatin1String("https"))
                                && nextScheme != QLatin1String("https");
        if (!nextUrl.isValid() || !allowedScheme || downgraded || m_downloadRedirects >= 10) {
            failWithError(
                QStringLiteral("下载重定向被拒绝或次数过多: %1").arg(nextUrl.toString()),
                QStringLiteral("Download redirect rejected or exceeded max hops: %1").arg(nextUrl.toString()));
            return;
        }
        ++m_downloadRedirects;
        m_downloadUrl = nextUrl.toString();
        if (!self || m_downloadCancelled || m_state != State::Downloading)
            return;
        startDownloadAttempt();
        return;
    }

    if (m_downloadCancelled) {
        if (m_downloadFile.isOpen()) {
            m_downloadFile.flush();
            m_downloadFile.close();
        }
        return;
    }

    if (!m_downloadProtocolError.isEmpty()) {
        if (m_downloadFile.isOpen())
            m_downloadFile.close();
        failWithError(
            QStringLiteral("断点续传响应校验失败（已拒绝污染缓存）: %1").arg(m_downloadProtocolError),
            QStringLiteral("Download resume validation failed: %1").arg(m_downloadProtocolError));
        return;
    }

    if (!m_downloadDiskError.isEmpty()) {
        if (m_downloadFile.isOpen())
            m_downloadFile.close();
        failWithError(
            QStringLiteral("写入下载文件失败: %1").arg(m_downloadDiskError),
            QStringLiteral("Failed to write downloaded file: %1").arg(m_downloadDiskError));
        return;
    }

    if (m_downloadIdleTimedOut) {
        if (m_downloadFile.isOpen()) {
            m_downloadFile.flush();
            m_downloadFile.close();
        }
        failWithError(
            QStringLiteral("下载超时（无数据响应），请检查网络或「设置 → 通用 → 网络」代理: %1").arg(finalUrl),
            QStringLiteral("Download timed out (idle); check network or proxy in Settings -> General -> Network: %1").arg(finalUrl));
        return;
    }

    // HTTP 416：断点位置超出服务端文件范围 → 删掉 .partial 从 0 重试一次
    if (httpStatus == 416 && !m_downloadRetried416) {
        if (m_downloadFile.isOpen())
            m_downloadFile.close();
        QFile::remove(m_downloadPartialPath);
        m_downloadRetried416 = true;
        emit logLine(QStringLiteral("[LocalModel] 服务端返回 HTTP 416，清理续传缓存并从头重试下载"));
        if (!self || m_downloadCancelled || m_state != State::Downloading)
            return;
        startDownloadAttempt();
        return;
    }

    if (netErr != QNetworkReply::NoError || (httpStatus != 0 && httpStatus != 200 && httpStatus != 206)) {
        if (m_downloadFile.isOpen()) {
            m_downloadFile.flush();
            m_downloadFile.close();
        }
        // HTTP 4xx（非已重试的 416）删除 .partial；网络中断/5xx 保留 .partial 以便续传
        if (httpStatus >= 400 && httpStatus < 500) {
            QFile::remove(m_downloadPartialPath);
        }
        const QString codePart = httpStatus > 0
                                     ? QStringLiteral("HTTP %1").arg(httpStatus)
                                     : netErrStr;
        failWithError(
            QStringLiteral("下载失败 (%1)，请检查「设置 → 通用 → 网络」代理: %2").arg(codePart, finalUrl),
            QStringLiteral("Download failed (%1); check proxy in Settings -> General -> Network: %2").arg(codePart, finalUrl));
        return;
    }

    // 正常完成前必须校验文件非空且长度完整，绝不提交 0 字节或截断文件
    if (!m_downloadFile.isOpen()) {
        failWithError(
            QStringLiteral("下载响应为空，未写入有效文件: %1").arg(finalUrl),
            QStringLiteral("Downloaded response was empty (0 bytes): %1").arg(finalUrl));
        return;
    }
    if (!m_downloadFile.flush()) {
        const QString err = m_downloadFile.errorString();
        m_downloadFile.close();
        failWithError(
            QStringLiteral("刷新下载缓存到磁盘失败: %1").arg(err),
            QStringLiteral("Failed to flush downloaded file to disk: %1").arg(err));
        return;
    }
    m_downloadFile.close();

    const qint64 partialSize = QFileInfo(m_downloadPartialPath).size();
    if (partialSize <= 0) {
        QFile::remove(m_downloadPartialPath);
        failWithError(
            QStringLiteral("下载文件为空（0 字节），已取消提交: %1").arg(finalUrl),
            QStringLiteral("Downloaded file is empty (0 bytes): %1").arg(finalUrl));
        return;
    }
    if (m_downloadTotalBytes > 0 && partialSize != m_downloadTotalBytes) {
        if (partialSize > m_downloadTotalBytes)
            QFile::remove(m_downloadPartialPath);
        failWithError(
            QStringLiteral("下载文件不完整（已收到 %1 / %2 字节），已保留断点缓存可重试")
                .arg(partialSize)
                .arg(m_downloadTotalBytes),
            QStringLiteral("Downloaded file is truncated (%1 / %2 bytes); partial cache kept for resume")
                .arg(partialSize)
                .arg(m_downloadTotalBytes));
        return;
    }

    const QString expectedSha = expectedSha256ForDownload(
        m_downloadStage, m_downloadOriginUrl, m_activeConfig.local_model_path);
    if (!expectedSha.isEmpty()) {
        const QString actualSha = computeFileSha256(m_downloadPartialPath);
        if (actualSha.isEmpty() || actualSha.compare(expectedSha, Qt::CaseInsensitive) != 0) {
            QFile::remove(m_downloadPartialPath);
            QFile::remove(m_downloadTargetPath);
            const bool isRuntime = (m_downloadStage == QStringLiteral("runtime"));
            failWithError(
                isRuntime
                    ? QStringLiteral("推理程序压缩包 SHA-256 校验失败（预期 %1，实际 %2），已删除并中止安装")
                          .arg(expectedSha, actualSha.isEmpty() ? QStringLiteral("<unreadable>") : actualSha)
                    : QStringLiteral("模型文件 SHA-256 校验失败（预期 %1，实际 %2），已删除并中止提交")
                          .arg(expectedSha, actualSha.isEmpty() ? QStringLiteral("<unreadable>") : actualSha),
                isRuntime
                    ? QStringLiteral("Runtime archive failed SHA-256 verification (expected %1, got %2); deleted and aborted")
                          .arg(expectedSha, actualSha.isEmpty() ? QStringLiteral("<unreadable>") : actualSha)
                    : QStringLiteral("Model file failed SHA-256 verification (expected %1, got %2); deleted and aborted")
                          .arg(expectedSha, actualSha.isEmpty() ? QStringLiteral("<unreadable>") : actualSha));
            return;
        }
    }

    QString replaceErr;
    if (!atomicReplaceFile(m_downloadPartialPath, m_downloadTargetPath, &replaceErr)) {
        failWithError(
            QStringLiteral("提交下载文件失败: %1").arg(replaceErr),
            QStringLiteral("Failed to commit downloaded file: %1").arg(replaceErr));
        return;
    }

    const qint64 finalSize = QFileInfo(m_downloadTargetPath).size();
    emit downloadProgress(m_downloadStage, finalSize, finalSize);
    emit logLine(QStringLiteral("[LocalModel] 下载完成 (%1): %2 (%3 bytes)")
                     .arg(m_downloadStage, m_downloadTargetPath)
                     .arg(finalSize));
    if (!self || m_downloadCancelled || m_state != State::Downloading)
        return;

    if (m_downloadStage == QStringLiteral("runtime")) {
        QString errZh;
        QString errEn;
        if (!installRuntimeFromZip(m_downloadTargetPath, &errZh, &errEn)) {
            QFile::remove(m_downloadTargetPath);
            failWithError(errZh, errEn);
            return;
        }
        QFile::remove(m_downloadTargetPath);
        m_needDownloadRuntime = false;
    } else if (m_downloadStage == QStringLiteral("model")) {
        m_needDownloadModel = false;
    } else if (m_downloadStage == QStringLiteral("mmproj")) {
        m_needDownloadMmproj = false;
    }

    startNextDownloadStage();
}

QString LocalModelServer::expectedSha256ForDownload(const QString &stage,
                                                    const QString &originUrl,
                                                    const QString &modelPath) const
{
    if (stage == QStringLiteral("runtime")) {
        if (!m_runtimeSha256OverrideForTest.isEmpty()) {
            return (originUrl == m_runtimeUrl) ? m_runtimeSha256OverrideForTest : QString();
        }
        if (originUrl == QLatin1String(kDefaultRuntimeUrl)) {
            return QString::fromLatin1(kDefaultRuntimeSha256);
        }
        return {};
    }
    if (stage == QStringLiteral("model")) {
        if (!m_modelSha256OverrideForTest.isEmpty()) {
            return (m_modelUrlOverride.isEmpty() || originUrl == m_modelUrlOverride)
                       ? m_modelSha256OverrideForTest
                       : QString();
        }
        const QString fileName = normalizeModelFileName(modelPath);
        if (const BuiltInModel *preset = findAnyBuiltInModel(fileName);
            preset && preset->expectedSha256 && originUrl == QLatin1String(preset->downloadUrl)) {
            return QString::fromLatin1(preset->expectedSha256);
        }
        return {};
    }
    if (stage == QStringLiteral("mmproj")) {
        if (!m_mmprojSha256OverrideForTest.isEmpty()) {
            return (m_mmprojUrlOverride.isEmpty() || originUrl == m_mmprojUrlOverride)
                       ? m_mmprojSha256OverrideForTest
                       : QString();
        }
        const QString fileName = normalizeModelFileName(modelPath);
        if (const BuiltInModel *preset = findAnyBuiltInModel(fileName);
            preset && preset->mmprojExpectedSha256 && preset->mmprojDownloadUrl
            && originUrl == QLatin1String(preset->mmprojDownloadUrl)) {
            return QString::fromLatin1(preset->mmprojExpectedSha256);
        }
        return {};
    }
    return {};
}

bool LocalModelServer::installRuntimeFromZip(const QString &zipPath, QString *errZh, QString *errEn)
{
    const QString stagingDir = baseDir() + QStringLiteral("/llama-server.staging");
    QDir(stagingDir).removeRecursively();
    if (!QDir().mkpath(stagingDir)) {
        if (errZh) *errZh = QStringLiteral("无法创建运行时解压临时目录");
        if (errEn) *errEn = QStringLiteral("Failed to create temporary runtime extraction directory");
        return false;
    }

    QString extractErr;
    if (!agt::archive::extractFile(zipPath, stagingDir, &extractErr)) {
        QDir(stagingDir).removeRecursively();
        if (errZh) *errZh = QStringLiteral("解压推理程序压缩包失败: %1").arg(extractErr);
        if (errEn) *errEn = QStringLiteral("Failed to extract runtime archive: %1").arg(extractErr);
        return false;
    }

    QString foundExe;
    {
        QDirIterator it(stagingDir, QStringList{QStringLiteral("llama-server.exe")}, QDir::Files, QDirIterator::Subdirectories);
        if (it.hasNext())
            foundExe = it.next();
    }

    if (foundExe.isEmpty()) {
        QDir(stagingDir).removeRecursively();
        if (errZh) *errZh = QStringLiteral("压缩包中未找到 llama-server.exe");
        if (errEn) *errEn = QStringLiteral("llama-server.exe was not found in the runtime archive");
        return false;
    }

    const QString sourceDir = QDir::cleanPath(QFileInfo(foundExe).absolutePath());
    const QString targetDir = QDir::cleanPath(runtimeDir());
    const QString backupDir = QDir::cleanPath(baseDir() + QStringLiteral("/llama-server.old"));
    QDir().mkpath(baseDir());

    bool movedExistingToBackup = false;
    if (QDir(targetDir).exists()) {
        if (QDir(backupDir).exists() && !QDir(backupDir).removeRecursively()) {
            QDir(stagingDir).removeRecursively();
            if (errZh) *errZh = QStringLiteral("无法清理旧运行时备份目录: %1").arg(backupDir);
            if (errEn) *errEn = QStringLiteral("Failed to remove stale runtime backup directory: %1").arg(backupDir);
            return false;
        }
        if (!QDir().rename(targetDir, backupDir)) {
            QDir(stagingDir).removeRecursively();
            if (errZh) *errZh = QStringLiteral("无法替换现有推理程序目录（可能正被占用）: %1").arg(targetDir);
            if (errEn) *errEn = QStringLiteral("Failed to move existing runtime directory aside (may be in use): %1").arg(targetDir);
            return false;
        }
        movedExistingToBackup = true;
    }

    if (!QDir().rename(sourceDir, targetDir)) {
        if (movedExistingToBackup)
            QDir().rename(backupDir, targetDir);
        QDir(stagingDir).removeRecursively();
        if (errZh) *errZh = QStringLiteral("部署推理程序目录失败: 无法移动到 %1").arg(targetDir);
        if (errEn) *errEn = QStringLiteral("Failed to install runtime directory: cannot move into %1").arg(targetDir);
        return false;
    }

    if (!QFileInfo::exists(runtimeExePath())) {
        QDir(targetDir).removeRecursively();
        if (movedExistingToBackup)
            QDir().rename(backupDir, targetDir);
        QDir(stagingDir).removeRecursively();
        if (errZh) *errZh = QStringLiteral("部署完成后未找到 llama-server.exe");
        if (errEn) *errEn = QStringLiteral("llama-server.exe missing after installation");
        return false;
    }

    if (movedExistingToBackup)
        QDir(backupDir).removeRecursively();
    // 若 zip 含嵌套顶层目录，清理残余 staging 壳目录
    if (QDir(stagingDir).exists())
        QDir(stagingDir).removeRecursively();
    return true;
}
