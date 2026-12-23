#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#include "../shim/shim_proto.h"
#include "canvas.h"
#include "common.h"
#include "custom_fit.h"
#include "playground.h"
#include "targets.h"
#include "test_result.h"
#include "tracker_log.h"
#include "tracker_switch.h"
#include "ui.h"
#include "update.h"

namespace {
const int kMargin = 120;
const int kFooterY = kTex - 144;
constexpr Col kDivider{70, 72, 78};

// Ordered best-first by upper degree limit; band: 0=good, 1=fair, 2=poor.
struct Rating {
    double limit;
    const char *name, *hint;
    int band;
};
const Rating kRatings[] = {
    {1.5, "Excellent", "Less than a thumb's width at arm's length", 0},
    {2.5, "Good", "About a thumb's width at arm's length", 0},
    {4, "Fair", "About two thumbs wide at arm's length", 1},
    {INFINITY, "Poor", "Calibrating or seating the headset better can help", 2},
};
const Col kBandText[3] = {kGood, kWarn, kBad}, kBandBg[3] = {{60, 110, 70}, {125, 105, 55}, {125, 65, 60}};
const Rating &rating_of(double acc) {
    for (const Rating &r : kRatings)
        if (acc < r.limit) return r;
    return kRatings[std::size(kRatings) - 1]; // NaN
}
const char *rating(double acc) { return rating_of(acc).name; }
int band(double acc) { return rating_of(acc).band; }
Col rating_col(double acc) { return kBandText[band(acc)]; }
std::string eyes_lost(int l, int r) {
    if (!l && !r) return "never";
    if (!l || !r) return fmt("%s %d×", l ? "left" : "right", l ? l : r);
    return fmt("L %d×, R %d×", l, r);
}
// The test's detail rows: label and its explanation on the terms screen.
struct Detail {
    const char *label, *help;
};
struct DetailCell {
    std::string text;
    Col col;
};
const Detail kDetails[5] = {
    {"Wobble", "How much your gaze jitters while looking still."},
    {"Shift", "Consistent offset in one direction across the view."},
    {"Delay", "How long (ms) your gaze lags behind a moving dot."},
    {"Skipped", "Dots where your gaze didn't settle in time."},
    {"Eye lost", "Times the tracker briefly lost sight of an eye."},
};
// total_loss: "Eye lost" as one count (compare columns) instead of per eye.
std::array<DetailCell, 5> detail_rows(const TestResult &r, bool total_loss) {
    const int lost = r.drop_l + r.drop_r;
    return {{
        {std::isnan(r.prec) ? std::string("-") : fmt("%.1f°", r.prec), kText},
        {fmt("%.1f°", hypot(r.bh, r.bv)), kText},
        {r.delay < 0 ? std::string("-") : fmt("%.0f ms", r.delay), kText},
        {r.forced ? fmt("%d dot%s", r.forced, r.forced == 1 ? "" : "s") : "none", r.forced ? kWarn : kText},
        {total_loss && lost ? fmt("%d×", lost) : eyes_lost(r.drop_l, r.drop_r), lost ? kWarn : kText},
    }};
}
bool same_acc(double d) { return fabs(d) < 0.05; }
std::string change(double d) { // d > 0: better
    if (same_acc(d)) return "Same";
    return acc_str(fabs(d)) + "° " + (d > 0 ? "better" : "worse");
}
Col change_col(double d) {
    if (same_acc(d)) return kDim;
    return d > 0 ? kGood : kWarn;
}
std::string join(const std::vector<std::string> &v) {
    std::string s;
    for (size_t j = 0; j < v.size(); j++) {
        if (j > 0) s += j + 1 == v.size() ? " and " : ", ";
        s += v[j];
    }
    return s;
}
const char *friendly_shim_why(const char *why) {
    const std::string s = why ? why : "";
    if (s.find("no geoconf") != std::string::npos || s.find("not readable") != std::string::npos)
        return "Calibration file is missing. Calibrate again.";
    if (s.find("geoconf refused") != std::string::npos)
        return "Saved calibration could not be loaded. Calibrate again.";
    if (s.find("hook") != std::string::npos || s.find("eye-server.mmap") != std::string::npos)
        return "Not compatible with this SteamVR tracker. Switch to Standard or update.";
    return "Calibration could not be loaded. Calibrate again.";
}

void cell(Canvas &c, double v, int x0, int y0, int w, int hgt, int s) {
    c.fill_round(x0, y0, x0 + w, y0 + hgt, 6, v < 0 ? kButton : kBandBg[band(v)]);
    c.text(v < 0 ? "-" : fmt("%.1f°", v), x0 + w / 2, y0 + hgt / 2 - 7 * s / 2 - 1, s, kText);
}

void grid(Canvas &c, const double *g, int x0, int y0, int w, int hgt, int s) {
    for (int k = 0; k < kGrid; k++) cell(c, g[k], x0 + (k % 3) * (w + 6), y0 + (k / 3) * (hgt + 5), w, hgt, s);
}

// A setting row's label and optional sub-label, centred on a 76 px control row (compact: 68 px).
void row_label(Canvas &c, int y, int x0, const char *label, const char *sub, bool compact = false) {
    if (sub && sub[0]) {
        c.text(label, x0, y + (compact ? 10 : 12), 3, kText, false);
        c.text(sub, x0, y + (compact ? 42 : 48), 2, kDim, false);
    } else {
        c.text(label, x0, y + (compact ? 23 : 27), 3, kText, false);
    }
}
struct InfoText {
    const char *key, *title, *text;
};
const InfoText kInfo[] = {
    {"lens", "Lens inserts",
     "Prescription lens inserts can shift eye tracking. Set this to match your headset so results and custom "
     "calibrations are kept separate for with and without inserts."},
    {"stock", "Standard eye tracker",
     "Built into SteamVR. It calibrates in the background from menus, head movement, and laser clicks, and resets when "
     "SteamVR restarts. Calibrate in this app guides you through 7 laser clicks."},
    {"custom", "Custom eye tracker",
     "Valve's ML model still finds your pupils. Frame-EyeCal's own eye model and calibration work out where you "
     "look. Saved across restarts. Uses about 7% of one CPU core more. Tested on one wearer only, so it may work "
     "worse for you. Run Test accuracy to compare, and switch back any time."},
    {"f90", "Always 90 fps",
     "Keeps the eye cameras at 90 fps whenever you wear the headset. By default, SteamVR lowers them to 60 fps while "
     "streaming (72 fps at 144 Hz) and 15 fps when idle. Foveated streaming updates faster with it on, using a bit "
     "more battery."},
    {"eye", "One-eye tracking",
     "SteamVR is set to track only your dominant eye. Calibrations and results are kept separate for each eye and for "
     "both eyes. One eye can't tell how far away you look, so it is a bit less exact up close. "
     "To change it, open SteamVR's settings, show advanced settings and go to Accessibility."},
    {"rc", "Auto recenter",
     "If you put the headset on in a noticeably different position, a prompt asks you to look at a single dot for a "
     "few seconds to realign your gaze. It waits until you leave any game, remembers that fit for next time, and never "
     "asks if turned off."},
};
const InfoText *find_info(const std::string &key) {
    for (const auto &i : kInfo)
        if (key == i.key) return &i;
    return nullptr;
}
} // namespace

bool Ui::has_info(const std::string &key) { return find_info(key) != nullptr; }

void Ui::btn(int y, const std::string &id, const std::string &label, int x0, int x1, Kind k, int h) {
    buttons.push_back({x0, y, x1, y + h, id, label, k});
}

void Ui::two(const char *id1, const char *l1, Kind k1, const char *id2, const char *l2, Kind k2, int y) {
    btn(y, id1, l1, kMargin, kTex / 2 - 20, k1);
    btn(y, id2, l2, kTex / 2 + 20, kTex - kMargin, k2);
}

void Ui::three(const char *id1, const char *l1, Kind k1, const char *id2, const char *l2, Kind k2, const char *id3,
               const char *l3) {
    btn(kFooterY, id1, l1, 80, 352, k1);
    btn(kFooterY, id2, l2, 376, 648, k2);
    btn(kFooterY, id3, l3, 672, 944);
}

void Ui::terms_btn() { btn(20, "terms", "?", 936, 984, Kind::QUIET, 48); }

void Ui::one(const char *id, const char *label, Kind k) { btn(kFooterY, id, label, kTex / 2 - 180, kTex / 2 + 180, k); }

void Ui::toggle_row(Canvas &c, int y, int x0, int x1, const char *label, const char *sub, const char *key, bool on,
                    const char *off_name, const char *on_name) {
    row_label(c, y, x0, label, sub);
    help_btn(x1 - 352, y + 14, key);
    btn(y, fmt("%s_0", key), off_name, x1 - 284, x1 - 145, on ? Kind::QUIET : Kind::SELECTED);
    btn(y, fmt("%s_1", key), on_name, x1 - 139, x1, on ? Kind::SELECTED : Kind::QUIET);
}

void Ui::lens(Canvas &c, int y, int x0, int x1) {
    toggle_row(c, y, x0, x1, "Lens inserts", "Yes if you use prescription inserts", "lens", inserts, "No", "Yes");
}

void Ui::saved_as(Canvas &c, int y, int x) const {
    const NotCounted r = count_reason();
    if (r != NotCounted::NONE) c.para(not_counted_text(r, false), y, 3, kWarn, x);
    else if (inserts) c.text("Counts as a test with lens inserts", x, y, 3, kDim, false);
}

Canvas Ui::draw(bool share) {
    Canvas c;
    const Col bg = kPanel;
    c.fill(0, 0, kTex, kTex, bg, 240);
    if (flash_on) {
        const int w = 10;
        c.fill(0, 0, kTex, w, flash_col);
        c.fill(0, kTex - w, kTex, kTex, flash_col);
        c.fill(0, 0, w, kTex, flash_col);
        c.fill(kTex - w, 0, kTex, kTex, flash_col);
    }
    buttons.clear();
    switch (screen) {
    case Screen::MENU: draw_menu(c); break;
    case Screen::CAL_INTRO:
    case Screen::TEST_INTRO: draw_intro(c); break;
    case Screen::CAL: draw_cal(c); break;
    case Screen::CAL_DONE: draw_cal_done(c); break;
    case Screen::TEST_DONE: draw_test_done(c); break;
    case Screen::COMPARE: draw_compare(c, share); break;
    case Screen::HELP: draw_help(c); break;
    case Screen::TERMS: draw_terms(c); break;
    case Screen::MESSAGE: draw_message(c); break;
    case Screen::UPDATE: draw_update(c); break;
    case Screen::PLAY_MENU: draw_play_menu(c); break;
    case Screen::TRACKER: draw_tracker(c); break;
    case Screen::INFO: draw_info(c); break;
    case Screen::CCAL_INTRO: draw_ccal_intro(c); break;
    case Screen::CCAL_DONE: draw_ccal_done(c); break;
    case Screen::SETTINGS: draw_settings(c); break;
    case Screen::PLAYING:
    case Screen::CCALIBRATING:
    case Screen::TESTING: break;
    }
    for (size_t i = 0; i < buttons.size(); i++) c.button(buttons[i], static_cast<int>(i) == hover);
    return c;
}

Ui::MenuStatus Ui::menu_status() const {
    switch (tracker_now_state()) {
    case TrackerState::OTHER:
        return {"Another app's eye tracker is running", "Frame-EyeCal leaves it alone", "", kWarn};
    case TrackerState::PAUSED:
        return {"Custom tracker paused",
                custom_why == kElsewhereWhy ? std::string("SteamVR in another folder (Standard is running)")
                                            : fmt("Needs SteamVR %s (Standard is running)", kCustomSteamVR),
                "tracker", kWarn};
    case TrackerState::FAILED: return {"Could not switch eye tracker", sw_err, "tracker", kWarn};
    case TrackerState::SWITCHING:
    case TrackerState::STARTING: return {"Switching eye tracker...", "One moment", "", kDim};
    case TrackerState::STANDARD:
    case TrackerState::CUSTOM: break;
    }
    auto last_test = [&](const TestResult &r) {
        return fmt("Last test: off by %s° (%s)", acc_str(r.acc).c_str(), rating(r.acc));
    };
    if (custom_running()) {
        const auto &r = results()[kCustomTracker][inserts];
        if (ccal_now().created == 0)
            return {"Calibrate custom tracker", "About 35 seconds, just look at dots", "cal", kWarn};
        if (live.status_ok && !live.st.cal_on && live.st.why[0])
            return {"Custom calibration not active", friendly_shim_why(live.st.why), "cal", kWarn};
        if (r.when < static_cast<double>(ccal_now().created))
            return {"Calibrated", "Now test how well it works", "test", kGood};
        return {"Calibrated", last_test(r), "", kGood};
    }
    if (!log_seen) return {"Status unknown", "Can't read the eye tracker log", "", kDim};
    if (accepts_since_start < kTrackerKeeps) return {"Partly calibrated", "Calibrate to finish", "cal", kWarn};
    if (cal_stale)
        return inserts ? MenuStatus{"Calibrated without inserts", "Calibrate again with inserts", "cal", kWarn}
                       : MenuStatus{"Calibrated with inserts", "Calibrate again without inserts", "cal", kWarn};
    const auto &r = results()[kStockTracker][inserts];
    if (r.when == 0) return {"Calibrated", "Now test how well it works", "test", kGood};
    return {"Calibrated", last_test(r), "compare", kGood};
}

void Ui::draw_menu(Canvas &c) {
    c.text("Frame-EyeCal", kTex / 2, 36, 5, kText);
    const MenuStatus m = menu_status();
    c.fill_round(112, 112, 912, 248, 14, {52, 53, 58});
    c.fill_round(128, 130, 136, 230, 4, m.col);
    c.text(m.status, 158, 136, 4, m.col, false);
    c.para(m.next, 194, 3, kDim, kTex - 890, 158);
    auto k = [&](const char *id, Kind other = Kind::NORMAL) { return m.primary == id ? Kind::PRIMARY : other; };
    btn(278, "test", "Test accuracy", 162, 862, k("test"));
    btn(370, "cal", "Calibrate", 162, 862, k("cal"));
    btn(462, "compare", "Results", 162, 862, k("compare"));
    btn(554, "play", "Try it out", 162, 862, k("play"));
    btn(664, "settings", "Settings", 162, 382, k("settings", Kind::QUIET));
    btn(664, "help", "Help", 402, 622, Kind::QUIET);
    btn(664, "exit", "Exit", 642, 862, Kind::QUIET);
    if (cam_fps >= 0 && cam_fps < 30)
        c.text(fmt("Eye cameras are slow right now (%.0f fps)", cam_fps), kTex / 2, 780, 3, kWarn);
    if (eye != kBothEyes) c.text(std::string("Eye tracking: ") + one_eye_text(eye), kTex / 2, 830, 3, kDim);
    btn(880, "tracker", std::string("Tracker: ") + tracker_label() + "  ›", 162, 502, k("tracker", Kind::QUIET), 68);
    btn(880, "settings", inserts ? "Lens inserts: Yes  ›" : "Lens inserts: No  ›", 522, 862, Kind::QUIET, 68);
}

void Ui::draw_intro(Canvas &c) {
    const bool cal = screen == Screen::CAL_INTRO;
    c.text(cal ? "Calibrate" : "Accuracy test", kTex / 2, 60, 6, kText);
    int y = 210;
    if (cal) {
        y = c.para("1.  Point the laser at the yellow square", y, 4, kText, kMargin);
        y = c.para("2.  Look at the black dot in its center", y + 18, 4, kText, kMargin);
        y = c.para("3.  Tap the trigger and hold still", y + 18, 4, kText, kMargin);
        c.para(fmt("%d squares, about a minute. Resets when SteamVR restarts.", kCalPositions), y + 36, 3, kDim,
               kMargin);
        two("cal_start", "Start", Kind::PRIMARY, "menu", "Back", Kind::NORMAL);
        return;
    }
    y = c.para("Look at each dot until it moves on.", y, 4, kText, kMargin);
    y = c.para("Follow it when it moves in a circle. About 45 seconds, no clicking.", y + 26, 3, kDim, kMargin);
    saved_as(c, y + 48, kMargin);
    if (fixed_by_calibrating(count_reason()))
        three("cal", "Calibrate", Kind::PRIMARY, "test_start", "Test anyway", Kind::NORMAL, "menu", "Back");
    else two("test_start", "Start", Kind::PRIMARY, "menu", "Back", Kind::NORMAL);
}

void Ui::draw_cal(Canvas &c) {
    for (int i = 0; i < kCalPositions; i++) {
        const int x = kTex / 2 + (2 * i - (kCalPositions - 1)) * 22 - 15;
        const bool done = kept(kCalOrder[i]), cur = i == step;
        Col col = {80, 80, 84};
        if (done) col = kGood;
        else if (cur) col = kYellow;
        c.fill_round(x, cur ? 26 : 30, x + 30, cur ? 50 : 46, 6, col);
    }
    c.text(msg, kTex / 2, 78, 3, msg_col);
    if (cam_fps > 0 && cam_fps < 30)
        c.text(fmt("Eye cameras too slow (%.0f fps). Clicks may fail", cam_fps), kTex / 2, 122, 3, kWarn);
    auto [tpx, tpy] = cal_target_px();
    const int tx = static_cast<int>(lround(tpx)), ty = static_cast<int>(lround(tpy));
    c.fill_round(tx - 13, ty - 13, tx + 13, ty + 13, 3, kYellow);
    c.fill_round(tx - 3, ty - 3, tx + 3, ty + 3, 2, {0, 0, 0});
    // Centred clear of bottom calibration targets.
    btn(kTex - 96, "menu", "Cancel", kTex / 2 - 100, kTex / 2 + 100, Kind::QUIET);
}

void Ui::draw_cal_done(Canvas &c) {
    c.text("Calibrated", kTex / 2, 60, 6, kGood);
    c.text(fmt("Done in %.0f seconds.", now_s() - cal_start), kTex / 2, 220, 4, kText);
    c.text("Lasts until SteamVR restarts.", kTex / 2, 300, 3, kDim);
    c.text("Now test how well it works.", kTex / 2, 345, 3, kDim);
    two("test_start", "Test now", Kind::PRIMARY, "menu", "Menu", Kind::NORMAL);
}

void Ui::draw_test_done(Canvas &c) {
    std::string tested = "Another eye tracker";
    if (last_reason != NotCounted::OTHER) {
        tested = last_tracker == kCustomTracker ? "Custom tracker" : "Standard tracker";
        tested += inserts ? "  •  With lens inserts" : "  •  No lens inserts";
        if (last_eye != kBothEyes) tested += std::string("  •  ") + one_eye_text(last_eye);
    }
    c.text(tested, kTex / 2, 34, 3, kDim);
    terms_btn();
    c.text("Off by " + acc_str(last.acc) + "°", kTex / 2, 86, 7, rating_col(last.acc));
    c.text(rating(last.acc), kTex / 2, 174, 5, rating_col(last.acc));
    c.text(rating_of(last.acc).hint, kTex / 2, 238, 3, kDim);
    c.fill(80, 294, kTex - 80, 296, kDivider);
    c.text("Directions", 80, 326, 3, kDim, false);
    grid(c, last.grid, 80, 366, 116, 62, 3);
    c.text("Dark", 80, 602, 3, kDim, false);
    cell(c, last.dark, 196, 590, 244, 46, 3);
    c.text("Bright", 80, 658, 3, kDim, false);
    cell(c, last.bright, 196, 646, 244, 46, 3);
    c.text("Details", 500, 326, 3, kDim, false);
    const auto rows = detail_rows(last, false);
    for (int r = 0; r < 5; r++) {
        const int ry = 366 + r * 66;
        if (r % 2 == 0) c.fill_round(500, ry, 944, ry + 62, 8, {47, 48, 52});
        c.text(kDetails[r].label, 520, ry + 20, 3, kDim, false);
        c.text(rows[r].text, 924 - Canvas::width(rows[r].text, 3), ry + 20, 3, rows[r].col, false);
    }
    const bool next_cal = fixed_by_calibrating(last_reason);
    if (last_reason != NotCounted::NONE) c.text(not_counted_text(last_reason, true), kTex / 2, 774, 3, kWarn);
    else c.text("Lower is better", kTex / 2, 774, 3, kDim);
    const char *mid_id = next_cal ? "cal" : "compare";
    const char *mid_lbl = next_cal ? "Calibrate" : "Results";
    three("test_start", "Test again", Kind::NORMAL, mid_id, mid_lbl, Kind::PRIMARY, "menu", "Menu");
}

namespace {
const int kColX0 = 206, kColW = 190, kGroupGap = 24;
const int kRowY[5] = {456, 494, 532, 570, 608};
const int kGridY0 = 242, kGridW = 56, kGridH = 40;
const int kDarkY = 380, kBrightY = 412, kLightH = 26;
int col_x(int j) { return kColX0 + j * kColW + (j / 2) * kGroupGap + kColW / 2; }
void label(Canvas &c, const char *t, int y) { c.text(t, 32, y, 3, kDim, false); }

void compare_column(Canvas &c, int x, const char *head, const TestResult &r, bool share, const char *const how[2]) {
    c.text(head, x, 148, 3, kDim);
    if (r.when == 0) {
        c.fill_round(x - 90, kGridY0, x + 90, kBrightY + kLightH, 10, {50, 51, 56});
        c.text("No test yet", x, share ? 328 : 302, 3, kDim);
        if (!share) {
            c.text(how[0], x, 348, 2, kDim);
            c.text(how[1], x, 376, 2, kDim);
        }
        return;
    }
    c.text(acc_str(r.acc) + "°", x, 188, 5, rating_col(r.acc));
    grid(c, r.grid, x - 90, kGridY0, kGridW, kGridH, 2);
    cell(c, r.dark, x - 90, kDarkY, 180, kLightH, 2);
    cell(c, r.bright, x - 90, kBrightY, 180, kLightH, 2);
    const auto rows = detail_rows(r, true);
    for (int i = 0; i < 5; i++) c.text(rows[i].text, x, kRowY[i], 3, rows[i].col);
}
} // namespace

std::string Ui::compare_title(bool share) const {
    std::string t = share ? "Steam Frame eye tracking" : "Results";
    if (eye == kBothEyes) return t;
    return t + ", " + eye_name(eye) + " eye";
}

void Ui::draw_compare(Canvas &c, bool share) {
    c.text(compare_title(share), kTex / 2, 24, 5, kText);
    if (!share) terms_btn();
    // j = inserts * 2 + tracker
    auto at = [&](int j) -> const TestResult & { return results()[j % 2][j / 2]; };
    bool any = false;
    for (int j = 0; j < 4; j++) any |= at(j).when > 0;
    if (!any && !share) {
        c.fill_round(kMargin, 270, kTex - kMargin, 520, 16, {50, 51, 56});
        c.text("No saved results yet", kTex / 2, 330, 4, kText);
        c.para("Calibrate and run an accuracy test to compare Standard and Custom trackers, with or without lens "
               "inserts.",
               402, 3, kDim, 170);
        two("test", "Test accuracy", Kind::PRIMARY, "menu", "Menu", Kind::NORMAL);
        return;
    }
    for (int i = 0; i < 2; i++) {
        const int g0 = kColX0 + i * (2 * kColW + kGroupGap);
        c.text(i ? "With inserts" : "Without inserts", g0 + kColW, 88, 4, kText);
        c.fill(g0 + 8, 134, g0 + 2 * kColW - 8, 136, kDivider);
    }
    for (int r = 0; r < 5; r += 2) c.fill_round(22, kRowY[r] - 7, kTex - 22, kRowY[r] + 30, 6, {47, 48, 52});
    label(c, "Off by", 204);
    label(c, "Directions", 296);
    label(c, "Dark", kDarkY + 3);
    label(c, "Bright", kBrightY + 3);
    for (int r = 0; r < 5; r++) label(c, kDetails[r].label, kRowY[r]);
    const bool has_ins = inserts || at(2).when > 0 || at(3).when > 0;
    const char *const how[4][2] = {{"Calibrate,", "then test"},
                                   {"Use custom,", "then test"},
                                   {has_ins ? "Calibrate," : "Only if you", has_ins ? "then test" : "have inserts"},
                                   {has_ins ? "Use custom," : "Only if you", has_ins ? "then test" : "have inserts"}};
    for (int j = 0; j < 4; j++) compare_column(c, col_x(j), j % 2 ? "Custom" : "Standard", at(j), share, how[j]);
    c.fill(32, 650, kTex - 32, 652, kDivider);
    auto delta = [&](int j, int y, const TestResult &base) {
        if (at(j).when == 0 || base.when == 0) return;
        const double d = shown_change(base.acc, at(j).acc);
        c.text(change(d), col_x(j), y, 3, change_col(d));
    };
    label(c, "vs Standard", 666);
    label(c, "vs No inserts", 708);
    delta(1, 666, at(0));
    delta(3, 666, at(2));
    delta(2, 708, at(0));
    delta(3, 708, at(1));
    c.text("Lower is better", kTex / 2, 768, 3, kDim);
    if (share) compare_versions(c);
    else compare_buttons(c, any);
}

void Ui::compare_versions(Canvas &c) const {
    auto list = [&](std::string TestResult::*m) {
        std::vector<std::string> v;
        for (const auto &row : results())
            for (const TestResult &x : row) {
                if (x.when == 0) continue;
                std::string s = (x.*m).empty() ? "unknown" : x.*m;
                if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
            }
        return v;
    };
    auto app = list(&TestResult::app_ver), et = list(&TestResult::et_ver);
    const bool mixed = app.size() > 1 || et.size() > 1;
    // et_ver matches the SteamVR version it ships with.
    const std::string line =
        (mixed ? "Mixed versions: Frame-EyeCal " : "Frame-EyeCal ") + join(app) + ", SteamVR " + join(et);
    const int sz = Canvas::width(line, 3) > kTex - 80 ? 2 : 3;
    c.text(line, kTex / 2, kTex - 124, sz, mixed ? kWarn : kDim);
    char d[32];
    const time_t now = time(nullptr);
    tm l{};
    localtime_r(&now, &l);
    strftime(d, sizeof d, "%Y-%m-%d", &l);
    c.text(d, kTex / 2, kTex - 80, 3, kDim);
}

void Ui::compare_buttons(Canvas &c, bool any) {
    const bool armed = clear_armed > 0;
    if (any) {
        btn(kFooterY, "clear", armed ? "Tap to confirm" : "Clear results", 72, 352, armed ? Kind::DANGER : Kind::QUIET);
        btn(kFooterY, "share", "Save image", 372, 652);
    }
    btn(kFooterY, "menu", "Menu", any ? 672 : 332, any ? 952 : 692);
    if (!saved_image.empty()) c.text(saved_image, kTex / 2, kTex - 46, 3, saved_ok ? kGood : kBad);
}

void Ui::draw_help(Canvas &c) {
    c.text("Help", kTex / 2, 60, 6, kText);
    int y = c.para("Your headset tracks your eyes to see where you look. This app measures how accurate it is and "
                   "offers a custom eye tracker.",
                   196, 4, kText, kMargin);
    c.text("Quick start", kMargin, y + 36, 4, kText, false);
    y += 104;
    for (const char *p : {"1.  Calibrate your current eye tracker", "2.  Run Test accuracy",
                          "3.  Try the Custom eye tracker (from Menu or Settings) and compare in Results"})
        y = c.para(p, y, 3, kText, kMargin) + 12;
    c.para("Accuracy depends on headset fit and can change when you reseat it.", y + 20, 3, kDim, kMargin);
    two("terms", "The numbers", Kind::NORMAL, "menu", "Back", Kind::NORMAL);
}

void Ui::draw_terms(Canvas &c) {
    c.text("The numbers", kTex / 2, 54, 6, kText);
    int y = 154;
    auto term = [&](const char *t, const char *what) {
        c.text(t, 56, y, 3, kDim, false);
        y = c.para(what, y, 3, kText, 48, 270) + 18;
    };
    term("Off by", "Average error from where you look. Lower is better.");
    term("2°", "About a thumb's width at arm's length.");
    term("Directions", "Error in each part of your view (3×3 grid).");
    term("Dark / Bright", "Error on dark and bright backgrounds (pupil size).");
    for (const Detail &d : kDetails) term(d.label, d.help);
    one("terms_back", "Back", Kind::NORMAL);
}

void Ui::draw_message(Canvas &c) {
    c.text(msg_title, kTex / 2, 60, 6, kWarn);
    c.para(msg_text, 200, 4, kText, kMargin);
    if (msg_fatal) one("exit", "Exit", Kind::PRIMARY);
    else two(msg_retry_id.c_str(), msg_retry_label.c_str(), Kind::PRIMARY, "menu", "Menu", Kind::NORMAL);
}

void Ui::draw_update(Canvas &c) {
    c.text("Update", kTex / 2, 60, 6, kText);
    int y = 200;
    switch (upd) {
    case Upd::CHECKING:
        c.para("Looking for a new version...", y, 4, kText, kMargin);
        one("settings", "Back", Kind::NORMAL);
        break;
    case Upd::LATEST:
        y = c.para("You're up to date", y, 4, kGood, kMargin);
        c.para(version + " is the newest version.", y + 20, 3, kDim, kMargin);
        one("settings", "Back", Kind::NORMAL);
        break;
    case Upd::AVAILABLE: {
        const std::string have = is_release_version(version) ? version : "a development build";
        y = c.para("New version: " + upd_tag, y, 4, kGood, kMargin);
        c.para("You have " + have +
                   ". The app closes, updates and opens again by itself. Your results and calibrations are kept.",
               y + 20, 3, kDim, kMargin);
        two("upd_yes", "Update", Kind::PRIMARY, "settings", "Not now", Kind::NORMAL);
        break;
    }
    case Upd::CHECK_FAILED:
        y = c.para("Couldn't check for updates", y, 4, kWarn, kMargin);
        c.para(upd_err, y + 20, 3, kText, kMargin);
        two("update", "Try again", Kind::PRIMARY, "settings", "Back", Kind::NORMAL);
        break;
    case Upd::INSTALLING:
        y = c.para("Updating to " + upd_tag + "...", y, 4, kText, kMargin);
        c.para("The app closes and opens again when it is done.", y + 20, 3, kDim, kMargin);
        break;
    case Upd::INSTALL_FAILED:
        y = c.para("Update failed", y, 4, kBad, kMargin);
        y = c.para(upd_err, y + 20, 3, kText, kMargin);
        c.para("Details: ~/.local/share/frame-eyecal/update.log", y + 20, 3, kDim, kMargin);
        two("update", "Try again", Kind::PRIMARY, "settings", "Back", Kind::NORMAL);
        break;
    }
}

void Ui::switch_row(Canvas &c, int y, const char *label, const char *sub, const char *key, int value,
                    std::initializer_list<const char *> names) {
    row_label(c, y, 60, label, sub, true);
    const int n = static_cast<int>(names.size()), ctrl_x0 = 514, ctrl_w = 450, gap = 6;
    const int seg_w = (ctrl_w - (n - 1) * gap) / n;
    int i = 0;
    for (const char *name : names) {
        const int x0 = ctrl_x0 + i * (seg_w + gap);
        const int x1 = (i == n - 1) ? (ctrl_x0 + ctrl_w) : (x0 + seg_w);
        btn(y, fmt("%s_%d", key, i), name, x0, x1, i == value ? Kind::SELECTED : Kind::QUIET, 68);
        i++;
    }
}

void Ui::draw_play_menu(Canvas &c) {
    c.text("Try it out", kTex / 2, 46, 6, kText);
    const bool depth = play_opts.mode == PlayMode::DEPTH && near_far_ok();
    btn(128, "mode_0", "Follow my eyes", 60, 502, depth ? Kind::QUIET : Kind::SELECTED);
    Kind near_far = depth ? Kind::SELECTED : Kind::QUIET;
    if (!near_far_ok()) near_far = Kind::DISABLED;
    btn(128, "mode_1", "Near and far", 522, 964, near_far);
    const char *what = depth ? "Look at a near frame, then a far square. The one you look at lights up."
                             : "A square follows where the headset thinks you look.";
    int y = c.para(what, 224, 3, kText, 60);
    y = c.para("Tilt your head down any time to come back here.", y + 6, 3, kDim, 60);
    if (!rec_ok) y = c.para("Near and far is not supported on this SteamVR version.", y + 6, 3, kWarn, 60);
    else if (!near_far_ok()) y = c.para("Near and far needs both eyes.", y + 6, 3, kDim, 60);
    c.fill(60, y + 18, kTex - 60, y + 20, kDivider);
    y += 40;
    auto row = [&](const char *label, const char *sub, const char *key, int value,
                   std::initializer_list<const char *> names) {
        switch_row(c, y, label, sub, key, value, names);
        y += 80;
    };
    if (!depth) {
        row("Trail", "", "trail", play_opts.trail, {"Off", "On"});
        row("Dot to look at", "", "dot", play_opts.dot, {"Off", "On"});
        row("Tiles to look at", "", "tiles", play_opts.tiles, {"Off", "Small", "Big"});
        if (rec_ok) row("Each eye", "Left blue, right red", "eyes", play_opts.eyes, {"Off", "On"});
    }
    row("Background", "", "bg", play_opts.bg, {"Dark", "Gray", "Bright"});
    two("play_start", play_paused ? "Continue" : "Start", Kind::PRIMARY, "menu", "Back", Kind::NORMAL);
}

void Ui::draw_settings(Canvas &c) {
    c.text("Settings", kTex / 2, 50, 6, kText);
    const int x0 = 90, x1 = kTex - 90;
    tracker_row(c, 148, x0, x1);
    lens(c, 246, x0, x1);
    int y = 344;
    if (eye != kBothEyes) { // SteamVR's setting, only shown here
        row_label(c, y, x0, "One-eye tracking", "Turned on in SteamVR's settings");
        help_btn(x1 - 352, y + 14, "eye");
        c.text(one_eye_text(eye), x1 - 142, y + 27, 3, kText);
        y += 98;
    }
    if (choice.tracker == Tracker::CUSTOM && custom_available()) {
        toggle_row(c, y, x0, x1, "Auto recenter", "Prompts to look at a dot if fit changes", "rc", choice.recentre,
                   "Off", "On");
        y += 98;
    }
    toggle_row(c, y, x0, x1, "Always 90 fps", "Faster foveated streaming, uses more power", "f90", choice.force90,
               "Off", "On");
    y += 98;
    c.fill(x0, y + 10, x1, y + 12, kDivider);
    y += 36;
    btn(y, "update", "Check for updates", x0, x1);
    y += 116;
    std::string dev = fmt("Display %d Hz  •  ", display_hz);
    dev += cam_fps < 0 ? "Eye cameras: measuring" : fmt("Eye cameras %.0f fps", cam_fps);
    c.text(dev, kTex / 2, y, 3, cam_fps >= 0 && cam_fps < 60 ? kWarn : kDim);
    if (!version.empty()) c.text("Frame-EyeCal " + version, kTex / 2, y + 44, 3, kDim);
    one("menu", "Back", Kind::NORMAL);
}

const char *Ui::tracker_label() const {
    switch (tracker_now_state()) {
    case TrackerState::STANDARD: return "Standard";
    case TrackerState::OTHER: return "Other";
    case TrackerState::PAUSED: return "Paused";
    case TrackerState::FAILED: return "Switch failed";
    case TrackerState::SWITCHING: return "Switching...";
    case TrackerState::STARTING: return "Starting...";
    case TrackerState::CUSTOM: return "Custom";
    }
    return "";
}

void Ui::help_btn(int x, int y, const char *key) {
    buttons.push_back({x, y, x + 48, y + 48, std::string("info_") + key, "?", Kind::QUIET});
}

void Ui::tracker_row(Canvas &c, int y, int x0, int x1) {
    row_label(c, y, x0, "Eye tracker", "SteamVR's tracker or Frame-EyeCal's");
    help_btn(x1 - 352, y + 14, choice.tracker == Tracker::CUSTOM ? "custom" : "stock");
    btn(y, "tracker", std::string(tracker_label()) + "  ›", x1 - 284, x1, Kind::NORMAL);
}

namespace {
constexpr int kCardMargin = 40, kCardTop = 126, kCardBottom = 710, kCardGap = 14;
constexpr int kLx0 = kCardMargin, kLx1 = kTex / 2 - kCardGap, kRx0 = kTex / 2 + kCardGap, kRx1 = kTex - kCardMargin;
constexpr Col kCardEdge = kButton, kCardChosen{150, 150, 110};
void card(Canvas &c, int x0, int x1, bool sel) {
    c.outline_round(x0, kCardTop, x1, kCardBottom, 16, 3, sel ? kCardChosen : kCardEdge,
                    sel ? Col{47, 48, 46} : Col{44, 45, 49});
}
} // namespace

void Ui::draw_stock_card(Canvas &c) {
    const bool custom = choice.tracker == Tracker::CUSTOM, busy = sw_job != nullptr;
    card(c, kLx0, kLx1, !custom);
    c.text("Standard", kLx0 + 24, kCardTop + 28, 4, kText, false);
    help_btn(kLx1 - 68, kCardTop + 20, "stock");
    const int rm = kTex - kLx1 + 24;
    const int y = c.para("Built into SteamVR.", kCardTop + 108, 3, kText, rm, kLx0 + 24);
    c.para("Calibrates itself in the background and from laser clicks. Resets when SteamVR restarts.", y + 14, 3, kDim,
           rm, kLx0 + 24);
    std::string l = custom ? "Use standard" : "In use";
    Kind k = custom ? Kind::NORMAL : Kind::ACTIVE;
    if (busy) {
        l = "Switching...";
        k = Kind::DISABLED;
    }
    btn(kCardBottom - 104, "use_stock", l, kLx0 + 24, kLx1 - 24, k);
}

// Which calibration the custom tracker uses. In one-eye mode it can be that eye's part of the two-eye one.
static std::string cal_text(const StoredCal &cal, int eye) {
    const std::string date = date_str(cal.created);
    if (eye == kBothEyes) return "Calibrated " + date;
    if (cal.eye == eye) return fmt("Calibrated for your %s eye %s", eye_name(eye), date.c_str());
    return fmt("Uses the %s eye from your two-eye calibration, %s", eye_name(eye), date.c_str());
}

void Ui::draw_custom_card(Canvas &c) {
    const bool custom = choice.tracker == Tracker::CUSTOM, busy = sw_job != nullptr, usable = custom_why.empty();
    card(c, kRx0, kRx1, custom);
    const Col tc = usable ? kText : kDim;
    c.text("Custom", kRx0 + 24, kCardTop + 28, 4, tc, false);
    help_btn(kRx1 - 68, kCardTop + 20, "custom");
    const int rm = kCardMargin + 24;
    int y = kCardTop + 108;
    for (const char *adv : {"Own 3D eye model", "Saved across restarts", "Calibrate by just looking"}) {
        c.text("•", kRx0 + 24, y, 3, tc, false);
        y = c.para(adv, y, 3, tc, rm, kRx0 + 52) + 8;
    }
    const StoredCal &cal = ccal_now();
    const bool calibrated = cal.created != 0;
    if (!usable) c.para(custom_why, y + 18, 3, kWarn, rm, kRx0 + 24);
    else if (calibrated && eye != kBothEyes) c.para(cal_text(cal, eye), y + 18, 3, kGood, rm, kRx0 + 24);
    else if (calibrated) c.text(cal_text(cal, eye), kRx0 + 24, y + 18, 3, kGood, false);
    else c.text("Needs calibration (~35 s)", kRx0 + 24, y + 18, 3, kDim, false);
    const bool avail = custom_available();
    std::string l = calibrated ? "Use custom" : "Calibrate to use";
    // do_start refuses to replace another app's LD_PRELOAD tracker
    Kind k = avail ? Kind::PRIMARY : Kind::DISABLED;
    if (custom) {
        if (!avail) {
            l = "Paused";
            k = Kind::DISABLED;
        } else if (custom_running()) {
            l = "In use";
            k = Kind::ACTIVE;
        } else {
            l = "Starting...";
            k = Kind::DISABLED;
        }
    }
    if (busy) {
        l = "Switching...";
        k = Kind::DISABLED;
    }
    btn(kCardBottom - 104, calibrated ? "use_custom" : "ccal_intro", l, kRx0 + 24, kRx1 - 24, k);
}

void Ui::draw_tracker(Canvas &c) {
    c.text("Eye tracker", kTex / 2, 46, 6, kText);
    draw_stock_card(c);
    draw_custom_card(c);
    int y = kCardBottom + 24;
    if (!sw_err.empty()) {
        y = c.para("Switch failed: " + sw_err, y, 3, kBad, kCardMargin) + 6;
    } else if (live.running == Running::OTHER) {
        std::string lib = live.other_lib;
        if (lib.size() > 60) {
            size_t n = 57;
            while (n > 0 && (static_cast<unsigned char>(lib[n]) & 0xc0U) == 0x80U) n--;
            lib.resize(n);
            lib += "...";
        }
        const std::string who = lib.empty() ? "" : " (" + lib + ")";
        y = c.para("Another app's eye tracker is running" + who + ". Frame-EyeCal leaves it alone.", y, 3, kWarn,
                   kCardMargin) +
            6;
    }
    if (custom_running())
        c.para("Reporting an eye tracking bug to Valve? Switch to Standard first to check if it still happens.", y, 3,
               kDim, kCardMargin);
    one("tracker_back", "Back", Kind::NORMAL);
}

void Ui::draw_info(Canvas &c) {
    const InfoText *i = find_info(info_key);
    if (!i) return;
    c.text(i->title, kTex / 2, 60, 6, kText);
    c.para(i->text, 200, 4, kText, 100);
    one("info_back", "Back", Kind::NORMAL);
}

void Ui::draw_ccal_intro(Canvas &c) {
    c.text("Calibrate", kTex / 2, 60, 6, kText);
    int y = c.para("Look at each dot until it moves on.", 200, 4, kText, kMargin);
    y = c.para("The background shifts from dark to bright. About 35 seconds, no clicking.", y + 26, 3, kDim, kMargin);
    const StoredCal &cal = ccal_now();
    const bool selected = choice.tracker == Tracker::CUSTOM;
    std::string what = "This replaces your calibration from " + date_str(cal.created) + ".";
    if (!cal.created)
        what = selected ? "There is no calibration for this lens setting yet."
                        : "When it finishes, the custom tracker takes over.";
    if (eye != kBothEyes) {
        const char *name = eye_name(eye);
        if (cal.eye == eye)
            what = fmt("This replaces your %s-eye calibration from %s.", name, date_str(cal.created).c_str());
        else what = fmt("Calibrates only your %s eye.", name);
        if (cal.eye != eye && cal.created) what += " Your two-eye calibration is kept.";
    }
    if (inserts) what += " Saved for lens inserts.";
    c.para(what, y + 26, 3, kDim, kMargin);
    c.fill(kMargin, 496, kTex - kMargin, 498, kCardEdge);
    lens(c, 524, kMargin, kTex - kMargin);
    if (ccal_wait > 0) c.text(ccal_token ? "Starting..." : "Starting the custom tracker...", kTex / 2, 780, 3, kDim);
    const char *back = "Back";
    if (!cal.created) back = selected ? "Use standard" : "Cancel";
    two("ccal_start", "Start", ccal_wait > 0 ? Kind::DISABLED : Kind::PRIMARY, "ccal_back", back, Kind::NORMAL);
}

void Ui::draw_ccal_done(Canvas &c) {
    if (!cfit.ok) {
        c.text("Calibration failed", kTex / 2, 60, 6, kWarn);
        c.para(cfit.why, 220, 4, kText, kMargin);
        const bool shared = ccal_now().eye != eye;
        c.para(ccal_now().created ? (shared ? "Your two-eye calibration from " : "Your calibration from ") +
                                        date_str(ccal_now().created) + " stays in use."
                                  : "The standard tracker stays in use.",
               440, 3, kDim, kMargin);
        two("ccal_start", "Try again", Kind::PRIMARY, "menu", "Menu", Kind::NORMAL);
        return;
    }
    c.text("Calibrated", kTex / 2, 60, 6, kGood);
    c.text("Saved. It is used from now on.", kTex / 2, 220, 4, kText);
    c.text(choice.recentre ? "Auto recenter adjusts if the headset fit changes."
                           : "Recalibrate any time if your gaze feels off.",
           kTex / 2, 300, 3, kDim);
    const bool poor_l = cfit.rms[1] >= 2.0, poor_r = cfit.rms[0] >= 2.0; // [0]=right, [1]=left LOO RMS (deg)
    if (poor_l || poor_r) {
        const char *who = "Both eyes were";
        if (!poor_r) who = "The left eye was";
        else if (!poor_l) who = "The right eye was";
        c.text(std::string(who) + " hard to read. Try again?", kTex / 2, 400, 3, kWarn);
        three("ccal_start", "Try again", Kind::PRIMARY, "test_start", "Test now", Kind::NORMAL, "menu", "Menu");
        return;
    }
    two("test_start", "Test now", Kind::PRIMARY, "menu", "Menu", Kind::NORMAL);
}
