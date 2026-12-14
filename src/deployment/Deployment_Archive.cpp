#include "deployment/Deployment.h"
#include "detail/DeploymentInternal.h"
#include "foundation/ArchiveUtil.h"
#include "foundation/SafeFs.h"
#include "net/HttpTransport.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>
#include <memory>

namespace deployment {
namespace detail {

bool listAndVerifyZipEntries(const QString &zipPath, QStringList *safeRelPaths, QString *err)
{
    return agt::archive::listAndVerifyEntries(zipPath, safeRelPaths, err);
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
    agt::net::HttpTransport::GetRequestSpec spec;
    spec.url = QUrl(url);
    spec.timeoutMs = timeoutMs;
    spec.followSafeRedirects = true;
    const agt::net::HttpTransport::Response resp = agt::net::HttpTransport::executeSyncGet(spec);
    if (httpStatus) *httpStatus = resp.httpStatus;
    if (resp.timedOut || resp.qtNetError != int(QNetworkReply::NoError) || resp.httpStatus >= 400) {
        if (err) {
            *err = resp.timedOut ? text("下载超时（%1s）", "Download timed out (%1 s)").arg(timeoutMs / 1000)
                                 : resp.errorString;
        }
        return false;
    }
    if (out) *out = resp.body;
    return true;
}

bool isValidDllZip(const QByteArray &data)
{
    return agt::archive::containsExtension(data, QStringLiteral(".dll"));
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
        const QByteArray payload = in.readAll();
        in.close();
        if (!agt::fs::writeAtomic(dstPath, payload, err))
            return false;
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
    return agt::fs::writeAtomic(cacheZip, bytes);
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
        const QByteArray data = QString("[%1]\n\n%2\n").arg(sectionName, entry).toUtf8();
        return agt::fs::writeAtomic(path, data, err);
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
    const QByteArray data = (lines.join(eol) + eol).toUtf8();
    return agt::fs::writeAtomic(path, data, err);
}

} // namespace detail

bool extractZip(const QString &zipPath, const QString &destDir, QString *err)
{
    return agt::archive::extractFile(zipPath, destDir, err);
}

bool downloadFileSync(const QString &url, const QString &dest, QString *err)
{
    agt::net::HttpTransport::GetRequestSpec spec;
    spec.url = QUrl(url);
    spec.timeoutMs = 180000;
    spec.followSafeRedirects = true;
    const agt::net::HttpTransport::Response resp = agt::net::HttpTransport::executeSyncGet(spec);
    if (resp.timedOut || resp.qtNetError != int(QNetworkReply::NoError) || resp.httpStatus >= 400) {
        if (err) *err = resp.timedOut ? detail::text("下载超时（180s）", "Download timed out (180 s)") : resp.errorString;
        return false;
    }
    const QByteArray &payload = resp.body;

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

    return agt::fs::writeAtomic(dest, payload, err);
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
    const QByteArray payload = (lines.join(eol) + eol).toUtf8();
    return agt::fs::writeAtomic(path, payload, err);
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
