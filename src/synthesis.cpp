#include "polaris/flow.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
namespace polaris {
namespace {
bool divOcclusionEnabled() {
#ifdef _MSC_VER
    char buffer[8]{};
    size_t required = 0;
    return getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_DIVOCC") == 0 &&
           required && std::atoi(buffer) != 0;
#else
    const char *env = std::getenv("POLARISFLOW_EXP_DIVOCC");
    return env && std::atoi(env) != 0;
#endif
}

float occlusionMl() {
    float value = 100.0f;
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_OCCML") == 0 && required)
        value = float(std::atof(buffer));
#else
    if (const char *env = std::getenv("POLARISFLOW_EXP_OCCML"))
        value = float(std::atof(env));
#endif
    return value > 0.0f ? value : 100.0f;
}

int windowRadius() {
    int value = 0;
#ifdef _MSC_VER
    char buffer[8]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_WINDOW") == 0 && required)
        value = std::atoi(buffer);
#else
    if (const char *env = std::getenv("POLARISFLOW_EXP_WINDOW"))
        value = std::atoi(env);
#endif
    return std::clamp(value, 0, 2);
}

float windowReach(int radius) {
    float value = 0.0f;
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_WINDOW_REACH") == 0 &&
        required)
        value = float(std::atof(buffer));
#else
    if (const char *env = std::getenv("POLARISFLOW_EXP_WINDOW_REACH"))
        value = float(std::atof(env));
#endif
    return value > 0.0f ? value : float(radius) + 0.5f;
}

// MVU MakeVectorOcclusionMask on our block grid: a block is occluded when its
// vector converges towards its right/bottom neighbour. occl * 80/(ml*step*pel)
// saturates the 0..1 mask, matching ByteOccMask's occnorm scaling.
std::vector<float> divergenceOcclusion(const Field &field, int cols, int rows, int stride,
                                       int pel, float ml) {
    std::vector<float> occ(std::size_t(cols) * rows, 0.0f);
    const float norm = 80.0f / (ml * float(stride) * float(pel));
    for (int j = 0; j < rows; ++j)
        for (int i = 0; i < cols; ++i) {
            float worst = 0.0f;
            if (i + 1 < cols) {
                const int delta = field[j * cols + i].x - field[j * cols + i + 1].x;
                if (delta > 0)
                    worst = std::max(worst, float(delta) * norm);
            }
            if (j + 1 < rows) {
                const int delta = field[j * cols + i].y - field[(j + 1) * cols + i].y;
                if (delta > 0)
                    worst = std::max(worst, float(delta) * norm);
            }
            occ[std::size_t(j) * cols + i] = std::min(1.0f, worst);
        }
    return occ;
}

struct Cell {
    float x = 0, y = 0, weight = 0;
};
struct Axis {
    int first, second;
    float fraction;
};
Axis axis(float p, int count) {
    p = std::clamp(p, 0.f, float(count - 1));
    int i = int(p);
    return {i, std::min(i + 1, count - 1), p - i};
}
template <class F> void visit(Axis x, Axis y, int pitch, F f) {
    f(y.first * pitch + x.first, (1 - x.fraction) * (1 - y.fraction));
    f(y.first * pitch + x.second, x.fraction * (1 - y.fraction));
    f(y.second * pitch + x.first, (1 - x.fraction) * y.fraction);
    f(y.second * pitch + x.second, x.fraction * y.fraction);
}
using std::abs;
using std::clamp;
using std::max;
using std::min;
struct CpuWarp {
    int width, height, stride, phase;
    View first, second;
    std::span<const Projected> cells;
    int clipByte(int src, int k) { return src ? second[k] : first[k]; }
    Projected loadCell(int i) { return cells[i]; }
#include "../shaders/warp.inc"
};
} // namespace
Frame Matcher::warp(Size s, View a, View b, Search grid, int phase,
                    std::span<const Projected> cells) {
    CpuWarp kernel{s.width, s.height, grid.stride, phase, a, b, cells};
    Frame result(s.bytes());
    for (int i = 0; i < int(result.size()); ++i)
        result[i] = Byte(kernel.warpByte(i));
    return result;
}
Frame Pair::synthesize(double phase) const {
    const float t = float(phase);
    const int cols = grid_.columns(size_), rows = grid_.rows(size_), pitch = size_.width;
    std::vector<Cell> cells(cols * rows);
    const bool occluded = divOcclusionEnabled();
    const float ml = occlusionMl();
    const std::vector<float> occForward =
        occluded ? divergenceOcclusion(fields_.forward, cols, rows, grid_.stride, grid_.pel, ml)
                 : std::vector<float>{};
    const std::vector<float> occReverse =
        occluded ? divergenceOcclusion(fields_.reverse, cols, rows, grid_.stride, grid_.pel, ml)
                 : std::vector<float>{};
    // Project each direction to the requested time before combining it with its inverse.
    auto project = [&](const Field &src, const Field &back, float time, float sign,
                       const std::vector<float> &occ) {
        for (int j = 0; j < rows; ++j)
            for (int i = 0; i < cols; ++i) {
                Motion m = src[j * cols + i];
                float dx = float(m.x) / grid_.pel, dy = float(m.y) / grid_.pel;
                float gx = dx / grid_.stride, gy = dy / grid_.stride;
                int bi = std::clamp(int(std::round(i + gx)), 0, cols - 1);
                int bj = std::clamp(int(std::round(j + gy)), 0, rows - 1);
                Motion r = back[bj * cols + bi];
                float cycle = float(std::abs(m.x + r.x) + std::abs(m.y + r.y)) / grid_.pel;
                int area = std::min(block, pitch - i * grid_.stride) *
                           std::min(block, size_.height - j * grid_.stride);
                float error = float(m.sad) / area;
                // Discard a high residual only when the reverse direction also disagrees.
                if (error > 32 && cycle > 2)
                    continue;
                float trust = (1 - time) / (1 + cycle + error / 16);
                auto add = [&](int k, float w) {
                    // The occluding side only dominates as this direction's
                    // time grows; near the source frame the other side wins.
                    const float mask =
                        occ.empty() ? 1.0f
                                    : std::max(0.0f, 1.0f - occ[std::size_t(k)] * time);
                    Cell &cell = cells[k];
                    cell.x += w * trust * mask * sign * dx;
                    cell.y += w * trust * mask * sign * dy;
                    cell.weight += w * trust * mask;
                };
                const int radius = windowRadius();
                if (radius == 0) {
                    visit(axis(i + time * gx, cols), axis(j + time * gy, rows), cols, add);
                } else {
                    // Overlap window: spread each block's vote over a cosine
                    // kernel instead of the four nearest grid cells.
                    const float cx = i + time * gx, cy = j + time * gy;
                    const int x0 = std::max(0, int(std::floor(cx)) - radius);
                    const int x1 = std::min(cols - 1, int(std::floor(cx)) + radius + 1);
                    const int y0 = std::max(0, int(std::floor(cy)) - radius);
                    const int y1 = std::min(rows - 1, int(std::floor(cy)) + radius + 1);
                    const float reach = windowReach(radius);
                    for (int cj = y0; cj <= y1; ++cj)
                        for (int ci = x0; ci <= x1; ++ci) {
                            const float ddx = float(ci) - cx, ddy = float(cj) - cy;
                            const float distance = std::sqrt(ddx * ddx + ddy * ddy);
                            if (distance > reach)
                                continue;
                            const float w = 0.5f * (1.0f + std::cos(3.14159265f * distance / reach));
                            add(cj * cols + ci, w);
                        }
                }
            }
    };
    project(fields_.forward, fields_.reverse, t, 1, occForward);
    project(fields_.reverse, fields_.forward, 1 - t, -1, occReverse);
    std::vector<Projected> projected;
    projected.reserve(cells.size());
    for (const Cell &m : cells) {
        int weight = std::min(1024, int(std::lround(m.weight * 256)));
        float factor = weight ? weight * 256.f / m.weight : 0.f;
        projected.push_back(
            {int(std::lround(m.x * factor)), int(std::lround(m.y * factor)), weight});
    }
    return matcher_.warp(size_, a_, b_, grid_, int(std::lround(phase * 4096)), projected);
}
} // namespace polaris
