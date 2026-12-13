#pragma once
#include "frc/overlay.hpp"

#include <atomic>
#include <cwchar>
#include <cwctype>
#include <mutex>
#include <windows.h>

namespace pfvr {
// Owns the overlay window on a dedicated thread so create/destroy happen on the
// same thread, the F2 hotkey can be processed, and the stream thread never
// touches GDI. Updates are posted with the latest text and video rectangle.
class OsdThread {
  public:
    ~OsdThread() { stop(); }

    bool start(HINSTANCE instance) {
        instance_ = instance;
        stop_ = false;
        thread_ = CreateThread(nullptr, 0, entry, this, 0, &threadId_);
        return thread_ != nullptr;
    }

    void stop() {
        if (!thread_)
            return;
        stop_ = true;
        if (window_.load())
            PostMessageW(window_.load(), WM_STOP, 0, 0);
        else
            PostThreadMessageW(threadId_, WM_STOP, 0, 0);
        WaitForSingleObject(thread_, 5000);
        CloseHandle(thread_);
        thread_ = nullptr;
        window_ = nullptr;
    }

    void update(HWND owner, POINT offset, const wchar_t lines[4][176], bool visible) {
        if (!thread_)
            return;
        {
            std::lock_guard<std::mutex> lock(lock_);
            pending_.owner = owner;
            pending_.offset = offset;
            pending_.visible = visible;
            for (int i = 0; i < 4; ++i)
                wcscpy_s(pending_.lines[i], lines[i]);
            pending_.valid = true;
        }
        if (HWND window = window_.load())
            PostMessageW(window, WM_UPDATE, 0, 0);
    }

    void setVisible(bool visible) {
        {
            std::lock_guard<std::mutex> lock(lock_);
            pending_.visible = visible;
        }
        if (HWND window = window_.load())
            PostMessageW(window, WM_UPDATE, 0, 0);
    }

    static HWND window() { return window_.load(); }
    bool visible() const {
        const HWND hwnd = window_.load();
        return hwnd && IsWindowVisible(hwnd);
    }

  private:
    struct Pending {
        HWND owner = nullptr;
        POINT offset{0, 0};
        wchar_t lines[4][176]{};
        bool visible = true;
        bool valid = false;
    };
    static constexpr UINT WM_UPDATE = WM_APP + 1;
    static constexpr UINT WM_STOP = WM_APP + 2;
    static constexpr int hotkeyId = 1;

    static DWORD WINAPI entry(void *self) {
        static_cast<OsdThread *>(self)->run();
        return 0;
    }

    void run() {
        OsdOverlay overlay;
        if (!overlay.create(instance_)) {
            return;
        }
        window_ = overlay.hwnd();
        unsigned hotkey = VK_F2;
        wchar_t buffer[16]{};
        size_t needed = 0;
        if (_wgetenv_s(&needed, buffer, 16, L"POLARISFLOW_OSD_HOTKEY") == 0 && needed &&
            iswdigit(buffer[0]))
            hotkey = static_cast<unsigned>(_wtoi(buffer));
        const BOOL hotkeyRegistered = RegisterHotKey(overlay.hwnd(), hotkeyId, MOD_NOREPEAT, hotkey);
        osdTrace(L"osd: hotkey vk=%u registered=%d err=%lu", hotkey, hotkeyRegistered,
                 GetLastError());
        bool requested = true;
        bool userVisible = true;
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (message.message == WM_STOP)
                break;
            if (message.message == WM_HOTKEY && message.wParam == hotkeyId) {
                osdTrace(L"osd: hotkey toggled userVisible=%d", !userVisible);
                userVisible = !userVisible;
                if (requested && userVisible)
                    overlay.show();
                else
                    overlay.hide();
            }
            if (message.message != WM_UPDATE)
                continue;
            Pending copy{};
            {
                std::lock_guard<std::mutex> lock(lock_);
                copy = pending_;
            }
            if (!copy.valid)
                continue;
            requested = copy.visible;
            if (!requested || !userVisible) {
                overlay.hide();
                continue;
            }
            overlay.setLines(copy.lines);
            overlay.followClient(copy.owner, copy.offset);
            overlay.show();
        }
        UnregisterHotKey(overlay.hwnd(), hotkeyId);
        overlay.destroy();
        window_ = nullptr;
    }

    HANDLE thread_ = nullptr;
    DWORD threadId_ = 0;
    HINSTANCE instance_ = nullptr;
    std::atomic<bool> stop_{false};
    std::mutex lock_;
    Pending pending_{};
    static inline std::atomic<HWND> window_{nullptr};
};
} // namespace pfvr
