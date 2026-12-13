#pragma once
#include "polaris/flow.hpp"
#include <cstdint>
#include <vector>

namespace polaris::frc {
// One frame on the output timeline. `phase` is 0 for a copy of `left` and in (0,1)
// when the frame has to be generated between `left` and `left + 1`.
struct Slot {
    std::uint64_t index = 0;   // output frame number since reset
    std::uint64_t left = 0;    // source frame the slot starts from
    double phase = 0.0;        // position between left and left + 1
    std::int64_t stamp = 0;    // 100 ns units on the target timeline
    bool tail = false;         // stream ended, hold `left` instead of synthesizing
};

// Turns a stream of input frames into output slots. Deliberately free of
// DirectShow so the schedule can be exercised without a filter graph.
class Schedule {
  public:
    Schedule(Rate source, Rate target);
    void reset();
    // Slots that become computable once source frame `frame` (0-based) arrives.
    void push(std::uint64_t frame, std::vector<Slot> &out);
    // Slots that still fit the last frame when the stream ends.
    void end(std::uint64_t last, std::vector<Slot> &out);

  private:
    bool pending() const { return hasPending_; }
    void take(std::vector<Slot> &out, bool tail);

    Rate source_, target_;
    Cadence clock_;
    Sample sample_{};
    bool hasPending_ = false;
    std::uint64_t next_ = 0;
};

// 100 ns units for output frame `index` at `rate`. Rounds to the nearest tick.
std::int64_t stampAt(std::uint64_t index, Rate rate);
} // namespace polaris::frc
