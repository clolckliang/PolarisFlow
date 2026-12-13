#pragma once
#include "flow.hpp"
#include <functional>

namespace polaris {
// DirectShow REFERENCE_TIME, relative to the start of this segment.
using Tick = std::int64_t;
struct Surface {
    Size visible;
    int pitch, rows;
    int bytes() const;
    Frame pack(View src) const;
    void write(View packed, std::span<Byte> dst) const;
};
enum class Kind { Original, Generated, Held };
struct Delivery {
    View frame;
    Tick start, stop;
    Kind kind;
    bool discontinuity;
};
using Sink = std::function<bool(const Delivery &)>;
struct Counters {
    std::uint64_t originals = 0, generated = 0, held = 0, cuts = 0, failures = 0;
};

// Single producer, synchronous sink. Owns the previous picture, never the decoder sample.
// Matcher must outlive Stream. A failed sink stops delivery immediately.
class Stream {
  public:
    Stream(Size, Matcher &, Mode, Rate target = {60, 1});
    bool push(Frame current, Tick start, Tick stop, bool discontinuity, const Sink &);
    bool finish(const Sink &);
    void reset();
    bool failed() const { return failed_; }
    Counters counts() const { return stats_; }

  private:
    Size size_;
    Matcher &matcher_;
    Mode mode_;
    Tick period_, divisor_, remainder_ = 0, next_ = 0, previous_ = 0, end_ = 0;
    Frame last_;
    Counters stats_;
    bool failed_ = false;
    Tick advance();
    bool emit(const Sink &, Delivery);
};
} // namespace polaris
