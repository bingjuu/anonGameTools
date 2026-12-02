#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QTimer>
#include <QVector>
#include <atomic>
#include <memory>

class MemoryCodePatcher;

class MemoryCheatEngine : public QObject
{
    Q_OBJECT

public:
    struct ProcessInfo {
        qint64 pid = 0;
        qint64 parentPid = 0;
        QString name;
        QString exePath;
        QString windowTitle;
        QString arch; // "x64", "x86", "arm64", "unknown"
        QString role; // "main", "browser", "renderer", "gpu", "utility", "crashpad"
        QString engineHint; // "rpgmaker-mz", "rpgmaker-mv", "rpgmaker-ruby", "nwjs-electron", "unity", "unreal", "renpy", "gamemaker", "godot", "love-lua", "kirikiri", "wolf-rpg", "native"
        quint64 workingSetBytes = 0;
        qint64 recommendedPid = 0;
        bool attachable = false;
        quint64 mainModuleBase = 0;

        QJsonObject toJson() const;
    };

    struct ModuleInfo {
        QString name;
        quint64 base = 0;
        quint64 size = 0;
    };

    struct WriterAnalyzeSnapshot {
        bool ok = false;
        QString error;
        void *readHandle = nullptr; // duplicated PROCESS_VM_READ | PROCESS_QUERY_INFORMATION; closed by MemoryCodePatcher::analyzeValueWriter
        qint64 pid = 0;
        bool is64Bit = true;
        QList<ModuleInfo> modules;
    };

    enum class ValueType : quint8 {
        I8 = 0,
        I16,
        I32,
        I64,
        U8,
        U16,
        U32,
        U64,
        F32,
        F64,
        Utf8,
        Utf16,
        V8Smi,
        RubyFixnum
    };

    explicit MemoryCheatEngine(QObject *parent = nullptr);
    ~MemoryCheatEngine() override;

    // Static type, address, role & engine helpers
    static bool parseValueType(const QString &name, ValueType *out);
    static QString valueTypeName(ValueType type);
    static int valueTypeByteSize(ValueType type);
    static bool parseAddress(const QJsonValue &val, quint64 *out);
    static QString formatAddress(quint64 address);
    static QString detectProcessRole(const QString &cmdLine, bool hasRendererSibling);
    static QString detectEngineHint(const QString &exePath);
    static QList<ValueType> autoScanTypesForEngine(const QString &engineHint);
    static QString encodingHintForEngine(const QString &engineHint);

    struct ProcessSnapshotEntry {
        qint64 pid = 0;
        qint64 parentPid = 0;
        QString exeName;
        QString exePath;
        quint64 workingSet = 0;
        bool attachable = false;
    };

    // Process enumeration & lifecycle
    QList<ProcessInfo> listGameProcesses(const QString &nameFilter = QString()) const;
    static qint64 pickUnrealShippingCandidate(qint64 targetPid,
                                              const QString &targetExePath,
                                              const QList<ProcessSnapshotEntry> &entries);
    static qint64 findLiveUnrealShippingPid(qint64 rootPid, const QString &targetExePath);
    qint64 resolveRecommendedRendererPid(qint64 pid) const;
    bool attach(qint64 pid, QString *err = nullptr, const QString &engineHintOverride = QString());
    void detach();
    bool isAttached() const;
    ProcessInfo attachedProcess() const;
    QList<ModuleInfo> modules() const;
    QString formatModuleOffset(quint64 address) const;

    // Goal-oriented bounded-memory scanner (action: start | narrow | status | reset)
    QJsonObject locateValue(const QJsonObject &params);

    // Direct read / write / freeze / revert / AOB / pointer chain
    QJsonObject readValue(quint64 address, const QString &type, int maxStringBytes = 128) const;
    QJsonObject writeValue(quint64 address, const QString &type, const QJsonValue &value);
    QJsonObject setFreeze(quint64 address, const QString &type, const QJsonValue &value, int intervalMs = 50);
    QJsonObject unfreeze(quint64 address);
    void clearFreezes();
    QJsonArray listFreezes() const;
    QJsonObject revertLast();
    QJsonObject revertAll();
    QJsonObject scanAob(const QString &pattern, const QString &moduleName = QString(), int limit = 20) const;
    QJsonObject resolvePointerChain(const QString &moduleName, quint64 baseOffset,
                                    const QList<qint64> &offsets, const QString &valueType = QString()) const;

    // CE-style hardware write breakpoint + Zydis analysis + AsmJit/AsmTK code patching
    WriterAnalyzeSnapshot snapshotForWriterAnalysis(); // main-thread only: validates attach, refreshes modules, duplicates read-only HANDLE
    QJsonObject analyzeValueWriter(quint64 address, const QString &type = QStringLiteral("i32"),
                                   const QString &intent = QStringLiteral("inspect_writer"),
                                   int timeoutMs = 8000,
                                   const std::atomic<bool> *cancelFlag = nullptr);
    QJsonObject previewCodePatch(const QJsonObject &params) const;
    QJsonObject applyCodePatch(const QJsonObject &params);
    QJsonObject revertCodePatch(const QString &patchId);
    QJsonObject revertAllCodePatches();
    QJsonArray listCodePatches() const;

    // Tuning / test hooks (default 1,000,000 hits in RAM before spilling to temp file)
    void setMaxInMemoryHits(qsizetype maxHits) { m_maxInMemoryHits = maxHits > 0 ? maxHits : 1000000; }
    bool isScanSpilledToDisk() const { return m_scanSpilled; }

private:
#pragma pack(push, 1)
    struct ScanHitRecord {
        quint64 address = 0;
        quint8 valueType = 0;
        quint8 rawSize = 0;
        quint8 reserved[6] = {};
        quint8 rawValue[8] = {};
    };
#pragma pack(pop)
    static_assert(sizeof(ScanHitRecord) == 24, "ScanHitRecord must stay 24 bytes");

    struct FreezeEntry {
        quint64 address = 0;
        ValueType type = ValueType::I32;
        QByteArray bytes;
        QJsonValue displayValue;
        int intervalMs = 50;
        qint64 lastWriteMs = 0;
    };

    struct UndoEntry {
        quint64 address = 0;
        ValueType type = ValueType::I32;
        QByteArray oldBytes;
        QByteArray newBytes;
    };

    enum class ScanMode : quint8 {
        None = 0,
        HitList,
        UnknownSnapshot
    };

    struct TempBinaryFile;

    void resetScanState();
    void refreshModules();
    void onFreezeTick();
    void updateFreezeTimerInterval();
    bool readProcessBytes(quint64 address, void *buffer, size_t size, size_t *bytesRead = nullptr) const;
    bool writeProcessBytes(quint64 address, const void *buffer, size_t size, size_t *bytesWritten = nullptr) const;
    QJsonObject buildLocateResponse(const QString &action, int limit,
                                    const QHash<QPair<quint64, quint8>, QJsonValue> &previousValues = {}) const;
    QJsonArray probeNearbyMirrors(quint64 address, ValueType type, const QJsonValue &liveValue,
                                  const QList<ScanHitRecord> &allCandidates) const;

    void *m_processHandle = nullptr; // Win32 HANDLE
    bool m_hasSynchronize = false;
    bool m_is64Bit = true;
    ProcessInfo m_attached;
    QList<ModuleInfo> m_modules; // sorted by base ascending

    // Bounded scan session state
    ScanMode m_scanMode = ScanMode::None;
    QList<ValueType> m_scanTypes;
    bool m_scanAutoMode = true;
    bool m_scanFastScan = true;
    QByteArray m_scanStringPattern;
    qsizetype m_maxInMemoryHits = 1000000;
    quint64 m_totalHits = 0;
    QHash<quint8, quint64> m_hitsByType;
    QVector<ScanHitRecord> m_inMemoryHits;
    bool m_scanSpilled = false;
    std::unique_ptr<TempBinaryFile> m_hitSpillFile;
    std::unique_ptr<TempBinaryFile> m_unknownSnapshotFile;
    quint64 m_unknownSnapshotChunkCount = 0;
    quint64 m_unknownSnapshotBytes = 0;

    // Freezes & undo stack
    QHash<quint64, FreezeEntry> m_freezes;
    QTimer *m_freezeTimer = nullptr;
    QElapsedTimer m_freezeClock;
    QList<UndoEntry> m_undoStack;
    std::unique_ptr<MemoryCodePatcher> m_patcher;
};
