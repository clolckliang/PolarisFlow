#include "polaris/flow.hpp"
#ifdef PF_VULKAN
#include "polaris/vulkan.hpp"
#endif
#include <charconv>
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
} // namespace
int main(int argc, char **argv) try {
    if (argc != 7 && argc != 8 && argc != 9) {
        std::cerr << "Usage: pf-convert WIDTH HEIGHT SRC_FPS DST_FPS IN.nv12 OUT.nv12 [radius "
                     "[sad.spv]]\n";
        return 2;
    }
    Size s{number(argv[1]), number(argv[2])};
    int bytes = s.bytes();
    Cadence clock(rate(argv[3]), rate(argv[4]));
    int radius = argc >= 8 ? number(argv[7]) : 4;
    if (radius < 0 || radius > 16)
        throw std::invalid_argument("radius outside 0..16");
    std::unique_ptr<Matcher> matcher = std::make_unique<CpuMatcher>();
    if (argc == 9) {
#ifdef PF_VULKAN
        matcher = make_vulkan(argv[8]);
#else
        throw std::runtime_error("build with PF_VULKAN=ON to use a shader");
#endif
    }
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
                    pair = std::make_unique<Pair>(s, a, b, *matcher, radius);
                    cuts += pair->cut();
                }
                write(pair->render(slot.phase));
            }
            ++count;
            slot = clock.next();
        }
        a.swap(b);
    }
    out.close();
    std::cerr << "input=" << length / bytes << " output=" << count << " cuts=" << cuts << "\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << "pf-convert: " << e.what() << "\n";
    return 1;
}
