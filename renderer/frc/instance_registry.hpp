#pragma once
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace pfvr {
// CP-03: one small file per running filter instance. The file is a fixed
// record (magic/version), written through a temp file and MoveFileEx so a
// reader never sees a torn record. Instance directories are overridable for
// tests via POLARISFLOW_INSTANCE_DIR.
constexpr std::uint32_t instanceMagic = 0x50464931; // PFI1
constexpr std::uint32_t instanceVersion = 1;
struct InstanceRecord {
    std::uint32_t magic = instanceMagic;
    std::uint32_t version = instanceVersion;
    std::uint32_t pid = 0;
    std::uint32_t revision = 0;
    std::uint64_t instanceId = 0;
    std::uint64_t qpcMs = 0;
};

inline std::wstring instanceDir() {
    if (const wchar_t *overrideDir = _wgetenv(L"POLARISFLOW_INSTANCE_DIR");
        overrideDir && *overrideDir)
        return overrideDir;
    wchar_t base[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH) > 1)
        return std::wstring(base) + L"\\PolarisFlow\\instances";
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    return std::wstring(temp) + L"PolarisFlow\\instances";
}

inline std::wstring instancePath(const InstanceRecord &record) {
    wchar_t name[64]{};
    swprintf_s(name, L"\\%lu-%llx.bin", record.pid,
               static_cast<unsigned long long>(record.instanceId));
    return instanceDir() + name;
}

inline bool ensureInstanceDir() {
    const std::wstring dir = instanceDir();
    const std::size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        CreateDirectoryW(dir.substr(0, slash).c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    return GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline bool writeInstance(const InstanceRecord &record) {
    if (!ensureInstanceDir())
        return false;
    const std::wstring path = instancePath(record);
    const std::wstring temporary = path + L".tmp";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, &record, sizeof(record), &written, nullptr);
    FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok || written != sizeof(record)) {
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

inline bool removeInstance(std::uint32_t pid, std::uint64_t instanceId) {
    InstanceRecord record{};
    record.pid = pid;
    record.instanceId = instanceId;
    return DeleteFileW(instancePath(record).c_str()) != FALSE;
}

inline bool readInstanceFile(const std::wstring &path, InstanceRecord &out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD read = 0;
    const BOOL ok = ReadFile(file, &out, sizeof(out), &read, nullptr);
    CloseHandle(file);
    return ok && read == sizeof(out) && out.magic == instanceMagic &&
           out.version == instanceVersion && out.pid != 0;
}

inline bool processAlive(std::uint32_t pid) {
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false;
    const DWORD state = WaitForSingleObject(process, 0);
    CloseHandle(process);
    return state == WAIT_TIMEOUT;
}

inline std::vector<InstanceRecord> listInstances() {
    std::vector<InstanceRecord> records;
    const std::wstring dir = instanceDir();
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((dir + L"\\*.bin").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return records;
    do {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        InstanceRecord record{};
        if (readInstanceFile(dir + L"\\" + data.cFileName, record))
            records.push_back(record);
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return records;
}

// Remove records whose process is gone; returns the removed count.
inline std::size_t pruneInstances() {
    std::size_t removed = 0;
    for (const InstanceRecord &record : listInstances()) {
        if (!processAlive(record.pid) && removeInstance(record.pid, record.instanceId))
            ++removed;
    }
    return removed;
}
} // namespace pfvr
