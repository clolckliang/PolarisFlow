// CP-03 control panel (minimal): list/prune instances and import/export
// presets. The interactive panel and the per-instance channel come later.
#include "frc/instance_registry.hpp"
#include "frc/saved_config.hpp"
#include "frc/control_channel.hpp"

#include <cstdio>
#include <commdlg.h>
#include <string>
#include <vector>

namespace {
void clearDirectory(const wchar_t *path) {
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((std::wstring(path) + L"\\*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                DeleteFileW((std::wstring(path) + L"\\" + data.cFileName).c_str());
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(path);
}

bool sameConfig(const pfvr::SavedConfig &a, const pfvr::SavedConfig &b) {
    return a.enabled == b.enabled && a.mode == b.mode && a.radius == b.radius &&
           a.gpu == b.gpu && a.revision == b.revision;
}

int selftest() {
    _putenv_s("POLARISFLOW_INSTANCE_DIR", "pf-panel-selftest-instances");
    _putenv_s("POLARISFLOW_CONFIG_PATH", "pf-panel-selftest-config.bin");
    const wchar_t *presetPath = L"pf-panel-selftest-preset.bin";
    const wchar_t *configPath = L"pf-panel-selftest-config.bin";
    clearDirectory(L"pf-panel-selftest-instances");
    DeleteFileW(configPath);
    DeleteFileW(presetPath);

    bool ok = true;
    pfvr::InstanceRecord dead{};
    dead.pid = 999999;
    dead.instanceId = 0xdead;
    dead.revision = 3;
    ok = ok && pfvr::writeInstance(dead);
    if (pfvr::listInstances().size() != 1)
        ok = false;
    if (pfvr::pruneInstances() != 1 || !pfvr::listInstances().empty())
        ok = false;

    pfvr::InstanceRecord live{};
    live.pid = GetCurrentProcessId();
    live.instanceId = 0x1234;
    live.revision = 5;
    ok = ok && pfvr::writeInstance(live);
    if (pfvr::listInstances().size() != 1 || !pfvr::processAlive(live.pid))
        ok = false;
    if (pfvr::pruneInstances() != 0)
        ok = false;
    pfvr::removeInstance(live.pid, live.instanceId);

    pfvr::SavedConfig config{};
    config.revision = 9;
    config.enabled = 1;
    config.radius = 7;
    config.gpu = 0;
    ok = ok && pfvr::storeSavedConfig(config);
    pfvr::SavedConfig loaded{};
    ok = ok && pfvr::loadSavedConfig(loaded) && sameConfig(loaded, config);
    ok = ok && pfvr::writePreset(presetPath, config);
    DeleteFileW(configPath);
    pfvr::SavedConfig restored{};
    ok = ok && pfvr::readPreset(presetPath, restored) && sameConfig(restored, config);
    ok = ok && pfvr::importPreset(presetPath);
    pfvr::SavedConfig imported{};
    ok = ok && pfvr::loadSavedConfig(imported) && sameConfig(imported, config);

    HANDLE bad = CreateFileW(presetPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (bad != INVALID_HANDLE_VALUE) {
        const BYTE junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        DWORD written = 0;
        WriteFile(bad, junk, sizeof(junk), &written, nullptr);
        CloseHandle(bad);
    }
    ok = ok && !pfvr::importPreset(presetPath);
    pfvr::SavedConfig afterBad{};
    ok = ok && pfvr::loadSavedConfig(afterBad) && sameConfig(afterBad, config);

    DeleteFileW(configPath);
    DeleteFileW(presetPath);
    clearDirectory(L"pf-panel-selftest-instances");
    _putenv_s("POLARISFLOW_INSTANCE_DIR", "");
    _putenv_s("POLARISFLOW_CONFIG_PATH", "");
    std::puts(ok ? "panel selftest PASS" : "panel selftest FAIL");
    return ok ? 0 : 1;
}
} // namespace

namespace {
struct PanelState {
    HWND window = nullptr;
    HWND list = nullptr;
    HWND status = nullptr;
    HWND radius = nullptr;
    HWND presetPath = nullptr;
    std::vector<pfvr::InstanceRecord> instances;
    std::uint32_t pid = 0;
    std::uint64_t instanceId = 0;
    bool selected = false;
};
PanelState *panel = nullptr;

std::wstring panelPresetPath() {
    wchar_t base[MAX_PATH]{};
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    return std::wstring(base) + L"\\PolarisFlow\\panel-preset.bin";
}

void setStatus(const wchar_t *text) {
    if (panel && panel->status)
        SetWindowTextW(panel->status, text);
}

std::wstring presetPathText() {
    wchar_t path[MAX_PATH]{};
    if (panel && panel->presetPath)
        GetWindowTextW(panel->presetPath, path, MAX_PATH);
    return path[0] ? std::wstring(path) : panelPresetPath();
}

void refreshInstances() {
    if (!panel)
        return;
    SendMessageW(panel->list, LB_RESETCONTENT, 0, 0);
    panel->instances = pfvr::listInstances();
    int select = -1;
    for (std::size_t i = 0; i < panel->instances.size(); ++i) {
        const auto &record = panel->instances[i];
        wchar_t line[160]{};
        swprintf_s(line, L"pid %lu   id %llx   rev %u   %ls", record.pid,
                   static_cast<unsigned long long>(record.instanceId), record.revision,
                   pfvr::processAlive(record.pid) ? L"alive" : L"dead");
        SendMessageW(panel->list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line));
        if (panel->selected && record.pid == panel->pid &&
            record.instanceId == panel->instanceId)
            select = static_cast<int>(i);
    }
    if (select >= 0)
        SendMessageW(panel->list, LB_SETCURSEL, select, 0);
}

void refreshStatus() {
    if (!panel)
        return;
    if (!panel->selected) {
        setStatus(L"Select a running instance.");
        return;
    }
    pfvr::ChannelSession session;
    if (!session.open(panel->pid, panel->instanceId)) {
        setStatus(L"Channel unavailable (instance stopped).");
        return;
    }
    pfvr::ChannelResponse active{};
    pfvr::ChannelResponse health{};
    pfvr::ChannelResponse osd{};
    if (!session.query(pfvr::channelGetActive, active) ||
        !session.query(pfvr::channelGetHealth, health) ||
        !session.query(pfvr::channelGetOsd, osd)) {
        setStatus(L"Channel query failed.");
        return;
    }
    pfvr::ChannelResponse diagnostics{};
    session.diagnostics(diagnostics);
    pfvr::ChannelResponse algo{};
    session.query(pfvr::channelGetAlgo, algo);
    wchar_t vec[64] = L"vec=-";
    wchar_t residual[32] = L"resid=-";
    wchar_t confidence[32] = L"conf=-";
    if ((algo.algo.valid & 2) != 0)
        swprintf_s(vec, L"vec=%.2f,%.2f", algo.algo.meanX, algo.algo.meanY);
    if ((algo.algo.valid & 4) != 0)
        swprintf_s(residual, L"resid=%.2f", algo.algo.residual);
    if ((algo.algo.valid & 8) != 0)
        swprintf_s(confidence, L"conf=%.2f", algo.algo.confidence);
    SendMessageW(panel->radius, CB_SETCURSEL, active.active.config.radius - 1, 0);
    wchar_t text[640]{};
    swprintf_s(text,
               L"revision %u   source %u\r\n"
               L"enabled %u   radius %u   gpu %u\r\n"
               L"health: fallback=%u failures=%u\r\n"
               L"osd: enabled=%u visible=%u hotkey=%ls\r\n"
               L"diag: segments=%u records=%u\r\n"
               L"algo: phase=%.2f %ls %ls %ls cut=%u roi=-",
               active.active.revision, active.active.source, active.active.config.enabled,
               active.active.config.radius, active.active.config.gpu, health.health.fallbackActive,
               health.health.synthesisFailures, osd.osd.enabled, osd.osd.visible, osd.osd.hotkey,
               diagnostics.segments, diagnostics.records, algo.algo.phase, vec, residual,
               confidence, algo.algo.cut);
    setStatus(text);
}

void selectInstance() {
    if (!panel)
        return;
    const int index = static_cast<int>(SendMessageW(panel->list, LB_GETCURSEL, 0, 0));
    if (index < 0 || index >= static_cast<int>(panel->instances.size())) {
        panel->selected = false;
        return;
    }
    panel->pid = panel->instances[index].pid;
    panel->instanceId = panel->instances[index].instanceId;
    panel->selected = true;
    refreshStatus();
}

void applyRadius() {
    if (!panel || !panel->selected) {
        setStatus(L"Select a running instance first.");
        return;
    }
    pfvr::ChannelSession session;
    if (!session.open(panel->pid, panel->instanceId)) {
        setStatus(L"Channel unavailable.");
        return;
    }
    pfvr::ChannelResponse active{};
    if (!session.query(pfvr::channelGetActive, active)) {
        setStatus(L"Cannot read the active config.");
        return;
    }
    pfvr::FrcConfigV1 config = active.active.config;
    config.size = sizeof(config);
    config.expectedRevision = active.active.revision;
    const int index = static_cast<int>(SendMessageW(panel->radius, CB_GETCURSEL, 0, 0));
    if (index >= 0)
        config.radius = static_cast<std::uint32_t>(index + 1);
    pfvr::FrcValidationV1 validation{};
    std::uint32_t preview = 0;
    if (!session.beginPreview(config, validation, preview)) {
        wchar_t text[300]{};
        swprintf_s(text, L"Rejected: %ls", validation.reason);
        setStatus(text);
        return;
    }
    pfvr::FrcApplyV1 applied{};
    if (!session.apply(preview, applied)) {
        wchar_t text[300]{};
        swprintf_s(text, L"Apply failed: %ls", applied.reason);
        setStatus(text);
        return;
    }
    wchar_t text[160]{};
    swprintf_s(text, L"Applied revision %u", applied.revision);
    setStatus(text);
    refreshStatus();
}

void exportDiagnostics(std::uint32_t format) {
    if (!panel || !panel->selected) {
        setStatus(L"Select a running instance first.");
        return;
    }
    pfvr::ChannelSession session;
    if (!session.open(panel->pid, panel->instanceId)) {
        setStatus(L"Channel unavailable.");
        return;
    }
    pfvr::ChannelResponse response{};
    if (!session.exportDiagnostics(format, response)) {
        setStatus(L"Diagnostics export failed.");
        return;
    }
    wchar_t text[420]{};
    swprintf_s(text, L"Exported diagnostics to %ls", response.path);
    setStatus(text);
}

LRESULT CALLBACK panelProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CREATE: {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        const DWORD base = WS_CHILD | WS_VISIBLE;
        panel->window = hwnd;
        panel->list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                      base | WS_VSCROLL | LBS_NOTIFY, 12, 12, 300, 330, hwnd,
                                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(100)), instance,
                                      nullptr);
        CreateWindowExW(0, L"BUTTON", L"Refresh", base | BS_PUSHBUTTON, 12, 352, 100, 26, hwnd,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(101)), instance, nullptr);
        panel->status = CreateWindowExW(0, L"STATIC", L"", base | SS_LEFT | SS_NOPREFIX, 324, 12,
                                        400, 250, hwnd,
                                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(102)),
                                        instance, nullptr);
        CreateWindowExW(0, L"STATIC", L"Radius:", base, 324, 272, 60, 20, hwnd, nullptr, instance,
                        nullptr);
        panel->radius = CreateWindowExW(0, L"COMBOBOX", L"", base | CBS_DROPDOWNLIST, 384, 268, 70,
                                        120, hwnd,
                                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(103)),
                                        instance, nullptr);
        for (int value = 1; value <= 8; ++value) {
            wchar_t item[8]{};
            swprintf_s(item, L"%d", value);
            SendMessageW(panel->radius, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
        }
        CreateWindowExW(0, L"BUTTON", L"Apply radius", base | BS_PUSHBUTTON, 464, 268, 110, 26,
                        hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(104)), instance,
                        nullptr);
        CreateWindowExW(0, L"BUTTON", L"Export preset", base | BS_PUSHBUTTON, 324, 304, 120, 26,
                        hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(105)), instance,
                        nullptr);
        CreateWindowExW(0, L"BUTTON", L"Import preset", base | BS_PUSHBUTTON, 454, 304, 120, 26,
                        hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(106)), instance,
                        nullptr);
        CreateWindowExW(0, L"BUTTON", L"Export diag JSON", base | BS_PUSHBUTTON, 324, 340, 130,
                        26, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(107)), instance,
                        nullptr);
        CreateWindowExW(0, L"BUTTON", L"Export diag CSV", base | BS_PUSHBUTTON, 464, 340, 130, 26,
                        hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(108)), instance,
                        nullptr);
        panel->presetPath = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", panelPresetPath().c_str(), base | ES_AUTOHSCROLL, 324, 372,
            280, 24, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(109)), instance, nullptr);
        CreateWindowExW(0, L"BUTTON", L"Browse...", base | BS_PUSHBUTTON, 612, 370, 90, 26, hwnd,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(110)), instance, nullptr);
        SetTimer(hwnd, 1, 1000, nullptr);
        refreshInstances();
        refreshStatus();
        return 0;
    }
    case WM_TIMER:
        refreshInstances();
        refreshStatus();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wparam)) {
        case 100:
            if (HIWORD(wparam) == LBN_SELCHANGE)
                selectInstance();
            return 0;
        case 101:
            refreshInstances();
            return 0;
        case 104:
            applyRadius();
            return 0;
        case 105: {
            pfvr::SavedConfig config{};
            const std::wstring path = presetPathText();
            if (pfvr::loadSavedConfig(config) && pfvr::writePreset(path, config)) {
                wchar_t text[420]{};
                swprintf_s(text, L"Preset exported to %ls", path.c_str());
                setStatus(text);
            } else {
                setStatus(L"Preset export failed.");
            }
            return 0;
        }
        case 106: {
            const std::wstring path = presetPathText();
            setStatus(pfvr::importPreset(path)
                          ? L"Preset imported. It applies to the next launch."
                          : L"Invalid preset; the saved config was not changed.");
            return 0;
        }
        case 110: {
            wchar_t file[MAX_PATH]{};
            GetWindowTextW(panel->presetPath, file, MAX_PATH);
            OPENFILENAMEW dialog{};
            dialog.lStructSize = sizeof(dialog);
            dialog.hwndOwner = hwnd;
            dialog.lpstrFile = file;
            dialog.nMaxFile = MAX_PATH;
            dialog.lpstrFilter = L"Preset (*.bin)\0*.bin\0All files\0*.*\0";
            dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameW(&dialog))
                SetWindowTextW(panel->presetPath, file);
            return 0;
        }
        case 107:
            exportDiagnostics(0);
            return 0;
        case 108:
            exportDiagnostics(1);
            return 0;
        default:
            return 0;
        }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

int runPanel(bool selftest) {
    constexpr wchar_t className[] = L"PolarisFlowPanel";
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = panelProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    cls.lpszClassName = className;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return 1;
    panel = new PanelState;
    HWND window = CreateWindowExW(0, className, L"PolarisFlow panel", WS_OVERLAPPEDWINDOW, 80, 80,
                                  760, 470, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) {
        delete panel;
        panel = nullptr;
        return 1;
    }
    if (selftest) {
        bool ok = true;
        for (int id : {100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110})
            ok = ok && GetDlgItem(window, id) != nullptr;
        SendMessageW(window, WM_COMMAND, 101, 0);
        DestroyWindow(window);
        delete panel;
        panel = nullptr;
        std::puts(ok ? "panel window selftest PASS" : "panel window selftest FAIL");
        return ok ? 0 : 1;
    }
    ShowWindow(window, SW_SHOW);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    delete panel;
    panel = nullptr;
    return 0;
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    const std::wstring command = argc > 1 ? argv[1] : L"--list";
    const std::wstring argument = argc > 2 ? argv[2] : L"";
    if (command == L"--selftest")
        return selftest();
    if (command == L"--window")
        return runPanel(false);
    if (command == L"--window-selftest")
        return runPanel(true);
    if (command == L"--list") {
        const auto records = pfvr::listInstances();
        if (records.empty()) {
            std::puts("no instances");
            return 0;
        }
        for (const auto &record : records)
            std::wprintf(L"pid=%lu instance=%llx revision=%u alive=%ls\n", record.pid,
                         static_cast<unsigned long long>(record.instanceId), record.revision,
                         pfvr::processAlive(record.pid) ? L"yes" : L"no");
        return 0;
    }
    if (command == L"--prune") {
        const std::size_t removed = pfvr::pruneInstances();
        std::wprintf(L"pruned %llu stale instance(s)\n",
                     static_cast<unsigned long long>(removed));
        return 0;
    }
    if (command == L"--query") {
        if (argc < 4) {
            std::puts("usage: pf-panel --query <pid> <instanceIdHex>");
            return 2;
        }
        const std::uint32_t pid = static_cast<std::uint32_t>(_wtoi(argv[2]));
        const std::uint64_t instanceId = _wcstoui64(argv[3], nullptr, 16);
        pfvr::ChannelResponse active{};
        pfvr::ChannelResponse health{};
        pfvr::ChannelResponse osd{};
        if (!pfvr::channelQuery(pid, instanceId, pfvr::channelGetActive, active) ||
            !pfvr::channelQuery(pid, instanceId, pfvr::channelGetHealth, health) ||
            !pfvr::channelQuery(pid, instanceId, pfvr::channelGetOsd, osd)) {
            std::puts("channel unavailable (instance stopped or wrong id)");
            return 1;
        }
        std::wprintf(L"active: revision=%u enabled=%u radius=%u gpu=%u source=%u\n",
                     active.active.revision, active.active.config.enabled,
                     active.active.config.radius, active.active.config.gpu,
                     active.active.source);
        std::wprintf(L"health: fallback=%u failures=%u reason=%ls\n", health.health.fallbackActive,
                     health.health.synthesisFailures, health.health.reason);
        std::wprintf(L"osd: enabled=%u visible=%u hotkey=%ls\n", osd.osd.enabled, osd.osd.visible,
                     osd.osd.hotkey);
        return 0;
    }
    if (command == L"--set") {
        if (argc < 5) {
            std::puts("usage: pf-panel --set <pid> <instanceIdHex> radius=7[,enabled=1]");
            return 2;
        }
        const std::uint32_t pid = static_cast<std::uint32_t>(_wtoi(argv[2]));
        const std::uint64_t instanceId = _wcstoui64(argv[3], nullptr, 16);
        pfvr::ChannelSession session;
        if (!session.open(pid, instanceId)) {
            std::puts("channel unavailable");
            return 1;
        }
        pfvr::ChannelResponse active{};
        if (!session.query(pfvr::channelGetActive, active)) {
            std::puts("cannot read the active config");
            return 1;
        }
        pfvr::FrcConfigV1 config = active.active.config;
        config.size = sizeof(config);
        config.expectedRevision = active.active.revision;
        wchar_t pairs[128]{};
        wcsncpy_s(pairs, argv[4], _TRUNCATE);
        wchar_t *context = nullptr;
        for (wchar_t *pair = wcstok_s(pairs, L",", &context); pair;
             pair = wcstok_s(nullptr, L",", &context)) {
            wchar_t *equals = wcschr(pair, L'=');
            if (!equals)
                continue;
            *equals = 0;
            const int value = _wtoi(equals + 1);
            if (wcscmp(pair, L"radius") == 0)
                config.radius = static_cast<std::uint32_t>(value);
            else if (wcscmp(pair, L"enabled") == 0)
                config.enabled = value ? 1 : 0;
            else if (wcscmp(pair, L"gpu") == 0)
                config.gpu = value ? 1 : 0;
            else if (wcscmp(pair, L"mode") == 0)
                config.mode = static_cast<std::uint32_t>(value);
        }
        pfvr::FrcValidationV1 validation{};
        std::uint32_t preview = 0;
        if (!session.beginPreview(config, validation, preview)) {
            std::wprintf(L"rejected: %ls\n", validation.reason);
            return 1;
        }
        pfvr::FrcApplyV1 applied{};
        if (!session.apply(preview, applied)) {
            std::wprintf(L"apply failed: %ls\n", applied.reason);
            return 1;
        }
        std::wprintf(L"applied revision=%u\n", applied.revision);
        return 0;
    }
    if (command == L"--export") {
        if (argument.empty()) {
            std::puts("usage: pf-panel --export <preset-path>");
            return 2;
        }
        pfvr::SavedConfig config{};
        if (!pfvr::loadSavedConfig(config)) {
            std::puts("no saved config to export");
            return 1;
        }
        if (!pfvr::writePreset(argument, config)) {
            std::puts("preset write failed");
            return 1;
        }
        std::wprintf(L"exported preset to %ls\n", argument.c_str());
        return 0;
    }
    if (command == L"--import") {
        if (argument.empty()) {
            std::puts("usage: pf-panel --import <preset-path>");
            return 2;
        }
        if (!pfvr::importPreset(argument)) {
            std::puts("preset is invalid; the saved config was not changed");
            return 1;
        }
        std::wprintf(L"imported preset from %ls\n", argument.c_str());
        return 0;
    }
    std::puts("usage: pf-panel [--window|--list|--prune|--selftest|"
              "--query <pid> <id>|"
              "--set <pid> <id> radius=7|"
              "--export <path>|--import <path>]");
    return 2;
}
