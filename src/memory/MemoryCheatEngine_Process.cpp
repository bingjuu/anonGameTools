#include "detail/MemoryCheatEngineInternal.h"

namespace {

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

#ifdef Q_OS_WIN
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
#endif

bool isUnrealShippingExeName(const QString &name)
{
    return name.endsWith(QStringLiteral("-Win64-Shipping.exe"), Qt::CaseInsensitive)
        || name.endsWith(QStringLiteral("-Win32-Shipping.exe"), Qt::CaseInsensitive);
}

bool isUnrealNoiseExeName(const QString &name)
{
    return name.compare(QStringLiteral("EpicWebHelper.exe"), Qt::CaseInsensitive) == 0
        || name.compare(QStringLiteral("UnrealCEFSubProcess.exe"), Qt::CaseInsensitive) == 0
        || name.startsWith(QStringLiteral("CrashReportClient"), Qt::CaseInsensitive)
        || name.startsWith(QStringLiteral("UEPrereqSetup_"), Qt::CaseInsensitive)
        || name.startsWith(QStringLiteral("UE4PrereqSetup_"), Qt::CaseInsensitive);
}

} // namespace

#ifdef Q_OS_WIN
namespace memory_cheat_detail {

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

QList<MemoryRegionSlice> enumerateRegions(HANDLE hProc, bool writableOnly,
                                          quint64 rangeStart, quint64 rangeEnd)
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

} // namespace memory_cheat_detail
#endif

using namespace memory_cheat_detail;

// ============================================================================
// Process enumeration & target PID resolution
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

qint64 MemoryCheatEngine::pickUnrealShippingCandidate(qint64 targetPid,
                                                      const QString &targetExePath,
                                                      const QList<ProcessSnapshotEntry> &entries)
{
    if (targetPid <= 0 || targetExePath.isEmpty()) return 0;

    const QFileInfo targetFi(targetExePath);
    if (isUnrealShippingExeName(targetFi.fileName())) {
        return 0; // Already a UE Shipping process
    }

    QString targetDir = QDir::cleanPath(targetFi.path()).toLower();
    if (!targetDir.isEmpty() && !targetDir.endsWith(QLatin1Char('/'))) {
        targetDir.append(QLatin1Char('/'));
    }

    QHash<qint64, qint64> parentOfPid;
    parentOfPid.reserve(entries.size());
    for (const ProcessSnapshotEntry &e : entries) {
        if (e.pid > 0) parentOfPid.insert(e.pid, e.parentPid);
    }

    qint64 bestPid = 0;
    quint64 bestWs = 0;
    bool bestAttachable = false;

    for (const ProcessSnapshotEntry &e : entries) {
        if (e.pid <= 0 || e.pid == targetPid) continue;
        const QString name = !e.exeName.isEmpty() ? e.exeName : QFileInfo(e.exePath).fileName();
        if (isUnrealNoiseExeName(name) || !isUnrealShippingExeName(name)) continue;

        const bool isDirectChild = (e.parentPid == targetPid);
        const bool isGrandChild = (e.parentPid > 0 && parentOfPid.value(e.parentPid, 0) == targetPid);

        bool isSameGameTree = false;
        if (!targetDir.isEmpty() && !e.exePath.isEmpty()) {
            const QString candPath = QDir::cleanPath(e.exePath).toLower();
            if (candPath.startsWith(targetDir)
                && !candPath.contains(QStringLiteral("/engine/binaries/"))
                && (candPath.contains(QStringLiteral("/binaries/win64/"))
                    || candPath.contains(QStringLiteral("/binaries/win32/")))) {
                isSameGameTree = true;
            }
        }

        if (!isDirectChild && !isGrandChild && !isSameGameTree) continue;

        if (bestPid == 0
            || (e.attachable && !bestAttachable)
            || (e.attachable == bestAttachable && e.workingSet > bestWs)
            || (e.attachable == bestAttachable && e.workingSet == bestWs && e.pid < bestPid)) {
            bestPid = e.pid;
            bestWs = e.workingSet;
            bestAttachable = e.attachable;
        }
    }

    return bestPid;
}

qint64 MemoryCheatEngine::findLiveUnrealShippingPid(qint64 rootPid, const QString &targetExePath)
{
#ifdef Q_OS_WIN
    if (rootPid <= 0 || targetExePath.isEmpty()) return 0;
    const QFileInfo fi(targetExePath);
    if (isUnrealShippingExeName(fi.fileName())) return 0;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    const DWORD selfPid = GetCurrentProcessId();
    QList<ProcessSnapshotEntry> snapEntries;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4 || pe.th32ProcessID == selfPid
                || qint64(pe.th32ProcessID) == rootPid) {
                continue;
            }
            const QString exeName = QString::fromWCharArray(pe.szExeFile);
            ProcessSnapshotEntry se;
            se.pid = qint64(pe.th32ProcessID);
            se.parentPid = qint64(pe.th32ParentProcessID);
            se.exeName = exeName;

            if (isUnrealShippingExeName(exeName) && !isUnrealNoiseExeName(exeName)) {
                HANDLE hQuery = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (hQuery) {
                    se.exePath = queryProcessImagePath(hQuery);
                    se.workingSet = queryProcessWorkingSet(hQuery);
                    CloseHandle(hQuery);
                }
                HANDLE hAttach = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION, FALSE, pe.th32ProcessID);
                if (hAttach) {
                    se.attachable = true;
                    CloseHandle(hAttach);
                }
            }
            snapEntries.append(std::move(se));
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pickUnrealShippingCandidate(rootPid, targetExePath, snapEntries);
#else
    Q_UNUSED(rootPid);
    Q_UNUSED(targetExePath);
    return 0;
#endif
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

    struct RawSnapProc {
        DWORD pid = 0;
        DWORD parentPid = 0;
        QString exeName;
    };

    QList<RawSnapProc> candidates;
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
            candidates.append(RawSnapProc{pe.th32ProcessID, pe.th32ParentProcessID, exeName});
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    const QString effectiveKey = targetKey.isEmpty() ? targetName.toLower() : targetKey;
    if (effectiveKey.isEmpty()) return 0;

    // 1. Preserve 100% of existing Chromium/NW.js/Electron --type=renderer redirect
    qint64 bestPid = 0;
    quint64 bestWs = 0;
    bool bestAttachable = false;

    for (const auto &cand : std::as_const(candidates)) {
        if (!targetName.isEmpty() && cand.exeName.compare(targetName, Qt::CaseInsensitive) != 0)
            continue;
        HANDLE hQuery = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, cand.pid);
        if (!hQuery) continue;
        const QString candExePath = queryProcessImagePath(hQuery);
        const QString candKey = normalizeExeGroupKey(candExePath, cand.exeName);
        if (candKey != effectiveKey) {
            CloseHandle(hQuery);
            continue;
        }
        const QString candCmd = queryProcessCommandLine(hQuery);
        const quint64 candWs = queryProcessWorkingSet(hQuery);
        CloseHandle(hQuery);

        if (detectProcessRole(candCmd, false) != QStringLiteral("renderer")) continue;

        bool attachable = false;
        HANDLE hAttach = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION, FALSE, cand.pid);
        if (hAttach) {
            attachable = true;
            CloseHandle(hAttach);
        }

        if (bestPid == 0
            || (attachable && !bestAttachable)
            || (attachable == bestAttachable && candWs > bestWs)) {
            bestPid = qint64(cand.pid);
            bestWs = candWs;
            bestAttachable = attachable;
        }
    }
    if (bestPid > 0) return bestPid;

    // 2. Unreal Engine root bootstrapper -> live *-Win64-Shipping.exe / *-Win32-Shipping.exe redirect
    if (!targetExePath.isEmpty()
        && !isUnrealShippingExeName(targetName)
        && detectEngineHint(targetExePath) == QLatin1String("unreal")) {
        QList<ProcessSnapshotEntry> snapEntries;
        snapEntries.reserve(candidates.size());
        for (const auto &cand : std::as_const(candidates)) {
            ProcessSnapshotEntry se;
            se.pid = qint64(cand.pid);
            se.parentPid = qint64(cand.parentPid);
            se.exeName = cand.exeName;

            if (isUnrealShippingExeName(cand.exeName) && !isUnrealNoiseExeName(cand.exeName)) {
                HANDLE hQuery = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, cand.pid);
                if (hQuery) {
                    se.exePath = queryProcessImagePath(hQuery);
                    se.workingSet = queryProcessWorkingSet(hQuery);
                    CloseHandle(hQuery);
                }
                HANDLE hAttach = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION, FALSE, cand.pid);
                if (hAttach) {
                    se.attachable = true;
                    CloseHandle(hAttach);
                }
            }
            snapEntries.append(std::move(se));
        }
        return pickUnrealShippingCandidate(pid, targetExePath, snapEntries);
    }

    return 0;
#else
    Q_UNUSED(pid);
    return 0;
#endif
}
