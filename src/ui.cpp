#include "ui.h"

#include <cmath>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "canvas.h"
#include "custom_cal.h"
#include "common.h"
#include "custom_fit.h"
#include "geometry.h"
#include "playground.h"
#include "proc.h"
#include "link.h"
#include "test_result.h"
#include "tracker_log.h"
#include "tracker_record.h"
#include "tracker_switch.h"
#include "targets.h"
#include "update.h"
#include "vr_settings.h"

int Ui::run() {
    if (!font_init()) {
        fprintf(stderr, "no font found\n");
        return 1;
    }
    if (const char *pdir = getenv("EYECAL_PREVIEW")) return preview(pdir);
    if (!connect()) return 1;
    const std::string dir = data_dir();
    mkdir_p(dir);
    res_path = results_path();
    if (access(res_path.c_str(), F_OK) != 0 && access(choice_path().c_str(), F_OK) != 0)
        clear_legacy_refresh_rate(); // migrate from v1.0.x preferredRefreshRate=90
    if (access(res_path.c_str(), F_OK) != 0) load_old_inserts(dir + "/results.txt", inserts); // migrate from v1.0.1
    load_results(res_path, res, inserts);
    for (int e = 0; e < 2; e++) {
        bool ignored = false; // the lens setting is kept in res_path
        load_results(results_path(e), res_one[e], ignored);
    }
    load_custom();
    sync_rate_file(choice); // re-apply in case SteamVR reset settings
    printf("frame-eyecal: overlay %.2f m wide at %.2f m, tracker log %s\n", width_m, dist, log.path.c_str());

    while (!quit) {
        const double t = now_s();
        play_look();
        place_panel(t);
        handle_overlay_events(t);
        poll_scene();
        poll_tracker(t);
        poll_update(t);
        poll_tracker_switch(t);
        redraw(t);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    finish_tracker_switch();
    ov->DestroyOverlay(h);
    vr::VR_Shutdown();
    return 0;
}

void Ui::poll_scene() {
    std::vector<std::string> lines;
    lines.swap(early);
    if (!g_link.poll(lines) && (screen != Screen::MESSAGE || !msg_fatal))
        message("Something went wrong", "Part of the app stopped. Start it again from the SteamVR dashboard.", true);
    for (const auto &l : lines) on_scene_line(l);
}

void Ui::poll_tracker(double t) {
    for (const auto &l : log.poll()) on_tracker_line(parse_tracker_line(l), t);
    initial = false;
    poll_cam_rate(t);
    if (pending != 0 && t - pending > 1.5) {
        pending = 0;
        msg = log_seen ? "No answer from the eye tracker" : "Can't find the eye tracker log";
        msg_col = kWarn;
        dirty = true;
    }
}

void Ui::poll_cam_rate(double t) {
    if (t - cam_poll >= 0.25) {
        cam_poll = t;
        unsigned n = 0;
        if (cam_rec.open() && cam_rec.count(n)) cam_rate.feed(t, n);
        else cam_rate.reset();
    }
    const double m = cam_rate.fps(), f = m >= 0 ? m : log_fps;
    if (lround(f) != lround(cam_fps)) {
        dirty |= screen == Screen::SETTINGS || f < 30 || cam_fps < 30;
        cam_fps = f;
    }
}

void Ui::poll_update(double t) {
    if (upd_job && upd_job->done.load(std::memory_order_acquire)) {
        const std::shared_ptr<Job> j = std::move(upd_job);
        if (upd == Upd::CHECKING) {
            if (!j->ok) {
                upd = Upd::CHECK_FAILED;
                upd_err = j->out;
            } else if (!is_release_version(j->out)) {
                upd = Upd::CHECK_FAILED;
                upd_err = "The latest release on GitHub, " + j->out + ", is not a version number this app knows.";
            } else {
                upd_tag = j->out;
                upd = update_available(version, upd_tag) ? Upd::AVAILABLE : Upd::LATEST;
            }
            printf("update check: %s\n", j->out.c_str());
        } else if (upd == Upd::INSTALLING && !j->ok) {
            upd = Upd::INSTALL_FAILED;
            upd_err = j->out;
        }
        dirty = true;
    }
    if (upd != Upd::INSTALLING || t - upd_poll < 0.5) return;
    upd_poll = t;
    // install.sh usually kills this process; status file catches failures or non-dashboard launches.
    const int st = upd_job ? -1 : update_status();
    if (st == 0) {
        quit = true;
    } else if (st > 0) {
        upd = Upd::INSTALL_FAILED;
        upd_err = update_log_tail();
        if (upd_err.empty()) upd_err = fmt("The installer ended with error %d.", st);
        dirty = true;
    } else if (t - upd_since > 180) {
        upd = Upd::INSTALL_FAILED;
        upd_err = "No answer from the installer.";
        dirty = true;
    }
}

void Ui::redraw(double t) {
    if (clear_armed > 0 && t - clear_armed > 4) {
        clear_armed = 0;
        dirty = true;
    }
    if (flash_on != (screen == Screen::CAL && t - flash_t < 1.5)) {
        flash_on = !flash_on;
        dirty = true;
    }
    if (!dirty || panel_hidden(screen)) return;
    dirty = false;
    Canvas c = draw();
    if (use_gpu) gpu.upload(c.px, h);
    else ov->SetOverlayRaw(h, c.px.data(), kTex, kTex, 4);
}

// Wait for eye cameras to ramp up (~1 s after scene starts) before VR_Init: connecting an overlay during that
// window makes the tracker keep the slow rate. Gives up after 10 s.
void Ui::wait_for_cameras() {
    TrackerLog wait_log(log.path);
    wait_log.skip();
    // Tracker restart logs no rate change, so also measure record rate after 0.5 s (avoids stale pre-drop rate).
    TrackerRecord rec;
    RecordRate rate(1);
    printf("waiting for the eye cameras to speed up...\n");
    const double t0 = now_s();
    while (true) {
        const double t = now_s();
        if (t - t0 >= 10) break;
        if (!g_link.poll(early)) break;
        bool up = false;
        for (const auto &l : early) up |= l.rfind("error ", 0) == 0;
        for (const auto &l : wait_log.poll()) up |= parse_tracker_line(l).fps >= 30;
        unsigned n = 0;
        if (t - t0 >= 0.5 && rec.open() && rec.count(n)) rate.feed(t, n);
        up |= rate.fps() >= 30;
        if (up) {
            printf("eye cameras up after %.1f s\n", t - t0);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

bool Ui::connect() {
    log.path = steam_log_dir() + "eyetracking.txt";
    wait_for_cameras();
    vr::EVRInitError err = vr::VRInitError_None;
    vr::VR_Init(&err, vr::VRApplication_Overlay);
    if (err != vr::VRInitError_None) {
        fprintf(stderr, "SteamVR not available: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(err));
        return false;
    }
    ov = vr::VROverlay();
    if (!ov) {
        fprintf(stderr, "this SteamVR version is too old for Frame-EyeCal (needs %s)\n", vr::IVROverlay_Version);
        return false;
    }
    if (ov->CreateOverlay(kPanelOverlay, "Frame-EyeCal", &h) != vr::VROverlayError_None) {
        fprintf(stderr, "cannot create the overlay (already running?)\n");
        return false;
    }
    ov->SetOverlayWidthInMeters(h, static_cast<float>(width_m));
    vr::HmdVector2_t mscale = {{static_cast<float>(kTex), static_cast<float>(kTex)}};
    ov->SetOverlayMouseScale(h, &mscale);
    ov->SetOverlayFlag(h, vr::VROverlayFlags_EnableClickStabilization, true);
    set_laser(true);
    use_gpu = gpu.init();
    if (!use_gpu) fprintf(stderr, "Vulkan setup for the panel failed, using SetOverlayRaw\n");
    return true;
}

void Ui::hide_panel() {
    shown = false;
    ov->HideOverlay(h);
}
void Ui::show_panel() {
    if (!shown) {
        shown = true;
        ov->ShowOverlay(h);
    }
}

// Any overlay laser click feeds the eye tracker as calibration. Buttons act on press and disable the laser briefly
// so mouse-up never arrives and the tracker drops it ("Next interaction not mouse-up").
void Ui::set_laser(bool on) {
    ov->SetOverlayInputMethod(h, on ? vr::VROverlayInputMethod_Mouse : vr::VROverlayInputMethod_None);
    ov->SetOverlayFlag(h, vr::VROverlayFlags_MakeOverlaysInteractiveIfVisible, on);
}

// Head-locked during CAL so target eccentricities match test dots; otherwise world-locked, following past 25 deg.
void Ui::place_panel(double t) {
    if (screen == Screen::CAL && snap && !passthrough) {
        vr::HmdMatrix34_t pm = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, static_cast<float>(-dist)}}};
        ov->SetOverlayTransformTrackedDeviceRelative(h, vr::k_unTrackedDeviceIndex_Hmd, &pm);
        snap = false;
        show_panel();
    }
    if (screen == Screen::CAL || panel_hidden(screen) || passthrough) return;
    vr::TrackedDevicePose_t pose{};
    vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, &pose, 1);
    if (!pose.bPoseIsValid) return;
    const auto &m = pose.mDeviceToAbsoluteTracking.m;
    const V3 head{m[0][3], m[1][3], m[2][3]}, fwd{-m[0][2], -m[1][2], -m[2][2]};
    const V3 want = head + fwd * dist;
    if (snap) {
        panel_pos = want;
        snap = following = false;
    } else {
        const V3 v = panel_pos - head;
        if (dot(v, fwd) / sqrt(dot(v, v)) < cos(25 * kDeg) && t - last_click > 1) following = true;
        if (!following) return;
        panel_pos = panel_pos + (want - panel_pos) * 0.12;
        const V3 left = want - panel_pos;
        following = sqrt(dot(left, left)) > 0.01;
    }
    const V3 z = normalized(head - panel_pos), x = normalized({z.z, 0, -z.x}), y = cross(z, x);
    const auto f = [](double a) { return static_cast<float>(a); };
    vr::HmdMatrix34_t pm = {{{f(x.x), f(y.x), f(z.x), f(panel_pos.x)},
                             {0, f(y.y), f(z.y), f(panel_pos.y)},
                             {f(x.z), f(y.z), f(z.z), f(panel_pos.z)}}};
    ov->SetOverlayTransformAbsolute(h, vr::TrackingUniverseStanding, &pm);
    show_panel();
}

void Ui::handle_overlay_events(double t) {
    vr::VREvent_t ev{};
    while (ov->PollNextOverlayEvent(h, &ev, sizeof ev)) on_overlay_event(ev, t);
    if (laser_back > 0 && t > laser_back) {
        laser_back = 0;
        set_laser(true);
    }
    while (vr::VRSystem()->PollNextEvent(&ev, sizeof ev)) {
        if (ev.eventType == vr::VREvent_Quit) quit = true;
        if (ev.eventType == vr::VREvent_RoomViewShown) {
            passthrough = true;
            hide_panel();
        }
        if (ev.eventType == vr::VREvent_RoomViewHidden) {
            passthrough = false;
            snap = true;
        }
    }
}

void Ui::on_overlay_event(const vr::VREvent_t &ev, double t) { // OpenVR mouse y is bottom-up
    const int x = static_cast<int>(ev.data.mouse.x), y = kTex - static_cast<int>(ev.data.mouse.y);
    int hit = -1;
    for (size_t i = 0; i < buttons.size(); i++)
        if (clickable(buttons[i].kind) && ::hit(buttons[i], x, y)) hit = static_cast<int>(i);
    if (ev.eventType == vr::VREvent_MouseMove && hit != hover) {
        hover = hit;
        dirty = true;
    }
    if (ev.eventType == vr::VREvent_MouseLeave) {
        hover = -1;
        dirty = true;
    }
    if (ev.eventType == vr::VREvent_MouseButtonDown && hit >= 0) { // see set_laser
        set_laser(false);
        laser_back = t + 0.4;
        const std::string id = buttons[static_cast<size_t>(hit)].id; // act() may rebuild buttons
        act(id);
        return;
    }
    if (ev.eventType != vr::VREvent_MouseButtonUp) return;
    last_click = t;
    if (screen == Screen::CAL) on_cal_click(x, y, t);
}

void Ui::on_cal_click(int x, int y, double t) {
    auto [tx, ty] = cal_target_px();
    if (fabs(x - tx) < 40 && fabs(y - ty) < 40) {
        pending = t;
    } else {
        msg = "Aim at the yellow square";
        msg_col = kWarn;
        dirty = true;
    }
}

void Ui::on_tracker_line(const TrackerLine &e, double t) {
    log_seen = true;
    if (e.startup) {
        accepts_since_start = 0;
        log_fps = -1;
        cal_stale = false;
        if (!e.version.empty()) et_version = e.version;
    }
    if (screen == Screen::TESTING) {
        test_drop_l += e.drop_l;
        test_drop_r += e.drop_r;
    }
    if (e.fps >= 0) log_fps = e.fps;
    if (e.accept) accepts_since_start++;
    dirty |= e.accept;
    if (!initial && screen == Screen::CAL) on_cal_verdict(e, t);
}

void Ui::on_cal_verdict(const TrackerLine &e, double t) {
    if (e.accept && pending == 0) { // stray accepted click (not on square)
        cal_keep(-1);
        return;
    }
    if (pending == 0 || (!e.accept && e.reject == Reject::NONE)) return;
    pending = 0;
    if (e.accept) {
        fails_here = 0;
        flash_col = kGood;
        flash_t = t;
        if (!cal_keep(cur_target())) {
            msg = fmt("Got it (%d of %d)", kept_points(), kCalPositions);
            msg_col = kGood;
        }
        if (!next_open()) {
            cal_stale = false;
            go(Screen::CAL_DONE);
        }
    } else {
        switch (e.reject) {
        case Reject::SLOW: msg = "Too slow. Tap quicker"; break;
        case Reject::EYES: msg = "Eyes moved. Keep looking at the square"; break;
        case Reject::POINTER: msg = "Laser moved. Hold steady"; break;
        default: msg = "Not accepted. Try again"; break;
        }
        msg_col = flash_col = kBad;
        flash_t = t;
        if (++fails_here >= 6) {
            fails_here = 0;
            int before = step;
            next_open();
            if (step != before) {
                msg = "Skipped for now, it comes back later";
                msg_col = kWarn;
            }
        }
    }
    dirty = true;
}

static_assert(kCalPositions == kTrackerKeeps, "calibrate as many positions as the tracker keeps clicks");

bool Ui::cal_keep(int target) {
    const int dropped = keep_click(cal_kept, target);
    if (dropped < 0 || kept(dropped)) return false;
    msg = "Extra click replaced an earlier square. Repeat it";
    msg_col = kWarn;
    dirty = true;
    return true;
}

bool Ui::next_open() {
    for (int k = 1; k <= kCalPositions; k++)
        if (!kept(kCalOrder[(step + k) % kCalPositions])) {
            step = (step + k) % kCalPositions;
            return true;
        }
    return false;
}

Ui::Px Ui::cal_target_px() const {
    const Target &tg = kTargets[cur_target()];
    return {kTex / 2.0 + dist * tan(tg.yaw * kDeg) * px_per_m, kTex / 2.0 - dist * tan(tg.pitch * kDeg) * px_per_m};
}

void Ui::go(Screen s) {
    // Leaving the calibration intro cancels a pending start, except for a look at "?" help.
    if (screen == Screen::CCAL_INTRO && s != Screen::CCAL_INTRO && s != Screen::INFO && ccal_wait > 0) {
        ccal_wait = 0;
        end_capture();
    }
    if (!in_ccal_flow(s)) drop_uncalibrated_custom();
    play_paused = screen == Screen::PLAYING && s == Screen::PLAY_MENU;
    if (screen == Screen::PLAYING && s != Screen::PLAYING) g_link.send("pstop");
    screen = s;
    dirty = true;
    snap = true;
    hover = -1;
    clear_armed = 0;
    saved_image.clear();
}

void Ui::message(const std::string &title, const std::string &text, bool fatal, const std::string &retry_id,
                 const std::string &retry_label) {
    msg_title = title;
    msg_text = text;
    msg_fatal = fatal;
    msg_retry_id = retry_id;
    msg_retry_label = retry_label;
    go(Screen::MESSAGE);
}

void Ui::start_test() {
    hide_panel();
    test_drop_l = test_drop_r = 0;
    const LiveTracker l = read_live_tracker();
    test_st = l.status_ok && l.st.cal_on ? l.st : ShimStatus{};
    g_link.send("test");
    go(Screen::TESTING);
}

// Calibrated custom tracker bypasses Valve's filter, so use shim loss counters instead of log dropouts.
void Ui::test_losses(TestResult &r) const {
    r.drop_l = test_drop_l;
    r.drop_r = test_drop_r;
    const LiveTracker lt = read_live_tracker();
    if (test_st.pid && lt.status_ok && lt.st.pid == test_st.pid) {
        r.drop_l = static_cast<int>(lt.st.loss_n[0] - test_st.loss_n[0]);
        r.drop_r = static_cast<int>(lt.st.loss_n[1] - test_st.loss_n[1]);
    }
    if (eye == 0) r.drop_l = 0; // not tracked
    if (eye == 1) r.drop_r = 0;
}

void Ui::save() {
    save_results(res_path, res, inserts);
    if (eye != kBothEyes) save_results(results_path(eye), results(), inserts);
}

void Ui::share_image() {
    Canvas c = draw(true);
    std::string dir = home(".") + "/Pictures";
    mkdir_p(dir);
    char name[64];
    const time_t now = time(nullptr);
    tm l{};
    localtime_r(&now, &l);
    strftime(name, sizeof name, "frame-eyecal-%Y%m%d-%H%M%S.png", &l);
    std::string err = write_png(c, dir + "/" + name);
    saved_ok = err.empty();
    if (saved_ok) {
        saved_image = std::string("Saved to Pictures/") + name;
        printf("saved %s/%s\n", dir.c_str(), name);
    } else {
        saved_image = "Not saved: " + err;
        fprintf(stderr, "saving %s/%s failed: %s\n", dir.c_str(), name, err.c_str());
    }
}

void Ui::set_inserts(bool on) {
    if (on == inserts) return;
    inserts = on;
    if (accepts_since_start > 0) cal_stale = !cal_stale;
    save();
    // Prompt calibration if this lens slot has none.
    if (choice.tracker == Tracker::CUSTOM && custom_available() && ccal_now().created == 0) open_ccal_intro();
    dirty = true;
}

void Ui::check_update() {
    if (upd != Upd::CHECKING || !upd_job) {
        upd = Upd::CHECKING;
        upd_job = check_latest();
    }
    go(Screen::UPDATE);
}

void Ui::install_update() {
    if (upd != Upd::AVAILABLE) return;
    upd = Upd::INSTALLING;
    upd_since = now_s();
    upd_job = start_install();
    printf("installing %s\n", upd_tag.c_str());
    dirty = true;
}

void Ui::clear_results() {
    if (clear_armed == 0) {
        clear_armed = now_s();
    } else {
        results() = {};
        clear_armed = 0;
        save();
    }
    dirty = true;
}

// Panel must stay hidden so scene keeps focus/gaze and clicks don't trigger calibration.
void Ui::start_play() {
    if (!near_far_ok()) play_opts.mode = PlayMode::CURSOR;
    g_link.send(play_opts.line());
    look_armed = false;
    hide_panel();
    go(Screen::PLAYING);
}

static constexpr double kLookDownDeg = -35, kLookUpDeg = -20;

// Tilt head down past kLookDownDeg to pause to PLAY_MENU (armed once head rises past kLookUpDeg).
void Ui::play_look() {
    if (screen != Screen::PLAYING) return;
    vr::TrackedDevicePose_t pose{};
    vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, &pose, 1);
    if (!pose.bPoseIsValid) return;
    const auto &m = pose.mDeviceToAbsoluteTracking.m;
    const double pitch = asin(std::clamp(-static_cast<double>(m[1][2]), -1.0, 1.0)) / kDeg;
    look_armed |= pitch > kLookUpDeg;
    if (look_armed && pitch < kLookDownDeg) go(Screen::PLAY_MENU);
}

bool Ui::play_opt(const std::string &id) {
    const size_t u = id.rfind('_');
    if (u == std::string::npos || !play_opts.set(id.substr(0, u), atoi(id.c_str() + u + 1))) return false;
    dirty = true;
    return true;
}

void Ui::set_rec_ok(bool ok) {
    rec_ok = ok;
    if (!ok) play_opts.mode = PlayMode::CURSOR;
    dirty = true;
}

bool Ui::play_act(const std::string &id) {
    if (id == "play") {
        set_rec_ok(tracker_record_problem().empty());
        go(Screen::PLAY_MENU);
    } else if (id == "play_start") {
        start_play();
    } else {
        return play_opt(id);
    }
    return true;
}

void Ui::act(const std::string &id) {
    if (id == "cal") {
        if (custom_running()) open_ccal_intro();
        else go(Screen::CAL_INTRO);
    } else if (id == "test") {
        go(Screen::TEST_INTRO);
    } else if (id == "menu") {
        go(Screen::MENU);
    } else if (id == "exit") {
        quit = true;
    } else if (id == "test_start") {
        start_test();
    } else if (id == "compare") {
        go(Screen::COMPARE);
    } else if (id == "help") {
        go(Screen::HELP);
    } else if (id == "settings") {
        go(Screen::SETTINGS);
    } else if (id == "terms") {
        terms_back = screen;
        go(Screen::TERMS);
    } else if (id == "terms_back") {
        go(terms_back);
    } else if (id == "lens_1" || id == "lens_0") {
        set_inserts(id == "lens_1");
    } else if (id == "share") {
        share_image();
        dirty = true;
    } else if (id == "clear") {
        clear_results();
    } else if (tracker_act(id) || play_act(id)) {
    } else if (id == "update") {
        check_update();
    } else if (id == "upd_yes") {
        install_update();
    } else if (id == "cal_start") {
        cal_kept.clear();
        step = fails_here = 0;
        pending = 0;
        cal_start = now_s();
        msg = "Aim at the yellow square, look at its center, tap";
        msg_col = kText;
        go(Screen::CAL);
    }
}

bool Ui::on_play_line(const std::string &l) {
    if (l.rfind("prec ", 0) == 0) {
        set_rec_ok(l == "prec ok");
        if (!rec_ok)
            printf("playground: no tracker record (%s)\n", l.substr(std::min(l.size(), sizeof "prec no")).c_str());
        return true;
    }
    return false;
}

void Ui::on_scene_line(const std::string &l) {
    if (l.rfind("hz ", 0) == 0) {
        display_hz = atoi(l.c_str() + 3);
        dirty = true;
    } else if (l.rfind("error ", 0) == 0) {
        std::string e = l.substr(6);
        if (e == kNoEyes)
            message("Eye tracking is off", "Turn it on in the SteamVR settings, then start this app again.", true);
        else message("Couldn't start", "Something went wrong (" + e + "). Start this app again.", true);
    } else if (on_play_line(l) || on_ccal_line(l)) {
    } else if (l == "nofocus") {
        message("Test stopped", "The SteamVR menu probably opened. Close it and test again.", false);
    } else if (l.rfind("result", 0) == 0) {
        TestResult r;
        if (read_measures(l.c_str() + 6, r)) {
            r.when = static_cast<double>(time(nullptr));
            test_losses(r);
            r.app_ver = saved_version();
            r.et_ver = et_version;
            last = r;
            last_reason = count_reason();
            last_tracker = tracker_now();
            last_eye = eye;
            if (last_reason == NotCounted::NONE) {
                results()[last_tracker][inserts] = r;
                save();
            }
            printf("test: %s\n", measures_str(r).c_str());
            go(Screen::TEST_DONE);
        } else {
            message("No eye data",
                    "The test got no eye data at all. Check that the headset sits well and eye tracking is on in "
                    "the SteamVR settings, then test again.",
                    false);
        }
    }
}
