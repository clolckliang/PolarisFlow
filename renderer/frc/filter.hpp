#pragma once
#include <cstdint>
#include <dshow.h>

namespace pfvr {
// Snapshot shown by the property page and returned by IFrcStatus.
struct FrcCounters {
    std::uint64_t framesIn = 0;
    std::uint64_t framesOut = 0;
    std::uint64_t dropped = 0;
    int sourceNum = 0, sourceDen = 1;
    int targetNum = 0, targetDen = 1;
    int interpolation = 0; // 1 when POLARISFLOW_FRC=1 enabled synthesis
    int accelerated = 0;   // 1 when the Vulkan backend is in use
    wchar_t backend[96] = L"cpu";
};

inline constexpr GUID frcStatusId = {
    0x8d51c2a4, 0x0b7f, 0x4e63, {0x9a, 0x0c, 0x37, 0x52, 0x6f, 0xb1, 0x28, 0xc4}};
struct IFrcStatus : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Read(FrcCounters *out) = 0;
};

// Creates the frame interpolation filter. The caller owns the returned reference.
HRESULT createFilter(REFIID iid, void **out);
// Creates the read-only property page. The caller owns the returned reference.
HRESULT createPage(REFIID iid, void **out);
// Number of filter and pin objects still alive; used by DllCanUnloadNow.
long liveObjects();
} // namespace pfvr
