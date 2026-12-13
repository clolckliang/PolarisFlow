#include "polaris/flow.hpp"
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace polaris {
namespace {
bool mvuSearch() {
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    return getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_FRC_MVU") == 0 && required &&
           std::atoi(buffer) != 0;
#else
    const char *env = std::getenv("POLARISFLOW_FRC_MVU");
    return env && std::atoi(env) != 0;
#endif
}

int mvuLambda() {
    int value = 1000;
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_FRC_MVLAMBDA") == 0 && required)
        value = std::atoi(buffer);
#else
    if (const char *env = std::getenv("POLARISFLOW_FRC_MVLAMBDA"))
        value = std::atoi(env);
#endif
    return std::max(0, value);
}

int mvuLsad() {
    int value = 400;
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_FRC_LSAD") == 0 && required)
        value = std::atoi(buffer);
#else
    if (const char *env = std::getenv("POLARISFLOW_FRC_LSAD"))
        value = std::atoi(env);
#endif
    return std::max(0, value);
}

bool mvuLocal() {
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    return getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_FRC_MVU_LOCAL") == 0 &&
           required && std::atoi(buffer) != 0;
#else
    const char *env = std::getenv("POLARISFLOW_FRC_MVU_LOCAL");
    return env && std::atoi(env) != 0;
#endif
}

bool mvuPredMax() {
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    return getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_FRC_MVU_PREDMAX") == 0 &&
           required && std::atoi(buffer) != 0;
#else
    const char *env = std::getenv("POLARISFLOW_FRC_MVU_PREDMAX");
    return env && std::atoi(env) != 0;
#endif
}

int median3(int a, int b, int c) {
    return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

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
            // MVUtensils-style median predictor and coherence cost (off by default).
            const bool mvu = mvuSearch();
            int lambda = mvu ? mvuLambda() / (pel * pel) : 0;
            int px = 0, py = 0;
            int predictorSad = -1;
            int cxs[3]{}, cys[3]{};
            bool candidateKnown[3]{};
            if (mvu) {
                if (by == 0) {
                    // MVU lets the median degenerate to the previous block on
                    // the first row and disables the coherence term there.
                    if (bx > 0) {
                        px = result[bx - 1].x;
                        py = result[bx - 1].y;
                        cxs[0] = px;
                        cys[0] = py;
                        candidateKnown[0] = true;
                    }
                    lambda = 0;
                } else {
                    int xs[3]{}, ys[3]{};
                    int cSad[3]{};
                    auto addNeighbour = [&](int nx, int ny, int slot) {
                        if (nx < 0 || ny < 0 || nx >= cols || ny >= rows)
                            return;
                        if (ny == by && nx >= bx)
                            return;
                        const Motion &neighbour = result[ny * cols + nx];
                        xs[slot] = neighbour.x;
                        ys[slot] = neighbour.y;
                        cxs[slot] = neighbour.x;
                        cys[slot] = neighbour.y;
                        cSad[slot] = neighbour.sad;
                        candidateKnown[slot] = true;
                    };
                    addNeighbour(bx - 1, by, 0);
                    addNeighbour(bx, by - 1, 1);
                    addNeighbour(bx + 1, by - 1, 2);
                    px = median3(xs[0], xs[1], xs[2]);
                    py = median3(ys[0], ys[1], ys[2]);
                    if (mvuPredMax()) {
                        int worst = 0;
                        for (int i = 0; i < 3; ++i)
                            if (candidateKnown[i])
                                worst = std::max(worst, cSad[i]);
                        predictorSad = worst;
                    }
                }
            }
            Motion best{0, 0, std::numeric_limits<int>::max()};
            long long bestCost = std::numeric_limits<long long>::max();
            auto test = [&](int dx, int dy) {
                // Split the absolute coordinate so negative odd vectors round toward -infinity.
                int tx = (x * pel + dx) / pel, ty = (y * pel + dy) / pel;
                int fx = (x * pel + dx) % pel, fy = (y * pel + dy) % pel;
                if (tx < 0 || ty < 0 || tx + w + (fx ? 1 : 0) > s.width ||
                    ty + h + (fy ? 1 : 0) > s.height)
                    return;
                int sad = 0;
                for (int j = 0; j < h && sad <= bestCost; ++j) {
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
                long long cost = sad;
                if (mvu) {
                    const long long ddx = dx - px, ddy = dy - py;
                    cost += (static_cast<long long>(lambda) * (ddx * ddx + ddy * ddy)) >> 8;
                }
                int norm = dx * dx + dy * dy, old = best.x * best.x + best.y * best.y;
                if (cost < bestCost ||
                    (cost == bestCost &&
                     (norm < old ||
                      (norm == old && (dy < best.y || (dy == best.y && dx < best.x)))))) {
                    best = {dx, dy, sad};
                    bestCost = cost;
                }
            };
            if (mvu) {
                test(std::clamp(px, xmin * pel, xmax * pel),
                     std::clamp(py, ymin * pel, ymax * pel));
                // MVUtensils scales lambda down when the predictor already
                // matches badly, so occlusions and new detail keep their vectors.
                if (const int lsad = mvuLsad(); lsad > 0) {
                    const int sadForScale = predictorSad >= 0 ? predictorSad : best.sad;
                    const double scale =
                        double(lsad) / std::max<double>(lsad + (sadForScale >> 1), 1.0);
                    lambda = int(double(lambda) * scale * scale);
                }
            }
            const bool local = mvu && mvuLocal();
            Motion integerBest{0, 0, std::numeric_limits<int>::max()};
            if (local) {
                // MVU-style local search: predictors first, then a diamond
                // expansion that halves its step, then a sub-pixel pass.
                auto testClamped = [&](int dx, int dy) {
                    test(std::clamp(dx, xmin * pel, xmax * pel),
                         std::clamp(dy, ymin * pel, ymax * pel));
                };
                testClamped(0, 0);
                testClamped(px, py);
                for (int i = 0; i < 3; ++i)
                    if (candidateKnown[i])
                        testClamped(cxs[i], cys[i]);
                static constexpr int dirs[8][2] = {{1, 0},  {-1, 0}, {0, 1},  {0, -1},
                                                   {1, 1},  {1, -1}, {-1, 1}, {-1, -1}};
                int step = grid.radius;
                for (int iteration = 0; iteration < 64 && step >= 1; ++iteration) {
                    const int cx = best.x, cy = best.y;
                    for (const auto &dir : dirs)
                        testClamped(cx + dir[0] * step * pel, cy + dir[1] * step * pel);
                    if (best.x == cx && best.y == cy)
                        step /= 2;
                }
                if (pel == 2) {
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx)
                            if (dx || dy)
                                testClamped(best.x + dx, best.y + dy);
                }
            } else {
                for (int dy = ymin; dy <= ymax; ++dy)
                    for (int dx = xmin; dx <= xmax; ++dx) {
                        const Motion before = best;
                        test(dx * pel, dy * pel);
                        if (best.x != before.x || best.y != before.y ||
                            best.sad != before.sad)
                            integerBest = best;
                    }
                if (integerBest.sad == std::numeric_limits<int>::max())
                    integerBest = {0, 0, 0};
                if (pel == 2) {
                    // On repeated patterns the integer winner may be far from a true subpixel pan.
                    auto refine = [&](Motion center) {
                        for (int dy = std::max(2 * ymin, center.y - 1);
                             dy <= std::min(2 * ymax, center.y + 1); ++dy)
                            for (int dx = std::max(2 * xmin, center.x - 1);
                                 dx <= std::min(2 * xmax, center.x + 1); ++dx)
                                if (dy != center.y || dx != center.x)
                                    test(dx, dy);
                    };
                    if (mvu) {
                        refine(integerBest);
                        if (integerBest.x || integerBest.y)
                            refine({0, 0, 0});
                        refine({px, py, 0});
                    } else if (best.sad > 0) {
                        refine(best);
                        if (best.x || best.y)
                            refine({0, 0, 0});
                    }
                }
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
