#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

#include "../src/gaze_test.h"
#include "../src/geometry.h"
#include "../src/targets.h"
#include "../src/test_result.h"
#include "check.h"

namespace {
struct Sim {
    std::vector<Sample> samples;
    double seconds = 0, t_done = 0; // t_done: time from start until done()
    bool finished = false;
    std::vector<int> left, rec_on; // QuickRun::step events: dots finished, dots whose recording began
};
Sim simulate(const std::function<void(const Dot &, double &, double &)> &off, double noise = 0.1,
             const std::function<bool(int, double)> &valid = nullptr, double lag = 0,
             const std::vector<Dot> &dots = quick_dots(), RunTiming timing = kQuickTiming) {
    Sim s;
    QuickRun run;
    const double t0 = 1000, dt = 1.0 / 90;
    run.start(t0, dots, timing);
    int last_dot = -2;
    double shown = t0;
    for (int f = 0; f < 90 * 240 && !run.done(); f++) {
        const double t = t0 + f * dt;
        const QuickRun::Step ev = run.step(t);
        if (ev.left >= 0) s.left.push_back(ev.left);
        if (ev.rec_started) s.rec_on.push_back(run.dot());
        if (run.done()) {
            s.t_done = t - t0;
            break;
        }
        if (run.dot() != last_dot) {
            last_dot = run.dot();
            shown = t;
        }
        if (run.dot() < 0) continue;
        const Dot d = run.now(t);
        double h = 0, v = 0;
        off(d, h, v);
        const Dot seen = run.now(t - lag);
        h += noise * sin(f * 1.7);
        v += noise * cos(f * 2.3);
        const bool arrived = t - shown >= 0.25;
        Target aim{seen.yaw + h, seen.pitch + v};
        if (!arrived) aim = run.dot() > 0 ? Target{dots[run.dot() - 1].yaw, dots[run.dot() - 1].pitch} : Target{0, 0};
        const bool ok = !valid || valid(run.dot(), t - shown);
        const auto st = static_cast<int64_t>(t * 1e9);
        Sample x{run.dot(), run.phase(), run.forced(), st, ok, 0, 0, run.pursuit_angle(t)};
        const V3 g = target_point(aim, 1);
        if (ok) gaze_error(g, {0, 0, 0}, {d.yaw, d.pitch}, 1, x.eh, x.ev);
        s.samples.push_back(x);
        run.gaze(t, ok, g, st);
    }
    s.finished = run.done();
    s.seconds = s.finished ? static_cast<double>(s.samples.size()) * dt : 0;
    return s;
}
} // namespace

TEST(quick_dots_are_a_two_visit_3x3_grid) {
    const auto &d = quick_dots();
    CHECK(d.size() == 5 + 2 * kGrid + 1 + 5);
    int dark = 0, bright = 0, pursuit = 0, visits[kGrid] = {};
    for (size_t i = 0; i < d.size(); i++) {
        const auto &x = d[i];
        CHECK(x.dist == kDotDist);
        if (x.kind == DotKind::PURSUIT) {
            pursuit++;
            continue;
        }
        CHECK(x.cell >= 0 && x.cell < kGrid);
        if (x.bg == kDark) {
            dark++;
        } else if (x.bg == kBright) {
            bright++;
        } else {
            if (x.cell >= 0 && x.cell < kGrid) visits[x.cell]++;
            if (i > 0 && d[i - 1].bg == kMedium && d[i - 1].kind == DotKind::FIX)
                CHECK(std::hypot(x.yaw - d[i - 1].yaw, x.pitch - d[i - 1].pitch) >= 14.0);
        }
    }
    CHECK(dark == 5 && bright == 5 && pursuit == 1);
    for (int v : visits) CHECK(v == 2);
    CHECK(d.front().bg == kDark && d.back().bg == kBright);
}

TEST(simulated_run_recovers_a_constant_offset) {
    auto s = simulate([](const Dot &, double &h, double &v) {
        h = 1;
        v = -0.5;
    });
    CHECK(s.finished);
    CHECK(s.seconds > 35 && s.seconds < 55);
    TestResult r;
    CHECK(evaluate(s.samples, r));
    const double want = std::hypot(1, 0.5);
    CHECK_NEAR(r.acc, want, 0.05);
    CHECK_NEAR(r.bh, 1, 0.05);
    CHECK_NEAR(r.bv, -0.5, 0.05);
    for (double g : r.grid) CHECK_NEAR(g, want, 0.05);
    CHECK_NEAR(r.dark, want, 0.05);
    CHECK_NEAR(r.bright, want, 0.05);
    CHECK(r.forced == 0);
    CHECK(r.prec < 0.2);
}

TEST(step_reports_each_dot_once_recording_then_leaving) {
    const Sim s = simulate([](const Dot &, double &, double &) {});
    CHECK(s.finished);
    std::vector<int> all(quick_dots().size());
    for (size_t i = 0; i < all.size(); i++) all[i] = static_cast<int>(i);
    CHECK(s.left == all);
    CHECK(s.rec_on == all);
}

TEST(simulated_run_scores_grid_and_brightness_apart) {
    auto s = simulate([](const Dot &d, double &h, double &v) {
        h = 0;
        if (d.kind == DotKind::PURSUIT) v = 0;
        else if (d.bg == kDark) v = 2;
        else if (d.bg == kBright) v = 3;
        else v = 0.5 + 0.3 * d.cell;
    });
    TestResult r;
    CHECK(evaluate(s.samples, r));
    double sum = 0;
    for (int c = 0; c < kGrid; c++) {
        const double want = 0.5 + 0.3 * c;
        CHECK_NEAR(r.grid[c], want, 0.05);
        sum += want;
    }
    CHECK_NEAR(r.dark, 2, 0.05);
    CHECK_NEAR(r.bright, 3, 0.05);
    CHECK_NEAR(r.acc, sum / kGrid, 0.05);
}

TEST(a_gaze_that_never_rests_is_forced_but_still_scored) {
    auto s = simulate([](const Dot &, double &h, double &v) { h = v = 0; }, 4);
    CHECK(s.finished);
    TestResult r;
    CHECK(evaluate(s.samples, r));
    CHECK(r.forced > 20);
}

TEST(lost_gaze_does_not_count_as_offset) {
    auto s = simulate([](const Dot &, double &h, double &v) { h = v = 0; }, 0.1,
                      [](int, double el) { return el <= 1.0 || el >= 1.05; });
    TestResult r;
    CHECK(evaluate(s.samples, r));
    CHECK(r.acc < 0.2);
}

namespace {
void fix(std::vector<Sample> &s, int k, int n, double h, double v, int64_t &st, bool forced = false) {
    for (int i = 0; i < n; i++) s.push_back({k, 1, forced, st++, true, h, v});
}
int first_medium_scored() {
    const auto &d = quick_dots();
    for (size_t k = 0; k < d.size(); k++)
        if (d[k].bg == kMedium && d[k].kind == DotKind::FIX) return static_cast<int>(k);
    return -1;
}
} // namespace

TEST(evaluate_uses_the_median_and_leaves_excursions_out_of_precision) {
    const int k = first_medium_scored();
    std::vector<Sample> s;
    int64_t st = 1;
    fix(s, k, 9, 1, 0, st);
    fix(s, k, 2, 20, 0, st);
    TestResult r;
    CHECK(evaluate(s, r));
    CHECK_NEAR(r.acc, 1, 1e-9);
    CHECK_NEAR(r.prec, 0, 1e-9);
}

TEST(evaluate_counts_a_repeated_eye_sample_once) {
    const int k = first_medium_scored();
    std::vector<Sample> s;
    int64_t st = 1;
    fix(s, k, 3, 1, 0, st);
    for (int i = 0; i < 6; i++) s.push_back({k, 1, false, st - 1, true, 50, 0});
    TestResult r;
    CHECK(!evaluate(s, r));
    fix(s, k, 2, 1, 0, st);
    CHECK(evaluate(s, r));
    CHECK_NEAR(r.acc, 1, 1e-9);
}

TEST(evaluate_leaves_forced_dots_out_unless_nothing_else_is_left) {
    const int k = first_medium_scored();
    std::vector<Sample> s;
    int64_t st = 1;
    fix(s, k, 10, 3, 0, st, true);
    TestResult r;
    CHECK(evaluate(s, r));
    CHECK_NEAR(r.acc, 3, 1e-9);
    CHECK(r.forced == 1);
    CHECK(r.grid[quick_dots()[k].cell] < 0);
    fix(s, k + 1, 10, 1, 0, st);
    CHECK(evaluate(s, r));
    CHECK_NEAR(r.acc, 1, 1e-9);
}

TEST(evaluate_ignores_settling_frames_and_the_moving_dot) {
    const auto &d = quick_dots();
    const int k = first_medium_scored();
    int pursuit = -1;
    for (size_t i = 0; i < d.size(); i++)
        if (d[i].kind == DotKind::PURSUIT) pursuit = static_cast<int>(i);
    std::vector<Sample> s;
    s.reserve(50);
    int64_t st = 1;
    for (int i = 0; i < 20; i++) s.push_back({k, 0, false, st++, true, 9, 9});
    fix(s, k, 10, 1, 0, st);
    for (int i = 0; i < 20; i++) s.push_back({pursuit, 2, false, st++, true, 9, 9});
    TestResult r;
    CHECK(evaluate(s, r));
    CHECK_NEAR(r.acc, 1, 1e-9);
}

TEST(evaluate_scores_dark_and_bright_apart) {
    const auto &d = quick_dots();
    std::vector<Sample> s;
    int64_t st = 1;
    for (size_t k = 0; k < d.size(); k++)
        if (d[k].bg == kDark) fix(s, static_cast<int>(k), 10, 2, 0, st);
    fix(s, first_medium_scored(), 10, 1, 0, st);
    TestResult r;
    CHECK(evaluate(s, r));
    CHECK_NEAR(r.dark, 2, 1e-9);
    CHECK(r.bright < 0);
}

TEST(evaluate_without_gaze_fails) {
    TestResult r;
    CHECK(!evaluate({}, r));
    CHECK(!evaluate({{first_medium_scored(), 1, false, 1, false, 0, 0}}, r));
}

TEST(restart_dot_waits_again) {
    QuickRun run;
    run.start(0);
    run.step(kLeadS + 0.1);
    CHECK(run.dot() == 0);
    run.step(10);
    CHECK(run.recording() && run.forced());
    run.restart_dot();
    CHECK(!run.recording() && run.dot() == 0);
    run.step(20);
    CHECK(!run.recording());
}

TEST(test_dots_are_in_no_calibration) {
    const auto &cal = custom_cal_dots();
    for (const auto &d : quick_dots()) {
        if (d.kind != DotKind::FIX) continue;
        for (const auto &c : cal) CHECK(std::hypot(d.yaw - c.yaw, d.pitch - c.pitch) >= 4.0);
        for (const int k : kCalOrder) CHECK(std::hypot(d.yaw - kTargets[k].yaw, d.pitch - kTargets[k].pitch) >= 4.0);
    }
}

TEST(custom_cal_is_one_short_full_fov_round) {
    const auto &cal = custom_cal_dots();
    CHECK(cal.size() == 21);
    int dark = 0, med = 0, bright = 0;
    double min_y = 0, max_y = 0, min_p = 0, max_p = 0;
    for (const auto &d : cal) {
        CHECK(d.kind == DotKind::FIX && d.dist == kDotDist && d.cell == -1);
        dark += d.bg == kDark;
        med += d.bg == kMedium;
        bright += d.bg == kBright;
        min_y = std::min(min_y, d.yaw);
        max_y = std::max(max_y, d.yaw);
        min_p = std::min(min_p, d.pitch);
        max_p = std::max(max_p, d.pitch);
    }
    CHECK(dark == 5 && med == 11 && bright == 5);
    CHECK(cal.front().bg == kDark && cal.back().bg == kBright);
    CHECK(min_y <= -15 && max_y >= 15 && min_p <= -15 && max_p >= 12);
    int outer_corners = 0;
    for (size_t i = 0; i < cal.size(); i++) {
        if (std::fabs(cal[i].yaw) >= 15 && (cal[i].pitch >= 12 || cal[i].pitch <= -15)) outer_corners++;
        if (i > 0) CHECK(std::hypot(cal[i].yaw - cal[i - 1].yaw, cal[i].pitch - cal[i - 1].pitch) >= 9.0);
    }
    CHECK(outer_corners == 4); // each outer corner visited once (not 3x across dark/med/bright)
    for (size_t i = 0; i < 5; i++)
        CHECK(cal[i].yaw == cal[16 + i].yaw && cal[i].pitch == cal[16 + i].pitch); // dark & bright match spatially
    const Sim sim = simulate([](const Dot &, double &, double &) {}, 0, nullptr, 0, cal, kCalTiming);
    CHECK(sim.finished && sim.t_done > 25 && sim.t_done < 40);
}

TEST(the_moving_dot_gives_the_delay) {
    for (const double lag : {0.0, 0.1, 0.2}) {
        auto s = simulate([](const Dot &, double &h, double &v) { h = v = 0; }, 0.1, nullptr, lag);
        TestResult r;
        CHECK(evaluate(s.samples, r));
        CHECK_NEAR(r.delay, lag * 1000, 10);
    }
}
