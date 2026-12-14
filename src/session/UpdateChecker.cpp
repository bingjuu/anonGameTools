#include "session/UpdateChecker.h"
#include "session/UpdateApplyHelper.h"
#include "foundation/ProcessSupervisor.h"
#include "net/HttpTransport.h"
#include "AppVersion.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <windows.h>


namespace {
bool validMetadata(const QJsonObject &meta)
{
    static const QRegularExpression asset(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]*\\.zip$"));
    static const QRegularExpression setupAsset(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]*\\.exe$"));
    static const QRegularExpression digest(QStringLiteral("^[A-Fa-f0-9]{64}$"));
    const bool hasSetupAsset = meta.contains(QStringLiteral("setupAsset"));
    const bool hasSetupSha = meta.contains(QStringLiteral("setupSha256"));
    if (hasSetupAsset || hasSetupSha) {
        if (!hasSetupAsset || !hasSetupSha)
            return false;
        if (!setupAsset.match(meta.value(QStringLiteral("setupAsset")).toString()).hasMatch()
            || !digest.match(meta.value(QStringLiteral("setupSha256")).toString()).hasMatch())
            return false;
    }
    return UpdateChecker::compareVersions(meta.value("version").toString(), "0.0.0") != -2
        && asset.match(meta.value("asset").toString()).hasMatch()
        && digest.match(meta.value("sha256").toString()).hasMatch()
        && meta.value("notes").isString();
}
// 安装版：HKCU 卸载项（Inno 的 {AppId}_is1）存在且其安装目录就是程序目录；否则是便携版，走 zip 更新。
// 用 RegGetValueW 只读：QSettings 读注册表也会把不存在的键建出来
bool installedCopy()
{
    const auto key = qEnvironmentVariable("UNITYTOOLS_UNINSTALL_KEY",
        QStringLiteral("Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{50D1B566-9D69-473B-96F8-51DDE8770DA6}_is1")).toStdWString();
    QString location;
    for (const wchar_t *name : {L"InstallLocation", L"Inno Setup: App Path"}) {
        DWORD size = 0;
        if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS) continue;
        std::wstring value(size / sizeof(wchar_t), L'\0');
        if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, value.data(), &size) == ERROR_SUCCESS) { location = QString::fromWCharArray(value.c_str()); break; }
    }
    return !location.isEmpty()
        && QDir::cleanPath(QDir::fromNativeSeparators(location)).compare(QDir::cleanPath(QCoreApplication::applicationDirPath()), Qt::CaseInsensitive) == 0;
}
}

UpdateChecker::UpdateChecker(QObject *parent)
    : QObject(parent),
      m_baseUrl(qEnvironmentVariable("UNITYTOOLS_UPDATE_BASE_URL", QStringLiteral("https://github.com/bingjuu/anonGameTools"))) {}
UpdateChecker::~UpdateChecker()
{
    ++m_generation;
    if (m_reply) { disconnect(m_reply, nullptr, this, nullptr); m_reply->abort(); }
    if (m_helperProcess) { disconnect(m_helperProcess, nullptr, this, nullptr); m_helperProcess->stopSync(3000); }
    cleanWorkspace();
}
void UpdateChecker::setBaseUrl(const QString &baseUrl) { if (!m_busy) m_baseUrl = baseUrl; }
int UpdateChecker::compareVersions(const QString &remote, const QString &current)
{
    static const QRegularExpression format(QStringLiteral("^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$"));
    if (!format.match(remote).hasMatch() || !format.match(current).hasMatch()) return -2;
    const auto left = remote.split('.'), right = current.split('.');
    for (int i = 0; i < 3; ++i) {
        if (left[i].size() != right[i].size()) return left[i].size() > right[i].size() ? 1 : -1;
        const int order = left[i].compare(right[i]);
        if (order) return order > 0 ? 1 : -1;
    }
    return 0;
}
bool UpdateChecker::verifySha256(const QString &filePath, const QString &expectedHex)
{
    QFile file(filePath); if (!file.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return hash.addData(&file) && QString::fromLatin1(hash.result().toHex()).compare(expectedHex, Qt::CaseInsensitive) == 0;
}
QNetworkReply *UpdateChecker::get(const QString &url, int timeoutMs)
{
    if (!m_network) m_network = std::make_unique<agt::net::AsyncHttpClient>();
    QNetworkRequest request{QUrl(url)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(timeoutMs);
    request.setRawHeader("User-Agent", "anonGameTools/" + QByteArray(kAppVersion));
    return m_network->get(request);
}
void UpdateChecker::checkForUpdates()
{
    if (m_busy) return;
    m_busy = true;
    auto *reply = get(m_baseUrl + "/releases/latest/download/latest.json", 15000); m_reply = reply;
    const auto generation = ++m_generation;
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation] {
        if (generation != m_generation) { reply->deleteLater(); return; }
        handleCheckReply(reply);
    });
}
void UpdateChecker::handleCheckReply(QNetworkReply *reply)
{
    const auto bytes = reply->readAll(); const auto error = reply->error(); const auto reason = reply->errorString();
    reply->deleteLater(); m_reply = nullptr; m_busy = false;
    if (error != QNetworkReply::NoError) { emit checkFailed(reason); return; }
    QJsonParseError parse; const auto doc = QJsonDocument::fromJson(bytes, &parse); const auto meta = doc.object();
    if (parse.error != QJsonParseError::NoError || !doc.isObject() || !validMetadata(meta)) { emit checkFailed("invalid-update-metadata"); return; }
    if (compareVersions(meta.value("version").toString(), QString::fromLatin1(kAppVersion)) > 0) emit updateAvailable(meta);
    else emit upToDate();
}
void UpdateChecker::cleanWorkspace() { m_workspace.reset(); m_downloadFile.clear(); m_stagedDir.clear(); }
void UpdateChecker::finishFailure(const QString &reason) { m_busy = false; m_reply = nullptr; cleanWorkspace(); emit failed(reason); }
void UpdateChecker::downloadAndPrepare(const QJsonObject &meta)
{
    if (m_busy) return;
    if (!validMetadata(meta)) { emit failed("invalid-update-metadata"); return; }
    cleanWorkspace(); m_workspace = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/UnityTools-update-XXXXXX");
    if (!m_workspace->isValid()) { finishFailure("update-workspace-create-failed"); return; }
    m_setup = installedCopy(); // 安装版下载 setup 并静默覆盖安装，「应用和功能」里的版本号才会跟着变
    if (m_setup && (!meta.contains(QStringLiteral("setupAsset")) || !meta.contains(QStringLiteral("setupSha256")))) {
        finishFailure("invalid-update-metadata");
        return;
    }
    m_downloadFile = m_workspace->filePath(m_setup ? "setup.exe" : "update.zip");
    m_pendingSha = meta.value(m_setup ? "setupSha256" : "sha256").toString(); m_busy = true;
    auto *reply = get(m_baseUrl + "/releases/download/v" + meta.value("version").toString() + "/" + meta.value(m_setup ? "setupAsset" : "asset").toString(), 180000); m_reply = reply;
    const auto generation = ++m_generation;
    auto *file = new QFile(m_downloadFile, reply);
    if (!file->open(QIODevice::WriteOnly)) { reply->abort(); reply->deleteLater(); finishFailure("update-download-open-failed"); return; }
    auto writtenBytes = std::make_shared<qint64>(0);
    auto drain = [this, reply, file, generation, writtenBytes] {
        const auto bytes = reply->readAll();
        if (bytes.isEmpty()) return;
        if (file->write(bytes) != bytes.size()) { reply->setProperty("writeFailed", true); reply->abort(); return; }
        *writtenBytes += bytes.size();
        if (generation == m_generation) {
            const QVariant lenVar = reply->header(QNetworkRequest::ContentLengthHeader);
            const qint64 total = (lenVar.isValid() && lenVar.toLongLong() > 0) ? lenVar.toLongLong() : -1;
            emit downloadProgress(*writtenBytes, total);
        }
    };
    connect(reply, &QNetworkReply::readyRead, this, [this, generation, drain] { if (generation == m_generation) drain(); });
    connect(reply, &QNetworkReply::downloadProgress, this, [this, generation, writtenBytes](qint64 recv, qint64 total) {
        if (generation != m_generation) return;
        if (recv < *writtenBytes) recv = *writtenBytes;
        emit downloadProgress(recv, total);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, file, generation, meta, drain] {
        if (generation != m_generation) { file->close(); reply->deleteLater(); return; }
        drain();
        if (!file->flush()) reply->setProperty("writeFailed", true);
        file->close();
        handleDownloadReply(reply, meta);
    });
}
void UpdateChecker::handleDownloadReply(QNetworkReply *reply, const QJsonObject &)
{
    const auto error = reply->error(); const auto reason = reply->errorString(); const bool writeFailed = reply->property("writeFailed").toBool();
    reply->deleteLater(); m_reply = nullptr;
    if (writeFailed) { finishFailure("update-download-write-failed"); return; }
    if (error != QNetworkReply::NoError) { finishFailure(reason); return; }
    if (!verifySha256(m_downloadFile, m_pendingSha)) { finishFailure("download-sha256-mismatch"); return; }
    if (m_setup) { m_stagedDir = m_downloadFile; m_busy = false; m_ready = true; emit readyToApply(m_stagedDir); return; } // setup 无需解包
    prepareArchive();
}
void UpdateChecker::prepareArchive()
{
    emit preparing();
    const auto job = writeUpdateJob(m_workspace->path(), {{"mode", "prepare"}, {"archivePath", m_downloadFile}, {"extractPath", m_workspace->filePath("extracted")}});
    if (!job.isValid()) { finishFailure(job.error); return; }
    auto *process = new agt::proc::ManagedProcess(this); m_helperProcess = process;
    const auto generation = m_generation;
    connect(process, &agt::proc::ManagedProcess::errorOccurred, this, [this, generation](QProcess::ProcessError error, const QString &) {
        if (generation == m_generation && error == QProcess::FailedToStart) finishFailure("update-helper-start-failed");
    });
    connect(process, &agt::proc::ManagedProcess::finished, this, [this, process, generation, job](int exitCode, QProcess::ExitStatus status) {
        process->deleteLater(); if (m_helperProcess == process) m_helperProcess = nullptr;
        if (generation != m_generation || !m_busy) return;
        QFile file(job.resultPath); const auto raw = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray(); file.close(); const auto result = QJsonDocument::fromJson(raw).object();
        if (status != QProcess::NormalExit || exitCode != 0 || result.value("state") != "prepared") { finishFailure(result.value("error").toString("extract-failed")); return; }
        m_stagedDir = result.value("stagedDir").toString(); m_busy = false; m_ready = true; emit readyToApply(m_stagedDir);
    });
    agt::proc::LaunchSpec spec;
    spec.program = windowsPowerShellPath();
    spec.args = {QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                 QStringLiteral("-File"), job.helperPath, QStringLiteral("-PlanPath"), job.planPath};
    spec.hiddenWindow = true;
    process->start(spec);
}
void UpdateChecker::cancel()
{
    // 准备已完成：QProgressDialog 的 close() 会发 canceled，此时取消会销毁已就绪的更新，
    // 只能继续 apply（或什么都不做），不能回退到半更新状态
    if (m_ready) return;
    if (!m_busy && !m_workspace) return;
    ++m_generation;
    if (m_reply) { auto reply = m_reply; m_reply = nullptr; reply->abort(); }
    if (m_helperProcess) { auto process = m_helperProcess; m_helperProcess = nullptr; process->stopSync(3000); process->deleteLater(); }
    m_busy = false; cleanWorkspace(); emit cancelled();
}
bool UpdateChecker::apply(QString *error)
{
    if (m_busy || !m_workspace || m_stagedDir.isEmpty()) {
        if (error) *error = "update-not-prepared"; return false;
    }
    // 优先用更新包内的 helper（更新机制自愈：包里带修复时立即生效），缺失时回退本机版本
    const QString helperSource = !m_setup && QFileInfo::exists(m_stagedDir + "/UpdateHelper.ps1")
        ? m_stagedDir + "/UpdateHelper.ps1"
        : QCoreApplication::applicationDirPath() + "/UpdateHelper.ps1";
    const auto helper = m_workspace->filePath("UpdateHelper.ps1");
    if (!QFile::copy(helperSource, helper)) { if (error) *error = "update-helper-copy-failed"; return false; }
    auto job = writeUpdateJob(m_workspace->path(), {{"mode", m_setup ? "setup" : "apply"}, {"stagedDir", m_stagedDir}, {"installDir", QCoreApplication::applicationDirPath()},
        {"parentPid", QCoreApplication::applicationPid()}, {"parentExePath", QCoreApplication::applicationFilePath()}, {"workingDir", QDir::currentPath()}});
    job.helperPath = helper;
    if (!startUpdateJob(job, error)) return false;
    m_workspace->setAutoRemove(false); m_ready = false; return true;
}
