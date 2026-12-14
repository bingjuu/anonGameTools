#include "agent/GameWindowCapture.h"
#include <QBuffer>
#include <QImage>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

namespace {

struct ScopedReleaseDC {
    HWND hwnd = nullptr;
    HDC dc = nullptr;
    ~ScopedReleaseDC() { if (dc) ReleaseDC(hwnd, dc); }
};

struct ScopedDeleteDC {
    HDC dc = nullptr;
    ~ScopedDeleteDC() { if (dc) DeleteDC(dc); }
};

struct ScopedDeleteObject {
    HGDIOBJ obj = nullptr;
    ~ScopedDeleteObject() { if (obj) DeleteObject(obj); }
};

struct ScopedSelectObject {
    HDC dc = nullptr;
    HGDIOBJ prev = nullptr;
    ScopedSelectObject(HDC targetDc, HGDIOBJ obj)
        : dc(targetDc), prev(targetDc && obj ? SelectObject(targetDc, obj) : nullptr) {}
    ~ScopedSelectObject() { if (dc && prev && prev != HGDI_ERROR) SelectObject(dc, prev); }
};

struct WindowSearchState {
    DWORD targetPid = 0;
    HWND bestVisible = nullptr;
    bool bestVisibleUnowned = false;
    qint64 bestVisibleArea = -1;
    HWND bestMinimized = nullptr;
    bool bestMinimizedUnowned = false;
};

BOOL CALLBACK enumWindowsProc(HWND hwnd, LPARAM lParam)
{
    auto *state = reinterpret_cast<WindowSearchState *>(lParam);
    DWORD wpid = 0;
    GetWindowThreadProcessId(hwnd, &wpid);
    if (wpid != state->targetPid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if ((GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0) return TRUE;

    const bool unowned = (GetWindow(hwnd, GW_OWNER) == nullptr);
    if (IsIconic(hwnd)) {
        if (!state->bestMinimized || (unowned && !state->bestMinimizedUnowned)) {
            state->bestMinimized = hwnd;
            state->bestMinimizedUnowned = unowned;
        }
        return TRUE;
    }

    RECT rc = {};
    if (!GetClientRect(hwnd, &rc)) return TRUE;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return TRUE;

    const qint64 area = qint64(w) * qint64(h);
    const bool better = !state->bestVisible
        || (unowned && !state->bestVisibleUnowned)
        || (unowned == state->bestVisibleUnowned && area > state->bestVisibleArea);
    if (better) {
        state->bestVisible = hwnd;
        state->bestVisibleUnowned = unowned;
        state->bestVisibleArea = area;
    }
    return TRUE;
}

QString readWindowTitle(HWND hwnd)
{
    wchar_t buf[512] = {};
    const int len = GetWindowTextW(hwnd, buf, int(std::size(buf)));
    return len > 0 ? QString::fromWCharArray(buf, len) : QString();
}

bool hasNonBlackPixels(const void *bits, int width, int height)
{
    if (!bits || width <= 0 || height <= 0) return false;
    const auto *pixels = static_cast<const quint32 *>(bits);
    const qint64 count = qint64(width) * qint64(height);
    for (qint64 i = 0; i < count; i += 5) {
        if ((pixels[i] & 0x00FFFFFFu) != 0u) return true;
    }
    return false;
}

} // namespace

CapturedFrame captureGameWindowByPid(qint64 pid, int maxWidth, int jpegQuality)
{
    CapturedFrame frame;
    if (pid <= 0) {
        frame.error = QStringLiteral("invalid-pid");
        frame.hint = QStringLiteral("No running game process PID is available.");
        return frame;
    }

    WindowSearchState search;
    search.targetPid = DWORD(pid);
    EnumWindows(&enumWindowsProc, reinterpret_cast<LPARAM>(&search));

    if (!search.bestVisible && search.bestMinimized) {
        frame.error = QStringLiteral("window-minimized");
        frame.windowTitle = readWindowTitle(search.bestMinimized);
        frame.hint = QStringLiteral("The game window is currently minimized and cannot be captured. Ask the user to restore the game window and try again.");
        return frame;
    }
    if (!search.bestVisible) {
        frame.error = QStringLiteral("window-not-found");
        frame.hint = QStringLiteral("No visible window was found for the game process. Make sure the game window is open.");
        return frame;
    }

    const HWND hwnd = search.bestVisible;
    frame.windowTitle = readWindowTitle(hwnd);
    if (IsIconic(hwnd)) {
        frame.error = QStringLiteral("window-minimized");
        frame.hint = QStringLiteral("The game window is currently minimized and cannot be captured. Ask the user to restore the game window and try again.");
        return frame;
    }

    RECT rc = {};
    if (!GetClientRect(hwnd, &rc) || rc.right - rc.left <= 0 || rc.bottom - rc.top <= 0) {
        frame.error = QStringLiteral("empty-client-rect");
        frame.hint = QStringLiteral("The game window client area has zero size.");
        return frame;
    }

    const int origWidth = rc.right - rc.left;
    const int origHeight = rc.bottom - rc.top;

    ScopedReleaseDC screenDc{nullptr, GetDC(nullptr)};
    if (!screenDc.dc) {
        frame.error = QStringLiteral("dc-unavailable");
        frame.hint = QStringLiteral("Failed to acquire a Win32 screen device context.");
        return frame;
    }
    ScopedDeleteDC memDc{CreateCompatibleDC(screenDc.dc)};
    if (!memDc.dc) {
        frame.error = QStringLiteral("dc-unavailable");
        frame.hint = QStringLiteral("Failed to create a compatible memory device context.");
        return frame;
    }

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = origWidth;
    bmi.bmiHeader.biHeight = -origHeight; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = nullptr;
    ScopedDeleteObject dib{CreateDIBSection(screenDc.dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0)};
    if (!dib.obj || !bits) {
        frame.error = QStringLiteral("dib-alloc-failed");
        frame.hint = QStringLiteral("Failed to allocate a DIB section for capturing the game window.");
        return frame;
    }
    ScopedSelectObject selected(memDc.dc, dib.obj);
    if (!selected.prev || selected.prev == HGDI_ERROR) {
        frame.error = QStringLiteral("dib-select-failed");
        frame.hint = QStringLiteral("Failed to select the DIB bitmap into the memory device context.");
        return frame;
    }
    const size_t bufBytes = size_t(origWidth) * size_t(origHeight) * 4;
    bool captured = false;
    bool anySucceeded = false;
    bool dirtyBits = false;
    QString method;

    // Probe responsiveness before PrintWindow so a stalled DirectX/Unity window never deadlocks us.
    DWORD_PTR msgResult = 0;
    const bool windowResponsive = SendMessageTimeoutW(
        hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &msgResult) != 0;

    if (windowResponsive) {
        if (PrintWindow(hwnd, memDc.dc, PW_CLIENTONLY | PW_RENDERFULLCONTENT)) {
            GdiFlush();
            dirtyBits = true;
            anySucceeded = true;
            method = QStringLiteral("PrintWindow(PW_RENDERFULLCONTENT)");
            if (hasNonBlackPixels(bits, origWidth, origHeight)) captured = true;
        }
        if (!captured) {
            if (dirtyBits) { std::memset(bits, 0, bufBytes); dirtyBits = false; }
            if (PrintWindow(hwnd, memDc.dc, PW_CLIENTONLY)) {
                GdiFlush();
                dirtyBits = true;
                if (!anySucceeded) method = QStringLiteral("PrintWindow");
                anySucceeded = true;
                if (hasNonBlackPixels(bits, origWidth, origHeight)) {
                    captured = true;
                    method = QStringLiteral("PrintWindow");
                }
            }
        }
        if (!captured) {
            ScopedReleaseDC winDc{hwnd, GetDC(hwnd)};
            if (winDc.dc) {
                if (dirtyBits) { std::memset(bits, 0, bufBytes); dirtyBits = false; }
                if (BitBlt(memDc.dc, 0, 0, origWidth, origHeight, winDc.dc, 0, 0, SRCCOPY)) {
                    GdiFlush();
                    dirtyBits = true;
                    if (!anySucceeded) method = QStringLiteral("BitBlt(window)");
                    anySucceeded = true;
                    if (hasNonBlackPixels(bits, origWidth, origHeight)) {
                        captured = true;
                        method = QStringLiteral("BitBlt(window)");
                    }
                }
            }
        }
    }
    if (!captured) {
        POINT pt{0, 0};
        if (ClientToScreen(hwnd, &pt)) {
            const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            if (pt.x < vx + vw && pt.x + origWidth > vx && pt.y < vy + vh && pt.y + origHeight > vy) {
                if (dirtyBits) { std::memset(bits, 0, bufBytes); dirtyBits = false; }
                if (BitBlt(memDc.dc, 0, 0, origWidth, origHeight, screenDc.dc, pt.x, pt.y, SRCCOPY)) {
                    GdiFlush();
                    if (!anySucceeded) method = QStringLiteral("BitBlt(screen)");
                    anySucceeded = true;
                    if (hasNonBlackPixels(bits, origWidth, origHeight)) {
                        captured = true;
                        method = QStringLiteral("BitBlt(screen)");
                    }
                }
            }
        }
    }

    if (!captured && !anySucceeded) {
        frame.error = QStringLiteral("capture-failed");
        frame.hint = QStringLiteral("Failed to capture pixels from the game window. If the game is in exclusive fullscreen, switch it to windowed or borderless mode.");
        return frame;
    }

    GdiFlush();
    // Deep-copy out of the GDI DIB buffer before GDI handles are released
    QImage image = QImage(static_cast<const uchar *>(bits), origWidth, origHeight, origWidth * 4, QImage::Format_RGB32).copy();
    if (maxWidth > 0 && image.width() > maxWidth)
        image = image.scaledToWidth(maxWidth, Qt::SmoothTransformation);

    QBuffer buffer(&frame.jpegBytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "JPEG", qBound(1, jpegQuality, 100)) || frame.jpegBytes.isEmpty()) {
        frame.error = QStringLiteral("jpeg-encode-failed");
        frame.hint = QStringLiteral("Failed to encode captured screenshot as JPEG.");
        return frame;
    }

    frame.ok = true;
    frame.width = image.width();
    frame.height = image.height();
    frame.origWidth = origWidth;
    frame.origHeight = origHeight;
    frame.method = method;
    return frame;
}

#else

CapturedFrame captureGameWindowByPid(qint64, int, int)
{
    CapturedFrame frame;
    frame.error = QStringLiteral("platform-unsupported");
    frame.hint = QStringLiteral("Window capture is only supported on Windows.");
    return frame;
}

#endif
