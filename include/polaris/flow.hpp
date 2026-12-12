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
class Matcher {
  public:
    virtual ~Matcher() = default;
    // Displacements in luma pixels from source to target. Partial edge blocks allowed.
    virtual Field match(Size size, View source, View target, int radius) = 0;
};
class CpuMatcher final : public Matcher {
  public:
    Field match(Size, View, View, int) override;
};
void validate(Size, View, View, int);

// Holds borrowed input views. Keep both source frames alive and unchanged.
class Pair {
  public:
    Pair(Size size, View a, View b, Matcher &matcher, int radius = 4);
    bool cut() const { return cut_; }
    Frame render(double phase) const;

  private:
    Size size_;
    View a_, b_;
    bool cut_ = false, same_ = false;
    Field forward_, reverse_;
};
} // namespace polaris
