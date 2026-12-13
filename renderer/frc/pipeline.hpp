#pragma once
#include "frc/schedule.hpp"
#include "polaris/flow.hpp"
#include <cstdint>
#include <functional>

namespace polaris::frc {
using Emit = std::function<void(const Slot &, View)>;

// Streaming wrapper around Pair. Frames arrive in source order; every output frame a
// player should see is handed to the sink with its timestamp. No DirectShow here, so
// the same code runs inside the filter and inside the tests.
class Pipeline {
  public:
    Pipeline(Size size, Rate source, Rate target, Mode mode, int radius, Matcher &matcher);

    void reset();
    void push(View frame, const Emit &emit);
    void end(const Emit &emit);

    void setPassthrough(bool on) { passthrough_ = on; }
    bool passthrough() const { return passthrough_; }
    std::uint64_t emitted() const { return emitted_; }
    const polaris::PairStats &lastStats() const { return stats_; }

  private:
    void deliver(const Pair &pair, const Slot &slot, const Emit &emit);

    Size size_;
    Rate source_, target_;
    Mode mode_;
    int radius_;
    Matcher &matcher_;
    Schedule schedule_;
    Frame previous_, current_;
    std::uint64_t index_ = 0;
    std::uint64_t emitted_ = 0;
    bool started_ = false;
    bool passthrough_ = false;
    polaris::PairStats stats_{};
};
} // namespace polaris::frc
