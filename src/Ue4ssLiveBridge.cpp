// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "Ue4ssLiveBridgeInternal.h"
#include "Deployment.h"
#include "ue4ss_translate_lua.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QUuid>

#include <iterator>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

using namespace ue4ss_detail;

namespace {

QMutex &cleanupRegistryMutex()
{
    static QMutex m;
    return m;
}

QString runtimeDirPath()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return QDir::cleanPath(base + QStringLiteral("/runtime"));
}

QString encodePathToAcpHex(const QString &dirPath)
{
    if (dirPath.isEmpty()) return {};
    QString effective = QDir::cleanPath(QFileInfo(dirPath).absoluteFilePath());
#ifdef Q_OS_WIN
    const QString nativePath = QDir::toNativeSeparators(effective);
    const std::wstring wNative = nativePath.toStdWString();
    const DWORD needed = GetShortPathNameW(wNative.c_str(), nullptr, 0);
    if (needed > 0) {
        std::wstring shortBuf(static_cast<size_t>(needed), L'\0');
        const DWORD written = GetShortPathNameW(wNative.c_str(), shortBuf.data(), needed);
        if (written > 0 && written < needed) {
            shortBuf.resize(static_cast<size_t>(written));
            effective = QString::fromStdWString(shortBuf);
        }
    }
    // Convert '\' -> '/' in UTF-16 BEFORE CP_ACP encoding so GBK/Shift-JIS 0x5C trail bytes are never corrupted in Lua.
    effective.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (effective.endsWith(QLatin1Char('/'))) effective.chop(1);

    const std::wstring wEff = effective.toStdWString();
    const int acpLen = WideCharToMultiByte(CP_ACP, 0, wEff.c_str(), static_cast<int>(wEff.size()), nullptr, 0, nullptr, nullptr);
    if (acpLen > 0) {
        QByteArray acpBytes(acpLen, Qt::Uninitialized);
        const int conv = WideCharToMultiByte(CP_ACP, 0, wEff.c_str(), static_cast<int>(wEff.size()), acpBytes.data(), acpLen, nullptr, nullptr);
        if (conv == acpLen) {
            return QString::fromLatin1(acpBytes.toHex());
        }
    }
#endif
    effective.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (effective.endsWith(QLatin1Char('/'))) effective.chop(1);
    return QString::fromLatin1(effective.toUtf8().toHex());
}

QString sanitizeSessionTokenForPath(const QString &sessionId)
{
    QString out;
    out.reserve(sessionId.size());
    for (const QChar c : sessionId) {
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z'))
            || (c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
            || (c >= QLatin1Char('0') && c <= QLatin1Char('9'))
            || c == QLatin1Char('-') || c == QLatin1Char('_')) {
            out.append(c);
        }
    }
    if (out.isEmpty()) {
        out = QUuid::createUuid().toString(QUuid::Id128).left(12);
    }
    return out.left(48);
}

QJsonArray readJsonArrayFile(const QString &path)
{
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    return doc.isArray() ? doc.array() : QJsonArray{};
}

bool writePendingCleanupArray(const QString &registryPath, const QJsonArray &arr)
{
    if (arr.isEmpty()) {
        return removeFileIfExists(registryPath);
    }
    return writeBytesAtomic(registryPath, QJsonDocument(arr).toJson(QJsonDocument::Compact), nullptr);
}

QJsonObject sessionToJson(const Ue4ssMountSession &s)
{
    return QJsonObject{
        {QStringLiteral("gameDir"), QDir::cleanPath(QFileInfo(s.gameDir).absoluteFilePath())},
        {QStringLiteral("modsDir"), QDir::cleanPath(s.modsDir)},
        {QStringLiteral("modDir"), QDir::cleanPath(s.modDir)},
        {QStringLiteral("configPath"), QDir::cleanPath(s.configPath)},
        {QStringLiteral("ipcDir"), s.ipcDir.isEmpty() ? QString() : QDir::cleanPath(s.ipcDir)},
        {QStringLiteral("modsTxtPath"), s.modsTxtPath.isEmpty() ? QString() : QDir::cleanPath(s.modsTxtPath)},
        {QStringLiteral("modsTxtBackupPath"), s.modsTxtBackupPath},
        {QStringLiteral("modsTxtExisted"), s.modsTxtExisted},
        {QStringLiteral("sessionId"), s.sessionId}
    };
}

Ue4ssMountSession sessionFromJson(const QJsonObject &obj)
{
    Ue4ssMountSession s;
    s.gameDir = obj.value(QStringLiteral("gameDir")).toString();
    s.modsDir = obj.value(QStringLiteral("modsDir")).toString();
    s.modDir = obj.value(QStringLiteral("modDir")).toString();
    s.configPath = obj.value(QStringLiteral("configPath")).toString();
    s.ipcDir = obj.value(QStringLiteral("ipcDir")).toString();
    s.modsTxtPath = obj.value(QStringLiteral("modsTxtPath")).toString();
    s.modsTxtBackupPath = obj.value(QStringLiteral("modsTxtBackupPath")).toString();
    s.modsTxtExisted = obj.value(QStringLiteral("modsTxtExisted")).toBool();
    s.sessionId = obj.value(QStringLiteral("sessionId")).toString();
    return s;
}

bool upsertPendingCleanupEntry(const QString &registryPath, const Ue4ssMountSession &session)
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
    const QString bakPath = rtDir + QStringLiteral("/ue4ss-bak-%1-%2.bak").arg(hash12, uuid8);

    if (!writeBytesAtomic(bakPath, bytes, errorOut)) return false;
    if (backupPathOut) *backupPathOut = bakPath;
    if (origBytesOut) *origBytesOut = bytes;
    return true;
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

bool hasFileCaseInsensitive(const QDir &dir, const QString &name)
{
    if (!dir.exists()) return false;
    if (QFileInfo(dir.filePath(name)).isFile()) return true;
    const QStringList files = dir.entryList(QDir::Files);
    for (const QString &f : files) {
        if (f.compare(name, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

QString probeUe4ssModsDirInBinDir(const QString &binDirPath)
{
    const QDir binDir(binDirPath);
    if (!binDir.exists()) return {};

    const QDir ue4ssSub(binDir.filePath(QStringLiteral("ue4ss")));
    const bool hasUe4ssDll = hasFileCaseInsensitive(binDir, QStringLiteral("UE4SS.dll"))
                          || hasFileCaseInsensitive(ue4ssSub, QStringLiteral("UE4SS.dll"));
    const bool hasProxyDll = hasFileCaseInsensitive(binDir, QStringLiteral("dwmapi.dll"))
                          || hasFileCaseInsensitive(binDir, QStringLiteral("xinput1_3.dll"));

    const QString directMods = binDir.filePath(QStringLiteral("Mods"));
    const QString subMods = binDir.filePath(QStringLiteral("ue4ss/Mods"));
    const bool hasDirectModsTxt = QFileInfo(directMods + QStringLiteral("/mods.txt")).isFile();
    const bool hasSubModsTxt = QFileInfo(subMods + QStringLiteral("/mods.txt")).isFile();
    const bool hasSettings = hasFileCaseInsensitive(binDir, QStringLiteral("UE4SS-settings.ini"))
                          || hasFileCaseInsensitive(ue4ssSub, QStringLiteral("UE4SS-settings.ini"));

    if (!hasUe4ssDll && !(hasProxyDll && (hasDirectModsTxt || hasSubModsTxt || hasSettings))) {
        return {};
    }

    if (hasDirectModsTxt) return QDir::cleanPath(directMods);
    if (hasSubModsTxt) return QDir::cleanPath(subMods);
    if (QFileInfo(directMods).isDir()) return QDir::cleanPath(directMods);
    if (QFileInfo(subMods).isDir()) return QDir::cleanPath(subMods);
    if (hasFileCaseInsensitive(ue4ssSub, QStringLiteral("UE4SS.dll"))) return QDir::cleanPath(subMods);
    return QDir::cleanPath(directMods);
}

bool restoreSessionFilesOnly(const Ue4ssMountSession &session, QString *errorOut)
{
    bool allOk = true;

    if (!session.ipcDir.isEmpty()) {
        stopIpcPumpForDir(session.ipcDir);
        if (QFileInfo::exists(session.ipcDir)
            && QFileInfo(session.ipcDir).fileName().startsWith(QLatin1String(kIpcDirPrefix), Qt::CaseInsensitive)) {
            QDir(session.ipcDir).removeRecursively();
        }
    }

    if (session.modsTxtExisted && !session.modsTxtPath.isEmpty() && !session.modsTxtBackupPath.isEmpty()
        && QFileInfo::exists(session.modsTxtBackupPath)) {
        QFile bak(session.modsTxtBackupPath);
        if (!bak.open(QIODevice::ReadOnly)) {
            allOk = false;
            if (errorOut && errorOut->isEmpty()) {
                *errorOut = QStringLiteral("Cannot open UE4SS mods.txt backup: %1").arg(session.modsTxtBackupPath);
            }
        } else {
            const QByteArray origBytes = bak.readAll();
            bak.close();
            QString writeErr;
            if (!writeBytesAtomic(session.modsTxtPath, origBytes, &writeErr)) {
                allOk = false;
                if (errorOut && errorOut->isEmpty()) *errorOut = writeErr;
            } else {
                removeFileIfExists(session.modsTxtBackupPath);
            }
        }
    }

    if (!session.modDir.isEmpty() && QFileInfo::exists(session.modDir)) {
        // Guard: ONLY ever remove our own AnonGameToolsTranslate directory
        if (QFileInfo(session.modDir).fileName().compare(QLatin1String(kModFolderName), Qt::CaseInsensitive) == 0) {
            QDir dir(session.modDir);
            if (!dir.removeRecursively()) {
                allOk = false;
                if (errorOut && errorOut->isEmpty()) {
                    *errorOut = QStringLiteral("Cannot delete temporary UE4SS mod dir: %1").arg(session.modDir);
                }
            }
        }
    }

    return allOk;
}

} // namespace

QString Ue4ssLiveBridge::defaultCleanupRegistryPath()
{
    return runtimeDirPath() + QStringLiteral("/ue4ss_pending_cleanup.json");
}

QString Ue4ssLiveBridge::loadTranslateLuaScript()
{
    return QString::fromUtf8(reinterpret_cast<const char *>(kUe4ssTranslateLuaBytes),
                             static_cast<qsizetype>(kUe4ssTranslateLuaSize));
}

QString Ue4ssLiveBridge::findExistingUe4ssModsDir(const QString &gameDir)
{
    if (gameDir.isEmpty()) return {};
    const QFileInfo rootFi(gameDir);
    if (!rootFi.isDir()) return {};
    const QDir root(rootFi.absoluteFilePath());

    // Priority 1: <gameDir>/<SubProject>/Binaries/Win64 and Win32 (skipping Engine)
    const QFileInfoList subDirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &sub : subDirs) {
        if (sub.fileName().compare(QStringLiteral("Engine"), Qt::CaseInsensitive) == 0) continue;
        for (const char *arch : {"Binaries/Win64", "Binaries/Win32"}) {
            const QString found = probeUe4ssModsDirInBinDir(sub.absoluteFilePath() + QLatin1Char('/') + QLatin1String(arch));
            if (!found.isEmpty()) return found;
        }
    }

    // Priority 2: <gameDir>/Binaries/Win64 and Win32 (when gameDir is already <ProjectDir>)
    for (const char *arch : {"Binaries/Win64", "Binaries/Win32"}) {
        const QString found = probeUe4ssModsDirInBinDir(root.filePath(QLatin1String(arch)));
        if (!found.isEmpty()) return found;
    }

    // Priority 3: <gameDir> directly (when gameDir is Binaries/Win64 or root-mounted UE4SS)
    return probeUe4ssModsDirInBinDir(root.absolutePath());
}

bool Ue4ssLiveBridge::hasExistingUe4ss(const QString &gameDir)
{
    return !findExistingUe4ssModsDir(gameDir).isEmpty();
}

QByteArray Ue4ssLiveBridge::patchModsTxtBytes(const QByteArray &originalBytes)
{
    const bool hasBom = originalBytes.startsWith("\xEF\xBB\xBF");
    const QByteArray eol = originalBytes.contains("\r\n") ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");
    QByteArray body = hasBom ? originalBytes.mid(3) : originalBytes;
    const bool hadTrailingNewline = body.endsWith('\n');

    QList<QByteArray> rawLines = body.split('\n');
    if (hadTrailingNewline && !rawLines.isEmpty() && rawLines.last().isEmpty()) {
        rawLines.removeLast();
    }

    QList<QByteArray> filtered;
    filtered.reserve(rawLines.size() + 1);
    int insertBeforeIdx = -1;

    for (QByteArray line : rawLines) {
        if (line.endsWith('\r')) line.chop(1);
        const QByteArray trimmed = line.trimmed();
        if (trimmed.toLower().startsWith("anongametoolstranslate")) {
            const int colon = trimmed.indexOf(':');
            if (colon > 0 && trimmed.left(colon).trimmed().compare("anongametoolstranslate", Qt::CaseInsensitive) == 0) {
                continue;
            }
        }
        if (insertBeforeIdx < 0) {
            const QByteArray low = trimmed.toLower();
            if (low.startsWith("; built-in keybinds") || low.startsWith("keybinds :") || low.startsWith("keybinds:")) {
                insertBeforeIdx = static_cast<int>(filtered.size());
            }
        }
        filtered.append(line);
    }

    const QByteArray ourLine = QByteArrayLiteral("AnonGameToolsTranslate : 1");
    if (insertBeforeIdx >= 0) {
        filtered.insert(insertBeforeIdx, ourLine);
    } else {
        filtered.append(ourLine);
    }

    QByteArray out;
    if (hasBom) out.append("\xEF\xBB\xBF", 3);
    for (int i = 0; i < filtered.size(); ++i) {
        out.append(filtered[i]);
        if (i + 1 < filtered.size() || hadTrailingNewline) {
            out.append(eol);
        }
    }
    return out;
}

bool Ue4ssLiveBridge::mountSession(const QString &gameDir,
                                   quint16 serverPort,
                                   const QString &sessionId,
                                   const QString &translationToken,
                                   bool initiallyEnabled,
                                   bool hasAntiCheat,
                                   Ue4ssMountSession &outSession,
                                   QString *errorOut,
                                   const QString &cleanupRegistryOverride)
{
    outSession = Ue4ssMountSession{};
    if (hasAntiCheat) {
        if (errorOut) {
            *errorOut = QStringLiteral("Refused UE4SS live translation mount because anti-cheat was detected");
        }
        return false;
    }
    if (gameDir.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty Unreal game directory");
        return false;
    }

    const QString modsDir = findExistingUe4ssModsDir(gameDir);
    if (modsDir.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("No existing UE4SS installation found in %1").arg(gameDir);
        return false;
    }

    const QString registryPath = cleanupRegistryOverride.isEmpty() ? defaultCleanupRegistryPath() : cleanupRegistryOverride;
    const QString normGameDir = normalizeDirKey(gameDir);

    // Sweep any leftover pending entry for this same directory before mounting anew; abort on failure
    {
        QJsonArray existing;
        {
            QMutexLocker locker(&cleanupRegistryMutex());
            existing = readJsonArrayFile(registryPath);
        }
        for (const QJsonValue &v : existing) {
            const Ue4ssMountSession stale = sessionFromJson(v.toObject());
            if (normalizeDirKey(stale.gameDir) == normGameDir) {
                QString staleErr;
                if (!unmountSession(stale, &staleErr, registryPath)) {
                    if (errorOut) {
                        *errorOut = staleErr.isEmpty()
                            ? QStringLiteral("Failed to restore leftover UE4SS mount in %1").arg(gameDir)
                            : staleErr;
                    }
                    return false;
                }
            }
        }
    }

    const QString absGameDir = QDir::cleanPath(QFileInfo(gameDir).absoluteFilePath());
    const QString modDir = QDir::cleanPath(modsDir + QLatin1Char('/') + QLatin1String(kModFolderName));
    const QString enabledTxtPath = modDir + QStringLiteral("/enabled.txt");
    const QString luaPath = modDir + QStringLiteral("/Scripts/main.lua");
    const QString configPath = modDir + QStringLiteral("/config.json");
    const QString modsTxtPath = QDir::cleanPath(modsDir + QStringLiteral("/mods.txt"));
    const bool modsTxtExisted = QFileInfo(modsTxtPath).isFile();

    // Per-session file-queue IPC directory under runtime/ (or beside cleanupRegistryOverride in sandboxed tests)
    const QString safeSid = sanitizeSessionTokenForPath(sessionId);
    const QString ipcBaseDir = cleanupRegistryOverride.isEmpty()
        ? runtimeDirPath()
        : QFileInfo(cleanupRegistryOverride).absolutePath();
    const QString ipcDir = QDir::cleanPath(ipcBaseDir + QLatin1Char('/') + QLatin1String(kIpcDirPrefix) + safeSid);
    if (!QDir().mkpath(ipcDir)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create UE4SS IPC directory: %1").arg(ipcDir);
        return false;
    }

    QStringList touchedPaths = {enabledTxtPath, luaPath, configPath};
    if (modsTxtExisted) touchedPaths.prepend(modsTxtPath);

    QString bakErr;
    if (!deployment::backupPaths(absGameDir, touchedPaths, &bakErr)) {
        QDir(ipcDir).removeRecursively();
        if (errorOut) *errorOut = QStringLiteral("Failed to register UE4SS restore point: %1").arg(bakErr);
        return false;
    }

    QString modsTxtBakPath;
    QByteArray origModsTxt;
    if (modsTxtExisted) {
        if (!backupOriginalFile(modsTxtPath, &modsTxtBakPath, &origModsTxt, errorOut)) {
            QDir(ipcDir).removeRecursively();
            deployment::finishRestorePoint(absGameDir, QStringLiteral("UE4SS 协作翻译桥"), QStringLiteral("UE4SS cooperative translation bridge"));
            return false;
        }
    }

    Ue4ssMountSession session;
    session.gameDir = absGameDir;
    session.modsDir = modsDir;
    session.modDir = modDir;
    session.configPath = configPath;
    session.ipcDir = ipcDir;
    session.modsTxtPath = modsTxtExisted ? modsTxtPath : QString();
    session.modsTxtBackupPath = modsTxtBakPath;
    session.modsTxtExisted = modsTxtExisted;
    session.sessionId = sessionId;
    session.translationToken = translationToken;
    session.serverPort = serverPort;

    if (!upsertPendingCleanupEntry(registryPath, session)) {
        if (!modsTxtBakPath.isEmpty()) removeFileIfExists(modsTxtBakPath);
        QDir(ipcDir).removeRecursively();
        deployment::finishRestorePoint(absGameDir, QStringLiteral("UE4SS 协作翻译桥"), QStringLiteral("UE4SS cooperative translation bridge"));
        if (errorOut) *errorOut = QStringLiteral("Failed to persist UE4SS pending cleanup registry: %1").arg(registryPath);
        return false;
    }

    const QJsonObject cfgObj{
        {QStringLiteral("port"), int(serverPort)},
        {QStringLiteral("sessionId"), sessionId},
        {QStringLiteral("translationToken"), translationToken},
        {QStringLiteral("ipcDir"), ipcDir},
        {QStringLiteral("ipcDirAcpHex"), encodePathToAcpHex(ipcDir)},
        {QStringLiteral("enabled"), initiallyEnabled},
        {QStringLiteral("pollIntervalMs"), 250}
    };
    const QByteArray cfgBytes = QJsonDocument(cfgObj).toJson(QJsonDocument::Indented);
    const QByteArray luaBytes = loadTranslateLuaScript().toUtf8();

    bool ok = writeBytesAtomic(enabledTxtPath, QByteArray(), errorOut)
           && writeBytesAtomic(luaPath, luaBytes, errorOut)
           && writeBytesAtomic(configPath, cfgBytes, errorOut);

    if (ok && modsTxtExisted) {
        const QByteArray patchedModsTxt = patchModsTxtBytes(origModsTxt);
        ok = writeBytesAtomic(modsTxtPath, patchedModsTxt, errorOut);
    }

    if (!ok) {
        unmountSession(session, nullptr, registryPath);
        return false;
    }

    startIpcPumpForSession(session);
    outSession = session;
    return true;
}

bool Ue4ssLiveBridge::updateRuntimeEnabled(const Ue4ssMountSession &session,
                                           bool enabled,
                                           QString *errorOut)
{
    if (!session.isMounted() || session.configPath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("UE4SS session is not mounted");
        return false;
    }
    QFile in(session.configPath);
    if (!in.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open UE4SS config.json: %1").arg(session.configPath);
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(in.readAll());
    in.close();
    if (!doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Malformed UE4SS config.json");
        return false;
    }
    QJsonObject obj = doc.object();
    obj.insert(QStringLiteral("enabled"), enabled);
    return writeBytesAtomic(session.configPath, QJsonDocument(obj).toJson(QJsonDocument::Indented), errorOut);
}

bool Ue4ssLiveBridge::unmountSession(const Ue4ssMountSession &session,
                                     QString *errorOut,
                                     const QString &cleanupRegistryOverride)
{
    if (!session.isMounted()) return true;
    const QString registryPath = cleanupRegistryOverride.isEmpty() ? defaultCleanupRegistryPath() : cleanupRegistryOverride;

    const bool ok = restoreSessionFilesOnly(session, errorOut);
    if (ok) {
        removePendingCleanupEntry(registryPath, session.gameDir);
        deployment::finishRestorePoint(session.gameDir, QStringLiteral("UE4SS 协作翻译桥"), QStringLiteral("UE4SS cooperative translation bridge"));
    }
    return ok;
}

int Ue4ssLiveBridge::sweepPendingCleanups(const QString &cleanupRegistryOverride)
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
        const Ue4ssMountSession session = sessionFromJson(obj);
        if (!session.isMounted()) continue;

        if (isAnyProcessRunningInDir(session.gameDir)) {
            remaining.append(obj);
            continue;
        }
        if (restoreSessionFilesOnly(session, nullptr)) {
            deployment::finishRestorePoint(session.gameDir, QStringLiteral("UE4SS 协作翻译桥"), QStringLiteral("UE4SS cooperative translation bridge"));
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
