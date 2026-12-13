// CP-03 control panel (minimal): list/prune instances and import/export
// presets. The interactive panel and the per-instance channel come later.
#include "frc/instance_registry.hpp"
#include "frc/saved_config.hpp"
#include "frc/control_channel.hpp"

#include <cstdio>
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

int wmain(int argc, wchar_t **argv) {
    const std::wstring command = argc > 1 ? argv[1] : L"--list";
    const std::wstring argument = argc > 2 ? argv[2] : L"";
    if (command == L"--selftest")
        return selftest();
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
    std::puts("usage: pf-panel [--list|--prune|--selftest|--query <pid> <id>|"
              "--set <pid> <id> radius=7|"
              "--export <path>|--import <path>]");
    return 2;
}
