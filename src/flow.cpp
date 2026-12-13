#include "polaris/flow.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <stdexcept>
namespace polaris {
namespace {
bool hierarchicalProbe() {
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    return getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_HIER") == 0 && required &&
           std::atoi(buffer) != 0;
#else
    const char *env = std::getenv("POLARISFLOW_EXP_HIER");
    return env && std::atoi(env) != 0;
#endif
}

int hierarchicalLimit() {
    int value = 16;
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_HIER_LIMIT") == 0 && required)
        value = std::atoi(buffer);
#else
    if (const char *env = std::getenv("POLARISFLOW_EXP_HIER_LIMIT"))
        value = std::atoi(env);
#endif
    return std::min(64, std::max(1, value));
}

int hierarchicalScales() {
    int value = 4;
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_HIER_SCALES") == 0 && required)
        value = std::atoi(buffer);
#else
    if (const char *env = std::getenv("POLARISFLOW_EXP_HIER_SCALES"))
        value = std::atoi(env);
#endif
    return value >= 4 ? 4 : 2;
}

int coarseRadiusCap() {
    int value = 4;
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_HIER_CRADIUS") == 0 &&
        required)
        value = std::atoi(buffer);
#else
    if (const char *env = std::getenv("POLARISFLOW_EXP_HIER_CRADIUS"))
        value = std::atoi(env);
#endif
    return std::min(16, std::max(1, value));
}

bool cutMotionEnabled() {
#ifdef _MSC_VER
    char buffer[8]{};
    size_t required = 0;
    return getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_CUT_MOTION") == 0 &&
           required && std::atoi(buffer) != 0;
#else
    const char *env = std::getenv("POLARISFLOW_EXP_CUT_MOTION");
    return env && std::atoi(env) != 0;
#endif
}
} // namespace
Frame reduceFrame(Size s, View input, Size half) {
    Frame output(half.bytes(), 128);
    for (int y = 0; y < half.height; ++y)
        for (int x = 0; x < half.width; ++x) {
            int k = std::min(2 * y, s.height - 2) * s.width + std::min(2 * x, s.width - 2);
            output[std::size_t(y) * half.width + x] = Byte(
                (input[k] + input[k + 1] + input[k + s.width] + input[k + s.width + 1] + 2) / 4);
        }
    return output;
}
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

bool Pair::estimateMulti(Search fine, int limit) {
    const int maxScale = hierarchicalScales();
    Size from = size_;
    std::vector<Frame> reducedA, reducedB;
    std::vector<Matcher::CoarseInput> inputs;
    for (int scale : {2, 4}) {
        if (scale > maxScale)
            break;
        if (limit <= 2 * scale || from.width < 16 || from.height < 16)
            break;
        Size low{(from.width + 3) / 4 * 2, (from.height + 3) / 4 * 2};
        reducedA.push_back(reduceFrame(from, scale == 2 ? a_ : View(reducedA.back()), low));
        reducedB.push_back(reduceFrame(from, scale == 2 ? b_ : View(reducedB.back()), low));
        Search grid{std::min(coarseRadiusCap(), (limit + scale - 1) / scale), 4, 2};
        inputs.push_back({low, View(reducedA.back()), View(reducedB.back()), grid, scale});
        from = low;
    }
    if (inputs.empty())
        return false;
    Fields fineFields;
    std::vector<Fields> coarseFields;
    if (!matcher_.estimateMulti(size_, a_, b_, fine, inputs, limit, fineFields, coarseFields))
        return false;
    fields_ = std::move(fineFields);
    coarse_.clear();
    for (std::size_t i = 0; i < inputs.size() && i < coarseFields.size(); ++i)
        coarse_.push_back(
            {inputs[i].size, std::move(coarseFields[i]), inputs[i].scale, inputs[i].grid});
    return true;
}

Pair::Pair(Size s, View a, View b, Matcher &matcher, int radius, Mode mode)
    : size_(s), a_(a), b_(b), matcher_(matcher), mode_(mode),
      grid_{radius, (mode == Mode::Dense || mode == Mode::Overlap) ? 4 : 8,
            (mode == Mode::Dense || mode == Mode::Balanced || mode == Mode::Pyramid) ? 2 : 1} {
    validate(s, a, b, grid_);
    same_ = std::equal(a.begin(), a.end(), b.begin());
    if (same_)
        return;
    // Total variation distance of luma histograms, insensitive to spatial rearrangement.
    // Four interleaved histograms keep the dependency chains short; the sums are
    // identical to the single-histogram version.
    std::array<int, 128> lanes{};
    const int pixels = s.pixels();
    int i = 0;
    for (; i + 3 < pixels; i += 4) {
        ++lanes[a[i] >> 3];
        --lanes[b[i] >> 3];
        ++lanes[32 + (a[i + 1] >> 3)];
        --lanes[32 + (b[i + 1] >> 3)];
        ++lanes[64 + (a[i + 2] >> 3)];
        --lanes[64 + (b[i + 2] >> 3)];
        ++lanes[96 + (a[i + 3] >> 3)];
        --lanes[96 + (b[i + 3] >> 3)];
    }
    for (; i < pixels; ++i) {
        ++lanes[a[i] >> 3];
        --lanes[b[i] >> 3];
    }
    int distance = 0;
    for (int bin = 0; bin < 32; ++bin)
        distance += std::abs(lanes[bin] + lanes[32 + bin] + lanes[64 + bin] + lanes[96 + bin]);
    cut_ = distance > 1.30 * s.pixels();
    // Optional second opinion: a brightness flash changes the histogram but
    // keeps motion consistent, so it should not be treated as a scene cut.
    const bool motionCut = cutMotionEnabled();
    if (mode == Mode::Blend)
        return;
    if (cut_ && !motionCut)
        return;
    Search fine = grid_;
    if (mode == Mode::Pyramid)
        fine.radius = std::min(radius, 4);
    // Run the coarse levels first so the fine pair is the last upload; the
    // Vulkan matcher keeps that pair resident for the following render.
    const bool pyramid = mode == Mode::Pyramid;
    const bool hierarchical = pyramid || (mode == Mode::Balanced && hierarchicalProbe());
    const int limit = pyramid ? grid_.radius : hierarchicalLimit();
    const bool multi = hierarchical && estimateMulti(fine, limit);
    if (!multi) {
        if (hierarchical)
            collectCoarse(limit);
        fields_ = matcher.estimate(s, a, b, fine);
        verify(s, fields_, fine);
        if (hierarchical)
            mergeCoarse(limit);
    } else {
        // The backend already merged the coarse levels into the fine field;
        // those vectors may exceed the fine search radius by design.
        for (auto &level : coarse_)
            verify(level.size, level.fields, level.grid);
    }
    if (motionCut && grid_.stride == 8) {
        // A brightness flash keeps the local structure but not the raw SAD:
        // compare mean-removed blocks at the estimated vector and require real
        // texture, so flat black/white cuts still count as cuts.
        const int columns = (s.width + 7) / 8, rows = (s.height + 7) / 8;
        double good = 0;
        for (int by = 0; by < rows; ++by)
            for (int bx = 0; bx < columns; ++bx) {
                const std::size_t index = std::size_t(by) * columns + bx;
                const Motion &forward = fields_.forward[index];
                const int x = bx * 8, y = by * 8;
                const int w = std::min(8, s.width - x), h = std::min(8, s.height - y);
                double gradient = 0;
                for (int v = 0; v < h; ++v)
                    for (int u = 0; u + 1 < w; ++u)
                        gradient +=
                            std::abs(a_[(y + v) * s.width + x + u + 1] - a_[(y + v) * s.width + x + u]);
                if (gradient / (w * h) < 2)
                    continue;
                // The chosen vector can be a spurious low-SAD match on periodic
                // texture, so also try zero displacement.
                const std::array<std::pair<int, int>, 2> candidates{{
                    {forward.x / grid_.pel, forward.y / grid_.pel}, {0, 0}}};
                bool matched = false;
                for (const auto &[dx, dy] : candidates) {
                    if (x + dx < 0 || y + dy < 0 || x + dx + w > s.width ||
                        y + dy + h > s.height)
                        continue;
                    long sumA = 0, sumB = 0;
                    for (int v = 0; v < h; ++v)
                        for (int u = 0; u < w; ++u) {
                            sumA += a_[(y + v) * s.width + x + u];
                            sumB += b_[(y + dy + v) * s.width + x + dx + u];
                        }
                    const double meanA = double(sumA) / (w * h);
                    const double meanB = double(sumB) / (w * h);
                    double normalized = 0;
                    for (int v = 0; v < h; ++v)
                        for (int u = 0; u < w; ++u) {
                            const int av = a_[(y + v) * s.width + x + u];
                            const int bv = b_[(y + dy + v) * s.width + x + dx + u];
                            normalized += std::abs(int(av - meanA) - int(bv - meanB));
                        }
                    if (normalized / (w * h) <= 6) {
                        matched = true;
                        break;
                    }
                }
                if (matched)
                    good += 1;
            }
        const std::size_t count = fields_.forward.size();
        if (cut_ && count && good / count >= 0.5)
            cut_ = false;
    }
}
PairStats Pair::stats() const {
    PairStats out;
    out.cut = cut_;
    out.same = same_;
    if (same_ || fields_.forward.empty())
        return out;
    const int count = grid_.count(size_);
    const int pel = grid_.pel > 0 ? grid_.pel : 1;
    double sumX = 0, sumY = 0, sumSad = 0;
    int lowResidual = 0;
    for (int i = 0; i < count && i < static_cast<int>(fields_.forward.size()); ++i) {
        const Motion &motion = fields_.forward[i];
        sumX += double(motion.x) / pel;
        sumY += double(motion.y) / pel;
        sumSad += double(motion.sad);
        if (motion.sad <= block * block * 8)
            ++lowResidual;
    }
    out.blocks = count;
    out.meanX = sumX / count;
    out.meanY = sumY / count;
    out.residual = sumSad / count / (block * block);
    out.confidence = double(lowResidual) / count;
    return out;
}

void Pair::verify(Size s, const Fields &fields, Search grid) {
    const int limit = grid.radius * grid.pel;
    for (const auto *field : {&fields.forward, &fields.reverse}) {
        if (field->size() != std::size_t(grid.count(s)))
            throw std::runtime_error("bad field size");
        for (auto v : *field)
            if (v.x < -limit || v.x > limit || v.y < -limit || v.y > limit || v.sad < 0 ||
                v.sad > 255 * block * block)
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
    if (mode_ != Mode::Reference && mode_ != Mode::Blend)
        return synthesize(t);
    Frame out(s.bytes());
    if (mode_ == Mode::Blend) {
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = Byte(std::lround(std::lerp(double(a_[i]), double(b_[i]), t)));
        return out;
    }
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
                auto f = at(fields_.forward, px, py), r = at(fields_.reverse, px, py);
                double wa = (1 - t) * trust(f, fields_.reverse, px, py),
                       wb = t * trust(r, fields_.forward, px, py);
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
