#include "polaris/flow.hpp"
#ifdef PF_VULKAN
#include "polaris/vulkan.hpp"
#endif
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace polaris;
namespace {
void check(bool ok, const char *what) {
    if (!ok)
        throw std::runtime_error(what);
}
template <class F> void rejects(F f) {
    try {
        f();
    } catch (const std::invalid_argument &) {
        return;
    }
    throw std::runtime_error("invalid input accepted");
}
void timing() {
    Cadence c({24000, 1001}, {60000, 1001});
    for (int i = 0; i <= 60000; ++i) {
        auto [left, t] = c.next();
        check(left == std::uint64_t(i * 2 / 5) && std::abs(t - (i * 2 % 5) / 5.0) < 1e-12,
              "2.5x drift");
    }
    Cadence other({24000, 1001}, {60, 1});
    for (int i = 0; i < 60060; ++i)
        other.next();
    auto slot = other.next();
    check(slot.left == 24000 && slot.phase == 0, "60 vs 59.94");
    rejects([] { Cadence({0, 1}, {60, 1}); });
    rejects([] { Cadence({30, 1}, {24, 1}); });
}
Frame pattern(Size s, int shift) {
    Frame out(s.bytes(), 128);
    for (int y = 0; y < s.height; ++y)
        for (int x = 0; x < s.width; ++x) {
            int u = (x + s.width - shift) % s.width;
            out[y * s.width + x] = Byte((u * 37 + y * 17 + u * y * 3) % 211 + 16);
        }
    return out;
}
void motion(Matcher &m) {
    Size s{48, 24};
    auto a = pattern(s, 0), b = pattern(s, 4), truth = pattern(s, 2);
    auto f = m.match(s, a, b, 4), r = m.match(s, b, a, 4);
    check(f[8] == Motion{4, 0, 0} && r[8] == Motion{-4, 0, 0}, "signed flow");
    Pair pair(s, a, b, m);
    check(!pair.cut() && pair.render(0) == a && pair.render(1) == b, "original protection");
    Frame mid = pair.render(0.5);
    for (int y = 0; y < s.height; ++y)
        for (int x = 8; x < 40; ++x)
            check(mid[y * s.width + x] == truth[y * s.width + x], "midpoint translation");
    rejects([&] { pair.render(1.01); });
    check(Pair(s, a, a, m).render(.8) == a, "static");
    Frame black(s.bytes(), 16), white(s.bytes(), 235);
    Pair cut(s, black, white, m);
    check(cut.cut() && cut.render(.99) == black && cut.render(1) == white, "cut boundary");
    rejects([&] { m.match({3, 4}, a, b, 4); });
    rejects([&] { m.match(s, a, View(b).first(1), 4); });
    rejects([&] { m.match(s, a, b, 17); });
    Size tiny{2, 2};
    Frame u{40, 40, 40, 40, 32, 170}, v{40, 40, 40, 40, 64, 150};
    check(Pair(tiny, u, v, m).render(.25) == Frame{40, 40, 40, 40, 40, 165}, "UV order");
}
void parity(Matcher &matcher) {
    CpuMatcher cpu;
    for (auto s : {Size{2, 2}, Size{18, 14}, Size{64, 34}}) {
        auto a = pattern(s, 0), b = pattern(s, 1);
        for (int radius : {0, 3, 8}) {
            check(matcher.match(s, a, b, radius) == cpu.match(s, a, b, radius), "field parity");
            check(Pair(s, a, b, matcher, radius).render(.4) ==
                      Pair(s, a, b, cpu, radius).render(.4),
                  "output parity");
        }
        Frame flat(s.bytes(), 128);
        for (auto v : matcher.match(s, flat, flat, 4))
            check(v == Motion{0, 0, 0}, "flat tie");
    }
}
} // namespace
int main(int argc, char **argv) try {
    timing();
    CpuMatcher cpu;
    motion(cpu);
    parity(cpu);
#ifdef PF_VULKAN
    if (argc == 2) {
        auto gpu = make_vulkan(argv[1]);
        motion(*gpu);
        parity(*gpu);
    }
#else
    (void)argc;
    (void)argv;
#endif
    std::cout << "pass\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
}
