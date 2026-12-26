#include <stdlib.h> // NOLINT(modernize-deprecated-headers): mkdtemp, setenv are POSIX, declared only there
#include <sys/stat.h>
#include <unistd.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../shim/shim_proto.h"
#include "../src/common.h"
#include "../src/custom_cal.h"
#include "../src/custom_fit.h"
#include "../src/proc.h"
#include "../src/settings_file.h"
#include "../src/tracker_record.h"
#include "../src/tracker_switch.h"
#include "check.h"
#include "golden.h"

TEST(choice_defaults_and_round_trip) {
    const std::string p = temp_path();
    TrackerChoice c = load_choice(p);
    CHECK(c.tracker == Tracker::STOCK && !c.force90 && c.recentre);
    c.tracker = Tracker::CUSTOM;
    c.force90 = true;
    c.recentre = false;
    CHECK(save_choice(p, c));
    const TrackerChoice d = load_choice(p);
    CHECK(d == c);
    CHECK(read_text(p).find("rate_min_before") == std::string::npos);
    write_file(p, R"({"format": "frame-eyecal tracker", "version": 1, "tracker": "custom", "force90": "yes"})");
    CHECK(load_choice(p).tracker == Tracker::CUSTOM && !load_choice(p).force90); // wrong type: default
    write_file(p, R"({"format": "frame-eyecal tracker", "version": 1, "tracker": "custom"})");
    CHECK(load_choice(p).tracker == Tracker::CUSTOM && load_choice(p).recentre);
    write_file(p, R"({"format": "something else", "version": 1, "tracker": "custom"})");
    CHECK(load_choice(p).tracker == Tracker::STOCK);
    write_file(p, "not json");
    CHECK(load_choice(p).tracker == Tracker::STOCK);
    unlink(p.c_str());
}

TEST(rate_action_tracks_choice) {
    TrackerChoice c;
    CHECK(rate_action(c, kRateUntouched) == RateAction::NONE);
    c.force90 = true;
    CHECK(rate_action(c, kRateUntouched) == RateAction::FORCE_90); // standard tracker too
    c.tracker = Tracker::CUSTOM;
    CHECK(rate_action(c, kRateUntouched) == RateAction::FORCE_90);
    // already forced: re-applied if SteamVR reset it
    CHECK(rate_action(c, kRateUnset) == RateAction::FORCE_90);
    CHECK(rate_action(c, 15) == RateAction::FORCE_90);
    c.force90 = false;
    CHECK(rate_action(c, 15) == RateAction::RESTORE);
    CHECK(rate_action(c, kRateUnset) == RateAction::RESTORE);
}

TEST(tracker_state_orders_the_cases) {
    using S = TrackerState;
    const Tracker St = Tracker::STOCK, Cu = Tracker::CUSTOM;
    CHECK(tracker_state(St, Running::STOCK, false, false, true) == S::STANDARD);
    CHECK(tracker_state(St, Running::NONE, false, false, true) == S::STANDARD);
    CHECK(tracker_state(Cu, Running::CUSTOM, false, false, true) == S::CUSTOM);
    CHECK(tracker_state(St, Running::OTHER, true, true, false) == S::OTHER); // another app's tracker beats the rest
    CHECK(tracker_state(Cu, Running::STOCK, true, true, false) == S::PAUSED);
    CHECK(tracker_state(St, Running::CUSTOM, false, true, true) == S::FAILED);
    CHECK(tracker_state(St, Running::STOCK, false, true, true) == S::STANDARD); // an old error once it came right
    CHECK(tracker_state(St, Running::CUSTOM, true, true, true) == S::SWITCHING);
    CHECK(tracker_state(St, Running::CUSTOM, false, false, true) == S::SWITCHING); // stock chosen, ours still runs
    CHECK(tracker_state(Cu, Running::CUSTOM, true, false, true) == S::SWITCHING);
    CHECK(tracker_state(Cu, Running::STOCK, false, false, true) == S::STARTING);
}

TEST(live_changed_compares_the_shown_fields) {
    LiveTracker a, b;
    CHECK(!live_changed(a, b));
    snprintf(b.st.why, sizeof b.st.why, "x");
    CHECK(live_changed(a, b));
    b = a;
    snprintf(b.st.conf_id, sizeof b.st.conf_id, "y");
    CHECK(live_changed(a, b));
    b = a;
    b.st.cal_on = 1;
    CHECK(live_changed(a, b));
    b = a;
    b.elsewhere = true;
    CHECK(live_changed(a, b));
    b = a;
    b.other_lib = "other_shim.so";
    CHECK(live_changed(a, b));
}

TEST(runs_elsewhere_compares_the_running_executable) {
    char self[4096] = {};
    CHECK(readlink("/proc/self/exe", self, sizeof self - 1) > 0);
    CHECK(!runs_elsewhere(getpid(), self));
    CHECK(runs_elsewhere(getpid(), "/bin/sh"));
    const std::string sibling = std::string(self) + ".sibling"; // same filesystem: only the inode differs
    FILE *f = fopen(sibling.c_str(), "w");
    CHECK(f != nullptr);
    if (f) fclose(f);
    CHECK(runs_elsewhere(getpid(), sibling.c_str()));
    unlink(sibling.c_str());
    CHECK(!runs_elsewhere(getpid(), "/nonexistent")); // no checked binary: the version check reports that instead
    CHECK(!runs_elsewhere(999999999, self)); // process gone
}

TEST(only_the_stock_tracker_counts_as_from_elsewhere) {
    CHECK(stock_from_elsewhere(Running::STOCK, getpid(), "/bin/sh"));
    CHECK(!stock_from_elsewhere(Running::CUSTOM, getpid(), "/bin/sh"));
    CHECK(!stock_from_elsewhere(Running::OTHER, getpid(), "/bin/sh"));
    char self[4096] = {};
    CHECK(readlink("/proc/self/exe", self, sizeof self - 1) > 0);
    CHECK(!stock_from_elsewhere(Running::STOCK, getpid(), self));
}

TEST(rate_before_has_its_own_file_and_moves_out_of_tracker_json) {
    const std::string rate = temp_path(), choice = temp_path();
    unlink(rate.c_str());
    CHECK(load_rate_before(rate, choice) == kRateUntouched); // neither file has it
    CHECK(access(rate.c_str(), F_OK) != 0);
    write_file(choice, R"({"format": "frame-eyecal tracker", "version": 1, "rate_min_before": 60})");
    CHECK(load_rate_before(rate, choice) == 60); // moved over from an older version's tracker.json
    write_file(choice, R"({"format": "frame-eyecal tracker", "version": 1})");
    CHECK(load_rate_before(rate, choice) == 60); // rate.json wins from then on
    CHECK(save_rate_before(rate, kRateUnset));
    CHECK(load_rate_before(rate, choice) == kRateUnset);
    write_file(rate, R"({"format": "frame-eyecal rate", "version": 1, "rate_min_before": true})");
    CHECK(load_rate_before(rate, choice) == kRateUntouched);
    unlink(rate.c_str());
    unlink(choice.c_str());
}

TEST(forget_in_vrsettings_drops_our_sections_and_puts_the_rate_back) {
    const std::string p = temp_path();
    const char *const before =
        R"({"steamvr": {"eyeTrackingRateMin": 90, "other": 1}, "system.generated.openxr.frame-eyecal-scene..x": )"
        R"({"preferredRefreshRate": 90}, "zz": 2})";
    write_file(p, before);
    CHECK(forget_in_vrsettings(p, 60));
    std::string t = read_text(p);
    CHECK(t.find("frame-eyecal") == std::string::npos);
    CHECK(t.find(R"("eyeTrackingRateMin": 60)") != std::string::npos && t.find(R"("other": 1)") != std::string::npos);
    CHECK(t.find("steamvr") < t.find("zz")); // key order kept
    write_file(p, before);
    CHECK(forget_in_vrsettings(p, kRateUnset));
    CHECK(read_text(p).find("eyeTrackingRateMin") == std::string::npos);
    write_file(p, before);
    CHECK(forget_in_vrsettings(p, kRateUntouched));
    CHECK(read_text(p).find(R"("eyeTrackingRateMin": 90)") != std::string::npos);
    write_file(p, R"({"steamvr": 3})");
    CHECK(forget_in_vrsettings(p, 30));
    CHECK(read_text(p).find(R"("eyeTrackingRateMin": 30)") != std::string::npos);
    const std::string unchanged = R"({"a": 1})";
    write_file(p, unchanged.c_str());
    CHECK(forget_in_vrsettings(p, kRateUntouched) && read_text(p) == unchanged); // not rewritten
    write_file(p, "not json");
    CHECK(!forget_in_vrsettings(p, 60));
    unlink(p.c_str());
    CHECK(forget_in_vrsettings(p, 60)); // no file: nothing to do
}

TEST(custom_supported_only_on_verified_builds) {
    CHECK(custom_unsupported("55201769d7c505d90545cc14565486a5431fff04").empty());
    CHECK(custom_unsupported("9e2e6d9d18d978c735e81b1ebc0bd3582fad794d").empty());
    CHECK(!custom_unsupported("9e2e6d9d18d978c735e81b1ebc0bd3582fad794e").empty());
    CHECK(!custom_unsupported("d2a22aee3fe83919b4e92799e5c22bac445e76b8").empty());
    CHECK(custom_unsupported("0123").find(kCustomSteamVR) != std::string::npos);
    CHECK(!custom_unsupported("").empty());
}

TEST(classify_running_tracker) {
    using namespace std::string_literals;
    const std::string env_plain = "HOME=/home/steamos\0PATH=/usr/bin\0"s;
    const std::string env_empty_pre = "HOME=/home/steamos\0LD_PRELOAD=\0"s;
    const std::string env_ws_pre = "HOME=/home/steamos\0LD_PRELOAD= : \t \0"s;
    const std::string env_camtap =
        "HOME=/home/steamos\0LD_PRELOAD=/home/steamos/.local/share/frame-hand-tracking/lib/libfht_camtap.so\0"s;
    const std::string env_pre = "HOME=/home/steamos\0LD_PRELOAD=/home/steamos/other-tool/other_shim.so\0"s;
    const std::string env_both_space =
        "HOME=/home/steamos\0LD_PRELOAD=/home/steamos/.local/share/frame-hand-tracking/lib/libfht_camtap.so "
        "/opt/other/eye_mod.so\0"s;
    const std::string env_both_colon = "LD_PRELOAD=/a/one.so:/b/two.so:/c/one.so\0"s;
    const std::string vr_colon = "HOME=/home/steamos\0LD_PRELOAD=/b/two.so /a/one.so\0"s;
    const std::string libc_map = "7f00-7f10 r-xp 0 00:00 0 /usr/lib/libc.so.6\n";

    CHECK(classify_tracker(libc_map, env_plain) == Running::STOCK);
    CHECK(classify_tracker(libc_map, env_empty_pre) == Running::STOCK);
    CHECK(classify_tracker(libc_map, env_ws_pre) == Running::STOCK);
    CHECK(classify_tracker("7f00-7f10 r-xp 0 00:00 0 /home/steamos/.local/lib/frame-eyecal/frame_eyecal_shim.so\n",
                           env_pre) == Running::CUSTOM);

    // Without vrserver's environment (unreadable): cautious OTHER with all preloaded basenames.
    CHECK(classify_tracker(libc_map, env_pre) == Running::OTHER);
    CHECK(foreign_preloads(env_pre) == "other_shim.so");
    CHECK(classify_tracker(libc_map, env_camtap) == Running::OTHER);
    CHECK(foreign_preloads(env_camtap) == "libfht_camtap.so");
    CHECK(classify_tracker("", "LD_PRELOAD=/x.so\0"s) == Running::OTHER);

    // Same LD_PRELOAD on vrserver (service-wide mod such as UmeFrame): treated as STOCK.
    CHECK(classify_tracker(libc_map, env_camtap, env_camtap) == Running::STOCK);
    CHECK(foreign_preloads(env_camtap, env_camtap).empty());

    // vrserver readable without LD_PRELOAD: eyetracking's LD_PRELOAD is still OTHER.
    CHECK(classify_tracker(libc_map, env_pre, env_plain) == Running::OTHER);
    CHECK(foreign_preloads(env_pre, env_plain) == "other_shim.so");

    // Service-wide lib plus an extra tracker-only lib (space-separated): only the extra one is foreign.
    CHECK(classify_tracker(libc_map, env_both_space, env_camtap) == Running::OTHER);
    CHECK(foreign_preloads(env_both_space, env_camtap) == "eye_mod.so");

    // Colon vs space separators, order independence, and different paths with same basename.
    CHECK(classify_tracker(libc_map, env_both_colon, vr_colon) == Running::OTHER);
    CHECK(foreign_preloads(env_both_colon, vr_colon) == "one.so");
    CHECK(foreign_preloads(env_both_colon, env_plain) == "one.so, two.so");

    // Prefix-similar env var name and trailing slashes.
    CHECK(classify_tracker(libc_map, "HOME=/home/steamos\0LD_PRELOAD_EXTRA=/x.so\0"s, env_plain) == Running::STOCK);
    CHECK(foreign_preloads("LD_PRELOAD=/a/foo.so/ : ///\0"s, env_plain) == "foo.so, ///");
}

namespace {
// The golden runs with openness set, fitted and wrapped as a stored calibration (fitted once).
struct GoldenCal {
    std::vector<CalRun> runs;
    CustomFit fit;
    StoredCal cal;
};
const GoldenCal &golden_cal() {
    static const GoldenCal g = [] {
        GoldenCal x;
        const golden_data::Golden &gd = golden_data::golden_fixture();
        x.runs = gd.runs;
        for (auto &r : x.runs)
            for (auto &fr : r.frames) fr.open = fr.eye == 0 ? 0.55 : 0.70;
        x.fit = fit_custom(gd.cam, x.runs);
        x.cal = make_cal(x.fit, gd.cam, x.runs, "v9.9.9", 0.0612);
        return x;
    }();
    return g;
}
} // namespace

TEST(save_and_load_cal) {
    const TempHome home({"/.local/share"});
    const GoldenCal &g = golden_cal();
    CHECK(g.fit.ok);
    CHECK_NEAR(g.fit.open_min[0], 0.33, 1e-6);
    CHECK_NEAR(g.fit.open_min[1], 0.42, 1e-6);
    const StoredCal &c = g.cal;
    CHECK(save_cal(cal_path(true), c));
    StoredCal d;
    CHECK(load_cal(cal_path(true), d));
    CHECK(d.created == c.created && d.runs.size() == 2 && d.model == c.model && d.app_version == "v9.9.9");
    CHECK(d.ipd == 0.0612);
    CHECK_NEAR(d.open_min[0], 0.33, 1e-6);
    CHECK_NEAR(d.open_min[1], 0.42, 1e-6);
    CHECK(d.runs[1].frames.size() == g.runs[1].frames.size() && d.runs[0].dots.size() == g.runs[0].dots.size());
    const CalFrame &a = d.runs[0].frames[7], &b = g.runs[0].frames[7];
    CHECK(a.t == b.t && a.eye == b.eye && a.f.px == b.f.px && a.f.glints == b.f.glints && a.open == b.open &&
          (std::isnan(b.f.gux) ? std::isnan(a.f.gux) : a.f.gux == b.f.gux));
    CHECK(d.cam.cam[1].fx == c.cam.cam[1].fx && d.cam.cam[0].plus_z[2] == c.cam.cam[0].plus_z[2]);
    CHECK(cal_id(d, true) == cal_id(c, true));
    StoredCal none;
    CHECK(!load_cal(cal_path(false), none) && none.created == 0);
}

TEST(refit_if_needed_refits_a_stale_cal) {
    const GoldenCal &g = golden_cal();
    StoredCal c = g.cal;
    CHECK(!refit_if_needed(c));
    c.fit_version = kFitVersion - 1;
    c.model = "stale";
    const std::string old_id = cal_id(c, true);
    CHECK(refit_if_needed(c));
    CHECK(c.fit_version == kFitVersion && c.model == g.fit.conf && c.created == g.cal.created && c.ipd == 0.0612);
    CHECK(cal_id(c, true) != old_id && cal_id(c, true) == cal_id(g.cal, true));
    c.fit_version = kFitVersion - 1;
    for (auto &r : c.runs) r.dots.resize(2);
    CHECK(refit_if_needed(c) && c.created == 0);
}

TEST(write_active_conf_writes_model_and_options) {
    const TempHome home({"/.local/share"});
    const StoredCal &d = golden_cal().cal;
    CHECK(write_active_conf(d, true, true));
    std::string conf = read_text(active_conf_path());
    CHECK(conf.find("id " + cal_id(d, true) + "\n") != std::string::npos);
    CHECK(conf.find("geo 2 ") != std::string::npos && conf.find("geoconf active-model.conf\n") != std::string::npos);
    CHECK(conf.find("recentre 2 20 12 3 6\n") != std::string::npos &&
          conf.find("rcsave " + recentre_path()) != std::string::npos);
    CHECK(read_text(active_model_path()) == d.model);
    CHECK(conf.find("ipd 0.0612\n") != std::string::npos);
    CHECK(conf.find("open_min 0.330 0.420\n") != std::string::npos);
    CHECK(write_active_conf(d, true, false));
    conf = read_text(active_conf_path());
    CHECK(conf.find("recentre") == std::string::npos && conf.find("geo 2 ") != std::string::npos);
    CHECK(write_active_conf(StoredCal{}, false, true));
    conf = read_text(active_conf_path());
    CHECK(conf.find("id none") != std::string::npos && conf.find("geo ") == std::string::npos);
}

TEST(one_eye_conf_and_back) {
    const TempHome home({"/.local/share"});
    const StoredCal &d = golden_cal().cal;
    CHECK(write_active_conf(d, true, true));
    const std::string two = read_text(active_conf_path()), model = read_text(active_model_path());
    CHECK(two.find("one_eye") == std::string::npos && conf_eye(two) == kBothEyes);
    CHECK(cal_path(true) != cal_path(true, 0) && cal_path(true, 0) != cal_path(true, 1));
    for (const int e : {0, 1}) {
        CHECK(write_active_conf(d, true, true, e));
        const std::string one = read_text(active_conf_path()), m = read_text(active_model_path());
        CHECK(conf_eye(one) == e && one.find("\nrecentre ") != std::string::npos);
        CHECK(one.find("\nrcsave " + recentre_path(e) + "\n") != std::string::npos &&
              recentre_path(e) != recentre_path());
        CHECK(one.find("id " + cal_id(d, true, e) + "\n") != std::string::npos &&
              cal_id(d, true, e) != cal_id(d, true));
        CHECK(m.find("sh_") == std::string::npos && m.find("burst_mm ") != std::string::npos);
        CHECK(m.find("_Ecal") != std::string::npos && m.find("max_misfit") != std::string::npos);
        CHECK(m.find("R_C ") != std::string::npos && m.find("L_C ") != std::string::npos);
    }
    CHECK(write_active_conf(d, true, true));
    CHECK(read_text(active_conf_path()) == two && read_text(active_model_path()) == model);
}

// The re-centre overlay switches active.conf when SteamVR's setting changes, and leaves it alone otherwise.
TEST(follow_eye_switches_only_on_a_change) {
    const TempHome home({"/.local/share"});
    StoredCal d = golden_cal().cal;
    CHECK(save_cal(cal_path(true), d));
    CHECK(write_active_conf(d, true, true));
    const std::string two = read_text(active_conf_path());
    const std::string edited = two + "# kept\n";
    CHECK(write_atomic(active_conf_path(), edited));
    follow_eye(kBothEyes, true, true);
    CHECK(read_text(active_conf_path()) == edited); // both eyes before and after: not touched
    follow_eye(0, true, true);
    CHECK(conf_eye(read_text(active_conf_path())) == 0); // the two-eye calibration's right eye
    d.eye = 1;
    d.created += 5;
    CHECK(save_cal(cal_path(true, 1), d));
    StoredCal got;
    CHECK(load_cal(cal_path(true, 1), got) && got.eye == 1);
    CHECK(load_cal(cal_path(true), got) && got.eye == kBothEyes);
    follow_eye(1, true, true);
    CHECK(read_text(active_conf_path()).find("id " + cal_id(d, true, 1) + "\n") != std::string::npos); // its own
    follow_eye(kBothEyes, true, true);
    CHECK(read_text(active_conf_path()) == two);
    CHECK(write_active_conf(StoredCal{}, true, true));
    follow_eye(0, true, true); // nothing in use, but a calibration is stored
    CHECK(conf_eye(read_text(active_conf_path())) == 0 && !conf_follows(kBothEyes));
    CHECK(std::remove(cal_path(true).c_str()) == 0);
    follow_eye(kBothEyes, true, true); // only a one-eye calibration: Valve's output with two eyes, ours again with one
    CHECK(read_text(active_conf_path()).find("\nid none") != std::string::npos && conf_follows(kBothEyes));
    follow_eye(1, true, true);
    CHECK(read_text(active_conf_path()).find("id " + cal_id(d, true, 1) + "\n") != std::string::npos);
}

// After a kFitVersion change: refitted and saved, or kept as .old (raw frames included) if it no longer fits.
TEST(load_and_refit_saves_or_keeps_the_old_file) {
    const TempHome home({"/.local/share"});
    const StoredCal &d = golden_cal().cal;
    const std::string path = cal_path(true);
    StoredCal stale = d, got;
    stale.fit_version = kFitVersion - 1;
    CHECK(save_cal(path, stale));
    CHECK(load_and_refit(path, got) == Refit::DONE && got.fit_version == kFitVersion && got.created == d.created);
    StoredCal reread;
    CHECK(load_cal(path, reread) && reread.fit_version == kFitVersion);
    CHECK(load_and_refit(path, got) == Refit::NONE && got.created == d.created);
    for (auto &r : stale.runs) r.dots.resize(2);
    CHECK(save_cal(path, stale));
    long long lost = 0;
    CHECK(load_and_refit(path, got, &lost) == Refit::FAILED);
    CHECK(got.created == 0 && lost == static_cast<long long>(d.created) && access(path.c_str(), F_OK) != 0);
    StoredCal kept;
    CHECK(load_cal(path + ".old", kept) && kept.created == d.created &&
          kept.runs[0].frames.size() == d.runs[0].frames.size());
}

TEST(one_eye_calibration_is_refitted_and_checked) {
    const TempHome home({"/.local/share"});
    for (const int e : {0, 1}) {
        StoredCal c = golden_cal().cal, got;
        for (auto &r : c.runs)
            for (auto &f : r.frames)
                if (f.eye != e) f.f = EyeFeat{};
        c.eye = e;
        c.fit_version = kFitVersion - 1;
        const std::string path = cal_path(false, e);
        CHECK(save_cal(path, c));
        CHECK(load_and_refit(path, got) == Refit::DONE && got.eye == e && got.created == c.created);
        const std::string text = read_text(path), key = fmt("\"eye\":%d", e);
        const size_t at = text.find(key);
        CHECK(at != std::string::npos);
        if (at == std::string::npos) continue;
        for (const char *bad : {"2", "-1", "\"right\"", "null"}) {
            std::string t = text;
            CHECK(write_atomic(path, t.replace(at, key.size(), std::string("\"eye\":") + bad)));
            CHECK(!load_cal(path, got));
        }
    }
}

TEST(capture_is_matched_to_its_request_by_token) {
    const uint64_t a = request_capture(), b = request_capture();
    CHECK(a != 0 && b > a && read_text(SHIM_CAL_REQ_PATH) == std::to_string(b) + "\n");
    CHECK(!capture_started(b)); // no capture file yet
    std::vector<char> file(sizeof(ShimCalHeader) + static_cast<size_t>(SHIM_CAL_N) * sizeof(ShimCalFrame));
    ShimCalHeader h{};
    h.magic = SHIM_CAL_MAGIC;
    h.frame_size = sizeof(ShimCalFrame);
    h.cap = SHIM_CAL_N;
    h.token = a; // the shim still answers the older request
    std::memcpy(file.data(), &h, sizeof h);
    CHECK(write_atomic(SHIM_CAL_PATH, std::string(file.begin(), file.end())));
    std::vector<CalFrame> frames;
    CHECK(!capture_started(b) && !read_capture(b, 0, frames) && capture_started(a));
    h.token = b;
    std::memcpy(file.data(), &h, sizeof h);
    CHECK(write_atomic(SHIM_CAL_PATH, std::string(file.begin(), file.end())));
    CHECK(capture_started(b) && read_capture(b, 0, frames) && frames.empty());
    end_capture();
    CHECK(access(SHIM_CAL_REQ_PATH, F_OK) != 0 && !capture_started(b));
}

TEST(ensure_tracker_service_file_installs_missing_unit) {
    const TempHome home;
    bool installed = true;
    CHECK(!ensure_tracker_service_file(&installed) && !installed);

    home.mkdirs({"/.local/lib/frame-eyecal"});
    const std::string src = home.dir + "/.local/lib/frame-eyecal/frame-eyecal-tracker.service";
    const std::string dst = home.dir + "/.config/systemd/user/frame-eyecal-tracker.service";
    write_file(src, "[Unit]\nDescription=test\n");

    CHECK(ensure_tracker_service_file(&installed) && installed);
    CHECK(read_text(dst) == "[Unit]\nDescription=test\n");

    write_file(src, "[Unit]\nDescription=changed\n");
    CHECK(ensure_tracker_service_file(&installed) && !installed);
    CHECK(read_text(dst) == "[Unit]\nDescription=test\n");
}

namespace {
// Fake HOME with the tracker script and unit, and a fake systemctl first on PATH; both log their arguments.
struct SwitchSandbox : TempHome {
    std::string saved_path;
    SwitchSandbox(const char *start_exit, const char *enable_exit)
        : TempHome({"/.local/lib/frame-eyecal", "/bin"}), saved_path(env_or_empty("PATH")) {
        const std::string lib = dir + "/.local/lib/frame-eyecal/";
        write_file(lib + "frame-eyecal-tracker.service", "[Unit]\n");
        write_file(lib + "frame-eyecal-tracker.sh",
                   fmt("#!/bin/sh\necho \"script $*\" >>%s/log\necho \"last line for $1\"\n"
                       "[ \"$1\" = start ] && exit %s\nexit 0\n",
                       dir.c_str(), start_exit)
                       .c_str());
        write_file(dir + "/bin/systemctl", fmt("#!/bin/sh\necho \"systemctl $*\" >>%s/log\n"
                                               "case \"$*\" in *enable*--now*) exit %s;; *is-enabled*) exit 1;; esac\n",
                                               dir.c_str(), enable_exit)
                                               .c_str());
        chmod((lib + "frame-eyecal-tracker.sh").c_str(), 0755);
        chmod((dir + "/bin/systemctl").c_str(), 0755);
        setenv("PATH", (dir + "/bin:" + saved_path).c_str(), 1);
    }
    ~SwitchSandbox() { setenv("PATH", saved_path.c_str(), 1); }
    SwitchSandbox(const SwitchSandbox &) = delete;
    SwitchSandbox &operator=(const SwitchSandbox &) = delete;
    SwitchSandbox(SwitchSandbox &&) = delete;
    SwitchSandbox &operator=(SwitchSandbox &&) = delete;
    [[nodiscard]] std::string log() const { return read_text(dir + "/log"); }
};
void wait_done(const Job &j) {
    for (int i = 0; i < 500 && !j.done.load(); i++) usleep(10000);
    CHECK(j.done.load());
}
} // namespace

TEST(service_enabled_follows_the_wants_link) {
    const SwitchSandbox sb("0", "0");
    CHECK(!tracker_service_enabled());
    const std::string wants = sb.dir + "/.config/systemd/user/default.target.wants";
    sb.mkdirs({"/.config/systemd/user/default.target.wants"});
    CHECK(symlink("../frame-eyecal-tracker.service", (wants + "/frame-eyecal-tracker.service").c_str()) == 0);
    CHECK(tracker_service_enabled()); // dangling (unit file gone) counts too, so a switch to stock removes it
}

TEST(switch_to_custom_enables_service_only_after_start) {
    const SwitchSandbox sb("0", "0");
    const auto j = switch_tracker(Tracker::CUSTOM);
    wait_done(*j);
    CHECK(j->ok && j->out == "last line for start");
    const std::string log = sb.log();
    const size_t start = log.find("script start"), enable = log.find("systemctl --user enable --now");
    CHECK(start != std::string::npos && enable != std::string::npos && start < enable);
    CHECK(log.find("disable") == std::string::npos);
}

TEST(failed_switch_to_custom_leaves_service_disabled) {
    const SwitchSandbox sb("1", "0");
    const auto j = switch_tracker(Tracker::CUSTOM);
    wait_done(*j);
    CHECK(!j->ok && j->out == "last line for start");
    const std::string log = sb.log();
    CHECK(log.find("enable --now") == std::string::npos);
    CHECK(log.find("systemctl --user disable --now") != std::string::npos);
}

TEST(switch_to_custom_goes_back_to_stock_if_service_cannot_be_enabled) {
    const SwitchSandbox sb("0", "1");
    const auto j = switch_tracker(Tracker::CUSTOM);
    wait_done(*j);
    CHECK(!j->ok && j->out == "The tracker service could not be enabled.");
    const std::string log = sb.log();
    CHECK(log.find("script stop") != std::string::npos && log.find("script start") < log.find("script stop"));
}
