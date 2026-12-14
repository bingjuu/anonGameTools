// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/native_text_internal.h"
#include "MinHook.h"

#include <unknwn.h>
#include <cstring>
#include <cwchar>

namespace ntext_detail {

namespace {

// IID_IDWriteFactory = {b859ee5a-d838-4b5b-a2e8-1adc7d93db48}
const GUID kIID_IDWriteFactory = {
    0xb859ee5a, 0xd838, 0x4b5b,
    {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}
};

constexpr size_t kDWriteVtableCreateTextLayout              = 18;
constexpr size_t kDWriteVtableCreateGdiCompatibleTextLayout = 19;

// GDI font function types
using CreateFontIndirectAFn = HFONT(WINAPI *)(const LOGFONTA *);
using CreateFontIndirectWFn = HFONT(WINAPI *)(const LOGFONTW *);
using CreateFontAFn = HFONT(WINAPI *)(int, int, int, int, int, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPCSTR);
using CreateFontWFn = HFONT(WINAPI *)(int, int, int, int, int, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPCWSTR);

// GDI text function types
using TextOutWFn    = BOOL(WINAPI *)(HDC, int, int, LPCWSTR, int);
using TextOutAFn    = BOOL(WINAPI *)(HDC, int, int, LPCSTR, int);
using ExtTextOutWFn = BOOL(WINAPI *)(HDC, int, int, UINT, const RECT *, LPCWSTR, UINT, const INT *);
using ExtTextOutAFn = BOOL(WINAPI *)(HDC, int, int, UINT, const RECT *, LPCSTR, UINT, const INT *);
using DrawTextWFn   = int(WINAPI *)(HDC, LPCWSTR, int, LPRECT, UINT);
using DrawTextAFn   = int(WINAPI *)(HDC, LPCSTR, int, LPRECT, UINT);
using DrawTextExWFn = int(WINAPI *)(HDC, LPWSTR, int, LPRECT, UINT, LPDRAWTEXTPARAMS);
using DrawTextExAFn = int(WINAPI *)(HDC, LPSTR, int, LPRECT, UINT, LPDRAWTEXTPARAMS);

// DirectWrite function types (runtime resolved, zero dwrite.lib link dependency)
using DWriteCreateFactoryFn = HRESULT(WINAPI *)(int, REFIID, IUnknown **);
using CreateTextLayoutFn = HRESULT(STDMETHODCALLTYPE *)(
    void *self, const WCHAR *string, UINT32 stringLength,
    void *textFormat, float maxWidth, float maxHeight, void **textLayout);
using CreateGdiCompatibleTextLayoutFn = HRESULT(STDMETHODCALLTYPE *)(
    void *self, const WCHAR *string, UINT32 stringLength,
    void *textFormat, float layoutWidth, float layoutHeight,
    float pixelsPerDip, const void *transform, BOOL useGdiNatural, void **textLayout);

CreateFontIndirectAFn g_origCreateFontIndirectA = nullptr;
CreateFontIndirectWFn g_origCreateFontIndirectW = nullptr;
CreateFontAFn         g_origCreateFontA         = nullptr;
CreateFontWFn         g_origCreateFontW         = nullptr;

TextOutWFn    g_origTextOutW    = nullptr;
TextOutAFn    g_origTextOutA    = nullptr;
ExtTextOutWFn g_origExtTextOutW = nullptr;
ExtTextOutAFn g_origExtTextOutA = nullptr;
DrawTextWFn   g_origDrawTextW   = nullptr;
DrawTextAFn   g_origDrawTextA   = nullptr;
DrawTextExWFn g_origDrawTextExW = nullptr;
DrawTextExAFn g_origDrawTextExA = nullptr;

DWriteCreateFactoryFn           g_origDWriteCreateFactory           = nullptr;
CreateTextLayoutFn              g_origCreateTextLayout              = nullptr;
CreateGdiCompatibleTextLayoutFn g_origCreateGdiCompatibleTextLayout = nullptr;
void                           *g_hookedCreateTextLayoutAddr        = nullptr;
void                           *g_hookedCreateGdiLayoutAddr         = nullptr;

thread_local int tl_hookDepth = 0;

struct ReentrancyGuard {
    bool entered = false;
    ReentrancyGuard()
    {
        if (tl_hookDepth == 0) {
            ++tl_hookDepth;
            entered = true;
        }
    }
    ~ReentrancyGuard()
    {
        if (entered) {
            --tl_hookDepth;
        }
    }
};

size_t safeBoundedStrLenW(const wchar_t *s, int cch)
{
    if (!s) return 0;
    if (cch == -1) return wcsnlen(s, kMaxTextChars + 1);
    if (cch < 0) return 0;
    return static_cast<size_t>(cch);
}

size_t safeBoundedStrLenA(const char *s, int cch)
{
    if (!s) return 0;
    if (cch == -1) return strnlen(s, kMaxTextChars + 1);
    if (cch < 0) return 0;
    return static_cast<size_t>(cch);
}

// ==========================================
// GDI Font / Charset Hooks
// ==========================================

HFONT WINAPI hookedCreateFontIndirectA(const LOGFONTA *lplf)
{
    HookCallGuard callGuard;
    if (lplf && lplf->lfCharSet == SHIFTJIS_CHARSET && isCharsetPatchActive()) {
        LOGFONTA patched = *lplf;
        patched.lfCharSet = GB2312_CHARSET;
        return g_origCreateFontIndirectA(&patched);
    }
    return g_origCreateFontIndirectA(lplf);
}

HFONT WINAPI hookedCreateFontIndirectW(const LOGFONTW *lplf)
{
    HookCallGuard callGuard;
    if (lplf && lplf->lfCharSet == SHIFTJIS_CHARSET && isCharsetPatchActive()) {
        LOGFONTW patched = *lplf;
        patched.lfCharSet = DEFAULT_CHARSET;
        return g_origCreateFontIndirectW(&patched);
    }
    return g_origCreateFontIndirectW(lplf);
}

HFONT WINAPI hookedCreateFontA(int cHeight, int cWidth, int cEscapement, int cOrientation,
                               int cWeight, DWORD bItalic, DWORD bUnderline, DWORD bStrikeOut,
                               DWORD iCharSet, DWORD iOutPrecision, DWORD iClipPrecision,
                               DWORD iQuality, DWORD iPitchAndFamily, LPCSTR pszFaceName)
{
    HookCallGuard callGuard;
    if (iCharSet == SHIFTJIS_CHARSET && isCharsetPatchActive()) {
        iCharSet = GB2312_CHARSET;
    }
    return g_origCreateFontA(cHeight, cWidth, cEscapement, cOrientation,
                             cWeight, bItalic, bUnderline, bStrikeOut,
                             iCharSet, iOutPrecision, iClipPrecision,
                             iQuality, iPitchAndFamily, pszFaceName);
}

HFONT WINAPI hookedCreateFontW(int cHeight, int cWidth, int cEscapement, int cOrientation,
                               int cWeight, DWORD bItalic, DWORD bUnderline, DWORD bStrikeOut,
                               DWORD iCharSet, DWORD iOutPrecision, DWORD iClipPrecision,
                               DWORD iQuality, DWORD iPitchAndFamily, LPCWSTR pszFaceName)
{
    HookCallGuard callGuard;
    if (iCharSet == SHIFTJIS_CHARSET && isCharsetPatchActive()) {
        iCharSet = DEFAULT_CHARSET;
    }
    return g_origCreateFontW(cHeight, cWidth, cEscapement, cOrientation,
                             cWeight, bItalic, bUnderline, bStrikeOut,
                             iCharSet, iOutPrecision, iClipPrecision,
                             iQuality, iPitchAndFamily, pszFaceName);
}

// ==========================================
// GDI Text In-Place Substitution Hooks
// ==========================================

BOOL WINAPI hookedTextOutW(HDC hdc, int x, int y, LPCWSTR lpString, int c)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && lpString && c > 0 && static_cast<size_t>(c) <= kMaxTextChars) {
        std::wstring translated;
        if (translateWideInPlace(lpString, static_cast<size_t>(c), translated)) {
            return g_origTextOutW(hdc, x, y, translated.c_str(), static_cast<int>(translated.size()));
        }
    }
    return g_origTextOutW(hdc, x, y, lpString, c);
}

BOOL WINAPI hookedTextOutA(HDC hdc, int x, int y, LPCSTR lpString, int c)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && lpString && c > 0 && static_cast<size_t>(c) <= kMaxTextChars && g_origTextOutW) {
        const std::wstring wide = decodeAnsiToWide(lpString, c);
        std::wstring translated;
        if (translateWideInPlace(wide.c_str(), wide.size(), translated)) {
            return g_origTextOutW(hdc, x, y, translated.c_str(), static_cast<int>(translated.size()));
        }
    }
    return g_origTextOutA(hdc, x, y, lpString, c);
}

BOOL WINAPI hookedExtTextOutW(HDC hdc, int x, int y, UINT options, const RECT *lprect,
                              LPCWSTR lpString, UINT c, const INT *lpDx)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && (options & ETO_GLYPH_INDEX) == 0 && lpString && c > 0 && c <= kMaxTextChars) {
        std::wstring translated;
        if (translateWideInPlace(lpString, static_cast<size_t>(c), translated)) {
            // Drop caller's original per-glyph lpDx spacing array AND clear ETO_PDY (Windows
            // ExtTextOutW fails returning 0 if ETO_PDY is set with lpDx == nullptr).
            const UINT safeOptions = options & ~ETO_PDY;
            return g_origExtTextOutW(hdc, x, y, safeOptions, lprect,
                                     translated.c_str(), static_cast<UINT>(translated.size()), nullptr);
        }
    }
    return g_origExtTextOutW(hdc, x, y, options, lprect, lpString, c, lpDx);
}

BOOL WINAPI hookedExtTextOutA(HDC hdc, int x, int y, UINT options, const RECT *lprect,
                              LPCSTR lpString, UINT c, const INT *lpDx)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && (options & ETO_GLYPH_INDEX) == 0 && lpString && c > 0 && c <= kMaxTextChars && g_origExtTextOutW) {
        const std::wstring wide = decodeAnsiToWide(lpString, static_cast<int>(c));
        std::wstring translated;
        if (translateWideInPlace(wide.c_str(), wide.size(), translated)) {
            const UINT safeOptions = options & ~ETO_PDY;
            return g_origExtTextOutW(hdc, x, y, safeOptions, lprect,
                                     translated.c_str(), static_cast<UINT>(translated.size()), nullptr);
        }
    }
    return g_origExtTextOutA(hdc, x, y, options, lprect, lpString, c, lpDx);
}

int WINAPI hookedDrawTextW(HDC hdc, LPCWSTR lpchText, int cchText, LPRECT lprc, UINT format)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && (format & DT_MODIFYSTRING) == 0 && lpchText) {
        const size_t len = safeBoundedStrLenW(lpchText, cchText);
        std::wstring translated;
        if (len > 0 && len <= kMaxTextChars && translateWideInPlace(lpchText, len, translated)) {
            return g_origDrawTextW(hdc, translated.c_str(), static_cast<int>(translated.size()), lprc, format);
        }
    }
    return g_origDrawTextW(hdc, lpchText, cchText, lprc, format);
}

int WINAPI hookedDrawTextA(HDC hdc, LPCSTR lpchText, int cchText, LPRECT lprc, UINT format)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && (format & DT_MODIFYSTRING) == 0 && lpchText && g_origDrawTextW) {
        const size_t len = safeBoundedStrLenA(lpchText, cchText);
        if (len > 0 && len <= kMaxTextChars) {
            const std::wstring wide = decodeAnsiToWide(lpchText, static_cast<int>(len));
            std::wstring translated;
            if (translateWideInPlace(wide.c_str(), wide.size(), translated)) {
                return g_origDrawTextW(hdc, translated.c_str(), static_cast<int>(translated.size()), lprc, format);
            }
        }
    }
    return g_origDrawTextA(hdc, lpchText, cchText, lprc, format);
}

int WINAPI hookedDrawTextExW(HDC hdc, LPWSTR lpchText, int cchText, LPRECT lprc,
                             UINT format, LPDRAWTEXTPARAMS lpdtp)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && (format & DT_MODIFYSTRING) == 0 && lpchText) {
        const size_t len = safeBoundedStrLenW(lpchText, cchText);
        std::wstring translated;
        if (len > 0 && len <= kMaxTextChars && translateWideInPlace(lpchText, len, translated)) {
            return g_origDrawTextExW(hdc, &translated[0], static_cast<int>(translated.size()), lprc, format, lpdtp);
        }
    }
    return g_origDrawTextExW(hdc, lpchText, cchText, lprc, format, lpdtp);
}

int WINAPI hookedDrawTextExA(HDC hdc, LPSTR lpchText, int cchText, LPRECT lprc,
                             UINT format, LPDRAWTEXTPARAMS lpdtp)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && (format & DT_MODIFYSTRING) == 0 && lpchText && g_origDrawTextExW) {
        const size_t len = safeBoundedStrLenA(lpchText, cchText);
        if (len > 0 && len <= kMaxTextChars) {
            const std::wstring wide = decodeAnsiToWide(lpchText, static_cast<int>(len));
            std::wstring translated;
            if (translateWideInPlace(wide.c_str(), wide.size(), translated)) {
                return g_origDrawTextExW(hdc, &translated[0], static_cast<int>(translated.size()), lprc, format, lpdtp);
            }
        }
    }
    return g_origDrawTextExA(hdc, lpchText, cchText, lprc, format, lpdtp);
}

// ==========================================
// DirectWrite In-Place Substitution Hooks (runtime optional)
// ==========================================

HRESULT STDMETHODCALLTYPE hookedCreateTextLayout(
    void *self, const WCHAR *string, UINT32 stringLength,
    void *textFormat, float maxWidth, float maxHeight, void **textLayout)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && string && stringLength > 0 && stringLength <= kMaxTextChars) {
        std::wstring translated;
        if (translateWideInPlace(string, static_cast<size_t>(stringLength), translated)) {
            return g_origCreateTextLayout(self, translated.c_str(),
                                          static_cast<UINT32>(translated.size()),
                                          textFormat, maxWidth, maxHeight, textLayout);
        }
    }
    return g_origCreateTextLayout(self, string, stringLength, textFormat, maxWidth, maxHeight, textLayout);
}

HRESULT STDMETHODCALLTYPE hookedCreateGdiCompatibleTextLayout(
    void *self, const WCHAR *string, UINT32 stringLength,
    void *textFormat, float layoutWidth, float layoutHeight,
    float pixelsPerDip, const void *transform, BOOL useGdiNatural, void **textLayout)
{
    HookCallGuard callGuard;
    ReentrancyGuard reenter;
    if (reenter.entered && string && stringLength > 0 && stringLength <= kMaxTextChars) {
        std::wstring translated;
        if (translateWideInPlace(string, static_cast<size_t>(stringLength), translated)) {
            return g_origCreateGdiCompatibleTextLayout(self, translated.c_str(),
                                                       static_cast<UINT32>(translated.size()),
                                                       textFormat, layoutWidth, layoutHeight,
                                                       pixelsPerDip, transform, useGdiNatural, textLayout);
        }
    }
    return g_origCreateGdiCompatibleTextLayout(self, string, stringLength, textFormat,
                                               layoutWidth, layoutHeight, pixelsPerDip,
                                               transform, useGdiNatural, textLayout);
}

void installDWriteVtableHooks(IUnknown *factoryUnk, bool enableNow)
{
    if (!factoryUnk || !g_dwriteHookLockInit) return;
    if (g_unloading.load(std::memory_order_acquire) != 0) return;

    IUnknown *baseFactory = nullptr;
    if (FAILED(factoryUnk->QueryInterface(kIID_IDWriteFactory, reinterpret_cast<void **>(&baseFactory))) || !baseFactory) {
        return;
    }

    auto **vtable = *reinterpret_cast<void ***>(baseFactory);
    void *fnCreateLayout = vtable ? vtable[kDWriteVtableCreateTextLayout] : nullptr;
    void *fnCreateGdiLayout = vtable ? vtable[kDWriteVtableCreateGdiCompatibleTextLayout] : nullptr;
    baseFactory->Release();

    EnterCriticalSection(&g_dwriteHookLock);
    if (g_unloading.load(std::memory_order_acquire) == 0) {
        if (fnCreateLayout && g_hookedCreateTextLayoutAddr == nullptr) {
            if (MH_CreateHook(fnCreateLayout,
                              reinterpret_cast<LPVOID>(&hookedCreateTextLayout),
                              reinterpret_cast<LPVOID *>(&g_origCreateTextLayout)) == MH_OK) {
                g_hookedCreateTextLayoutAddr = fnCreateLayout;
                if (enableNow) {
                    MH_EnableHook(fnCreateLayout);
                }
            }
        }
        if (fnCreateGdiLayout && g_hookedCreateGdiLayoutAddr == nullptr) {
            if (MH_CreateHook(fnCreateGdiLayout,
                              reinterpret_cast<LPVOID>(&hookedCreateGdiCompatibleTextLayout),
                              reinterpret_cast<LPVOID *>(&g_origCreateGdiCompatibleTextLayout)) == MH_OK) {
                g_hookedCreateGdiLayoutAddr = fnCreateGdiLayout;
                if (enableNow) {
                    MH_EnableHook(fnCreateGdiLayout);
                }
            }
        }
    }
    LeaveCriticalSection(&g_dwriteHookLock);
}

HRESULT WINAPI hookedDWriteCreateFactory(int factoryType, REFIID iid, IUnknown **factory)
{
    HookCallGuard callGuard;
    const HRESULT hr = g_origDWriteCreateFactory(factoryType, iid, factory);
    if (SUCCEEDED(hr) && factory && *factory) {
        installDWriteVtableHooks(*factory, /*enableNow=*/true);
    }
    return hr;
}

bool installHookForExport(HMODULE mod, const char *procName, LPVOID detour, LPVOID *origOut)
{
    if (!mod) return false;
    FARPROC target = GetProcAddress(mod, procName);
    if (!target) return false;
    return MH_CreateHook(reinterpret_cast<LPVOID>(target), detour, origOut) == MH_OK;
}

} // namespace

bool installAllNativeTextHooks(bool &anyTextHookOut)
{
    HMODULE hGdi32 = GetModuleHandleW(L"gdi32.dll");
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");

    // Font charset hooks
    installHookForExport(hGdi32, "CreateFontIndirectA", reinterpret_cast<LPVOID>(&hookedCreateFontIndirectA), reinterpret_cast<LPVOID *>(&g_origCreateFontIndirectA));
    installHookForExport(hGdi32, "CreateFontIndirectW", reinterpret_cast<LPVOID>(&hookedCreateFontIndirectW), reinterpret_cast<LPVOID *>(&g_origCreateFontIndirectW));
    installHookForExport(hGdi32, "CreateFontA", reinterpret_cast<LPVOID>(&hookedCreateFontA), reinterpret_cast<LPVOID *>(&g_origCreateFontA));
    installHookForExport(hGdi32, "CreateFontW", reinterpret_cast<LPVOID>(&hookedCreateFontW), reinterpret_cast<LPVOID *>(&g_origCreateFontW));

    // Whole-sentence GDI text hooks
    const bool toW = installHookForExport(hGdi32, "TextOutW", reinterpret_cast<LPVOID>(&hookedTextOutW), reinterpret_cast<LPVOID *>(&g_origTextOutW));
    const bool toA = installHookForExport(hGdi32, "TextOutA", reinterpret_cast<LPVOID>(&hookedTextOutA), reinterpret_cast<LPVOID *>(&g_origTextOutA));
    const bool etoW = installHookForExport(hGdi32, "ExtTextOutW", reinterpret_cast<LPVOID>(&hookedExtTextOutW), reinterpret_cast<LPVOID *>(&g_origExtTextOutW));
    const bool etoA = installHookForExport(hGdi32, "ExtTextOutA", reinterpret_cast<LPVOID>(&hookedExtTextOutA), reinterpret_cast<LPVOID *>(&g_origExtTextOutA));
    const bool dtW = installHookForExport(hUser32, "DrawTextW", reinterpret_cast<LPVOID>(&hookedDrawTextW), reinterpret_cast<LPVOID *>(&g_origDrawTextW));
    const bool dtA = installHookForExport(hUser32, "DrawTextA", reinterpret_cast<LPVOID>(&hookedDrawTextA), reinterpret_cast<LPVOID *>(&g_origDrawTextA));
    installHookForExport(hUser32, "DrawTextExW", reinterpret_cast<LPVOID>(&hookedDrawTextExW), reinterpret_cast<LPVOID *>(&g_origDrawTextExW));
    installHookForExport(hUser32, "DrawTextExA", reinterpret_cast<LPVOID>(&hookedDrawTextExA), reinterpret_cast<LPVOID *>(&g_origDrawTextExA));

    // Optional DirectWrite hooks ONLY when dwrite.dll is already loaded in target process!
    HMODULE hDWrite = GetModuleHandleW(L"dwrite.dll");
    if (hDWrite) {
        auto rawCreateFactory = reinterpret_cast<DWriteCreateFactoryFn>(GetProcAddress(hDWrite, "DWriteCreateFactory"));
        if (rawCreateFactory) {
            // Probe concrete IDWriteFactory vtable immediately so factories created BEFORE attach are also hooked.
            IUnknown *probeFactory = nullptr;
            if (SUCCEEDED(rawCreateFactory(0 /*DWRITE_FACTORY_TYPE_SHARED*/, kIID_IDWriteFactory, &probeFactory)) && probeFactory) {
                installDWriteVtableHooks(probeFactory, /*enableNow=*/false);
                probeFactory->Release();
            }
            installHookForExport(hDWrite, "DWriteCreateFactory",
                                 reinterpret_cast<LPVOID>(&hookedDWriteCreateFactory),
                                 reinterpret_cast<LPVOID *>(&g_origDWriteCreateFactory));
        }
    }

    anyTextHookOut = toW || toA || etoW || etoA || dtW || dtA || (g_hookedCreateTextLayoutAddr != nullptr);
    return anyTextHookOut && (MH_EnableHook(MH_ALL_HOOKS) == MH_OK);
}

} // namespace ntext_detail
