#include "polaris/stream.hpp"
#include <algorithm>
#include <cstring>
#include <optional>
#include <stdexcept>

namespace polaris {
namespace {
constexpr Tick gapLimit = 1000000; // 100 ms. Never fill an unbounded gap after a seek.
constexpr Tick stampLimit = Tick(1) << 60;
constexpr Tick tolerance = 2; // upstream can truncate while we round to nearest tick
} // namespace
int Surface::bytes() const {
    visible.pixels();
    if (pitch < visible.width || rows < visible.height || pitch > 16384 || rows > 16384 ||
        pitch % 2 || rows % 2)
        throw std::invalid_argument("bad surface layout");
    return pitch * rows * 3 / 2;
}
Frame Surface::pack(View src) const {
    if (src.size() < std::size_t(bytes()))
        throw std::invalid_argument("short NV12 surface");
    Frame packed(visible.bytes());
    for (int row = 0; row < visible.height * 3 / 2; ++row) {
        int from = row < visible.height ? row : rows + row - visible.height;
        std::memcpy(packed.data() + row * visible.width, src.data() + from * pitch, visible.width);
    }
    return packed;
}
void Surface::write(View packed, std::span<Byte> dst) const {
    if (dst.size() < std::size_t(bytes()) || packed.size() != std::size_t(visible.bytes()))
        throw std::invalid_argument("short NV12 output");
    if (pitch == visible.width && rows == visible.height) {
        std::memcpy(dst.data(), packed.data(), packed.size());
        return;
    }
    for (int row = 0; row < rows * 3 / 2; ++row) {
        auto line = dst.data() + row * pitch;
        bool y = row < rows;
        int from = y ? row : visible.height + row - rows;
        int used = (y ? row < visible.height : row - rows < visible.height / 2) ? visible.width : 0;
        if (used)
            std::memcpy(line, packed.data() + from * visible.width, used);
        std::memset(line + used, y ? 16 : 128, pitch - used);
    }
}
Stream::Stream(Size size, Matcher &matcher, Mode mode, Rate rate)
    : size_(size), matcher_(matcher), mode_(mode), period_(10000000LL * rate.den),
      divisor_(rate.num) {
    size.pixels();
    if (!((rate.num == 60 && rate.den == 1) || (rate.num == 60000 && rate.den == 1001)))
        throw std::invalid_argument("expected 60 or 60000/1001");
}
void Stream::reset() {
    last_.clear();
    previous_ = end_ = next_ = 0;
    remainder_ = divisor_ / 2;
    // Preserve counters and latch a backend failure for this stream's lifetime.
}
Tick Stream::advance() {
    remainder_ += period_;
    next_ += remainder_ / divisor_;
    remainder_ %= divisor_;
    return next_;
}
bool Stream::emit(const Sink &sink, Delivery d) {
    if (!sink(d)) {
        reset();
        return false;
    }
    if (d.kind == Kind::Generated)
        ++stats_.generated;
    else if (d.kind == Kind::Original)
        ++stats_.originals;
    else
        ++stats_.held;
    return true;
}
bool Stream::push(Frame current, Tick start, Tick stop, bool discontinuity, const Sink &sink) {
    if (current.size() != std::size_t(size_.bytes()) || start < 0 || start > stampLimit ||
        stop <= start || stop - start > gapLimit) {
        reset();
        throw std::invalid_argument("bad stream sample");
    }
    if (failed_)
        return emit(sink, {current, start, stop, Kind::Original, discontinuity});
    const Tick distance = start - previous_;
    if (discontinuity || last_.empty() || distance < period_ / divisor_ - tolerance ||
        distance > gapLimit) {
        reset();
        next_ = start;
        // Present the first source without waiting for a future frame (paused preroll).
        if (!emit(sink, {current, start, advance(), Kind::Original, true}))
            return false;
    } else {
        std::optional<Pair> pair;
        while (next_ <= start + tolerance) {
            Tick slot = next_;
            Tick until = advance();
            if (slot >= start - tolerance) {
                if (!emit(sink, {current, slot, until, Kind::Original, false}))
                    return false;
                continue;
            }
            Frame result;
            try {
                if (!pair) {
                    pair.emplace(size_, last_, current, matcher_, mode_ == Mode::Pyramid ? 16 : 4,
                                 mode_);
                    if (pair->cut())
                        ++stats_.cuts;
                }
                if (!pair->cut())
                    result = pair->render(double(slot - previous_) / double(distance));
            } catch (const std::exception &) {
                // Never retry failed hardware on every incoming sample.
                failed_ = true;
                ++stats_.failures;
                reset();
                return emit(sink, {current, start, stop, Kind::Original, true});
            }
            if (pair->cut()) {
                if (!emit(sink, {last_, slot, until, Kind::Held, false}))
                    return false;
            } else if (!emit(sink, {result, slot, until, Kind::Generated, false}))
                return false;
        }
    }
    last_ = std::move(current);
    previous_ = start;
    end_ = stop;
    return true;
}
bool Stream::finish(const Sink &sink) {
    while (!last_.empty() && next_ + tolerance < end_) {
        Tick slot = next_, until = std::min(advance(), end_);
        if (!emit(sink, {last_, slot, until, Kind::Held, false}))
            return false;
    }
    reset();
    return true;
}
} // namespace polaris
