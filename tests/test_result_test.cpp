#include <glob.h>

#include <cmath>
#include <cstdlib>
#include <string>
#include <unistd.h>

#include "../src/common.h"
#include "../src/test_result.h"
#include "check.h"

static TestResult sample_result() {
    TestResult r;
    r.when = 1762870000;
    r.acc = 2.345;
    r.prec = 0.4;
    r.bh = -0.6;
    r.bv = 0.25;
    for (int g = 0; g < kGrid; g++) r.grid[g] = g == 7 ? -1 : 0.4 * (g + 1);
    r.dark = 1.8;
    r.bright = 2.4;
    r.forced = 2;
    r.drop_l = 3;
    r.drop_r = 12;
    r.app_ver = "v1.2";
    r.et_ver = "2.18.2";
    return r;
}

TEST(measures_round_trip) {
    TestResult a = sample_result(), b;
    CHECK(read_measures(measures_str(a).c_str(), b));
    CHECK_NEAR(b.acc, a.acc, 1e-3);
    CHECK_NEAR(b.prec, a.prec, 1e-3);
    CHECK_NEAR(b.bh, a.bh, 1e-3);
    CHECK_NEAR(b.bv, a.bv, 1e-3);
    for (int g = 0; g < kGrid; g++) CHECK_NEAR(b.grid[g], a.grid[g], 1e-3);
    CHECK_NEAR(b.dark, a.dark, 1e-3);
    CHECK_NEAR(b.bright, a.bright, 1e-3);
    CHECK(b.forced == 2);
}

TEST(read_measures_needs_acc_and_skips_what_it_does_not_know) {
    TestResult x;
    CHECK(!read_measures(" none", x));
    CHECK(!read_measures("", x));
    CHECK(!read_measures("prec=0.3 g0=1", x));
    x = TestResult();
    CHECK(read_measures(" acc=1.5 future=7 prec=oops g3=2.25 dark=1.75 =3 junk", x));
    CHECK_NEAR(x.acc, 1.5, 1e-9);
    CHECK_NEAR(x.prec, 0, 1e-9);
    CHECK_NEAR(x.grid[3], 2.25, 1e-9);
    CHECK_NEAR(x.grid[0], -1, 1e-9);
    CHECK_NEAR(x.dark, 1.75, 1e-9);
    CHECK_NEAR(x.bright, -1, 1e-9);
}

TEST(results_file_round_trip) {
    std::string path = temp_path();
    Results res;
    res[0][1] = sample_result();
    res[0][0] = sample_result();
    res[0][0].app_ver.clear();
    res[0][0].et_ver = "2.19 \"beta\"";
    CHECK(save_results(path, res, true));

    Results got;
    bool inserts = false;
    load_results(path, got, inserts);
    CHECK(inserts);
    CHECK(got[1][0].when == 0 && got[1][1].when == 0);
    CHECK(got[0][1].when == res[0][1].when);
    CHECK_NEAR(got[0][1].acc, res[0][1].acc, 1e-3);
    CHECK_NEAR(got[0][1].bright, res[0][1].bright, 1e-3);
    CHECK_NEAR(got[0][1].dark, res[0][1].dark, 1e-3);
    CHECK_NEAR(got[0][1].grid[0], res[0][1].grid[0], 1e-3);
    CHECK(got[0][1].grid[7] < 0);
    CHECK(got[0][1].drop_l == 3 && got[0][1].drop_r == 12 && got[0][1].forced == 2);
    CHECK(got[0][1].app_ver == "v1.2" && got[0][1].et_ver == "2.18.2");
    CHECK(got[0][0].app_ver.empty() && got[0][0].et_ver == "2.19 \"beta\"");
    glob_t g{};
    CHECK(glob((path + ".tmp*").c_str(), 0, nullptr, &g) == GLOB_NOMATCH); // no temp file left behind
    globfree(&g);
    unlink(path.c_str());
}

TEST(results_file_writes_no_data_as_null_and_reads_old_files) {
    std::string path = temp_path();
    Results res;
    res[0][0] = sample_result();
    res[0][0].prec = NAN;
    res[0][0].delay = -1;
    res[0][0].dark = -1;
    CHECK(save_results(path, res, false));
    const std::string text = read_text(path);
    CHECK(text.find("\"prec\": null") != std::string::npos && text.find("\"delay\": null") != std::string::npos &&
          text.find("\"dark\": null") != std::string::npos);
    Results got;
    bool inserts = true;
    load_results(path, got, inserts);
    CHECK(std::isnan(got[0][0].prec) && got[0][0].delay == -1 && got[0][0].dark == -1);

    write_file(path, R"({"format": "frame-eyecal tests", "version": 1, "inserts": false, "tests": [
        {"inserts": false, "calibrated": true, "when": 1700000000, "acc": 1.5, "prec": null, "delay": -1}]})");
    got = Results();
    load_results(path, got, inserts);
    CHECK(std::isnan(got[0][0].prec) && got[0][0].delay == -1);
    unlink(path.c_str());
}

TEST(results_file_skips_bad_entries_and_unknown_keys) {
    std::string path = temp_path();
    write_file(path,
               R"({"format": "frame-eyecal tests", "version": 1, "inserts": false, "settings_later": {}, "tests": [
        {"inserts": false, "calibrated": true, "when": 1700000000, "acc": 1.5, "dark": 1.2, "bright": "x",
         "grid": [1.1, "x", null, 1.4], "newer_measure": 4, "drop_r": 4, "forced": 1e300, "drop_l": 99999999999},
        {"inserts": false, "calibrated": false, "when": 1700000001, "acc": 3.5},
        {"inserts": true, "calibrated": false, "when": 1700000002, "acc": 4.0},
        {"inserts": 2, "calibrated": true, "when": 1700000000, "acc": 1.5},
        {"inserts": true, "calibrated": true, "when": 1700000000},
        {"inserts": true, "calibrated": true, "acc": 2},
        "garbage", 7, null
    ]})");
    Results got;
    bool inserts = true;
    load_results(path, got, inserts);
    CHECK(!inserts);
    CHECK_NEAR(got[0][0].acc, 1.5, 1e-9);
    CHECK_NEAR(got[0][0].dark, 1.2, 1e-9);
    CHECK_NEAR(got[0][0].bright, -1, 1e-9);
    CHECK_NEAR(got[0][0].grid[0], 1.1, 1e-9);
    CHECK_NEAR(got[0][0].grid[1], -1, 1e-9);
    CHECK_NEAR(got[0][0].grid[2], -1, 1e-9);
    CHECK_NEAR(got[0][0].grid[3], 1.4, 1e-9);
    CHECK_NEAR(got[0][0].grid[4], -1, 1e-9);
    CHECK(got[0][0].drop_r == 4 && got[0][0].app_ver.empty());
    CHECK(got[0][0].forced == 0 && got[0][0].drop_l == 0);
    CHECK(got[0][1].when == 0 && got[1][0].when == 0 && got[1][1].when == 0);
    unlink(path.c_str());
}

TEST(results_file_of_another_format_is_not_read) {
    const char *const files[] = {
        "inserts 1\n0 1 1700000000 1.500 0.300 0.100 -0.200 99.0 2.000 1 1 1 1 1 1 1 1 2 0 4\n",
        R"({"format": "frame-eyecal tests", "version": 2, "inserts": true,
            "tests": [{"inserts": false, "calibrated": true, "when": 1700000000, "acc": 1.5}]})",
        R"({"format": "other", "version": 1, "inserts": true})",
        R"({"format": "frame-eyecal tests", "version": 1, "inserts": true, "tests": [)",
        "[1, 2]",
        ""};
    for (const char *text : files) {
        std::string path = temp_path();
        write_file(path, text);
        Results got;
        bool inserts = false;
        load_results(path, got, inserts);
        CHECK(!inserts && got[0][0].when == 0);
        unlink(path.c_str());
    }
}

TEST(read_measures_skips_integers_out_of_range) {
    TestResult x;
    CHECK(read_measures("acc=1 forced=1e300", x));
    CHECK(x.forced == 0);
    CHECK(read_measures("acc=1 forced=-1e20", x));
    CHECK(x.forced == 0);
}

TEST(old_inserts_setting_is_kept) {
    std::string path = temp_path();
    write_file(path, "inserts 1\n0 1 1700000000 1.500 0.300 0.100 -0.200 99.0 2.000 1 1 1 1 1 1 1 1 2 0 4\n");
    bool inserts = false;
    load_old_inserts(path, inserts);
    CHECK(inserts);
    write_file(path, "garbage\n");
    load_old_inserts(path, inserts);
    CHECK(inserts);
    unlink(path.c_str());
    load_old_inserts(path, inserts);
    CHECK(inserts);
}

TEST(load_results_without_file_keeps_defaults) {
    Results got;
    bool inserts = true;
    load_results("/nonexistent/frame-eyecal/tests.json", got, inserts);
    CHECK(inserts && got[0][0].when == 0);
}

TEST(shown_change_matches_the_rounded_numbers) {
    CHECK_NEAR(shown_change(4.754, 1.843), 3.0, 1e-9);
    CHECK_NEAR(shown_change(1.934, 1.843), 0.1, 1e-9);
    CHECK_NEAR(shown_change(1.843, 4.754), -3.0, 1e-9);
    CHECK_NEAR(shown_change(2.04, 1.96), 0.0, 1e-9);
    for (const double v : {0.25, 1.15, 2.25, 2.35, 9.95, 0.05}) {
        const double shown = atof(acc_str(v).c_str());
        CHECK_NEAR(shown_change(v, 0), shown, 1e-9);
    }
    CHECK_NEAR(shown_change(2.250, 1.843), 0.4, 1e-9);
}

TEST(stock_not_counted_rules) {
    CHECK(stock_not_counted(false, 7, false, false) == NotCounted::NO_LOG);
    CHECK(stock_not_counted(true, 0, false, false) == NotCounted::PARTIAL);
    CHECK(stock_not_counted(true, 6, true, true) == NotCounted::PARTIAL);
    CHECK(stock_not_counted(true, 7, false, true) == NotCounted::NONE);
    CHECK(stock_not_counted(true, 12, false, false) == NotCounted::NONE);
    CHECK(stock_not_counted(true, 7, true, true) == NotCounted::STALE_BARE);
    CHECK(stock_not_counted(true, 7, true, false) == NotCounted::STALE_INSERTS);
    CHECK(fixed_by_calibrating(NotCounted::PARTIAL) && fixed_by_calibrating(NotCounted::STALE_BARE) &&
          fixed_by_calibrating(NotCounted::STALE_INSERTS));
    CHECK(!fixed_by_calibrating(NotCounted::NO_LOG) && !fixed_by_calibrating(NotCounted::CUSTOM_UNCAL));
}

TEST(not_counted_text_has_both_forms) {
    CHECK(not_counted_text(NotCounted::NONE, false).empty() && not_counted_text(NotCounted::NONE, true).empty());
    for (int i = 1; i <= static_cast<int>(NotCounted::CUSTOM_CAL_LOADING); i++) {
        const auto r = static_cast<NotCounted>(i);
        CHECK(not_counted_text(r, false).rfind("This test won't be saved", 0) == 0);
        CHECK(not_counted_text(r, true).rfind("Not saved: ", 0) == 0);
    }
    CHECK(not_counted_text(NotCounted::CUSTOM_UNCAL, false) ==
          "This test won't be saved because the custom tracker isn't calibrated for these lenses.");
    CHECK(not_counted_text(NotCounted::PARTIAL, false) ==
          "This test won't be saved yet because the standard tracker is only partly calibrated. Calibrate first.");
    CHECK(not_counted_text(NotCounted::STALE_BARE, true) == "Not saved: calibrated without inserts.");
    CHECK(not_counted_text(NotCounted::STALE_INSERTS, true) == "Not saved: calibrated with inserts.");
}

TEST(custom_tracker_results_are_kept_apart) {
    std::string path = temp_path();
    Results res;
    res[kCustomTracker][1] = sample_result();
    res[kCustomTracker][1].acc = 0.9;
    res[kStockTracker][1] = sample_result();
    CHECK(save_results(path, res, true));
    Results got;
    bool inserts = false;
    load_results(path, got, inserts);
    CHECK_NEAR(got[kCustomTracker][1].acc, 0.9, 1e-9);
    CHECK_NEAR(got[kStockTracker][1].acc, res[kStockTracker][1].acc, 1e-3);
    CHECK(got[kCustomTracker][0].when == 0 && got[kStockTracker][0].when == 0);
    write_file(path, R"({"format": "frame-eyecal tests", "version": 1, "inserts": false,
        "tests": [{"tracker": "v3", "inserts": false, "calibrated": true, "when": 1700000000, "acc": 1.5}]})");
    Results none;
    load_results(path, none, inserts);
    CHECK(none[kStockTracker][0].when == 0 && none[kCustomTracker][0].when == 0);
    unlink(path.c_str());
}
