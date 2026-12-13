#include "frc/pipeline.hpp"
#include <stdexcept>
#include <vector>

namespace polaris::frc {
Pipeline::Pipeline(Size size, Rate source, Rate target, Mode mode, int radius, Matcher &matcher)
    : size_(size), source_(source), target_(target), mode_(mode), radius_(radius),
      matcher_(matcher), schedule_(source, target) {}

void Pipeline::reset() {
    schedule_.reset();
    previous_.clear();
    current_.clear();
    index_ = 0;
    emitted_ = 0;
    started_ = false;
    stats_ = {};
}

void Pipeline::push(View frame, const Emit &emit) {
    if (frame.size() != std::size_t(size_.bytes()))
        throw std::invalid_argument("frame size does not match the pipeline size");
    if (passthrough_) {
        stats_ = {};
        Slot slot;
        slot.index = index_;
        slot.left = index_;
        slot.stamp = stampAt(index_, source_);
        emit(slot, frame);
        ++emitted_;
        ++index_;
        return;
    }
    if (!started_) {
        previous_.assign(frame.begin(), frame.end());
        started_ = true;
        index_ = 1;
        return;
    }
    current_.assign(frame.begin(), frame.end());
    std::vector<Slot> slots;
    schedule_.push(index_, slots);
    if (!slots.empty()) {
        Pair pair(size_, previous_, current_, matcher_, radius_, mode_);
        stats_ = pair.stats();
        for (const Slot &slot : slots) {
            stats_.phase = slot.phase;
            // A phase-0 slot whose left frame is the one that just arrived cannot use
            // the pair built from (previous, current); copy the current frame instead.
            if (slot.phase == 0.0 && slot.left == index_) {
                emit(slot, current_);
                ++emitted_;
            } else {
                deliver(pair, slot, emit);
            }
        }
    }
    previous_.swap(current_);
    ++index_;
}

void Pipeline::deliver(const Pair &pair, const Slot &slot, const Emit &emit) {
    Frame out = pair.render(slot.tail ? 0.0 : slot.phase);
    emit(slot, out);
    ++emitted_;
}

void Pipeline::end(const Emit &emit) {
    if (passthrough_ || !started_)
        return;
    std::vector<Slot> slots;
    schedule_.end(index_ - 1, slots);
    if (slots.empty())
        return;
    Pair pair(size_, previous_, previous_, matcher_, radius_, mode_);
    stats_ = pair.stats();
    for (const Slot &slot : slots)
        stats_.phase = slot.phase;
    for (const Slot &slot : slots)
        deliver(pair, slot, emit);
}
} // namespace polaris::frc
