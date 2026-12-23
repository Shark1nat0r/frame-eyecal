#include <openvr.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../shim/shim_proto.h"
#include "common.h"
#include "custom_cal.h"
#include "custom_fit.h"
#include "link.h"
#include "proc.h"
#include "test_result.h"
#include "tracker_switch.h"
#include "ui.h"
#include "vr_settings.h"

namespace {
constexpr double kCaptureWaitS = 3; // shim polls capture request every 0.5 s
constexpr double kStartWaitS = 20;

// Headset IPD in m (0 if unknown).
double headset_ipd() {
    vr::IVRSystem *sys = vr::VRSystem();
    const float v =
        sys ? sys->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_UserIpdMeters_Float) : 0;
    return ipd_ok(v) ? v : 0;
}
} // namespace

void Ui::load_custom() {
    end_capture(); // clear stale capture request from prior crash
    load_rate_before(rate_path(), choice_path()); // moves a pre-rate.json value out before tracker.json is saved
    choice = load_choice(choice_path());
    // Before the reset below, so a Custom choice paused by a tracker from elsewhere is kept like an unsupported one.
    live = read_live_tracker();
    custom_why = custom_why_now(live.elsewhere);
    eye = tracked_eye(kBothEyes);
    std::string lost;
    const auto add_lost = [&lost](long long created, bool ins, const std::string &of) {
        lost += (lost.empty() ? "" : " and ") + std::string("the one from ") + date_str(created) + of +
                (ins ? " with lens inserts" : " without lens inserts");
    };
    for (int i = 0; i < 2; i++) {
        const char *name = i ? "inserts" : "bare";
        long long created = 0;
        switch (load_and_refit(cal_path(i == 1), ccal[i], &created)) {
        case Refit::NONE: break;
        case Refit::DONE: printf("custom calibration (%s) fitted again for this version\n", name); break;
        case Refit::FAILED:
            printf("custom calibration (%s) could not be fitted again for this version: kept as %s.old\n", name,
                   cal_path(i == 1).c_str());
            add_lost(created, i == 1, "");
            break;
        }
        ccal[i].runs = {}; // raw frames matter only to a refit, which load_and_refit just did
    }
    for (int i = 0; i < 2; i++)
        for (int e = 0; e < 2; e++) {
            const std::string path = cal_path(i == 1, e);
            long long created = 0;
            if (load_and_refit(path, ccal_one[i][e], &created) == Refit::FAILED) {
                printf("custom calibration could not be fitted again for this version: kept as %s.old\n", path.c_str());
                if (e == eye) add_lost(created, i == 1, std::string(" for your ") + eye_name(e) + " eye");
            }
            ccal_one[i][e].runs = {};
        }
    applied = choice;
    if (choice.tracker == Tracker::CUSTOM && custom_available() && !calibrated_any()) choice.tracker = Tracker::STOCK;
    if (!lost.empty()) cal_lost_message(lost);
    sw_to = choice.tracker;
    // Recover from crash during trial custom-cal switch (service may remain enabled even if tracker stopped):
    // sync_tracker() then switches to stock.
    if (choice.tracker == Tracker::STOCK && (custom_running() || tracker_service_enabled())) sw_to = Tracker::CUSTOM;
}

void Ui::sync_tracker() {
    const Tracker want = choice.tracker == Tracker::CUSTOM || ccal_trial ? Tracker::CUSTOM : Tracker::STOCK;
    if (want == Tracker::CUSTOM) {
        // Shim reloads active.conf within ~1 s.
        const ConfKey k{inserts, choice.recentre, ccal_now().created, eye};
        if (conf_written != k) write_active_conf(ccal_now(), inserts, choice.recentre, eye);
        conf_written = k;
    } else {
        conf_written.reset();
    }
    if (choice != applied) {
        save_choice(choice_path(), choice);
        sync_rate_file(choice);
        applied = choice;
    }
    if (!sw_job && want != sw_to) {
        sw_to = want;
        sw_job = switch_tracker(want);
    }
}

void Ui::on_switch_done(const Job &j) {
    sw_err = j.ok ? "" : j.out;
    printf("tracker switch: %s %s\n", j.ok ? "done" : "failed:", j.out.c_str());
    if (j.ok || sw_to != Tracker::CUSTOM) return;
    // switch_tracker put the stock tracker back: follow it, or the custom card waits at "Starting..." for good.
    sw_to = Tracker::STOCK;
    choice.tracker = Tracker::STOCK;
    if (ccal_trial) {
        ccal_trial = false;
        if (ccal_wait > 0) ccal_start_failed(j.out.empty() ? "The custom tracker did not start. Try again." : j.out);
    }
}

void Ui::ccal_start_failed(const std::string &why) {
    ccal_wait = 0;
    message("Calibration didn't start", why, false, "ccal_start", "Try again");
}

void Ui::open_ccal_intro() {
    if (screen != Screen::CCAL_INTRO) ccal_back = screen;
    go(Screen::CCAL_INTRO);
}

void Ui::cal_lost_message(const std::string &which) {
    message("Calibrate again",
            "Frame-EyeCal was updated and could not carry over your custom calibration (" + which +
                "). Calibrate again to use the custom tracker.",
            false, "ccal_intro", "Calibrate");
}

void Ui::finish_tracker_switch() {
    drop_uncalibrated_custom();
    for (const double t0 = now_s(); now_s() - t0 < 15;) { // wait for switch thread before process exit
        if (sw_job && sw_job->done.load(std::memory_order_acquire)) {
            on_switch_done(*sw_job);
            sw_job.reset();
        }
        sync_tracker();
        if (!sw_job) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

NotCounted Ui::count_reason() const {
    if (live.running == Running::OTHER) return NotCounted::OTHER;
    if (!custom_running()) return stock_not_counted(log_seen, accepts_since_start, cal_stale, inserts);
    if (!live.status_ok || live.st.state != SHIM_ACTIVE) return NotCounted::CUSTOM_LOADING;
    const StoredCal &c = ccal_now();
    if (c.created == 0) return NotCounted::CUSTOM_UNCAL;
    if (!live.st.cal_on && live.st.why[0]) return NotCounted::CUSTOM_FAILED;
    if (cal_id(c, inserts, eye) != live.st.conf_id || !live.st.cal_on) return NotCounted::CUSTOM_CAL_LOADING;
    return NotCounted::NONE;
}

void Ui::poll_tracker_switch(double t) {
    if (sw_job && sw_job->done.load(std::memory_order_acquire)) {
        const std::shared_ptr<Job> j = std::move(sw_job);
        on_switch_done(*j);
        live_poll = -10;
        dirty = true;
    }
    sync_tracker();
    if (screen == Screen::CCAL_INTRO && ccal_wait > 0) poll_ccal_start(t);
    if (t - live_poll < 1) return;
    live_poll = t;
    if (screen != Screen::TESTING && screen != Screen::CCALIBRATING) { // these belong to the eye they started with
        const int e = tracked_eye(eye);
        if (e != eye) dirty = true;
        eye = e;
    }
    const LiveTracker l = read_live_tracker();
    if (live_changed(l, live)) dirty = true;
    if (l.elsewhere != live.elsewhere) custom_why = custom_why_now(l.elsewhere);
    live = l;
}

void Ui::poll_ccal_start(double t) {
    if (!ccal_token) {
        ShimStatus st{};
        if (custom_running() && !sw_job && read_shim_status(st) && st.state == SHIM_ACTIVE) {
            ccal_token = request_capture();
            if (!ccal_token) {
                ccal_start_failed("The custom tracker could not be reached. Try again.");
                return;
            }
            ccal_since = t;
        } else if (t - ccal_wait > kStartWaitS) {
            ccal_start_failed("The custom tracker did not start. Try again. If it keeps failing, restart SteamVR.");
        }
        return;
    }
    if (capture_started(ccal_token)) {
        ccal_wait = 0;
        hide_panel();
        g_link.send("ccal");
        go(Screen::CCALIBRATING);
    } else if (t - ccal_since > kCaptureWaitS) {
        end_capture();
        ccal_start_failed("The custom tracker did not start recording. Try again.");
    }
}

void Ui::choose_tracker(Tracker t) {
    if (sw_job || (t == Tracker::CUSTOM && !custom_available())) return;
    choice.tracker = t;
    sw_err.clear();
    dirty = true;
}

void Ui::drop_uncalibrated_custom(bool keep_other) {
    const bool keep = ccal_now().created != 0 || (keep_other && calibrated_any());
    if (!ccal_trial && (choice.tracker != Tracker::CUSTOM || keep)) return;
    ccal_trial = false;
    choice.tracker = Tracker::STOCK;
    sw_err.clear();
    dirty = true;
}

void Ui::set_force90(bool on) {
    if (choice.force90 == on) return;
    choice.force90 = on;
    dirty = true;
}

void Ui::set_recentre(bool on) {
    if (choice.recentre == on) return;
    choice.recentre = on;
    dirty = true;
}

void Ui::info(const std::string &key) {
    if (!has_info(key)) return;
    if (screen != Screen::INFO) info_back = screen;
    info_key = key;
    go(Screen::INFO);
}

bool Ui::tracker_act(const std::string &id) {
    if (id == "tracker") {
        if (screen != Screen::TRACKER) tracker_back = screen;
        live_poll = -10;
        go(Screen::TRACKER);
    } else if (id == "tracker_back") {
        go(tracker_back);
    } else if (id == "use_stock") {
        choose_tracker(Tracker::STOCK);
    } else if (id == "use_custom") {
        choose_tracker(Tracker::CUSTOM);
    } else if (id == "f90_1" || id == "f90_0") {
        set_force90(id == "f90_1");
    } else if (id == "rc_1" || id == "rc_0") {
        set_recentre(id == "rc_1");
    } else if (id == "info_back") {
        go(info_back);
    } else if (id.rfind("info_", 0) == 0) {
        info(id.substr(5));
    } else if (id == "ccal_intro") {
        open_ccal_intro();
    } else if (id == "ccal_back") {
        drop_uncalibrated_custom(false); // "Use standard" / "Cancel"
        go(ccal_back);
    } else if (id == "ccal_start") {
        start_custom_cal();
    } else {
        return false;
    }
    return true;
}

void Ui::start_custom_cal() {
    if (ccal_wait > 0 || !custom_available()) return;
    go(Screen::CCAL_INTRO); // handles retry from CCAL_DONE
    cdots.clear();
    if (choice.tracker == Tracker::STOCK && !custom_running() && !sw_job) {
        ccal_trial = true; // sync_tracker() starts it
        sw_err.clear();
    }
    ccal_token = 0;
    ccal_wait = now_s();
    dirty = true;
}

bool Ui::on_ccal_line(const std::string &l) {
    if (l.rfind("cdot ", 0) == 0) {
        double yaw = 0, pitch = 0, dist = 0, t0 = 0, t1 = 0;
        if (sscanf(l.c_str() + 5, "%*d %lf %lf %lf %lf %lf", &yaw, &pitch, &dist, &t0, &t1) == 5)
            cdots.push_back({yaw, pitch, dist, t0, t1});
        return true;
    }
    if (l == "cdone") {
        if (screen == Screen::CCALIBRATING) finish_custom_cal();
        return true;
    }
    if (l == "cnofocus") {
        if (screen != Screen::CCALIBRATING) return true;
        cancel_custom_cal();
        message("Calibration stopped", "The SteamVR menu probably opened. Close it and calibrate again.", false,
                "ccal_start", "Calibrate again");
        return true;
    }
    return false;
}

void Ui::cancel_custom_cal() {
    g_link.send("cstop");
    end_capture();
    cdots.clear();
}

void Ui::finish_custom_cal() {
    std::vector<CalFrame> frames;
    const bool have = read_capture(ccal_token, ccal_since, frames);
    end_capture();
    CamCal cam{};
    std::string why;
    std::vector<CalRun> runs(1);
    const size_t nframes = frames.size();
    cfit = CustomFit{};
    if (!have || frames.empty()) {
        cfit.why = "No eye data came from the custom tracker. Try again.";
    } else if (cdots.empty()) {
        cfit.why = "The calibration did not finish. Try again.";
    } else if (!read_cam_cal(cam, why)) {
        cfit.why = why;
    } else {
        runs[0].frames = std::move(frames);
        runs[0].dots = cdots;
        cfit = fit_custom(cam, runs, eye);
    }
    printf("custom calibration: %zu frames, %zu dots, %s\n", nframes, cdots.size(),
           cfit.ok ? "fitted" : cfit.why.c_str());
    if (cfit.ok) {
        StoredCal c = make_cal(cfit, cam, std::move(runs), saved_version(), headset_ipd(), eye);
        if (!save_cal(cal_path(inserts, eye), c) || !write_active_conf(c, inserts, choice.recentre, eye)) {
            cfit.ok = false;
            cfit.why = "The calibration could not be saved (" + custom_dir() + ").";
        } else {
            choice.tracker = Tracker::CUSTOM;
            ccal_trial = false;
            c.runs = {}; // saved; only a refit at the next launch reads them
            (eye == kBothEyes ? ccal[inserts] : ccal_one[inserts][eye]) = std::move(c);
        }
    }
    go(Screen::CCAL_DONE);
}

TrackerState Ui::tracker_now_state() const {
    return tracker_state(choice.tracker, live.running, sw_job != nullptr, !sw_err.empty(), custom_why.empty());
}
