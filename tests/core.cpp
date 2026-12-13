#include "polaris/flow.hpp"
#ifdef PF_VULKAN
#include "polaris/vulkan.hpp"
#endif
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string_view>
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
void fractional(Matcher &matcher) {
    Size s{42, 30};
    auto target = pattern(s, 0);
    for (int sign : {-1, 1}) {
        Frame src = target;
        for (int y = 1; y < s.height - 1; ++y)
            for (int x = 1; x < s.width - 1; ++x) {
                int k = y * s.width + x;
                src[k] = Byte((target[k] + target[k + sign] + 1) / 2);
            }
        Search grid{3, 4, 2};
        auto fields = matcher.estimate(s, src, target, grid);
        check(fields.forward[2 * grid.columns(s) + 2] == Motion{sign, 0, 0},
              "signed half-pixel minimum");
        auto bounded = matcher.estimate(s, src, target, {0, 4, 2});
        for (auto m : bounded.forward)
            check(!m.x && !m.y, "refinement exceeded radius");
    }
    rejects([&] { matcher.estimate(s, target, target, {1, 2, 2}); });
    rejects([&] { matcher.estimate(s, target, target, {1, 4, 3}); });
    check(Search{4, 4, 2}.count({10, 14}) == 6, "overlap edge coverage");
}
void stress(Matcher &matcher) {
    CpuMatcher cpu;
    unsigned seed = 43;
    auto noise = [&]() {
        seed = seed * 1664525u + 1013904223u;
        return Byte(seed >> 24);
    };
    for (Size s : {Size{42, 42}, Size{10, 6}, Size{82, 54}, Size{2, 2}, Size{6, 10}}) {
        Frame a(s.bytes()), b(s.bytes());
        for (int i = 0; i < s.bytes(); ++i) {
            a[i] = noise();
            b[i] = i < s.pixels() ? Byte(a[i] ^ 7) : noise();
        }
        // Spatial permutation preserves the histogram. Exercise nonuniform UV and padded tails.
        for (int i = 0; i < s.pixels() / 2; ++i)
            std::swap(b[i], b[s.pixels() - 1 - i]);
        for (Search grid : {Search{16, 4, 2}, Search{3, 8, 2}, Search{4, 4, 1}})
            check(matcher.estimate(s, a, b, grid) == cpu.estimate(s, a, b, grid),
                  "bidirectional parity");
        for (Mode mode : {Mode::Reference, Mode::Balanced, Mode::Dense, Mode::Overlap,
                          Mode::Pyramid, Mode::Blend}) {
            int radius = mode == Mode::Pyramid ? 16 : 4;
            Pair actual(s, a, b, matcher, radius, mode), ref(s, a, b, cpu, radius, mode);
            check(!actual.cut() && actual.render(0) == a && actual.render(1) == b, "endpoints");
            for (double t : {.2, .4, .8, .6, .5})
                check(actual.render(t) == ref.render(t), "phase or packed UV mismatch");
        }
    }
}
struct NoSearch final : Matcher {
    Fields estimate(Size, View, View, Search) override {
        throw std::runtime_error("unexpected motion search");
    }
};
void fallback() {
    NoSearch matcher;
    Size s{2, 2};
    Frame a{40, 40, 40, 40, 10, 200}, b{44, 44, 44, 44, 30, 100};
    check(Pair(s, a, b, matcher, 4, Mode::Blend).render(.25) == Frame{41, 41, 41, 41, 15, 175},
          "weighted blend");
    for (Mode mode : {Mode::Reference, Mode::Balanced, Mode::Dense, Mode::Overlap, Mode::Pyramid,
                      Mode::Blend}) {
        Frame white(s.bytes(), 235);
        Pair cut(s, a, white, matcher, 4, mode);
        check(cut.cut() && cut.render(.8) == a && cut.render(1) == white, "cut bypass");
        check(Pair(s, a, a, matcher, 4, mode).render(.4) == a, "static bypass");
    }
}
void parity(Matcher &matcher) {
    Size large{128, 64};
    auto a0 = pattern(large, 0), b12 = pattern(large, 12), mid = pattern(large, 6);
    Pair wide(large, a0, b12, matcher, 16, Mode::Pyramid);
    auto actual = wide.render(.5);
    for (int y = 16; y < 48; ++y)
        for (int x = 32; x < 96; ++x)
            check(actual[y * 128 + x] == mid[y * 128 + x], "multi-scale 12px pan");
    fractional(matcher);
    stress(matcher);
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

void setCutMotion(const char *value) {
#ifdef _MSC_VER
    _putenv_s("POLARISFLOW_EXP_CUT_MOTION", value);
#else
    if (value && *value)
        setenv("POLARISFLOW_EXP_CUT_MOTION", value, 1);
    else
        unsetenv("POLARISFLOW_EXP_CUT_MOTION");
#endif
}

void motionCut() {
    CpuMatcher matcher;
    Size s{32, 16};
    Frame a(s.bytes(), 128), b(s.bytes(), 128);
    for (int y = 0; y < s.height; ++y)
        for (int x = 0; x < s.width; ++x) {
            const Byte value = Byte((x * 4 + y * 7) % 128);
            a[y * s.width + x] = value;
            b[y * s.width + x] = Byte(int(value) + 128);
        }
    setCutMotion("");
    check(Pair(s, a, b, matcher).cut(), "flash is a histogram cut");
    setCutMotion("1");
    Pair relaxed(s, a, b, matcher);
    check(!relaxed.cut(), "consistent motion overrides a flash");
    check(relaxed.render(0) == a && relaxed.render(1) == b, "flash endpoints");
    Frame black(s.bytes(), 16), white(s.bytes(), 235);
    check(Pair(s, black, white, matcher).cut(), "real cut stays");
    setCutMotion("");
}

void setEnv(const char *name, const char *value) {
#ifdef _MSC_VER
    _putenv_s(name, value);
#else
    if (value && *value)
        setenv(name, value, 1);
    else
        unsetenv(name);
#endif
}

void hierarchyParity(Matcher &cpu, Matcher &gpu) {
    Size s{128, 64};
    const auto a = pattern(s, 0), b = pattern(s, 12);
    setEnv("POLARISFLOW_EXP_HIER", "1");
    setEnv("POLARISFLOW_EXP_HIER_LIMIT", "16");
    for (const char *scales : {"2", "4"}) {
        setEnv("POLARISFLOW_EXP_HIER_SCALES", scales);
        const bool same = Pair(s, a, b, cpu, 4, Mode::Balanced).render(.5) ==
                          Pair(s, a, b, gpu, 4, Mode::Balanced).render(.5);
        check(same, scales[0] == '2' ? "one-level hierarchy parity"
                                     : "two-level hierarchy parity");
    }
    setEnv("POLARISFLOW_EXP_HIER", "");
    setEnv("POLARISFLOW_EXP_HIER_LIMIT", "");
    setEnv("POLARISFLOW_EXP_HIER_SCALES", "");
}
} // namespace
int main(int argc, char **argv) try {
    timing();
    fallback();
    CpuMatcher cpu;
    motion(cpu);
    motionCut();
    parity(cpu);
#ifdef PF_VULKAN
    if (argc == 2 && std::string_view(argv[1]) == "--vulkan") {
        auto gpu = make_vulkan();
        motion(*gpu);
        parity(*gpu);
        hierarchyParity(cpu, *gpu);
    } else if (argc != 1) {
        throw std::invalid_argument("expected --vulkan");
    }
#else
    if (argc != 1)
        throw std::invalid_argument("CPU build only");
    (void)argv;
#endif
    std::cout << "pass\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
}
