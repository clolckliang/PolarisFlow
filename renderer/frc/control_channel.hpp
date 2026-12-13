#pragma once
#include "frc/filter.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pfvr {
// CP-03 local channel. One named pipe per running instance:
//   \\.\pipe\PolarisFlow-<pid>-<instanceId>
// Read commands query GetActive/GetHealth/GetOsdState. Write commands expose
// the same transaction as IFrcControl (BeginPreview/Apply/Cancel); previews
// created on a connection are cancelled when that connection closes.
constexpr std::uint32_t channelMagic = 0x50464350; // PFCP
constexpr std::uint32_t channelVersion = 4;
enum ChannelCommand : std::uint32_t {
    channelGetActive = 1,
    channelGetHealth = 2,
    channelGetOsd = 3,
    channelBeginPreview = 4,
    channelApply = 5,
    channelCancel = 6,
    channelGetDiag = 7,
    channelExportDiag = 8,
    channelGetAlgo = 9,
};
struct ChannelRequest {
    std::uint32_t magic = channelMagic;
    std::uint32_t version = channelVersion;
    std::uint32_t command = 0;
    std::uint32_t previewId = 0;
    std::uint32_t expectedRevision = 0;
    std::uint32_t enabled = 0;
    std::uint32_t mode = 0;
    std::uint32_t radius = 0;
    std::uint32_t gpu = 0;
    std::uint32_t format = 0; // 0 JSON, 1 CSV for channelExportDiag
};
struct ChannelResponse {
    std::uint32_t magic = channelMagic;
    std::uint32_t version = channelVersion;
    std::uint32_t command = 0;
    std::uint32_t status = 1; // 0 = ok
    std::uint32_t previewId = 0;
    std::uint32_t segments = 0;
    std::uint32_t records = 0;
    FrcActiveV1 active{};
    FrcHealthV1 health{};
    FrcOsdStateV1 osd{};
    FrcValidationV1 validation{};
    FrcApplyV1 apply{};
    FrcAlgoSnapshotV1 algo{};
    wchar_t path[260] = L"";
};

inline std::wstring channelName(std::uint32_t pid, std::uint64_t instanceId) {
    wchar_t buffer[96]{};
    swprintf_s(buffer, L"\\\\.\\pipe\\PolarisFlow-%lu-%llx", pid,
               static_cast<unsigned long long>(instanceId));
    return buffer;
}

class ChannelSession {
  public:
    ~ChannelSession() { close(); }

    bool open(std::uint32_t pid, std::uint64_t instanceId) {
        close();
        const std::wstring name = channelName(pid, instanceId);
        for (int attempt = 0; attempt < 50; ++attempt) {
            pipe_ = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                OPEN_EXISTING, 0, nullptr);
            if (pipe_ != INVALID_HANDLE_VALUE)
                break;
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY)
                return false;
            Sleep(10);
        }
        if (pipe_ == INVALID_HANDLE_VALUE)
            return false;
        DWORD mode = PIPE_READMODE_MESSAGE;
        SetNamedPipeHandleState(pipe_, &mode, nullptr, nullptr);
        return true;
    }

    void close() {
        if (pipe_ != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
    }

    bool call(const ChannelRequest &request, ChannelResponse &response) {
        if (pipe_ == INVALID_HANDLE_VALUE)
            return false;
        DWORD written = 0;
        if (!WriteFile(pipe_, &request, sizeof(request), &written, nullptr) ||
            written != sizeof(request))
            return false;
        ChannelResponse result{};
        DWORD read = 0;
        if (!ReadFile(pipe_, &result, sizeof(result), &read, nullptr) || read != sizeof(result) ||
            result.magic != channelMagic || result.version != channelVersion ||
            result.command != request.command)
            return false;
        response = result;
        return true;
    }

    bool query(std::uint32_t command, ChannelResponse &response) {
        ChannelRequest request{};
        request.command = command;
        return call(request, response);
    }

    bool beginPreview(const FrcConfigV1 &config, FrcValidationV1 &validation,
                      std::uint32_t &previewId) {
        ChannelRequest request{};
        request.command = channelBeginPreview;
        request.expectedRevision = config.expectedRevision;
        request.enabled = config.enabled;
        request.mode = config.mode;
        request.radius = config.radius;
        request.gpu = config.gpu;
        ChannelResponse response{};
        if (!call(request, response))
            return false;
        validation = response.validation;
        previewId = response.previewId;
        return response.status == 0;
    }

    bool apply(std::uint32_t previewId, FrcApplyV1 &apply) {
        ChannelRequest request{};
        request.command = channelApply;
        request.previewId = previewId;
        ChannelResponse response{};
        if (!call(request, response))
            return false;
        apply = response.apply;
        return response.status == 0;
    }

    bool cancel(std::uint32_t previewId) {
        ChannelRequest request{};
        request.command = channelCancel;
        request.previewId = previewId;
        ChannelResponse response{};
        return call(request, response) && response.status == 0;
    }

    bool diagnostics(ChannelResponse &response) {
        return query(channelGetDiag, response) && response.status == 0;
    }

    bool exportDiagnostics(std::uint32_t format, ChannelResponse &response) {
        ChannelRequest request{};
        request.command = channelExportDiag;
        request.format = format;
        return call(request, response) && response.status == 0;
    }

  private:
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
};

inline bool channelQuery(std::uint32_t pid, std::uint64_t instanceId, std::uint32_t command,
                         ChannelResponse &response) {
    ChannelSession session;
    if (!session.open(pid, instanceId))
        return false;
    return session.query(command, response);
}

inline bool channelExportDiagnostics(std::uint32_t pid, std::uint64_t instanceId,
                                     std::uint32_t format, ChannelResponse &response) {
    ChannelSession session;
    if (!session.open(pid, instanceId))
        return false;
    return session.exportDiagnostics(format, response);
}

class ChannelServer {
  public:
    ~ChannelServer() { stop(); }

    using Handler = std::function<void(const ChannelRequest &, ChannelResponse &)>;

    bool start(std::uint32_t pid, std::uint64_t instanceId, Handler handler,
               std::function<void(std::uint32_t)> cancel) {
        stop();
        name_ = channelName(pid, instanceId);
        handler_ = std::move(handler);
        cancel_ = std::move(cancel);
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
        CancelSynchronousIo(thread_);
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
            const BOOL connected = ConnectNamedPipe(pipe, nullptr)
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
            std::vector<std::uint32_t> previews;
            for (;;) {
                ChannelRequest request{};
                DWORD read = 0;
                if (!ReadFile(pipe, &request, sizeof(request), &read, nullptr) ||
                    read != sizeof(request))
                    break;
                ChannelResponse response{};
                response.command = request.command;
                response.status = 1;
                if (request.magic == channelMagic && request.version == channelVersion) {
                    response.status = 0;
                    try {
                        if (handler_)
                            handler_(request, response);
                    } catch (...) {
                        response.status = 1;
                    }
                    if (request.command == channelBeginPreview && response.status == 0 &&
                        response.previewId)
                        previews.push_back(response.previewId);
                    else if ((request.command == channelApply ||
                              request.command == channelCancel) &&
                             response.status == 0) {
                        for (auto it = previews.begin(); it != previews.end(); ++it) {
                            if (*it == request.previewId) {
                                previews.erase(it);
                                break;
                            }
                        }
                    }
                }
                DWORD written = 0;
                WriteFile(pipe, &response, sizeof(response), &written, nullptr);
                FlushFileBuffers(pipe);
                if (WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0)
                    break;
            }
            // A disconnected client must not leave uncommitted previews behind.
            for (std::uint32_t preview : previews) {
                try {
                    if (cancel_)
                        cancel_(preview);
                } catch (...) {
                }
            }
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            if (WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0)
                return;
        }
    }

    HANDLE thread_ = nullptr;
    HANDLE stopEvent_ = nullptr;
    std::wstring name_;
    Handler handler_;
    std::function<void(std::uint32_t)> cancel_;
};
} // namespace pfvr
