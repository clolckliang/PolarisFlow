#pragma once
#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <string>

namespace pfvr {
// CP-01 persistence + CP-03 presets: fixed binary records written through a
// temp file and MoveFileEx, so a reader never sees a partial write.
constexpr std::uint32_t savedConfigMagic = 0x50464331; // PFC1
constexpr std::uint32_t presetMagic = 0x50465031;      // PFP1
struct SavedConfig {
    std::uint32_t magic = savedConfigMagic;
    std::uint32_t version = 1;
    std::uint32_t revision = 1;
    std::uint32_t enabled = 0;
    std::uint32_t mode = 0;
    std::uint32_t radius = 6;
    std::uint32_t gpu = 1;
};
struct PresetFile {
    std::uint32_t magic = presetMagic;
    std::uint32_t version = 1;
    SavedConfig config{};
};

inline bool validSavedConfig(const SavedConfig &value) {
    return value.magic == savedConfigMagic && value.version == 1 && value.enabled <= 1 &&
           value.mode <= 1 && value.radius >= 1 && value.radius <= 8 && value.gpu <= 1 &&
           value.revision != 0;
}

inline std::wstring savedConfigPath() {
    if (const wchar_t *overridePath = _wgetenv(L"POLARISFLOW_CONFIG_PATH");
        overridePath && *overridePath)
        return overridePath;
    wchar_t base[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH) > 1)
        return std::wstring(base) + L"\\PolarisFlow\\config.bin";
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    return std::wstring(temp) + L"PolarisFlow\\config.bin";
}

inline bool writeFileAtomic(const std::wstring &path, const void *data, std::size_t bytes) {
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        CreateDirectoryW(path.substr(0, slash).c_str(), nullptr);
    const std::wstring temporary = path + L".tmp";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, data, static_cast<DWORD>(bytes), &written, nullptr);
    FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok || written != bytes) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    return true;
}

inline bool readFileExact(const std::wstring &path, void *data, std::size_t bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD read = 0;
    const BOOL ok = ReadFile(file, data, static_cast<DWORD>(bytes), &read, nullptr);
    CloseHandle(file);
    return ok && read == bytes;
}

inline bool loadSavedConfig(SavedConfig &out) {
    SavedConfig value{};
    if (!readFileExact(savedConfigPath(), &value, sizeof(value)) || !validSavedConfig(value))
        return false;
    out = value;
    return true;
}

inline bool storeSavedConfig(const SavedConfig &value) {
    if (!validSavedConfig(value))
        return false;
    return writeFileAtomic(savedConfigPath(), &value, sizeof(value));
}

inline bool writePreset(const std::wstring &path, const SavedConfig &config) {
    if (!validSavedConfig(config))
        return false;
    PresetFile preset{};
    preset.magic = presetMagic;
    preset.version = 1;
    preset.config = config;
    return writeFileAtomic(path, &preset, sizeof(preset));
}

inline bool readPreset(const std::wstring &path, SavedConfig &out) {
    PresetFile preset{};
    if (!readFileExact(path, &preset, sizeof(preset)) || preset.magic != presetMagic ||
        preset.version != 1 || !validSavedConfig(preset.config))
        return false;
    out = preset.config;
    return true;
}

// Import is atomic at the destination: only a fully valid preset is written.
inline bool importPreset(const std::wstring &path) {
    SavedConfig config{};
    if (!readPreset(path, config))
        return false;
    return storeSavedConfig(config);
}
} // namespace pfvr
