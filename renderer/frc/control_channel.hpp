#pragma once
#include "frc/filter.hpp"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>

namespace pfvr {
// CP-03 read-only channel. One named pipe per running instance:
//   \\.\pipe\PolarisFlow-<pid>-<instanceId>
// Requests are fixed-size; the server answers by calling the filter's
// GetActive/GetHealth/GetOsdState. Nothing here can change playback state.
constexpr std::uint32_t channelMagic = 0x50464350; // PFCP
constexpr std::uint32_t channelVersion = 1;
enum ChannelCommand : std::uint32_t {
    channelGetActive = 1,
    channelGetHealth = 2,
    channelGetOsd = 3,
};
struct ChannelRequest {
    std::uint32_t magic = channelMagic;
    std::uint32_t version = channelVersion;
    std::uint32_t command = 0;
    std::uint32_t reserved = 0;
};
struct ChannelResponse {
    std::uint32_t magic = channelMagic;
    std::uint32_t version = channelVersion;
    std::uint32_t command = 0;
    std::uint32_t status = 1; // 0 = ok
    FrcActiveV1 active{};
    FrcHealthV1 health{};
    FrcOsdStateV1 osd{};
};

inline std::wstring channelName(std::uint32_t pid, std::uint64_t instanceId) {
    wchar_t buffer[96]{};
    swprintf_s(buffer, L"\\\\.\\pipe\\PolarisFlow-%lu-%llx", pid,
               static_cast<unsigned long long>(instanceId));
    return buffer;
}

inline bool channelQuery(std::uint32_t pid, std::uint64_t instanceId, std::uint32_t command,
                         ChannelResponse &response) {
    const std::wstring name = channelName(pid, instanceId);
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 50; ++attempt) {
        pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                           nullptr);
        if (pipe != INVALID_HANDLE_VALUE)
            break;
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY)
            return false;
        Sleep(10);
    }
    if (pipe == INVALID_HANDLE_VALUE)
        return false;
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
    ChannelRequest request{};
    request.command = command;
    DWORD written = 0;
    const BOOL wrote = WriteFile(pipe, &request, sizeof(request), &written, nullptr);
    ChannelResponse result{};
    DWORD read = 0;
    const BOOL got = wrote && written == sizeof(request)
                         ? ReadFile(pipe, &result, sizeof(result), &read, nullptr)
                         : FALSE;
    CloseHandle(pipe);
    if (!got || read != sizeof(result) || result.magic != channelMagic ||
        result.version != channelVersion || result.command != command)
        return false;
    response = result;
    return true;
}

class ChannelServer {
  public:
    ~ChannelServer() { stop(); }

    bool start(std::uint32_t pid, std::uint64_t instanceId,
               std::function<void(std::uint32_t, ChannelResponse &)> handler) {
        stop();
        name_ = channelName(pid, instanceId);
        handler_ = std::move(handler);
        stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stopEvent_)
            return false;
        thread_ = CreateThread(nullptr, 0, entry, this, 0, nullptr);
        if (!thread_) {
            CloseHandle(stopEvent_);
            stopEvent_ = nullptr;
            return false;
        }
        return true;
    }

    void stop() {
        if (!thread_)
            return;
        SetEvent(stopEvent_);
        // Connect a throwaway client so a blocked ConnectNamedPipe returns.
        for (int attempt = 0; attempt < 50; ++attempt) {
            HANDLE probe = CreateFileW(name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                       OPEN_EXISTING, 0, nullptr);
            if (probe != INVALID_HANDLE_VALUE) {
                CloseHandle(probe);
                break;
            }
            Sleep(10);
        }
        WaitForSingleObject(thread_, 3000);
        CloseHandle(thread_);
        thread_ = nullptr;
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }

    bool running() const { return thread_ != nullptr; }

  private:
    static DWORD WINAPI entry(void *self) {
        static_cast<ChannelServer *>(self)->run();
        return 0;
    }

    void run() {
        for (;;) {
            HANDLE pipe = CreateNamedPipeW(
                name_.c_str(), PIPE_ACCESS_DUPLEX,
                PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1, sizeof(ChannelResponse),
                sizeof(ChannelRequest), 0, nullptr);
            if (pipe == INVALID_HANDLE_VALUE)
                return;
            const BOOL connected =
                ConnectNamedPipe(pipe, nullptr)
                    ? TRUE
                    : GetLastError() == ERROR_PIPE_CONNECTED;
            if (WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0) {
                DisconnectNamedPipe(pipe);
                CloseHandle(pipe);
                return;
            }
            if (!connected) {
                CloseHandle(pipe);
                continue;
            }
            ChannelRequest request{};
            DWORD read = 0;
            ChannelResponse response{};
            if (ReadFile(pipe, &request, sizeof(request), &read, nullptr) &&
                read == sizeof(request) && request.magic == channelMagic &&
                request.version == channelVersion) {
                response.command = request.command;
                response.status = 0;
                if (handler_)
                    handler_(request.command, response);
            } else {
                response.command = request.command;
                response.status = 1;
            }
            DWORD written = 0;
            WriteFile(pipe, &response, sizeof(response), &written, nullptr);
            FlushFileBuffers(pipe);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
        }
    }

    HANDLE thread_ = nullptr;
    HANDLE stopEvent_ = nullptr;
    std::wstring name_;
    std::function<void(std::uint32_t, ChannelResponse &)> handler_;
};
} // namespace pfvr
