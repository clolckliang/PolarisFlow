#include "polaris/stream.hpp"
#ifdef PF_VULKAN
#include "polaris/vulkan.hpp"
#endif
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>
using namespace polaris;
namespace {
void require(bool ok, const char *what) {
    if (!ok)
        throw std::runtime_error(what);
}
template <class T> void rejects(T test) {
    try {
        test();
    } catch (const std::invalid_argument &) {
        return;
    }
    throw std::runtime_error("expected rejection");
}
Tick pts(int frame, Rate rate) {
    return (Tick(frame) * 10000000 * rate.den + rate.num / 2) / rate.num;
}
void surface() {
    Surface layout{{6, 4}, 12, 8};
    Frame src(36);
    for (int i = 0; i < 36; ++i)
        src[i] = Byte(i);
    Frame padded(layout.bytes() + 1, 255);
    layout.write(src, padded);
    require(padded[36] == 18 && padded[48] == 16 && padded[96] == 24 && padded[102] == 128 &&
                padded[120] == 128 && padded.back() == 255,
            "NV12 stride");
    require(layout.pack(padded) == src, "surface roundtrip");
    rejects([&] { layout.pack(View(padded).first(layout.bytes() - 1)); });
    rejects([&] { layout.write(src, std::span<Byte>(padded).first(4)); });
    rejects([&] { Surface{{6, 4}, 4, 4}.bytes(); });
    rejects([&] { Surface{{6, 4}, 8, 5}.bytes(); });
}
void cadence(Rate rate, Rate target, int count) {
    CpuMatcher cpu;
    Stream stream({2, 2}, cpu, Mode::Blend, target);
    int n = 0;
    const Tick epoch = 5678901234567;
    const Tick end = epoch + pts(count, rate);
    Sink record = [&](const Delivery &d) {
        require(d.start == epoch + pts(n, target) &&
                    d.stop == std::min(end, epoch + pts(n + 1, target)),
                "time grid");
        require(d.stop > d.start && d.discontinuity == (n == 0), "discontinuity flag");
        ++n;
        return true;
    };
    for (int i = 0; i < count; ++i) {
        require(stream.push(Frame(6, 128), epoch + pts(i, rate), epoch + pts(i + 1, rate), i == 0,
                            record),
                "delivery");
        if (!i)
            require(n == 1, "startup requires no lookahead");
    }
    require(stream.finish(record) && stream.finish(record), "end of stream");
    auto expected = std::llround(double(count) * target.num * rate.den / target.den / rate.num);
    require(n == expected, "unexpected output count");
}
void compare(Matcher &m, Mode mode) {
    Size size{34, 22};
    Stream stream(size, m, mode);
    CpuMatcher cpu;
    Rate rate{24, 1};
    std::vector<Frame> frames;
    for (int i = 0; i < 9; ++i) {
        Frame f(size.bytes());
        for (int k = 0; k < int(f.size()); ++k)
            f[k] = Byte(24 + ((k * 17 + i * 5) % 200));
        frames.push_back(std::move(f));
    }
    int n = 0;
    Sink check = [&](const Delivery &d) {
        int left = n * 2 / 5;
        require(d.start == pts(n, {60, 1}), "slot PTS");
        if (n % 5 == 0 || left == 8)
            require(std::equal(d.frame.begin(), d.frame.end(), frames[left].begin()),
                    "source or tail");
        else {
            Pair expected(size, frames[left], frames[left + 1], cpu, mode == Mode::Pyramid ? 16 : 4,
                          mode);
            auto ref = expected.render(double(d.start - pts(left, rate)) /
                                       (pts(left + 1, rate) - pts(left, rate)));
            require(d.kind == Kind::Generated &&
                        std::equal(ref.begin(), ref.end(), d.frame.begin()),
                    "non-midpoint synthesis");
        }
        ++n;
        return true;
    };
    for (int i = 0; i < 9; ++i)
        require(stream.push(frames[i], pts(i, rate), pts(i + 1, rate), false, check), "frame");
    require(stream.finish(check) && n == 23, "tail duration");
}
struct Fault final : Matcher {
    int calls = 0;
    Fields estimate(Size, View, View, Search) override {
        ++calls;
        throw std::runtime_error("lost device");
    }
};
void events() {
    CpuMatcher cpu;
    Stream stream({2, 2}, cpu, Mode::Blend);
    Frame a(6, 16), b(6, 235);
    std::vector<Tick> stamps;
    std::vector<Byte> values;
    Sink sink = [&](const Delivery &d) {
        stamps.push_back(d.start);
        values.push_back(d.frame[0]);
        return true;
    };
    stream.push(a, 0, 416667, false, sink);
    stream.push(b, 416667, 833333, false, sink);
    require(values == std::vector<Byte>{16, 16, 16} && stream.counts().cuts == 1, "cut hold");
    stream.reset();
    stream.push(b, 12000, 412000, false, sink);
    stream.push(a, 412000, 812000, true, sink);
    stream.push(b, 10000, 410000, false, sink);
    stream.push(a, 3000000, 3400000, false, sink);
    require(values.size() == 7 && values[3] == 235 && values[4] == 16 && stamps.back() == 3000000,
            "seek, jump or reset");
    int calls = 0;
    require(!stream.push(b, 3400000, 3800000, false,
                         [&](auto) {
                             ++calls;
                             return false;
                         }),
            "cancel");
    stream.finish(sink);
    require(calls == 1 && stamps.size() == 7, "stale delivery after cancellation");
    rejects([&] { stream.push(a, 0, 0, false, sink); });
    rejects([&] { stream.push(a, -1, 100, false, sink); });
    rejects([&] { stream.push(Frame(2), 0, 100, false, sink); });
    Fault fault;
    Stream broken({2, 2}, fault, Mode::Balanced);
    Frame c(6, 17);
    broken.push(a, 0, 400000, false, sink);
    broken.push(c, 400000, 800000, false, sink);
    broken.push(a, 800000, 1200000, false, sink);
    require(fault.calls == 1 && broken.failed() && broken.counts().failures == 1 &&
                broken.counts().originals == 3 && stamps.back() == 800000,
            "backend bypass");

    Stream vfr({2, 2}, cpu, Mode::Blend);
    stamps.clear();
    values.clear();
    vfr.push(a, 0, 500000, false, sink);
    vfr.push(Frame(6, 22), 500000, 800000, false, sink);
    vfr.push(Frame(6, 19), 800000, 1200000, false, sink);
    require(values == std::vector<Byte>{16, 18, 20, 22, 20}, "VFR phase");
}
} // namespace
int main(int argc, char **argv) try {
    surface();
    cadence({24, 1}, {60, 1}, 240);
    cadence({24000, 1001}, {60000, 1001}, 24000);
    cadence({24000, 1001}, {60, 1}, 24000);
    cadence({30000, 1001}, {60000, 1001}, 300);
    events();
    CpuMatcher cpu;
    for (auto mode : {Mode::Blend, Mode::Balanced, Mode::Pyramid})
        compare(cpu, mode);
#ifdef PF_VULKAN
    if (argc == 2 && std::string_view(argv[1]) == "--vulkan") {
        auto gpu = make_vulkan();
        compare(*gpu, Mode::Balanced);
        compare(*gpu, Mode::Pyramid);
    } else
#endif
        if (argc != 1)
        return 2;
    std::cout << "Stream timing, stride, cut, flush, EOS, fallback and pixels passed\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
