#pragma once
#include "mpc-vr/Source/Mfg/AutoCadence.h"
#include <cstdint>

namespace pfvr {
// Source observations only. Slots are a simulation at 60 Hz, never submitted to the display.
struct Snapshot {
    std::uint64_t samples = 0, intervals = 0, slots = 0;
    std::int64_t previous = -1, epoch = -1;
};
class Timeline {
    Snapshot state;

  public:
    void reset() { state = {}; }
    void push(std::int64_t pts, bool discontinuity) {
        if (discontinuity || pts < 0 || pts <= state.previous ||
            (state.previous >= 0 && pts - state.previous > 2500000))
            reset();
        if (pts < 0)
            return;
        if (state.previous < 0) {
            state.epoch = pts;
        } else {
            state.slots += mfg::AutoDisplaySlots(state.previous, pts, state.epoch, 60.0);
            ++state.intervals;
        }
        state.previous = pts;
        ++state.samples;
    }
    Snapshot get() const { return state; }
};
} // namespace pfvr
