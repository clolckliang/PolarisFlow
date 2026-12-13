#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace polaris {
using Byte = std::uint8_t;
using View = std::span<const Byte>;
using Frame = std::vector<Byte>;

// Packed NV12, progressive, without pitch padding.
struct Size {
    int width, height;
    int pixels() const;
    int bytes() const;
    int columns() const;
    int blocks() const;
};
struct Rate {
    int num, den;
};
struct Sample {
    std::uint64_t left;
    double phase;
};
class Cadence {
  public:
    Cadence(Rate source, Rate target);
    Sample next();

  private:
    std::uint64_t left_ = 0, remainder_ = 0, step_, denominator_;
};

inline constexpr int block = 8;
struct Motion {
    std::int32_t x, y, sad;
    bool operator==(const Motion &) const = default;
};
using Field = std::vector<Motion>;
// Motion is measured in 1/pel luma pixels. The final grid cell can be partial.
struct Search {
    int radius = 4, stride = block, pel = 1;
    int columns(Size s) const;
    int rows(Size s) const;
    int count(Size s) const;
};
struct Fields {
    Field forward, reverse;
    bool operator==(const Fields &) const = default;
};
enum class Mode { Reference, Blend, Balanced, Dense, Overlap, Pyramid };
// Preweighted Q8 motion, with confidence in [0,1024].
struct Projected {
    std::int32_t x, y, weight;
};
// Read-only algorithm summary for the OSD. Motion is in luma pixels, residual
// is the mean SAD per pixel and confidence is the fraction of low-residual
// blocks; all values are zero when no field was estimated.
struct PairStats {
    double phase = 0.0;
    double meanX = 0.0, meanY = 0.0;
    double residual = 0.0;
    double confidence = 0.0;
    int blocks = 0;
    bool cut = false;
    bool same = false;
};
class Matcher {
    friend class Pair;
    virtual Frame warp(Size, View, View, Search, int phase, std::span<const Projected>);

  public:
    virtual ~Matcher() = default;
    virtual Fields estimate(Size, View, View, Search) = 0;
    // Estimates the fine grid and the coarse levels in one submission when the
    // backend supports it. The default falls back to separate estimates.
    struct CoarseInput {
        Size size;
        View first, second;
        Search grid;
        int scale = 2;
    };
    virtual bool estimateMulti(Size, View, View, Search, std::span<const CoarseInput>, int, Fields &,
                               std::vector<Fields> &) {
        return false;
    }
    Field match(Size s, View a, View b, int radius) { return estimate(s, a, b, {radius}).forward; }
};
class CpuMatcher final : public Matcher {
  public:
    Fields estimate(Size, View, View, Search) override;
};
void validate(Size, View, View, Search);
Frame reduceFrame(Size from, View input, Size half);

// Holds borrowed input views. Keep both frames unchanged and the matcher alive.
class Pair {
  public:
    Pair(Size size, View a, View b, Matcher &matcher, int radius = 4, Mode mode = Mode::Balanced);
    bool cut() const { return cut_; }
    PairStats stats() const;
    Frame render(double phase) const;

  private:
    Size size_;
    View a_, b_;
    bool cut_ = false, same_ = false;
    Matcher &matcher_;
    Mode mode_;
    Search grid_;
    Fields fields_;
    struct Coarse {
        Size size;
        Fields fields;
        int scale = 2;
        Search grid{};
    };
    std::vector<Coarse> coarse_;
    void collectCoarse(int limit = 0);
    void mergeCoarse(int limit = 0);
    bool estimateMulti(Search fine, int limit);
    void extendSearch(int limit = 0);
    static void verify(Size, const Fields &, Search);
    Frame synthesize(double phase) const;
};
} // namespace polaris
