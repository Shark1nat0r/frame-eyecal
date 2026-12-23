// Put-on re-centre overlay (--recentre): when shim sets SHIM_RC_WANT and no game has focus, prompts via SteamVR
// message box (falling back to own laser overlay if the box hangs), then shows a 2 m head-locked dot (yellow 2.5 s,
// then green) and writes onset time to SHIM_RC_PATH.
#include "recentre.h"

#include <openvr.h>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "../shim/shim_proto.h"
#include "canvas.h"
#include "common.h"
#include "custom_cal.h"
#include "geometry.h"
#include "proc.h"
#include "targets.h"
#include "test_result.h"
#include "tracker_switch.h"
#include "vr_settings.h"

namespace {
constexpr double kDist = 2; // m
constexpr double kSettle = 2.5; // s yellow before green; shim lead_s (3 s) >= settle + ~0.5 s
constexpr double kAskS = 30;
constexpr char kMsgText[] = "Headset fit changed. Recenter eye tracking?"; // SteamVR's box ignores "\n"
constexpr char kMsgCaption[] = "Frame-EyeCal";
// Private vrcmd (must run from its dir) hides Steam's dashboard, which draws over all overlays.
constexpr char kSteamVRBin[] = "/opt/steamvr/bin/linuxarm64";
// Small dark backing (deg) above dot avoids pupil constriction (a full grey panel shifted pupil ~20 px).
constexpr double kBackDegW = 17, kBackDegH = 10, kBackDegUp = 2.75;
constexpr int kBackH = static_cast<int>(kTex * kBackDegH / kBackDegW);
constexpr double kPromptDegW = 24, kPromptDegH = 9;
constexpr int kPromptH = static_cast<int>(kTex * kPromptDegH / kPromptDegW);

void say(const char *f, ...) __attribute__((format(printf, 1, 2)));
void say(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    printf("%.3f recentre: ", now_s());
    vprintf(f, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

uint8_t srgb8(double lin) {
    lin = std::clamp(lin, 0.0, 1.0);
    const double s = lin <= 0.0031308 ? 12.92 * lin : 1.055 * std::pow(lin, 1 / 2.4) - 0.055;
    return static_cast<uint8_t>(std::lround(s * 255));
}
double ramp(double v) { return std::clamp(v, 0.0, 1.0); }
vr::HmdMatrix34_t ahead(double z, double up = 0) {
    vr::HmdMatrix34_t m = {{{1, 0, 0, 0}, {0, 1, 0, static_cast<float>(up)}, {0, 0, 1, static_cast<float>(-z)}}};
    return m;
}
// Quad at distance d along (yaw, pitch) deg (+right/+up), facing eye.
vr::HmdMatrix34_t at_dir(double d, double yaw, double pitch) {
    const double y = yaw * kDeg, p = pitch * kDeg, cy = std::cos(y), sy = std::sin(y), cp = std::cos(p),
                 sp = std::sin(p);
    const double R[3][3] = {{cy, -sy * sp, -sy * cp}, {0, cp, -sp}, {sy, cy * sp, cy * cp}};
    vr::HmdMatrix34_t m{};
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) m.m[r][c] = static_cast<float>(R[r][c]);
    const V3 t = target_point({yaw, pitch}, d);
    m.m[0][3] = static_cast<float>(t.x);
    m.m[1][3] = static_cast<float>(t.y);
    m.m[2][3] = static_cast<float>(t.z);
    return m;
}
float width_m(double d, double deg) { return static_cast<float>(2 * d * std::tan(deg / 2 * kDeg)); }

// 0.8 deg square (S px, linear RGB) + 0.25 deg black centre in NxN RGBA; 1.5 px AA fade (compositor hard-clips edges).
std::vector<uint8_t> dot_image(int N, int S, double r, double g, double b) {
    std::vector<uint8_t> img(static_cast<size_t>(N) * N * 4);
    const double rc = S * 0.25 / 0.8 / 2, w = 1.5;
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            const double dx = x + 0.5 - N / 2.0, dy = y + 0.5 - N / 2.0;
            const double a = ramp((S / 2.0 + w / 2 - std::fabs(dx)) / w) * ramp((S / 2.0 + w / 2 - std::fabs(dy)) / w);
            const double c = 1 - ramp((rc + w / 2 - std::hypot(dx, dy)) / w);
            uint8_t *p = &img[(static_cast<size_t>(y) * N + x) * 4];
            p[0] = srgb8(r * c);
            p[1] = srgb8(g * c);
            p[2] = srgb8(b * c);
            p[3] = static_cast<uint8_t>(std::lround(a * 255));
        }
    return img;
}

// How a prompt or a dot ended.
enum class Ask {
    RECENTER,
    NOT_NOW,
    IGNORED,
    SHIM_CHANGED,
    GAME_STARTED,
    PANEL_OPENED,
    NEW_PUT_ON,
    APPLIED,
    FAILED,
    TIMEOUT,
    ERROR
};
const char *ask_text(Ask a) {
    switch (a) {
    case Ask::RECENTER: return "recenter";
    case Ask::NOT_NOW: return "not now";
    case Ask::IGNORED: return "ignored";
    case Ask::SHIM_CHANGED: return "shim state changed";
    case Ask::GAME_STARTED: return "game started";
    case Ask::PANEL_OPENED: return "panel opened";
    case Ask::NEW_PUT_ON: return "new put-on";
    case Ask::APPLIED: return "applied";
    case Ask::FAILED: return "failed";
    case Ask::TIMEOUT: return "timeout";
    case Ask::ERROR: return "message box error";
    }
    return "?";
}
// Interrupted by the shim, a game or Steam's panel: prompt again in the same put-on.
bool ask_interrupted(Ask a) { return a == Ask::SHIM_CHANGED || a == Ask::GAME_STARTED || a == Ask::PANEL_OPENED; }

bool still_wanted(uint32_t req) {
    ShimStatus s;
    return !read_shim_status(s) || (s.rc_req == req && s.rc_state == SHIM_RC_WANT);
}
ShimRcDot *dot_map() {
    const int fd = open(SHIM_RC_PATH, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return nullptr;
    if (ftruncate(fd, 4096) != 0) {
        close(fd);
        return nullptr;
    }
    void *p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? nullptr : static_cast<ShimRcDot *>(p);
}
void dot_write(ShimRcDot *d, uint32_t req, int shown, double t_on) {
    shim_seq_recover(&d->seq); // a previous overlay may have died mid-write
    shim_seq_begin(&d->seq);
    d->magic = SHIM_RC_MAGIC;
    d->req = req;
    d->shown = shown;
    d->t_on = t_on;
    shim_seq_end(&d->seq);
}

int deg_px(double deg, double width_deg) { return static_cast<int>(std::lround(deg * kTex / width_deg)); }
void backing_image(Canvas &c) {
    c.fill_round(0, 0, kTex, kBackH, 28, {28, 30, 34}, 235);
    c.text("Recentering", kTex / 2, 68, 9, kText);
    c.text("Look at the dot", kTex / 2, 198, 7, kText);
    c.text("Wait until it disappears", kTex / 2, 290, 5, kDim);
}
const std::vector<Button> &prompt_buttons() {
    static const std::vector<Button> b = {{60, 220, 480, 340, "recenter", "Recenter", Kind::PRIMARY},
                                          {544, 220, 964, 340, "not_now", "Not now", Kind::NORMAL}};
    return b;
}
void prompt_image(Canvas &c) {
    c.fill_round(0, 0, kTex, kPromptH, 24, {28, 30, 34}, 235);
    c.text("Headset fit changed", kTex / 2, 62, 6, kText);
    c.text("Recenter now? Look at one dot for a few seconds.", kTex / 2, 144, 3, kDim);
    for (const Button &b : prompt_buttons()) c.button(b, false);
}

class Overlay {
  public:
    explicit Overlay(vr::IVROverlay *ov) : ov_(ov) {}
    int run();

  private:
    vr::IVROverlay *ov_;
    vr::VROverlayHandle_t back_ = 0, dot_ = 0, prompt_ = 0;
    std::vector<uint8_t> dot_y_, dot_g_;
    static constexpr int kN = 64, kS = 48; // 48 px = 0.8 deg (~2x display res)
    ShimRcDot *rcdot_ = nullptr;
    bool msgbox_ = true; // false after ShowMessageOverlay hangs once -> fallback prompt
    uint32_t tried_ = 0, hid_ = 0;
    int pid_ = 0; // tracker pid; resets tried_/hid_ on restart (req restarts at 1)
    const char *last_why_ = nullptr; // last logged wait_reason

    bool setup();
    [[nodiscard]] static bool game();
    bool close_panel(uint32_t req, const char *why);
    Ask ask_msgbox(uint32_t req);
    Ask ask_prompt(uint32_t req);
    Ask show_dot(uint32_t req);
    std::optional<Ask> dot_end(uint32_t req);
    const char *wait_reason(const ShimStatus &s);
    bool ready(const ShimStatus &s);
    std::optional<Ask> prompt_click();
    void serve(uint32_t req);
    void follow_setting();
};

bool Overlay::setup() {
    if (ov_->CreateOverlay("frame-eyecal.recentre.back", "Frame-EyeCal recentre", &back_) != vr::VROverlayError_None ||
        ov_->CreateOverlay("frame-eyecal.recentre.dot", "Frame-EyeCal recentre dot", &dot_) !=
            vr::VROverlayError_None ||
        ov_->CreateOverlay("frame-eyecal.recentre.prompt", "Frame-EyeCal recentre prompt", &prompt_) !=
            vr::VROverlayError_None)
        return false;
    Canvas c;
    backing_image(c);
    ov_->SetOverlayRaw(back_, c.px.data(), kTex, kBackH, 4);
    ov_->SetOverlayWidthInMeters(back_, width_m(kDist + 0.01, kBackDegW));
    const vr::HmdMatrix34_t mb = ahead(kDist + 0.01, (kDist + 0.01) * std::tan(kBackDegUp * kDeg));
    ov_->SetOverlayTransformTrackedDeviceRelative(back_, vr::k_unTrackedDeviceIndex_Hmd, &mb);
    dot_y_ = dot_image(kN, kS, 0.9, 0.8, 0.1);
    dot_g_ = dot_image(kN, kS, 0.1, 0.9, 0.1);
    ov_->SetOverlayRaw(dot_, dot_y_.data(), kN, kN, 4);
    ov_->SetOverlayWidthInMeters(dot_, width_m(kDist, 0.8) * kN / kS);
    const vr::HmdMatrix34_t md = ahead(kDist);
    ov_->SetOverlayTransformTrackedDeviceRelative(dot_, vr::k_unTrackedDeviceIndex_Hmd, &md);
    ov_->SetOverlaySortOrder(back_, 0);
    ov_->SetOverlaySortOrder(dot_, 1);
    Canvas p;
    prompt_image(p);
    ov_->SetOverlayRaw(prompt_, p.px.data(), kTex, kPromptH, 4);
    ov_->SetOverlayWidthInMeters(prompt_, width_m(1.5, kPromptDegW));
    const vr::HmdMatrix34_t mq = at_dir(1.5, 0, -6);
    ov_->SetOverlayTransformTrackedDeviceRelative(prompt_, vr::k_unTrackedDeviceIndex_Hmd, &mq);
    ov_->SetOverlayInputMethod(prompt_, vr::VROverlayInputMethod_Mouse);
    vr::HmdVector2_t ms = {{static_cast<float>(kTex), static_cast<float>(kPromptH)}};
    ov_->SetOverlayMouseScale(prompt_, &ms);
    ov_->SetOverlayFlag(prompt_, vr::VROverlayFlags_MakeOverlaysInteractiveIfVisible, true);
    ov_->SetOverlaySortOrder(prompt_, 2);
    for (auto o : {back_, dot_, prompt_}) ov_->SetOverlayFlag(o, vr::VROverlayFlags_NoBackside, true);
    rcdot_ = dot_map();
    if (!rcdot_) return false;
    dot_write(rcdot_, 0, 0, 0);
    return true;
}

bool Overlay::game() { return vr::VRApplications()->GetSceneApplicationState() != vr::EVRSceneApplicationState_None; }

bool Overlay::close_panel(uint32_t req, const char *why) {
    std::string out;
    const int rc =
        run_cmd({"env", "-C", kSteamVRBin, "LD_LIBRARY_PATH=.", "timeout", "10", "./vrcmd", "--hidedashboard"}, out);
    for (int k = 0; k < 40 && ov_->IsDashboardVisible(); k++)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const bool open = ov_->IsDashboardVisible();
    say("put-on %u: closing Steam's panel (%s): rc %d, %s", req, why, rc, open ? "still open" : "closed");
    if (!open) std::this_thread::sleep_for(std::chrono::milliseconds(300));
    return !open;
}

// ShowMessageOverlay blocks and opens Steam's dashboard; run on a thread with heap-owned resp so it can detach on hang.
Ask Overlay::ask_msgbox(uint32_t req) {
    auto resp = std::make_shared<std::atomic<int>>(-1);
    std::thread tb([resp, ov = ov_] {
        *resp = static_cast<int>(ov->ShowMessageOverlay(kMsgText, kMsgCaption, "Recenter", "Not now"));
    });
    const double t0 = now_s();
    std::optional<Ask> why;
    while (*resp < 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (!still_wanted(req)) why = Ask::SHIM_CHANGED;
        else if (now_s() - t0 > kAskS) why = Ask::IGNORED;
        if (why) {
            ov_->CloseMessageOverlay();
            for (int k = 0; k < 60 && *resp < 0; k++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            break;
        }
    }
    if (*resp < 0) {
        say("put-on %u: the message box did not close, own prompt from now on", req);
        tb.detach();
        msgbox_ = false;
        return why.value_or(Ask::IGNORED); // the loop only leaves with resp < 0 after setting why
    }
    tb.join();
    if (why) return *why;
    if (*resp == vr::VRMessageOverlayResponse_ButtonPress_0) return Ask::RECENTER;
    if (*resp == vr::VRMessageOverlayResponse_ButtonPress_1) return Ask::NOT_NOW;
    return Ask::ERROR;
}

std::optional<Ask> Overlay::prompt_click() {
    std::optional<Ask> ans;
    vr::VREvent_t e{};
    while (ov_->PollNextOverlayEvent(prompt_, &e, sizeof e)) {
        if (e.eventType != vr::VREvent_MouseButtonUp) continue;
        const int x = static_cast<int>(e.data.mouse.x), y = kPromptH - static_cast<int>(e.data.mouse.y); // GL -> rows
        for (const Button &b : prompt_buttons())
            if (hit(b, x, y)) ans = b.id == "recenter" ? Ask::RECENTER : Ask::NOT_NOW;
    }
    return ans;
}

Ask Overlay::ask_prompt(uint32_t req) {
    ov_->ShowOverlay(prompt_);
    Ask ans = Ask::IGNORED;
    for (const double t0 = now_s(); now_s() - t0 < kAskS;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (const auto click = prompt_click()) ans = *click;
        else if (!still_wanted(req)) ans = Ask::SHIM_CHANGED;
        else if (game()) ans = Ask::GAME_STARTED;
        else if (ov_->IsDashboardVisible()) ans = Ask::PANEL_OPENED;
        else continue;
        break;
    }
    ov_->HideOverlay(prompt_);
    return ans;
}

// Why the dot should go away now, if it should.
std::optional<Ask> Overlay::dot_end(uint32_t req) {
    ShimStatus s;
    if (read_shim_status(s)) {
        if (s.rc_req != req) return Ask::NEW_PUT_ON;
        if (s.rc_state == SHIM_RC_APPLIED) return Ask::APPLIED;
        if (s.rc_state == SHIM_RC_FAILED) return Ask::FAILED;
        if (s.rc_state != SHIM_RC_WANT && s.rc_state != SHIM_RC_DOT) return Ask::SHIM_CHANGED;
    }
    if (game()) return Ask::GAME_STARTED;
    if (ov_->IsDashboardVisible()) return Ask::PANEL_OPENED;
    return std::nullopt;
}

// Wait up to shim cap + 2 s grace if shim stops updating.
Ask Overlay::show_dot(uint32_t req) {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    ov_->SetOverlayRaw(dot_, dot_y_.data(), kN, kN, 4);
    ov_->ShowOverlay(back_);
    ov_->ShowOverlay(dot_);
    bool green = false;
    const double t_on = now_s();
    dot_write(rcdot_, req, 1, t_on);
    Ask end = Ask::TIMEOUT;
    while (now_s() - t_on < SHIM_RC_CAP_MAX_S + 2) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (!green && now_s() - t_on >= kSettle) {
            ov_->SetOverlayRaw(dot_, dot_g_.data(), kN, kN, 4);
            green = true;
        }
        if (const auto e = dot_end(req)) {
            end = *e;
            break;
        }
    }
    ov_->HideOverlay(dot_);
    ov_->HideOverlay(back_);
    dot_write(rcdot_, req, 0, t_on);
    return end;
}

void Overlay::follow_setting() {
    const int eye = tracked_eye(conf_eye(read_text(active_conf_path())));
    if (conf_follows(eye)) return;
    vr::VROverlayHandle_t panel = vr::k_ulOverlayHandleInvalid;
    if (ov_->FindOverlay(kPanelOverlay, &panel) == vr::VROverlayError_None) return; // the open app writes active.conf
    Results res;
    bool inserts = false;
    load_results(results_path(), res, inserts);
    follow_eye(eye, inserts, load_choice(choice_path()).recentre);
}

int Overlay::run() {
    if (!setup()) {
        say("cannot create the overlays or %s", SHIM_RC_PATH);
        return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300)); // let raw textures upload before first show
    uint32_t last_req = 0;
    int last_state = -1;
    double eye_t = 0;
    for (;;) {
        if (now_s() - eye_t >= 2) { // SteamVR's one-eye setting can change while the panel is closed
            eye_t = now_s();
            follow_setting();
        }
        vr::VREvent_t ev{};
        while (vr::VRSystem()->PollNextEvent(&ev, sizeof ev))
            if (ev.eventType == vr::VREvent_Quit) return 0;
        ShimStatus r;
        if (!read_shim_status(r)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        if (r.pid != pid_) {
            pid_ = r.pid;
            tried_ = hid_ = 0;
        }
        if (r.rc_req != last_req || r.rc_state != last_state) {
            say("put-on %u: state %d, max |dE| %.2f mm", r.rc_req, r.rc_state, static_cast<double>(r.rc_dE));
            last_req = r.rc_req;
            last_state = r.rc_state;
        }
        if (r.rc_state != SHIM_RC_WANT || r.rc_req == tried_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }
        if (!ready(r)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }
        serve(r.rc_req);
    }
}

// True when the prompt can show now; logs each new reason to wait.
bool Overlay::ready(const ShimStatus &s) {
    const char *why = wait_reason(s);
    if (why && (!last_why_ || std::strcmp(why, last_why_) != 0))
        say("put-on %u: dot wanted, waiting: %s", s.rc_req, why);
    last_why_ = why;
    return !why;
}

// nullptr when the prompt can show now.
const char *Overlay::wait_reason(const ShimStatus &s) {
    const uint32_t req = s.rc_req;
    // Stale heartbeat means tracker exited/stalled with an old request.
    if (now_s() - s.last_frame >= 5) return "no tracker frames";
    if (game()) return "a game runs";
    if (msgbox_ || !ov_->IsDashboardVisible()) return nullptr; // msgbox renders over dashboard; custom prompt does not
    if (hid_ != req) {
        hid_ = req;
        if (close_panel(req, "prompt")) return nullptr;
    }
    return "Steam's panel is open";
}

void Overlay::serve(uint32_t req) {
    const Ask ans = msgbox_ ? ask_msgbox(req) : ask_prompt(req);
    say("put-on %u: %s", req, ask_text(ans));
    if (ans != Ask::RECENTER) {
        if (!ask_interrupted(ans)) tried_ = req; // no re-prompt this put-on
        return;
    }
    tried_ = req; // never re-prompt this put-on once accepted (next wear re-evaluates)
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (ov_->IsDashboardVisible() && !close_panel(req, "dot")) // msgbox opened dashboard
        for (int k = 0; k < 200 && ov_->IsDashboardVisible(); k++)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (ov_->IsDashboardVisible()) {
        say("put-on %u: dot skipped, Steam's panel stayed open", req);
        return;
    }
    say("put-on %u: dot %s", req, ask_text(show_dot(req)));
}
} // namespace

void recentre_preview(const std::string &dir) {
    Canvas b, p;
    backing_image(b);
    const int dot_y = deg_px(kBackDegH / 2 + kBackDegUp, kBackDegW), r = deg_px(0.4, kBackDegW);
    b.fill(kTex / 2 - r, dot_y - r, kTex / 2 + r, dot_y + r, kYellow); // preview placeholder for dot overlay
    write_png(b, dir + "/recentre_dot.png");
    prompt_image(p);
    write_png(p, dir + "/recentre_prompt.png");
}

int recentre_main() {
    if (!font_init()) fprintf(stderr, "recentre: no font, the dot's text stays empty\n");
    vr::EVRInitError err = vr::VRInitError_None;
    vr::VR_Init(&err, vr::VRApplication_Background); // probe without auto-launching SteamVR
    if (err != vr::VRInitError_None) return 1;
    vr::VR_Shutdown();
    vr::VR_Init(&err, vr::VRApplication_Overlay);
    if (err != vr::VRInitError_None) return 1;
    vr::IVROverlay *ov = vr::VROverlay();
    if (!ov) { // SteamVR older than the SDK
        vr::VR_Shutdown();
        return 1;
    }
    const int rc = Overlay(ov).run();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    vr::VR_Shutdown();
    return rc;
}
