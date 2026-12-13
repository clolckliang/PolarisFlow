#pragma once
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cwchar>

namespace pfvr {
inline void osdTrace(const wchar_t *format, ...) {
    wchar_t path[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, path))
        return;
    wcscat_s(path, L"PolarisFlowFRC-osd.log");
    FILE *file = nullptr;
    if (_wfopen_s(&file, path, L"a, ccs=UTF-8") != 0 || !file)
        return;
    va_list args;
    va_start(args, format);
    vfwprintf(file, format, args);
    va_end(args);
    fwprintf(file, L"\n");
    fclose(file);
}

// Small layered overlay used by the preview first and by the renderer later.
// It never takes focus (WS_EX_NOACTIVATE), is click-through (WS_EX_TRANSPARENT
// plus HTTRANSPARENT) and stays above the owner without owning it.
class OsdOverlay {
  public:
    OsdOverlay() = default;
    ~OsdOverlay() { destroy(); }

    bool create(HINSTANCE instance) {
        static bool registered = false;
        constexpr wchar_t className[] = L"PolarisFlowOsdOverlay";
        if (!registered) {
            WNDCLASSEXW cls{};
            cls.cbSize = sizeof(cls);
            cls.lpfnWndProc = windowProc;
            cls.hInstance = instance;
            cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            cls.lpszClassName = className;
            if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
                osdTrace(L"osd: RegisterClass failed err=%lu", GetLastError());
                return false;
            }
            registered = true;
        }
        hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
                                    WS_EX_TOOLWINDOW,
                                className, L"PolarisFlow OSD", WS_POPUP, 0, 0, 10, 10,
                                nullptr, nullptr, instance, this);
        if (!hwnd_) {
            osdTrace(L"osd: CreateWindowEx failed err=%lu", GetLastError());
            return false;
        }
        osdTrace(L"osd: overlay window created hwnd=%p", hwnd_);
        SetLayeredWindowAttributes(hwnd_, 0, 224, LWA_ALPHA);
        return true;
    }

    void destroy() {
        if (hwnd_) {
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

    void setLines(const wchar_t lines[4][176]) {
        for (int i = 0; i < 4; ++i)
            wcscpy_s(lines_[i], lines[i]);
        relayout();
    }

    void show() {
        if (hwnd_)
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    }
    void hide() {
        if (hwnd_)
            ShowWindow(hwnd_, SW_HIDE);
    }
    bool visible() const { return hwnd_ && IsWindowVisible(hwnd_); }
    HWND hwnd() const { return hwnd_; }

    // Place the overlay at the owner's top-left client corner.
    void follow(HWND owner, int margin = 12) {
        owner_ = owner;
        if (hwnd_ && owner_)
            SetWindowLongPtrW(hwnd_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner_));
        margin_ = margin;
        offset_ = {margin, margin};
        reposition();
    }

    // Position at a client offset inside the owner (for example the video
    // rectangle reported by the renderer).
    void followClient(HWND owner, POINT offset) {
        owner_ = owner;
        if (hwnd_ && owner_)
            SetWindowLongPtrW(hwnd_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner_));
        offset_ = offset;
        margin_ = 0;
        reposition();
    }

    void showAt(POINT screenOrigin) {
        if (!hwnd_)
            return;
        SetWindowPos(hwnd_, HWND_TOPMOST, screenOrigin.x, screenOrigin.y, width_, height_,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    void reposition() {
        if (!hwnd_ || !owner_)
            return;
        POINT origin{offset_.x, offset_.y};
        ClientToScreen(owner_, &origin);
        SetWindowPos(hwnd_, HWND_TOPMOST, origin.x, origin.y, width_, height_,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        RECT actual{};
        if (GetWindowRect(hwnd_, &actual)) {
            if (actual.left != placed_.x || actual.top != placed_.y) {
                osdTrace(L"osd: place req=%d,%d actual=%d,%d size=%dx%d", origin.x, origin.y,
                         actual.left, actual.top, width_, height_);
                placed_ = {actual.left, actual.top};
            }
        }
    }

  private:
    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_NCHITTEST:
            // Let clicks reach the video/renderer underneath.
            return HTTRANSPARENT;
        case WM_CLOSE:
            // The overlay must not be closed by the player's window management;
            // OsdThread stops it explicitly with WM_STOP.
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            RECT client{};
            GetClientRect(hwnd, &client);
            HBRUSH background = CreateSolidBrush(RGB(0, 0, 0));
            FillRect(dc, &client, background);
            DeleteObject(background);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(232, 232, 232));
            HFONT font = CreateFontW(15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
            HGDIOBJ previous = SelectObject(dc, font);
            OsdOverlay *self = reinterpret_cast<OsdOverlay *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (self) {
                for (int i = 0; i < 4; ++i) {
                    RECT row{8, 4 + i * 18, client.right - 8, 4 + (i + 1) * 18};
                    DrawTextW(dc, self->lines_[i], -1, &row, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
                }
            }
            SelectObject(dc, previous);
            DeleteObject(font);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_CREATE: {
            auto *create = reinterpret_cast<CREATESTRUCTW *>(lparam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
    }

    void relayout() {
        if (!hwnd_)
            return;
        HDC dc = GetDC(hwnd_);
        int width = 0;
        if (dc) {
            HFONT font = CreateFontW(15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                     FIXED_PITCH | FF_MODERN, L"Consolas");
            HGDIOBJ previous = SelectObject(dc, font);
            for (int i = 0; i < 4; ++i) {
                SIZE extent{};
                GetTextExtentPoint32W(dc, lines_[i], static_cast<int>(wcslen(lines_[i])), &extent);
                if (extent.cx > width)
                    width = extent.cx;
            }
            SelectObject(dc, previous);
            DeleteObject(font);
            ReleaseDC(hwnd_, dc);
        }
        width_ = width + 20;
        height_ = 4 * 18 + 8;
        if (owner_)
            reposition();
        else
            SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, width_, height_, SWP_NOACTIVATE | SWP_NOMOVE);
        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    HWND hwnd_ = nullptr;
    HWND owner_ = nullptr;
    int margin_ = 12;
    POINT offset_{12, 12};
    POINT placed_{-1, -1};
    int width_ = 10;
    int height_ = 10;
    wchar_t lines_[4][176]{};
};
} // namespace pfvr
