#include "image_translate/OrtDynamicLoader.h"

#include "foundation/AppPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>

namespace imgtr::ort_loader {

namespace {

struct MinimalOrtApiBase {
    const MinimalOrtApi *(__stdcall *GetApi)(uint32_t version);
    const char *(__stdcall *GetVersionString)(void);
};

struct PinnedOrtDll {
#ifdef Q_OS_WIN
    HMODULE mod = nullptr;
#endif
    const MinimalOrtApi *ort = nullptr;
    OrtEnv *env = nullptr;
    OrtMemoryInfo *memInfo = nullptr;
};

struct OrtLoaderState {
    std::mutex mu;
    QHash<QString, PinnedOrtDll> dlls;
};

OrtLoaderState &loaderState()
{
    // Process-lifetime cache: never call FreeLibrary or ReleaseEnv/ReleaseSession during
    // static teardown / DLL_PROCESS_DETACH to avoid Windows Loader Lock deadlocks.
    static auto *s_state = new OrtLoaderState();
    return *s_state;
}

#ifdef Q_OS_WIN
const MinimalOrtApi *loadOrtApi(const QString &dllPath, HMODULE *outMod, QString *errOut)
{
    const QString absPath = QDir::cleanPath(QFileInfo(dllPath).absoluteFilePath());
    const QString native = QDir::toNativeSeparators(absPath);
    HMODULE mod = LoadLibraryExW(reinterpret_cast<const wchar_t *>(native.utf16()),
                                 nullptr,
                                 LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mod) {
        if (errOut)
            *errOut = QStringLiteral("Failed to load onnxruntime.dll (%1, GetLastError=%2)")
                          .arg(dllPath).arg(GetLastError());
        return nullptr;
    }
    using GetApiBaseFn = const MinimalOrtApiBase *(__stdcall *)();
    auto getBase = reinterpret_cast<GetApiBaseFn>(GetProcAddress(mod, "OrtGetApiBase"));
    if (!getBase) {
        FreeLibrary(mod);
        if (errOut)
            *errOut = QStringLiteral("OrtGetApiBase missing in %1").arg(dllPath);
        return nullptr;
    }
    const MinimalOrtApiBase *base = getBase();
    const MinimalOrtApi *api = nullptr;
    if (base && base->GetApi) {
        for (uint32_t ver : {17u, 14u, 12u, 10u}) {
            api = base->GetApi(ver);
            if (api)
                break;
        }
    }
    if (!api || !api->hasRequiredFunctions()) {
        FreeLibrary(mod);
        if (errOut)
            *errOut = QStringLiteral("Compatible OrtApi function table not supported by %1").arg(dllPath);
        return nullptr;
    }
    if (outMod)
        *outMod = mod;
    return api;
}

bool ensurePinnedOrtDllLocked(OrtLoaderState &state,
                              const QString &dllPath,
                              PinnedOrtDll &outDll,
                              QString *errOut)
{
    const QString key = normalizeCachePath(dllPath);
    if (const auto it = state.dlls.constFind(key); it != state.dlls.constEnd()) {
        outDll = it.value();
        return true;
    }
    HMODULE mod = nullptr;
    const MinimalOrtApi *ort = loadOrtApi(dllPath, &mod, errOut);
    if (!ort)
        return false;
    PinnedOrtDll entry;
    entry.mod = mod;
    entry.ort = ort;
    state.dlls.insert(key, entry);
    outDll = entry;
    return true;
}
#endif

} // namespace

QStringList candidateVendorSubdirs(const QString &vendorImageTranslateDir)
{
    QStringList baseDirs;
    if (!vendorImageTranslateDir.trimmed().isEmpty())
        baseDirs.append(QDir::cleanPath(vendorImageTranslateDir));
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        baseDirs.append(QDir::cleanPath(appDir + QStringLiteral("/image_translate")));
        baseDirs.append(QDir::cleanPath(appDir + QStringLiteral("/vendor/image-translate")));
        baseDirs.append(QDir::cleanPath(appDir));
    }
    const QDir vDir(agt::paths::vendorDir());
    if (vDir.exists())
        baseDirs.append(QDir::cleanPath(vDir.absoluteFilePath(QStringLiteral("image-translate"))));
    return baseDirs;
}

QString normalizeCachePath(const QString &path)
{
    const QFileInfo fi(path);
    const QString canon = fi.canonicalFilePath();
    return canon.isEmpty() ? QDir::cleanPath(fi.absoluteFilePath()) : canon;
}

std::mutex &cacheMutex()
{
    return loaderState().mu;
}

bool ensurePinnedOrtDll(const QString &dllPath, const MinimalOrtApi *&outOrt, QString *errOut)
{
#ifdef Q_OS_WIN
    auto &state = loaderState();
    std::lock_guard<std::mutex> lock(state.mu);
    PinnedOrtDll entry;
    if (!ensurePinnedOrtDllLocked(state, dllPath, entry, errOut))
        return false;
    outOrt = entry.ort;
    return outOrt != nullptr;
#else
    Q_UNUSED(dllPath);
    outOrt = nullptr;
    if (errOut)
        *errOut = QStringLiteral("Dynamic ONNX Runtime loading is only supported on Windows.");
    return false;
#endif
}

bool ensurePinnedOrtRuntimeLocked(const QString &dllPath, PinnedOrtRuntime &outRuntime, QString *errOut)
{
#ifdef Q_OS_WIN
    auto &state = loaderState();
    PinnedOrtDll dll;
    if (!ensurePinnedOrtDllLocked(state, dllPath, dll, errOut))
        return false;
    const MinimalOrtApi *ort = dll.ort;
    const QString dllKey = normalizeCachePath(dllPath);
    QString localErr;

    if (!dll.env) {
        if (!checkOrtStatus(ort, ort->CreateEnv(3 /*ORT_LOGGING_LEVEL_ERROR*/, "anonGameToolsImg", &dll.env),
                            "CreateEnv", localErr)
            || !dll.env) {
            if (errOut)
                *errOut = localErr.isEmpty() ? QStringLiteral("ONNX Runtime CreateEnv returned null OrtEnv") : localErr;
            return false;
        }
        state.dlls[dllKey].env = dll.env;
    }
    if (!dll.memInfo) {
        if (!checkOrtStatus(ort, ort->CreateCpuMemoryInfo(1 /*OrtArenaAllocator*/, 0 /*OrtMemTypeDefault*/, &dll.memInfo),
                            "CreateCpuMemoryInfo", localErr)
            || !dll.memInfo) {
            if (errOut)
                *errOut = localErr.isEmpty() ? QStringLiteral("ONNX Runtime CreateCpuMemoryInfo returned null") : localErr;
            return false;
        }
        state.dlls[dllKey].memInfo = dll.memInfo;
    }

    outRuntime.ort = ort;
    outRuntime.env = dll.env;
    outRuntime.memInfo = dll.memInfo;
    return true;
#else
    Q_UNUSED(dllPath);
    Q_UNUSED(outRuntime);
    if (errOut)
        *errOut = QStringLiteral("Dynamic ONNX Runtime loading is only supported on Windows.");
    return false;
#endif
}

bool checkOrtStatus(const MinimalOrtApi *ort, OrtStatus *st, const char *step, QString &errOut)
{
    if (!st)
        return true;
    errOut = QStringLiteral("ONNX Runtime %1 failed: %2")
                 .arg(QLatin1String(step), QString::fromUtf8(ort->GetErrorMessage(st)));
    ort->ReleaseStatus(st);
    return false;
}

bool createOrtSessionWithIoNames(const PinnedOrtRuntime &rt,
                                 const QString &modelPath,
                                 int numInputs,
                                 int numOutputs,
                                 OrtSession *&outSession,
                                 std::vector<std::string> &outInputNames,
                                 std::vector<std::string> &outOutputNames,
                                 QString &errOut)
{
    outSession = nullptr;
    outInputNames.clear();
    outOutputNames.clear();
    if (!rt.ort || !rt.env || numInputs <= 0 || numOutputs <= 0) {
        errOut = QStringLiteral("Invalid ONNX Runtime state");
        return false;
    }

    const MinimalOrtApi *ort = rt.ort;
    OrtSessionOptions *opts = nullptr;
    OrtSession *session = nullptr;
    OrtAllocator *alloc = nullptr;

    auto cleanup = [&]() {
        if (session)
            ort->ReleaseSession(session);
        if (opts)
            ort->ReleaseSessionOptions(opts);
    };

    if (!checkOrtStatus(ort, ort->CreateSessionOptions(&opts), "CreateSessionOptions", errOut) || !opts) {
        cleanup();
        return false;
    }
    ort->ReleaseStatus(ort->SetSessionGraphOptimizationLevel(opts, 99));
    ort->ReleaseStatus(ort->SetIntraOpNumThreads(opts, 4));
    if (!checkOrtStatus(ort, ort->GetAllocatorWithDefaultOptions(&alloc), "GetAllocatorWithDefaultOptions", errOut)
        || !alloc) {
        cleanup();
        return false;
    }

    const std::wstring modelW = QDir::toNativeSeparators(modelPath).toStdWString();
    if (!checkOrtStatus(ort, ort->CreateSession(rt.env, modelW.c_str(), opts, &session), "CreateSession", errOut)
        || !session) {
        cleanup();
        return false;
    }
    ort->ReleaseSessionOptions(opts);
    opts = nullptr;

    for (int i = 0; i < numInputs; ++i) {
        char *raw = nullptr;
        const bool ok = checkOrtStatus(ort, ort->SessionGetInputName(session, static_cast<size_t>(i), alloc, &raw),
                                       "SessionGetInputName", errOut);
        if (ok && raw && *raw)
            outInputNames.emplace_back(raw);
        if (raw)
            ort->ReleaseStatus(ort->AllocatorFree(alloc, raw));
        if (!ok || outInputNames.size() != static_cast<size_t>(i + 1)) {
            if (errOut.isEmpty())
                errOut = QStringLiteral("ONNX Runtime failed to query input name #%1").arg(i);
            cleanup();
            return false;
        }
    }

    for (int i = 0; i < numOutputs; ++i) {
        char *raw = nullptr;
        const bool ok = checkOrtStatus(ort, ort->SessionGetOutputName(session, static_cast<size_t>(i), alloc, &raw),
                                       "SessionGetOutputName", errOut);
        if (ok && raw && *raw)
            outOutputNames.emplace_back(raw);
        if (raw)
            ort->ReleaseStatus(ort->AllocatorFree(alloc, raw));
        if (!ok || outOutputNames.size() != static_cast<size_t>(i + 1)) {
            if (errOut.isEmpty())
                errOut = QStringLiteral("ONNX Runtime failed to query output name #%1").arg(i);
            cleanup();
            return false;
        }
    }

    outSession = session;
    return true;
}

bool extractTensorFloatDataAndShape(const MinimalOrtApi *ort,
                                    OrtValue *tensor,
                                    const char *stepPrefix,
                                    QVector<int64_t> &dimsOut,
                                    float *&dataOut,
                                    QString &errOut)
{
    dimsOut.clear();
    dataOut = nullptr;
    if (!tensor) {
        errOut = QStringLiteral("ONNX Runtime %1 returned null output tensor").arg(QLatin1String(stepPrefix));
        return false;
    }

    OrtTensorTypeAndShapeInfo *shapeInfo = nullptr;
    if (!checkOrtStatus(ort, ort->GetTensorTypeAndShape(tensor, &shapeInfo), stepPrefix, errOut) || !shapeInfo) {
        if (shapeInfo)
            ort->ReleaseTensorTypeAndShapeInfo(shapeInfo);
        return false;
    }

    int elemType = 0;
    size_t ndims = 0;
    const bool typeOk = checkOrtStatus(ort, ort->GetTensorElementType(shapeInfo, &elemType), stepPrefix, errOut);
    const bool ndimsOk = typeOk && checkOrtStatus(ort, ort->GetDimensionsCount(shapeInfo, &ndims), stepPrefix, errOut);
    bool dimsOk = false;
    if (ndimsOk) {
        if (ndims < 2 || ndims > 8) {
            errOut = QStringLiteral("ONNX Runtime %1 unexpected tensor rank: %2")
                         .arg(QLatin1String(stepPrefix)).arg(ndims);
        } else {
            dimsOut.resize(static_cast<int>(ndims));
            dimsOk = checkOrtStatus(ort, ort->GetDimensions(shapeInfo, dimsOut.data(), ndims), stepPrefix, errOut);
        }
    }
    ort->ReleaseTensorTypeAndShapeInfo(shapeInfo);

    if (!typeOk || !ndimsOk || !dimsOk)
        return false;

    constexpr int kOrtTensorFloat = 1; // ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
    if (elemType != kOrtTensorFloat) {
        errOut = QStringLiteral("ONNX Runtime %1 unexpected element type: %2")
                     .arg(QLatin1String(stepPrefix)).arg(elemType);
        return false;
    }

    if (!checkOrtStatus(ort, ort->GetTensorMutableData(tensor, reinterpret_cast<void **>(&dataOut)), stepPrefix, errOut)
        || !dataOut) {
        if (errOut.isEmpty())
            errOut = QStringLiteral("ONNX Runtime %1 returned null tensor data").arg(QLatin1String(stepPrefix));
        return false;
    }
    return true;
}

} // namespace imgtr::ort_loader
