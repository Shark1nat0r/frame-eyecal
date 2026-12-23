#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "../src/custom_fit.h"
#include "check.h"
#include "golden.h"

using namespace golden_data; // NOLINT(google-build-using-namespace): test helpers

TEST(custom_fit_base_conf_matches_the_reference) {
    const std::string want = golden_fixture().doc["conf"];
    const std::string base = base_conf(golden_cam(want));
    for (const char *k :
         {"R_D", "R_Rm", "R_pos", "R_Lu", "R_Ll", "L_D", "L_Rm", "L_pos", "L_Lu", "L_Ll", "R_fx", "L_cy"}) {
        const auto a = conf_vals(base, k), b = conf_vals(want, k);
        CHECK(a.size() == b.size() && !a.empty());
        for (size_t i = 0; i < a.size() && i < b.size(); i++) CHECK_NEAR(a[i], b[i], 1e-9);
    }
    CHECK(conf_vals(base, "R_flip") == std::vector<double>{0});
    CHECK(conf_vals(base, "L_flip") == std::vector<double>{1});
}

TEST(custom_fit_matches_the_reference) {
    const Golden &g = golden_fixture();
    const CustomFit f = fit_custom(g.cam, g.runs);
    CHECK(f.ok);
    if (!f.ok) {
        printf("  fit failed: %s\n", f.why.c_str());
        return;
    }
    for (const char *e : {"R", "L"}) {
        const auto &w = g.doc["want"][e];
        for (const char *k : {"B", "mu", "C", "Ecal"}) {
            const auto got = conf_vals(f.conf, std::string(e) + "_" + k);
            CHECK(got.size() == w[k].size());
            double worst = 0;
            for (size_t i = 0; i < got.size() && i < w[k].size(); i++) {
                const double x = w[k][i].get<double>();
                worst = std::fmax(worst, std::fabs(got[i] - x) / std::fmax(1.0, std::fabs(x)));
            }
            // golden frames differ from shim reader features by ~1e-4 mm, so Ecal needs a looser tolerance
            const double tol = std::string(k) == "Ecal" ? 1e-3 : 1e-6;
            if (worst > tol) printf("  %s_%s worst relative difference %.3g\n", e, k, worst);
            CHECK(worst < tol);
        }
    }
    CHECK(f.dots[0] >= 40 && f.dots[1] >= 40);
    CHECK(f.rms[0] > 0 && f.rms[0] < 2 && f.rms[1] > 0 && f.rms[1] < 2);
}

TEST(custom_fit_handles_a_single_run) {
    const Golden &g = golden_fixture();
    const std::vector<CalRun> one = {g.runs[1]};
    const CustomFit f = fit_custom(g.cam, one);
    CHECK(f.ok);
    CHECK(f.dots[0] >= 20 && f.dots[1] >= 20);
    CHECK(f.rms[0] > 0 && f.rms[0] < 2 && f.rms[1] > 0 && f.rms[1] < 2);
    CHECK(f.open_min[0] == 0 && f.open_min[1] == 0); // golden has no captured openness
}

TEST(custom_fit_calibrates_open_min) {
    const Golden &g = golden_fixture();
    auto runs = g.runs;
    // Narrow right eye (0.50 -> 0.30), wide left eye (0.95 -> clamped 0.55)
    for (auto &r : runs)
        for (auto &fr : r.frames) fr.open = fr.eye == 0 ? 0.50 : 0.95;
    const CustomFit f = fit_custom(g.cam, runs);
    CHECK(f.ok);
    CHECK_NEAR(f.open_min[0], 0.30, 1e-6);
    CHECK_NEAR(f.open_min[1], 0.55, 1e-6);
    // Very narrow eye clamps at 0.20 floor
    for (auto &r : runs)
        for (auto &fr : r.frames) fr.open = 0.25;
    const CustomFit f2 = fit_custom(g.cam, runs);
    CHECK(f2.ok);
    CHECK_NEAR(f2.open_min[0], 0.20, 1e-6);
    CHECK_NEAR(f2.open_min[1], 0.20, 1e-6);
}

namespace {
bool in_any_dot(const CalRun &r, double t) {
    return std::any_of(r.dots.begin(), r.dots.end(), [t](const CalDot &d) { return t >= d.t0 && t <= d.t1; });
}
} // namespace

TEST(custom_fit_open_min_uses_only_dot_windows) {
    const Golden &g = golden_fixture();
    auto runs = g.runs;
    size_t outside = 0;
    for (auto &r : runs)
        for (auto &fr : r.frames) {
            const bool in = in_any_dot(r, fr.t);
            fr.open = in ? 0.50 : 0.95; // between dots: wide open, would give 0.55
            outside += !in && fr.f.ok ? 1 : 0;
        }
    CHECK(outside >= 40); // enough frames outside the windows to move the result if they counted
    const CustomFit f = fit_custom(g.cam, runs);
    CHECK(f.ok);
    CHECK_NEAR(f.open_min[0], 0.30, 1e-6);
    CHECK_NEAR(f.open_min[1], 0.30, 1e-6);
}

TEST(custom_fit_open_min_ignores_implausible_openness) {
    const Golden &g = golden_fixture();
    auto runs = g.runs;
    // Right eye: every 4th frame is valid; the rest sit at or beyond the limits (<= 0.1, >= 1.5) or are NaN.
    const double bad[] = {0.05, 0.1, NAN, 1.5, 1.6, NAN};
    size_t k = 0;
    for (auto &r : runs)
        for (auto &fr : r.frames) {
            fr.open = 0.95;
            if (fr.eye != 0) continue;
            fr.open = k % 4 == 0 ? 0.50 : bad[k % 6];
            k++;
        }
    const CustomFit f = fit_custom(g.cam, runs);
    CHECK(f.ok);
    CHECK_NEAR(f.open_min[0], 0.30, 1e-6);
    CHECK_NEAR(f.open_min[1], 0.55, 1e-6);
}

TEST(custom_fit_open_min_needs_20_frames) {
    const Golden &g = golden_fixture();
    for (const size_t keep : {19, 20}) {
        auto runs = g.runs;
        size_t valid = 0;
        for (auto &r : runs)
            for (auto &fr : r.frames) {
                fr.open = 0.50;
                if (fr.eye != 0 || !fr.f.ok || !in_any_dot(r, fr.t)) continue;
                if (valid < keep) valid++;
                else fr.open = 0; // right eye: only `keep` usable frames left
            }
        CHECK(valid == keep);
        const CustomFit f = fit_custom(g.cam, runs);
        CHECK(f.ok);
        CHECK_NEAR(f.open_min[1], 0.30, 1e-6);
        if (keep == 19) CHECK(f.open_min[0] == 0);
        else CHECK_NEAR(f.open_min[0], 0.30, 1e-6);
    }
}

TEST(custom_fit_skips_frames_with_nan_pupil_diameter) {
    const Golden &g = golden_fixture();
    auto runs = g.runs;
    size_t k = 0;
    for (auto &r : runs)
        for (auto &fr : r.frames)
            if (k++ % 5 == 0) fr.f.diam = NAN;
    const CustomFit f = fit_custom(g.cam, runs);
    CHECK(f.ok);
    CHECK(f.conf.find("nan") == std::string::npos && f.conf.find("inf") == std::string::npos);
    CHECK(std::isfinite(f.rms[0]) && std::isfinite(f.rms[1]));
}

TEST(custom_fit_ignores_frames_with_a_bad_eye_index) {
    const Golden &g = golden_fixture();
    auto runs = g.runs;
    const CustomFit clean = fit_custom(g.cam, runs);
    CalFrame bad = runs[0].frames[0];
    bad.eye = 7; // a hand-edited file; load_cal rejects it, fit_custom must not index past S[1]
    runs[0].frames.push_back(bad);
    const CustomFit f = fit_custom(g.cam, runs);
    CHECK(f.ok && f.conf == clean.conf);
}

namespace {
// Golden runs plus 5 copies of run 0's right-eye edge-gaze glint frames, changed by bend.
template <class F> std::vector<CalRun> with_bad_frames(F bend) {
    std::vector<CalRun> runs = golden_fixture().runs;
    int added = 0;
    for (const auto &fr : golden_fixture().runs[0].frames) {
        if (fr.eye != 0 || !fr.f.ok || fr.f.glints != 2 || std::fabs(fr.f.px - 200) < 40) continue;
        CalFrame bad = fr;
        bend(bad.f);
        runs[0].frames.push_back(bad);
        if (++added == 5) break;
    }
    CHECK(added == 5);
    return runs;
}
// Largest change of the right eye's debias B against the clean golden fit.
double max_db(const std::vector<CalRun> &runs) {
    const Golden &g = golden_fixture();
    const CustomFit clean = fit_custom(g.cam, g.runs), f = fit_custom(g.cam, runs);
    CHECK(clean.ok && f.ok);
    const auto b0 = conf_vals(clean.conf, "R_B"), b = conf_vals(f.conf, "R_B");
    CHECK(b.size() == b0.size() && !b0.empty());
    double worst = 0;
    for (size_t i = 0; i < b0.size() && i < b.size(); i++) worst = std::fmax(worst, std::fabs(b[i] - b0[i]));
    return worst;
}
} // namespace

// Stray-glint frames (cornea-solve residual > 2.5 mm) are dropped by eye_run.
TEST(custom_fit_rejects_stray_glints) {
    const auto runs = with_bad_frames([](EyeFeat &f) {
        f.gux += 35.0;
        f.guy -= 25.0;
    });
    CHECK(max_db(runs) < 1e-9);
}

// Depth-shifted Ei outliers at edge gaze (glint spacing scaled 1.6x -> ~0.1 mm cornea residual, ~7 mm
// |Ei - median|) pass the cornea gate and are trimmed by fit_debias's MAD guard.
TEST(custom_fit_trims_debias_outliers) {
    const auto runs = with_bad_frames([](EyeFeat &f) {
        const double mx = (f.gux + f.glx) / 2, my = (f.guy + f.gly) / 2;
        const double dx = (f.gux - f.glx) / 2, dy = (f.guy - f.gly) / 2;
        f.gux = mx + (1.6 * dx);
        f.guy = my + (1.6 * dy);
        f.glx = mx - (1.6 * dx);
        f.gly = my - (1.6 * dy);
        f.spacing *= 1.6;
    });
    CHECK(max_db(runs) < 1e-3);
}

TEST(custom_fit_refuses_too_little) {
    const Golden &g = golden_fixture();
    auto runs = g.runs;
    for (auto &r : runs) r.dots.resize(4);
    const CustomFit f = fit_custom(g.cam, runs);
    CHECK(!f.ok);
    CHECK(!f.why.empty());
    std::vector<CalRun> none(2);
    CHECK(!fit_custom(g.cam, none).ok);
}

// One-eye tracking: that eye is fitted exactly as in a two-eye calibration, whatever the other eye did.
TEST(custom_fit_one_eye_ignores_the_other) {
    const Golden &g = golden_fixture();
    const CustomFit both = fit_custom(g.cam, g.runs);
    for (const int e : {0, 1}) {
        auto runs = g.runs;
        for (auto &r : runs)
            for (auto &fr : r.frames) {
                fr.open = fr.eye == e ? 0.50 : 0.95;
                if (fr.eye != e) fr.f = EyeFeat{}; // never seen
            }
        CHECK(!fit_custom(g.cam, runs).ok);
        const CustomFit f = fit_custom(g.cam, runs, e);
        CHECK(f.ok && f.rms[e] == both.rms[e] && f.dots[e] == both.dots[e]);
        CHECK_NEAR(f.open_min[0], 0.30, 1e-6); // the tracked eye's, for both
        CHECK_NEAR(f.open_min[1], 0.30, 1e-6);
        const std::string own = e == 0 ? "R_" : "L_", other = e == 0 ? "L_" : "R_";
        for (const char *k : {"B", "mu", "C"}) {
            CHECK(conf_vals(f.conf, own + k) == conf_vals(both.conf, own + k));
            for (const double v : conf_vals(f.conf, other + k)) CHECK(v == 0);
        }
        CHECK(conf_vals(f.conf, own + "Ecal") == conf_vals(both.conf, own + "Ecal"));
        CHECK(f.conf.find(other + "Ecal") == std::string::npos);
    }
}

TEST(custom_fit_cam_cal_parse) {
    CamCal c{};
    std::string why;
    CHECK(!parse_cam_cal("", c, why));
    CHECK(!why.empty());
    CHECK(!parse_cam_cal(R"({"etCamCalib": {"left": {}}})", c, why));
    const std::string one = R"({"fx": 272.9, "fy": 272.9, "cx": 204.8, "cy": 191.7, "nx": 400, "ny": 400,
        "dist": [0.06, -0.18, -0.01, 0.005, 0.19], "headFromCamera": {"plus_x": [0.69, -0.18, 0.70],
        "plus_z": [-0.63, 0.31, 0.71], "position": [-14.9, -14.3, -14.9]}})";
    std::string both = R"({"etCamCalib": {"left": )";
    both += one + R"(, "right": )" + one + "}}";
    CHECK(parse_cam_cal(both, c, why));
    CHECK(why.empty());
    CHECK(c.cam[1].fx == 272.9 && c.cam[0].pos[2] == -14.9 && c.cam[1].dist[4] == 0.19);
}
