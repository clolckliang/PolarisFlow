#pragma once
#include "frc/filter.hpp"

#include <cwchar>
#include <cstdio>
#include <windows.h>

namespace pfvr {
// Four short lines for the resident OSD. Unknown values are printed as an
// em dash, never as zero, so the panel cannot claim a measurement it lacks.
struct OsdText {
    wchar_t lines[4][176]{};
};

inline double osdRate(int num, int den) {
    return den ? double(num) / double(den) : 0.0;
}

inline const wchar_t *osdFormat(std::uint32_t bits) {
    switch (bits) {
    case 8: return L"NV12";
    case 10: return L"P010";
    case 16: return L"P016";
    default: return L"-";
    }
}

inline const wchar_t *osdPath(std::uint32_t path, bool valid) {
    if (!valid)
        return L"-";
    switch (path) {
    case frcPathInterpolated: return L"interp";
    case frcPathTenBitPassthrough: return L"10-bit pass";
    case frcPathPassthrough: return L"pass";
    default: return L"-";
    }
}

inline unsigned osdDisplayHz() {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode))
        return mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 0;
    return 0;
}

inline void formatOsd(const FrcSnapshotV1 &snapshot, const FrcCounters &counters,
                      unsigned displayHz, OsdText &out) {
    const bool pathValid = (snapshot.valid & frcValidPath) != 0;
    const bool lateValid = (snapshot.valid & frcValidLate) != 0;
    const bool rendererValid = (snapshot.valid & frcValidRenderer) != 0;
    const wchar_t *backend = counters.backend[0] ? counters.backend : L"-";

    swprintf_s(out.lines[0], L"PF %ux%u %ls %ls  %.3f->%.3f  %ls", snapshot.width,
               snapshot.height, osdFormat(snapshot.bits), osdPath(snapshot.path, pathValid),
               osdRate(static_cast<int>(snapshot.sourceNum), static_cast<int>(snapshot.sourceDen)),
               osdRate(static_cast<int>(snapshot.targetNum), static_cast<int>(snapshot.targetDen)),
               backend);
    if (rendererValid && displayHz)
        swprintf_s(out.lines[1], L"in %llu  out %llu  rejected %llu  drawn %llu  display %u Hz",
                   static_cast<unsigned long long>(snapshot.framesIn),
                   static_cast<unsigned long long>(snapshot.framesOut),
                   static_cast<unsigned long long>(snapshot.rejected),
                   static_cast<unsigned long long>(snapshot.framesDrawn), displayHz);
    else if (rendererValid)
        swprintf_s(out.lines[1], L"in %llu  out %llu  rejected %llu  drawn %llu  display -",
                   static_cast<unsigned long long>(snapshot.framesIn),
                   static_cast<unsigned long long>(snapshot.framesOut),
                   static_cast<unsigned long long>(snapshot.rejected),
                   static_cast<unsigned long long>(snapshot.framesDrawn));
    else if (displayHz)
        swprintf_s(out.lines[1], L"in %llu  out %llu  rejected %llu  drawn -  display %u Hz",
                   static_cast<unsigned long long>(snapshot.framesIn),
                   static_cast<unsigned long long>(snapshot.framesOut),
                   static_cast<unsigned long long>(snapshot.rejected), displayHz);
    else
        swprintf_s(out.lines[1], L"in %llu  out %llu  rejected %llu  drawn -  display -",
                   static_cast<unsigned long long>(snapshot.framesIn),
                   static_cast<unsigned long long>(snapshot.framesOut),
                   static_cast<unsigned long long>(snapshot.rejected));

    if (lateValid)
        swprintf_s(out.lines[2], L"late last %.1f ms  max %.1f ms  samples %llu",
                   double(snapshot.lateLastUs) / 1000.0, double(snapshot.lateMaxUs) / 1000.0,
                   static_cast<unsigned long long>(snapshot.lateSamples));
    else
        swprintf_s(out.lines[2], L"late -  max -  samples -");

    swprintf_s(out.lines[3], L"A/V -  radius %u  stride %u  %ls", snapshot.radius,
               snapshot.stride, backend);
}
} // namespace pfvr

