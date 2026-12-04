#include <algorithm>
#include <cmath>
#include <cstddef>
#include <random>
#include <vector>

#include "../src/canvas.h"
#include "check.h"

namespace {
// fill_round and outline_round as they were before painting only the corners and the ring: the per-pixel reference.
double ref_corner_dist(int p, int p0, int p1, double r) {
    const double mid = p + 0.5;
    if (mid < p0 + r) return p0 + r - mid;
    if (mid > p1 - r) return mid - (p1 - r);
    return 0.0;
}
void ref_blend(unsigned char *p, Col c, unsigned char a, double cov) {
    const int al = static_cast<int>(std::lround(cov * 255.0));
    const auto ca = static_cast<unsigned char>(std::lround(cov * a));
    if (p[3] == 0) {
        p[0] = c.r;
        p[1] = c.g;
        p[2] = c.b;
        p[3] = ca;
        return;
    }
    p[0] = static_cast<unsigned char>((p[0] * (255 - al) + c.r * al) / 255);
    p[1] = static_cast<unsigned char>((p[1] * (255 - al) + c.g * al) / 255);
    p[2] = static_cast<unsigned char>((p[2] * (255 - al) + c.b * al) / 255);
    p[3] = std::max(p[3], ca);
}
void ref_fill_round(Canvas &cv, int x0, int y0, int x1, int y1, int r, Col c, unsigned char a = 255) {
    if (x0 >= x1 || y0 >= y1) return;
    r = std::clamp(r, 0, std::min(x1 - x0, y1 - y0) / 2);
    if (r <= 0) {
        cv.fill(x0, y0, x1, y1, c, a);
        return;
    }
    const double rf = r;
    for (int y = std::max(y0, 0); y < std::min(y1, kTex); y++) {
        const double dy = ref_corner_dist(y, y0, y1, rf);
        for (int x = std::max(x0, 0); x < std::min(x1, kTex); x++) {
            const double dx = ref_corner_dist(x, x0, x1, rf);
            unsigned char *p = &cv.px[(static_cast<size_t>(y) * kTex + x) * 4];
            if (dx == 0.0 || dy == 0.0) {
                p[0] = c.r;
                p[1] = c.g;
                p[2] = c.b;
                p[3] = a;
                continue;
            }
            const double d = std::hypot(dx, dy) - rf;
            if (d < 0.5) ref_blend(p, c, a, std::clamp(0.5 - d, 0.0, 1.0));
        }
    }
}
} // namespace

TEST(rounded_rects_match_the_per_pixel_reference) {
    std::mt19937 rng(7); // NOLINT(bugprone-random-generator-seed): fixed so a failure reproduces
    auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    Canvas got, want;
    int differ = 0;
    for (int i = 0; i < 400; i++) {
        // Mostly near the texture edges and small, so clipping and clamped radii come up often.
        const int x0 = pick(-40, kTex - 10), y0 = pick(-40, kTex - 10);
        const int x1 = x0 + pick(-2, i % 4 ? 90 : 400), y1 = y0 + pick(-2, i % 3 ? 90 : 400);
        const int r = pick(-2, 60), t = pick(-1, 30);
        const Col c{static_cast<unsigned char>(pick(0, 255)), static_cast<unsigned char>(pick(0, 255)), 90};
        const Col e{30, static_cast<unsigned char>(pick(0, 255)), 200};
        const auto a = static_cast<unsigned char>(i % 5 ? 255 : pick(0, 255));
        if (i % 2) {
            got.fill_round(x0, y0, x1, y1, r, c, a);
            ref_fill_round(want, x0, y0, x1, y1, r, c, a);
        } else {
            got.outline_round(x0, y0, x1, y1, r, t, e, c);
            ref_fill_round(want, x0, y0, x1, y1, r, e);
            ref_fill_round(want, x0 + t, y0 + t, x1 - t, y1 - t, std::max(0, r - t), c);
        }
        if (got.px != want.px) {
            differ++;
            got.px = want.px;
        }
    }
    CHECK(differ == 0);
}
