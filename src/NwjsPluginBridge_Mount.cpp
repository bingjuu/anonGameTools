// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "NwjsPluginBridge.h"
#include "NwjsPluginBridgeInternal.h"
#include "Deployment.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QUuid>
#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#include <tlhelp32.h>
#endif

using namespace nwjs_detail;

namespace {

QMutex &cleanupRegistryMutex()
{
    static QMutex m;
    return m;
}

bool backupOriginalFile(const QString &targetPath, QString *backupPathOut, QByteArray *origBytesOut, QString *errorOut)
{
    QFile in(targetPath);
    if (!in.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open %1 for backup").arg(targetPath);
        return false;
    }
    const QByteArray bytes = in.readAll();
    in.close();

    const QString rtDir = runtimeDirPath();
    if (!QDir().mkpath(rtDir)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create runtime dir: %1").arg(rtDir);
        return false;
    }
    const QString hash12 = QString::fromLatin1(
        QCryptographicHash::hash(normalizeDirKey(targetPath).toUtf8(), QCryptographicHash::Sha256).toHex().left(12));
    const QString uuid8 = QUuid::createUuid().toString(QUuid::Id128).left(8);
    const QString bakPath = rtDir + QStringLiteral("/nwjs-bak-%1-%2.bak").arg(hash12, uuid8);

    if (!writeBytesAtomic(bakPath, bytes, errorOut)) {
        return false;
    }
    if (backupPathOut) *backupPathOut = bakPath;
    if (origBytesOut) *origBytesOut = bytes;
    return true;
}

QJsonObject sessionToJson(const NwjsMountSession &s)
{
    QJsonArray patched;
    for (const NwjsPatchedFile &pf : s.patchedFiles) {
        patched.append(QJsonObject{
            {QStringLiteral("target"), pf.target},
            {QStringLiteral("backup"), pf.backup}
        });
    }
    return QJsonObject{
        {QStringLiteral("gameDir"), QDir::cleanPath(QFileInfo(s.gameDir).absoluteFilePath())},
        {QStringLiteral("mode"), s.mode},
        {QStringLiteral("pluginFile"), s.pluginFile},
        {QStringLiteral("createdPluginDir"), s.createdPluginDir},
        {QStringLiteral("handshakePath"), s.handshakePath},
        {QStringLiteral("patchedFiles"), patched}
    };
}

NwjsMountSession sessionFromJson(const QJsonObject &obj)
{
    NwjsMountSession s;
    s.gameDir = obj.value(QStringLiteral("gameDir")).toString();
    s.mode = obj.value(QStringLiteral("mode")).toString();
    s.pluginFile = obj.value(QStringLiteral("pluginFile")).toString();
    s.createdPluginDir = obj.value(QStringLiteral("createdPluginDir")).toString();
    s.handshakePath = obj.value(QStringLiteral("handshakePath")).toString();
    const QJsonArray arr = obj.value(QStringLiteral("patchedFiles")).toArray();
    for (const QJsonValue &v : arr) {
        const QJsonObject pf = v.toObject();
        const QString t = pf.value(QStringLiteral("target")).toString();
        const QString b = pf.value(QStringLiteral("backup")).toString();
        if (!t.isEmpty()) {
            s.patchedFiles.append(NwjsPatchedFile{t, b});
        }
    }
    return s;
}

bool writePendingCleanupArray(const QString &registryPath, const QJsonArray &arr)
{
    if (arr.isEmpty()) {
        return removeFileIfExists(registryPath);
    }
    const QByteArray payload = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    return writeBytesAtomic(registryPath, payload, nullptr);
}

bool upsertPendingCleanupEntry(const QString &registryPath, const NwjsMountSession &session)
{
    QMutexLocker locker(&cleanupRegistryMutex());
    const QString normDir = normalizeDirKey(session.gameDir);
    const QJsonArray existing = readJsonArrayFile(registryPath);
    QJsonArray out;
    for (const QJsonValue &v : existing) {
        const QJsonObject obj = v.toObject();
        if (normalizeDirKey(obj.value(QStringLiteral("gameDir")).toString()) != normDir) {
            out.append(obj);
        }
    }
    out.append(sessionToJson(session));
    return writePendingCleanupArray(registryPath, out);
}

bool removePendingCleanupEntry(const QString &registryPath, const QString &gameDir)
{
    QMutexLocker locker(&cleanupRegistryMutex());
    if (!QFileInfo::exists(registryPath)) return true;
    const QString normDir = normalizeDirKey(gameDir);
    const QJsonArray existing = readJsonArrayFile(registryPath);
    QJsonArray out;
    for (const QJsonValue &v : existing) {
        const QJsonObject obj = v.toObject();
        if (normalizeDirKey(obj.value(QStringLiteral("gameDir")).toString()) != normDir) {
            out.append(obj);
        }
    }
    return writePendingCleanupArray(registryPath, out);
}

bool isAnyProcessRunningInDir(const QString &gameDir)
{
#ifdef Q_OS_WIN
    if (gameDir.isEmpty()) return false;
    QString dirPrefix = QDir::cleanPath(QFileInfo(gameDir).absoluteFilePath()).toLower();
    if (!dirPrefix.endsWith(QLatin1Char('/'))) dirPrefix += QLatin1Char('/');

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    const DWORD selfPid = GetCurrentProcessId();
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == selfPid) continue;
            HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!hProc) continue;
            wchar_t pathBuf[MAX_PATH * 4] = {};
            DWORD pathLen = static_cast<DWORD>(std::size(pathBuf));
            if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &pathLen) && pathLen > 0) {
                const QString procPath = QDir::cleanPath(QString::fromWCharArray(pathBuf, static_cast<int>(pathLen))).toLower();
                if (procPath.startsWith(dirPrefix)) {
                    found = true;
                }
            }
            CloseHandle(hProc);
        } while (!found && Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
#else
    Q_UNUSED(gameDir);
    return false;
#endif
}

bool restoreSessionFilesOnly(const NwjsMountSession &session, QString *errorOut)
{
    bool allOk = true;
    for (const NwjsPatchedFile &pf : session.patchedFiles) {
        if (!pf.backup.isEmpty() && QFileInfo::exists(pf.backup)) {
            QFile bak(pf.backup);
            if (!bak.open(QIODevice::ReadOnly)) {
                allOk = false;
                if (errorOut && errorOut->isEmpty()) {
                    *errorOut = QStringLiteral("Cannot open NW.js backup file: %1").arg(pf.backup);
                }
                continue;
            }
            const QByteArray origBytes = bak.readAll();
            bak.close();
            QString writeErr;
            if (!writeBytesAtomic(pf.target, origBytes, &writeErr)) {
                allOk = false;
                if (errorOut && errorOut->isEmpty()) *errorOut = writeErr;
                continue;
            }
            removeFileIfExists(pf.backup);
        }
    }

    if (!session.pluginFile.isEmpty() && !removeFileIfExists(session.pluginFile)) {
        allOk = false;
        if (errorOut && errorOut->isEmpty()) {
            *errorOut = QStringLiteral("Cannot delete temporary NW.js bridge plugin: %1").arg(session.pluginFile);
        }
    }
    if (!session.createdPluginDir.isEmpty() && QFileInfo::exists(session.createdPluginDir)) {
        QDir().rmdir(session.createdPluginDir); // Only removes if empty (never deletes user files)
    }
    if (!session.handshakePath.isEmpty()) {
        removeFileIfExists(session.handshakePath);
        removeFileIfExists(session.handshakePath + QStringLiteral(".tmp"));
    }
    return allOk;
}

// ---- Lexer for RPG Maker plugins.js ----

struct PluginsArrayScan {
    bool valid = false;
    qsizetype openBracketPos = -1;
    qsizetype closeBracketPos = -1;
    char lastSigChar = '\0';
    qsizetype lastSigEnd = -1;
    QList<QPair<qsizetype, qsizetype>> bridgeObjSpans;
};

bool isIdentChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$';
}

bool isWhitespace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

PluginsArrayScan scanPluginsArray(const QByteArray &bytes, qsizetype startOffset)
{
    PluginsArrayScan out;
    const qsizetype n = bytes.size();
    const char *d = bytes.constData();

    enum class LexState { Normal, LineComment, BlockComment, SingleQuote, DoubleQuote };
    LexState st = LexState::Normal;

    bool sawPluginsIdent = false;
    bool sawEquals = false;
    int bracketDepth = 0;
    int braceDepth = 0;
    qsizetype curObjStart = -1;

    qsizetype i = startOffset;
    while (i < n) {
        const char c = d[i];
        const char next = (i + 1 < n) ? d[i + 1] : '\0';

        if (st == LexState::LineComment) {
            if (c == '\n') st = LexState::Normal;
            ++i;
            continue;
        }
        if (st == LexState::BlockComment) {
            if (c == '*' && next == '/') {
                st = LexState::Normal;
                i += 2;
            } else {
                ++i;
            }
            continue;
        }
        if (st == LexState::SingleQuote) {
            if (c == '\\' && i + 1 < n) {
                i += 2;
                continue;
            }
            if (c == '\'') {
                st = LexState::Normal;
                if (bracketDepth == 1) {
                    out.lastSigChar = '\'';
                    out.lastSigEnd = i + 1;
                }
            }
            ++i;
            continue;
        }
        if (st == LexState::DoubleQuote) {
            if (c == '\\' && i + 1 < n) {
                i += 2;
                continue;
            }
            if (c == '"') {
                st = LexState::Normal;
                if (bracketDepth == 1) {
                    out.lastSigChar = '"';
                    out.lastSigEnd = i + 1;
                }
            }
            ++i;
            continue;
        }

        // Normal state
        if (c == '/' && next == '/') {
            st = LexState::LineComment;
            i += 2;
            continue;
        }
        if (c == '/' && next == '*') {
            st = LexState::BlockComment;
            i += 2;
            continue;
        }
        if (c == '\'') {
            st = LexState::SingleQuote;
            ++i;
            continue;
        }
        if (c == '"') {
            st = LexState::DoubleQuote;
            ++i;
            continue;
        }

        if (out.openBracketPos < 0) {
            if (!sawPluginsIdent && c == '$') {
                if (i + 8 <= n && std::memcmp(d + i, "$plugins", 8) == 0) {
                    const bool leftOk = (i == startOffset) || !isIdentChar(d[i - 1]);
                    const bool rightOk = (i + 8 == n) || !isIdentChar(d[i + 8]);
                    if (leftOk && rightOk) {
                        sawPluginsIdent = true;
                        i += 8;
                        continue;
                    }
                }
            } else if (sawPluginsIdent && !sawEquals && c == '=') {
                sawEquals = true;
                ++i;
                continue;
            } else if (sawEquals && c == '[') {
                out.openBracketPos = i;
                bracketDepth = 1;
                out.lastSigChar = '[';
                out.lastSigEnd = i + 1;
                ++i;
                continue;
            }
            ++i;
            continue;
        }

        // Inside $plugins array
        if (c == '[') {
            ++bracketDepth;
            if (bracketDepth == 1) {
                out.lastSigChar = '[';
                out.lastSigEnd = i + 1;
            }
            ++i;
            continue;
        }
        if (c == ']') {
            --bracketDepth;
            if (bracketDepth == 0) {
                out.closeBracketPos = i;
                out.valid = true;
                return out;
            }
            if (bracketDepth == 1) {
                out.lastSigChar = ']';
                out.lastSigEnd = i + 1;
            }
            ++i;
            continue;
        }

        if (bracketDepth == 1) {
            if (c == '{') {
                if (braceDepth == 0) curObjStart = i;
                ++braceDepth;
            } else if (c == '}') {
                --braceDepth;
                if (braceDepth == 0 && curObjStart >= 0) {
                    const QByteArray slice = bytes.mid(curObjStart, i - curObjStart + 1);
                    const QJsonDocument objDoc = QJsonDocument::fromJson(slice);
                    if (objDoc.isObject()
                        && objDoc.object().value(QStringLiteral("name")).toString() == QLatin1String("_anongametools_bridge")) {
                        out.bridgeObjSpans.append({curObjStart, i + 1});
                    }
                    curObjStart = -1;
                }
            }
            if (!isWhitespace(c)) {
                out.lastSigChar = c;
                out.lastSigEnd = i + 1;
            }
        }
        ++i;
    }

    return out;
}

QByteArray injectScriptIntoHtmlBytes(const QByteArray &htmlBytes, const QString &relativeJsPath)
{
    const QByteArray eol = htmlBytes.contains("\r\n") ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");
    const QByteArray tag = "<script src=\"" + relativeJsPath.toUtf8() + "\"></script>" + eol;

    // Idempotently remove any existing script tag referencing _anongametools_bridge.js
    QByteArray clean = htmlBytes;
    {
        QByteArray cleanLower = clean.toLower();
        const QByteArray marker = QByteArrayLiteral("_anongametools_bridge.js");
        int pos = cleanLower.indexOf(marker);
        while (pos >= 0) {
            const int openTag = cleanLower.lastIndexOf("<script", pos);
            const int closeTag = cleanLower.indexOf("</script>", pos);
            if (openTag >= 0 && closeTag >= 0) {
                int endPos = closeTag + 9;
                if (endPos + 1 < clean.size() && clean[endPos] == '\r' && clean[endPos + 1] == '\n') endPos += 2;
                else if (endPos < clean.size() && clean[endPos] == '\n') endPos += 1;
                clean.remove(openTag, endPos - openTag);
                cleanLower = clean.toLower();
                pos = cleanLower.indexOf(marker);
            } else {
                break;
            }
        }
    }

    const QByteArray cleanLower = clean.toLower();
    int insertPos = cleanLower.indexOf("</head>");
    if (insertPos < 0) insertPos = cleanLower.indexOf("</body>");
    if (insertPos < 0) insertPos = clean.size();

    QByteArray out = clean;
    out.insert(insertPos, tag);
    return out;
}

} // namespace

QByteArray NwjsPluginBridge::patchPluginsJsBytes(const QByteArray &originalBytes, QString *errorOut)
{
    if (originalBytes.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty plugins.js");
        return {};
    }

    const bool hasBom = originalBytes.startsWith("\xEF\xBB\xBF");
    const qsizetype bomLen = hasBom ? 3 : 0;
    const QByteArray eol = originalBytes.contains("\r\n") ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");

    QByteArray working = originalBytes;
    PluginsArrayScan scan = scanPluginsArray(working, bomLen);
    if (!scan.valid) {
        if (errorOut) *errorOut = QStringLiteral("Could not locate $plugins array closing bracket");
        return {};
    }

    // Idempotently strip any prior _anongametools_bridge entries (reverse order to keep offsets valid)
    if (!scan.bridgeObjSpans.isEmpty()) {
        for (int idx = scan.bridgeObjSpans.size() - 1; idx >= 0; --idx) {
            const qsizetype objStart = scan.bridgeObjSpans[idx].first;
            const qsizetype objEnd = scan.bridgeObjSpans[idx].second;

            // Check if a comma follows objEnd (before next token)
            qsizetype after = objEnd;
            while (after < working.size() && isWhitespace(working[after])) ++after;
            if (after < working.size() && working[after] == ',') {
                qsizetype delEnd = after + 1;
                if (delEnd < working.size() && working[delEnd] == '\r') ++delEnd;
                if (delEnd < working.size() && working[delEnd] == '\n') ++delEnd;
                qsizetype delStart = objStart;
                while (delStart > bomLen && (working[delStart - 1] == ' ' || working[delStart - 1] == '\t')) --delStart;
                working.remove(delStart, delEnd - delStart);
            } else {
                // Check if a comma precedes objStart
                qsizetype before = objStart;
                while (before > bomLen && isWhitespace(working[before - 1])) --before;
                if (before > bomLen && working[before - 1] == ',') {
                    working.remove(before - 1, objEnd - (before - 1));
                } else {
                    working.remove(objStart, objEnd - objStart);
                }
            }
        }
        scan = scanPluginsArray(working, bomLen);
        if (!scan.valid) {
            if (errorOut) *errorOut = QStringLiteral("Lost $plugins closing bracket after idempotent cleanup");
            return {};
        }
    }

    static const QByteArray kBridgeEntry = QByteArrayLiteral(
        "{\"name\":\"_anongametools_bridge\",\"status\":true,\"description\":\"anonGameTools temporary bridge\",\"parameters\":{}}");

    QByteArray result = working;
    qsizetype closePos = scan.closeBracketPos;

    if (scan.lastSigChar != '[' && scan.lastSigChar != ',') {
        // Insert separating comma right after the last significant token (before any trailing comments!)
        result.insert(scan.lastSigEnd, ',');
        ++closePos;
    }

    QByteArray insertion;
    if (closePos > bomLen && result[closePos - 1] != '\n') {
        insertion.append(eol);
    }
    insertion.append(kBridgeEntry);
    insertion.append(eol);

    result.insert(closePos, insertion);
    return result;
}

bool NwjsPluginBridge::mountSession(const engine::EngineProfile &profile,
                                    NwjsMountSession &outSession,
                                    QString *errorOut,
                                    const QString &cleanupRegistryOverride)
{
    const QString presetHandshake = outSession.handshakePath;
    const QString presetSessionId = outSession.sessionId;
    const QString presetToken = outSession.token;
    outSession = NwjsMountSession{};
    if (profile.gameDir.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty NW.js game directory");
        return false;
    }

    const QString registryPath = cleanupRegistryOverride.isEmpty() ? defaultCleanupRegistryPath() : cleanupRegistryOverride;
    const QString normGameDir = normalizeDirKey(profile.gameDir);

    // Sweep any leftover pending entry for this same directory before mounting anew
    {
        QJsonArray existing;
        {
            QMutexLocker locker(&cleanupRegistryMutex());
            existing = readJsonArrayFile(registryPath);
        }
        for (const QJsonValue &v : existing) {
            const NwjsMountSession stale = sessionFromJson(v.toObject());
            if (normalizeDirKey(stale.gameDir) == normGameDir) {
                QString staleErr;
                if (!unmountSession(stale, &staleErr, registryPath)) {
                    if (errorOut) {
                        *errorOut = staleErr.isEmpty()
                            ? QStringLiteral("Failed to restore leftover NW.js bridge mount in %1").arg(profile.gameDir)
                            : staleErr;
                    }
                    return false;
                }
            }
        }
    }

    const QDir gameDir(profile.gameDir);
    const QByteArray combinedBytes = buildCombinedPluginScript().toUtf8();

    // Path 1: RPG Maker MV (www/js/plugins.js) or MZ (js/plugins.js)
    QString pluginsJsPath;
    if (profile.kind == engine::EngineKind::RpgMakerMv || profile.kind == engine::EngineKind::RpgMakerMz) {
        const QString mvPath = gameDir.filePath(QStringLiteral("www/js/plugins.js"));
        const QString mzPath = gameDir.filePath(QStringLiteral("js/plugins.js"));
        if (QFileInfo(mvPath).isFile()) pluginsJsPath = mvPath;
        else if (QFileInfo(mzPath).isFile()) pluginsJsPath = mzPath;
    }

    if (!pluginsJsPath.isEmpty()) {
        const QString pluginDir = QDir(QFileInfo(pluginsJsPath).absolutePath()).filePath(QStringLiteral("plugins"));
        const bool pluginDirExisted = QFileInfo::exists(pluginDir);
        const QString pluginFilePath = QDir(pluginDir).filePath(QStringLiteral("_anongametools_bridge.js"));

        QString bakErr;
        if (!deployment::backupPaths(profile.gameDir, {pluginsJsPath, pluginFilePath}, &bakErr)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to register restore point: %1").arg(bakErr);
            return false;
        }

        QString bakPath;
        QByteArray origBytes;
        if (!backupOriginalFile(pluginsJsPath, &bakPath, &origBytes, errorOut)) {
            deployment::finishRestorePoint(profile.gameDir, QStringLiteral("NW.js 桥接"), QStringLiteral("NW.js bridge"));
            return false;
        }

        const QByteArray patchedBytes = patchPluginsJsBytes(origBytes, errorOut);
        if (patchedBytes.isEmpty()) {
            removeFileIfExists(bakPath);
            deployment::finishRestorePoint(profile.gameDir, QStringLiteral("NW.js 桥接"), QStringLiteral("NW.js bridge"));
            return false;
        }

        NwjsMountSession session;
        session.gameDir = QDir::cleanPath(QFileInfo(profile.gameDir).absoluteFilePath());
        session.mode = QStringLiteral("rpgmaker-plugins");
        session.pluginFile = QDir::cleanPath(pluginFilePath);
        if (!pluginDirExisted) {
            session.createdPluginDir = QDir::cleanPath(pluginDir);
        }
        session.handshakePath = presetHandshake;
        session.sessionId = presetSessionId;
        session.token = presetToken;
        session.patchedFiles.append(NwjsPatchedFile{QDir::cleanPath(pluginsJsPath), bakPath});

        if (!upsertPendingCleanupEntry(registryPath, session)) {
            removeFileIfExists(bakPath);
            deployment::finishRestorePoint(profile.gameDir, QStringLiteral("NW.js 桥接"), QStringLiteral("NW.js bridge"));
            if (errorOut) *errorOut = QStringLiteral("Failed to persist NW.js pending cleanup registry: %1").arg(registryPath);
            return false;
        }

        if (!writeBytesAtomic(pluginFilePath, combinedBytes, errorOut)
            || !writeBytesAtomic(pluginsJsPath, patchedBytes, errorOut)) {
            unmountSession(session, nullptr, registryPath);
            return false;
        }

        outSession = session;
        return true;
    }

    // Path 2: Non-RPGMaker NwjsWeb -> package.json inject_js_end / inject_js_start / chained temp file
    const QString pkgPath = gameDir.filePath(QStringLiteral("package.json"));
    const QString rootPluginFile = QDir::cleanPath(gameDir.filePath(QStringLiteral("_anongametools_bridge.js")));
    QString htmlFallbackCandidate;

    if (QFileInfo(pkgPath).isFile()) {
        QFile pkgFile(pkgPath);
        if (pkgFile.open(QIODevice::ReadOnly)) {
            const QByteArray pkgRaw = pkgFile.readAll();
            pkgFile.close();
            const QJsonDocument pkgDoc = QJsonDocument::fromJson(pkgRaw);
            if (pkgDoc.isObject()) {
                QJsonObject obj = pkgDoc.object();
                const QString mainEntry = obj.value(QStringLiteral("main")).toString().trimmed();
                if (mainEntry.endsWith(QStringLiteral(".html"), Qt::CaseInsensitive)
                    || mainEntry.endsWith(QStringLiteral(".htm"), Qt::CaseInsensitive)) {
                    const QString absMain = gameDir.filePath(mainEntry);
                    if (QFileInfo(absMain).isFile()) htmlFallbackCandidate = absMain;
                }

                const QString existingEnd = obj.value(QStringLiteral("inject_js_end")).toString().trimmed();
                const QString existingStart = obj.value(QStringLiteral("inject_js_start")).toString().trimmed();

                bool canUsePackageInject = false;
                QByteArray pluginPayload = combinedBytes;
                if (existingEnd.isEmpty()) {
                    obj.insert(QStringLiteral("inject_js_end"), QStringLiteral("_anongametools_bridge.js"));
                    canUsePackageInject = true;
                } else if (existingStart.isEmpty()) {
                    obj.insert(QStringLiteral("inject_js_start"), QStringLiteral("_anongametools_bridge.js"));
                    canUsePackageInject = true;
                } else {
                    // Both occupied: chain original inject_js_end + our bridge into our temp file (never modify original script!)
                    const QString origEndPath = gameDir.filePath(existingEnd);
                    QFile origEndFile(origEndPath);
                    if (QFileInfo(origEndPath).isFile() && origEndFile.open(QIODevice::ReadOnly)) {
                        const QByteArray origEndBytes = origEndFile.readAll();
                        origEndFile.close();
                        pluginPayload = origEndBytes + QByteArrayLiteral("\n;\n") + combinedBytes;
                        obj.insert(QStringLiteral("inject_js_end"), QStringLiteral("_anongametools_bridge.js"));
                        canUsePackageInject = true;
                    }
                }

                if (canUsePackageInject) {
                    QString bakErr;
                    if (!deployment::backupPaths(profile.gameDir, {pkgPath, rootPluginFile}, &bakErr)) {
                        if (errorOut) *errorOut = QStringLiteral("Failed to register restore point: %1").arg(bakErr);
                        return false;
                    }
                    QString bakPath;
                    if (!backupOriginalFile(pkgPath, &bakPath, nullptr, errorOut)) {
                        deployment::finishRestorePoint(profile.gameDir, QStringLiteral("NW.js 桥接"), QStringLiteral("NW.js bridge"));
                        return false;
                    }

                    NwjsMountSession session;
                    session.gameDir = QDir::cleanPath(QFileInfo(profile.gameDir).absoluteFilePath());
                    session.mode = QStringLiteral("nwjs-package");
                    session.pluginFile = rootPluginFile;
                    session.handshakePath = presetHandshake;
                    session.sessionId = presetSessionId;
                    session.token = presetToken;
                    session.patchedFiles.append(NwjsPatchedFile{QDir::cleanPath(pkgPath), bakPath});
                    if (!upsertPendingCleanupEntry(registryPath, session)) {
                        removeFileIfExists(bakPath);
                        deployment::finishRestorePoint(profile.gameDir, QStringLiteral("NW.js 桥接"), QStringLiteral("NW.js bridge"));
                        if (errorOut) *errorOut = QStringLiteral("Failed to persist NW.js pending cleanup registry: %1").arg(registryPath);
                        return false;
                    }

                    const QByteArray patchedPkg = QJsonDocument(obj).toJson(QJsonDocument::Indented);
                    if (!writeBytesAtomic(rootPluginFile, pluginPayload, errorOut)
                        || !writeBytesAtomic(pkgPath, patchedPkg, errorOut)) {
                        unmountSession(session, nullptr, registryPath);
                        return false;
                    }
                    outSession = session;
                    return true;
                }
            }
        }
    }

    // Path 3: HTML <script> fallback
    if (htmlFallbackCandidate.isEmpty()) {
        for (const QString &rel : {QStringLiteral("index.html"), QStringLiteral("www/index.html"), QStringLiteral("index.htm")}) {
            const QString cand = gameDir.filePath(rel);
            if (QFileInfo(cand).isFile()) {
                htmlFallbackCandidate = cand;
                break;
            }
        }
    }
    if (htmlFallbackCandidate.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("No plugins.js, usable package.json, or entry HTML found in %1").arg(profile.gameDir);
        return false;
    }

    QString bakErr;
    if (!deployment::backupPaths(profile.gameDir, {htmlFallbackCandidate, rootPluginFile}, &bakErr)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to register restore point: %1").arg(bakErr);
        return false;
    }

    QString bakPath;
    QByteArray origHtml;
    if (!backupOriginalFile(htmlFallbackCandidate, &bakPath, &origHtml, errorOut)) {
        deployment::finishRestorePoint(profile.gameDir, QStringLiteral("NW.js 桥接"), QStringLiteral("NW.js bridge"));
        return false;
    }

    const QString relScript = QDir(QFileInfo(htmlFallbackCandidate).absolutePath()).relativeFilePath(rootPluginFile);
    const QByteArray patchedHtml = injectScriptIntoHtmlBytes(origHtml, relScript);

    NwjsMountSession session;
    session.gameDir = QDir::cleanPath(QFileInfo(profile.gameDir).absoluteFilePath());
    session.mode = QStringLiteral("nwjs-html");
    session.pluginFile = rootPluginFile;
    session.handshakePath = presetHandshake;
    session.sessionId = presetSessionId;
    session.token = presetToken;
    session.patchedFiles.append(NwjsPatchedFile{QDir::cleanPath(htmlFallbackCandidate), bakPath});
    if (!upsertPendingCleanupEntry(registryPath, session)) {
        removeFileIfExists(bakPath);
        deployment::finishRestorePoint(profile.gameDir, QStringLiteral("NW.js 桥接"), QStringLiteral("NW.js bridge"));
        if (errorOut) *errorOut = QStringLiteral("Failed to persist NW.js pending cleanup registry: %1").arg(registryPath);
        return false;
    }

    if (!writeBytesAtomic(rootPluginFile, combinedBytes, errorOut)
        || !writeBytesAtomic(htmlFallbackCandidate, patchedHtml, errorOut)) {
        unmountSession(session, nullptr, registryPath);
        return false;
    }

    outSession = session;
    return true;
}

bool NwjsPluginBridge::unmountSession(const NwjsMountSession &session,
                                      QString *errorOut,
                                      const QString &cleanupRegistryOverride)
{
    if (!session.isMounted()) return true;
    const QString registryPath = cleanupRegistryOverride.isEmpty() ? defaultCleanupRegistryPath() : cleanupRegistryOverride;

    const bool ok = restoreSessionFilesOnly(session, errorOut);
    if (ok) {
        removePendingCleanupEntry(registryPath, session.gameDir);
        deployment::finishRestorePoint(session.gameDir, QStringLiteral("NW.js 桥接"), QStringLiteral("NW.js bridge"));
    }
    return ok;
}

int NwjsPluginBridge::sweepPendingCleanups(const QString &cleanupRegistryOverride)
{
    const QString registryPath = cleanupRegistryOverride.isEmpty() ? defaultCleanupRegistryPath() : cleanupRegistryOverride;
    if (!QFileInfo::exists(registryPath)) return 0;

    QJsonArray entries;
    {
        QMutexLocker locker(&cleanupRegistryMutex());
        entries = readJsonArrayFile(registryPath);
    }
    if (entries.isEmpty()) {
        removeFileIfExists(registryPath);
        return 0;
    }

    QJsonArray remaining;
    int cleanedCount = 0;
    for (const QJsonValue &v : entries) {
        const QJsonObject obj = v.toObject();
        const NwjsMountSession session = sessionFromJson(obj);
        if (!session.isMounted()) continue;

        if (isAnyProcessRunningInDir(session.gameDir)) {
            remaining.append(obj);
            continue;
        }
        if (restoreSessionFilesOnly(session, nullptr)) {
            deployment::finishRestorePoint(session.gameDir, QStringLiteral("NW.js 桥接"), QStringLiteral("NW.js bridge"));
            ++cleanedCount;
        } else {
            remaining.append(obj);
        }
    }

    {
        QMutexLocker locker(&cleanupRegistryMutex());
        writePendingCleanupArray(registryPath, remaining);
    }
    return cleanedCount;
}
