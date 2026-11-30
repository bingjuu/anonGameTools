#include "MemoryCheatEngine.h"
#include "EngineDetector.h"
#include "MemoryCodePatcher.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#endif

namespace {

constexpr size_t kScanChunkBytes = 2u * 1024u * 1024u; // 2 MB fixed chunk size
constexpr quint64 kMirrorProbeRadius = 0x200u;         // ±0x200 mirror/sibling probe window
constexpr double kFloatDiffEpsilon = 1e-6;
constexpr qint64 kTagged31Min = -1073741824LL;         // -(1 << 30)
constexpr qint64 kTagged31Max = 1073741823LL;          // (1 << 30) - 1

using ValueType = MemoryCheatEngine::ValueType;

inline qint32 arithmeticShiftRight1(qint32 raw)
{
    const quint32 u = static_cast<quint32>(raw);
    return static_cast<qint32>((u >> 1) | (raw < 0 ? 0x80000000u : 0u));
}

inline bool decodeV8Smi(const quint8 *data, qint32 *out)
{
    qint32 raw = 0;
    std::memcpy(&raw, data, 4);
    if ((raw & 1) != 0) return false;
    *out = arithmeticShiftRight1(raw);
    return true;
}

inline bool decodeRubyFixnum(const quint8 *data, qint32 *out)
{
    qint32 raw = 0;
    std::memcpy(&raw, data, 4);
    if ((raw & 1) == 0) return false;
    *out = arithmeticShiftRight1(raw);
    return true;
}

inline bool isTaggedValueType(ValueType type)
{
    return type == ValueType::V8Smi || type == ValueType::RubyFixnum;
}

inline bool hasValidTaggedSlot(ValueType type, const quint8 *data, size_t size)
{
    if (type == ValueType::V8Smi) {
        qint32 unused = 0;
        return size >= 4 && decodeV8Smi(data, &unused);
    }
    if (type == ValueType::RubyFixnum) {
        qint32 unused = 0;
        return size >= 4 && decodeRubyFixnum(data, &unused);
    }
    return true;
}

#ifdef Q_OS_WIN
using IsWow64Process2Fn = BOOL(WINAPI *)(HANDLE, USHORT *, USHORT *);
using K32GetProcessMemoryInfoFn = BOOL(WINAPI *)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);
using NtQueryInformationProcessFn = LONG(NTAPI *)(HANDLE, ULONG, PVOID, ULONG, PULONG);

struct UnicodeStringWin {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};

struct ProcessBasicInfoWin {
    PVOID Reserved1;
    PVOID PebBaseAddress;
    PVOID Reserved2[2];
    ULONG_PTR UniqueProcessId;
    ULONG_PTR InheritedFromUniqueProcessId;
};

QString queryProcessImagePath(HANDLE hProc)
{
    if (!hProc) return QString();
    std::wstring buf(1024u, L'\0');
    for (int attempt = 0; attempt < 4; ++attempt) {
        DWORD len = DWORD(buf.size());
        if (QueryFullProcessImageNameW(hProc, 0, buf.data(), &len)) {
            return QString::fromWCharArray(buf.data(), int(len));
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || buf.size() >= 32768u) {
            break;
        }
        buf.resize(buf.size() * 2u);
    }
    return QString();
}

QString queryProcessImagePath(DWORD pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return QString();
    const QString path = queryProcessImagePath(h);
    CloseHandle(h);
    return path;
}

quint64 queryProcessWorkingSet(HANDLE hProc)
{
    if (!hProc) return 0;
    static const auto fnGetMemInfo = reinterpret_cast<K32GetProcessMemoryInfoFn>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo"));
    if (!fnGetMemInfo) return 0;
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (fnGetMemInfo(hProc, &pmc, sizeof(pmc))) {
        return quint64(pmc.WorkingSetSize);
    }
    return 0;
}

quint64 queryProcessWorkingSet(DWORD pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    const quint64 ws = queryProcessWorkingSet(h);
    CloseHandle(h);
    return ws;
}

QString queryProcessCommandLine(HANDLE hProc)
{
    if (!hProc) return QString();
    static const auto fnNtQuery = reinterpret_cast<NtQueryInformationProcessFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    if (!fnNtQuery) return QString();

    constexpr ULONG kProcessCommandLineInformation = 60u;
    constexpr LONG kStatusInfoLengthMismatch = static_cast<LONG>(0xC0000004L);
    constexpr LONG kStatusBufferTooSmall = static_cast<LONG>(0xC0000023L);
    constexpr LONG kStatusBufferOverflow = static_cast<LONG>(0x80000005L);

    std::vector<quint8> buf(2048u);
    ULONG retLen = 0;
    LONG status = fnNtQuery(hProc, kProcessCommandLineInformation, buf.data(), ULONG(buf.size()), &retLen);
    if ((status == kStatusInfoLengthMismatch || status == kStatusBufferTooSmall || status == kStatusBufferOverflow)
        && retLen > 0 && retLen <= 1024u * 1024u) {
        buf.resize(size_t(retLen) + 64u);
        retLen = 0;
        status = fnNtQuery(hProc, kProcessCommandLineInformation, buf.data(), ULONG(buf.size()), &retLen);
    }
    if (status < 0 || buf.size() < sizeof(UnicodeStringWin)) return QString();

    const auto *us = reinterpret_cast<const UnicodeStringWin *>(buf.data());
    if (!us->Buffer || us->Length == 0 || (us->Length % sizeof(wchar_t)) != 0) return QString();

    const auto bufStart = reinterpret_cast<quintptr>(buf.data());
    const auto bufEnd = bufStart + buf.size();
    const auto strStart = reinterpret_cast<quintptr>(us->Buffer);
    if (strStart < bufStart || strStart >= bufEnd || size_t(bufEnd - strStart) < size_t(us->Length)) {
        return QString();
    }
    return QString::fromWCharArray(us->Buffer, int(us->Length / sizeof(wchar_t)));
}

QString queryProcessCommandLine(DWORD pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return QString();
    const QString cmd = queryProcessCommandLine(h);
    CloseHandle(h);
    return cmd;
}

qint64 queryParentPid(HANDLE hProc)
{
    if (!hProc) return 0;
    static const auto fnNtQuery = reinterpret_cast<NtQueryInformationProcessFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    if (!fnNtQuery) return 0;
    ProcessBasicInfoWin pbi{};
    ULONG retLen = 0;
    if (fnNtQuery(hProc, 0u /*ProcessBasicInformation*/, &pbi, sizeof(pbi), &retLen) >= 0) {
        return qint64(pbi.InheritedFromUniqueProcessId);
    }
    return 0;
}

QString normalizeExeGroupKey(const QString &exePath, const QString &exeName)
{
    if (!exePath.isEmpty()) {
        return QDir::cleanPath(exePath).replace(QLatin1Char('\\'), QLatin1Char('/')).toLower();
    }
    return exeName.trimmed().toLower();
}

int roleSortRank(const QString &role)
{
    if (role == QStringLiteral("renderer") || role == QStringLiteral("main")) return 0;
    if (role == QStringLiteral("browser")) return 1;
    return 2; // gpu, utility, crashpad
}

bool isAuxiliaryRole(const QString &role)
{
    return role == QStringLiteral("gpu")
        || role == QStringLiteral("utility")
        || role == QStringLiteral("crashpad");
}

QString detectProcessArch(HANDLE hProc)
{
    if (!hProc) return QStringLiteral("unknown");
    static const auto fnIsWow64Process2 = reinterpret_cast<IsWow64Process2Fn>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2"));
    if (fnIsWow64Process2) {
        USHORT processMachine = IMAGE_FILE_MACHINE_UNKNOWN;
        USHORT nativeMachine = IMAGE_FILE_MACHINE_UNKNOWN;
        if (fnIsWow64Process2(hProc, &processMachine, &nativeMachine)) {
            const USHORT effective = (processMachine == IMAGE_FILE_MACHINE_UNKNOWN) ? nativeMachine : processMachine;
            switch (effective) {
            case IMAGE_FILE_MACHINE_AMD64: return QStringLiteral("x64");
            case IMAGE_FILE_MACHINE_I386: return QStringLiteral("x86");
            case IMAGE_FILE_MACHINE_ARM64: return QStringLiteral("arm64");
            default: return QStringLiteral("unknown");
            }
        }
    }
    BOOL wow64 = FALSE;
    if (IsWow64Process(hProc, &wow64)) {
        if (wow64) return QStringLiteral("x86");
        SYSTEM_INFO si{};
        GetNativeSystemInfo(&si);
        if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) return QStringLiteral("x64");
        if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) return QStringLiteral("arm64");
        if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL) return QStringLiteral("x86");
    }
    return QStringLiteral("unknown");
}

QHash<DWORD, QString> collectVisibleWindowTitles()
{
    QHash<DWORD, QString> titles;
    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        if (!IsWindowVisible(hwnd)) return TRUE;
        const int len = GetWindowTextLengthW(hwnd);
        if (len <= 0) return TRUE;
        std::wstring buf(size_t(len) + 1u, L'\0');
        const int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
        if (copied <= 0) return TRUE;
        const QString title = QString::fromWCharArray(buf.c_str(), copied).trimmed();
        if (title.isEmpty()) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == 0) return TRUE;
        auto *map = reinterpret_cast<QHash<DWORD, QString> *>(lParam);
        const auto existing = map->value(pid);
        if (existing.isEmpty() || title.size() > existing.size())
            map->insert(pid, title);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&titles));
    return titles;
}

bool isNoiseProcess(const QString &exeNameLower)
{
    static const QSet<QString> kNoise{
        QStringLiteral("system"), QStringLiteral("registry"), QStringLiteral("memory compression"),
        QStringLiteral("smss.exe"), QStringLiteral("csrss.exe"), QStringLiteral("wininit.exe"),
        QStringLiteral("services.exe"), QStringLiteral("lsass.exe"), QStringLiteral("svchost.exe"),
        QStringLiteral("fontdrvhost.exe"), QStringLiteral("winlogon.exe"), QStringLiteral("dwm.exe"),
        QStringLiteral("conhost.exe"), QStringLiteral("explorer.exe"), QStringLiteral("sihost.exe"),
        QStringLiteral("taskhostw.exe"), QStringLiteral("ctfmon.exe"), QStringLiteral("searchhost.exe"),
        QStringLiteral("startmenuexperiencehost.exe"), QStringLiteral("shellexperiencehost.exe"),
        QStringLiteral("runtimebroker.exe"), QStringLiteral("applicationframehost.exe"),
        QStringLiteral("textinputhost.exe"), QStringLiteral("widgetservice.exe"), QStringLiteral("widgets.exe"),
        QStringLiteral("msedge.exe"), QStringLiteral("msedgewebview2.exe"), QStringLiteral("chrome.exe"),
        QStringLiteral("firefox.exe"), QStringLiteral("brave.exe"), QStringLiteral("opera.exe"),
        QStringLiteral("vivaldi.exe"), QStringLiteral("code.exe"), QStringLiteral("devenv.exe"),
        QStringLiteral("clion64.exe"), QStringLiteral("idea64.exe"), QStringLiteral("rider64.exe"),
        QStringLiteral("cursor.exe"), QStringLiteral("antigravity.exe"), QStringLiteral("windowsterminal.exe"),
        QStringLiteral("powershell.exe"), QStringLiteral("pwsh.exe"), QStringLiteral("cmd.exe"),
        QStringLiteral("openconsole.exe"), QStringLiteral("taskmgr.exe"), QStringLiteral("regedit.exe"),
        QStringLiteral("mmc.exe"), QStringLiteral("msiexec.exe"), QStringLiteral("spoolsv.exe"),
        QStringLiteral("audiodg.exe"), QStringLiteral("searchindexer.exe"), QStringLiteral("securityhealthsystray.exe"),
        QStringLiteral("msmpeng.exe"), QStringLiteral("nissrv.exe"), QStringLiteral("anongametools.exe"),
        QStringLiteral("dllhost.exe"), QStringLiteral("backgroundtaskhost.exe"), QStringLiteral("wmiprvse.exe"),
        QStringLiteral("dashost.exe"), QStringLiteral("unsecapp.exe"), QStringLiteral("lockapp.exe"),
        QStringLiteral("phoneexperiencehost.exe"), QStringLiteral("onedrive.exe"), QStringLiteral("discord.exe"),
        QStringLiteral("slack.exe"), QStringLiteral("teams.exe"), QStringLiteral("wechat.exe"),
        QStringLiteral("qq.exe"), QStringLiteral("steamwebhelper.exe"), QStringLiteral("steam.exe"),
        QStringLiteral("nvcontainer.exe"), QStringLiteral("nvidia share.exe"), QStringLiteral("crashpad_handler.exe")
    };
    return kNoise.contains(exeNameLower);
}

QList<MemoryCheatEngine::ModuleInfo> enumerateProcessModules(DWORD pid)
{
    QList<MemoryCheatEngine::ModuleInfo> mods;
    HANDLE snap = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 5; ++attempt) {
        snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snap != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_BAD_LENGTH) break;
        Sleep(10);
    }
    if (snap == INVALID_HANDLE_VALUE) return mods;

    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            MemoryCheatEngine::ModuleInfo info;
            info.name = QString::fromWCharArray(me.szModule);
            info.base = reinterpret_cast<quint64>(me.modBaseAddr);
            info.size = quint64(me.modBaseSize);
            mods.append(info);
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);

    std::sort(mods.begin(), mods.end(), [](const auto &a, const auto &b) {
        return a.base < b.base;
    });
    return mods;
}

bool isWritableProtect(DWORD protect)
{
    if (protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const DWORD base = protect & 0xFFu;
    return base == PAGE_READWRITE
        || base == PAGE_EXECUTE_READWRITE
        || base == PAGE_WRITECOPY
        || base == PAGE_EXECUTE_WRITECOPY;
}

bool isReadableProtect(DWORD protect)
{
    if (protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const DWORD base = protect & 0xFFu;
    return base == PAGE_READONLY
        || base == PAGE_READWRITE
        || base == PAGE_WRITECOPY
        || base == PAGE_EXECUTE_READ
        || base == PAGE_EXECUTE_READWRITE
        || base == PAGE_EXECUTE_WRITECOPY;
}

struct MemoryRegionSlice {
    quint64 base = 0;
    size_t size = 0;
};

QList<MemoryRegionSlice> enumerateRegions(HANDLE hProc, bool writableOnly,
                                          quint64 rangeStart = 0, quint64 rangeEnd = 0)
{
    QList<MemoryRegionSlice> regions;
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    quint64 addr = qMax<quint64>(reinterpret_cast<quint64>(si.lpMinimumApplicationAddress), rangeStart);
    const quint64 maxAddr = rangeEnd > 0
        ? qMin<quint64>(reinterpret_cast<quint64>(si.lpMaximumApplicationAddress), rangeEnd)
        : reinterpret_cast<quint64>(si.lpMaximumApplicationAddress);

    while (addr < maxAddr) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQueryEx(hProc, reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0)
            break;
        const quint64 regionBase = reinterpret_cast<quint64>(mbi.BaseAddress);
        const quint64 regionSize = quint64(mbi.RegionSize);
        if (regionSize == 0) break;

        if (mbi.State == MEM_COMMIT && (writableOnly ? isWritableProtect(mbi.Protect) : isReadableProtect(mbi.Protect))) {
            const quint64 start = qMax(regionBase, addr);
            const quint64 end = qMin(regionBase + regionSize, maxAddr);
            if (end > start) {
                regions.append({start, size_t(end - start)});
            }
        }
        const quint64 next = regionBase + regionSize;
        if (next <= addr) break;
        addr = next;
    }
    return regions;
}
#endif

int naturalAlignment(ValueType type)
{
    switch (type) {
    case ValueType::I8:
    case ValueType::U8:
    case ValueType::Utf8: return 1;
    case ValueType::I16:
    case ValueType::U16:
    case ValueType::Utf16: return 2;
    case ValueType::I32:
    case ValueType::U32:
    case ValueType::F32:
    case ValueType::V8Smi:
    case ValueType::RubyFixnum: return 4;
    case ValueType::I64:
    case ValueType::U64:
    case ValueType::F64: return 8;
    }
    return 4;
}

bool isStringType(ValueType type)
{
    return type == ValueType::Utf8 || type == ValueType::Utf16;
}

bool isFloatType(ValueType type)
{
    return type == ValueType::F32 || type == ValueType::F64;
}

bool parseDoubleFlexible(const QJsonValue &val, double *out, bool *isIntegerLooking = nullptr)
{
    if (!out) return false;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d)) return false;
        *out = d;
        if (isIntegerLooking) *isIntegerLooking = (std::floor(d) == d);
        return true;
    }
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.isEmpty()) return false;
        bool ok = false;
        if (s.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
            const quint64 u = s.mid(2).toULongLong(&ok, 16);
            if (!ok) return false;
            *out = double(u);
            if (isIntegerLooking) *isIntegerLooking = true;
            return true;
        }
        const double d = s.toDouble(&ok);
        if (!ok || !std::isfinite(d)) return false;
        *out = d;
        if (isIntegerLooking) *isIntegerLooking = !s.contains(QLatin1Char('.')) && !s.contains(QLatin1Char('e'), Qt::CaseInsensitive) && (std::floor(d) == d);
        return true;
    }
    return false;
}

bool parseSigned64Flexible(const QJsonValue &val, qint64 *out)
{
    if (!out) return false;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d) || std::floor(d) != d) return false;
        if (d < double(std::numeric_limits<qint64>::min()) || d > 9223372036854774784.0) return false;
        *out = val.toVariant().toLongLong();
        return true;
    }
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.isEmpty()) return false;
        bool ok = false;
        if (s.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
            const quint64 u = s.mid(2).toULongLong(&ok, 16);
            if (!ok) return false;
            *out = static_cast<qint64>(u);
            return true;
        }
        const qint64 v = s.toLongLong(&ok, 10);
        if (ok) {
            *out = v;
            return true;
        }
    }
    return false;
}

bool parseUnsigned64Flexible(const QJsonValue &val, quint64 *out)
{
    if (!out) return false;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d) || d < 0.0 || std::floor(d) != d) return false;
        *out = val.toVariant().toULongLong();
        return true;
    }
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.isEmpty()) return false;
        bool ok = false;
        if (s.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
            const quint64 u = s.mid(2).toULongLong(&ok, 16);
            if (!ok) return false;
            *out = u;
            return true;
        }
        const quint64 u = s.toULongLong(&ok, 10);
        if (ok) {
            *out = u;
            return true;
        }
    }
    return false;
}

bool encodeNumericValue(ValueType type, const QJsonValue &val, QByteArray *outBytes, QString *err = nullptr)
{
    if (!outBytes) return false;
    outBytes->clear();

    if (type == ValueType::Utf8) {
        const QByteArray utf8 = val.toVariant().toString().toUtf8();
        *outBytes = utf8;
        outBytes->append('\0');
        return true;
    }
    if (type == ValueType::Utf16) {
        const QString s = val.toVariant().toString();
        const int byteCount = (s.size() + 1) * 2;
        outBytes->resize(byteCount);
        std::memcpy(outBytes->data(), s.utf16(), size_t(byteCount));
        return true;
    }

    auto writeRaw = [&](auto v) {
        outBytes->resize(int(sizeof(v)));
        std::memcpy(outBytes->data(), &v, sizeof(v));
        return true;
    };

    if (type == ValueType::F32 || type == ValueType::F64) {
        double d = 0.0;
        if (!parseDoubleFlexible(val, &d)) {
            if (err) *err = QStringLiteral("invalid-float-value");
            return false;
        }
        if (type == ValueType::F32) return writeRaw(static_cast<float>(d));
        return writeRaw(d);
    }

    if (type == ValueType::U8 || type == ValueType::U16 || type == ValueType::U32 || type == ValueType::U64) {
        quint64 u = 0;
        if (!parseUnsigned64Flexible(val, &u)) {
            if (err) *err = QStringLiteral("invalid-unsigned-value");
            return false;
        }
        if (type == ValueType::U8) {
            if (u > 0xFFu) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
            return writeRaw(static_cast<quint8>(u));
        }
        if (type == ValueType::U16) {
            if (u > 0xFFFFu) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
            return writeRaw(static_cast<quint16>(u));
        }
        if (type == ValueType::U32) {
            if (u > 0xFFFFFFFFu) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
            return writeRaw(static_cast<quint32>(u));
        }
        return writeRaw(u);
    }

    qint64 s = 0;
    if (!parseSigned64Flexible(val, &s)) {
        if (err) *err = QStringLiteral("invalid-integer-value");
        return false;
    }
    if (type == ValueType::I8) {
        if (s < -128 || s > 127) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
        return writeRaw(static_cast<qint8>(s));
    }
    if (type == ValueType::I16) {
        if (s < -32768 || s > 32767) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
        return writeRaw(static_cast<qint16>(s));
    }
    if (type == ValueType::V8Smi) {
        if (s < kTagged31Min || s > kTagged31Max) {
            if (err) *err = QStringLiteral("value-out-of-range");
            return false;
        }
        const quint32 raw = static_cast<quint32>(static_cast<qint32>(s)) << 1;
        return writeRaw(raw);
    }
    if (type == ValueType::RubyFixnum) {
        if (s < kTagged31Min || s > kTagged31Max) {
            if (err) *err = QStringLiteral("value-out-of-range");
            return false;
        }
        const quint32 raw = (static_cast<quint32>(static_cast<qint32>(s)) << 1) | 1u;
        return writeRaw(raw);
    }
    if (type == ValueType::I32) {
        if (s < std::numeric_limits<qint32>::min() || s > std::numeric_limits<qint32>::max()) {
            if (err) *err = QStringLiteral("value-out-of-range");
            return false;
        }
        return writeRaw(static_cast<qint32>(s));
    }
    return writeRaw(s);
}

QJsonValue decodeNumericBytes(ValueType type, const quint8 *data, size_t size)
{
    if (!data) return QJsonValue();
    switch (type) {
    case ValueType::I8:
        if (size >= 1) { qint8 v = 0; std::memcpy(&v, data, 1); return QJsonValue(int(v)); }
        break;
    case ValueType::I16:
        if (size >= 2) { qint16 v = 0; std::memcpy(&v, data, 2); return QJsonValue(int(v)); }
        break;
    case ValueType::I32:
        if (size >= 4) { qint32 v = 0; std::memcpy(&v, data, 4); return QJsonValue(int(v)); }
        break;
    case ValueType::V8Smi:
        if (size >= 4) { qint32 v = 0; if (decodeV8Smi(data, &v)) return QJsonValue(int(v)); }
        break;
    case ValueType::RubyFixnum:
        if (size >= 4) { qint32 v = 0; if (decodeRubyFixnum(data, &v)) return QJsonValue(int(v)); }
        break;
    case ValueType::I64:
        if (size >= 8) { qint64 v = 0; std::memcpy(&v, data, 8); return QJsonValue(v); }
        break;
    case ValueType::U8:
        if (size >= 1) { quint8 v = 0; std::memcpy(&v, data, 1); return QJsonValue(int(v)); }
        break;
    case ValueType::U16:
        if (size >= 2) { quint16 v = 0; std::memcpy(&v, data, 2); return QJsonValue(int(v)); }
        break;
    case ValueType::U32:
        if (size >= 4) { quint32 v = 0; std::memcpy(&v, data, 4); return QJsonValue(qint64(v)); }
        break;
    case ValueType::U64:
        if (size >= 8) {
            quint64 v = 0; std::memcpy(&v, data, 8);
            if (v <= quint64(std::numeric_limits<qint64>::max())) return QJsonValue(qint64(v));
            return QJsonValue(QString::number(v));
        }
        break;
    case ValueType::F32:
        if (size >= 4) {
            float v = 0.0f; std::memcpy(&v, data, 4);
            return std::isfinite(v) ? QJsonValue(double(v)) : QJsonValue(QStringLiteral("NaN"));
        }
        break;
    case ValueType::F64:
        if (size >= 8) {
            double v = 0.0; std::memcpy(&v, data, 8);
            return std::isfinite(v) ? QJsonValue(v) : QJsonValue(QStringLiteral("NaN"));
        }
        break;
    case ValueType::Utf8: {
        size_t len = 0;
        while (len < size && data[len] != 0) ++len;
        return QJsonValue(QString::fromUtf8(reinterpret_cast<const char *>(data), int(len)));
    }
    case ValueType::Utf16: {
        const size_t chars = size / 2;
        const auto *u16 = reinterpret_cast<const char16_t *>(data);
        size_t len = 0;
        while (len < chars && u16[len] != 0) ++len;
        return QJsonValue(QString::fromUtf16(u16, int(len)));
    }
    }
    return QJsonValue();
}

bool readNumericAsDouble(ValueType type, const quint8 *data, double *out)
{
    if (!data || !out) return false;
    switch (type) {
    case ValueType::I8: { qint8 v; std::memcpy(&v, data, 1); *out = double(v); return true; }
    case ValueType::I16: { qint16 v; std::memcpy(&v, data, 2); *out = double(v); return true; }
    case ValueType::I32: { qint32 v; std::memcpy(&v, data, 4); *out = double(v); return true; }
    case ValueType::V8Smi: { qint32 v = 0; if (!decodeV8Smi(data, &v)) return false; *out = double(v); return true; }
    case ValueType::RubyFixnum: { qint32 v = 0; if (!decodeRubyFixnum(data, &v)) return false; *out = double(v); return true; }
    case ValueType::I64: { qint64 v; std::memcpy(&v, data, 8); *out = double(v); return true; }
    case ValueType::U8: { quint8 v; std::memcpy(&v, data, 1); *out = double(v); return true; }
    case ValueType::U16: { quint16 v; std::memcpy(&v, data, 2); *out = double(v); return true; }
    case ValueType::U32: { quint32 v; std::memcpy(&v, data, 4); *out = double(v); return true; }
    case ValueType::U64: { quint64 v; std::memcpy(&v, data, 8); *out = double(v); return true; }
    case ValueType::F32: { float v; std::memcpy(&v, data, 4); if (!std::isfinite(v)) return false; *out = double(v); return true; }
    case ValueType::F64: { double v; std::memcpy(&v, data, 8); if (!std::isfinite(v)) return false; *out = v; return true; }
    case ValueType::Utf8:
    case ValueType::Utf16: return false;
    }
    return false;
}

enum class CompareOp : quint8 {
    Exact = 0,
    Range,
    Unknown,
    Changed,
    Unchanged,
    Increased,
    Decreased,
    IncreasedBy,
    DecreasedBy
};

bool parseCompareOp(const QString &name, CompareOp *out)
{
    const QString k = name.trimmed().toLower();
    if (k.isEmpty() || k == QStringLiteral("exact")) { *out = CompareOp::Exact; return true; }
    if (k == QStringLiteral("range")) { *out = CompareOp::Range; return true; }
    if (k == QStringLiteral("unknown")) { *out = CompareOp::Unknown; return true; }
    if (k == QStringLiteral("changed")) { *out = CompareOp::Changed; return true; }
    if (k == QStringLiteral("unchanged")) { *out = CompareOp::Unchanged; return true; }
    if (k == QStringLiteral("increased")) { *out = CompareOp::Increased; return true; }
    if (k == QStringLiteral("decreased")) { *out = CompareOp::Decreased; return true; }
    if (k == QStringLiteral("increased_by")) { *out = CompareOp::IncreasedBy; return true; }
    if (k == QStringLiteral("decreased_by")) { *out = CompareOp::DecreasedBy; return true; }
    return false;
}

struct NumericQuery {
    CompareOp op = CompareOp::Exact;
    double target = 0.0;
    double targetMax = 0.0;
    double floatTol = 0.5;
    bool hasExactI64 = false;
    qint64 exactI64 = 0;
    bool hasExactU64 = false;
    quint64 exactU64 = 0;
};

bool matchesInitialNumeric(ValueType type, const quint8 *data, const NumericQuery &q)
{
    if (q.op == CompareOp::Exact) {
        switch (type) {
        case ValueType::I8: {
            if (!q.hasExactI64 || q.exactI64 < -128 || q.exactI64 > 127) return false;
            qint8 v; std::memcpy(&v, data, 1); return v == qint8(q.exactI64);
        }
        case ValueType::I16: {
            if (!q.hasExactI64 || q.exactI64 < -32768 || q.exactI64 > 32767) return false;
            qint16 v; std::memcpy(&v, data, 2); return v == qint16(q.exactI64);
        }
        case ValueType::I32: {
            if (!q.hasExactI64 || q.exactI64 < std::numeric_limits<qint32>::min() || q.exactI64 > std::numeric_limits<qint32>::max()) return false;
            qint32 v; std::memcpy(&v, data, 4); return v == qint32(q.exactI64);
        }
        case ValueType::V8Smi: {
            if (!q.hasExactI64 || q.exactI64 < kTagged31Min || q.exactI64 > kTagged31Max) return false;
            qint32 v = 0;
            return decodeV8Smi(data, &v) && v == qint32(q.exactI64);
        }
        case ValueType::RubyFixnum: {
            if (!q.hasExactI64 || q.exactI64 < kTagged31Min || q.exactI64 > kTagged31Max) return false;
            qint32 v = 0;
            return decodeRubyFixnum(data, &v) && v == qint32(q.exactI64);
        }
        case ValueType::I64: {
            if (!q.hasExactI64) return false;
            qint64 v; std::memcpy(&v, data, 8); return v == q.exactI64;
        }
        case ValueType::U8: {
            if (!q.hasExactU64 || q.exactU64 > 0xFFu) return false;
            quint8 v; std::memcpy(&v, data, 1); return v == quint8(q.exactU64);
        }
        case ValueType::U16: {
            if (!q.hasExactU64 || q.exactU64 > 0xFFFFu) return false;
            quint16 v; std::memcpy(&v, data, 2); return v == quint16(q.exactU64);
        }
        case ValueType::U32: {
            if (!q.hasExactU64 || q.exactU64 > 0xFFFFFFFFu) return false;
            quint32 v; std::memcpy(&v, data, 4); return v == quint32(q.exactU64);
        }
        case ValueType::U64: {
            if (!q.hasExactU64) return false;
            quint64 v; std::memcpy(&v, data, 8); return v == q.exactU64;
        }
        case ValueType::F32: {
            float v; std::memcpy(&v, data, 4);
            return std::isfinite(v) && std::fabs(double(v) - q.target) <= q.floatTol;
        }
        case ValueType::F64: {
            double v; std::memcpy(&v, data, 8);
            return std::isfinite(v) && std::fabs(v - q.target) <= q.floatTol;
        }
        case ValueType::Utf8:
        case ValueType::Utf16:
            return false;
        }
    }
    if (q.op == CompareOp::Range) {
        double v = 0.0;
        if (!readNumericAsDouble(type, data, &v)) return false;
        return v >= q.target && v <= q.targetMax;
    }
    return false;
}

bool matchesNarrowNumeric(ValueType type, const quint8 *oldData, const quint8 *newData, const NumericQuery &q)
{
    if (q.op == CompareOp::Exact || q.op == CompareOp::Range)
        return matchesInitialNumeric(type, newData, q);

    // Exact integer comparison when possible, double comparison for floats
    if (!isFloatType(type)) {
        if (type == ValueType::U64) {
            quint64 o = 0, n = 0;
            std::memcpy(&o, oldData, 8);
            std::memcpy(&n, newData, 8);
            switch (q.op) {
            case CompareOp::Changed: return n != o;
            case CompareOp::Unchanged: return n == o;
            case CompareOp::Increased: return n > o;
            case CompareOp::Decreased: return n < o;
            case CompareOp::IncreasedBy: return q.hasExactU64 && n >= o && (n - o) == q.exactU64;
            case CompareOp::DecreasedBy: return q.hasExactU64 && o >= n && (o - n) == q.exactU64;
            default: return false;
            }
        }
        auto readI64 = [](ValueType t, const quint8 *p, qint64 *out) -> bool {
            switch (t) {
            case ValueType::I8: { qint8 v; std::memcpy(&v, p, 1); *out = v; return true; }
            case ValueType::I16: { qint16 v; std::memcpy(&v, p, 2); *out = v; return true; }
            case ValueType::I32: { qint32 v; std::memcpy(&v, p, 4); *out = v; return true; }
            case ValueType::V8Smi: { qint32 v = 0; if (!decodeV8Smi(p, &v)) return false; *out = v; return true; }
            case ValueType::RubyFixnum: { qint32 v = 0; if (!decodeRubyFixnum(p, &v)) return false; *out = v; return true; }
            case ValueType::I64: { qint64 v; std::memcpy(&v, p, 8); *out = v; return true; }
            case ValueType::U8: { quint8 v; std::memcpy(&v, p, 1); *out = v; return true; }
            case ValueType::U16: { quint16 v; std::memcpy(&v, p, 2); *out = v; return true; }
            case ValueType::U32: { quint32 v; std::memcpy(&v, p, 4); *out = v; return true; }
            default: return false;
            }
        };
        auto signedDiffEquals = [](qint64 lhs, qint64 rhs, qint64 delta) -> bool {
            if (delta >= 0) {
                return lhs >= rhs
                    && (static_cast<quint64>(lhs) - static_cast<quint64>(rhs)) == static_cast<quint64>(delta);
            }
            const quint64 absDelta = quint64(0) - static_cast<quint64>(delta);
            return rhs > lhs
                && (static_cast<quint64>(rhs) - static_cast<quint64>(lhs)) == absDelta;
        };
        qint64 o = 0, n = 0;
        if (!readI64(type, oldData, &o) || !readI64(type, newData, &n)) return false;
        switch (q.op) {
        case CompareOp::Changed: return n != o;
        case CompareOp::Unchanged: return n == o;
        case CompareOp::Increased: return n > o;
        case CompareOp::Decreased: return n < o;
        case CompareOp::IncreasedBy: return q.hasExactI64 && signedDiffEquals(n, o, q.exactI64);
        case CompareOp::DecreasedBy: return q.hasExactI64 && signedDiffEquals(o, n, q.exactI64);
        default: return false;
        }
    }

    double o = 0.0, n = 0.0;
    if (!readNumericAsDouble(type, oldData, &o) || !readNumericAsDouble(type, newData, &n))
        return false;
    switch (q.op) {
    case CompareOp::Changed: return std::fabs(n - o) > kFloatDiffEpsilon;
    case CompareOp::Unchanged: return std::fabs(n - o) <= kFloatDiffEpsilon;
    case CompareOp::Increased: return (n - o) > kFloatDiffEpsilon;
    case CompareOp::Decreased: return (o - n) > kFloatDiffEpsilon;
    case CompareOp::IncreasedBy: return std::fabs((n - o) - q.target) <= q.floatTol;
    case CompareOp::DecreasedBy: return std::fabs((o - n) - q.target) <= q.floatTol;
    default: return false;
    }
}

QString formatSignedOffset(qint64 delta)
{
    if (delta >= 0)
        return QStringLiteral("+0x%1").arg(QString::number(quint64(delta), 16).toUpper());
    return QStringLiteral("-0x%1").arg(QString::number(quint64(0) - static_cast<quint64>(delta), 16).toUpper());
}

#pragma pack(push, 1)
struct SnapshotChunkHeader {
    quint64 baseAddress = 0;
    quint32 byteSize = 0;
    quint32 reserved = 0;
};
#pragma pack(pop)
static_assert(sizeof(SnapshotChunkHeader) == 16, "SnapshotChunkHeader must stay 16 bytes");

} // namespace

// ============================================================================
// Non-QObject thread-safe RAII temporary binary file (OS delete-on-close)
// ============================================================================
struct MemoryCheatEngine::TempBinaryFile {
#ifdef Q_OS_WIN
    HANDLE handle = INVALID_HANDLE_VALUE;

    TempBinaryFile() = default;
    ~TempBinaryFile() { close(); }
    TempBinaryFile(const TempBinaryFile &) = delete;
    TempBinaryFile &operator=(const TempBinaryFile &) = delete;

    bool isOpen() const { return handle != INVALID_HANDLE_VALUE; }

    void close()
    {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }

    bool open(const wchar_t *prefix)
    {
        close();
        wchar_t tempDir[MAX_PATH + 2]{};
        const DWORD dirLen = GetTempPathW(MAX_PATH + 1, tempDir);
        if (dirLen == 0 || dirLen > MAX_PATH) return false;

        static std::atomic<quint64> s_seq{0};
        const DWORD pid = GetCurrentProcessId();
        const ULONGLONG tick = GetTickCount64();
        const std::wstring dirStr(tempDir, size_t(dirLen));
        const QString prefixStr = QString::fromWCharArray(prefix);

        for (int attempt = 0; attempt < 32; ++attempt) {
            const quint64 seq = s_seq.fetch_add(1, std::memory_order_relaxed);
            const QString fileName = QStringLiteral("%1%2_%3_%4.bin")
                .arg(prefixStr)
                .arg(qulonglong(pid))
                .arg(qulonglong(tick))
                .arg(qulonglong(seq));
            const std::wstring fullPath = dirStr + fileName.toStdWString();
            HANDLE h = CreateFileW(
                fullPath.c_str(),
                GENERIC_READ | GENERIC_WRITE,
                0,
                nullptr,
                CREATE_NEW,
                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                handle = h;
                return true;
            }
            if (GetLastError() != ERROR_FILE_EXISTS) {
                return false;
            }
        }
        return false;
    }

    bool writeAll(const void *data, size_t bytes)
    {
        if (!isOpen()) return false;
        if (bytes == 0) return true;
        const auto *ptr = static_cast<const quint8 *>(data);
        size_t remaining = bytes;
        while (remaining > 0) {
            const DWORD chunk = static_cast<DWORD>(qMin<size_t>(remaining, 0x7FFFFFFFu));
            DWORD written = 0;
            if (!WriteFile(handle, ptr, chunk, &written, nullptr) || written == 0) {
                return false;
            }
            ptr += written;
            remaining -= size_t(written);
        }
        return true;
    }

    bool seek(quint64 offset)
    {
        if (!isOpen()) return false;
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(offset);
        return SetFilePointerEx(handle, li, nullptr, FILE_BEGIN) != FALSE;
    }

    bool pos(quint64 *outOffset) const
    {
        if (!isOpen()) return false;
        LARGE_INTEGER zero{};
        LARGE_INTEGER cur{};
        if (!SetFilePointerEx(handle, zero, &cur, FILE_CURRENT)) return false;
        if (outOffset) *outOffset = static_cast<quint64>(cur.QuadPart);
        return true;
    }

    bool readUpTo(void *buf, size_t maxBytes, size_t *outRead)
    {
        if (outRead) *outRead = 0;
        if (!isOpen()) return false;
        if (maxBytes == 0) return true;
        auto *ptr = static_cast<quint8 *>(buf);
        size_t total = 0;
        while (total < maxBytes) {
            const DWORD chunk = static_cast<DWORD>(qMin<size_t>(maxBytes - total, 0x7FFFFFFFu));
            DWORD got = 0;
            if (!ReadFile(handle, ptr + total, chunk, &got, nullptr)) {
                if (outRead) *outRead = total;
                return false;
            }
            if (got == 0) break;
            total += size_t(got);
        }
        if (outRead) *outRead = total;
        return true;
    }

    bool readExact(void *buf, size_t bytes)
    {
        size_t got = 0;
        return readUpTo(buf, bytes, &got) && got == bytes;
    }
#else
    std::FILE *fp = nullptr;

    TempBinaryFile() = default;
    ~TempBinaryFile() { close(); }
    TempBinaryFile(const TempBinaryFile &) = delete;
    TempBinaryFile &operator=(const TempBinaryFile &) = delete;

    bool isOpen() const { return fp != nullptr; }
    void close() { if (fp) { std::fclose(fp); fp = nullptr; } }
    bool open(const wchar_t *) { close(); fp = std::tmpfile(); return fp != nullptr; }
    bool writeAll(const void *data, size_t bytes) { return isOpen() && (bytes == 0 || std::fwrite(data, 1, bytes, fp) == bytes); }
    bool seek(quint64 offset) { return isOpen() && std::fseek(fp, long(offset), SEEK_SET) == 0; }
    bool pos(quint64 *outOffset) const
    {
        if (!isOpen()) return false;
        const long p = std::ftell(fp);
        if (p < 0) return false;
        if (outOffset) *outOffset = quint64(p);
        return true;
    }
    bool readUpTo(void *buf, size_t maxBytes, size_t *outRead)
    {
        if (outRead) *outRead = 0;
        if (!isOpen()) return false;
        const size_t got = std::fread(buf, 1, maxBytes, fp);
        if (outRead) *outRead = got;
        return std::ferror(fp) == 0;
    }
    bool readExact(void *buf, size_t bytes)
    {
        size_t got = 0;
        return readUpTo(buf, bytes, &got) && got == bytes;
    }
#endif
};

// ============================================================================
// ProcessInfo
// ============================================================================
QJsonObject MemoryCheatEngine::ProcessInfo::toJson() const
{
    const QString effRole = role.isEmpty() ? QStringLiteral("main") : role;
    const QString effEngine = engineHint.isEmpty() ? QStringLiteral("native") : engineHint;
    QJsonObject obj{
        {"pid", pid},
        {"parentPid", parentPid},
        {"name", name},
        {"exePath", exePath},
        {"windowTitle", windowTitle},
        {"arch", arch},
        {"role", effRole},
        {"engineHint", effEngine},
        {"encodingHint", MemoryCheatEngine::encodingHintForEngine(effEngine)},
        {"workingSetBytes", qint64(workingSetBytes)},
        {"attachable", attachable},
        {"mainModuleBase", mainModuleBase ? MemoryCheatEngine::formatAddress(mainModuleBase) : QString()}
    };
    if (recommendedPid > 0) {
        obj.insert(QStringLiteral("recommendedPid"), recommendedPid);
    }
    return obj;
}

// ============================================================================
// MemoryCheatEngine lifecycle
// ============================================================================
MemoryCheatEngine::MemoryCheatEngine(QObject *parent)
    : QObject(parent)
    , m_patcher(std::make_unique<MemoryCodePatcher>())
{
    m_freezeClock.start();
    m_freezeTimer = new QTimer(this);
    m_freezeTimer->setTimerType(Qt::PreciseTimer);
    connect(m_freezeTimer, &QTimer::timeout, this, &MemoryCheatEngine::onFreezeTick);
}

MemoryCheatEngine::~MemoryCheatEngine()
{
    detach();
}

// ============================================================================
// Static helpers
// ============================================================================
bool MemoryCheatEngine::parseValueType(const QString &name, ValueType *out)
{
    if (!out) return false;
    const QString k = name.trimmed().toLower();
    if (k == QStringLiteral("i8") || k == QStringLiteral("int8") || k == QStringLiteral("sbyte")) { *out = ValueType::I8; return true; }
    if (k == QStringLiteral("i16") || k == QStringLiteral("int16") || k == QStringLiteral("short")) { *out = ValueType::I16; return true; }
    if (k == QStringLiteral("i32") || k == QStringLiteral("int32") || k == QStringLiteral("int")) { *out = ValueType::I32; return true; }
    if (k == QStringLiteral("i64") || k == QStringLiteral("int64") || k == QStringLiteral("long")) { *out = ValueType::I64; return true; }
    if (k == QStringLiteral("u8") || k == QStringLiteral("uint8") || k == QStringLiteral("byte")) { *out = ValueType::U8; return true; }
    if (k == QStringLiteral("u16") || k == QStringLiteral("uint16") || k == QStringLiteral("ushort")) { *out = ValueType::U16; return true; }
    if (k == QStringLiteral("u32") || k == QStringLiteral("uint32") || k == QStringLiteral("uint")) { *out = ValueType::U32; return true; }
    if (k == QStringLiteral("u64") || k == QStringLiteral("uint64") || k == QStringLiteral("ulong")) { *out = ValueType::U64; return true; }
    if (k == QStringLiteral("f32") || k == QStringLiteral("float") || k == QStringLiteral("single")) { *out = ValueType::F32; return true; }
    if (k == QStringLiteral("f64") || k == QStringLiteral("double")) { *out = ValueType::F64; return true; }
    if (k == QStringLiteral("utf8") || k == QStringLiteral("string") || k == QStringLiteral("ascii")) { *out = ValueType::Utf8; return true; }
    if (k == QStringLiteral("utf16") || k == QStringLiteral("wstring") || k == QStringLiteral("unicode")) { *out = ValueType::Utf16; return true; }
    if (k == QStringLiteral("v8_smi") || k == QStringLiteral("v8smi") || k == QStringLiteral("smi")) { *out = ValueType::V8Smi; return true; }
    if (k == QStringLiteral("ruby_fixnum") || k == QStringLiteral("rubyfixnum") || k == QStringLiteral("fixnum") || k == QStringLiteral("rgss")) { *out = ValueType::RubyFixnum; return true; }
    return false;
}

QString MemoryCheatEngine::valueTypeName(ValueType type)
{
    switch (type) {
    case ValueType::I8: return QStringLiteral("i8");
    case ValueType::I16: return QStringLiteral("i16");
    case ValueType::I32: return QStringLiteral("i32");
    case ValueType::I64: return QStringLiteral("i64");
    case ValueType::U8: return QStringLiteral("u8");
    case ValueType::U16: return QStringLiteral("u16");
    case ValueType::U32: return QStringLiteral("u32");
    case ValueType::U64: return QStringLiteral("u64");
    case ValueType::F32: return QStringLiteral("f32");
    case ValueType::F64: return QStringLiteral("f64");
    case ValueType::Utf8: return QStringLiteral("utf8");
    case ValueType::Utf16: return QStringLiteral("utf16");
    case ValueType::V8Smi: return QStringLiteral("v8_smi");
    case ValueType::RubyFixnum: return QStringLiteral("ruby_fixnum");
    }
    return QStringLiteral("i32");
}

int MemoryCheatEngine::valueTypeByteSize(ValueType type)
{
    switch (type) {
    case ValueType::I8:
    case ValueType::U8: return 1;
    case ValueType::I16:
    case ValueType::U16: return 2;
    case ValueType::I32:
    case ValueType::U32:
    case ValueType::F32:
    case ValueType::V8Smi:
    case ValueType::RubyFixnum: return 4;
    case ValueType::I64:
    case ValueType::U64:
    case ValueType::F64: return 8;
    case ValueType::Utf8:
    case ValueType::Utf16: return 0;
    }
    return 0;
}

bool MemoryCheatEngine::parseAddress(const QJsonValue &val, quint64 *out)
{
    if (!out) return false;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d) || d < 0.0 || std::floor(d) != d) return false;
        *out = static_cast<quint64>(d);
        return true;
    }
    if (val.isString()) {
        QString s = val.toString().trimmed();
        if (s.isEmpty()) return false;
        bool ok = false;
        if (s.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
            const quint64 v = s.mid(2).toULongLong(&ok, 16);
            if (!ok) return false;
            *out = v;
            return true;
        }
        static const QRegularExpression hexLetter(QStringLiteral("[a-fA-F]"));
        if (s.contains(hexLetter)) {
            const quint64 v = s.toULongLong(&ok, 16);
            if (!ok) return false;
            *out = v;
            return true;
        }
        const quint64 v = s.toULongLong(&ok, 10);
        if (!ok) return false;
        *out = v;
        return true;
    }
    return false;
}

QString MemoryCheatEngine::formatAddress(quint64 address)
{
    return QStringLiteral("0x%1").arg(QString::number(address, 16).toUpper());
}

QString MemoryCheatEngine::detectProcessRole(const QString &cmdLine, bool hasRendererSibling)
{
    if (cmdLine.contains(QStringLiteral("--type=renderer"), Qt::CaseInsensitive))
        return QStringLiteral("renderer");
    if (cmdLine.contains(QStringLiteral("--type=gpu-process"), Qt::CaseInsensitive))
        return QStringLiteral("gpu");
    if (cmdLine.contains(QStringLiteral("--type=utility"), Qt::CaseInsensitive))
        return QStringLiteral("utility");
    if (cmdLine.contains(QStringLiteral("--type=crashpad-handler"), Qt::CaseInsensitive))
        return QStringLiteral("crashpad");
    if (hasRendererSibling)
        return QStringLiteral("browser");
    return QStringLiteral("main");
}

QString MemoryCheatEngine::detectEngineHint(const QString &exePath)
{
    return engine::kindToHintString(engine::detect(exePath).kind);
}

QList<MemoryCheatEngine::ValueType> MemoryCheatEngine::autoScanTypesForEngine(const QString &engineHint)
{
    const QString h = engineHint.trimmed().toLower();
    if (h == QLatin1String("rpgmaker-mz")
        || h == QLatin1String("rpgmaker-mv")
        || h == QLatin1String("nwjs-electron")
        || h == QLatin1String("tyrano")
        || h == QLatin1String("html-web")) {
        return {ValueType::V8Smi, ValueType::F64, ValueType::I32};
    }
    if (h == QLatin1String("rpgmaker-ruby")) {
        return {ValueType::RubyFixnum, ValueType::I32, ValueType::F64};
    }
    if (h == QLatin1String("gamemaker") || h == QLatin1String("love-lua")) {
        return {ValueType::F64, ValueType::I32};
    }
    if (h == QLatin1String("godot")) {
        return {ValueType::I64, ValueType::F64, ValueType::I32, ValueType::F32};
    }
    if (h == QLatin1String("kirikiri")
        || h == QLatin1String("wolf-rpg")
        || h == QLatin1String("unreal")
        || h == QLatin1String("artemis")
        || h == QLatin1String("cocos2dx")
        || h == QLatin1String("siglus")
        || h == QLatin1String("yuris")
        || h == QLatin1String("alicesoft")
        || h == QLatin1String("bgi-advhd")) {
        return {ValueType::I32, ValueType::F32, ValueType::F64};
    }
    if (h == QLatin1String("java")) {
        return {ValueType::I32, ValueType::F64};
    }
    return {ValueType::I32, ValueType::F32, ValueType::F64, ValueType::I64};
}

QString MemoryCheatEngine::encodingHintForEngine(const QString &engineHint)
{
    const QString h = engineHint.trimmed().toLower();
    if (h == QLatin1String("rpgmaker-mz")
        || h == QLatin1String("rpgmaker-mv")
        || h == QLatin1String("nwjs-electron")
        || h == QLatin1String("tyrano")
        || h == QLatin1String("html-web")) {
        return QStringLiteral("v8_smi (2*n) / f64 / i32 (handled automatically by type=\"auto\")");
    }
    if (h == QLatin1String("rpgmaker-ruby")) {
        return QStringLiteral("ruby_fixnum (2*n+1) / i32 / f64 (handled automatically by type=\"auto\")");
    }
    if (h == QLatin1String("gamemaker") || h == QLatin1String("love-lua")) {
        return QStringLiteral("f64 (double) / i32 (handled automatically by type=\"auto\")");
    }
    if (h == QLatin1String("godot")) {
        return QStringLiteral("i64 / f64 / i32 / f32 (handled automatically by type=\"auto\")");
    }
    if (h == QLatin1String("kirikiri")
        || h == QLatin1String("wolf-rpg")
        || h == QLatin1String("unreal")
        || h == QLatin1String("artemis")
        || h == QLatin1String("cocos2dx")
        || h == QLatin1String("siglus")
        || h == QLatin1String("yuris")
        || h == QLatin1String("alicesoft")
        || h == QLatin1String("bgi-advhd")) {
        return QStringLiteral("i32 / f32 / f64 (handled automatically by type=\"auto\")");
    }
    if (h == QLatin1String("java")) {
        return QStringLiteral("i32 / f64 (handled automatically by type=\"auto\")");
    }
    return QStringLiteral("standard (i32 / f32 / f64 / i64)");
}

// ============================================================================
// Process enumeration & attach/detach
// ============================================================================
QList<MemoryCheatEngine::ProcessInfo> MemoryCheatEngine::listGameProcesses(const QString &nameFilter) const
{
    QList<ProcessInfo> result;
#ifdef Q_OS_WIN
    const DWORD selfPid = GetCurrentProcessId();
    const QString filter = nameFilter.trimmed();
    const QHash<DWORD, QString> windowTitles = collectVisibleWindowTitles();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return result;

    struct RawProc {
        DWORD pid = 0;
        DWORD parentPid = 0;
        QString exeName;
        QString exeNameLower;
        QString windowTitle;
        bool directMatch = false;
    };
    QList<RawProc> rawList;
    QSet<QString> matchedExeNames;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4 || pe.th32ProcessID == selfPid)
                continue;
            const QString exeName = QString::fromWCharArray(pe.szExeFile);
            const QString exeLower = exeName.toLower();
            const QString title = windowTitles.value(pe.th32ProcessID);
            if (filter.isEmpty()) {
                if (isNoiseProcess(exeLower)) continue;
            }
            const bool direct = filter.isEmpty()
                || exeName.contains(filter, Qt::CaseInsensitive)
                || title.contains(filter, Qt::CaseInsensitive);
            if (direct && !filter.isEmpty()) {
                matchedExeNames.insert(exeLower);
            }
            rawList.append(RawProc{pe.th32ProcessID, pe.th32ParentProcessID, exeName, exeLower, title, direct});
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    struct ProbedProc {
        ProcessInfo info;
        QString cmdLine;
        QString groupKey;
    };
    QList<ProbedProc> probed;
    probed.reserve(rawList.size());

    for (const auto &raw : std::as_const(rawList)) {
        if (!filter.isEmpty() && !raw.directMatch && !matchedExeNames.contains(raw.exeNameLower))
            continue;

        ProbedProc entry;
        entry.info.pid = qint64(raw.pid);
        entry.info.parentPid = qint64(raw.parentPid);
        entry.info.name = raw.exeName;
        entry.info.windowTitle = raw.windowTitle;

        HANDLE hProbe = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION, FALSE, raw.pid);
        if (hProbe) {
            entry.info.attachable = true;
            entry.info.arch = detectProcessArch(hProbe);
            entry.info.exePath = queryProcessImagePath(hProbe);
            entry.info.workingSetBytes = queryProcessWorkingSet(hProbe);
            entry.cmdLine = queryProcessCommandLine(hProbe);
            const auto mods = enumerateProcessModules(raw.pid);
            for (const auto &m : mods) {
                if (m.name.compare(raw.exeName, Qt::CaseInsensitive) == 0) {
                    entry.info.mainModuleBase = m.base;
                    break;
                }
            }
            if (entry.info.mainModuleBase == 0 && !mods.isEmpty())
                entry.info.mainModuleBase = mods.first().base;
            CloseHandle(hProbe);
        } else {
            entry.info.attachable = false;
            HANDLE hQuery = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, raw.pid);
            if (hQuery) {
                entry.info.arch = detectProcessArch(hQuery);
                entry.info.exePath = queryProcessImagePath(hQuery);
                entry.info.workingSetBytes = queryProcessWorkingSet(hQuery);
                entry.cmdLine = queryProcessCommandLine(hQuery);
                CloseHandle(hQuery);
            } else {
                entry.info.arch = QStringLiteral("unknown");
            }
        }
        entry.groupKey = normalizeExeGroupKey(entry.info.exePath, entry.info.name);
        probed.append(std::move(entry));
    }

    // Group indices by normalized executable path / lowercase exe name
    QHash<QString, QList<int>> groups;
    for (int i = 0; i < probed.size(); ++i) {
        groups[probed[i].groupKey].append(i);
    }

    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        const QList<int> &indices = it.value();
        bool hasRenderer = false;
        QString groupExePath;
        for (int idx : indices) {
            if (groupExePath.isEmpty() && !probed[idx].info.exePath.isEmpty())
                groupExePath = probed[idx].info.exePath;
            if (probed[idx].cmdLine.contains(QStringLiteral("--type=renderer"), Qt::CaseInsensitive))
                hasRenderer = true;
        }
        const QString engineHint = detectEngineHint(groupExePath);

        int bestRendererIdx = -1;
        QString browserTitle;
        for (int idx : indices) {
            ProbedProc &p = probed[idx];
            p.info.engineHint = engineHint;
            p.info.role = detectProcessRole(p.cmdLine, hasRenderer);
            if (p.info.role == QStringLiteral("browser") && !p.info.windowTitle.isEmpty()) {
                if (browserTitle.isEmpty() || p.info.windowTitle.size() > browserTitle.size())
                    browserTitle = p.info.windowTitle;
            }
            if (p.info.role == QStringLiteral("renderer")) {
                if (bestRendererIdx < 0) {
                    bestRendererIdx = idx;
                } else {
                    const ProcessInfo &curBest = probed[bestRendererIdx].info;
                    if (p.info.attachable != curBest.attachable) {
                        if (p.info.attachable) bestRendererIdx = idx;
                    } else if (p.info.workingSetBytes > curBest.workingSetBytes) {
                        bestRendererIdx = idx;
                    }
                }
            }
        }

        if (bestRendererIdx >= 0) {
            const qint64 bestPid = probed[bestRendererIdx].info.pid;
            for (int idx : indices) {
                if (probed[idx].info.role == QStringLiteral("browser")) {
                    probed[idx].info.recommendedPid = bestPid;
                }
            }
            if (!browserTitle.isEmpty() && probed[bestRendererIdx].info.windowTitle.isEmpty()) {
                probed[bestRendererIdx].info.windowTitle = browserTitle + QStringLiteral(" [JS Renderer]");
            }
        }
    }

    result.reserve(probed.size());
    for (const auto &p : std::as_const(probed)) {
        if (filter.isEmpty()) {
            if (isAuxiliaryRole(p.info.role)) continue;
        } else {
            if (!p.info.name.contains(filter, Qt::CaseInsensitive)
                && !p.info.windowTitle.contains(filter, Qt::CaseInsensitive)) {
                continue;
            }
        }
        result.append(p.info);
    }

    std::sort(result.begin(), result.end(), [](const ProcessInfo &a, const ProcessInfo &b) {
        const bool aHasWin = !a.windowTitle.isEmpty();
        const bool bHasWin = !b.windowTitle.isEmpty();
        if (aHasWin != bHasWin) return aHasWin;
        if (a.attachable != b.attachable) return a.attachable;
        const int aRank = roleSortRank(a.role);
        const int bRank = roleSortRank(b.role);
        if (aRank != bRank) return aRank < bRank;
        if (a.workingSetBytes != b.workingSetBytes) return a.workingSetBytes > b.workingSetBytes;
        const int cmp = a.name.compare(b.name, Qt::CaseInsensitive);
        if (cmp != 0) return cmp < 0;
        return a.pid < b.pid;
    });
#else
    Q_UNUSED(nameFilter);
#endif
    return result;
}

qint64 MemoryCheatEngine::resolveRecommendedRendererPid(qint64 pid) const
{
#ifdef Q_OS_WIN
    if (pid <= 0 || pid > qint64(std::numeric_limits<DWORD>::max())) return 0;
    const DWORD targetPid = DWORD(pid);
    const DWORD selfPid = GetCurrentProcessId();

    const QString targetExePath = queryProcessImagePath(targetPid);
    const QString targetCmd = queryProcessCommandLine(targetPid);
    if (detectProcessRole(targetCmd, false) != QStringLiteral("main")) {
        return 0; // Already a typed child (renderer/gpu/utility/crashpad)
    }

    QString targetName = targetExePath.isEmpty() ? QString() : QFileInfo(targetExePath).fileName();
    const QString targetKey = normalizeExeGroupKey(targetExePath, targetName);

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    // If exePath wasn't obtainable, resolve exeName from snapshot
    QList<QPair<DWORD, QString>> candidates;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            const QString exeName = QString::fromWCharArray(pe.szExeFile);
            if (pe.th32ProcessID == targetPid) {
                if (targetName.isEmpty()) targetName = exeName;
                continue;
            }
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4 || pe.th32ProcessID == selfPid)
                continue;
            candidates.append({pe.th32ProcessID, exeName});
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    const QString effectiveKey = targetKey.isEmpty() ? targetName.toLower() : targetKey;
    if (effectiveKey.isEmpty()) return 0;

    qint64 bestPid = 0;
    quint64 bestWs = 0;
    bool bestAttachable = false;

    for (const auto &[candPid, candName] : std::as_const(candidates)) {
        if (!targetName.isEmpty() && candName.compare(targetName, Qt::CaseInsensitive) != 0)
            continue;
        HANDLE hQuery = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, candPid);
        if (!hQuery) continue;
        const QString candExePath = queryProcessImagePath(hQuery);
        const QString candKey = normalizeExeGroupKey(candExePath, candName);
        if (candKey != effectiveKey) {
            CloseHandle(hQuery);
            continue;
        }
        const QString candCmd = queryProcessCommandLine(hQuery);
        const quint64 candWs = queryProcessWorkingSet(hQuery);
        CloseHandle(hQuery);

        if (detectProcessRole(candCmd, false) != QStringLiteral("renderer")) continue;

        bool attachable = false;
        HANDLE hAttach = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION, FALSE, candPid);
        if (hAttach) {
            attachable = true;
            CloseHandle(hAttach);
        }

        if (bestPid == 0
            || (attachable && !bestAttachable)
            || (attachable == bestAttachable && candWs > bestWs)) {
            bestPid = qint64(candPid);
            bestWs = candWs;
            bestAttachable = attachable;
        }
    }
    return bestPid;
#else
    Q_UNUSED(pid);
    return 0;
#endif
}

bool MemoryCheatEngine::attach(qint64 pid, QString *err, const QString &engineHintOverride)
{
    detach();
#ifdef Q_OS_WIN
    if (pid <= 0 || pid > qint64(std::numeric_limits<DWORD>::max()) || pid == qint64(GetCurrentProcessId())) {
        if (err) *err = QStringLiteral("Invalid target PID (must be within valid 32-bit PID range and not self).");
        return false;
    }

    bool hasSync = true;
    HANDLE hProc = OpenProcess(
        PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION | SYNCHRONIZE,
        FALSE, DWORD(pid));
    if (!hProc) {
        hasSync = false;
        hProc = OpenProcess(
            PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION,
            FALSE, DWORD(pid));
    }
    if (!hProc) {
        const DWORD lastErr = GetLastError();
        if (err) {
            if (lastErr == ERROR_ACCESS_DENIED) {
                *err = QStringLiteral("Access denied opening PID %1 (error 5). The target process may require administrator privileges or be protected.").arg(pid);
            } else {
                *err = QStringLiteral("Failed to open PID %1 (Win32 error %2).").arg(pid).arg(lastErr);
            }
        }
        return false;
    }

    DWORD exitCode = 0;
    if (!GetExitCodeProcess(hProc, &exitCode) || exitCode != STILL_ACTIVE
        || (hasSync && WaitForSingleObject(hProc, 0) == WAIT_OBJECT_0)) {
        CloseHandle(hProc);
        if (err) *err = QStringLiteral("Target process PID %1 has already exited.").arg(pid);
        return false;
    }

    m_processHandle = hProc;
    m_hasSynchronize = hasSync;

    // Resolve process metadata
    m_attached = ProcessInfo{};
    m_attached.pid = pid;
    m_attached.parentPid = queryParentPid(hProc);
    m_attached.attachable = true;
    m_attached.arch = detectProcessArch(hProc);
    m_attached.workingSetBytes = queryProcessWorkingSet(hProc);
    m_is64Bit = (m_attached.arch == QStringLiteral("x64") || m_attached.arch == QStringLiteral("arm64"));

    m_attached.exePath = queryProcessImagePath(hProc);
    if (!m_attached.exePath.isEmpty()) {
        m_attached.name = QFileInfo(m_attached.exePath).fileName();
    }
    const QString cmdLine = queryProcessCommandLine(hProc);
    m_attached.recommendedPid = resolveRecommendedRendererPid(pid);
    m_attached.role = detectProcessRole(cmdLine, m_attached.recommendedPid > 0);
    m_attached.engineHint = detectEngineHint(m_attached.exePath);
    const QString overrideHint = engineHintOverride.trimmed().toLower();
    if (!overrideHint.isEmpty() && overrideHint != QLatin1String("native") && overrideHint != QLatin1String("unknown")) {
        m_attached.engineHint = overrideHint;
    }

    const auto titles = collectVisibleWindowTitles();
    m_attached.windowTitle = titles.value(DWORD(pid));

    refreshModules();
    for (const auto &m : std::as_const(m_modules)) {
        if (!m_attached.name.isEmpty() && m.name.compare(m_attached.name, Qt::CaseInsensitive) == 0) {
            m_attached.mainModuleBase = m.base;
        }
        if (m_attached.engineHint == QStringLiteral("native")) {
            const QString modLower = m.name.toLower();
            if (modLower == QStringLiteral("nw.dll") || modLower == QStringLiteral("nw_elf.dll")
                || modLower == QStringLiteral("node.dll") || modLower == QStringLiteral("v8.dll")
                || modLower == QStringLiteral("libcef.dll")) {
                m_attached.engineHint = QStringLiteral("nwjs-electron");
            } else if (modLower == QStringLiteral("unityplayer.dll")) {
                m_attached.engineHint = QStringLiteral("unity");
            } else if (modLower.startsWith(QStringLiteral("rgss")) && modLower.endsWith(QStringLiteral(".dll"))) {
                m_attached.engineHint = QStringLiteral("rpgmaker-ruby");
            } else if (modLower == QStringLiteral("libcocos2d.dll")) {
                m_attached.engineHint = QStringLiteral("cocos2dx");
            } else if (modLower == QStringLiteral("krmovie.dll") || modLower == QStringLiteral("krdevui.dll")) {
                m_attached.engineHint = QStringLiteral("kirikiri");
            } else if (modLower == QStringLiteral("advhdlang.dll")) {
                m_attached.engineHint = QStringLiteral("bgi-advhd");
            } else if (modLower == QStringLiteral("jvm.dll")) {
                m_attached.engineHint = QStringLiteral("java");
            } else if (modLower == QStringLiteral("love.dll") || modLower == QStringLiteral("lua51.dll")
                       || modLower == QStringLiteral("lua54.dll") || modLower == QStringLiteral("lua53.dll")
                       || modLower == QStringLiteral("luajit.dll")) {
                m_attached.engineHint = QStringLiteral("love-lua");
            }
        }
    }
    if (m_attached.mainModuleBase == 0 && !m_modules.isEmpty()) {
        m_attached.mainModuleBase = m_modules.first().base;
        if (m_attached.name.isEmpty()) m_attached.name = m_modules.first().name;
    }
    return true;
#else
    Q_UNUSED(pid);
    Q_UNUSED(engineHintOverride);
    if (err) *err = QStringLiteral("MemoryCheatEngine is only supported on Windows.");
    return false;
#endif
}

void MemoryCheatEngine::detach()
{
    clearFreezes();
    m_undoStack.clear();
    resetScanState();
#ifdef Q_OS_WIN
    if (m_processHandle) {
        if (m_patcher) {
            HANDLE hProc = static_cast<HANDLE>(m_processHandle);
            DWORD exitCode = 0;
            const bool alive = GetExitCodeProcess(hProc, &exitCode)
                && exitCode == STILL_ACTIVE
                && (!m_hasSynchronize || WaitForSingleObject(hProc, 0) == WAIT_TIMEOUT);
            if (alive) {
                m_patcher->revertAllPatches(m_processHandle);
            }
            m_patcher->clearRecords();
        }
        CloseHandle(static_cast<HANDLE>(m_processHandle));
        m_processHandle = nullptr;
    } else if (m_patcher) {
        m_patcher->clearRecords();
    }
#else
    if (m_patcher) m_patcher->clearRecords();
#endif
    m_hasSynchronize = false;
    m_is64Bit = true;
    m_attached = ProcessInfo{};
    m_modules.clear();
}

bool MemoryCheatEngine::isAttached() const
{
#ifdef Q_OS_WIN
    if (!m_processHandle) return false;
    HANDLE hProc = static_cast<HANDLE>(m_processHandle);
    DWORD exitCode = 0;
    const bool alive = GetExitCodeProcess(hProc, &exitCode)
        && exitCode == STILL_ACTIVE
        && (!m_hasSynchronize || WaitForSingleObject(hProc, 0) == WAIT_TIMEOUT);
    if (!alive) {
        const_cast<MemoryCheatEngine *>(this)->detach();
        return false;
    }
    return true;
#else
    return false;
#endif
}

MemoryCheatEngine::ProcessInfo MemoryCheatEngine::attachedProcess() const
{
    if (!isAttached()) return ProcessInfo{};
    return m_attached;
}

QList<MemoryCheatEngine::ModuleInfo> MemoryCheatEngine::modules() const
{
    if (!isAttached()) return {};
    return m_modules;
}

void MemoryCheatEngine::refreshModules()
{
#ifdef Q_OS_WIN
    if (!m_processHandle || m_attached.pid <= 0) {
        m_modules.clear();
        return;
    }
    m_modules = enumerateProcessModules(DWORD(m_attached.pid));
#endif
}

QString MemoryCheatEngine::formatModuleOffset(quint64 address) const
{
    if (m_modules.isEmpty() || address == 0) return QString();
    auto it = std::upper_bound(m_modules.cbegin(), m_modules.cend(), address,
                               [](quint64 addr, const ModuleInfo &m) { return addr < m.base; });
    if (it == m_modules.cbegin()) return QString();
    --it;
    if (address >= it->base && address < it->base + it->size) {
        return QStringLiteral("%1+0x%2").arg(it->name, QString::number(address - it->base, 16).toUpper());
    }
    return QString();
}

void MemoryCheatEngine::resetScanState()
{
    m_scanMode = ScanMode::None;
    m_scanTypes.clear();
    m_scanAutoMode = true;
    m_scanFastScan = true;
    m_scanStringPattern.clear();
    m_totalHits = 0;
    m_hitsByType.clear();
    m_inMemoryHits.clear();
    m_inMemoryHits.squeeze();
    m_scanSpilled = false;
    m_hitSpillFile.reset();
    m_unknownSnapshotFile.reset();
    m_unknownSnapshotChunkCount = 0;
    m_unknownSnapshotBytes = 0;
}

bool MemoryCheatEngine::readProcessBytes(quint64 address, void *buffer, size_t size, size_t *bytesRead) const
{
#ifdef Q_OS_WIN
    if (!m_processHandle || !buffer || size == 0) return false;
    SIZE_T got = 0;
    const BOOL ok = ReadProcessMemory(static_cast<HANDLE>(m_processHandle),
                                      reinterpret_cast<LPCVOID>(address), buffer, size, &got);
    if (bytesRead) *bytesRead = size_t(got);
    return ok != FALSE && got == size;
#else
    Q_UNUSED(address); Q_UNUSED(buffer); Q_UNUSED(size); Q_UNUSED(bytesRead);
    return false;
#endif
}

bool MemoryCheatEngine::writeProcessBytes(quint64 address, const void *buffer, size_t size, size_t *bytesWritten) const
{
#ifdef Q_OS_WIN
    if (!m_processHandle || !buffer || size == 0) return false;
    SIZE_T wrote = 0;
    const BOOL ok = WriteProcessMemory(static_cast<HANDLE>(m_processHandle),
                                       reinterpret_cast<LPVOID>(address), buffer, size, &wrote);
    if (bytesWritten) *bytesWritten = size_t(wrote);
    return ok != FALSE && wrote == size;
#else
    Q_UNUSED(address); Q_UNUSED(buffer); Q_UNUSED(size); Q_UNUSED(bytesWritten);
    return false;
#endif
}

// ============================================================================
// Bounded-memory multi-threaded scanner: locateValue
// ============================================================================
QJsonObject MemoryCheatEngine::locateValue(const QJsonObject &params)
{
    if (!isAttached()) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("mem-not-attached")},
            {"hint", QStringLiteral("No game process is attached. Call mem_attach_game first.")}
        };
    }

    const QString action = params.value(QStringLiteral("action")).toString().trimmed().toLower();
    const int limit = qBound(1, params.value(QStringLiteral("limit")).toInt(24), 100);

    if (action == QStringLiteral("reset")) {
        resetScanState();
        return QJsonObject{
            {"ok", true},
            {"action", QStringLiteral("reset")},
            {"attachedPid", m_attached.pid},
            {"processName", m_attached.name},
            {"totalHits", 0},
            {"hitsByType", QJsonObject{}},
            {"candidates", QJsonArray{}},
            {"next_action", QStringLiteral("start_new_scan")},
            {"hint", QStringLiteral("Scan session cleared. Call mem_locate_value with action=\"start\" to begin a new search.")}
        };
    }

    if (action == QStringLiteral("status")) {
        return buildLocateResponse(QStringLiteral("status"), limit);
    }

    if (action != QStringLiteral("start") && action != QStringLiteral("narrow")) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("invalid-locate-action")},
            {"hint", QStringLiteral("action must be one of: start, narrow, status, reset.")}
        };
    }

#ifdef Q_OS_WIN
    CompareOp compareOp = CompareOp::Exact;
    const QString compareStr = params.value(QStringLiteral("compare")).toString();
    if (!parseCompareOp(compareStr, &compareOp)) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("invalid-compare")},
            {"hint", QStringLiteral("compare must be one of: exact, range, unknown, changed, unchanged, increased, decreased, increased_by, decreased_by.")}
        };
    }

    // Build NumericQuery / string pattern
    const auto parseNumericQuery = [&](NumericQuery *outQuery, QString *errCode) -> bool {
        outQuery->op = compareOp;
        if (compareOp == CompareOp::Unknown || compareOp == CompareOp::Changed
            || compareOp == CompareOp::Unchanged || compareOp == CompareOp::Increased
            || compareOp == CompareOp::Decreased) {
            return true;
        }
        bool intLooking = true;
        const QJsonValue v = params.value(QStringLiteral("value"));
        if (!parseDoubleFlexible(v, &outQuery->target, &intLooking)) {
            *errCode = QStringLiteral("value-required");
            return false;
        }
        outQuery->hasExactI64 = parseSigned64Flexible(v, &outQuery->exactI64);
        outQuery->hasExactU64 = parseUnsigned64Flexible(v, &outQuery->exactU64);
        if (params.contains(QStringLiteral("float_tolerance")) && params.value(QStringLiteral("float_tolerance")).isDouble()) {
            outQuery->floatTol = qMax(0.0, params.value(QStringLiteral("float_tolerance")).toDouble());
        } else {
            outQuery->floatTol = intLooking ? 0.5 : 0.01;
        }
        if (compareOp == CompareOp::Range) {
            const QJsonValue vmax = params.value(QStringLiteral("value_max"));
            if (!parseDoubleFlexible(vmax, &outQuery->targetMax)) {
                *errCode = QStringLiteral("value-max-required");
                return false;
            }
            if (outQuery->targetMax < outQuery->target)
                std::swap(outQuery->target, outQuery->targetMax);
        }
        return true;
    };

    // Bounded HitSink (in-memory up to m_maxInMemoryHits, then spills cleanly to thread-safe TempBinaryFile)
    struct HitSink {
        qsizetype maxInMemory = 1000000;
        quint64 totalHits = 0;
        QHash<quint8, quint64> hitsByType;
        QVector<ScanHitRecord> inMemory;
        bool spilled = false;
        bool ioError = false;
        std::atomic<bool> hasIoError{false};
        std::unique_ptr<TempBinaryFile> spillFile;
        std::mutex mu;

        void failIo()
        {
            ioError = true;
            hasIoError.store(true, std::memory_order_relaxed);
            spillFile.reset();
            inMemory.clear();
            inMemory.squeeze();
        }

        bool addBatch(const std::vector<ScanHitRecord> &batch)
        {
            if (batch.empty()) return !hasIoError.load(std::memory_order_relaxed);
            std::lock_guard<std::mutex> lock(mu);
            if (ioError) return false;
            if (!spilled && qsizetype(inMemory.size()) + qsizetype(batch.size()) <= maxInMemory) {
                const int oldSize = int(inMemory.size());
                inMemory.resize(oldSize + int(batch.size()));
                std::memcpy(inMemory.data() + oldSize, batch.data(), batch.size() * sizeof(ScanHitRecord));
                for (const auto &rec : batch) {
                    ++totalHits;
                    hitsByType[rec.valueType] = hitsByType.value(rec.valueType, 0) + 1;
                }
                return true;
            }
            if (!spilled) {
                auto f = std::make_unique<TempBinaryFile>();
                if (!f->open(L"ag_memhits_")) {
                    failIo();
                    return false;
                }
                if (!inMemory.isEmpty()) {
                    const size_t prevBytes = size_t(inMemory.size()) * sizeof(ScanHitRecord);
                    if (!f->writeAll(inMemory.constData(), prevBytes)) {
                        f.reset();
                        failIo();
                        return false;
                    }
                }
                inMemory.clear();
                inMemory.squeeze();
                spillFile = std::move(f);
                spilled = true;
            }
            const size_t batchBytes = batch.size() * sizeof(ScanHitRecord);
            if (!spillFile || !spillFile->writeAll(batch.data(), batchBytes)) {
                failIo();
                return false;
            }
            for (const auto &rec : batch) {
                ++totalHits;
                hitsByType[rec.valueType] = hitsByType.value(rec.valueType, 0) + 1;
            }
            return true;
        }
    };

    if (action == QStringLiteral("start")) {
        // Validate all start arguments BEFORE resetting any active scan state
        const bool fastScan = !params.contains(QStringLiteral("fast_scan")) || params.value(QStringLiteral("fast_scan")).toBool(true);
        const QString typeStr = params.value(QStringLiteral("type")).toString(QStringLiteral("auto")).trimmed().toLower();
        bool autoMode = true;
        QList<ValueType> scanTypes;
        if (typeStr.isEmpty() || typeStr == QStringLiteral("auto")) {
            autoMode = true;
            scanTypes = autoScanTypesForEngine(m_attached.engineHint);
        } else {
            ValueType explicitType = ValueType::I32;
            if (!parseValueType(typeStr, &explicitType)) {
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("invalid-value-type")},
                    {"hint", QStringLiteral("Unsupported type. Use auto, i8, i16, i32, i64, u8, u16, u32, u64, f32, f64, v8_smi, ruby_fixnum, utf8, or utf16.")}
                };
            }
            autoMode = false;
            scanTypes = {explicitType};
        }

        const bool stringScan = (scanTypes.size() == 1 && isStringType(scanTypes.first()));
        QByteArray strPat;
        if (stringScan) {
            if (compareOp != CompareOp::Exact) {
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("string-scan-requires-exact")},
                    {"hint", QStringLiteral("utf8/utf16 scans only support compare=\"exact\".")}
                };
            }
            const QString needle = params.value(QStringLiteral("value")).toString();
            if (needle.isEmpty()) {
                return QJsonObject{{"ok", false}, {"error", QStringLiteral("value-required")}, {"hint", QStringLiteral("Provide a non-empty string value.")}};
            }
            if (scanTypes.first() == ValueType::Utf8) {
                strPat = needle.toUtf8();
            } else {
                strPat.resize(needle.size() * 2);
                std::memcpy(strPat.data(), needle.utf16(), size_t(needle.size() * 2));
            }
        } else if (compareOp != CompareOp::Exact && compareOp != CompareOp::Range && compareOp != CompareOp::Unknown) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("compare-requires-previous-scan")},
                {"hint", QStringLiteral("Relative comparisons (changed/unchanged/increased/decreased) require action=\"narrow\" after an initial start scan.")}
            };
        }

        NumericQuery query;
        if (!stringScan) {
            QString errCode;
            if (!parseNumericQuery(&query, &errCode)) {
                return QJsonObject{
                    {"ok", false},
                    {"error", errCode},
                    {"hint", QStringLiteral("Provide a valid numeric value (and value_max for range scans).")}
                };
            }
        }

        resetScanState();
        m_scanFastScan = fastScan;
        m_scanAutoMode = autoMode;
        m_scanTypes = scanTypes;
        m_scanStringPattern = strPat;

        const QList<MemoryRegionSlice> regions = enumerateRegions(static_cast<HANDLE>(m_processHandle), true);

        // Unknown initial value scan: stream writable regions into a bounded temp file snapshot
        if (compareOp == CompareOp::Unknown) {
            auto snapFile = std::make_unique<TempBinaryFile>();
            if (!snapFile->open(L"ag_memsnap_")) {
                resetScanState();
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("disk-io-failed")},
                    {"hint", QStringLiteral("Could not create temporary snapshot file.")}
                };
            }
            std::vector<quint8> buf(kScanChunkBytes);
            quint64 chunks = 0;
            quint64 totalBytes = 0;
            for (const auto &reg : regions) {
                size_t offset = 0;
                while (offset < reg.size) {
                    const size_t chunkLen = qMin(kScanChunkBytes, reg.size - offset);
                    size_t got = 0;
                    if (readProcessBytes(reg.base + offset, buf.data(), chunkLen, &got) && got > 0) {
                        SnapshotChunkHeader hdr{reg.base + offset, quint32(got), 0};
                        if (!snapFile->writeAll(&hdr, sizeof(hdr)) || !snapFile->writeAll(buf.data(), got)) {
                            snapFile.reset();
                            resetScanState();
                            return QJsonObject{
                                {"ok", false},
                                {"error", QStringLiteral("disk-io-failed")},
                                {"hint", QStringLiteral("Failed to write temporary snapshot file (disk full or I/O error).")}
                            };
                        }
                        ++chunks;
                        totalBytes += got;
                    }
                    offset += chunkLen;
                }
            }
            m_unknownSnapshotFile = std::move(snapFile);
            m_unknownSnapshotChunkCount = chunks;
            m_unknownSnapshotBytes = totalBytes;
            m_scanMode = ScanMode::UnknownSnapshot;
            m_totalHits = 0;
            m_hitsByType.clear();
            for (ValueType t : std::as_const(m_scanTypes)) {
                const int step = m_scanFastScan ? naturalAlignment(t) : 1;
                const quint64 est = totalBytes / quint64(qMax(1, step));
                m_hitsByType[quint8(t)] = est;
                m_totalHits += est;
            }
            return buildLocateResponse(QStringLiteral("start"), limit);
        }

        // Build chunk work items (2 MB each)
        struct ChunkWork {
            quint64 base = 0;
            size_t scanLen = 0;
            size_t readLen = 0;
        };
        const size_t maxOverlap = stringScan ? size_t(qMax(0, int(m_scanStringPattern.size()) - 1)) : 7u;
        std::vector<ChunkWork> works;
        works.reserve(size_t(regions.size()) * 2u);
        for (const auto &reg : regions) {
            size_t offset = 0;
            while (offset < reg.size) {
                const size_t len = qMin(kScanChunkBytes, reg.size - offset);
                const size_t remain = reg.size - offset;
                const size_t readLen = qMin(remain, len + maxOverlap);
                works.push_back({reg.base + offset, len, readLen});
                offset += len;
            }
        }

        HitSink sink;
        sink.maxInMemory = m_maxInMemoryHits;

        const int threadCount = qBound(1, qMin(QThread::idealThreadCount(), 8), int(qMax<size_t>(1, works.size())));
        std::atomic<size_t> nextIndex{0};
        HANDLE hProc = static_cast<HANDLE>(m_processHandle);

        auto worker = [&]() {
            std::vector<quint8> buf(kScanChunkBytes + maxOverlap);
            std::vector<ScanHitRecord> localHits;
            localHits.reserve(4096);

            auto flushLocal = [&]() -> bool {
                if (!localHits.empty()) {
                    const bool ok = sink.addBatch(localHits);
                    localHits.clear();
                    return ok;
                }
                return !sink.hasIoError.load(std::memory_order_relaxed);
            };

            while (!sink.hasIoError.load(std::memory_order_relaxed)) {
                const size_t idx = nextIndex.fetch_add(1, std::memory_order_relaxed);
                if (idx >= works.size()) break;
                const ChunkWork &w = works[idx];
                SIZE_T got = 0;
                if (!ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(w.base), buf.data(), w.readLen, &got) || got == 0)
                    continue;
                const size_t validLen = size_t(got);
                const size_t scanLimit = qMin(w.scanLen, validLen);

                if (stringScan) {
                    const size_t patLen = size_t(strPat.size());
                    const size_t step = (scanTypes.first() == ValueType::Utf16 && fastScan) ? 2u : 1u;
                    const quint8 firstByte = static_cast<quint8>(strPat[0]);
                    for (size_t pos = 0; pos < scanLimit && pos + patLen <= validLen; pos += step) {
                        if (buf[pos] != firstByte) continue;
                        if (std::memcmp(buf.data() + pos, strPat.constData(), patLen) == 0) {
                            ScanHitRecord rec{};
                            rec.address = w.base + pos;
                            rec.valueType = quint8(scanTypes.first());
                            rec.rawSize = quint8(qMin<size_t>(patLen, 8u));
                            std::memcpy(rec.rawValue, buf.data() + pos, rec.rawSize);
                            localHits.push_back(rec);
                            if (localHits.size() >= 4096 && !flushLocal()) break;
                        }
                    }
                    continue;
                }

                if (autoMode) {
                    // Single-pass engine-aware auto ladder
                    const bool scanV8Smi = scanTypes.contains(ValueType::V8Smi);
                    const bool scanRubyFixnum = scanTypes.contains(ValueType::RubyFixnum);
                    const bool scanI32 = scanTypes.contains(ValueType::I32);
                    const bool scanF32 = scanTypes.contains(ValueType::F32);
                    const bool scanF64 = scanTypes.contains(ValueType::F64);
                    const bool scanI64 = scanTypes.contains(ValueType::I64);
                    const bool preferI64 = !scanTypes.isEmpty() && scanTypes.first() == ValueType::I64;
                    const size_t step4 = fastScan ? 4u : 1u;
                    for (size_t pos = 0; pos < scanLimit; pos += step4) {
                        const quint64 addr = w.base + pos;
                        bool i32Matched = false;
                        if (pos + 4 <= validLen) {
                            if (scanV8Smi && matchesInitialNumeric(ValueType::V8Smi, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::V8Smi);
                                rec.rawSize = 4;
                                std::memcpy(rec.rawValue, buf.data() + pos, 4);
                                localHits.push_back(rec);
                            }
                            if (scanRubyFixnum && matchesInitialNumeric(ValueType::RubyFixnum, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::RubyFixnum);
                                rec.rawSize = 4;
                                std::memcpy(rec.rawValue, buf.data() + pos, 4);
                                localHits.push_back(rec);
                            }
                            if (scanI32 && matchesInitialNumeric(ValueType::I32, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::I32);
                                rec.rawSize = 4;
                                std::memcpy(rec.rawValue, buf.data() + pos, 4);
                                localHits.push_back(rec);
                                i32Matched = true;
                            }
                            if (scanF32 && matchesInitialNumeric(ValueType::F32, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::F32);
                                rec.rawSize = 4;
                                std::memcpy(rec.rawValue, buf.data() + pos, 4);
                                localHits.push_back(rec);
                            }
                        }
                        if (pos + 8 <= validLen && (!fastScan || (addr & 7u) == 0)) {
                            if (scanF64 && matchesInitialNumeric(ValueType::F64, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::F64);
                                rec.rawSize = 8;
                                std::memcpy(rec.rawValue, buf.data() + pos, 8);
                                localHits.push_back(rec);
                            }
                            // Deduplicate i64 when i32 already matched at the exact same address unless engine prioritizes i64
                            if (scanI64 && (preferI64 || !i32Matched) && matchesInitialNumeric(ValueType::I64, buf.data() + pos, query)) {
                                ScanHitRecord rec{};
                                rec.address = addr;
                                rec.valueType = quint8(ValueType::I64);
                                rec.rawSize = 8;
                                std::memcpy(rec.rawValue, buf.data() + pos, 8);
                                localHits.push_back(rec);
                            }
                        }
                        if (localHits.size() >= 4096 && !flushLocal()) break;
                    }
                } else {
                    const ValueType vt = scanTypes.first();
                    const size_t valSize = size_t(valueTypeByteSize(vt));
                    const size_t step = fastScan ? size_t(naturalAlignment(vt)) : 1u;
                    for (size_t pos = 0; pos < scanLimit && pos + valSize <= validLen; pos += step) {
                        if (matchesInitialNumeric(vt, buf.data() + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = w.base + pos;
                            rec.valueType = quint8(vt);
                            rec.rawSize = quint8(valSize);
                            std::memcpy(rec.rawValue, buf.data() + pos, valSize);
                            localHits.push_back(rec);
                            if (localHits.size() >= 4096 && !flushLocal()) break;
                        }
                    }
                }
            }
            flushLocal();
        };

        if (threadCount <= 1) {
            worker();
        } else {
            std::vector<std::thread> threads;
            threads.reserve(size_t(threadCount));
            for (int i = 0; i < threadCount; ++i) threads.emplace_back(worker);
            for (auto &t : threads) t.join();
        }

        if (sink.ioError) {
            sink.spillFile.reset();
            resetScanState();
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("disk-io-failed")},
                {"hint", QStringLiteral("Failed to write scan hits to temporary spill file (disk full or I/O error).")}
            };
        }

        m_scanMode = ScanMode::HitList;
        m_totalHits = sink.totalHits;
        m_hitsByType = std::move(sink.hitsByType);
        m_inMemoryHits = std::move(sink.inMemory);
        m_scanSpilled = sink.spilled;
        m_hitSpillFile = std::move(sink.spillFile);

        return buildLocateResponse(QStringLiteral("start"), limit);
    }

    // action == "narrow"
    if (m_scanMode == ScanMode::None) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("no-active-scan")},
            {"hint", QStringLiteral("No active scan to narrow. Call mem_locate_value with action=\"start\" first.")}
        };
    }

    const bool stringScan = (m_scanTypes.size() == 1 && isStringType(m_scanTypes.first()));
    NumericQuery query;
    if (!stringScan) {
        if (compareOp == CompareOp::Unknown) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("invalid-narrow-compare")},
                {"hint", QStringLiteral("compare=\"unknown\" is only for action=\"start\". Use exact, range, changed, unchanged, increased, decreased, increased_by, or decreased_by for narrow.")}
            };
        }
        QString errCode;
        if (!parseNumericQuery(&query, &errCode)) {
            return QJsonObject{
                {"ok", false},
                {"error", errCode},
                {"hint", QStringLiteral("Provide a valid numeric value for narrow.")}
            };
        }
    }

    HitSink nextSink;
    nextSink.maxInMemory = m_maxInMemoryHits;
    QHash<QPair<quint64, quint8>, QJsonValue> previousValues;
    bool ioReadError = false;

    if (m_scanMode == ScanMode::UnknownSnapshot) {
        if (!m_unknownSnapshotFile || !m_unknownSnapshotFile->isOpen()) {
            resetScanState();
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("snapshot-unavailable")}};
        }
        if (!m_unknownSnapshotFile->seek(0)) {
            resetScanState();
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("disk-io-failed")}, {"hint", QStringLiteral("Failed to seek temporary snapshot file.")}};
        }
        std::vector<quint8> oldBuf(kScanChunkBytes);
        std::vector<quint8> newBuf(kScanChunkBytes);
        std::vector<ScanHitRecord> localHits;
        localHits.reserve(4096);

        auto flushLocal = [&]() -> bool {
            if (!localHits.empty()) {
                const bool ok = nextSink.addBatch(localHits);
                localHits.clear();
                return ok;
            }
            return !nextSink.ioError;
        };

        const bool scanV8Smi = m_scanTypes.contains(ValueType::V8Smi);
        const bool scanRubyFixnum = m_scanTypes.contains(ValueType::RubyFixnum);
        const bool scanI32 = m_scanTypes.contains(ValueType::I32);
        const bool scanF32 = m_scanTypes.contains(ValueType::F32);
        const bool scanF64 = m_scanTypes.contains(ValueType::F64);
        const bool scanI64 = m_scanTypes.contains(ValueType::I64);
        const bool preferI64 = !m_scanTypes.isEmpty() && m_scanTypes.first() == ValueType::I64;

        auto scanSlice = [&](quint64 sliceBase, const quint8 *oldPtr, const quint8 *newPtr, size_t sliceLen) {
            if (m_scanAutoMode) {
                const size_t step4 = m_scanFastScan ? 4u : 1u;
                const size_t startPos = m_scanFastScan ? size_t((step4 - (sliceBase % step4)) % step4) : 0u;
                for (size_t pos = startPos; pos < sliceLen; pos += step4) {
                    const quint64 addr = sliceBase + pos;
                    bool i32Matched = false;
                    if (pos + 4 <= sliceLen) {
                        if (scanV8Smi && matchesNarrowNumeric(ValueType::V8Smi, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::V8Smi);
                            rec.rawSize = 4;
                            std::memcpy(rec.rawValue, newPtr + pos, 4);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::V8Smi)}, decodeNumericBytes(ValueType::V8Smi, oldPtr + pos, 4));
                        }
                        if (scanRubyFixnum && matchesNarrowNumeric(ValueType::RubyFixnum, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::RubyFixnum);
                            rec.rawSize = 4;
                            std::memcpy(rec.rawValue, newPtr + pos, 4);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::RubyFixnum)}, decodeNumericBytes(ValueType::RubyFixnum, oldPtr + pos, 4));
                        }
                        if (scanI32 && matchesNarrowNumeric(ValueType::I32, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::I32);
                            rec.rawSize = 4;
                            std::memcpy(rec.rawValue, newPtr + pos, 4);
                            localHits.push_back(rec);
                            i32Matched = true;
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::I32)}, decodeNumericBytes(ValueType::I32, oldPtr + pos, 4));
                        }
                        if (scanF32 && matchesNarrowNumeric(ValueType::F32, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::F32);
                            rec.rawSize = 4;
                            std::memcpy(rec.rawValue, newPtr + pos, 4);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::F32)}, decodeNumericBytes(ValueType::F32, oldPtr + pos, 4));
                        }
                    }
                    if (pos + 8 <= sliceLen && (!m_scanFastScan || (addr & 7u) == 0)) {
                        if (scanF64 && matchesNarrowNumeric(ValueType::F64, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::F64);
                            rec.rawSize = 8;
                            std::memcpy(rec.rawValue, newPtr + pos, 8);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::F64)}, decodeNumericBytes(ValueType::F64, oldPtr + pos, 8));
                        }
                        if (scanI64 && (preferI64 || !i32Matched) && matchesNarrowNumeric(ValueType::I64, oldPtr + pos, newPtr + pos, query)) {
                            ScanHitRecord rec{};
                            rec.address = addr;
                            rec.valueType = quint8(ValueType::I64);
                            rec.rawSize = 8;
                            std::memcpy(rec.rawValue, newPtr + pos, 8);
                            localHits.push_back(rec);
                            if (previousValues.size() < 64)
                                previousValues.insert({addr, quint8(ValueType::I64)}, decodeNumericBytes(ValueType::I64, oldPtr + pos, 8));
                        }
                    }
                    if (localHits.size() >= 4096 && !flushLocal()) return;
                }
            } else {
                const ValueType vt = m_scanTypes.first();
                const size_t valSize = size_t(valueTypeByteSize(vt));
                const size_t step = m_scanFastScan ? size_t(naturalAlignment(vt)) : 1u;
                const size_t startPos = m_scanFastScan ? size_t((step - (sliceBase % step)) % step) : 0u;
                for (size_t pos = startPos; pos + valSize <= sliceLen; pos += step) {
                    if (matchesNarrowNumeric(vt, oldPtr + pos, newPtr + pos, query)) {
                        ScanHitRecord rec{};
                        rec.address = sliceBase + pos;
                        rec.valueType = quint8(vt);
                        rec.rawSize = quint8(valSize);
                        std::memcpy(rec.rawValue, newPtr + pos, valSize);
                        localHits.push_back(rec);
                        if (previousValues.size() < 64)
                            previousValues.insert({rec.address, quint8(vt)}, decodeNumericBytes(vt, oldPtr + pos, valSize));
                        if (localHits.size() >= 4096 && !flushLocal()) return;
                    }
                }
            }
        };

        while (!nextSink.ioError) {
            SnapshotChunkHeader hdr{};
            size_t hdrRead = 0;
            if (!m_unknownSnapshotFile->readUpTo(&hdr, sizeof(hdr), &hdrRead)) {
                ioReadError = true;
                break;
            }
            if (hdrRead == 0) break; // clean EOF
            if (hdrRead != sizeof(hdr) || hdr.byteSize == 0 || hdr.byteSize > kScanChunkBytes) {
                ioReadError = true;
                break;
            }
            if (!m_unknownSnapshotFile->readExact(oldBuf.data(), hdr.byteSize)) {
                ioReadError = true;
                break;
            }

            size_t got = 0;
            if (readProcessBytes(hdr.baseAddress, newBuf.data(), hdr.byteSize, &got) && got == hdr.byteSize) {
                scanSlice(hdr.baseAddress, oldBuf.data(), newBuf.data(), hdr.byteSize);
            } else {
                // Full 2 MB read failed (e.g. ERROR_PARTIAL_COPY from a freed/guarded page inside the chunk):
                // fall back to 4 KB page-level reads, skipping only unreadable pages and coalescing readable runs.
                constexpr size_t kFallbackPageBytes = 4096u;
                size_t pageOff = 0;
                size_t runStart = 0;
                size_t runLen = 0;
                while (pageOff < hdr.byteSize && !nextSink.ioError) {
                    const quint64 curAddr = hdr.baseAddress + pageOff;
                    const size_t toPageEnd = kFallbackPageBytes - size_t(curAddr & (kFallbackPageBytes - 1u));
                    const size_t sliceLen = qMin(toPageEnd, size_t(hdr.byteSize) - pageOff);
                    size_t sliceGot = 0;
                    if (readProcessBytes(curAddr, newBuf.data() + pageOff, sliceLen, &sliceGot) && sliceGot == sliceLen) {
                        if (runLen == 0) runStart = pageOff;
                        runLen += sliceLen;
                    } else if (runLen > 0) {
                        scanSlice(hdr.baseAddress + runStart, oldBuf.data() + runStart, newBuf.data() + runStart, runLen);
                        runLen = 0;
                    }
                    pageOff += sliceLen;
                }
                if (runLen > 0 && !nextSink.ioError) {
                    scanSlice(hdr.baseAddress + runStart, oldBuf.data() + runStart, newBuf.data() + runStart, runLen);
                }
            }
        }
        flushLocal();
        m_unknownSnapshotFile.reset();
        m_unknownSnapshotChunkCount = 0;
        m_unknownSnapshotBytes = 0;
    } else {
        // Narrow existing HitList (either in-memory or spilled to temp file) in bounded batches
        QByteArray newStringPattern;
        if (stringScan) {
            const QString needle = params.value(QStringLiteral("value")).toString();
            if (needle.isEmpty()) {
                return QJsonObject{{"ok", false}, {"error", QStringLiteral("value-required")}};
            }
            if (m_scanTypes.first() == ValueType::Utf8) {
                newStringPattern = needle.toUtf8();
            } else {
                newStringPattern.resize(needle.size() * 2);
                std::memcpy(newStringPattern.data(), needle.utf16(), size_t(needle.size() * 2));
            }
            m_scanStringPattern = newStringPattern;
        }

        constexpr size_t kBatchCount = 16384;
        std::vector<ScanHitRecord> batch;
        batch.reserve(kBatchCount);
        std::vector<quint8> coalesceBuf(64 * 1024 + 64);
        std::vector<ScanHitRecord> kept;
        kept.reserve(4096);

        auto processBatch = [&]() {
            if (batch.empty() || nextSink.ioError) return;
            std::sort(batch.begin(), batch.end(), [](const ScanHitRecord &a, const ScanHitRecord &b) {
                if (a.address != b.address) return a.address < b.address;
                return a.valueType < b.valueType;
            });

            size_t i = 0;
            while (i < batch.size() && !nextSink.ioError) {
                // Coalesce nearby addresses within 64 KB window
                const quint64 winStart = batch[i].address;
                size_t j = i;
                quint64 winEnd = winStart + qMax<quint64>(8u, stringScan ? quint64(newStringPattern.size()) : 8u);
                while (j + 1 < batch.size()) {
                    const quint64 nextAddr = batch[j + 1].address;
                    const quint64 nextEnd = nextAddr + qMax<quint64>(8u, stringScan ? quint64(newStringPattern.size()) : 8u);
                    if (nextAddr >= winStart && nextEnd - winStart <= 64u * 1024u) {
                        winEnd = qMax(winEnd, nextEnd);
                        ++j;
                    } else {
                        break;
                    }
                }

                const size_t winLen = size_t(winEnd - winStart);
                bool windowReadOk = (winLen <= coalesceBuf.size()) && readProcessBytes(winStart, coalesceBuf.data(), winLen);

                for (size_t k = i; k <= j; ++k) {
                    const ScanHitRecord &oldRec = batch[k];
                    const ValueType vt = static_cast<ValueType>(oldRec.valueType);
                    const size_t need = stringScan ? size_t(newStringPattern.size()) : size_t(valueTypeByteSize(vt));
                    if (need == 0) continue;

                    quint8 singleBuf[256];
                    const quint8 *livePtr = nullptr;
                    if (windowReadOk && oldRec.address >= winStart && (oldRec.address - winStart + need) <= winLen) {
                        livePtr = coalesceBuf.data() + (oldRec.address - winStart);
                    } else if (need <= sizeof(singleBuf) && readProcessBytes(oldRec.address, singleBuf, need)) {
                        livePtr = singleBuf;
                    }
                    if (!livePtr) continue;

                    bool matched = false;
                    if (stringScan) {
                        matched = (std::memcmp(livePtr, newStringPattern.constData(), need) == 0);
                    } else {
                        matched = matchesNarrowNumeric(vt, oldRec.rawValue, livePtr, query);
                    }
                    if (matched) {
                        ScanHitRecord updated = oldRec;
                        updated.rawSize = quint8(qMin<size_t>(need, 8u));
                        std::memcpy(updated.rawValue, livePtr, updated.rawSize);
                        kept.push_back(updated);
                        if (!stringScan && previousValues.size() < 64) {
                            previousValues.insert({oldRec.address, oldRec.valueType}, decodeNumericBytes(vt, oldRec.rawValue, oldRec.rawSize));
                        }
                        if (kept.size() >= 4096) {
                            const bool ok = nextSink.addBatch(kept);
                            kept.clear();
                            if (!ok) break;
                        }
                    }
                }
                i = j + 1;
            }
            batch.clear();
        };

        if (!m_scanSpilled) {
            size_t offset = 0;
            const size_t total = size_t(m_inMemoryHits.size());
            while (offset < total && !nextSink.ioError) {
                const size_t take = qMin(kBatchCount, total - offset);
                batch.assign(m_inMemoryHits.constData() + offset, m_inMemoryHits.constData() + offset + take);
                processBatch();
                offset += take;
            }
        } else {
            if (!m_hitSpillFile || !m_hitSpillFile->isOpen() || !m_hitSpillFile->seek(0)) {
                ioReadError = true;
            } else {
                while (!nextSink.ioError) {
                    batch.resize(kBatchCount);
                    size_t gotBytes = 0;
                    if (!m_hitSpillFile->readUpTo(batch.data(), kBatchCount * sizeof(ScanHitRecord), &gotBytes)) {
                        ioReadError = true;
                        break;
                    }
                    if (gotBytes == 0) break;
                    if ((gotBytes % sizeof(ScanHitRecord)) != 0) {
                        ioReadError = true;
                        break;
                    }
                    batch.resize(gotBytes / sizeof(ScanHitRecord));
                    processBatch();
                }
            }
        }
        if (!kept.empty() && !nextSink.ioError && !ioReadError) {
            nextSink.addBatch(kept);
            kept.clear();
        }
    }

    if (ioReadError || nextSink.ioError) {
        nextSink.spillFile.reset();
        resetScanState();
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("disk-io-failed")},
            {"hint", QStringLiteral("Failed to read or write temporary scan file (disk full or I/O error).")}
        };
    }

    m_scanMode = ScanMode::HitList;
    m_totalHits = nextSink.totalHits;
    m_hitsByType = std::move(nextSink.hitsByType);
    m_inMemoryHits = std::move(nextSink.inMemory);
    m_scanSpilled = nextSink.spilled;
    m_hitSpillFile = std::move(nextSink.spillFile);

    return buildLocateResponse(QStringLiteral("narrow"), limit, previousValues);
#else
    Q_UNUSED(params);
    return QJsonObject{{"ok", false}, {"error", QStringLiteral("unsupported-platform")}};
#endif
}

QJsonArray MemoryCheatEngine::probeNearbyMirrors(quint64 address, ValueType type, const QJsonValue &liveValue,
                                                 const QList<ScanHitRecord> &allCandidates) const
{
    QJsonArray mirrors;
    QSet<quint64> seen;
    seen.insert(address);

    // 1. Check other candidates in our hit list within ±0x200
    for (const auto &other : allCandidates) {
        if (seen.contains(other.address)) continue;
        const quint64 diff = other.address > address ? (other.address - address) : (address - other.address);
        if (diff == 0 || diff > kMirrorProbeRadius) continue;
        seen.insert(other.address);
        const ValueType ot = static_cast<ValueType>(other.valueType);
        const QJsonObject cur = readValue(other.address, valueTypeName(ot));
        const bool curOk = cur.value(QStringLiteral("ok")).toBool();
        const QJsonValue curVal = cur.value(QStringLiteral("value"));
        if (isTaggedValueType(ot) && (!curOk || curVal.isNull() || curVal.isUndefined())) {
            continue;
        }
        const qint64 signedDelta = other.address >= address ? qint64(diff) : -qint64(diff);
        mirrors.append(QJsonObject{
            {"address", formatAddress(other.address)},
            {"offset", formatSignedOffset(signedDelta)},
            {"type", valueTypeName(ot)},
            {"value", curOk ? curVal : decodeNumericBytes(ot, other.rawValue, other.rawSize)},
            {"source", QStringLiteral("candidate")}
        });
    }

    // 2. Also probe raw ±0x200 memory window for identical values (catches display copies missed by narrow)
    if (!isStringType(type)) {
        const size_t valSize = size_t(valueTypeByteSize(type));
        double targetDouble = 0.0;
        const bool haveTarget = parseDoubleFlexible(liveValue, &targetDouble);
        if (valSize > 0 && haveTarget) {
            const quint64 startAddr = address > kMirrorProbeRadius ? (address - kMirrorProbeRadius) : 0;
            const quint64 endAddr = address + kMirrorProbeRadius;
            const size_t totalLen = size_t(endAddr - startAddr);
            std::vector<quint8> windowBuf(totalLen);
            // Try single read; if crossing a page boundary fails, read before & after halves
            bool haveBefore = false, haveAfter = false;
            if (readProcessBytes(startAddr, windowBuf.data(), totalLen)) {
                haveBefore = haveAfter = true;
            } else {
                const size_t beforeLen = size_t(address - startAddr);
                const size_t afterLen = size_t(endAddr - address);
                if (beforeLen > 0) haveBefore = readProcessBytes(startAddr, windowBuf.data(), beforeLen);
                if (afterLen > 0) haveAfter = readProcessBytes(address, windowBuf.data() + beforeLen, afterLen);
            }

            const size_t step = size_t(naturalAlignment(type));
            int extraAdded = 0;
            for (size_t pos = 0; pos + valSize <= totalLen && extraAdded < 6; pos += step) {
                const quint64 probeAddr = startAddr + pos;
                if (seen.contains(probeAddr)) continue;
                if (probeAddr < address && !haveBefore) continue;
                if (probeAddr >= address && !haveAfter) continue;
                double v = 0.0;
                if (!readNumericAsDouble(type, windowBuf.data() + pos, &v)) continue;
                const bool match = isFloatType(type) ? (std::fabs(v - targetDouble) <= 0.01) : (v == targetDouble);
                if (!match) continue;
                seen.insert(probeAddr);
                const qint64 signedDelta = qint64(probeAddr) - qint64(address);
                mirrors.append(QJsonObject{
                    {"address", formatAddress(probeAddr)},
                    {"offset", formatSignedOffset(signedDelta)},
                    {"type", valueTypeName(type)},
                    {"value", decodeNumericBytes(type, windowBuf.data() + pos, valSize)},
                    {"source", QStringLiteral("nearby_memory")}
                });
                ++extraAdded;
            }
        }
    }

    return mirrors;
}

QJsonObject MemoryCheatEngine::buildLocateResponse(const QString &action, int limit,
                                                   const QHash<QPair<quint64, quint8>, QJsonValue> &previousValues) const
{
    QJsonObject hitsByTypeObj;
    for (auto it = m_hitsByType.cbegin(); it != m_hitsByType.cend(); ++it) {
        hitsByTypeObj.insert(valueTypeName(static_cast<ValueType>(it.key())), qint64(it.value()));
    }

    auto typePriority = [&](quint8 vt) -> int {
        const int idx = m_scanTypes.indexOf(static_cast<ValueType>(vt));
        return idx >= 0 ? idx : int(m_scanTypes.size());
    };

    QJsonArray candidatesArr;
    quint64 droppedStale = 0;
    bool anyMirrors = false;
    if (m_scanMode == ScanMode::HitList && m_totalHits > 0) {
        const int takeCount = int(qMin<quint64>(quint64(limit), m_totalHits));
        QList<ScanHitRecord> sample;
        sample.reserve(takeCount);
        const bool prioritizeByEngineType = m_scanAutoMode && m_scanTypes.size() > 1
            && m_scanTypes.first() != ValueType::I32;
        if (!m_scanSpilled) {
            if (prioritizeByEngineType) {
                const int numBuckets = int(m_scanTypes.size()) + 1;
                QVector<QList<ScanHitRecord>> buckets(numBuckets);
                for (const auto &rec : std::as_const(m_inMemoryHits)) {
                    const int prio = qBound(0, typePriority(rec.valueType), numBuckets - 1);
                    if (buckets[prio].size() < takeCount) {
                        buckets[prio].append(rec);
                        if (prio == 0 && buckets[0].size() >= takeCount) break;
                    }
                }
                for (int b = 0; b < numBuckets && sample.size() < takeCount; ++b) {
                    for (const auto &rec : std::as_const(buckets[b])) {
                        sample.append(rec);
                        if (sample.size() >= takeCount) break;
                    }
                }
            } else {
                for (int i = 0; i < takeCount && i < m_inMemoryHits.size(); ++i)
                    sample.append(m_inMemoryHits[i]);
            }
        } else if (m_hitSpillFile && m_hitSpillFile->isOpen()) {
            quint64 prevPos = 0;
            const bool havePos = m_hitSpillFile->pos(&prevPos);
            if (m_hitSpillFile->seek(0)) {
                sample.resize(takeCount);
                size_t got = 0;
                if (m_hitSpillFile->readUpTo(sample.data(), size_t(takeCount) * sizeof(ScanHitRecord), &got)) {
                    sample.resize(int(got / sizeof(ScanHitRecord)));
                } else {
                    sample.clear();
                }
            }
            if (havePos) m_hitSpillFile->seek(prevPos);
            if (prioritizeByEngineType) {
                std::stable_sort(sample.begin(), sample.end(), [&](const ScanHitRecord &a, const ScanHitRecord &b) {
                    return typePriority(a.valueType) < typePriority(b.valueType);
                });
            }
        }

        const bool enrichMirrors = (m_totalHits <= 24);
        for (const auto &rec : std::as_const(sample)) {
            const ValueType vt = static_cast<ValueType>(rec.valueType);
            const QString vtName = valueTypeName(vt);
            const QJsonObject live = readValue(rec.address, vtName);
            const bool liveOk = live.value(QStringLiteral("ok")).toBool();
            const QJsonValue liveRawVal = live.value(QStringLiteral("value"));
            // Drop stale GC-relocated V8 Smi / Ruby Fixnum slots whose tag bit flipped into a pointer
            if (isTaggedValueType(vt) && (!liveOk || liveRawVal.isNull() || liveRawVal.isUndefined())) {
                ++droppedStale;
                continue;
            }
            const QJsonValue liveVal = liveOk
                ? liveRawVal
                : decodeNumericBytes(vt, rec.rawValue, rec.rawSize);
            const QPair<quint64, quint8> prevKey{rec.address, rec.valueType};
            QJsonObject entry{
                {"address", formatAddress(rec.address)},
                {"type", vtName},
                {"value", liveVal},
                {"previousValue", previousValues.contains(prevKey) ? previousValues.value(prevKey) : decodeNumericBytes(vt, rec.rawValue, rec.rawSize)},
                {"moduleOffset", formatModuleOffset(rec.address)}
            };
            if (enrichMirrors) {
                const QJsonArray mirrors = probeNearbyMirrors(rec.address, vt, liveVal, sample);
                if (!mirrors.isEmpty()) anyMirrors = true;
                entry.insert(QStringLiteral("nearbyMirrors"), mirrors);
            } else {
                entry.insert(QStringLiteral("nearbyMirrors"), QJsonArray{});
            }
            candidatesArr.append(entry);
        }
    }

    const quint64 effectiveTotalHits = (m_scanMode == ScanMode::HitList && !m_scanSpilled
                                        && m_totalHits <= quint64(limit) && droppedStale > 0)
        ? quint64(candidatesArr.size())
        : m_totalHits;

    QString nextAction;
    QString hint;
    if (m_scanMode == ScanMode::None) {
        nextAction = QStringLiteral("start_new_scan");
        hint = QStringLiteral("No active scan session. Call mem_locate_value with action=\"start\" to begin a new search.");
    } else if (m_scanMode == ScanMode::UnknownSnapshot) {
        nextAction = QStringLiteral("ask_user_to_change");
        hint = QStringLiteral("Unknown initial value snapshot captured (%1 MB across %2 chunks). Ask the user to change the target value in-game, then call mem_locate_value with action=\"narrow\" and compare=\"decreased\"/\"increased\"/\"changed\".")
                   .arg(QString::number(double(m_unknownSnapshotBytes) / (1024.0 * 1024.0), 'f', 1))
                   .arg(m_unknownSnapshotChunkCount);
    } else if (effectiveTotalHits == 0) {
        nextAction = QStringLiteral("escalate_unknown_scan");
        bool hasJsModule = false;
        for (const auto &m : std::as_const(m_modules)) {
            const QString ml = m.name.toLower();
            if (ml.contains(QStringLiteral("nw.dll")) || ml.contains(QStringLiteral("v8")) || ml.contains(QStringLiteral("node.dll"))) {
                hasJsModule = true;
                break;
            }
        }
        if (hasJsModule && !m_scanTypes.contains(ValueType::V8Smi)) {
            hint = QStringLiteral("0 matches found. This process has a V8/NW.js/Node module loaded — try type=\"v8_smi\" (2*n encoded integers), or escalate to compare=\"unknown\".");
        } else {
            hint = QStringLiteral("0 matches found. The value may be V8 Smi (type=\"v8_smi\"), Ruby Fixnum (type=\"ruby_fixnum\"), scaled, rounded, float-truncated, or obfuscated; try the engine-specific type, fast_scan=false, or escalate to compare=\"unknown\".");
        }
    } else if (effectiveTotalHits <= 4) {
        nextAction = QStringLiteral("ready_to_apply");
        hint = QStringLiteral("Converged to %1 candidate(s). Inspect candidates and nearbyMirrors, then apply via mem_apply_value_cheat (if mirror/display-copy pairs exist, write them together).").arg(effectiveTotalHits);
    } else {
        nextAction = QStringLiteral("ask_user_to_change");
        hint = QStringLiteral("%1 matches remain. Either run mem_locate_value with action=\"narrow\" and compare=\"unchanged\" after 1-2s to drop transient stack/GC buffers, or ask the user to change the value once more in-game and narrow with the new value (or increased/decreased/changed) until <= 4 candidates remain.").arg(effectiveTotalHits);
    }

    if (anyMirrors) {
        hint += QStringLiteral(" Nearby mirror/sibling addresses within ±0x200 were detected — one may be a UI display copy while another is the real gameplay value; consider writing mirror pairs together.");
    }

    return QJsonObject{
        {"ok", true},
        {"action", action},
        {"attachedPid", m_attached.pid},
        {"processName", m_attached.name},
        {"engineHint", m_attached.engineHint.isEmpty() ? QStringLiteral("native") : m_attached.engineHint},
        {"totalHits", qint64(effectiveTotalHits)},
        {"spilledToDisk", m_scanSpilled},
        {"hitsByType", hitsByTypeObj},
        {"candidates", candidatesArr},
        {"next_action", nextAction},
        {"hint", hint}
    };
}

// ============================================================================
// Direct Read / Write / Freeze / Revert / AOB / Pointer Chain
// ============================================================================
QJsonObject MemoryCheatEngine::readValue(quint64 address, const QString &type, int maxStringBytes) const
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    ValueType vt = ValueType::I32;
    if (!parseValueType(type, &vt)) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-value-type")}};
    }

    const int readBytes = isStringType(vt) ? qBound(2, maxStringBytes, 4096) : valueTypeByteSize(vt);
    QByteArray buf(readBytes, '\0');
    size_t got = 0;
    const bool ok = readProcessBytes(address, buf.data(), size_t(readBytes), &got);
    if (!ok && (!isStringType(vt) || got == 0)) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("read-memory-failed")},
            {"address", formatAddress(address)},
            {"hint", QStringLiteral("Address could not be read (unmapped, protected, or process exited).")}
        };
    }
    if (isStringType(vt) && got < size_t(readBytes))
        buf.truncate(int(got));

    return QJsonObject{
        {"ok", true},
        {"address", formatAddress(address)},
        {"type", valueTypeName(vt)},
        {"value", decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(buf.constData()), size_t(buf.size()))},
        {"rawHex", QString::fromLatin1(buf.toHex(' ').toUpper())},
        {"moduleOffset", formatModuleOffset(address)}
    };
}

QJsonObject MemoryCheatEngine::writeValue(quint64 address, const QString &type, const QJsonValue &value)
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    ValueType vt = ValueType::I32;
    if (!parseValueType(type, &vt)) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-value-type")}};
    }

    QByteArray newBytes;
    QString encodeErr;
    if (!encodeNumericValue(vt, value, &newBytes, &encodeErr)) {
        return QJsonObject{{"ok", false}, {"error", encodeErr}, {"address", formatAddress(address)}};
    }

    QByteArray oldBytes(newBytes.size(), '\0');
    if (!readProcessBytes(address, oldBytes.data(), size_t(oldBytes.size()))) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("prewrite-read-failed")},
            {"address", formatAddress(address)},
            {"hint", QStringLiteral("Could not read original memory before writing.")}
        };
    }

    if (!hasValidTaggedSlot(vt, reinterpret_cast<const quint8 *>(oldBytes.constData()), size_t(oldBytes.size()))) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("stale-tagged-slot")},
            {"address", formatAddress(address)},
            {"type", valueTypeName(vt)},
            {"message", QStringLiteral("Target slot no longer holds a valid V8 Smi / Ruby Fixnum (likely moved by GC); re-scan before writing.")}
        };
    }

    if (!writeProcessBytes(address, newBytes.constData(), size_t(newBytes.size()))) {
        return QJsonObject{
            {"ok", false},
            {"error", QStringLiteral("write-memory-failed")},
            {"address", formatAddress(address)},
            {"hint", QStringLiteral("WriteProcessMemory failed (address may be read-only or unmapped).")}
        };
    }

    QByteArray readBack(newBytes.size(), '\0');
    const bool readBackOk = readProcessBytes(address, readBack.data(), size_t(readBack.size()));
    const bool verified = readBackOk && (readBack == newBytes);

    m_undoStack.append(UndoEntry{address, vt, oldBytes, newBytes});

    return QJsonObject{
        {"ok", true},
        {"verified", verified},
        {"address", formatAddress(address)},
        {"type", valueTypeName(vt)},
        {"before", decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(oldBytes.constData()), size_t(oldBytes.size()))},
        {"target", decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(newBytes.constData()), size_t(newBytes.size()))},
        {"after", readBackOk ? decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(readBack.constData()), size_t(readBack.size())) : QJsonValue()},
        {"moduleOffset", formatModuleOffset(address)},
        {"undoDepth", int(m_undoStack.size())}
    };
}

QJsonObject MemoryCheatEngine::setFreeze(quint64 address, const QString &type, const QJsonValue &value, int intervalMs)
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    ValueType vt = ValueType::I32;
    if (!parseValueType(type, &vt)) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-value-type")}};
    }

    QByteArray bytes;
    QString encodeErr;
    if (!encodeNumericValue(vt, value, &bytes, &encodeErr)) {
        return QJsonObject{{"ok", false}, {"error", encodeErr}, {"address", formatAddress(address)}};
    }

    const int clampedInterval = qBound(10, intervalMs, 5000);
    QJsonValue beforeVal;
    QJsonValue afterVal;
    bool verified = false;

    if (!m_freezes.contains(address)) {
        const QJsonObject initialWrite = writeValue(address, type, value);
        if (!initialWrite.value(QStringLiteral("ok")).toBool()) return initialWrite;
        beforeVal = initialWrite.value(QStringLiteral("before"));
        afterVal = initialWrite.value(QStringLiteral("after"));
        verified = initialWrite.value(QStringLiteral("verified")).toBool();
    } else {
        // Re-freezing an already frozen address: pre-read current value, preserve original undo bytes
        // (widening UndoEntry with any newly covered tail bytes BEFORE overwriting), write, and read back.
        QByteArray currentBytes(bytes.size(), '\0');
        if (!readProcessBytes(address, currentBytes.data(), size_t(currentBytes.size()))) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("prewrite-read-failed")},
                {"address", formatAddress(address)},
                {"hint", QStringLiteral("Could not read current memory before updating freeze.")}
            };
        }
        if (!hasValidTaggedSlot(vt, reinterpret_cast<const quint8 *>(currentBytes.constData()), size_t(currentBytes.size()))) {
            m_freezes.remove(address);
            updateFreezeTimerInterval();
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("stale-tagged-slot")},
                {"address", formatAddress(address)},
                {"type", valueTypeName(vt)},
                {"message", QStringLiteral("Target slot no longer holds a valid V8 Smi / Ruby Fixnum (likely moved by GC); re-scan before writing.")}
            };
        }
        beforeVal = decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(currentBytes.constData()), size_t(currentBytes.size()));

        if (!writeProcessBytes(address, bytes.constData(), size_t(bytes.size()))) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("write-memory-failed")},
                {"address", formatAddress(address)},
                {"hint", QStringLiteral("WriteProcessMemory failed (address may be read-only or unmapped).")}
            };
        }

        int existingUndoIdx = -1;
        for (int i = int(m_undoStack.size()) - 1; i >= 0; --i) {
            if (m_undoStack[i].address == address) {
                existingUndoIdx = i;
                break;
            }
        }
        if (existingUndoIdx >= 0) {
            UndoEntry &undo = m_undoStack[existingUndoIdx];
            if (bytes.size() > undo.oldBytes.size()) {
                const int oldLen = int(undo.oldBytes.size());
                undo.oldBytes.append(currentBytes.constData() + oldLen, int(bytes.size()) - oldLen);
                undo.type = vt;
            }
            undo.newBytes = bytes;
        } else {
            m_undoStack.append(UndoEntry{address, vt, currentBytes, bytes});
        }

        QByteArray readBack(bytes.size(), '\0');
        const bool readBackOk = readProcessBytes(address, readBack.data(), size_t(readBack.size()));
        verified = readBackOk && (readBack == bytes);
        afterVal = readBackOk
            ? decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(readBack.constData()), size_t(readBack.size()))
            : QJsonValue();
    }

    FreezeEntry entry;
    entry.address = address;
    entry.type = vt;
    entry.bytes = bytes;
    entry.displayValue = decodeNumericBytes(vt, reinterpret_cast<const quint8 *>(bytes.constData()), size_t(bytes.size()));
    entry.intervalMs = clampedInterval;
    entry.lastWriteMs = m_freezeClock.elapsed();
    m_freezes.insert(address, entry);
    updateFreezeTimerInterval();

    return QJsonObject{
        {"ok", true},
        {"verified", verified},
        {"address", formatAddress(address)},
        {"type", valueTypeName(vt)},
        {"value", entry.displayValue},
        {"before", beforeVal},
        {"after", afterVal},
        {"intervalMs", clampedInterval},
        {"moduleOffset", formatModuleOffset(address)},
        {"activeFreezeCount", int(m_freezes.size())}
    };
}

QJsonObject MemoryCheatEngine::unfreeze(quint64 address)
{
    const bool removed = m_freezes.remove(address);
    updateFreezeTimerInterval();
    return QJsonObject{
        {"ok", true},
        {"address", formatAddress(address)},
        {"removed", removed},
        {"activeFreezeCount", int(m_freezes.size())}
    };
}

void MemoryCheatEngine::clearFreezes()
{
    m_freezes.clear();
    if (m_freezeTimer) m_freezeTimer->stop();
}

QJsonArray MemoryCheatEngine::listFreezes() const
{
    QJsonArray out;
    if (!isAttached()) return out;
    for (auto it = m_freezes.cbegin(); it != m_freezes.cend(); ++it) {
        out.append(QJsonObject{
            {"address", formatAddress(it->address)},
            {"type", valueTypeName(it->type)},
            {"value", it->displayValue},
            {"intervalMs", it->intervalMs},
            {"moduleOffset", formatModuleOffset(it->address)}
        });
    }
    return out;
}

void MemoryCheatEngine::updateFreezeTimerInterval()
{
    if (!m_freezeTimer) return;
    if (m_freezes.isEmpty()) {
        m_freezeTimer->stop();
        return;
    }
    int minMs = 50;
    for (auto it = m_freezes.cbegin(); it != m_freezes.cend(); ++it) {
        minMs = qMin(minMs, it->intervalMs);
    }
    const int tick = qBound(10, minMs, 1000);
    if (!m_freezeTimer->isActive() || m_freezeTimer->interval() != tick) {
        m_freezeTimer->start(tick);
    }
}

void MemoryCheatEngine::onFreezeTick()
{
    if (m_freezes.isEmpty()) {
        if (m_freezeTimer) m_freezeTimer->stop();
        return;
    }
    if (!isAttached()) {
        // isAttached() already called detach() -> clearFreezes()
        return;
    }
    const qint64 now = m_freezeClock.elapsed();
    bool removedAny = false;
    for (auto it = m_freezes.begin(); it != m_freezes.end(); ) {
        if (now - it->lastWriteMs + 2 >= it->intervalMs) {
            if (isTaggedValueType(it->type)) {
                quint8 liveBuf[4]{};
                if (!readProcessBytes(it->address, liveBuf, sizeof(liveBuf))
                    || !hasValidTaggedSlot(it->type, liveBuf, sizeof(liveBuf))) {
                    it = m_freezes.erase(it);
                    removedAny = true;
                    continue;
                }
            }
            writeProcessBytes(it->address, it->bytes.constData(), size_t(it->bytes.size()));
            it->lastWriteMs = now;
        }
        ++it;
    }
    if (removedAny) updateFreezeTimerInterval();
}

QJsonObject MemoryCheatEngine::revertLast()
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    if (m_undoStack.isEmpty()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("nothing-to-revert")}, {"hint", QStringLiteral("The memory undo stack is empty.")}};
    }
    const UndoEntry entry = m_undoStack.takeLast();
    m_freezes.remove(entry.address);
    updateFreezeTimerInterval();

    if (!writeProcessBytes(entry.address, entry.oldBytes.constData(), size_t(entry.oldBytes.size()))) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("revert-write-failed")}, {"address", formatAddress(entry.address)}};
    }
    QByteArray readBack(entry.oldBytes.size(), '\0');
    const bool readBackOk = readProcessBytes(entry.address, readBack.data(), size_t(readBack.size()));
    return QJsonObject{
        {"ok", true},
        {"verified", readBackOk && (readBack == entry.oldBytes)},
        {"address", formatAddress(entry.address)},
        {"type", valueTypeName(entry.type)},
        {"revertedTo", decodeNumericBytes(entry.type, reinterpret_cast<const quint8 *>(entry.oldBytes.constData()), size_t(entry.oldBytes.size()))},
        {"after", readBackOk ? decodeNumericBytes(entry.type, reinterpret_cast<const quint8 *>(readBack.constData()), size_t(readBack.size())) : QJsonValue()},
        {"remainingUndoDepth", int(m_undoStack.size())}
    };
}

QJsonObject MemoryCheatEngine::revertAll()
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    const int stoppedFreezes = int(m_freezes.size());
    clearFreezes();
    QJsonArray results;
    int reverted = 0;
    while (!m_undoStack.isEmpty()) {
        const QJsonObject r = revertLast();
        if (r.value(QStringLiteral("ok")).toBool()) ++reverted;
        results.append(r);
    }
    return QJsonObject{
        {"ok", true},
        {"stoppedFreezes", stoppedFreezes},
        {"revertedCount", reverted},
        {"results", results}
    };
}

QJsonObject MemoryCheatEngine::scanAob(const QString &pattern, const QString &moduleName, int limit) const
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    const int maxResults = qBound(1, limit, 200);
    const QStringList tokens = pattern.trimmed().split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (tokens.isEmpty()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-aob-pattern")}, {"hint", QStringLiteral("Provide space-separated hex bytes with optional ?? wildcards, e.g. \"48 8B ?? ?? 89 43 10\".")}};
    }

    std::vector<quint8> bytes;
    std::vector<bool> mask; // true = exact match, false = wildcard
    bytes.reserve(size_t(tokens.size()));
    mask.reserve(size_t(tokens.size()));
    int firstFixed = -1;
    for (int i = 0; i < tokens.size(); ++i) {
        const QString &tok = tokens[i];
        if (tok == QStringLiteral("?") || tok == QStringLiteral("??") || tok == QStringLiteral("**")) {
            bytes.push_back(0);
            mask.push_back(false);
            continue;
        }
        if (tok.size() != 2) {
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-aob-pattern")}, {"hint", QStringLiteral("Invalid token \"%1\" in AOB pattern; each byte must be 2 hex digits or ??.").arg(tok)}};
        }
        bool ok = false;
        const uint val = tok.toUInt(&ok, 16);
        if (!ok || val > 0xFFu) {
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-aob-pattern")}, {"hint", QStringLiteral("Invalid hex byte \"%1\" in AOB pattern.").arg(tok)}};
        }
        if (firstFixed < 0) firstFixed = i;
        bytes.push_back(static_cast<quint8>(val));
        mask.push_back(true);
    }
    if (firstFixed < 0) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("invalid-aob-pattern")}, {"hint", QStringLiteral("AOB pattern must contain at least one non-wildcard byte.")}};
    }

#ifdef Q_OS_WIN
    quint64 rangeStart = 0;
    quint64 rangeEnd = 0;
    QString resolvedModule;
    if (!moduleName.trimmed().isEmpty()) {
        const QString wanted = moduleName.trimmed();
        bool found = false;
        for (const auto &m : std::as_const(m_modules)) {
            if (m.name.compare(wanted, Qt::CaseInsensitive) == 0) {
                rangeStart = m.base;
                rangeEnd = m.base + m.size;
                resolvedModule = m.name;
                found = true;
                break;
            }
        }
        if (!found) {
            for (const auto &m : std::as_const(m_modules)) {
                if (m.name.contains(wanted, Qt::CaseInsensitive)) {
                    rangeStart = m.base;
                    rangeEnd = m.base + m.size;
                    resolvedModule = m.name;
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("module-not-found")}, {"module", wanted}};
        }
    }

    const QList<MemoryRegionSlice> regions = enumerateRegions(static_cast<HANDLE>(m_processHandle), false, rangeStart, rangeEnd);
    const size_t patLen = bytes.size();
    const size_t overlap = patLen > 1 ? patLen - 1 : 0;
    std::vector<quint8> buf(kScanChunkBytes + overlap);
    const quint8 anchorByte = bytes[size_t(firstFixed)];

    QJsonArray matches;
    bool truncated = false;

    for (const auto &reg : regions) {
        if (matches.size() >= maxResults) { truncated = true; break; }
        size_t offset = 0;
        while (offset < reg.size) {
            if (matches.size() >= maxResults) { truncated = true; break; }
            const size_t scanLen = qMin(kScanChunkBytes, reg.size - offset);
            const size_t readLen = qMin(reg.size - offset, scanLen + overlap);
            size_t got = 0;
            if (readProcessBytes(reg.base + offset, buf.data(), readLen, &got) && got >= patLen) {
                const size_t validEnd = qMin(scanLen, got - patLen + 1);
                size_t searchPos = 0;
                while (searchPos < validEnd) {
                    const size_t anchorStart = searchPos + size_t(firstFixed);
                    const size_t anchorAvail = (validEnd - searchPos);
                    const void *hit = std::memchr(buf.data() + anchorStart, anchorByte, anchorAvail);
                    if (!hit) break;
                    const size_t foundAnchor = size_t(static_cast<const quint8 *>(hit) - buf.data());
                    const size_t candPos = foundAnchor - size_t(firstFixed);
                    bool fullMatch = true;
                    for (size_t k = 0; k < patLen; ++k) {
                        if (mask[k] && buf[candPos + k] != bytes[k]) {
                            fullMatch = false;
                            break;
                        }
                    }
                    if (fullMatch) {
                        const quint64 matchAddr = reg.base + offset + candPos;
                        const QByteArray matchedBytes(reinterpret_cast<const char *>(buf.data() + candPos), int(patLen));
                        matches.append(QJsonObject{
                            {"address", formatAddress(matchAddr)},
                            {"moduleOffset", formatModuleOffset(matchAddr)},
                            {"matchedHex", QString::fromLatin1(matchedBytes.toHex(' ').toUpper())}
                        });
                        if (matches.size() >= maxResults) { truncated = true; break; }
                    }
                    searchPos = candPos + 1;
                }
            }
            offset += scanLen;
        }
    }

    return QJsonObject{
        {"ok", true},
        {"pattern", pattern.trimmed()},
        {"module", resolvedModule},
        {"totalMatches", int(matches.size())},
        {"truncated", truncated},
        {"matches", matches}
    };
#else
    Q_UNUSED(moduleName);
    return QJsonObject{{"ok", false}, {"error", QStringLiteral("unsupported-platform")}};
#endif
}

QJsonObject MemoryCheatEngine::resolvePointerChain(const QString &moduleName, quint64 baseOffset,
                                                   const QList<qint64> &offsets, const QString &valueType) const
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }

    quint64 startAddress = 0;
    QString resolvedModule;
    if (!moduleName.trimmed().isEmpty()) {
        const QString wanted = moduleName.trimmed();
        bool found = false;
        for (const auto &m : std::as_const(m_modules)) {
            if (m.name.compare(wanted, Qt::CaseInsensitive) == 0) {
                startAddress = m.base + baseOffset;
                resolvedModule = m.name;
                found = true;
                break;
            }
        }
        if (!found) {
            return QJsonObject{{"ok", false}, {"error", QStringLiteral("module-not-found")}, {"module", wanted}};
        }
    } else {
        // If baseOffset is already directly readable as an absolute address, use it; otherwise add mainModuleBase
        quint8 probe = 0;
        if (baseOffset >= 0x10000u && readProcessBytes(baseOffset, &probe, 1)) {
            startAddress = baseOffset;
        } else {
            startAddress = m_attached.mainModuleBase + baseOffset;
            resolvedModule = m_attached.name;
        }
    }

    const size_t ptrSize = m_is64Bit ? 8u : 4u;
    quint64 current = startAddress;
    QJsonArray steps;

    for (int i = 0; i < offsets.size(); ++i) {
        quint64 ptrVal = 0;
        if (ptrSize == 8u) {
            if (!readProcessBytes(current, &ptrVal, 8u)) {
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("pointer-read-failed")},
                    {"failedStep", i},
                    {"pointerAddress", formatAddress(current)},
                    {"steps", steps}
                };
            }
        } else {
            quint32 ptr32 = 0;
            if (!readProcessBytes(current, &ptr32, 4u)) {
                return QJsonObject{
                    {"ok", false},
                    {"error", QStringLiteral("pointer-read-failed")},
                    {"failedStep", i},
                    {"pointerAddress", formatAddress(current)},
                    {"steps", steps}
                };
            }
            ptrVal = quint64(ptr32);
        }
        if (ptrVal == 0) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("null-pointer-in-chain")},
                {"failedStep", i},
                {"pointerAddress", formatAddress(current)},
                {"steps", steps}
            };
        }
        const qint64 off = offsets[i];
        quint64 next = ptrVal + static_cast<quint64>(off);
        if (!m_is64Bit) next &= 0xFFFFFFFFULL;
        steps.append(QJsonObject{
            {"step", i},
            {"pointerAddress", formatAddress(current)},
            {"dereferenced", formatAddress(ptrVal)},
            {"offset", formatSignedOffset(off)},
            {"nextAddress", formatAddress(next)}
        });
        current = next;
    }

    QJsonObject out{
        {"ok", true},
        {"module", resolvedModule},
        {"baseAddress", formatAddress(startAddress)},
        {"address", formatAddress(current)},
        {"moduleOffset", formatModuleOffset(current)},
        {"pointerWidth", int(ptrSize)},
        {"steps", steps}
    };

    if (!valueType.trimmed().isEmpty()) {
        const QJsonObject valObj = readValue(current, valueType);
        out.insert(QStringLiteral("type"), valueType.trimmed().toLower());
        if (valObj.value(QStringLiteral("ok")).toBool()) {
            out.insert(QStringLiteral("value"), valObj.value(QStringLiteral("value")));
            out.insert(QStringLiteral("rawHex"), valObj.value(QStringLiteral("rawHex")));
        } else {
            out.insert(QStringLiteral("readError"), valObj.value(QStringLiteral("error")));
        }
    }
    return out;
}

// ============================================================================
// CE-style hardware write breakpoints & code patching delegation
// ============================================================================
MemoryCheatEngine::WriterAnalyzeSnapshot MemoryCheatEngine::snapshotForWriterAnalysis()
{
    WriterAnalyzeSnapshot snap;
    if (!isAttached()) {
        snap.error = QStringLiteral("mem-not-attached");
        return snap;
    }
#ifdef Q_OS_WIN
    refreshModules();
    HANDLE dupHandle = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(),
                         static_cast<HANDLE>(m_processHandle),
                         GetCurrentProcess(),
                         &dupHandle,
                         PROCESS_VM_READ | PROCESS_QUERY_INFORMATION,
                         FALSE,
                         0)) {
        snap.error = QStringLiteral("duplicate-handle-failed");
        return snap;
    }
    snap.ok = true;
    snap.readHandle = dupHandle;
    snap.pid = m_attached.pid;
    snap.is64Bit = m_is64Bit;
    snap.modules = m_modules;
    return snap;
#else
    snap.error = QStringLiteral("unsupported-platform");
    return snap;
#endif
}

QJsonObject MemoryCheatEngine::analyzeValueWriter(quint64 address, const QString &type,
                                                  const QString &intent, int timeoutMs,
                                                  const std::atomic<bool> *cancelFlag)
{
    WriterAnalyzeSnapshot snap = snapshotForWriterAnalysis();
    if (!snap.ok) {
        return QJsonObject{{"ok", false}, {"error", snap.error.isEmpty() ? QStringLiteral("mem-not-attached") : snap.error}};
    }
    ValueType vt = ValueType::I32;
    int watchSize = 4;
    if (parseValueType(type, &vt)) {
        const int sz = valueTypeByteSize(vt);
        if (sz > 0) watchSize = sz;
    }
    return MemoryCodePatcher::analyzeValueWriter(snap.readHandle, snap.pid, snap.is64Bit, snap.modules,
                                                 address, watchSize, intent, timeoutMs, cancelFlag);
}

QJsonObject MemoryCheatEngine::previewCodePatch(const QJsonObject &params) const
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    return m_patcher->previewCodePatch(m_processHandle, m_is64Bit, m_modules, params);
}

QJsonObject MemoryCheatEngine::applyCodePatch(const QJsonObject &params)
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    refreshModules();
    return m_patcher->applyCodePatch(m_processHandle, m_is64Bit, m_modules, params);
}

QJsonObject MemoryCheatEngine::revertCodePatch(const QString &patchId)
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    return m_patcher->revertPatch(m_processHandle, patchId);
}

QJsonObject MemoryCheatEngine::revertAllCodePatches()
{
    if (!isAttached()) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("mem-not-attached")}};
    }
    return m_patcher->revertAllPatches(m_processHandle);
}

QJsonArray MemoryCheatEngine::listCodePatches() const
{
    if (!m_patcher) return {};
    return m_patcher->listPatches();
}
