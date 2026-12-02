#include "MemoryCheatEngineInternal.h"
#include "EngineDetector.h"

#include <QRegularExpression>

using namespace memory_cheat_detail;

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
        || h == QLatin1String("pgmmv")
        || h == QLatin1String("cocos2dx")
        || h == QLatin1String("siglus")
        || h == QLatin1String("yuris")
        || h == QLatin1String("alicesoft")
        || h == QLatin1String("bgi-advhd")
        || h == QLatin1String("srpg-studio")) {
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
        || h == QLatin1String("pgmmv")
        || h == QLatin1String("cocos2dx")
        || h == QLatin1String("siglus")
        || h == QLatin1String("yuris")
        || h == QLatin1String("alicesoft")
        || h == QLatin1String("bgi-advhd")
        || h == QLatin1String("srpg-studio")) {
        return QStringLiteral("i32 / f32 / f64 (handled automatically by type=\"auto\")");
    }
    if (h == QLatin1String("java")) {
        return QStringLiteral("i32 / f64 (handled automatically by type=\"auto\")");
    }
    return QStringLiteral("standard (i32 / f32 / f64 / i64)");
}

// ============================================================================
// Attach / Detach / Modules / Raw Process I/O
// ============================================================================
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
