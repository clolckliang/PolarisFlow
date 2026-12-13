#pragma once
#include "cadence.hpp"
#include <unknwn.h>
#include <windows.h>

namespace pfvr {
inline constexpr GUID probeId = {
    0x282a4171, 0xac27, 0x4d96, {0x81, 0x75, 0x97, 0x29, 0xb2, 0x41, 0xe7, 0x63}};
struct IProbe : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE ReadTimeline(Snapshot *result) = 0;
};

// The Edition overlay owns one observer per filter. Disabled unless explicitly requested.
class Observer {
    SRWLOCK lock = SRWLOCK_INIT;
    Timeline timeline;
    bool enabled = false;

  public:
    Observer() {
        wchar_t flag[2]{};
        enabled = GetEnvironmentVariableW(L"POLARISFLOW_PTS", flag, 2) == 1 && flag[0] == L'1';
    }
    void reset() {
        if (!enabled)
            return;
        AcquireSRWLockExclusive(&lock);
        timeline.reset();
        ReleaseSRWLockExclusive(&lock);
    }
    template <class Sample> void observe(Sample *sample) {
        if (!enabled || !sample)
            return;
        LONGLONG start = 0, stop = 0;
        const auto timed = SUCCEEDED(sample->GetTime(&start, &stop));
        const auto discontinuity = sample->IsDiscontinuity() == S_OK;
        AcquireSRWLockExclusive(&lock);
        timeline.push(timed ? start : -1, discontinuity);
        ReleaseSRWLockExclusive(&lock);
    }
    HRESULT read(Snapshot *out) {
        if (!out)
            return E_POINTER;
        AcquireSRWLockShared(&lock);
        *out = timeline.get();
        ReleaseSRWLockShared(&lock);
        return enabled ? S_OK : S_FALSE;
    }
};
} // namespace pfvr
