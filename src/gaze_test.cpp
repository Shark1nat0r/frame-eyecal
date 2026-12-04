#include "gaze_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "common.h"
#include "geometry.h"
#include "targets.h"
#include "test_result.h"

namespace {
constexpr double kRestDeg = 2.5; // rest: all samples in last kRestS within this of mean
constexpr double kRestS = 0.15;
constexpr double kMoveDeg = 2.0; // moved: distance from onset gaze
constexpr double kJumpDeg = 3.0; // skip move requirement when consecutive dots are closer
constexpr double kAdaptS = 2.0; // pupil adaptation wait on first dot of each brightness
// Pursuit dot: 1 circle of radius d.yaw centred at (0, d.pitch) at kPursuitSpeed, starting after rest.
constexpr double kPursuitTurn8 = 6; // s per turn at 8° radius
constexpr double kPursuitSpeed = 360 * 8 / kPursuitTurn8 * kDeg; // deg/s
constexpr double kMovingSkipS = 1; // s skipped at pursuit start while eyes catch up
constexpr int kMovingSkipFrames = 72; // fallback when sample timestamps are absent
double pursuit_turn(const Dot &d) { return kPursuitTurn8 * d.yaw / 8; }
constexpr size_t kHistMax = 64;
constexpr double kExcursion = 3.0; // deg from fixation median; excluded as blink/glitch
constexpr int kMinSamples = 5; // min unique eye samples to score a fixation

double angle(V3 a, V3 b) { return acos(std::min(1.0, std::max(-1.0, dot(a, b)))) / kDeg; }
V3 dir(const Dot &d) { return target_point({d.yaw, d.pitch}, 1); }

// 9 unseen test directions (row-major): >= 4.0° from all custom cal dots and >= 4.1° from all stock click points.
constexpr std::array<double, 2> kGridPos[kGrid] = {
    {-11, 9}, {0, 8}, {11, 9}, {-11, -1}, {0, -6}, {11, -1}, {-11, -14}, {0, -11}, {11, -14},
};

// Dark/bright: 5 key points; medium: 2 passes over 3x3 grid with all consecutive jumps >= 14.8°.
std::vector<Dot> make_quick_dots() {
    static constexpr int kKeys[] = {4, 0, 2, 8, 6};
    static constexpr int kMedOrder[] = {4, 2, 6, 1, 8, 3, 5, 0, 7, 1, 6, 8, 2, 4, 0, 5, 7, 3};
    std::vector<Dot> d;
    auto add = [&](const int *cells, size_t n, float bg) {
        for (size_t i = 0; i < n; i++) {
            const int c = cells[i];
            d.push_back({kGridPos[c][0], kGridPos[c][1], bg, kDotDist, DotKind::FIX, i == 0 ? kAdaptS : 0, c});
        }
    };
    add(kKeys, std::size(kKeys), kDark);
    add(kMedOrder, std::size(kMedOrder), kMedium);
    d.push_back({8, -2, kMedium, kDotDist, DotKind::PURSUIT, 0, -1});
    add(kKeys, std::size(kKeys), kBright);
    return d;
}

double mean(const std::vector<double> &v) {
    if (v.empty()) return NAN;
    double s = 0;
    for (double x : v) s += x;
    return s / static_cast<double>(v.size());
}
} // namespace

const std::vector<Dot> &quick_dots() {
    static const std::vector<Dot> d = make_quick_dots();
    return d;
}

const std::vector<Dot> &custom_cal_dots() {
    static const std::vector<Dot> d = [] {
        // Dark/bright sample centre + mid-ring (+-8, +4/-8) for clean pupil-size contrast without overweighting outer
        // corners; medium covers the full-FOV boundary (+-15, +12 / -15).
        static const double keys[][2] = {{0, -2}, {-8, 4}, {8, 4}, {8, -8}, {-8, -8}};
        static const double med[][2] = {{0, -2},  {-15, 12}, {0, 12},    {15, 12}, {15, -2}, {6, -2},
                                        {-6, -2}, {-15, -2}, {-15, -15}, {0, -15}, {15, -15}};
        std::vector<Dot> v;
        auto add = [&](const double (*pts)[2], size_t n, float bg) {
            for (size_t i = 0; i < n; i++)
                v.push_back({pts[i][0], pts[i][1], bg, kDotDist, DotKind::FIX, i == 0 ? kAdaptS : 0, -1});
        };
        add(keys, std::size(keys), kDark);
        add(med, std::size(med), kMedium);
        add(keys, std::size(keys), kBright);
        return v;
    }();
    return d;
}

void QuickRun::reset_dot(double t) {
    shown = t;
    rec = false;
    rest = moved = have_onset = was_forced = false;
    hist.clear();
    const auto &dots = *dots_;
    need_move = on_dot() && dots[cur].settle_min <= 0;
    if (need_move && cur > 0) need_move = angle(dir(dots[cur - 1]), dir(dots[cur])) >= kJumpDeg;
}

void QuickRun::start(double t, const std::vector<Dot> &dots, RunTiming timing) {
    dots_ = &dots;
    tm = timing;
    cur = -1;
    reset_dot(t);
}

void QuickRun::next(double t) {
    cur++;
    reset_dot(t);
}

void QuickRun::restart_dot() { reset_dot(-1); }

QuickRun::Step QuickRun::step(double t) {
    const int before = cur;
    const bool was_rec = rec;
    advance(t);
    return {before >= 0 && cur != before ? before : -1, rec && !was_rec};
}

void QuickRun::advance(double t) {
    const auto &dots = *dots_;
    if (shown < 0) shown = t;
    if (cur < 0) {
        if (t - shown > tm.lead) next(t);
        return;
    }
    if (done()) return;
    if (rec && t - rec_start > (dots[cur].kind == DotKind::PURSUIT ? pursuit_turn(dots[cur]) : tm.record)) next(t);
    if (done() || rec) return;
    const Dot &n = dots[cur];
    const double smin = std::max(n.settle_min, tm.settle_min);
    const bool ready = rest && (moved || !need_move);
    const double el = t - shown;
    if (el > smin + tm.settle_max || (el > smin && ready)) {
        rec = true;
        rec_start = t;
        was_forced = !ready;
    }
}

void QuickRun::gaze(double t, bool valid, V3 g, int64_t st) {
    if (!on_dot()) return;
    if (!valid) {
        rest = false;
        hist.clear();
        return;
    }
    if (!fresh_sample(st, prev_st)) return; // repeated frame
    if (!have_onset) {
        onset = g;
        have_onset = true;
    }
    if (angle(g, onset) > kMoveDeg) moved = true;
    if (hist.size() == kHistMax) hist.pop_front();
    hist.push_back({g, t});
    size_t i0 = hist.size();
    while (i0 > 0 && t - hist[i0 - 1].t <= kRestS) i0--;
    rest = false;
    if (hist.size() - i0 >= 4 && t - hist[i0].t >= kRestS * 3 / 4) {
        V3 m{0, 0, 0};
        for (size_t i = i0; i < hist.size(); i++) m = m + hist[i].g;
        m = normalized(m);
        rest = std::all_of(hist.begin() + static_cast<std::ptrdiff_t>(i0), hist.end(),
                           [&](const Hist &h) { return angle(m, h.g) <= kRestDeg; });
    }
}

int QuickRun::phase() const {
    if (!rec || !on_dot()) return 0;
    return (*dots_)[cur].kind == DotKind::PURSUIT ? 2 : 1;
}

double QuickRun::pursuit_angle(double t) const {
    if (!on_dot() || (*dots_)[cur].kind != DotKind::PURSUIT) return NAN;
    const double el = rec ? t - rec_start : 0, turn = pursuit_turn((*dots_)[cur]);
    return el > 0 && el <= turn ? 360 * kDeg * el / turn : 0;
}

Dot QuickRun::now(double t) const {
    const auto &dots = *dots_;
    if (!on_dot()) return {0, 0, dots[0].bg, kDotDist, DotKind::FIX, 0, -1};
    Dot d = dots[cur];
    if (d.kind == DotKind::PURSUIT) {
        const double a = pursuit_angle(t), r = d.yaw;
        d.yaw = r * cos(a);
        d.pitch += r * sin(a);
    }
    return d;
}

float QuickRun::bg() const {
    const auto &dots = *dots_;
    return on_dot() ? dots[cur].bg : dots[0].bg;
}

namespace {
struct Fix {
    int dot;
    double bh, bv, acc, prec;
    bool forced;
};

bool fixation(const std::vector<const Sample *> &s, int dot, Fix &out) {
    std::vector<double> h, v;
    int64_t last = -1;
    for (const auto *x : s) {
        if (x->phase != 1 || !x->valid) continue;
        if (!fresh_sample(x->st, last)) continue;
        h.push_back(x->eh);
        v.push_back(x->ev);
    }
    if (h.size() < kMinSamples) return false;
    const double mh = median(h), mv = median(v);
    double ss = 0;
    int n = 0;
    for (size_t i = 0; i < h.size(); i++) {
        const double d = hypot(h[i] - mh, v[i] - mv);
        if (d > kExcursion) continue;
        ss += d * d;
        n++;
    }
    out = {dot, mh, mv, hypot(mh, mv), n ? sqrt(ss / n) : NAN, s.back()->forced};
    return true;
}

std::vector<Fix> fixations(const std::vector<Sample> &samples) {
    const auto &dots = quick_dots();
    std::vector<std::vector<const Sample *>> by_dot(dots.size());
    for (const auto &x : samples)
        if (x.dot >= 0 && static_cast<size_t>(x.dot) < dots.size()) by_dot[x.dot].push_back(&x);
    std::vector<Fix> fx;
    for (size_t k = 0; k < dots.size(); k++) {
        Fix f{};
        if (dots[k].kind == DotKind::FIX && !by_dot[k].empty() && fixation(by_dot[k], static_cast<int>(k), f))
            fx.push_back(f);
    }
    return fx;
}

void breakdown(const std::vector<Fix> &fx, TestResult &r) {
    const auto &dots = quick_dots();
    std::vector<double> cells[kGrid], dark, bright;
    for (const auto &f : fx) {
        if (f.forced) continue;
        const Dot &d = dots[f.dot];
        if (d.bg == kDark) dark.push_back(f.acc);
        else if (d.bg == kBright) bright.push_back(f.acc);
        else if (d.cell >= 0 && d.cell < kGrid) cells[d.cell].push_back(f.acc);
    }
    for (int g = 0; g < kGrid; g++) r.grid[g] = cells[g].empty() ? -1 : mean(cells[g]);
    r.dark = dark.empty() ? -1 : mean(dark);
    r.bright = bright.empty() ? -1 : mean(bright);
}

// Gaze lag (ms) along pursuit tangent (-sin, cos), skipping initial catch-up; -1 if too few samples.
double delay_ms(const std::vector<Sample> &samples) {
    std::vector<double> along;
    int64_t st0 = 0, last = -1;
    int n = 0;
    for (const auto &x : samples) {
        if (x.phase != 2 || !x.valid || std::isnan(x.ang)) continue;
        if (!fresh_sample(x.st, last)) continue;
        if (st0 == 0) st0 = x.st;
        const bool early =
            x.st != 0 && st0 != 0 ? static_cast<double>(x.st - st0) * 1e-9 < kMovingSkipS : n < kMovingSkipFrames;
        n++;
        if (!early) along.push_back(-x.eh * sin(x.ang) + x.ev * cos(x.ang));
    }
    if (static_cast<int>(along.size()) < kMinSamples) return -1;
    return std::max(0.0, -median(along) / kPursuitSpeed * 1000);
}
} // namespace

bool evaluate(const std::vector<Sample> &samples, TestResult &r) {
    const auto &dots = quick_dots();
    const std::vector<Fix> fx = fixations(samples);
    // Medium-grey dots; fall back to forced if none unforced.
    auto scored = [&](bool with_forced) {
        std::vector<const Fix *> v;
        for (const auto &f : fx)
            if (dots[f.dot].bg == kMedium && (with_forced || !f.forced)) v.push_back(&f);
        return v;
    };
    auto main = scored(false);
    if (main.empty()) main = scored(true);
    if (main.empty()) return false;
    std::vector<double> acc, bh, bv, prec;
    for (const auto *f : main) {
        acc.push_back(f->acc);
        bh.push_back(f->bh);
        bv.push_back(f->bv);
    }
    r.acc = mean(acc);
    r.bh = mean(bh);
    r.bv = mean(bv);
    breakdown(fx, r);
    for (const auto &f : fx)
        if (!std::isnan(f.prec)) prec.push_back(f.prec);
    r.prec = prec.empty() ? NAN : median(prec);
    r.delay = delay_ms(samples);
    r.forced = static_cast<int>(std::count_if(fx.begin(), fx.end(), [](const Fix &f) { return f.forced; }));
    return true;
}
