// Measure complete 24 -> 60 source intervals, including every intermediate phase.
// Input generation, decoding, scaling, presentation and file I/O are excluded.
#include "polaris/flow.hpp"
#include "version.hpp"
#ifdef PF_VULKAN
#include "polaris/vulkan.hpp"
#endif
#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

using namespace polaris;
namespace {
using Clock = std::chrono::steady_clock;
struct Samples {
    std::vector<double> ms;
    double elapsed(Clock::time_point start) {
        auto value = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        ms.push_back(value);
        return value;
    }
    void report(const char *label) {
        std::sort(ms.begin(), ms.end());
        auto p = [&](std::size_t q) { return ms[(ms.size() * q - 1) / 100]; };
        std::cout << label << " n=" << ms.size() << " p50_ms=" << p(50) << " p95_ms=" << p(95)
                  << " p99_ms=" << p(99) << '\n';
    }
};
void pan(Frame &frame, Size s, int offset) {
    for (int y = 0; y < s.height; ++y)
        for (int x = 0; x < s.width; ++x) {
            int pos = (x + offset) % s.width;
            frame[y * s.width + x] = Byte(16 + (pos * 17 + y * 23 + (pos / 8) * (y / 8)) % 219);
        }
}
void measure(Matcher &matcher, Size s, int intervals, Mode mode, int balancedRadius = 4) {
    int radius = mode == Mode::Pyramid ? 16 : balancedRadius;
    Frame a(s.bytes(), 128), b(s.bytes(), 128);
    Samples prepare, render, total;
    Cadence clock({24, 1}, {60, 1});
    auto slot = clock.next();
    unsigned checksum = 0, over = 0;
    pan(a, s, 0);
    int position = 0;
    // Warm up both cadence phases (0.4, 0.8 and 0.2, 0.6).
    for (int i = 0; i < intervals + 2; ++i) {
        position += i % 3 == 0 ? 12 : 2;
        pan(b, s, position);
        auto start = Clock::now();
        Pair pair(s, a, b, matcher, radius, mode);
        if (i >= 2)
            prepare.elapsed(start);
        if (pair.cut())
            throw std::runtime_error("unexpected cut");
        while (slot.left == unsigned(i)) {
            if (slot.phase != 0) {
                auto begin = Clock::now();
                Frame frame = pair.render(slot.phase);
                if (i >= 2)
                    render.elapsed(begin);
                checksum = checksum * 31u + frame[s.pixels() / 2 + s.width / 2];
            }
            slot = clock.next();
        }
        if (i >= 2 && total.elapsed(start) > 1000. / 24)
            ++over;
        a.swap(b);
    }
    std::cout << "\nmode=" << (mode == Mode::Pyramid ? "pyramid" : "balanced")
              << " radius=" << radius << " above_41.67_ms=" << over << "/" << intervals
              << " checksum=" << checksum << '\n';
    prepare.report("pair");
    render.report("synthesis");
    total.report("interval");
}
} // namespace
int main(int argc, char **argv) try {
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        printVersion("pf-bench");
        return 0;
    }
    bool quick = false, vulkan = false;
    int balancedRadius = 4;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--vulkan")
            vulkan = true;
        else if (std::string_view(argv[i]) == "--quick")
            quick = true;
        else if (std::string_view(argv[i]) == "--radius" && i + 1 < argc)
            balancedRadius = std::stoi(argv[++i]);
        else
            throw std::invalid_argument(
                "usage: pf-bench [--vulkan] [--quick] [--radius N] [--version]");
    }
    std::unique_ptr<Matcher> matcher = std::make_unique<CpuMatcher>();
    if (vulkan) {
#ifdef PF_VULKAN
        matcher = make_vulkan();
#else
        throw std::runtime_error("Vulkan not built");
#endif
    }
    Size s = quick ? Size{192, 108} : Size{1920, 1080};
    std::cout << s.width << "x" << s.height << " 24->60 synthetic pan, "
              << (vulkan ? "Vulkan" : "CPU") << " (no decode, scaling or presentation)\n";
    for (auto mode : {Mode::Balanced, Mode::Pyramid})
        measure(*matcher, s, quick ? 4 : 48, mode, balancedRadius);
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
