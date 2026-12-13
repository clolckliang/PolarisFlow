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
#include <vector>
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

constexpr int diagExportJsonId = 101;
constexpr int diagExportCsvId = 102;

struct DiagWindowState {
    HWND hwnd = nullptr;
    pfvr::IFrcDiag *diag = nullptr;
    pfvr::IFrcPerf *perf = nullptr;
    pfvr::IFrcAlgo *algo = nullptr;
    std::wstring prefix;
    std::wstring status;
};
DiagWindowState *g_diagWindow = nullptr;

std::wstring diagText(pfvr::IFrcDiag *diag, std::uint32_t format, int record) {
    if (!diag)
        return L"";
    std::uint32_t required = 0;
    HRESULT hr = record >= 0
                     ? diag->GetRecordText(static_cast<std::uint32_t>(record), format, nullptr, 0,
                                           &required)
                     : diag->GetTimelineText(format, nullptr, 0, &required);
    if (FAILED(hr) || !required)
        return L"";
    std::wstring text(required, L'\0');
    hr = record >= 0
             ? diag->GetRecordText(static_cast<std::uint32_t>(record), format, text.data(),
                                   required, &required)
             : diag->GetTimelineText(format, text.data(), required, &required);
    if (FAILED(hr))
        return L"";
    if (required && text.size() >= required)
        text.resize(required - 1);
    return text;
}

std::wstring replayText(pfvr::IFrcDiag *diag, std::uint32_t index) {
    if (!diag)
        return L"";
    std::uint32_t required = 0;
    HRESULT hr = diag->GetRecordReplayText(index, nullptr, 0, &required);
    if (FAILED(hr) || !required)
        return L"";
    std::wstring text(required, L'\0');
    hr = diag->GetRecordReplayText(index, text.data(), required, &required);
    if (FAILED(hr))
        return L"";
    if (required && text.size() >= required)
        text.resize(required - 1);
    return text;
}

std::wstring stageText(const pfvr::FrcPerfStageV1 &stage, const wchar_t *name) {
    if (!stage.valid)
        return std::wstring(name) + L" -";
    wchar_t line[96]{};
    swprintf_s(line, L"%ls %.1f/%.1f/%.1f", name, double(stage.avgUs) / 1000.0,
               double(stage.p95Us) / 1000.0, double(stage.maxUs) / 1000.0);
    return line;
}

void printPerf(pfvr::IFrcPerf *perf) {
    if (!perf)
        return;
    pfvr::FrcPerfSnapshotV1 snapshot{};
    snapshot.size = 0;
    if (FAILED(perf->Read(&snapshot)))
        return;
    const wchar_t *names[pfvr::frcPerfStageCount] = {L"lock",   L"generate", L"deliver",
                                                     L"pace",   L"upload",   L"search",
                                                     L"readback", L"synthesis", L"present"};
    for (std::uint32_t stage = 0; stage < pfvr::frcPerfStageCount; ++stage) {
        const auto &entry = snapshot.stages[stage];
        if (entry.valid)
            std::wprintf(L"perf %-9ls avg=%.2fms p95=%.2fms max=%.2fms n=%u\n", names[stage],
                         double(entry.avgUs) / 1000.0, double(entry.p95Us) / 1000.0,
                         double(entry.maxUs) / 1000.0, entry.samples);
        else
            std::wprintf(L"perf %-9ls -\n", names[stage]);
    }
    std::wprintf(L"perf mem frame=%.1fKB buffered=%llu estimated=%.1fKB\n",
                 double(snapshot.frameBytes) / 1024.0,
                 static_cast<unsigned long long>(snapshot.bufferedFrames),
                 double(snapshot.estimatedBytes) / 1024.0);
}

void printAlgo(pfvr::IFrcAlgo *algo) {
    if (!algo)
        return;
    pfvr::FrcAlgoSnapshotV1 snapshot{};
    snapshot.size = 0;
    if (FAILED(algo->Read(&snapshot)))
        return;
    std::wprintf(L"algo phase=%.2f cut=%u same=%u frozen=%u blocks=%d valid=0x%X\n",
                 snapshot.phase, snapshot.cut, snapshot.same, snapshot.frozen, snapshot.blocks,
                 snapshot.valid);
    if ((snapshot.valid & 2) != 0)
        std::wprintf(L"algo motion meanX=%.2f meanY=%.2f px\n", snapshot.meanX, snapshot.meanY);
    else
        std::wprintf(L"algo motion -\n");
    if ((snapshot.valid & 4) != 0)
        std::wprintf(L"algo residual=%.2f confidence=%.2f\n", snapshot.residual,
                     snapshot.confidence);
    else
        std::wprintf(L"algo residual/confidence -\n");
}

void exportDiagWindow(bool csv) {
    if (!g_diagWindow || !g_diagWindow->diag)
        return;
    const std::uint32_t format = csv ? 1 : 0;
    const std::wstring suffix = csv ? L".csv" : L".json";
    const bool timelineOk =
        writeUtf8(g_diagWindow->prefix + L"-window-timeline" + suffix,
                  diagText(g_diagWindow->diag, format, -1));

    std::uint32_t records = 0;
    g_diagWindow->diag->GetRecordCount(&records);
    std::wstring joined;
    if (csv) {
        joined = L"index,reason,t0_ms,t1_ms,events\n";
        for (std::uint32_t i = 0; i < records; ++i) {
            pfvr::FrcRecordInfoV1 info{};
            if (FAILED(g_diagWindow->diag->GetRecordInfo(i, &info)))
                continue;
            wchar_t line[160]{};
            swprintf_s(line, L"%u,%u,%llu,%llu,%u\n", i, info.reason,
                       static_cast<unsigned long long>(info.t0Ms),
                       static_cast<unsigned long long>(info.t1Ms), info.events);
            joined += line;
        }
    } else {
        joined = L"{\"records\":[";
        for (std::uint32_t i = 0; i < records; ++i) {
            if (i)
                joined += L",";
            joined += diagText(g_diagWindow->diag, 0, static_cast<int>(i));
        }
        joined += L"]}";
    }
    const bool recordsOk = writeUtf8(g_diagWindow->prefix + L"-window-records" + suffix, joined);
    if (records > 0)
        writeUtf8(g_diagWindow->prefix + L"-window-replay.txt",
                  replayText(g_diagWindow->diag, 0));
    g_diagWindow->status = timelineOk && recordsOk ? L"exported" : L"export failed";
    InvalidateRect(g_diagWindow->hwnd, nullptr, TRUE);
}

LRESULT CALLBACK diagWindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_TIMER:
        InvalidateRect(hwnd, nullptr, TRUE);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wparam) == diagExportJsonId)
            exportDiagWindow(false);
        else if (LOWORD(wparam) == diagExportCsvId)
            exportDiagWindow(true);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (g_diagWindow)
            g_diagWindow->hwnd = nullptr;
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        RECT client{};
        GetClientRect(hwnd, &client);
        FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(20, 20, 20));
        if (!g_diagWindow || !g_diagWindow->diag) {
            const wchar_t empty[] = L"no diagnostics source";
            TextOutW(dc, 16, 16, empty, static_cast<int>(wcslen(empty)));
            EndPaint(hwnd, &paint);
            return 0;
        }
        std::uint32_t count = 0, total = 0;
        g_diagWindow->diag->GetTimeline(nullptr, 0, &count, &total);
        std::vector<pfvr::FrcSegmentV1> segments(total);
        g_diagWindow->diag->GetTimeline(segments.data(), total, &count, &total);
        const std::wstring header = L"PolarisFlow diagnostics   segments=" +
                                    std::to_wstring(total) + L"   " + g_diagWindow->status;
        TextOutW(dc, 16, 8, header.c_str(), static_cast<int>(header.size()));

        RECT bar{16, 32, client.right - 16, 104};
        FrameRect(dc, &bar, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));
        std::uint64_t first = 0, last = 0;
        for (const auto &segment : segments) {
            if (!first || segment.startQpcMs < first)
                first = segment.startQpcMs;
            const std::uint64_t end = segment.endQpcMs ? segment.endQpcMs
                                                       : segment.startQpcMs + 10000;
            if (end > last)
                last = end;
        }
        if (last <= first)
            last = first + 10000;
        const auto mapX = [&](std::uint64_t value) -> int {
            const double ratio = double(value - first) / double(last - first);
            return bar.left + 2 + static_cast<int>(ratio * (bar.right - bar.left - 4));
        };
        for (std::size_t i = 0; i < segments.size(); ++i) {
            const auto &segment = segments[i];
            RECT block{mapX(segment.startQpcMs), bar.top + 6,
                       mapX(segment.endQpcMs ? segment.endQpcMs : last), bar.bottom - 6};
            if (block.right <= block.left)
                block.right = block.left + 2;
            const COLORREF colour = segment.flags == 0 ? RGB(90, 170, 90) : RGB(90, 130, 210);
            HBRUSH brush = CreateSolidBrush(colour);
            FillRect(dc, &block, brush);
            DeleteObject(brush);
        }
        std::uint32_t records = 0;
        g_diagWindow->diag->GetRecordCount(&records);
        int textY = bar.bottom + 10;
        for (std::uint32_t i = 0; i < records && i < 8; ++i) {
            pfvr::FrcRecordInfoV1 info{};
            if (FAILED(g_diagWindow->diag->GetRecordInfo(i, &info)))
                continue;
            RECT span{mapX(info.t0Ms), bar.top + 2, mapX(info.t1Ms), bar.bottom - 2};
            if (span.right <= span.left)
                span.right = span.left + 2;
            FrameRect(dc, &span, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));
            const std::wstring line = L"rec" + std::to_wstring(i) + L"  reason=" +
                                      std::to_wstring(info.reason) + L"  " +
                                      std::to_wstring(info.t1Ms - info.t0Ms) + L" ms  events=" +
                                      std::to_wstring(info.events);
            TextOutW(dc, 16, textY, line.c_str(), static_cast<int>(line.size()));
            textY += 18;
        }
        if (g_diagWindow->perf) {
            pfvr::FrcPerfSnapshotV1 perf{};
            perf.size = 0;
            if (SUCCEEDED(g_diagWindow->perf->Read(&perf))) {
                const std::wstring line1 =
                    L"perf  " + stageText(perf.stages[pfvr::frcPerfGenerate], L"gen") + L"  " +
                    stageText(perf.stages[pfvr::frcPerfLockWait], L"lock") + L"  " +
                    stageText(perf.stages[pfvr::frcPerfDeliver], L"deliver") + L"  " +
                    stageText(perf.stages[pfvr::frcPerfPaceWait], L"pace");
                const std::wstring line2 =
                    L"      " + stageText(perf.stages[pfvr::frcPerfUpload], L"upload") + L"  " +
                    stageText(perf.stages[pfvr::frcPerfSearch], L"search") + L"  " +
                    stageText(perf.stages[pfvr::frcPerfReadback], L"readback") + L"  " +
                    stageText(perf.stages[pfvr::frcPerfSynthesis], L"synthesis") + L"  " +
                    stageText(perf.stages[pfvr::frcPerfPresent], L"present");
                wchar_t memory[192]{};
                swprintf_s(memory, L"      frame %.1f KB  buffered %llu  estimated %.1f KB",
                           double(perf.frameBytes) / 1024.0,
                           static_cast<unsigned long long>(perf.bufferedFrames),
                           double(perf.estimatedBytes) / 1024.0);
                const int perfY = client.bottom - 150;
                TextOutW(dc, 16, perfY, line1.c_str(), static_cast<int>(line1.size()));
                TextOutW(dc, 16, perfY + 18, line2.c_str(), static_cast<int>(line2.size()));
                TextOutW(dc, 16, perfY + 36, memory, static_cast<int>(wcslen(memory)));
            }
        }
        if (g_diagWindow->algo) {
            pfvr::FrcAlgoSnapshotV1 algo{};
            algo.size = 0;
            if (SUCCEEDED(g_diagWindow->algo->Read(&algo))) {
                wchar_t vec[64] = L"vec -";
                wchar_t residual[32] = L"-";
                wchar_t confidence[32] = L"-";
                if ((algo.valid & 2) != 0)
                    swprintf_s(vec, L"vec %+.2f,%+.2f px", algo.meanX, algo.meanY);
                if ((algo.valid & 4) != 0)
                    swprintf_s(residual, L"%.1f", algo.residual);
                if ((algo.valid & 8) != 0)
                    swprintf_s(confidence, L"%.2f", algo.confidence);
                wchar_t line[256]{};
                if ((algo.valid & 1) != 0)
                    swprintf_s(line, L"algo phase %.2f  %ls  resid %ls  conf %ls  cut %ls  ROI %ls",
                               algo.phase, vec, residual, confidence,
                               algo.cut ? L"yes" : L"no", (algo.valid & 32) ? L"frozen" : L"-");
                else
                    wcscpy_s(line, L"algo -");
                TextOutW(dc, 16, client.bottom - 92, line, static_cast<int>(wcslen(line)));
            }
        }
        EndPaint(hwnd, &paint);
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

HWND createDiagWindow(HWND owner, pfvr::IFrcDiag *diag, pfvr::IFrcPerf *perf,
                      pfvr::IFrcAlgo *algo, const std::wstring &prefix) {
    static bool registered = false;
    constexpr wchar_t className[] = L"PolarisFlowDiagWindow";
    if (!registered) {
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.lpfnWndProc = diagWindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
        cls.lpszClassName = className;
        if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return nullptr;
        registered = true;
    }
    delete g_diagWindow;
    g_diagWindow = new DiagWindowState;
    g_diagWindow->diag = diag;
    g_diagWindow->perf = perf;
    g_diagWindow->algo = algo;
    g_diagWindow->prefix = prefix;
    g_diagWindow->status = L"ready";
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, className, L"PolarisFlow diagnostics",
                                WS_OVERLAPPEDWINDOW, 80, 80, 900, 460, owner, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) {
        delete g_diagWindow;
        g_diagWindow = nullptr;
        return nullptr;
    }
    g_diagWindow->hwnd = hwnd;
    CreateWindowExW(0, L"BUTTON", L"Export JSON", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 16, 380,
                    140, 30, hwnd,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(diagExportJsonId)),
                    GetModuleHandleW(nullptr), nullptr);
    CreateWindowExW(0, L"BUTTON", L"Export CSV", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 168, 380,
                    140, 30, hwnd,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(diagExportCsvId)),
                    GetModuleHandleW(nullptr), nullptr);
    SetTimer(hwnd, 1, 500, nullptr);
    ShowWindow(hwnd, SW_SHOW);
    return hwnd;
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
    bool diagWindowEnabled = false;
    bool perfPrint = false;
    bool algoPrint = false;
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
        else if (arg == L"--diag-window")
            diagWindowEnabled = true;
        else if (arg == L"--perf")
            perfPrint = true;
        else if (arg == L"--algo")
            algoPrint = true;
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
    pfvr::IFrcDiag *diagStatus = nullptr;
    renderer->QueryInterface(pfvr::frcDiagId, reinterpret_cast<void **>(&diagStatus));
    pfvr::IFrcPerf *perfStatus = nullptr;
    renderer->QueryInterface(pfvr::frcPerfId, reinterpret_cast<void **>(&perfStatus));
    pfvr::IFrcAlgo *algoStatus = nullptr;
    renderer->QueryInterface(pfvr::frcAlgoId, reinterpret_cast<void **>(&algoStatus));
    HWND diagWindow = nullptr;
    if (diagWindowEnabled)
        diagWindow = createDiagWindow(window, diagStatus, perfStatus, algoStatus,
                                      diagExport.empty() ? L"diag" : diagExport);
    if (diagWindowEnabled)
        std::wprintf(L"diag window=%p\n", diagWindow);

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
            if (diagWindow && !diagExport.empty() && (tick == 3 || tick == 4))
                SendMessageW(diagWindow, WM_COMMAND,
                             tick == 3 ? diagExportJsonId : diagExportCsvId, 0);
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

    if (perfPrint)
        printPerf(perfStatus);
    if (algoPrint)
        printAlgo(algoStatus);
    if (diagWindow)
        DestroyWindow(diagWindow);
    if (diagStatus)
        diagStatus->Release();
    if (perfStatus)
        perfStatus->Release();
    if (algoStatus)
        algoStatus->Release();
    delete g_diagWindow;
    g_diagWindow = nullptr;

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
