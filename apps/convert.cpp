#include "polaris/flow.hpp"
#include "version.hpp"
#ifdef PF_VULKAN
#include "polaris/vulkan.hpp"
#endif
#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

using namespace polaris;
namespace {
int number(std::string_view text) {
    int value = 0;
    auto end = text.data() + text.size();
    auto r = std::from_chars(text.data(), end, value);
    if (r.ec != std::errc{} || r.ptr != end)
        throw std::invalid_argument("expected an integer");
    return value;
}
Rate rate(std::string_view text) {
    auto sep = text.find('/');
    if (sep == text.npos)
        return {number(text), 1};
    return {number(text.substr(0, sep)), number(text.substr(sep + 1))};
}
struct Times {
    using Clock = std::chrono::steady_clock;
    std::vector<double> ms;
    void add(Clock::time_point start) {
        ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    }
    void print(const char *name) {
        if (ms.empty())
            return;
        std::sort(ms.begin(), ms.end());
        auto q = [&](int rank) { return ms[(ms.size() * rank - 1) / 100]; };
        std::cerr << name << " n=" << ms.size() << " p50_ms=" << q(50) << " p95_ms=" << q(95)
                  << " p99_ms=" << q(99) << "\n";
    }
};
Mode parseMode(std::string_view mode) {
    if (mode == "reference")
        return Mode::Reference;
    if (mode == "blend")
        return Mode::Blend;
    if (mode == "balanced")
        return Mode::Balanced;
    if (mode == "overlap")
        return Mode::Overlap;
    if (mode == "pyramid")
        return Mode::Pyramid;
    if (mode == "dense")
        return Mode::Dense;
    throw std::invalid_argument("unknown mode");
}
} // namespace
int main(int argc, char **argv) try {
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        printVersion("pf-convert");
        return 0;
    }
    if (argc < 7) {
        std::cerr
            << "Usage: pf-convert WIDTH HEIGHT SRC_FPS DST_FPS IN.nv12 OUT.nv12 [radius] "
               "[--mode=balanced|pyramid|dense|overlap|blend|reference] [--vulkan] [--stats] "
               "[--version]\n";
        return 2;
    }
    Size s{number(argv[1]), number(argv[2])};
    int bytes = s.bytes();
    Cadence clock(rate(argv[3]), rate(argv[4]));
    int radius = 4;
    bool explicitRadius = false;
    std::string_view modeName = "balanced";
    bool vulkan = false, stats = false;
    for (int i = 7; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg.starts_with("--mode="))
            modeName = arg.substr(7);
        else if (arg == "--vulkan")
            vulkan = true;
        else if (arg == "--stats")
            stats = true;
        else if (i == 7 && !arg.starts_with("--")) {
            radius = number(arg);
            explicitRadius = true;
        } else
            throw std::invalid_argument("unknown option (use --vulkan instead of an SPIR-V path)");
    }
    Mode mode = parseMode(modeName);
    if (!explicitRadius && mode == Mode::Pyramid)
        radius = 16;
    if (radius < 0 || radius > 16)
        throw std::invalid_argument("radius outside 0..16");
    std::unique_ptr<Matcher> matcher = std::make_unique<CpuMatcher>();
    if (vulkan) {
        if (mode == Mode::Blend)
            throw std::invalid_argument("blend has no motion search");
#ifdef PF_VULKAN
        matcher = make_vulkan();
#else
        throw std::runtime_error("build with PF_VULKAN=ON to use Vulkan");
#endif
    }
    Times setup, synthesis;
    namespace fs = std::filesystem;
    auto length = fs::file_size(argv[5]);
    if (!length || length % bytes)
        throw std::runtime_error("empty or truncated NV12 input");
    if (fs::exists(argv[6]) || fs::is_symlink(argv[6]))
        throw std::runtime_error("output exists");
    std::ifstream in(argv[5], std::ios::binary);
    in.exceptions(std::ios::failbit | std::ios::badbit);
    std::ofstream out(argv[6], std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    Frame a(bytes), b(bytes);
    auto read = [&](Frame &f) { in.read(reinterpret_cast<char *>(f.data()), bytes); };
    auto write = [&](const Frame &f) {
        out.write(reinterpret_cast<const char *>(f.data()), bytes);
    };
    auto slot = clock.next();
    std::uint64_t count = 0, cuts = 0;
    read(a);
    for (std::uint64_t i = 0; i < length / bytes; ++i) {
        bool last = i + 1 == length / bytes;
        if (!last)
            read(b);
        std::unique_ptr<Pair> pair;
        while (slot.left == i) {
            if (last || slot.phase == 0)
                write(a);
            else {
                if (!pair) {
                    auto start = Times::Clock::now();
                    pair = std::make_unique<Pair>(s, a, b, *matcher, radius, mode);
                    if (stats)
                        setup.add(start);
                    cuts += pair->cut();
                }
                auto start = Times::Clock::now();
                auto generated = pair->render(slot.phase);
                if (stats)
                    synthesis.add(start);
                write(generated);
            }
            ++count;
            slot = clock.next();
        }
        a.swap(b);
    }
    out.close();
    std::cerr << "input=" << length / bytes << " output=" << count << " cuts=" << cuts << "\n";
    if (stats) {
        std::cerr << "mode=" << modeName << " radius=" << radius << " search="
                  << (mode == Mode::Blend ? "none"
                      : vulkan            ? "vulkan"
                                          : "cpu")
                  << "\n";
        setup.print("pair");
        synthesis.print("synthesis");
    }
    return 0;
} catch (const std::exception &e) {
    std::cerr << "pf-convert: " << e.what() << "\n";
    return 1;
}
