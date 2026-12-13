#include "polaris/flow.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace polaris {
namespace {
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

int mergeMinAverage() {
    int value = 0;
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_MERGE_MIN") == 0 && required)
        value = std::atoi(buffer);
#else
    if (const char *env = std::getenv("POLARISFLOW_EXP_MERGE_MIN"))
        value = std::atoi(env);
#endif
    return std::max(0, value);
}

int mergePoints() {
    int value = 4;
#ifdef _MSC_VER
    char buffer[16]{};
    size_t required = 0;
    if (getenv_s(&required, buffer, sizeof(buffer), "POLARISFLOW_EXP_MERGE_POINTS") == 0 && required)
        value = std::atoi(buffer);
#else
    if (const char *env = std::getenv("POLARISFLOW_EXP_MERGE_POINTS"))
        value = std::atoi(env);
#endif
    return value >= 4 ? 4 : 1;
}

// Each level is legal NV12. Only luma participates in the search.
// Check nearby coarse hypotheses against the *original* luma at the fine block.
// Keep the finer solution on ties. Each hypothesis is an integer displacement here.
void merge(Size s, View src, View dst, Field &fine, Size low, const Field &coarse, int scale,
           int limit) {
    Search grid{4, 4, 2};
    const int cols = grid.columns(low), rows = grid.rows(low);
    for (int y = 0, index = 0; y < s.height; y += block)
        for (int x = 0; x < s.width; x += block, ++index) {
            Motion &best = fine[index];
            if (!best.sad)
                continue;
            int w = std::min(block, s.width - x), h = std::min(block, s.height - y);
            // MVU's badsad idea: only retry blocks whose fine match is poor.
            static const int minAverage = mergeMinAverage();
            if (best.sad <= minAverage * w * h)
                continue;
            static const int points = mergePoints();
            int gx = (x + block / 2) / (4 * scale) - 1;
            int gy = (y + block / 2) / (4 * scale) - 1;
            if (points < 4) {
                gx += 1;
                gy += 1;
            }
            const int gxEnd = points < 4 ? gx : gx + 1;
            const int gyEnd = points < 4 ? gy : gy + 1;
            for (int j = std::max(0, gy); j <= std::min(gyEnd, rows - 1); ++j)
                for (int i = std::max(0, gx); i <= std::min(gxEnd, cols - 1); ++i) {
                    auto m = coarse[j * cols + i];
                    int dx = m.x * scale / 2, dy = m.y * scale / 2;
                    if (std::abs(dx) > limit || std::abs(dy) > limit || x + dx < 0 ||
                        x + dx + w > s.width || y + dy < 0 || y + dy + h > s.height ||
                        (std::abs(dx) <= 4 && std::abs(dy) <= 4))
                        continue;
                    int sad = 0;
                    for (int v = 0; v < h && sad < best.sad; ++v) {
                        int pos = (y + v) * s.width + x, target = pos + dy * s.width + dx;
                        for (int u = 0; u < w; ++u)
                            sad += std::abs(int(src[pos + u]) - dst[target + u]);
                    }
                    if (sad < best.sad)
                        best = {dx * 2, dy * 2, sad};
                }
        }
}
} // namespace

void Pair::collectCoarse(int limitOverride) {
    const int limit = limitOverride > 0 ? limitOverride : grid_.radius;
    const int maxScale = hierarchicalScales();
    Size from = size_;
    Frame a, b;
    coarse_.clear();
    for (int scale : {2, 4}) {
        if (scale > maxScale)
            break;
        if (limit <= 2 * scale || from.width < 16 || from.height < 16)
            break;
        Size low{(from.width + 3) / 4 * 2, (from.height + 3) / 4 * 2};
        a = reduceFrame(from, scale == 2 ? a_ : View(a), low);
        b = reduceFrame(from, scale == 2 ? b_ : View(b), low);
        Search grid{std::min(coarseRadiusCap(), (limit + scale - 1) / scale), 4, 2};
        auto coarse = matcher_.estimate(low, a, b, grid);
        verify(low, coarse, grid);
        // Keep the coarse fields only: the reduced frames are no longer needed
        // and dropping them frees the buffers before the fine estimate.
        coarse_.push_back({low, std::move(coarse), scale, grid});
        from = low;
    }
}

void Pair::mergeCoarse(int limitOverride) {
    const int limit = limitOverride > 0 ? limitOverride : grid_.radius;
    for (auto &level : coarse_) {
        merge(size_, a_, b_, fields_.forward, level.size, level.fields.forward, level.scale,
              limit);
        merge(size_, b_, a_, fields_.reverse, level.size, level.fields.reverse, level.scale,
              limit);
    }
}

void Pair::extendSearch(int limitOverride) {
    collectCoarse(limitOverride);
    mergeCoarse(limitOverride);
}
} // namespace polaris

