#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace imgtr::ort_loader {

struct OrtEnv;
struct OrtStatus;
struct OrtMemoryInfo;
struct OrtSession;
struct OrtValue;
struct OrtRunOptions;
struct OrtTensorTypeAndShapeInfo;
struct OrtSessionOptions;

struct OrtAllocator {
    uint32_t version;
    void *(__stdcall *Alloc)(OrtAllocator *this_, size_t size);
    void(__stdcall *Free)(OrtAllocator *this_, void *p);
    const OrtMemoryInfo *(__stdcall *Info)(const OrtAllocator *this_);
    void *(__stdcall *Reserve)(OrtAllocator *this_, size_t size);
};

// Exact slot layout 0..100 verified against Microsoft onnxruntime_c_api.h (MIT License).
struct MinimalOrtApi {
    void *fnTable[101];

    const char *GetErrorMessage(const OrtStatus *status) const {
        using Fn = const char *(__stdcall *)(const OrtStatus *);
        return reinterpret_cast<Fn>(fnTable[2])(status);
    }
    OrtStatus *CreateEnv(int logLevel, const char *logId, OrtEnv **out) const {
        using Fn = OrtStatus *(__stdcall *)(int, const char *, OrtEnv **);
        return reinterpret_cast<Fn>(fnTable[3])(logLevel, logId, out);
    }
    OrtStatus *CreateSession(const OrtEnv *env, const wchar_t *modelPath, const OrtSessionOptions *opts, OrtSession **out) const {
        using Fn = OrtStatus *(__stdcall *)(const OrtEnv *, const wchar_t *, const OrtSessionOptions *, OrtSession **);
        return reinterpret_cast<Fn>(fnTable[7])(env, modelPath, opts, out);
    }
    OrtStatus *Run(OrtSession *session, const OrtRunOptions *runOpts,
                   const char *const *inNames, const OrtValue *const *inputs, size_t inLen,
                   const char *const *outNames, size_t outLen, OrtValue **outputs) const {
        using Fn = OrtStatus *(__stdcall *)(OrtSession *, const OrtRunOptions *,
                                            const char *const *, const OrtValue *const *, size_t,
                                            const char *const *, size_t, OrtValue **);
        return reinterpret_cast<Fn>(fnTable[9])(session, runOpts, inNames, inputs, inLen, outNames, outLen, outputs);
    }
    OrtStatus *CreateSessionOptions(OrtSessionOptions **out) const {
        using Fn = OrtStatus *(__stdcall *)(OrtSessionOptions **);
        return reinterpret_cast<Fn>(fnTable[10])(out);
    }
    OrtStatus *SetSessionGraphOptimizationLevel(OrtSessionOptions *opts, int level) const {
        using Fn = OrtStatus *(__stdcall *)(OrtSessionOptions *, int);
        return reinterpret_cast<Fn>(fnTable[23])(opts, level);
    }
    OrtStatus *SetIntraOpNumThreads(OrtSessionOptions *opts, int threads) const {
        using Fn = OrtStatus *(__stdcall *)(OrtSessionOptions *, int);
        return reinterpret_cast<Fn>(fnTable[24])(opts, threads);
    }
    OrtStatus *SessionGetInputName(const OrtSession *session, size_t idx, OrtAllocator *alloc, char **val) const {
        using Fn = OrtStatus *(__stdcall *)(const OrtSession *, size_t, OrtAllocator *, char **);
        return reinterpret_cast<Fn>(fnTable[36])(session, idx, alloc, val);
    }
    OrtStatus *SessionGetOutputName(const OrtSession *session, size_t idx, OrtAllocator *alloc, char **val) const {
        using Fn = OrtStatus *(__stdcall *)(const OrtSession *, size_t, OrtAllocator *, char **);
        return reinterpret_cast<Fn>(fnTable[37])(session, idx, alloc, val);
    }
    OrtStatus *CreateTensorWithDataAsOrtValue(const OrtMemoryInfo *info, void *data, size_t dataLen,
                                              const int64_t *shape, size_t shapeLen, int type, OrtValue **out) const {
        using Fn = OrtStatus *(__stdcall *)(const OrtMemoryInfo *, void *, size_t, const int64_t *, size_t, int, OrtValue **);
        return reinterpret_cast<Fn>(fnTable[49])(info, data, dataLen, shape, shapeLen, type, out);
    }
    OrtStatus *GetTensorMutableData(OrtValue *val, void **out) const {
        using Fn = OrtStatus *(__stdcall *)(OrtValue *, void **);
        return reinterpret_cast<Fn>(fnTable[51])(val, out);
    }
    OrtStatus *GetTensorElementType(const OrtTensorTypeAndShapeInfo *info, int *out) const {
        using Fn = OrtStatus *(__stdcall *)(const OrtTensorTypeAndShapeInfo *, int *);
        return reinterpret_cast<Fn>(fnTable[60])(info, out);
    }
    OrtStatus *GetDimensionsCount(const OrtTensorTypeAndShapeInfo *info, size_t *out) const {
        using Fn = OrtStatus *(__stdcall *)(const OrtTensorTypeAndShapeInfo *, size_t *);
        return reinterpret_cast<Fn>(fnTable[61])(info, out);
    }
    OrtStatus *GetDimensions(const OrtTensorTypeAndShapeInfo *info, int64_t *dims, size_t len) const {
        using Fn = OrtStatus *(__stdcall *)(const OrtTensorTypeAndShapeInfo *, int64_t *, size_t);
        return reinterpret_cast<Fn>(fnTable[62])(info, dims, len);
    }
    OrtStatus *GetTensorTypeAndShape(const OrtValue *val, OrtTensorTypeAndShapeInfo **out) const {
        using Fn = OrtStatus *(__stdcall *)(const OrtValue *, OrtTensorTypeAndShapeInfo **);
        return reinterpret_cast<Fn>(fnTable[65])(val, out);
    }
    OrtStatus *CreateCpuMemoryInfo(int allocType, int memType, OrtMemoryInfo **out) const {
        using Fn = OrtStatus *(__stdcall *)(int, int, OrtMemoryInfo **);
        return reinterpret_cast<Fn>(fnTable[69])(allocType, memType, out);
    }
    OrtStatus *AllocatorFree(OrtAllocator *alloc, void *p) const {
        using Fn = OrtStatus *(__stdcall *)(OrtAllocator *, void *);
        return reinterpret_cast<Fn>(fnTable[76])(alloc, p);
    }
    OrtStatus *GetAllocatorWithDefaultOptions(OrtAllocator **out) const {
        using Fn = OrtStatus *(__stdcall *)(OrtAllocator **);
        return reinterpret_cast<Fn>(fnTable[78])(out);
    }
    void ReleaseEnv(OrtEnv *p) const {
        using Fn = void(__stdcall *)(OrtEnv *);
        if (p) reinterpret_cast<Fn>(fnTable[92])(p);
    }
    void ReleaseStatus(OrtStatus *p) const {
        using Fn = void(__stdcall *)(OrtStatus *);
        if (p) reinterpret_cast<Fn>(fnTable[93])(p);
    }
    void ReleaseMemoryInfo(OrtMemoryInfo *p) const {
        using Fn = void(__stdcall *)(OrtMemoryInfo *);
        if (p) reinterpret_cast<Fn>(fnTable[94])(p);
    }
    void ReleaseSession(OrtSession *p) const {
        using Fn = void(__stdcall *)(OrtSession *);
        if (p) reinterpret_cast<Fn>(fnTable[95])(p);
    }
    void ReleaseValue(OrtValue *p) const {
        using Fn = void(__stdcall *)(OrtValue *);
        if (p) reinterpret_cast<Fn>(fnTable[96])(p);
    }
    void ReleaseTensorTypeAndShapeInfo(OrtTensorTypeAndShapeInfo *p) const {
        using Fn = void(__stdcall *)(OrtTensorTypeAndShapeInfo *);
        if (p) reinterpret_cast<Fn>(fnTable[99])(p);
    }
    void ReleaseSessionOptions(OrtSessionOptions *p) const {
        using Fn = void(__stdcall *)(OrtSessionOptions *);
        if (p) reinterpret_cast<Fn>(fnTable[100])(p);
    }
    bool hasRequiredFunctions() const {
        static constexpr size_t kUsedSlots[] = {
            2, 3, 7, 9, 10, 23, 24, 36, 37, 49, 51,
            60, 61, 62, 65, 69, 76, 78, 92, 93, 94, 95, 96, 99, 100
        };
        for (const size_t idx : kUsedSlots) {
            if (!fnTable[idx])
                return false;
        }
        return true;
    }
};

struct PinnedOrtRuntime {
    const MinimalOrtApi *ort = nullptr;
    OrtEnv *env = nullptr;
    OrtMemoryInfo *memInfo = nullptr;
};

QStringList candidateVendorSubdirs(const QString &vendorImageTranslateDir);
QString normalizeCachePath(const QString &path);
std::mutex &cacheMutex();

// Acquires a process-lifetime pinned onnxruntime.dll (zero FreeLibrary at teardown).
// Caller may hold cacheMutex() ONLY if calling *Locked; acquirePinnedOrtDll/Runtime lock internally.
bool ensurePinnedOrtDll(const QString &dllPath, const MinimalOrtApi *&outOrt, QString *errOut = nullptr);
bool ensurePinnedOrtRuntimeLocked(const QString &dllPath, PinnedOrtRuntime &outRuntime, QString *errOut = nullptr);

bool checkOrtStatus(const MinimalOrtApi *ort, OrtStatus *st, const char *step, QString &errOut);

bool createOrtSessionWithIoNames(const PinnedOrtRuntime &rt,
                                 const QString &modelPath,
                                 int numInputs,
                                 int numOutputs,
                                 OrtSession *&outSession,
                                 std::vector<std::string> &outInputNames,
                                 std::vector<std::string> &outOutputNames,
                                 QString &errOut);

bool extractTensorFloatDataAndShape(const MinimalOrtApi *ort,
                                    OrtValue *tensor,
                                    const char *stepPrefix,
                                    QVector<int64_t> &dimsOut,
                                    float *&dataOut,
                                    QString &errOut);

} // namespace imgtr::ort_loader
