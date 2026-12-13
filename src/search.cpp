#include "polaris/flow.hpp"
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace polaris {
namespace {
int cells(int length, int stride) {
    if (stride != 4 && stride != block)
        throw std::invalid_argument("unsupported block stride");
    return 1 + (std::max(0, length - block) + stride - 1) / stride;
}
Field direction(Size s, View a, View b, Search grid) {
    Field result;
    const int cols = grid.columns(s), rows = grid.rows(s), pel = grid.pel;
    result.reserve(cols * rows);
    for (int by = 0; by < rows; ++by)
        for (int bx = 0; bx < cols; ++bx) {
            int x = bx * grid.stride, y = by * grid.stride;
            int w = std::min(s.width - x, block), h = std::min(s.height - y, block);
            int xmin = std::max(-grid.radius, -x), xmax = std::min(grid.radius, s.width - w - x);
            int ymin = std::max(-grid.radius, -y), ymax = std::min(grid.radius, s.height - h - y);
            Motion best{0, 0, std::numeric_limits<int>::max()};
            auto test = [&](int dx, int dy) {
                // Split the absolute coordinate so negative odd vectors round toward -infinity.
                int tx = (x * pel + dx) / pel, ty = (y * pel + dy) / pel;
                int fx = (x * pel + dx) % pel, fy = (y * pel + dy) % pel;
                int sad = 0;
                for (int j = 0; j < h && sad <= best.sad; ++j) {
                    const Byte *src = a.data() + (y + j) * s.width + x;
                    const Byte *dst = b.data() + (ty + j) * s.width + tx;
                    if (!fx && !fy) {
                        for (int i = 0; i < w; ++i)
                            sad += std::abs(int(src[i]) - dst[i]);
                    } else {
                        const Byte *next = dst + fy * s.width;
                        for (int i = 0; i < w; ++i) {
                            int v = (dst[i] + dst[i + fx] + next[i] + next[i + fx] + 2) / 4;
                            sad += std::abs(int(src[i]) - v);
                        }
                    }
                }
                int norm = dx * dx + dy * dy, old = best.x * best.x + best.y * best.y;
                if (sad < best.sad ||
                    (sad == best.sad &&
                     (norm < old ||
                      (norm == old && (dy < best.y || (dy == best.y && dx < best.x))))))
                    best = {dx, dy, sad};
            };
            for (int dy = ymin; dy <= ymax; ++dy)
                for (int dx = xmin; dx <= xmax; ++dx)
                    test(dx * pel, dy * pel);
            if (pel == 2 && best.sad > 0) {
                // On repeated patterns the integer winner may be far from a true subpixel pan.
                auto refine = [&](Motion center) {
                    for (int dy = std::max(2 * ymin, center.y - 1);
                         dy <= std::min(2 * ymax, center.y + 1); ++dy)
                        for (int dx = std::max(2 * xmin, center.x - 1);
                             dx <= std::min(2 * xmax, center.x + 1); ++dx)
                            if (dy != center.y || dx != center.x)
                                test(dx, dy);
                };
                const Motion integer = best;
                refine(integer);
                if (integer.x || integer.y)
                    refine({0, 0, 0});
            }
            result.push_back(best);
        }
    return result;
}
} // namespace
int Search::columns(Size s) const {
    s.pixels();
    return cells(s.width, stride);
}
int Search::rows(Size s) const {
    s.pixels();
    return cells(s.height, stride);
}
int Search::count(Size s) const {
    return columns(s) * rows(s);
}
void validate(Size s, View a, View b, Search grid) {
    if (a.size() != std::size_t(s.bytes()) || b.size() != a.size() || grid.radius < 0 ||
        grid.radius > 16 || (grid.pel != 1 && grid.pel != 2))
        throw std::invalid_argument("bad NV12 size, search radius or precision");
    grid.count(s);
}
Fields CpuMatcher::estimate(Size s, View a, View b, Search grid) {
    validate(s, a, b, grid);
    return {direction(s, a, b, grid), direction(s, b, a, grid)};
}
} // namespace polaris
