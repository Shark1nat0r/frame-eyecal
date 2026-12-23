// Renders sample screenshots of all screens to PNG (no SteamVR needed).
#include <cstdio>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

#include "../shim/shim_proto.h"
#include "canvas.h"
#include "common.h"
#include "custom_cal.h"
#include "custom_fit.h"
#include "playground.h"
#include "proc.h"
#include "targets.h"
#include "test_result.h"
#include "tracker_log.h"
#include "tracker_switch.h"
#include "recentre.h"
#include "ui.h"

template <class D> void Ui::preview_tracker(D &dump) {
    screen = Screen::TRACKER;
    dump("tracker_stock");
    live.running = Running::OTHER;
    live.other_lib = "other_shim.so";
    ccal[0].created = 1795000000;
    dump("tracker_other");
    choice.tracker = Tracker::CUSTOM;
    dump("tracker_other_custom");
    screen = Screen::SETTINGS;
    dump("settings_other");
    choice.tracker = Tracker::STOCK;
    screen = Screen::TRACKER;
    live.running = Running::NONE;
    live.other_lib.clear();
    ccal[0].created = 0;
    sw_job = std::make_shared<Job>();
    choice.tracker = Tracker::CUSTOM;
    dump("tracker_switching");
    screen = Screen::MENU;
    dump("menu_switching");
    screen = Screen::TRACKER;
    sw_job.reset();
    choice.tracker = Tracker::STOCK;
    screen = Screen::CCAL_INTRO;
    dump("ccal_intro_first");
    ccal_wait = 1;
    dump("ccal_intro_starting");
    ccal_wait = 0;
    choice.tracker = Tracker::CUSTOM;
    dump("ccal_intro_lens");
    eye = 0;
    dump("ccal_intro_one_eye");
    screen = Screen::SETTINGS;
    dump("settings_one_eye");
    screen = Screen::MENU;
    dump("menu_one_eye");
    screen = Screen::INFO;
    info_key = "eye";
    dump("info_one_eye");
    screen = Screen::CCAL_INTRO;
    eye = kBothEyes;
    screen = Screen::TRACKER;
    live.running = Running::CUSTOM;
    live.status_ok = true;
    live.st.state = SHIM_ACTIVE;
    ccal[0].created = 1795000000;
    ccal[0].model = "x";
    snprintf(live.st.conf_id, sizeof live.st.conf_id, "%s", cal_id(ccal[0], false).c_str());
    live.st.cal_on = 1;
    choice.force90 = true;
    dump("tracker_custom");
    eye = 1;
    dump("tracker_one_eye_shared");
    screen = Screen::CCAL_INTRO;
    dump("ccal_intro_one_eye_shared");
    ccal_one[0][1].created = 1795100000;
    ccal_one[0][1].eye = 1;
    screen = Screen::TRACKER;
    dump("tracker_one_eye");
    ccal_one[0][1] = StoredCal();
    eye = kBothEyes;
    screen = Screen::SETTINGS;
    dump("settings_custom");
    screen = Screen::MENU;
    dump("menu_custom");
    info_key = "f90";
    screen = Screen::INFO;
    dump("info_f90");
    info_key = "rc";
    dump("info_rc");
    info_key = "custom";
    dump("info_custom");
    screen = Screen::CCAL_INTRO;
    dump("ccal_intro");
    cfit.ok = true;
    cfit.rms[0] = 0.7;
    cfit.rms[1] = 1.0;
    screen = Screen::CCAL_DONE;
    dump("ccal_done");
    cfit.ok = false;
    cfit.why = "Too few dots were usable for the right eye (10). Look at each dot until it moves on, and try again.";
    dump("ccal_failed");
    cfit.ok = true;
    custom_why = custom_unsupported("0123");
    live.running = Running::STOCK;
    screen = Screen::TRACKER;
    dump("tracker_unsupported");
    screen = Screen::MENU;
    dump("menu_custom_paused");
    custom_why = kElsewhereWhy;
    live.elsewhere = true;
    dump("menu_custom_elsewhere");
    screen = Screen::TRACKER;
    dump("tracker_elsewhere");
    custom_why.clear();
    choice = TrackerChoice();
    live = LiveTracker();
    ccal[0] = StoredCal();
}

template <class D> void Ui::preview_results(D &dump) {
    const double grid[kGrid] = {2.9, 2.4, 3.1, 2.1, 1.5, 2.2, 4.1, 3.5, 4.4};
    TestResult r;
    r.when = 1;
    r.delay = 85;
    r.acc = 1.6;
    r.prec = 0.4;
    r.bh = 0.6;
    r.bv = -0.3;
    for (int g = 0; g < kGrid; g++) r.grid[g] = grid[g] * 0.7;
    r.dark = 1.7;
    r.bright = 2.0;
    r.drop_l = 3;
    r.drop_r = 12;
    res[kStockTracker][0] = r;
    res[kCustomTracker][0] = r;
    res[kCustomTracker][0].acc = 0.9;
    res[kCustomTracker][0].prec = 0.2;
    res[kCustomTracker][0].bh = 0.2;
    res[kCustomTracker][0].bv = -0.1;
    res[kCustomTracker][0].delay = 40;
    res[kCustomTracker][0].drop_l = res[kCustomTracker][0].drop_r = 0;
    for (int g = 0; g < kGrid; g++) res[kCustomTracker][0].grid[g] = grid[g] * 0.35;
    res[kCustomTracker][0].dark = 1.0;
    res[kCustomTracker][0].bright = 1.1;
    res[kStockTracker][1] = r;
    res[kStockTracker][1].acc = 2.1;
    res[kStockTracker][1].forced = 2;
    for (int g = 0; g < kGrid; g++) res[kStockTracker][1].grid[g] = grid[g] * 0.9;
    res[kStockTracker][1].grid[7] = -1;
    res[kStockTracker][1].dark = 2.2;
    res[kStockTracker][1].bright = 2.8;
    last = res[kCustomTracker][0];
    eye = 1;
    res_one[1] = res;
    screen = Screen::COMPARE;
    dump("results_one_eye");
    screen = Screen::TEST_DONE;
    last_tracker = kCustomTracker;
    last_eye = eye;
    dump("test_done_one_eye");
    eye = last_eye = kBothEyes;
    last.drop_r = 2;
    last_tracker = kCustomTracker;
    last_reason = NotCounted::NONE;
    screen = Screen::TEST_DONE;
    dump("test_done");
    last.forced = 2;
    dump("test_done_forced");
    last_reason = NotCounted::CUSTOM_UNCAL;
    const std::time_t created = ccal[0].created;
    const LiveTracker was = live;
    live.running = Running::CUSTOM;
    live.status_ok = true;
    live.st.state = SHIM_ACTIVE;
    ccal[0].created = 0;
    dump("test_done_custom_uncalibrated");
    ccal[0].created = created;
    live = was;
    last_reason = NotCounted::NONE;
    last.forced = 0;
    screen = Screen::COMPARE;
    dump("compare");
    clear_armed = 1;
    dump("compare_clear");
    clear_armed = 0;
    res[kCustomTracker][1] = res[kCustomTracker][0];
    res[kCustomTracker][1].acc = 1.1;
    for (int g = 0; g < kGrid; g++) res[kCustomTracker][1].grid[g] = grid[g] * 0.42;
    res[kCustomTracker][1].dark = 1.2;
    res[kCustomTracker][1].bright = 1.4;
    for (auto &row : res)
        for (auto &x : row) {
            x.app_ver = "v2.0";
            x.et_ver = "2.19.5";
        }
    saved_image = "Saved to Pictures/frame-eyecal-20261202-152000.png";
    saved_ok = true;
    dump("compare_full");
    saved_image.clear();
    dump("share", true);
    res[kCustomTracker][1].app_ver = "v2.1";
    res[kCustomTracker][1].et_ver = "2.20.0";
    dump("share_mixed", true);
    res[kCustomTracker][1] = TestResult();
}

template <class D> void Ui::preview_messages(D &dump) {
    on_scene_line("nofocus");
    dump("message");
    screen = Screen::CCALIBRATING;
    on_scene_line("cnofocus");
    dump("message_cal");
    on_scene_line(std::string("error ") + kNoEyes);
    dump("message_fatal");
    cal_lost_message("the one from 2026-11-20 14:05 with lens inserts");
    dump("message_cal_lost");
}

template <class D> void Ui::preview_update_and_play(D &dump) {
    screen = Screen::UPDATE;
    upd = Upd::CHECKING;
    dump("update_checking");
    upd = Upd::LATEST;
    dump("update_latest");
    upd = Upd::AVAILABLE;
    upd_tag = "v1.1";
    dump("update_available");
    upd = Upd::CHECK_FAILED;
    upd_err = "No connection to GitHub. Check the Wi-Fi.";
    dump("update_check_failed");
    upd = Upd::INSTALLING;
    dump("update_installing");
    upd = Upd::INSTALL_FAILED;
    upd_err = "The download was damaged. Nothing was changed. Try again.";
    dump("update_failed");
    screen = Screen::PLAY_MENU;
    rec_ok = true;
    dump("play_cursor");
    play_opts.tiles = 2;
    dump("play_cursor_tiles");
    play_opts.tiles = 0;
    play_opts.mode = PlayMode::DEPTH;
    play_paused = true;
    dump("play_depth_paused");
    const Running run_was = live.running;
    live.running = Running::CUSTOM;
    eye = 1;
    dump("play_one_eye");
    eye = kBothEyes;
    live.running = run_was;
    play_opts.mode = PlayMode::CURSOR;
    play_paused = false;
    rec_ok = false;
    dump("play_cursor_norec");
}

int Ui::preview(const std::string &pdir) {
    auto dump = [&](const char *name, bool share = false) {
        Canvas c = draw(share);
        write_png(c, std::string(pdir) + "/" + name + ".png");
    };
    log_seen = true;
    accepts_since_start = 3;
    display_hz = 72;
    cam_fps = 90;
    version = "v1.0";
    screen = Screen::MENU;
    dump("menu");
    recentre_preview(pdir);
    screen = Screen::SETTINGS;
    dump("settings");
    screen = Screen::CAL_INTRO;
    dump("cal_intro");
    screen = Screen::TEST_INTRO;
    dump("test_intro");
    cal_kept = {kCalOrder[0], kCalOrder[1]};
    step = 2;
    msg = "Eyes moved. Keep looking at the square";
    msg_col = flash_col = kBad;
    flash_on = true;
    screen = Screen::CAL;
    dump("cal");
    flash_on = false;
    cal_start = now_s() - 48;
    screen = Screen::CAL_DONE;
    dump("cal_done");
    preview_results(dump);
    preview_messages(dump);
    for (auto &row : res)
        for (auto &x : row) x = TestResult();
    screen = Screen::COMPARE;
    dump("compare_empty");
    accepts_since_start = 0;
    screen = Screen::MENU;
    dump("menu_start");
    accepts_since_start = kTrackerKeeps;
    screen = Screen::TEST_INTRO;
    dump("test_intro_cal");
    screen = Screen::HELP;
    dump("help");
    screen = Screen::TERMS;
    dump("terms");
    preview_update_and_play(dump);
    preview_tracker(dump);
    screen = Screen::MENU;
    return 0;
}
