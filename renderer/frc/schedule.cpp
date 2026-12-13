#include "frc/schedule.hpp"
#include <stdexcept>

namespace polaris::frc {
std::int64_t stampAt(std::uint64_t index, Rate rate) {
    if (rate.num <= 0 || rate.den <= 0)
        throw std::invalid_argument("invalid rate");
    // index * 1e7 * den / num, rounded. Reject rather than wrap on absurd streams.
    const std::int64_t den = std::int64_t(10000000) * rate.den;
    if (index > std::uint64_t(9223372036854775807LL / den))
        throw std::overflow_error("timestamp range");
    const std::int64_t base = std::int64_t(index) * den;
    return (base + rate.num / 2) / rate.num;
}

Schedule::Schedule(Rate source, Rate target) : source_(source), target_(target), clock_(source, target) {}

void Schedule::reset() {
    clock_ = Cadence(source_, target_);
    hasPending_ = false;
    next_ = 0;
}

void Schedule::take(std::vector<Slot> &out, bool tail) {
    Slot slot;
    slot.index = next_;
    slot.left = sample_.left;
    slot.phase = sample_.phase;
    slot.stamp = stampAt(next_, target_);
    slot.tail = tail;
    ++next_;
    hasPending_ = false;
    out.push_back(slot);
}

void Schedule::push(std::uint64_t frame, std::vector<Slot> &out) {
    while (true) {
        if (!pending()) {
            sample_ = clock_.next();
            hasPending_ = true;
        }
        const bool needsNext = sample_.phase != 0.0;
        if (sample_.left + (needsNext ? 1 : 0) > frame)
            break;
        take(out, false);
    }
}

void Schedule::end(std::uint64_t last, std::vector<Slot> &out) {
    while (true) {
        if (!pending()) {
            sample_ = clock_.next();
            hasPending_ = true;
        }
        if (sample_.left > last)
            break;
        take(out, sample_.phase != 0.0);
    }
}
} // namespace polaris::frc
