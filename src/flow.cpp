#include "polaris/flow.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
namespace polaris {
int Size::pixels() const {
    if (width < 2 || height < 2 || width > 8192 || height > 8192 || width % 2 || height % 2)
        throw std::invalid_argument("NV12 needs even dimensions in [2,8192]");
    return width * height;
}
int Size::bytes() const {
    return pixels() * 3 / 2;
}
int Size::columns() const {
    pixels();
    return (width + block - 1) / block;
}
int Size::blocks() const {
    return columns() * ((height + block - 1) / block);
}

Cadence::Cadence(Rate source, Rate target) {
    if (source.num <= 0 || source.den <= 0 || target.num <= 0 || target.den <= 0)
        throw std::invalid_argument("invalid rate");
    step_ = std::uint64_t(source.num) * target.den;
    denominator_ = std::uint64_t(target.num) * source.den;
    if (step_ > denominator_ || denominator_ / step_ > 16 ||
        (denominator_ / step_ == 16 && denominator_ % step_))
        throw std::invalid_argument("supported rate multiplier is 1..16");
}
Sample Cadence::next() {
    Sample slot{left_, double(remainder_) / double(denominator_)};
    remainder_ += step_;
    left_ += remainder_ / denominator_;
    remainder_ %= denominator_;
    return slot;
}

void validate(Size s, View a, View b, int radius) {
    if (a.size() != std::size_t(s.bytes()) || b.size() != a.size() || radius < 0 || radius > 16)
        throw std::invalid_argument("bad NV12 size or search radius outside 0..16");
}

Field CpuMatcher::match(Size s, View a, View b, int radius) {
    validate(s, a, b, radius);
    Field result;
    result.reserve(s.blocks());
    for (int y = 0; y < s.height; y += block)
        for (int x = 0; x < s.width; x += block) {
            int w = std::min(s.width - x, block), h = std::min(s.height - y, block);
            Motion best{0, 0, std::numeric_limits<int>::max()};
            for (int dy = std::max(-radius, -y); dy <= std::min(radius, s.height - h - y); ++dy)
                for (int dx = std::max(-radius, -x); dx <= std::min(radius, s.width - w - x);
                     ++dx) {
                    int cost = 0;
                    for (int j = 0; j < h && cost <= best.sad; ++j)
                        for (int i = 0; i < w; ++i) {
                            int k = (y + j) * s.width + x + i;
                            cost += std::abs(int(a[k]) - int(b[k + dy * s.width + dx]));
                        }
                    if (cost < best.sad ||
                        (cost == best.sad && dx * dx + dy * dy < best.x * best.x + best.y * best.y))
                        best = {dx, dy, cost};
                }
            result.push_back(best);
        }
    return result;
}
Pair::Pair(Size s, View a, View b, Matcher &matcher, int radius) : size_(s), a_(a), b_(b) {
    validate(s, a, b, radius);
    same_ = std::equal(a.begin(), a.end(), b.begin());
    if (same_)
        return;
    // Total variation distance of luma histograms, insensitive to spatial rearrangement.
    std::array<int, 32> diff{};
    for (int i = 0; i < s.pixels(); ++i) {
        ++diff[a[i] >> 3];
        --diff[b[i] >> 3];
    }
    int distance = 0;
    for (int n : diff)
        distance += std::abs(n);
    cut_ = distance > 1.30 * s.pixels();
    if (cut_)
        return;
    forward_ = matcher.match(s, a, b, radius);
    reverse_ = matcher.match(s, b, a, radius);
    for (const auto *field : {&forward_, &reverse_}) {
        if (field->size() != std::size_t(s.blocks()))
            throw std::runtime_error("bad field size");
        for (auto v : *field)
            if (v.x < -radius || v.x > radius || v.y < -radius || v.y > radius || v.sad < 0)
                throw std::runtime_error("bad motion vector");
    }
}
namespace {
double bilinear(View plane, int pitch, int w, int h, int stride, int channel, double x, double y) {
    x = std::clamp(x, 0.0, double(w - 1));
    y = std::clamp(y, 0.0, double(h - 1));
    int i = int(x), j = int(y);
    auto row = [&](int r) {
        int p = r * pitch + stride * i + channel;
        return std::lerp(double(plane[p]), double(plane[p + (i + 1 < w ? stride : 0)]), x - i);
    };
    return std::lerp(row(j), row(std::min(j + 1, h - 1)), y - j);
}
} // namespace
Frame Pair::render(double t) const {
    if (!(t >= 0 && t <= 1))
        throw std::invalid_argument("phase outside [0,1]");
    if (t == 1)
        return Frame(b_.begin(), b_.end());
    if (t == 0 || same_ || cut_)
        return Frame(a_.begin(), a_.end());
    auto s = size_;
    Frame out(s.bytes());
    const int cols = s.columns();
    auto at = [&](const Field &f, int x, int y) {
        return f[(std::clamp(y, 0, s.height - 1) / block) * cols +
                 std::clamp(x, 0, s.width - 1) / block];
    };
    auto trust = [&](Motion m, const Field &other, int x, int y) {
        Motion back = at(other, x + m.x, y + m.y);
        int mismatch = std::abs(m.x + back.x) + std::abs(m.y + back.y);
        int area = std::min(block, s.width - x / block * block) *
                   std::min(block, s.height - y / block * block);
        return 1.0 / (1.0 + mismatch + double(m.sad) / (area * 16));
    };
    for (int scale : {1, 2}) {
        int offset = scale == 1 ? 0 : s.pixels();
        auto a = a_.subspan(offset), b = b_.subspan(offset);
        for (int y = 0; y < s.height / scale; ++y)
            for (int x = 0; x < s.width / scale; ++x) {
                int px = x * scale, py = y * scale;
                auto f = at(forward_, px, py), r = at(reverse_, px, py);
                double wa = (1 - t) * trust(f, reverse_, px, py),
                       wb = t * trust(r, forward_, px, py);
                for (int c = 0; c < scale; ++c) {
                    auto sample = [&](View v, Motion m, double p) {
                        return bilinear(v, s.width, s.width / scale, s.height / scale, scale, c,
                                        x - p * m.x / scale, y - p * m.y / scale);
                    };
                    double value = (wa * sample(a, f, t) + wb * sample(b, r, 1 - t)) / (wa + wb);
                    out[offset + y * s.width + x * scale + c] = Byte(std::lround(value));
                }
            }
    }
    return out;
}
} // namespace polaris
