// Parent process: OpenVR overlay UI. Standard calibration reads tracker log verdicts; test/playground run in scene.
#pragma once

#include <openvr.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "canvas.h"
#include "custom_cal.h"
#include "custom_fit.h"
#include "geometry.h"
#include "playground.h"
#include "targets.h"
#include "test_result.h"
#include "tracker_log.h"
#include "tracker_record.h"
#include "tracker_switch.h"
#include "update.h"
#include "vk_panel.h"

enum class Screen {
    MENU,
    CAL_INTRO,
    CAL,
    CAL_DONE,
    TEST_INTRO,
    TESTING,
    TEST_DONE,
    COMPARE,
    MESSAGE,
    HELP,
    TERMS,
    UPDATE,
    PLAY_MENU,
    PLAYING,
    TRACKER,
    INFO,
    CCAL_INTRO,
    CCALIBRATING,
    CCAL_DONE,
    SETTINGS
};
// Panel hidden while scene needs focus/gaze.
inline bool panel_hidden(Screen s) { return s == Screen::TESTING || s == Screen::PLAYING || s == Screen::CCALIBRATING; }
// Screens that keep a custom-calibration trial (and an uncalibrated custom choice) alive.
inline bool in_ccal_flow(Screen s) {
    return s == Screen::CCAL_INTRO || s == Screen::CCALIBRATING || s == Screen::CCAL_DONE || s == Screen::INFO ||
           s == Screen::MESSAGE;
}
enum class Upd { CHECKING, LATEST, AVAILABLE, CHECK_FAILED, INSTALLING, INSTALL_FAILED };

class Ui {
  public:
    explicit Ui(std::string version) : version(std::move(version)) {}
    int run();

  private:
    // ui.cpp
    bool connect();
    void wait_for_cameras();
    void place_panel(double t);
    void play_look();
    void handle_overlay_events(double t);
    void on_overlay_event(const vr::VREvent_t &ev, double t);
    void on_cal_click(int x, int y, double t);
    void poll_scene();
    void poll_tracker(double t);
    void poll_update(double t);
    void poll_cam_rate(double t);
    void poll_tracker_switch(double t);
    void redraw(double t);
    void on_scene_line(const std::string &l);
    bool on_play_line(const std::string &l);
    void on_tracker_line(const TrackerLine &e, double t);
    void hide_panel();
    void show_panel();
    void set_laser(bool on);
    void act(const std::string &id);
    void check_update();
    void install_update();
    void clear_results();
    void start_play();
    void set_rec_ok(bool ok);
    bool play_opt(const std::string &id);
    bool play_act(const std::string &id);
    void go(Screen s);
    void message(const std::string &title, const std::string &text, bool fatal,
                 const std::string &retry_id = "test_start", const std::string &retry_label = "Test again");
    void start_test();
    void test_losses(TestResult &r) const;
    void set_inserts(bool on);
    void save();
    void share_image();
    [[nodiscard]] int cur_target() const { return kCalOrder[step]; }
    bool next_open();
    struct Px {
        double x, y;
    };
    [[nodiscard]] Px cal_target_px() const;
    // ui_tracker.cpp
    void load_custom();
    bool tracker_act(const std::string &id);
    void choose_tracker(Tracker t);
    // keep_other: Custom stays chosen while calibrated_any(), so turning one-eye tracking on or off does not end it.
    void drop_uncalibrated_custom(bool keep_other = true);
    void finish_tracker_switch();
    // Brings the tracker, active.conf, tracker.json and the camera rate in line with choice and ccal_trial.
    void sync_tracker();
    void cal_lost_message(const std::string &which); // which: "the one from <date> with lens inserts"
    void on_switch_done(const Job &j);
    void poll_ccal_start(double t);
    void ccal_start_failed(const std::string &why);
    void open_ccal_intro();
    void set_force90(bool on);
    void set_recentre(bool on);
    void info(const std::string &key);
    void start_custom_cal();
    bool on_ccal_line(const std::string &l);
    void finish_custom_cal();
    void cancel_custom_cal();
    [[nodiscard]] bool custom_running() const { return live.running == Running::CUSTOM; }
    [[nodiscard]] bool custom_available() const { return custom_why.empty() && live.running != Running::OTHER; }
    [[nodiscard]] int tracker_now() const { return custom_running() ? kCustomTracker : kStockTracker; }
    [[nodiscard]] const StoredCal &ccal_now() const {
        if (eye != kBothEyes && ccal_one[inserts][eye].created) return ccal_one[inserts][eye];
        return ccal[inserts]; // in one-eye mode its fit of that eye serves until the eye has its own
    }
    // Also counts a calibration only the other setting of SteamVR's one-eye tracking can use.
    [[nodiscard]] bool calibrated_any() const {
        return ccal[inserts].created || ccal_one[inserts][0].created || ccal_one[inserts][1].created;
    }
    // One tracked eye can't tell the distance: the custom tracker fixes it at 2 m.
    [[nodiscard]] bool near_far_ok() const { return rec_ok && (eye == kBothEyes || !custom_running()); }
    [[nodiscard]] TrackerState tracker_now_state() const;
    // Why a test on the running tracker now would not be saved (NONE: it would be, in slot inserts).
    [[nodiscard]] NotCounted count_reason() const;
    // ui_draw.cpp (share=true: exportable PNG without buttons)
    Canvas draw(bool share = false);
    struct MenuStatus {
        std::string status, next, primary;
        Col col;
    };
    [[nodiscard]] MenuStatus menu_status() const;
    [[nodiscard]] const char *tracker_label() const; // "Standard", "Switching...", ...
    static bool has_info(const std::string &key); // an INFO screen exists for key
    void terms_btn();
    void btn(int y, const std::string &id, const std::string &label, int x0, int x1, Kind k = Kind::NORMAL, int h = 76);
    void two(const char *id1, const char *l1, Kind k1, const char *id2, const char *l2, Kind k2, int y = kTex - 144);
    void one(const char *id, const char *label, Kind k);
    void three(const char *id1, const char *l1, Kind k1, const char *id2, const char *l2, Kind k2, const char *id3,
               const char *l3);
    void toggle_row(Canvas &c, int y, int x0, int x1, const char *label, const char *sub, const char *key, bool on,
                    const char *off_name, const char *on_name);
    void lens(Canvas &c, int y, int x0, int x1);
    void saved_as(Canvas &c, int y, int x) const;
    void draw_menu(Canvas &c);
    void draw_intro(Canvas &c);
    void draw_cal(Canvas &c);
    void draw_cal_done(Canvas &c);
    void draw_test_done(Canvas &c);
    void draw_compare(Canvas &c, bool share);
    [[nodiscard]] std::string compare_title(bool share) const;
    void compare_versions(Canvas &c) const;
    void compare_buttons(Canvas &c, bool any);
    void draw_help(Canvas &c);
    void draw_terms(Canvas &c);
    void draw_message(Canvas &c);
    void draw_update(Canvas &c);
    void draw_play_menu(Canvas &c);
    void draw_tracker(Canvas &c);
    void draw_stock_card(Canvas &c);
    void draw_custom_card(Canvas &c);
    void draw_info(Canvas &c);
    void draw_ccal_intro(Canvas &c);
    void draw_ccal_done(Canvas &c);
    void draw_settings(Canvas &c);
    void tracker_row(Canvas &c, int y, int x0, int x1);
    void help_btn(int x, int y, const char *key);
    void switch_row(Canvas &c, int y, const char *label, const char *sub, const char *key, int value,
                    std::initializer_list<const char *> names);
    // ui_preview.cpp
    int preview(const std::string &dir);
    template <class D> void preview_results(D &dump);
    template <class D> void preview_messages(D &dump);
    template <class D> void preview_update_and_play(D &dump);
    template <class D> void preview_tracker(D &dump);

    std::string version; // "" for dev build
    [[nodiscard]] std::string saved_version() const { return version.empty() ? "dev" : version; } // stored with results
    const double dist = 1.5; // m
    const double width_m = 2 * dist * tan(22 * kDeg), px_per_m = kTex / width_m;

    vr::IVROverlay *ov = nullptr;
    vr::VROverlayHandle_t h = vr::k_ulOverlayHandleInvalid;
    VkPanel gpu;
    bool use_gpu = false;
    bool shown = false;
    double laser_back = 0; // time to re-enable laser after button press (see set_laser)
    TrackerLog log;
    std::vector<std::string> early; // scene lines received before overlay connected

    TestResult last;
    Results res; // [tracker][inserts]
    Results res_one[2]; // the same per eye, tested in one-eye mode; each in its own file
    [[nodiscard]] const Results &results() const { return eye == kBothEyes ? res : res_one[eye]; }
    [[nodiscard]] Results &results() { return eye == kBothEyes ? res : res_one[eye]; }
    static const char *one_eye_text(int eye) { return eye == 0 ? "Right eye only" : "Left eye only"; }
    int last_tracker = kStockTracker, last_eye = kBothEyes;
    NotCounted last_reason = NotCounted::NONE; // latched with last
    bool inserts = false, cal_stale = false; // cal_stale: lenses toggled since stock cal
    std::string res_path;
    int test_drop_l = 0, test_drop_r = 0;
    ShimStatus test_st{}; // custom tracker status at test start (pid 0 if not active)

    Screen screen = Screen::MENU;
    std::string msg_title, msg_text;
    std::string msg_retry_id, msg_retry_label; // set by message()
    bool msg_fatal = false;
    double clear_armed = 0;
    std::string saved_image;
    bool saved_ok = false;
    std::string et_version;
    std::vector<Button> buttons;
    Upd upd = Upd::CHECKING;
    std::shared_ptr<Job> upd_job;
    std::string upd_tag, upd_err;
    double upd_since = 0, upd_poll = 0;
    PlayOptions play_opts;
    bool rec_ok = false;
    bool play_paused = false;
    bool look_armed = false;
    int hover = -1; // index into buttons

    TrackerChoice choice;
    LiveTracker live;
    double live_poll = -10;
    std::string custom_why; // "" if supported
    StoredCal ccal[2]; // [inserts]
    StoredCal ccal_one[2][2]; // [inserts][eye], made in one-eye mode
    int eye = kBothEyes; // tracked_eye(), polled except during a test or calibration
    std::shared_ptr<Job> sw_job;
    Tracker sw_to = Tracker::STOCK; // target of sw_job, or of the last one
    TrackerChoice applied; // as last saved to tracker.json
    struct ConfKey {
        bool inserts, recentre;
        long long created;
        int eye;
        bool operator==(const ConfKey &o) const {
            return inserts == o.inserts && recentre == o.recentre && created == o.created && eye == o.eye;
        }
        bool operator!=(const ConfKey &o) const { return !(*this == o); }
    };
    std::optional<ConfKey> conf_written; // active.conf content as last written, while the custom tracker is wanted
    std::string sw_err;
    Screen info_back = Screen::MENU;
    Screen tracker_back = Screen::SETTINGS;
    Screen ccal_back = Screen::MENU;
    Screen terms_back = Screen::HELP;
    std::string info_key;
    std::vector<CalDot> cdots;
    double ccal_since = 0, ccal_wait = 0;
    // ccal_trial: temporary switch to custom tracker just to capture calibration; committed on success.
    bool ccal_trial = false;
    uint64_t ccal_token = 0; // capture request (0: not sent yet)
    CustomFit cfit;
    int accepts_since_start = 0, display_hz = 0;
    // Camera fps (-1 unknown): from tracker record when readable, else log (tracker restart logs none).
    double cam_fps = -1, log_fps = -1, cam_poll = 0;
    TrackerRecord cam_rec;
    RecordRate cam_rate;
    bool log_seen = false, initial = true, quit = false, dirty = true, snap = true, following = false;
    V3 panel_pos{0, 0, 0}; // world-locked panel centre (standing space, m)
    double last_click = 0;
    bool passthrough = false;

    std::vector<int> cal_kept;
    [[nodiscard]] bool kept(int target) const {
        return std::find(cal_kept.begin(), cal_kept.end(), target) != cal_kept.end();
    }
    [[nodiscard]] int kept_points() const {
        return static_cast<int>(std::count_if(cal_kept.begin(), cal_kept.end(), [](int k) { return k >= 0; }));
    }
    // target=-1 for off-square clicks; returns true if an earlier point was evicted.
    bool cal_keep(int target);
    void on_cal_verdict(const TrackerLine &e, double t);
    int step = 0, fails_here = 0;
    double pending = 0, cal_start = 0;
    std::string msg;
    Col msg_col = kText, flash_col = kGood;
    // Feedback border shown 1.5 s per verdict (faster redraws flicker the overlay).
    double flash_t = -10;
    bool flash_on = false;
};
