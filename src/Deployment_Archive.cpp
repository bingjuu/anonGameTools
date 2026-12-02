#include "Deployment.h"
#include "DeploymentInternal.h"

#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTimer>
#include <QUrl>
#include <memory>

namespace deployment {
namespace detail {

// 固定用 System32 的 bsdtar（支持 zip）；裸 "tar" 会因 PATH 命中 GNU tar 而无法解 zip；out 收标准输出（列条目用）
static bool runTar(const QStringList &args, QString *out, QString *err)
{
    const QString tarExe = QFile::exists("C:/Windows/System32/tar.exe")
                               ? "C:/Windows/System32/tar.exe" : "tar";
    QProcess process;
    process.start(tarExe, args);
    if (!process.waitForStarted(10000)) {
        if (err) *err = text("无法启动 tar（Windows 10 自带），请检查系统环境", "Could not start tar (built into Windows 10); check the system setup");
        return false;
    }
    if (!process.waitForFinished(120000)) {
        process.kill();
        process.waitForFinished(5000);
        if (err) *err = text("解压超时（120s）", "Unpacking timed out (120 s)");
        return false;
    }
    if (process.exitCode() != 0) {
        if (err) *err = text("解压失败: %1", "Unpacking failed: %1").arg(QString::fromLocal8Bit(process.readAllStandardError().left(200)));
        return false;
    }
    if (out) *out = QString::fromLocal8Bit(process.readAllStandardOutput());
    return true;
}

bool listAndVerifyZipEntries(const QString &zipPath, QStringList *safeRelPaths, QString *err)
{
    if (safeRelPaths)
        safeRelPaths->clear();
    QString listing;
    if (!runTar({QStringLiteral("-tf"), QDir::toNativeSeparators(zipPath)}, &listing, err))
        return false;
    const QStringList lines = listing.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString entry : lines) {
        if (entry.endsWith(QLatin1Char('\r')))
            entry.chop(1);
        if (entry.isEmpty())
            continue;
        if (!isSafeArchiveEntry(entry)) {
            if (err) {
                *err = text("压缩包包含不安全路径（已拒绝解压）: %1",
                            "Archive contains an unsafe entry path (extraction rejected): %1")
                           .arg(entry);
            }
            return false;
        }
        if (safeRelPaths) {
            QString clean = entry;
            while (clean.startsWith(QLatin1String("./")))
                clean.remove(0, 2);
            if (!clean.isEmpty() && clean != QLatin1String("."))
                safeRelPaths->append(clean);
        }
    }
    return true;
}

// 解压进游戏目录：先完成 Zip-Slip 安全预检，再按 zip 条目登记备份（会被覆盖的原文件存档，新建的记为本工具安装），再解压
bool extractIntoGame(const QString &zipPath, const QString &gameDir, QString *err)
{
    QStringList relEntries;
    if (!listAndVerifyZipEntries(zipPath, &relEntries, err))
        return false;
    QStringList paths;
    paths.reserve(relEntries.size());
    for (const QString &name : relEntries)
        paths << gameDir + QLatin1Char('/') + name;
    return backupPaths(gameDir, paths, err) && extractZip(zipPath, gameDir, err);
}

bool downloadToBytes(const QString &url, QByteArray *out, int *httpStatus, QString *err, int timeoutMs)
{
    if (httpStatus) *httpStatus = 0;
    if (out) out->clear();
    QNetworkAccessManager nam;
    QNetworkRequest req((QUrl(url)));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    std::unique_ptr<QNetworkReply> reply(nam.get(req)); // 请求作用域 RAII：reply 先于 nam 析构
    QEventLoop loop;
    bool timedOut = false;
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(timeoutMs, &loop, [&] {
        timedOut = true;
        reply->abort();
    });
    if (!reply->isFinished())
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    const QVariant statusAttr = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const int status = statusAttr.isValid() ? statusAttr.toInt() : 0;
    if (httpStatus) *httpStatus = status;
    if (timedOut || reply->error() != QNetworkReply::NoError || status >= 400) {
        if (err) {
            *err = timedOut ? text("下载超时（%1s）", "Download timed out (%1 s)").arg(timeoutMs / 1000)
                            : reply->errorString();
        }
        return false;
    }
    if (out) *out = reply->readAll();
    return true;
}

bool isValidDllZip(const QByteArray &data)
{
    if (data.size() < 30) return false;
    if (data[0] != 'P' || data[1] != 'K' || data[2] != '\x03' || data[3] != '\x04') return false;
    QTemporaryFile tmp(QDir::tempPath() + QStringLiteral("/unitytools-zip-XXXXXX.zip"));
    if (!tmp.open()) return false;
    if (tmp.write(data) != data.size() || !tmp.flush()) return false;
    const QString tempPath = tmp.fileName();
    tmp.close(); // 释放文件句柄后再交由 tar.exe 读取
    QString listing;
    if (!runTar({QStringLiteral("-tf"), QDir::toNativeSeparators(tempPath)}, &listing, nullptr)) return false;
    for (const QString &line : listing.split('\n', Qt::SkipEmptyParts)) {
        if (line.trimmed().endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive))
            return true;
    }
    return false;
}

// 本地 vendor 优先 → 官方直链下载，下载件按原文件名缓存进 vendor（下次启动直接命中），返回最终可用的文件路径
bool obtainZip(const QString &vendorPrefix, const QString &directUrl,
               QString *zipOut, QString *err, const QString &suffix)
{
    QString zip = findVendorZip(vendorPrefix, suffix);
    if (!zip.isEmpty()) { *zipOut = zip; return true; }
    const QDir vendor = vendorDir();
    QDir().mkpath(vendor.absolutePath());
    const QString dest = vendor.filePath(QUrl(directUrl).fileName());
    if (!downloadFileSync(directUrl, dest, err)) {
        if (err) *err = text("本地 vendor 未找到 %1，且官方地址下载失败（可配置代理后重试）: %2",
                              "%1 is not in the local vendor folder and the official download failed (set up a proxy and retry): %2").arg(vendorPrefix, *err);
        return false;
    }
    *zipOut = dest;
    return true;
}

// 识别是否为 UnityDoorstop 代理 DLL（先查 Win32 VERSIONINFO，再按有界分块流式扫描 ASCII / UTF-16LE "doorstop"）
bool isDoorstopDll(const QString &path)
{
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) return false;
    for (const char *field : {"ProductName", "FileDescription", "InternalName", "OriginalFilename"}) {
        if (versionString(path, QLatin1String(field)).contains(QStringLiteral("doorstop"), Qt::CaseInsensitive))
            return true;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    constexpr char kNeedle[] = "doorstop";
    constexpr int kLen = 8;
    auto hasDoorstopInBuf = [&](const QByteArray &buf) -> bool {
        const char *p = buf.constData();
        const qsizetype n = buf.size();
        for (qsizetype i = 0; i + kLen <= n; ++i) {
            bool asciiHit = true;
            for (int j = 0; j < kLen; ++j) {
                const unsigned char c = static_cast<unsigned char>(p[i + j]);
                const char lc = (c >= 'A' && c <= 'Z') ? char(c + 32) : char(c);
                if (lc != kNeedle[j]) { asciiHit = false; break; }
            }
            if (asciiHit) return true;
            if (i + kLen * 2 <= n) {
                bool utf16Hit = true;
                for (int j = 0; j < kLen; ++j) {
                    const unsigned char lo = static_cast<unsigned char>(p[i + j * 2]);
                    const unsigned char hi = static_cast<unsigned char>(p[i + j * 2 + 1]);
                    const char lc = (lo >= 'A' && lo <= 'Z') ? char(lo + 32) : char(lo);
                    if (hi != 0 || lc != kNeedle[j]) { utf16Hit = false; break; }
                }
                if (utf16Hit) return true;
            }
        }
        return false;
    };
    QByteArray buf;
    char chunk[65536];
    qint64 readBytes = 0;
    while ((readBytes = f.read(chunk, sizeof(chunk))) > 0) {
        buf.append(chunk, int(readBytes));
        if (hasDoorstopInBuf(buf)) return true;
        if (buf.size() > kLen * 2)
            buf.remove(0, buf.size() - kLen * 2);
    }
    return false;
}

bool isDoorstopEnabled(const QString &gameDir)
{
    QFile f(gameDir + QStringLiteral("/doorstop_config.ini"));
    if (!f.open(QIODevice::ReadOnly)) return false;
    QString eol;
    const QStringList lines = splitIniLines(QString::fromUtf8(f.readAll()), &eol);
    const int keyLine = findIniKeyLine(lines, QStringLiteral("General"), QStringLiteral("enabled"));
    if (keyLine < 0) return false;
    const QString val = lines[keyLine].trimmed().section(QLatin1Char('='), 1)
                            .section(QLatin1Char('#'), 0, 0).section(QLatin1Char(';'), 0, 0).trimmed();
    return val.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
}

bool hasDoorstopProxy(const QString &gameDir)
{
    return isDoorstopDll(gameDir + QStringLiteral("/winhttp.dll"))
        || isDoorstopDll(gameDir + QStringLiteral("/version.dll"));
}

bool repairDoorstopEnabledOnly(const QString &gameDir, QString *err)
{
    if (!hasDoorstopProxy(gameDir)) return false;
    const QString iniPath = gameDir + QStringLiteral("/doorstop_config.ini");
    QFile f(iniPath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return false;
    QString eol;
    const QStringList lines = splitIniLines(QString::fromUtf8(f.readAll()), &eol);
    f.close();
    const int targetLine = findIniKeyLine(lines, QStringLiteral("General"), QStringLiteral("target_assembly"));
    if (targetLine < 0) return false;
    const QString targetVal = lines[targetLine].trimmed().section(QLatin1Char('='), 1)
                                  .section(QLatin1Char('#'), 0, 0).section(QLatin1Char(';'), 0, 0).trimmed();
    if (targetVal.isEmpty())
        return false;
    return setDoorstopIniValue(gameDir, QStringLiteral("General"), QStringLiteral("enabled"), QStringLiteral("true"), err);
}

// 解压 BepInEx zip：若游戏目录已有非 Doorstop 的 winhttp.dll，不覆盖它，改将 Doorstop 释放为 version.dll
bool extractBepInExIntoGame(const QString &zipPath, const QString &gameDir, QString *err)
{
    const QString existingWinhttp = gameDir + QStringLiteral("/winhttp.dll");
    if (!QFileInfo::exists(existingWinhttp) || isDoorstopDll(existingWinhttp))
        return extractIntoGame(zipPath, gameDir, err);

    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        if (err) *err = text("无法创建临时解压目录", "Could not create temporary extraction folder");
        return false;
    }
    if (!extractZip(zipPath, tmp.path(), err)) return false;

    const QString tmpWinhttp = tmp.filePath(QStringLiteral("winhttp.dll"));
    const QString tmpVersion = tmp.filePath(QStringLiteral("version.dll"));
    if (QFile::exists(tmpWinhttp)) {
        QFile::remove(tmpVersion);
        if (!QFile::rename(tmpWinhttp, tmpVersion)) {
            if (err) *err = text("无法将 Doorstop 代理改名为 version.dll", "Could not rename Doorstop proxy to version.dll");
            return false;
        }
    }

    QStringList extracted;
    listTree(tmp.path(), &extracted);
    const QDir srcRoot(tmp.path());
    QStringList backupList;
    for (const QString &srcPath : extracted) {
        const QString rel = srcRoot.relativeFilePath(srcPath);
        if (!insideGame(rel)) continue;
        const bool isDir = QFileInfo(srcPath).isDir();
        backupList << (gameDir + QLatin1Char('/') + rel + (isDir ? QStringLiteral("/") : QString()));
    }
    if (!backupPaths(gameDir, backupList, err)) return false;

    for (const QString &srcPath : extracted) {
        const QString rel = srcRoot.relativeFilePath(srcPath);
        if (!insideGame(rel)) continue;
        const QFileInfo sfi(srcPath);
        const QString dstPath = gameDir + QLatin1Char('/') + rel;
        if (sfi.isDir()) {
            if (!QDir().mkpath(dstPath)) {
                if (err) *err = text("无法创建目录 %1", "Could not create folder %1").arg(QDir::toNativeSeparators(dstPath));
                return false;
            }
            continue;
        }
        QDir().mkpath(QFileInfo(dstPath).absolutePath());
        QFile in(srcPath);
        if (!in.open(QIODevice::ReadOnly)) {
            if (err) *err = in.errorString();
            return false;
        }
        QSaveFile out(dstPath);
        const QByteArray payload = in.readAll();
        if (!out.open(QIODevice::WriteOnly) || out.write(payload) != payload.size() || !out.commit()) {
            if (err) *err = out.errorString();
            return false;
        }
    }
    return true;
}

QString trimTrailingSlashes(QString s)
{
    while (s.endsWith(QLatin1Char('/'))) s.chop(1);
    return s;
}

QString resolveCacheDir(const QString &overrideDir, const QString &subDir)
{
    if (!overrideDir.isEmpty()) return overrideDir;
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return appData.isEmpty() ? vendorDir().absoluteFilePath(subDir)
                             : (appData + QStringLiteral("/cache/") + subDir);
}

bool tryFetchValidZip(const QString &url, QByteArray *out, QString *reason)
{
    int status = 0;
    QString dlErr;
    if (!downloadToBytes(url, out, &status, &dlErr)) {
        if (reason) *reason = status > 0 ? QStringLiteral("HTTP %1").arg(status) : dlErr;
        return false;
    }
    if (!isValidDllZip(*out)) {
        out->clear();
        if (reason) *reason = QStringLiteral("corrupt or non-DLL zip");
        return false;
    }
    return true;
}

bool fetchSameMinorPatchZip(const QString &baseUrl, const UnityVersion &ver,
                            QByteArray *out, QString *matchedFile, QString *reason)
{
    QByteArray indexHtml;
    int idxStatus = 0;
    QString idxErr;
    if (!downloadToBytes(baseUrl + QLatin1Char('/'), &indexHtml, &idxStatus, &idxErr)) {
        if (reason) *reason = idxStatus > 0 ? QStringLiteral("index HTTP %1").arg(idxStatus) : idxErr;
        return false;
    }
    const QString bestFile = parseBestMinorPatchFromIndex(indexHtml, ver.major, ver.minor);
    if (bestFile.isEmpty()) {
        if (reason) *reason = QStringLiteral("no %1.%2.* entry in index").arg(ver.major).arg(ver.minor);
        return false;
    }
    if (!tryFetchValidZip(baseUrl + QLatin1Char('/') + bestFile, out, reason))
        return false;
    if (matchedFile) *matchedFile = bestFile;
    return true;
}

bool readValidCachedZip(const QStringList &candidates, QByteArray *out, QString *hitPath)
{
    for (const QString &cand : candidates) {
        QFile f(cand);
        if (!f.exists() || !f.open(QIODevice::ReadOnly)) continue;
        const QByteArray bytes = f.readAll();
        if (isValidDllZip(bytes)) {
            if (out) *out = bytes;
            if (hitPath) *hitPath = cand;
            return true;
        }
    }
    return false;
}

bool saveCacheZip(const QString &cacheRoot, const QString &cacheZip, const QByteArray &bytes)
{
    if (!QDir().mkpath(cacheRoot)) return false;
    QSaveFile out(cacheZip);
    return out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.commit();
}

QStringList splitIniLines(const QString &raw, QString *eol)
{
    *eol = (raw.contains(QStringLiteral("\r\n")) || raw.isEmpty())
               ? QStringLiteral("\r\n") : QStringLiteral("\n");
    QStringList lines = raw.split(QLatin1Char('\n'));
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    for (QString &line : lines)
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
    if (!lines.isEmpty() && lines.first().startsWith(QChar(0xFEFF)))
        lines.first().remove(0, 1);
    return lines;
}

int findIniKeyLine(const QStringList &lines, const QString &section, const QString &key,
                   int *secLineOut, int *lastSectionLineOut)
{
    int sec = -1, lastLine = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const QString trimmed = lines[i].trimmed();
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            if (sec >= 0) break;
            if (trimmed.compare(QLatin1Char('[') + section + QLatin1Char(']'), Qt::CaseInsensitive) == 0) {
                sec = i;
                lastLine = i;
            }
            continue;
        }
        if (sec >= 0) {
            if (!trimmed.isEmpty()) lastLine = i;
            if (!trimmed.startsWith(QLatin1Char('#')) && !trimmed.startsWith(QLatin1Char(';'))
                && trimmed.contains(QLatin1Char('='))
                && trimmed.section(QLatin1Char('='), 0, 0).trimmed().compare(key, Qt::CaseInsensitive) == 0) {
                if (secLineOut) *secLineOut = sec;
                if (lastSectionLineOut) *lastSectionLineOut = lastLine;
                return i;
            }
        }
    }
    if (secLineOut) *secLineOut = sec;
    if (lastSectionLineOut) *lastSectionLineOut = lastLine;
    return -1;
}

// BepInEx.cfg 的 [section] key = value：已是该值就不动文件（BepInEx 运行时按 CRLF 重写、键值两边带空格）；否则先登记还原点再改，
// 其余行与行尾原样；节存在无键 → 紧跟节头插入；无节 → 追加；没有文件 → 新建
bool setBepInExCfgValue(const QString &gameDir, const QString &sectionName, const QString &key, const QString &value, QString *err)
{
    const QString path = gameDir + "/BepInEx/config/BepInEx.cfg";
    const QString entry = key + "=" + value;
    QFile f(path);
    if (!f.exists()) {
        if (!backupPaths(gameDir, {path}, err)) return false;
        QDir().mkpath(gameDir + "/BepInEx/config");
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (err) *err = f.errorString();
            return false;
        }
        f.write(QString("[%1]\n\n%2\n").arg(sectionName, entry).toUtf8());
        return true;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = f.errorString();
        return false;
    }
    const QString raw = QString::fromUtf8(f.readAll());
    f.close();
    const QString eol = raw.contains(QStringLiteral("\r\n")) ? QStringLiteral("\r\n") : QStringLiteral("\n");
    QStringList lines = raw.split(QLatin1Char('\n'));
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    for (QString &line : lines)
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);

    // 定位节内的键（兼容 "Enabled=true" / "Enabled = false" 两种真实格式）
    int section = -1, keyLine = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const QString trimmed = lines[i].trimmed();
        if (trimmed == "[" + sectionName + "]") { section = i; continue; }
        if (section >= 0 && keyLine < 0) {
            if (trimmed.startsWith("[")) break; // 进入下一节
            if (!trimmed.startsWith('#') && trimmed.contains('=') && trimmed.section('=', 0, 0).trimmed() == key) { keyLine = i; break; }
        }
    }
    if (section >= 0 && keyLine >= 0) {
        if (QString(lines[keyLine]).remove(' ').trimmed() == entry)
            return true; // 已是目标状态（BepInEx 自己写的是 CRLF）：幂等早退，不动文件、不留还原点（审查 F8）
        lines[keyLine] = entry;
    } else if (section >= 0) {
        lines.insert(section + 1, entry); // 节存在无键 → 紧跟节头插入
    } else {
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty()) lines << QString();
        lines << ("[" + sectionName + "]") << entry; // 无节 → 追加
    }
    if (!backupPaths(gameDir, {path}, err)) return false;
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err) *err = f.errorString();
        return false;
    }
    f.write((lines.join(eol) + eol).toUtf8());
    return true;
}

} // namespace detail

bool extractZip(const QString &zipPath, const QString &destDir, QString *err)
{
    if (!detail::listAndVerifyZipEntries(zipPath, nullptr, err))
        return false;
    QDir().mkpath(destDir);
    return detail::runTar({"-xf", QDir::toNativeSeparators(zipPath), "-C", QDir::toNativeSeparators(destDir)}, nullptr, err);
}

bool downloadFileSync(const QString &url, const QString &dest, QString *err)
{
    QNetworkAccessManager nam;
    QNetworkRequest req((QUrl(url)));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply *reply = nam.get(req);
    QEventLoop loop; // 防下载期间用户输入重入见 exec 处（审查 F1）
    bool timedOut = false;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(180000, &loop, [&]{ timedOut = true; reply->abort(); });
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    const QVariant statusAttr = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const int status = statusAttr.isValid() ? statusAttr.toInt() : 0;
    if (timedOut || reply->error() != QNetworkReply::NoError || status >= 400) {
        if (err) *err = timedOut ? detail::text("下载超时（180s）", "Download timed out (180 s)") : reply->errorString();
        reply->deleteLater();
        return false;
    }
    const QByteArray payload = reply->readAll();
    reply->deleteLater();

    const QString expectedSha = expectedSha256ForPinnedUrl(url);
    if (!expectedSha.isEmpty()) {
        const QString actualSha = QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
        if (actualSha.compare(expectedSha, Qt::CaseInsensitive) != 0) {
            QFile::remove(dest + QStringLiteral(".partial"));
            if (err) {
                *err = detail::text("远端下载文件 SHA-256 校验失败: 预期 %1，实际 %2",
                                    "Remote downloaded file failed SHA-256 verification: expected %1, got %2")
                           .arg(expectedSha, actualSha);
            }
            return false;
        }
    }

    QSaveFile f(dest); // 原子写：落进 vendor 缓存的文件不会是半截
    if (!f.open(QIODevice::WriteOnly)) {
        if (err) *err = f.errorString();
        return false;
    }
    if (f.write(payload) != payload.size()) {
        f.cancelWriting();
        if (err) *err = f.errorString();
        return false;
    }
    const bool committed = f.commit();
    if (!committed && err) *err = f.errorString();
    return committed;
}

QString parseBestMinorPatchFromIndex(const QByteArray &html, int major, int minor)
{
    if (major <= 0 || minor < 0 || html.isEmpty()) return QString();
    const QRegularExpression re(
        QStringLiteral("href=[\"'](?:[^\"']*/)?%1\\.%2\\.(\\d+)\\.zip[\"']").arg(major).arg(minor),
        QRegularExpression::CaseInsensitiveOption);
    const QString content = QString::fromUtf8(html);
    QRegularExpressionMatchIterator it = re.globalMatch(content);
    int bestPatch = -1;
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        bool ok = false;
        const int patch = m.captured(1).toInt(&ok);
        if (ok && patch > bestPatch) bestPatch = patch;
    }
    return bestPatch >= 0 ? QStringLiteral("%1.%2.%3.zip").arg(major).arg(minor).arg(bestPatch) : QString();
}

bool setDoorstopIniValue(const QString &gameDir, const QString &section, const QString &key,
                         const QString &value, QString *err)
{
    const QString path = gameDir + QStringLiteral("/doorstop_config.ini");
    QFile f(path);
    QString raw;
    if (f.exists()) {
        if (!f.open(QIODevice::ReadOnly)) {
            if (err) *err = f.errorString();
            return false;
        }
        raw = QString::fromUtf8(f.readAll());
        f.close();
    }
    QString eol;
    QStringList lines = raw.isEmpty() ? QStringList{} : detail::splitIniLines(raw, &eol);
    if (raw.isEmpty()) eol = QStringLiteral("\r\n");

    int sec = -1, lastLine = -1;
    const int keyLine = detail::findIniKeyLine(lines, section, key, &sec, &lastLine);
    const QString formatted = key + QStringLiteral(" = ") + value;
    if (keyLine >= 0) {
        const QString currentVal = lines[keyLine].trimmed().section(QLatin1Char('='), 1).trimmed();
        if (currentVal == value) return true;
        lines[keyLine] = formatted;
    } else if (sec >= 0) {
        lines.insert(lastLine + 1, formatted);
    } else {
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty()) lines << QString();
        lines << (QLatin1Char('[') + section + QLatin1Char(']')) << formatted;
    }

    if (!backupPaths(gameDir, {path}, err)) return false;
    QSaveFile out(path);
    const QByteArray payload = (lines.join(eol) + eol).toUtf8();
    if (!out.open(QIODevice::WriteOnly) || out.write(payload) != payload.size() || !out.commit()) {
        if (err) *err = out.errorString();
        return false;
    }
    return true;
}

bool setConsoleEnabled(const QString &gameDir, bool enabled, QString *err)
{
    return detail::setBepInExCfgValue(gameDir, "Logging.Console", "Enabled", enabled ? "true" : "false", err);
}

bool writeConsoleEnabled(const QString &gameDir, QString *err)
{
    return setConsoleEnabled(gameDir, true, err);
}

} // namespace deployment
