// Minimal preview player: real window + LAV decode + our renderer build.
// It reproduces the "renderer hosts MPC-VR" path without any player, so the
// window/Run/presentation order can be debugged quickly.
//
//   pf-preview.exe [file] [--seconds N] [--width W] [--height H]
#include "frc/filter.hpp"
#include "frc/osd.hpp"
#include "frc/overlay.hpp"
#include "ids.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dshow.h>
#include <string>
#include <fstream>
#include <windows.h>

namespace {
constexpr CLSID lavSplitterId = {
    0xb98d13e7, 0x55db, 0x4385, {0xa3, 0x3d, 0x09, 0xfd, 0x1b, 0xa2, 0x63, 0x38}};
constexpr CLSID lavVideoId = {
    0xee30215d, 0x164f, 0x4a92, {0xa4, 0xeb, 0x9d, 0x4c, 0x13, 0x39, 0x0f, 0x9f}};

std::wstring moduleDir() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring dir(path);
    const auto slash = dir.find_last_of(L"\\/");
    return slash == std::wstring::npos ? dir : dir.substr(0, slash);
}

IBaseFilter *loadFilter(const std::wstring &path, REFCLSID cls) {
    HMODULE module = LoadLibraryW(path.c_str());
    if (!module) {
        std::fwprintf(stderr, L"cannot load %ls\n", path.c_str());
        return nullptr;
    }
    using GetClassObject = HRESULT(STDAPICALLTYPE *)(REFCLSID, REFIID, void **);
    const auto getClassObject =
        reinterpret_cast<GetClassObject>(GetProcAddress(module, "DllGetClassObject"));
    if (!getClassObject) {
        std::fwprintf(stderr, L"no DllGetClassObject in %ls\n", path.c_str());
        return nullptr;
    }
    IClassFactory *factory = nullptr;
    if (FAILED(getClassObject(cls, IID_IClassFactory, reinterpret_cast<void **>(&factory))) ||
        !factory) {
        std::fwprintf(stderr, L"create factory failed for %ls\n", path.c_str());
        return nullptr;
    }
    IBaseFilter *filter = nullptr;
    factory->CreateInstance(nullptr, IID_IBaseFilter, reinterpret_cast<void **>(&filter));
    factory->Release();
    return filter;
}

IPin *findPin(IBaseFilter *filter, PIN_DIRECTION wanted) {
    IEnumPins *pins = nullptr;
    if (FAILED(filter->EnumPins(&pins)) || !pins)
        return nullptr;
    IPin *pin = nullptr;
    ULONG got = 0;
    while (pins->Next(1, &pin, &got) == S_OK && pin) {
        PIN_DIRECTION direction{};
        pin->QueryDirection(&direction);
        if (direction == wanted) {
            pins->Release();
            return pin;
        }
        pin->Release();
        pin = nullptr;
    }
    pins->Release();
    return nullptr;
}

double sampleLuminance(HWND window) {
    RECT rect{};
    if (!GetClientRect(window, &rect))
        return -1;
    const int clientWidth = rect.right - rect.left;
    const int clientHeight = rect.bottom - rect.top;
    POINT origin{rect.left, rect.top};
    ClientToScreen(window, &origin);
    HDC desktop = GetDC(nullptr);
    if (!desktop)
        return -1;
    const int thumbWidth = 48, thumbHeight = 27;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = thumbWidth;
    info.bmiHeader.biHeight = -thumbHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(desktop, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HDC memory = CreateCompatibleDC(desktop);
    double sum = 0;
    int count = 0;
    if (bitmap && memory && bits) {
        const HGDIOBJ previous = SelectObject(memory, bitmap);
        SetStretchBltMode(memory, HALFTONE);
        StretchBlt(memory, 0, 0, thumbWidth, thumbHeight, desktop, origin.x, origin.y, clientWidth,
                   clientHeight, SRCCOPY);
        GdiFlush();
        const auto *pixels = static_cast<const unsigned char *>(bits);
        for (int i = 0; i < thumbWidth * thumbHeight; ++i)
            sum += 0.114 * pixels[i * 4] + 0.587 * pixels[i * 4 + 1] + 0.299 * pixels[i * 4 + 2];
        count = thumbWidth * thumbHeight;
        SelectObject(memory, previous);
    }
    if (memory)
        DeleteDC(memory);
    if (bitmap)
        DeleteObject(bitmap);
    ReleaseDC(nullptr, desktop);
    return count ? sum / count : -1;
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

void listChildren(HWND parent, const char *label) {
    std::printf("children after %s:\n", label);
    EnumChildWindows(
        parent,
        [](HWND child, LPARAM) -> BOOL {
            wchar_t cls[128]{};
            GetClassNameW(child, cls, 128);
            RECT rect{};
            GetWindowRect(child, &rect);
            std::wprintf(L"  [%ls] visible=%d rect=%ld,%ld,%ld,%ld\n", cls,
                         IsWindowVisible(child), rect.left, rect.top, rect.right, rect.bottom);
            return TRUE;
        },
        0);
}

bool snapshot(HWND window, const wchar_t *path) {
    // The video lives in the renderer's child window; capture that one.
    HWND target = nullptr;
    EnumChildWindows(
        window,
        [](HWND child, LPARAM param) -> BOOL {
            wchar_t cls[64]{};
            GetClassNameW(child, cls, 64);
            if (wcscmp(cls, L"VRWindow") == 0) {
                *reinterpret_cast<HWND *>(param) = child;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&target));
    if (!target)
        target = window;
    RECT rect{};
    if (!GetClientRect(target, &rect))
        return false;
    const int width = rect.right, height = rect.bottom;
    HDC windowDc = GetDC(target);
    if (!windowDc)
        return false;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(windowDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HDC memory = CreateCompatibleDC(windowDc);
    bool ok = false;
    if (bitmap && memory && bits) {
        SelectObject(memory, bitmap);
        PrintWindow(target, memory, 2 /* PW_RENDERFULLCONTENT */);
        GdiFlush();
        BITMAPFILEHEADER file{};
        BITMAPINFOHEADER header = info.bmiHeader;
        header.biHeight = -height;
        file.bfType = 0x4D42;
        file.bfOffBits = sizeof(file) + sizeof(header);
        file.bfSize = file.bfOffBits + DWORD(width) * DWORD(height) * 4;
        FILE *stream = nullptr;
        if (_wfopen_s(&stream, path, L"wb") == 0 && stream) {
            fwrite(&file, sizeof(file), 1, stream);
            fwrite(&header, sizeof(header), 1, stream);
            fwrite(bits, std::size_t(width) * height * 4, 1, stream);
            fclose(stream);
            ok = true;
        }
    }
    if (memory)
        DeleteDC(memory);
    if (bitmap)
        DeleteObject(bitmap);
    ReleaseDC(target, windowDc);
    return ok;
}
bool runOverlaySelftest(HWND owner) {
    pfvr::OsdOverlay overlay;
    if (!overlay.create(GetModuleHandleW(nullptr))) {
        std::puts("overlay create failed");
        return false;
    }
    wchar_t lines[4][176]{};
    for (int i = 0; i < 4; ++i)
        swprintf_s(lines[i], L"OSD selftest line %d", i + 1);
    overlay.setLines(lines);
    overlay.follow(owner);
    overlay.show();
    Sleep(250);
    const LONG_PTR style = GetWindowLongPtrW(overlay.hwnd(), GWL_EXSTYLE);
    const bool layered = (style & WS_EX_LAYERED) != 0;
    const bool transparent = (style & WS_EX_TRANSPARENT) != 0;
    const bool noactivate = (style & WS_EX_NOACTIVATE) != 0;
    const bool stoleFocus = GetForegroundWindow() == overlay.hwnd();
    RECT rect{};
    GetWindowRect(overlay.hwnd(), &rect);
    const POINT center{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2};
    const HWND hit = WindowFromPoint(center);
    const bool clickThrough = hit != overlay.hwnd();
    std::wprintf(L"overlay: layered=%d transparent=%d noactivate=%d stoleFocus=%d "
                 L"clickThrough=%d hit=%p\n",
                 layered, transparent, noactivate, stoleFocus, clickThrough, hit);
    const bool ok = layered && transparent && noactivate && !stoleFocus && clickThrough;
    std::puts(ok ? "overlay selftest PASS" : "overlay selftest FAIL");
    overlay.destroy();
    return ok;
}

bool writeUtf8(const std::wstring &path, const std::wstring &text) {
    const int bytes =
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        return false;
    std::string utf8(static_cast<std::size_t>(bytes - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, utf8.data(), bytes, nullptr, nullptr);
    std::ofstream file(path, std::ios::binary);
    file.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    return file.good();
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    std::wstring file = L"build-samples\\skvideo\\datasets\\data\\bikes.mp4";
    int seconds = 12;
    int width = 1280, height = 720;
    bool stockRenderer = false;
    bool resizeTest = false;
    bool overlayEnabled = false;
    bool overlaySelftest = false;
    std::wstring diagExport;
    double seekTo = -1;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--seconds" && i + 1 < argc)
            seconds = _wtoi(argv[++i]);
        else if (arg == L"--width" && i + 1 < argc)
            width = _wtoi(argv[++i]);
        else if (arg == L"--height" && i + 1 < argc)
            height = _wtoi(argv[++i]);
        else if (arg == L"--control")
            stockRenderer = true;
        else if (arg == L"--resize")
            resizeTest = true;
        else if (arg == L"--overlay")
            overlayEnabled = true;
        else if (arg == L"--overlay-selftest")
            overlaySelftest = true;
        else if (arg == L"--diag-export" && i + 1 < argc)
            diagExport = argv[++i];
        else if (arg == L"--seek" && i + 1 < argc)
            seekTo = _wtof(argv[++i]);
        else if (arg.rfind(L"--", 0) != 0)
            file = arg;
    }

    // Respect an inherited switch so passthrough can be tested too.
    if (!_wgetenv(L"POLARISFLOW_FRC"))
        _putenv_s("POLARISFLOW_FRC", "1");
    if (!_wgetenv(L"POLARISFLOW_FRC_GPU"))
        _putenv_s("POLARISFLOW_FRC_GPU", "0");

    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.style = CS_HREDRAW | CS_VREDRAW;
    cls.lpfnWndProc = windowProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    cls.lpszClassName = L"PolarisPreview";
    RegisterClassExW(&cls);
    RECT rect{0, 0, width, height};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"PolarisFlow preview",
                                  WS_OVERLAPPEDWINDOW, 60, 60, rect.right - rect.left,
                                  rect.bottom - rect.top, nullptr, nullptr, cls.hInstance,
                                  nullptr);
    if (!window)
        return 1;
    ShowWindow(window, SW_SHOW);
    UpdateWindow(window);
    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(window);
    if (overlaySelftest) {
        const bool ok = runOverlaySelftest(window);
        DestroyWindow(window);
        return ok ? 0 : 1;
    }
    // Players hand the renderer a child window of their UI; mimic that.
    HWND videoWindow = CreateWindowExW(
        0, cls.lpszClassName, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        0, 0, width, height - 56, window, nullptr, cls.hInstance, nullptr);
    pfvr::OsdOverlay overlay;
    if (overlayEnabled)
        overlay.create(GetModuleHandleW(nullptr));

    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IGraphBuilder *graph = nullptr;
    IMediaControl *control = nullptr;
    IMediaSeeking *seeking = nullptr;
    IMediaEventEx *events = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IGraphBuilder, reinterpret_cast<void **>(&graph))))
        return 1;
    graph->QueryInterface(IID_IMediaControl, reinterpret_cast<void **>(&control));
    graph->QueryInterface(IID_IMediaEventEx, reinterpret_cast<void **>(&events));
    graph->QueryInterface(IID_IMediaSeeking, reinterpret_cast<void **>(&seeking));

    const std::wstring dir = moduleDir();
    std::wprintf(L"file=%ls seconds=%d window=%dx%d\n", file.c_str(), seconds, width, height);
    const std::wstring lavDir = L"C:\\Program Files\\Pure Codec\\x64\\LAVFilters64";
    IBaseFilter *splitter = loadFilter(lavDir + L"\\LAVSplitter.ax", lavSplitterId);
    IBaseFilter *decoder = loadFilter(lavDir + L"\\LAVVideo.ax", lavVideoId);
    IBaseFilter *renderer = nullptr;
    if (stockRenderer) {
        const std::wstring mpcvr = L"C:\\Program Files\\Pure Codec\\x64\\MPCVR\\MpcVideoRenderer64.stock.ax";
        renderer = loadFilter(mpcvr, pfvr::stockId);
    } else {
        renderer = loadFilter(dir + L"\\PolarisFlowRenderer.ax", pfvr::rendererId);
    }
    if (!splitter || !decoder || !renderer) {
        std::puts("filter creation failed");
        return 1;
    }
    graph->AddFilter(splitter, L"LAV Splitter Source");
    graph->AddFilter(decoder, L"LAV Video Decoder");
    graph->AddFilter(renderer, L"PolarisFlow Renderer");

    IFileSourceFilter *source = nullptr;
    if (SUCCEEDED(splitter->QueryInterface(IID_IFileSourceFilter,
                                           reinterpret_cast<void **>(&source))) &&
        source) {
        const HRESULT loaded = source->Load(file.c_str(), nullptr);
        source->Release();
        source = nullptr;
        std::wprintf(L"load %ls: hr=0x%08lX\n", file.c_str(), static_cast<unsigned long>(loaded));
    }

    IPin *splitterOut = findPin(splitter, PINDIR_OUTPUT);
    IPin *decoderIn = findPin(decoder, PINDIR_INPUT);
    IPin *decoderOut = findPin(decoder, PINDIR_OUTPUT);
    IPin *rendererIn = findPin(renderer, PINDIR_INPUT);
    if (!splitterOut || !decoderIn || !decoderOut || !rendererIn) {
        std::puts("pin lookup failed");
        return 1;
    }
    // Give the renderer its window before the pins connect: MPC-VR builds its
    // device/swapchain from the owner window during connection.
    IVideoWindow *video = nullptr;
    if (SUCCEEDED(renderer->QueryInterface(IID_IVideoWindow,
                                           reinterpret_cast<void **>(&video))) &&
        video) {
        const HRESULT ownerResult = video->put_Owner(reinterpret_cast<OAHWND>(videoWindow));
        std::wprintf(L"put_Owner(video child): hr=0x%08lX\n",
                     static_cast<unsigned long>(ownerResult));
        video->put_WindowStyle(WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
        RECT client{0, 0, width, height};
        video->SetWindowPosition(0, 0, width, height);
        video->put_Visible(OATRUE);
        video->put_AutoShow(OATRUE);
        std::puts("video window attached");
    } else {
        std::puts("renderer has no IVideoWindow");
    }

    HRESULT hr = graph->Connect(splitterOut, decoderIn);
    std::wprintf(L"connect splitter->decoder: hr=0x%08lX\n", static_cast<unsigned long>(hr));
    hr = graph->Connect(decoderOut, rendererIn);
    std::wprintf(L"connect decoder->renderer: hr=0x%08lX\n", static_cast<unsigned long>(hr));
    if (FAILED(hr))
        return 1;
    listChildren(window, "connect");

    if (control) {
        hr = control->Run();
        std::wprintf(L"run: hr=0x%08lX\n", static_cast<unsigned long>(hr));
    }
    for (int i = 0; i < 10; ++i) {
        OAFilterState state = State_Stopped;
        if (control && SUCCEEDED(control->GetState(100, &state)))
            std::wprintf(L"graph state=%d at %dms\n", static_cast<int>(state), i * 100);
        Sleep(100);
    }

    pfvr::IFrcStatus *status = nullptr;
    renderer->QueryInterface(pfvr::frcStatusId, reinterpret_cast<void **>(&status));
    pfvr::IFrcSnapshot *snapshotStatus = nullptr;
    renderer->QueryInterface(pfvr::frcSnapshotId, reinterpret_cast<void **>(&snapshotStatus));

    const DWORD start = GetTickCount();
    int tick = 0;
    bool resized = false;
    bool seeked = false;
    for (;;) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        const DWORD elapsed = GetTickCount() - start;
        if (resizeTest && !resized && elapsed > 2500) {
            MoveWindow(window, 60, 60, 1000, 700, TRUE);
            RECT client{};
            GetClientRect(window, &client);
            MoveWindow(videoWindow, 0, 0, client.right, client.bottom, TRUE);
            resized = true;
            std::puts("resized window");
        }
        if (seekTo >= 0 && !seeked && elapsed > 3000) {
            LONGLONG position = LONGLONG(seekTo * 10000000.0);
            const HRESULT moved = seeking
                                      ? seeking->SetPositions(
                                            &position, AM_SEEKING_AbsolutePositioning, nullptr,
                                            AM_SEEKING_NoPositioning)
                                      : E_NOINTERFACE;
            std::wprintf(L"seek %.2f s: hr=0x%08lX\n", seekTo,
                         static_cast<unsigned long>(moved));
            seeked = true;
        }
        if (elapsed > DWORD(seconds) * 1000) {
            std::wprintf(L"break at %lu ms\n", static_cast<unsigned long>(elapsed));
            break;
        }
        if (elapsed > DWORD(tick) * 1000) {
            pfvr::FrcCounters counters{};
            if (status)
                status->Read(&counters);
            pfvr::FrcSnapshotV1 snap{};
            snap.size = 0;
            if (snapshotStatus)
                snapshotStatus->Read(&snap);
            pfvr::OsdText osd{};
            pfvr::formatOsd(snap, counters, pfvr::osdDisplayHz(), osd);
            if (overlayEnabled) {
                overlay.setLines(osd.lines);
                overlay.follow(videoWindow);
                overlay.show();
            }
            if (HDC dc = GetDC(window)) {
                RECT strip{0, height - 56, width, height};
                FillRect(dc, &strip, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, RGB(220, 220, 220));
                for (int line = 0; line < 4; ++line) {
                    RECT row{8, height - 52 + line * 13, width - 8,
                             height - 52 + (line + 1) * 13};
                    DrawTextW(dc, osd.lines[line], -1, &row,
                              DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
                }
                ReleaseDC(window, dc);
            }
            std::wprintf(L"t=%2d in=%llu out=%llu dropped=%llu lum=%.1f\n", tick,
                         static_cast<unsigned long long>(counters.framesIn),
                         static_cast<unsigned long long>(counters.framesOut),
                         static_cast<unsigned long long>(counters.dropped),
                         sampleLuminance(window));
            ++tick;
            if (tick == 2 && !diagExport.empty()) {
                pfvr::IFrcDiag *diag = nullptr;
                if (SUCCEEDED(renderer->QueryInterface(pfvr::frcDiagId,
                                                       reinterpret_cast<void **>(&diag))) &&
                    diag) {
                    diag->MarkNow();
                    diag->Release();
                }
            }
            if (tick == 3) {
                if (snapshot(window, L"preview.bmp"))
                    std::puts("snapshot saved");
            }
        }
        Sleep(30);
    }
    std::puts("loop end");

    if (!diagExport.empty()) {
        pfvr::IFrcDiag *diag = nullptr;
        const HRESULT diagHr = renderer->QueryInterface(
            pfvr::frcDiagId, reinterpret_cast<void **>(&diag));
        if (SUCCEEDED(diagHr) && diag) {
            auto dump = [&](std::uint32_t format, const std::wstring &path, int record) {
                std::uint32_t required = 0;
                const HRESULT sizeHr =
                    record >= 0
                        ? diag->GetRecordText(static_cast<std::uint32_t>(record), format, nullptr,
                                              0, &required)
                        : diag->GetTimelineText(format, nullptr, 0, &required);
                if (FAILED(sizeHr) || !required)
                    return;
                std::wstring text(required, L'\0');
                const HRESULT hr =
                    record >= 0
                        ? diag->GetRecordText(static_cast<std::uint32_t>(record), format,
                                              text.data(), required, &required)
                        : diag->GetTimelineText(format, text.data(), required, &required);
                if (SUCCEEDED(hr) && writeUtf8(path, text))
                    std::wprintf(L"diag: %ls\n", path.c_str());
            };
            dump(0, diagExport + L"-timeline.json", -1);
            dump(1, diagExport + L"-timeline.csv", -1);
            dump(0, diagExport + L"-record0.json", 0);
            dump(1, diagExport + L"-record0.csv", 0);
            diag->Release();
        }
    }

    if (control)
        control->Stop();
    if (status)
        status->Release();
    if (snapshotStatus)
        snapshotStatus->Release();
    if (video)
        video->Release();
    if (source)
        source->Release();
    rendererIn->Release();
    decoderOut->Release();
    decoderIn->Release();
    splitterOut->Release();
    if (events)
        events->Release();
    if (seeking)
        seeking->Release();
    if (control)
        control->Release();
    graph->Release();
    renderer->Release();
    decoder->Release();
    splitter->Release();
    overlay.destroy();
    DestroyWindow(window);
    if (SUCCEEDED(com))
        CoUninitialize();
    return 0;
}
