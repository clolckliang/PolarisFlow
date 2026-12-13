#include "polaris/flow.hpp"
#include <algorithm>
#include <cmath>
namespace polaris {
namespace {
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
    // Project each direction to the requested time before combining it with its inverse.
    auto project = [&](const Field &src, const Field &back, float time, float sign) {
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
                visit(axis(i + time * gx, cols), axis(j + time * gy, rows), cols,
                      [&](int k, float w) {
                          Cell &cell = cells[k];
                          cell.x += w * trust * sign * dx;
                          cell.y += w * trust * sign * dy;
                          cell.weight += w * trust;
                      });
            }
    };
    project(fields_.forward, fields_.reverse, t, 1);
    project(fields_.reverse, fields_.forward, 1 - t, -1);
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
