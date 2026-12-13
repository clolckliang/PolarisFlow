#include "cadence.hpp"
#include "polaris/flow.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
static void check(bool ok) {
    if (!ok)
        throw std::runtime_error("renderer timing mismatch");
}
int main() {
    pfvr::Timeline timeline;
    for (int i = 0; i <= 24000; ++i)
        timeline.push(std::llround(i * 10000000.0 * 1001 / 24000), false);
    auto state = timeline.get();
    check(state.slots == 60060 && state.intervals == 24000 && state.samples == 24001);
    polaris::Cadence c({24000, 1001}, {60, 1});
    for (unsigned i = 0; i < state.slots; ++i)
        c.next();
    check(c.next().left == 24000);
    for (int fps : {24, 25, 30, 60}) {
        timeline.reset();
        for (int i = 0; i <= fps; ++i)
            timeline.push(std::llround(i * 10000000.0 / fps), false);
        check(timeline.get().slots == 60);
    }
    for (auto pts : {10000000, 9999999, 13000000}) {
        timeline.push(pts, false);
        check(timeline.get().samples == 1 && timeline.get().slots == 0);
    }
    timeline.push(13100000, true);
    check(timeline.get().epoch == 13100000);
    timeline.push(-1, false);
    check(timeline.get().samples == 0 && timeline.get().previous == -1);
    std::cout << "Edition PTS budget and PolarisFlow CFR counts agree\n";
}
