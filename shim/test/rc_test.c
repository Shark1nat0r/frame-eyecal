// Synthetic tests: re-centre (put-on test, dot, saved re-centre, offset bounds, save generation), calibration capture,
// the fast tier (vergence under re-centre offsets, openness gate and holds, closures, a forehead-lift replay, publish
// guards) and gm_frame's guards. Usage: rc_test <model_sample.conf>
#define FRAME_EYECAL_SHIM_TEST
#include "../frame_eyecal_shim.c"
#include "check.h"
#include "fixtures.h"

static TierSnap g_sn;
static GmOut g_mo[2];
static const int k_ok[2] = {1, 1};
static double g_t = 100;   // re-centre tests: the clock runs on from one test to the next
static const double k_near[3] = {0.5, 0, 0}, k_moved[3] = {2.0, 0, 0}, k_moved_near[3] = {2.3, 0.2, 0}, k_other[3] = {-2.0, 0, 0};
static const double k_base_px[2][2] = {{235.6, 193.8}, {232.8, 196.5}};   // centre-dot pupils of model_sample.conf's calibration
static uint8_t g_rec[REC_SIZE];

// Set snapshot E (cam frame) to head-frame Ecal + d
static void put_E(const double d[3]) {
    for (int e = 0; e < 2; e++) {
        const GmEye *g = &g_sn.G.e[e];
        const double h[3] = {g->Ecal[0] + d[0], g->Ecal[1] + d[1], g->Ecal[2] + d[2]};
        gm_from_head(g->Rm, g->pos, h, g_sn.E[e]);
    }
}
static void wear(void) { g_sn.wear++; }
static void save_clear(void) { __atomic_store_n(&g_rc_save_done, __atomic_load_n(&g_rc_save_seq, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE); }
// rc_frame at 72 fps for secs, both eyes ok unless ok says otherwise
static void frames_ok(double secs, const int ok[2]) {
    for (double end = g_t + secs; g_t < end; g_t += 1.0 / 72) rc_frame(g_t, &g_conf.rc, &g_sn, g_mo, ok);
}
static void frames(double secs) { frames_ok(secs, k_ok); }
static void write_text(const char *path, const char *text) {
    FILE *w = fopen(path, "w");
    fputs(text, w);
    fclose(w);
}

static void test_put_on(void) {
    put_E(k_near); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_NOTNEEDED, "within 1 mm of the calibration wear: not needed");
    put_E(k_moved); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_WANT, "2 mm off, nothing saved: a dot is wanted");

    static ShimRcDot dot;
    dot = (ShimRcDot){2, SHIM_RC_MAGIC, g_rc.req, 1, g_t};   // seq 2 (seq_read treats 0 as empty)
    g_rc_dot_map = &dot;
    frames(4);
    CHECK(g_rc.state == SHIM_RC_APPLIED, "steady on the dot: applied");
    CHECK(rc_save_pending() && g_rc.saved.have, "  the re-centre is due for saving");
    double hy = 0, hp = 0;
    tier_headdir(&g_mo[0], 2.0, &hy, &hp);
    CHECK(fabs(g_rc.saved.off[0][0] - hy) < 1e-9 && fabs(g_rc.saved.off[0][1] - hp) < 1e-9, "  saved offsets = the applied ones");
    CHECK(fabs(g_rc.saved.E[1][0] - (g_sn.G.e[1].Ecal[0] + 2.0)) < 1e-6, "  saved eye position = this wear's (head frame)");
    dot.shown = 0;

    char path[] = "/tmp/rc_test_XXXXXX";
    close(mkstemp(path));
    const RcSaved s = g_rc.saved;
    char stale[sizeof path + 4];
    snprintf(stale, sizeof stale, "%s.new", path);
    write_text(stale, "left by a crash\n");
    chmod(stale, 0666);             // as an older shim left it under umask 0
    const mode_t um = umask(0);     // Valve's tracker runs with umask 0
    rc_save_flush(path, "cal-1");   // conf thread: writes the posted re-centre once
    umask(um);
    CHECK(!rc_save_pending(), "  flushed: nothing pending");
    struct stat sst;
    CHECK(stat(path, &sst) == 0 && (sst.st_mode & 0777) == 0644, "  saved as mode 0644 even with umask 0 and a stale 0666 .new");
    memset(&g_rc, 0, sizeof g_rc);
    rc_saved_load(path, "cal-1");
    put_E(k_moved_near); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_REUSED, "the re-centred fit again (after a restart): reused, no dot");
    CHECK(fabs(g_rc.off[0][0] - s.off[0][0]) < 1e-5 && fabs(g_rc.off[1][1] - s.off[1][1]) < 1e-5, "  its saved offsets applied");
    put_E(k_near); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_NOTNEEDED && g_rc.off[0][0] == 0, "back in the calibration's fit: not needed, no offset");
    put_E(k_other); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_WANT, "a third fit (far from both): a dot");

    rc_saved_load(path, "cal-2");
    put_E(k_moved_near); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_WANT, "another calibration id: the saved re-centre is ignored, a dot");
    write_text(path, "id cal-1\nE R 1 2 nan\nE L 1 2 3\noff R 0 0\noff L 0 0\n");
    rc_saved_load(path, "cal-1");
    put_E(k_moved_near); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_WANT, "a damaged file: ignored, a dot");
    rc_saved_load("", "cal-1");
    put_E(k_moved_near); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_WANT, "no rcsave: nothing saved, a dot");

    write_text(path, "id cal-1\nE R 1 2 3\nE L 1 2 3\noff R 12 0\noff L 0 0\n");
    rc_saved_load(path, "cal-1");
    put_E(k_moved_near); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_WANT && !g_rc.saved.have, "rcsave with |off| > 8 deg: ignored");
    unlink(path);
}

// Fresh Eh when APPLIED after WANT waited, and WANT resolving if the fit settles back to Ecal or saved.E
static void test_want_resolves(void) {
    const double shifted[3] = {3.5, 0, 0};
    memset(&g_rc, 0, sizeof g_rc);
    save_clear();
    put_E(k_moved); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_WANT, "wait->want at 2 mm shift");
    put_E(shifted); frames(2);   // fit drifts to 3.5 mm while waiting behind a game
    ShimRcDot d1 = {2, SHIM_RC_MAGIC, g_rc.req, 1, g_t};
    g_rc_dot_map = &d1;
    frames(4);
    CHECK(g_rc.state == SHIM_RC_APPLIED && fabs(g_rc.saved.E[1][0] - (g_sn.G.e[1].Ecal[0] + 3.5)) < 1e-6 && fabs(g_rc.dE - 3.5) < 1e-5,
          "applied after WANT waited: saved.E and dE refreshed from live E (3.5 mm, not stale 2 mm)");
    g_rc_dot_map = NULL;

    // Brief wobble back to Ecal (< eval_s) does not cancel WANT; sustained settle (with a blink) resolves to NOTNEEDED
    put_E(k_other); wear(); frames(3);
    CHECK(g_rc.state == SHIM_RC_WANT, "new wear at -2 mm: WANT");
    put_E(k_near); frames(1.0);
    put_E(k_other); frames(0.5);
    CHECK(g_rc.state == SHIM_RC_WANT, "  brief 1 s dip within thr_mm: stays WANT");
    put_E(k_near); frames(1.0);
    const int blink[2] = {0, 0};
    frames_ok(0.2, blink);
    frames(1.2);
    CHECK(g_rc.state == SHIM_RC_NOTNEEDED && fabs(g_rc.dE - 0.5) < 1e-5, "  settled back to Ecal for eval_s (across blink): NOTNEEDED");

    // WANT settling onto saved.E resolves to REUSED with saved.off
    put_E(k_other); wear(); frames(3);
    put_E(shifted); frames(2.5);
    CHECK(g_rc.state == SHIM_RC_REUSED && fabs(g_rc.off[0][0] - g_rc.saved.off[0][0]) < 1e-9,
          "  settled onto saved fit while in WANT: REUSED with saved offsets");
}

// Sanity bounds on accepted dot offsets: |h|,|v| <= 8 deg and |vR - vL| <= 5 deg
static void test_offset_bounds(void) {
    GmOut save_mo[2];
    memcpy(save_mo, g_mo, sizeof g_mo);
    memset(&g_rc, 0, sizeof g_rc);
    save_clear();

    for (int e = 0; e < 2; e++) { g_mo[e].yaw = 12.0; g_mo[e].pitch = 0.0; }
    put_E(k_moved); wear(); frames(3);
    ShimRcDot d1 = {2, SHIM_RC_MAGIC, g_rc.req, 1, g_t};
    g_rc_dot_map = &d1;
    frames(7);
    CHECK(g_rc.state == SHIM_RC_FAILED && g_rc.off[0][0] == 0 && !g_rc.saved.have && !rc_save_pending(),
          "12 deg off-center steady gaze: rejected, FAILED, nothing saved");

    g_conf.rc.cap_s = 10.0f;
    put_E(k_moved); wear(); frames(3);
    d1 = (ShimRcDot){4, SHIM_RC_MAGIC, g_rc.req, 1, g_t};
    frames(3.5);
    CHECK(g_rc.state == SHIM_RC_DOT, "off-center gaze holds in DOT instead of applying");
    memcpy(g_mo, save_mo, sizeof g_mo);
    frames(4.0);
    CHECK(g_rc.state == SHIM_RC_APPLIED && fabs(g_rc.off[0][0]) < 8.0, "  looking back at dot before cap_s: APPLIED");

    g_conf.rc.cap_s = 6.0f;
    g_mo[0].yaw = 0.0; g_mo[0].pitch = 3.5;
    g_mo[1].yaw = 0.0; g_mo[1].pitch = -2.5;
    put_E(k_other); wear(); frames(3);
    d1 = (ShimRcDot){6, SHIM_RC_MAGIC, g_rc.req, 1, g_t};
    frames(7);
    CHECK(g_rc.state == SHIM_RC_FAILED && g_rc.off[0][1] == 0, "vertical eye disagreement 6 deg (> 5 deg): rejected, FAILED");

    g_rc_dot_map = NULL;
    memcpy(g_mo, save_mo, sizeof g_mo);
}

// Save generation: an APPLIED posted while the conf thread writes the previous one is saved too (not lost)
static void test_save_generation(void) {
    char sp[] = "/tmp/rc_test_XXXXXX";
    close(mkstemp(sp));
    RcSaved a = {1, {{1, 2, 3}, {4, 5, 6}}, {{0.5, 0.5}, {0.5, 0.5}}}, b = a;
    b.off[0][0] = -1.25;
    save_clear();
    rc_save_post(&a);
    const uint32_t qa = g_rc_save_seq;
    rc_save_post(&b);   // second APPLIED before the conf thread got to the first
    rc_save_flush(sp, "cal-9");
    rc_saved_load(sp, "cal-9");
    RcSaved *ns = __atomic_exchange_n(&g_rc_saved_new, NULL, __ATOMIC_ACQ_REL);
    CHECK(qa != g_rc_save_seq && !rc_save_pending() && ns && ns->have && fabs(ns->off[0][0] + 1.25) < 1e-9,
          "two APPLIED before one flush: the newer is written, nothing pending");
    free(ns);
    rc_save_post(&a);
    CHECK(rc_save_pending(), "  a later APPLIED is pending again (generation, not a flag)");
    g_rc.saved = a;
    RcSaved *old = calloc(1, sizeof *old);
    free(__atomic_exchange_n(&g_rc_saved_new, old, __ATOMIC_ACQ_REL));
    g_conf.rc.on = 0;
    rc_frame(g_t, &g_conf.rc, &g_sn, g_mo, k_ok);
    CHECK(g_rc.saved.have && g_rc.saved.off[0][0] == 0.5, "  while pending, the gate hook keeps its newer re-centre");
    g_conf.rc.on = 1;
    save_clear();
    unlink(sp);
}

static void test_capture(void) {
    unlink(SHIM_CAL_PATH);
    write_text(SHIM_CAL_REQ_PATH, "7\n");
    double now = 50;
    CHECK(cap_poll(now) == 1 && g_cap && g_st && g_st->capturing == 1 && g_cap->token == 7, "capture starts on the request file, with its token");
    GmFeat fs[2] = {{1, 2, 200.5, 210.25, 41, 220, 205, 221, 215, 10.5, -20}, {1, 0, 190, 200, 39, NAN, NAN, NAN, NAN, NAN, NAN}};
    const double tc[2] = {10.0, 10.002};
    const float op[2] = {0.72f, NAN};
    cap_pair(fs, tc, 5.0, op);
    const ShimCalFrame *c = (const ShimCalFrame *)(g_cap + 1);
    CHECK(g_cap->count == 1 && g_cap->magic == SHIM_CAL_MAGIC && c->t[0] == 15.0 && c->t[1] == 15.002, "  one pair, camera times on the app's clock");
    CHECK(c->ok[0] == 1 && c->glints[0] == 2 && c->f[0][0] == 200.5 && c->f[0][7] == 10.5 && c->f[0][8] == -20 && c->glints[1] == 0 &&
              isnan(c->f[1][3]) && fabsf(c->open[0] - 0.72f) < 1e-6f && isnan(c->open[1]),
          "  features and network openness in documented order, NaN kept");
    write_text(SHIM_CAL_REQ_PATH, "8\n");
    CHECK(cap_poll(now + 0.6) == 1 && g_cap->token == 8 && g_cap->count == 0, "a new token restarts the capture");
    unlink(SHIM_CAL_REQ_PATH);
    CHECK(cap_poll(now + 1.2) == 0 && !g_cap && g_st->capturing == 0, "request gone: stopped");
    write_text(SHIM_CAL_REQ_PATH, "");
    CHECK(cap_poll(now + 1.8) == 1 && g_cap->token == 0, "an empty request file still starts one");
    CHECK(cap_poll(now + 2.4 + SHIM_CAL_MAX_S) == 0 && g_cap_expired, "longer than SHIM_CAL_MAX_S: stopped");
    CHECK(cap_poll(now + 3.0 + SHIM_CAL_MAX_S) == 0, "  and no new capture while the old request stays");
    write_text(SHIM_CAL_REQ_PATH, "9\n");
    CHECK(cap_poll(now + 3.6 + SHIM_CAL_MAX_S) == 1 && g_cap->token == 9, "  but a new token starts one");
    unlink(SHIM_CAL_REQ_PATH);
    cap_poll(now + 4.2 + SHIM_CAL_MAX_S);
    unlink(SHIM_CAL_PATH);
}

// Fast-tier tests from here on: the snapshot's axes point forward, no pupil offsets
static void tier_snap_init(void) {
    for (int e = 0; e < 2; e++) {
        const GmEye *g = &g_sn.G.e[e];
        // Nominal forward optical axis (0, 0, -1) in head -> camera frame
        g_sn.o0[e][0] = -g->Rm[6]; g_sn.o0[e][1] = -g->Rm[7]; g_sn.o0[e][2] = -g->Rm[8];
        gm_norm(g_sn.o0[e]);
        g_sn.poff[e][0] = g_sn.poff[e][1] = 0;
    }
    g_conf.tier = k_tier_def;
    g_conf.rc = (RcCfg){1.0f, 2.0f, 6.0f, 0.5f, 0.0f, 1};
}
// Network output of both eyes looking at k_base_px + (dx, 0) px, at openness open
static void eo_base(float eo[2][NET_N], double dx, float open) {
    for (int e = 0; e < 2; e++) {
        float xy[2];
        cam_xy(&g_sn.G.e[e], k_base_px[e][0] + dx, k_base_px[e][1], xy);
        eo_set(eo[e], xy[0], xy[1], open);
    }
}
// A fast-tier test's start: no re-centre, default conf, eyes near the calibration's, both looking at k_base_px + dx
static void tier_env(float eo[2][NET_N], double dx, float open) {
    tier_reset();
    memset(&g_rc, 0, sizeof g_rc);
    g_conf.rc.on = 0;
    g_conf.tier = k_tier_def;
    put_E(k_near);
    tier_snap_write(&g_sn);
    eo_base(eo, dx, open);
}
// n fast-tier frames at 72 fps
static void run(const float *eop[2], double *tf, int n) {
    for (int i = 0; i < n; i++, *tf += 1.0 / 72) tier_frame(eop, *tf, 1);
}

// End-to-end fast-tier vergence distance under active re-centre offsets (over-converged and diverged raw rays)
static void test_vergence(void) {
    const double depth_shift[3] = {0, 0, 2.0};   // 2 mm depth shift (triggers re-centre without huge lateral offset)
    const double dpx_cases[2] = {12.0, 4.0};     // +px converges both eyes, -px diverges both eyes (depth_shift shifts centre ~+8 px)
    const char *labels[2] = {"over-converged", "diverged"};
    int both_ok = 1;
    for (int ci = 0; ci < 2; ci++) {
        tier_reset();
        memset(&g_rc, 0, sizeof g_rc);
        put_E(depth_shift);
        wear();
        tier_snap_write(&g_sn);
        float eo[2][NET_N];
        eo_base(eo, dpx_cases[ci], 0.8f);
        const float *eop[2] = {eo[0], eo[1]};
        double tf = 500.0 + 100.0 * ci;
        run(eop, &tf, 72 * 3);
        TierOut pre = {0};
        tier_out_read(&pre);
        ShimRcDot d2 = {2, SHIM_RC_MAGIC, g_rc.req, 1, tf};
        g_rc_dot_map = &d2;
        for (int i = 0; i < 72 * 4 && g_rc.state != SHIM_RC_APPLIED; i++, tf += 1.0 / 72) tier_frame(eop, tf, 1);
        run(eop, &tf, 72 * 2);   // let 0.2 s diopter EMA settle
        TierOut post = {0};
        tier_out_read(&post);
        g_rc_dot_map = NULL;   // d2 goes out of scope with this iteration
        int ok_case = g_rc.state == SHIM_RC_APPLIED && fabs(pre.dist - 2.0) > 1.0 && fabs(1.0 / post.dist - 0.5) < 0.05 &&
                      hypot(post.yaw, post.pitch) < 0.05;
        printf("  %s raw rays: dist %.2f m -> %.2f m after re-centre (off R %+.2f/%+.2f L %+.2f/%+.2f, out %.3f %.3f)\n",
               labels[ci], pre.dist, post.dist, g_rc.off[0][0], g_rc.off[0][1], g_rc.off[1][0], g_rc.off[1][1], post.yaw, post.pitch);
        both_ok &= ok_case;
    }
    CHECK(both_ok, "tier_diopters applies re-centre horizontal offsets (both over-converged and diverged)");
}

// Per-eye open_min and blink non-decay of S->lv[e] + sustained squint adaptation
static void test_open_min_lv(void) {
    float eo[2][NET_N];
    tier_env(eo, 0, 0.75f);
    g_conf.tier.open_min[0] = 0.30f; // R narrow eye
    g_conf.tier.open_min[1] = 0.50f; // L wider eye
    const float *eop[2] = {eo[0], eo[1]};
    double tf = 900.0;
    run(eop, &tf, 72);
    TierOut pre = {0};
    tier_out_read(&pre);

    // 250 ms full blink (o = 0.10): lv must stay at 0.75 (not decay)
    eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.10f;
    run(eop, &tf, 18);
    CHECK(fabs(g_ts.lv[0] - 0.75) < 1e-6 && fabs(g_ts.lv[1] - 0.75) < 1e-6, "250 ms blink does not decay baseline openness lv");

    // Half-reopened lid (0.65 < 0.75 - 0.05) with gaze moved: still held because lv didn't decay
    float shift[2];
    cam_xy(&g_sn.G.e[0], k_base_px[0][0] + 15.0, k_base_px[0][1], shift);
    eo[0][NET_PX] = shift[0];
    eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.65f;
    run(eop, &tf, 1);
    TierOut mid = {0};
    tier_out_read(&mid);
    CHECK(fabs(mid.yaw - pre.yaw) < 1e-9, "half-reopened lid (0.65 vs lv 0.75) still held");

    // Reopen to 0.75 and let after_s pass
    eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.75f;
    run(eop, &tf, 10);
    CHECK(!g_ts.holding, "fully reopened: blink hold cleared");

    // Sustained squint (0.75 -> 0.60, >= open_min): releases after short_s and lv adapts so holding clears
    eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.60f;
    run(eop, &tf, 72 * 2);
    CHECK(!g_ts.holding && g_ts.lv[0] < 0.65 && g_ts.lv[1] < 0.65, "sustained squint adapts lv after short_s and clears holding");

    // Per-eye open_min: at 0.40 both eyes differ (R >= 0.30 usable, L < 0.50 excluded)
    eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.40f;
    run(eop, &tf, 1);
    CHECK(g_ts.used[0] == 1 && g_ts.used[1] == 0, "per-eye open_min: R (0.30) open at 0.40, L (0.50) closed");
    g_conf.tier = k_tier_def;
}

// Single-eye tracking: closed-eye flicker rejection, independent open-eye blink hold, and clean reopen
static int near_out(const TierOut *a, const TierOut *b) { return hypot(a->yaw - b->yaw, a->pitch - b->pitch) < 1e-6; }
static void test_single_eye(void) {
    float eo[2][NET_N];
    tier_env(eo, 0, 0.75f);   // open_min 0.45, drop 0.05, max_s 0.5, after_s 0.045, short_s 0.1
    float base[2][2], wild[2], blinked[2];
    for (int e = 0; e < 2; e++) memcpy(base[e], &eo[e][NET_PX], sizeof base[e]);
    cam_xy(&g_sn.G.e[0], k_base_px[0][0] + 25.0, k_base_px[0][1] + 20.0, wild);      // closed R wild pupil
    cam_xy(&g_sn.G.e[1], k_base_px[1][0] + 20.0, k_base_px[1][1] + 15.0, blinked);   // open L blink-edge pupil
    const float *eop[2] = {eo[0], eo[1]};
    double tf = 1100.0;
    run(eop, &tf, 72);

    // Close R (e=0) past max_s (0.7 s) while L (e=1) stays open and tracks
    eo[0][NET_OPEN] = 0.10f;
    run(eop, &tf, 50);
    TierOut single = {0};
    tier_out_read(&single);
    CHECK(g_ts.used[1] == 1 && g_ts.used[0] == 0 && !g_ts.holding, "wink past max_s: single-eye tracking on open L");

    // 1) Closed R flickers just above open_min (0.48 < reopen_min 0.50) with wild pupil -> ignored, no jump
    eo[0][NET_PX] = wild[0]; eo[0][NET_PY] = wild[1];
    eo[0][NET_OPEN] = 0.48f;
    int flick_ok = 1;
    for (int i = 0; i < 5; i++) {
        run(eop, &tf, 1);
        TierOut cur = {0};
        tier_out_read(&cur);
        flick_ok &= g_ts.used[0] == 0 && !g_ts.holding && near_out(&cur, &single);
    }
    CHECK(flick_ok, "closed eye flicker in hysteresis band (0.48 vs 0.45): rejected, no jump");

    // 2) Closed R spikes to 0.60 (>= reopen_min, < lv - drop) for 3 frames then back to 0.10 -> rejected, lv kept
    eo[0][NET_OPEN] = 0.60f;
    int mid_ok = 1;
    for (int i = 0; i < 3; i++) {
        run(eop, &tf, 1);
        TierOut cur = {0};
        tier_out_read(&cur);
        mid_ok &= g_ts.used[0] == 0 && near_out(&cur, &single);
    }
    eo[0][NET_OPEN] = 0.10f;
    run(eop, &tf, 1);
    CHECK(mid_ok && fabs(g_ts.lv[0] - 0.75) < 1e-6, "closed eye 3-frame spike to 0.60: rejected, closed-eye lv intact");

    // 3) Closed R spikes to 0.80 (>= lv - drop) for 2 frames (< after_s) then back to 0.10 -> rejected
    eo[0][NET_OPEN] = 0.80f;
    int hi_ok = 1;
    for (int i = 0; i < 2; i++) {
        run(eop, &tf, 1);
        TierOut cur = {0};
        tier_out_read(&cur);
        hi_ok &= g_ts.used[0] == 0 && near_out(&cur, &single);
    }
    eo[0][NET_OPEN] = 0.10f;
    run(eop, &tf, 1);
    CHECK(hi_ok, "closed eye 2-frame spike to 0.80 (< after_s): rejected, no jump");

    // 4) Open L blinks while R stays closed: L gets its own drop + blink + half-reopen + after_s hold
    eo[1][NET_PX] = blinked[0]; eo[1][NET_PY] = blinked[1];
    eo[1][NET_OPEN] = 0.65f; // pre-blink drop (< 0.75 - 0.05) with wild pupil
    run(eop, &tf, 1);
    TierOut b0 = {0};
    tier_out_read(&b0);
    eo[1][NET_OPEN] = 0.10f; // closed 150 ms
    run(eop, &tf, 11);
    eo[1][NET_OPEN] = 0.65f; // half-reopened
    run(eop, &tf, 1);
    TierOut b1 = {0};
    tier_out_read(&b1);
    CHECK(g_ts.holding && near_out(&b0, &single) && near_out(&b1, &single) && fabs(g_ts.lv[1] - 0.75) < 1e-6,
          "open eye blink while other eye closed: held from first dip through reopen, lv intact");
    // Open L fully back to normal gaze & openness -> resumes single-eye tracking cleanly after after_s
    eo[1][NET_PX] = base[1][0]; eo[1][NET_PY] = base[1][1]; eo[1][NET_OPEN] = 0.75f;
    run(eop, &tf, 10);
    CHECK(!g_ts.holding && g_ts.used[1] == 1 && g_ts.used[0] == 0, "  open eye resumes cleanly after blink while R stays closed");

    // 5) Closed R genuinely reopens into a sustained squint (0.60 > short_s): clears exclusion and adapts lv
    eo[0][NET_PX] = base[0][0]; eo[0][NET_PY] = base[0][1]; eo[0][NET_OPEN] = 0.60f;
    run(eop, &tf, 20);
    CHECK(g_ts.used[0] == 1 && g_ts.used[1] == 1 && g_ts.lv[0] < 0.75,
          "closed eye reopening into sustained squint (0.60): rejoins after short_s and adapts lv");
    g_conf.tier = k_tier_def;
}

// Sets the pupils for the base gaze + (dyaw, dpitch)
static void cam_gaze(const float base[2][2], double dyaw, double dpitch, float eo[2][NET_N]) {
    for (int e = 0; e < 2; e++) {
        GmOut o, q;
        float *x = eo[e];
        memcpy(&x[NET_PX], base[e], sizeof base[e]);
        tier_eye_gaze(&g_sn, e, x, &o);
        const double ty = o.yaw + dyaw, tp = o.pitch + dpitch;
        for (int it = 0; it < 12; it++) {   // Newton with a numeric Jacobian
            const float h = 1e-3f, p0 = x[NET_PX], p1 = x[NET_PY];
            double J[2][2];
            tier_eye_gaze(&g_sn, e, x, &o);
            for (int k = 0; k < 2; k++) {
                x[NET_PX + k] += h;
                tier_eye_gaze(&g_sn, e, x, &q);
                x[NET_PX] = p0; x[NET_PY] = p1;
                J[0][k] = (q.yaw - o.yaw) / h; J[1][k] = (q.pitch - o.pitch) / h;
            }
            const double det = J[0][0] * J[1][1] - J[0][1] * J[1][0], ry = ty - o.yaw, rp = tp - o.pitch;
            x[NET_PX] = p0 + (float)((J[1][1] * ry - J[0][1] * rp) / det);
            x[NET_PY] = p1 + (float)((J[0][0] * rp - J[1][0] * ry) / det);
        }
    }
}
typedef struct { int n; TierOut pre, o; double lv, dio; } Early;   // n: frames after reopening until the output moved
// Both eyes closed for 11 frames (150 ms), reopening at openness `open` with the gaze moved
static Early early_blink(const char *conf, double dyaw, double dpitch, float open) {
    float eo[2][NET_N], base[2][2], om[2] = {0, 0};
    tier_env(eo, 0, 0.75f);
    if (conf) CHECK(tier_parse(conf, &g_conf.tier, om) == 1, "  conf: %s", conf);
    for (int e = 0; e < 2; e++) memcpy(base[e], &eo[e][NET_PX], sizeof base[e]);
    const float *eop[2] = {eo[0], eo[1]};
    double tf = 1200.0;
    run(eop, &tf, 72);
    Early r = {0};
    tier_out_read(&r.pre);
    eo[0][NET_OPEN] = 0.10f;
    eo[1][NET_OPEN] = 0.10f;
    run(eop, &tf, 11);
    r.lv = g_ts.lv[0]; r.dio = g_ts.dio;
    cam_gaze(base, dyaw, dpitch, eo);
    eo[0][NET_OPEN] = eo[1][NET_OPEN] = open;
    for (r.n = 0; r.n < 40; r.n++) {
        run(eop, &tf, 1);
        tier_out_read(&r.o);
        if (!near_out(&r.o, &r.pre)) break;
    }
    r.lv -= g_ts.lv[0]; r.dio -= g_ts.dio;
    return r;
}
static void test_early_release(void) {
    const char *const off = "early 180 0";
    static const struct { double yaw, pitch; } k_move[] = {{13, 0}, {-13, 0}, {0, 13}, {0, -13}};
    Early r;
    for (int k = 0; k < 4; k++) {   // lid 0.15 below its level: the limit is 4 + 40 * 0.15 = 10 deg
        r = early_blink(NULL, k_move[k].yaw, k_move[k].pitch, 0.60f);
        CHECK(r.n == 0 && hypot(r.o.yaw - r.pre.yaw - k_move[k].yaw, r.o.pitch - r.pre.pitch - k_move[k].pitch) < 1.5 && g_ts.holding,
              "blink + move %+.0f / %+.0f deg: live gaze on the 1st open frame (%d)", k_move[k].yaw, k_move[k].pitch, r.n);
        CHECK(r.lv == 0 && r.dio == 0 && !g_ts.used[0], "  openness baseline, distance and eye use still on the normal hold");
    }
    const Early slow = early_blink(off, 13, 0, 0.60f), still = early_blink(NULL, 2, 0, 0.60f), pulled = early_blink(NULL, 0, -8, 0.60f);
    CHECK(slow.n >= 4 && still.n == slow.n && pulled.n == slow.n, "switched off, a 2 deg move, or 8 deg down with a low lid: the normal hold (%d, %d, %d)",
          slow.n, still.n, pulled.n);
    const Early up6 = early_blink(NULL, 0, 6, 0.60f), side8 = early_blink(NULL, 8, 0, 0.60f);
    CHECK(up6.n == 0 && side8.n == 0, "6 deg up or 8 deg sideways with a low lid: released on 1st open frame (%d, %d)", up6.n, side8.n);
    const Early low_mv = early_blink(NULL, 0, -20, 0.47f), low_pull = early_blink(NULL, 0, -12, 0.47f);
    CHECK(low_mv.n == 0 && low_pull.n > 0, "reopening at open_min (0.47 < reopen_min 0.50): 20 deg down released (%d), 12 deg lid pull held (%d)",
          low_mv.n, low_pull.n);
    r = early_blink(NULL, 0, -8, 0.75f);
    CHECK(r.n == 0, "8 deg down with the lid fully open: released (%d)", r.n);
    {
        float eo2[2][NET_N], b2[2][2];
        tier_env(eo2, 0, 0.75f);
        for (int e = 0; e < 2; e++) memcpy(b2[e], &eo2[e][NET_PX], sizeof b2[e]);
        const float *eop2[2] = {eo2[0], eo2[1]};
        double t2 = 1260.0;
        run(eop2, &t2, 72);
        TierOut p2 = {0}, q2 = {0};
        tier_out_read(&p2);
        eo2[0][NET_OPEN] = eo2[1][NET_OPEN] = 0.10f;
        run(eop2, &t2, 42);   // 0.58 s > max_s (0.5 s), < TIER_CLOSED_MAX_S (1.0 s)
        cam_gaze(b2, 0, 15, eo2);
        eo2[0][NET_OPEN] = eo2[1][NET_OPEN] = 0.60f;
        run(eop2, &t2, 1);
        tier_out_read(&q2);
        CHECK(!g_ts.holding && fabs(q2.pitch - p2.pitch - 15) < 1.5, "double-eye closure past max_s (0.58 s): released on 1st open frame (%+.1f deg)",
              q2.pitch - p2.pitch);
    }
    g_conf.tier = k_tier_def;

    // The pull of a reopening lid on a still blink (as recorded: weaker as the lid opens) never reaches the output
    float eo[2][NET_N], base[2][2];
    tier_env(eo, 0, 0.75f);
    for (int e = 0; e < 2; e++) memcpy(base[e], &eo[e][NET_PX], sizeof base[e]);
    const float *eop[2] = {eo[0], eo[1]};
    static const struct { double pitch; float open; } k_pull[] = {{-12, 0.51f}, {-8, 0.58f}, {-5, 0.64f}, {-2, 0.68f}};
    double tf = 1300.0, worst = 0;
    TierOut pre = {0}, o = {0};
    run(eop, &tf, 72);
    tier_out_read(&pre);
    for (int i = 0; i < 40; i++) {
        eo[0][NET_OPEN] = eo[1][NET_OPEN] = i < 11 ? 0.10f : i < 15 ? k_pull[i - 11].open : 0.70f;
        cam_gaze(base, 0, i < 11 ? -15 : i < 15 ? k_pull[i - 11].pitch : 0, eo);
        run(eop, &tf, 1);
        tier_out_read(&o);
        worst = fmax(worst, hypot(o.yaw - pre.yaw, o.pitch - pre.pitch));
    }
    CHECK(worst < 0.01, "still blink with the lid pulling the gaze down: output steady (%.3f deg)", worst);

    r = early_blink(NULL, 13, 0, 0.60f);
    tf = g_ts.t + 1 / 72.0;
    for (int e = 0; e < 2; e++) { memcpy(&eo[e][NET_PX], base[e], sizeof base[e]); eo[e][NET_OPEN] = 0.10f; }
    run(eop, &tf, 5);
    tier_out_read(&o);
    CHECK(g_ts.holding && !g_ts.early && near_out(&o, &r.o), "closed again after an early release: the new gaze held");

    // Flicker just above open_min (0.48 < reopen_min 0.50) with a wild pupil
    tier_env(eo, 0, 0.75f);
    tf = 1400.0;
    run(eop, &tf, 72);
    tier_out_read(&pre);
    const double t_closed = tf;
    int flick_ok = 1;
    for (int k = 0; k < 4; k++) {
        eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.10f;
        run(eop, &tf, 25);
        tier_out_read(&o);
        flick_ok &= near_out(&o, &pre);
        cam_gaze(base, 12, 8, eo);
        eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.48f;
        run(eop, &tf, 1);
    }
    eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.10f;
    run(eop, &tf, 25);
    tier_out_read(&o);
    CHECK(flick_ok && near_out(&o, &pre), "closed lids flickering open for a frame: the gaze from before the closure held");
    CHECK(o.t - t_closed <= TIER_CLOSED_MAX_S + 0.02, "  and not renewed past the cap (last output %.2f s after closing)", o.t - t_closed);

    r = early_blink(NULL, 13, 0, 0.60f);
    cam_gaze(base, 14, 0, eo);
    eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.60f;
    tf = g_ts.t + 1 / 72.0;
    run(eop, &tf, 1);
    tier_out_read(&o);
    CHECK(g_ts.holding && fabs(o.yaw - r.o.yaw - 1) < 0.2, "1 deg more on the next frame of the hold: followed (%+.2f deg)", o.yaw - r.o.yaw);

    tier_env(eo, 0, 0.75f);
    tf = 1350.0;
    run(eop, &tf, 72);
    eo[0][NET_OPEN] = 0.10f;
    run(eop, &tf, 11);
    cam_gaze(base, 10, 0, eo);
    eo[0][NET_OPEN] = 0.75f;
    run(eop, &tf, 2);
    const int released = g_ts.early;
    eo[1][NET_OPEN] = 0.60f;
    while (g_ts.eg[0].holding) run(eop, &tf, 1);
    cam_gaze(base, 10, -8, eo);
    tier_out_read(&pre);
    run(eop, &tf, 2);
    tier_out_read(&o);
    CHECK(released && g_ts.holding && g_ts.early && !near_out(&o, &pre), "blink of one eye released, then only the other lid's dip: stays live");

    // Half blink: a lid dip without a closure; the limit is 10 deg here too
    static const struct { double yaw, pitch; int freed; } k_dip[] = {{13, 0, 1}, {0, -13, 1}, {0, -8, 0}, {2, 0, 0}};
    for (int k = 0; k < 4; k++) {
        tier_env(eo, 0, 0.75f);
        tf = 1400.0 + 30 * k;
        run(eop, &tf, 72);
        tier_out_read(&pre);
        cam_gaze(base, k_dip[k].yaw, k_dip[k].pitch, eo);
        eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.60f;
        run(eop, &tf, k_dip[k].freed ? 1 : 5);
        tier_out_read(&o);
        CHECK(g_ts.holding && near_out(&o, &pre) == !k_dip[k].freed, "half blink, move %+.0f / %+.0f deg: %s", k_dip[k].yaw, k_dip[k].pitch,
              k_dip[k].freed ? "released at once" : "held");
    }

    for (int off_ = 0; off_ < 2; off_++) {
        tier_env(eo, 0, 0.75f);
        if (off_) tier_parse(off, &g_conf.tier, (float[2]){0, 0});
        tf = 1560.0 + 20 * off_;
        run(eop, &tf, 72);
        tier_out_read(&pre);
        cam_gaze(base, 0, -13, eo);
        eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.60f;
        run(eop, &tf, 6);
        tier_out_read(&o);
        const int live = !near_out(&o, &pre);
        eo[0][NET_OPEN] = eo[1][NET_OPEN] = 0.10f;
        run(eop, &tf, 3);
        tier_out_read(&o);
        CHECK(live == !off_ && near_out(&o, &pre), "slowly closing lid%s: %s, then closed: gaze from before held", off_ ? ", early off" : "", live ? "released" : "held");
    }

    double yaw[2][30];
    for (int k = 0; k < 2; k++) {
        float om[2] = {0, 0};
        tier_env(eo, 0, 0.75f);
        if (k) tier_parse(off, &g_conf.tier, om);
        tf = 1500.0;
        run(eop, &tf, 72);
        eo[0][NET_OPEN] = 0.10f;
        run(eop, &tf, 60);
        cam_gaze(base, 13, 0, eo);
        for (int i = 0; i < 30; i++) {
            eo[0][NET_OPEN] = 0.70f;
            eo[1][NET_OPEN] = i < 6 ? 0.60f : 0.75f;   // the open eye dips along
            run(eop, &tf, 1);
            tier_out_read(&o);
            yaw[k][i] = o.yaw;
        }
    }
    CHECK(!memcmp(yaw[0], yaw[1], sizeof yaw[0]), "end of a wink past max_s: same output as without early release");
    g_conf.tier = k_tier_def;
}

// Both eyes excluded: closed lids keep the pre-closure gaze for at most TIER_CLOSED_MAX_S, then Valve's record;
// the same bound ends a tracking loss with the eyes open (NaN pupils: lifted or slipped headset).
static void test_both_excluded(void) {
    for (int kind = 0; kind < 2; kind++) {
        float eo[2][NET_N];
        tier_env(eo, 0, 0.75f);
        const float *eop[2] = {eo[0], eo[1]};
        double tf = 1300.0 + 10 * kind;
        run(eop, &tf, 72);
        TierOut pre = {0};
        tier_out_read(&pre);
        for (int e = 0; e < 2; e++) {
            if (kind == 0) eo[e][NET_OPEN] = 0.05f;               // both lids closed
            else eo[e][NET_PX] = eo[e][NET_PY] = NAN;             // tracking lost, eyes open
        }
        const double t0 = tf;
        int held = 1, aged = 1, n_held = 0, n_aged = 0;
        for (int i = 0; i < 72 * 2; i++, tf += 1.0 / 72) {
            tier_frame(eop, tf, 1);
            TierOut o = {0};
            tier_out_read(&o);
            const int pub = tier_publish(g_rec, tf, &g_conf);
            const double dt = tf - t0;
            if (dt > g_conf.tier.max_s + 0.05 && dt < TIER_CLOSED_MAX_S - 0.02) {   // past the blink hold, inside the bound
                held &= pub && o.t == tf && o.yaw == pre.yaw && o.pitch == pre.pitch;
                n_held++;
            }
            if (dt > TIER_CLOSED_MAX_S + 0.25 + 0.02) { aged &= !pub; n_aged++; }
        }
        if (kind == 0) {
            CHECK(held && n_held > 10, "both eyes closed past max_s: the pre-closure gaze is still published");
            CHECK(aged && n_aged > 10, "  closed longer than TIER_CLOSED_MAX_S: aged out to Valve's record");
        } else {
            CHECK(held && n_held > 10 && aged && n_aged > 10,
                  "tracking lost with the eyes open: held at most TIER_CLOSED_MAX_S, then Valve's record (no frozen gaze)");
        }
    }
}

// Long closure, eyes move behind the lids, then reopen: the pre-closure gaze must never come back (no re-armed hold
// on reopening), and the next published gaze is the new eye position's.
static void test_long_closure(void) {
    const double dpx = 25.0;
    TierOut ref = {0};
    float eo[2][NET_N];
    const float *eop[2] = {eo[0], eo[1]};
    for (int pass = 0; pass < 2; pass++) {   // pass 0: reference gaze at the moved position
        tier_env(eo, pass ? 0 : dpx, 0.75f);
        double tf = 1500.0 + 10 * pass;
        run(eop, &tf, 72);
        if (pass == 0) {
            tier_out_read(&ref);
            continue;
        }
        TierOut pre = {0};
        tier_out_read(&pre);
        eo_base(eo, dpx, 0.05f);
        run(eop, &tf, 72 * 5);
        int stale = 0, n_pub = 0;
        TierOut last = {0};
        for (int e = 0; e < 2; e++) eo[e][NET_OPEN] = 0.75f;
        for (int i = 0; i < 72; i++, tf += 1.0 / 72) {
            tier_frame(eop, tf, 1);
            TierOut o = {0};
            tier_out_read(&o);
            if (!tier_publish(g_rec, tf, &g_conf)) continue;
            n_pub++;
            stale |= o.yaw == pre.yaw && o.pitch == pre.pitch;
            last = o;
        }
        const double moved_deg = hypot(ref.yaw - pre.yaw, ref.pitch - pre.pitch);
        CHECK(moved_deg > 1.0 && !stale, "5 s closure, eyes moved behind the lids: pre-closure gaze never republished after reopening");
        CHECK(n_pub > 36 && hypot(last.yaw - ref.yaw, last.pitch - ref.pitch) < 0.05 * moved_deg,
              "  reopened: publishes the new eye position's gaze");
    }
    g_conf.tier = k_tier_def;
}

// Forehead-lift tests: 1 s of good gaze at k_base_px, then pupils of one of three kinds, counters snapshot taken after
// the good second
enum { PUP_BASE, PUP_LIFT, PUP_GONE };   // lift: accepted by the solve but implausible; gone: rejected by the solve
typedef struct {
    float eo[2][NET_N];
    const float *eop[2];
    float pup[3][2][2];
    TierOut pre;
    uint64_t tn0[SHIM_TIER_N], en0[2][SHIM_EYE_N], pn0[SHIM_PUB_N];
    double tf;
} Lift;
static void lift_pup(Lift *L, int s) {
    for (int e = 0; e < 2; e++) { L->eo[e][NET_PX] = L->pup[s][e][0]; L->eo[e][NET_PY] = L->pup[s][e][1]; }
}
static void lift_setup(Lift *L, int n) {
    const double lift_px[2][2] = {{35, 70}, {30, 60}}, gone_dy = 150;   // offsets from k_base_px
    tier_env(L->eo, 0, 0.75f);
    L->eop[0] = L->eo[0];
    L->eop[1] = L->eo[1];
    L->tf = 1600.0 + 20 * n;
    for (int s = 0; s < 3; s++)
        for (int e = 0; e < 2; e++) {
            const double dx = s == PUP_LIFT ? lift_px[e][0] : 0, dy = s == PUP_LIFT ? lift_px[e][1] : s == PUP_GONE ? gone_dy : 0;
            cam_xy(&g_sn.G.e[e], k_base_px[e][0] + dx, k_base_px[e][1] + dy, L->pup[s][e]);
        }
    run(L->eop, &L->tf, 72);
    tier_out_read(&L->pre);
    memcpy(L->tn0, g_tier_n, sizeof L->tn0);
    memcpy(L->en0, g_eye_n, sizeof L->en0);
    memcpy(L->pn0, g_pub_n, sizeof L->pn0);
}
static uint64_t d_tier(const Lift *L, int k) { return g_tier_n[k] - L->tn0[k]; }
static uint64_t d_eye(const Lift *L, int e, int k) { return g_eye_n[e][k] - L->en0[e][k]; }
static uint64_t d_pub(const Lift *L, int k) { return g_pub_n[k] - L->pn0[k]; }
static int is_pre(const Lift *L, const TierOut *o) { return o->yaw == L->pre.yaw && o->pitch == L->pre.pitch; }

// A forehead lift recorded 2026-12-03 on 0.5.11: 3 frames of pupils the solve accepts as about -88 deg, then pupils it
// rejects, openness flickering across lv - drop (R 0.51-0.68, L 0.70-0.93).
static void test_lift_replay(void) {
    static Lift L;
    lift_setup(&L, 0);
    GmOut mo;
    int implausible = 1;
    for (int e = 0; e < 2; e++) {
        float *x = L.eo[e];
        x[NET_PX] = L.pup[PUP_LIFT][e][0]; x[NET_PY] = L.pup[PUP_LIFT][e][1];
        implausible &= tier_eye_gaze(&g_sn, e, x, &mo) && mo.pitch < -80;
        x[NET_PX] = L.pup[PUP_GONE][e][0]; x[NET_PY] = L.pup[PUP_GONE][e][1];
        implausible &= !tier_eye_gaze(&g_sn, e, x, &mo);
    }
    CHECK(implausible, "lift replay: the lift pupils solve to below -80 deg, the later ones fail");
    const double t0 = L.tf;
    int bad = 0, late = 0, n_pre = 0;
    uint32_t r = 12345;
    for (int i = 0; i < 72 * 8; i++, L.tf += 1.0 / 72) {
        if (i < 3) {
            lift_pup(&L, PUP_LIFT);
        } else {
            lift_pup(&L, PUP_GONE);
            r = r * 1103515245u + 12345u;
            L.eo[0][NET_OPEN] = 0.51f + 0.17f * (float)((r >> 8) % 1000) / 1000.0f;   // model order [0] R
            r = r * 1103515245u + 12345u;
            L.eo[1][NET_OPEN] = 0.70f + 0.23f * (float)((r >> 8) % 1000) / 1000.0f;
        }
        tier_frame(L.eop, L.tf, 1);
        for (int k = 0; k < 4; k++) {   // publish thread at several times the camera rate
            const double tp = L.tf + k / (4.0 * 72);
            TierOut o = {0};
            tier_out_read(&o);
            if (!tier_publish(g_rec, tp, &g_conf)) continue;
            n_pre += is_pre(&L, &o);
            bad |= !(fabs(o.yaw) <= TIER_GAZE_MAX_DEG && fabs(o.pitch) <= TIER_GAZE_MAX_DEG);
            late |= tp - t0 > 0.6;
        }
    }
    CHECK(!bad, "  no gaze beyond +-TIER_GAZE_MAX_DEG published");
    CHECK(n_pre > 0, "  the lift's gaze never replaces the last good one: the first hold holds the pre-lift gaze");
    CHECK(!late, "  holds do not re-arm on each openness flicker: Valve's record after 0.6 s");
    CHECK(d_eye(&L, 0, SHIM_EYE_LIMIT) == 3 && d_eye(&L, 1, SHIM_EYE_LIMIT) == 3 && d_eye(&L, 0, SHIM_EYE_SOLVE) > 0 &&
              d_tier(&L, SHIM_TIER_DEAD) > 0 && d_tier(&L, SHIM_TIER_FRESH) == 0 && d_tier(&L, SHIM_TIER_HELD) == 0 &&
              d_pub(&L, SHIM_PUB_OLD) > 0 && d_pub(&L, SHIM_PUB_LIMIT) == 0,
          "  counted: 3 frames beyond the limit per eye, solve rejections, no hold (every re-arm blocked), Valve's record (too old)");
}

// Dropped-but-open phase outlasts short_s, so the hold breaks before the lid closes and re-arms
static void test_slow_blink(void) {
    static Lift L;
    lift_setup(&L, 1);
    const double t0 = L.tf;
    int held = 1, n_held = 0;
    for (int i = 0; i < 72 * 0.7; i++, L.tf += 1.0 / 72) {
        const double dt = L.tf - t0;
        lift_pup(&L, PUP_GONE);
        L.eo[0][NET_OPEN] = L.eo[1][NET_OPEN] = dt < 0.2 ? 0.6f : 0.05f;
        tier_frame(L.eop, L.tf, 1);
        TierOut o = {0};
        tier_out_read(&o);
        const int pub = tier_publish(g_rec, L.tf, &g_conf);
        if (dt > 0.3) {
            held &= pub && o.t == L.tf && is_pre(&L, &o);
            n_held++;
        }
    }
    CHECK(held && n_held > 20, "slow blink (open-but-dropped > short_s, then closed): pre-blink gaze held");
    CHECK(d_eye(&L, 0, SHIM_EYE_EXCL) > 0 && d_eye(&L, 1, SHIM_EYE_EXCL) > 0 && d_eye(&L, 0, SHIM_EYE_NOPUPIL) == 0 &&
              d_tier(&L, SHIM_TIER_HELD) > 20 && d_tier(&L, SHIM_TIER_CAP) == 0,
          "  counted: closed with a pupil (excluded), held, not capped");
}

// Each NaN phase re-arms a hold (!raw_open counts as a closing lid); only the episode cap ends it
static void test_pupil_flicker(void) {
    static Lift L;
    lift_setup(&L, 2);
    const double t0 = L.tf;
    int late = 0;
    for (int i = 0; i < 72 * 4; i++, L.tf += 1.0 / 72) {
        const double dt = L.tf - t0;
        lift_pup(&L, PUP_GONE);
        if ((int)(dt / 0.2) % 2 == 0)
            for (int e = 0; e < 2; e++) L.eo[e][NET_PX] = L.eo[e][NET_PY] = NAN;
        L.eo[0][NET_OPEN] = L.eo[1][NET_OPEN] = 0.75f;
        tier_frame(L.eop, L.tf, 1);
        late |= tier_publish(g_rec, L.tf, &g_conf) && dt > TIER_CLOSED_MAX_S + 0.25 + 0.02;
    }
    CHECK(!late, "pupil lost and found again without a gaze, repeatedly: held at most TIER_CLOSED_MAX_S");
    CHECK(d_eye(&L, 0, SHIM_EYE_NOPUPIL) > d_eye(&L, 0, SHIM_EYE_EXCL) && d_eye(&L, 1, SHIM_EYE_NOPUPIL) > d_eye(&L, 1, SHIM_EYE_EXCL) &&
              d_tier(&L, SHIM_TIER_HELD) > 0 && d_tier(&L, SHIM_TIER_CAP) > 0,
          "  counted: mostly no pupil (excluded only in the reopen settles), held, then past the cap");
}

static void test_solve_fail_blink(void) {
    static Lift L;
    lift_setup(&L, 3);
    const double t0 = L.tf;
    int stale = 0;
    for (int i = 0; i < 72 * 2.5; i++, L.tf += 1.0 / 72) {
        const double dt = L.tf - t0;
        lift_pup(&L, PUP_GONE);
        L.eo[0][NET_OPEN] = L.eo[1][NET_OPEN] = dt > 2.0 && dt < 2.3 ? 0.05f : 0.75f;
        tier_frame(L.eop, L.tf, 1);
        stale |= tier_publish(g_rec, L.tf, &g_conf) && dt > 2.0;
    }
    CHECK(!stale, "solve failing 2 s with the eyes open, then a blink: the 2 s old gaze is not held");
}

// The same loss, then a one-frame flicker of the lids and a gaze elsewhere: no hold is running that could end early
static void test_solve_fail_flicker(void) {
    static Lift L;
    lift_setup(&L, 6);
    float base[2][2];
    for (int e = 0; e < 2; e++) memcpy(base[e], &L.eo[e][NET_PX], sizeof base[e]);
    for (int i = 0; i < 72 * 1.5; i++, L.tf += 1.0 / 72) {
        lift_pup(&L, PUP_GONE);
        L.eo[0][NET_OPEN] = L.eo[1][NET_OPEN] = 0.75f;
        tier_frame(L.eop, L.tf, 1);
    }
    L.eo[0][NET_OPEN] = L.eo[1][NET_OPEN] = 0.10f;
    run(L.eop, &L.tf, 1);
    cam_gaze(base, 13, 0, L.eo);
    L.eo[0][NET_OPEN] = L.eo[1][NET_OPEN] = 0.60f;
    const double fresh_t = g_ts.fresh_t;
    run(L.eop, &L.tf, 3);
    CHECK(g_ts.holding && g_ts.fresh_t == fresh_t, "solve failing 1.5 s, then a lid flicker: no early release");
}

// One eye's pupil lost after a frame without gaze or hold: a closing lid in either eye re-arms
static void test_one_pupil_lost(void) {
    static Lift L;
    lift_setup(&L, 4);
    const double t0 = L.tf;
    int n_held = 0;
    for (int i = 0; i < 72 * 0.5; i++, L.tf += 1.0 / 72) {
        const double dt = L.tf - t0;
        lift_pup(&L, PUP_GONE);
        if (dt > 0.2) L.eo[0][NET_PX] = L.eo[0][NET_PY] = NAN;
        L.eo[0][NET_OPEN] = L.eo[1][NET_OPEN] = 0.75f;
        tier_frame(L.eop, L.tf, 1);
        TierOut o = {0};
        tier_out_read(&o);
        n_held += dt > 0.2 && tier_publish(g_rec, L.tf, &g_conf) && o.t == L.tf && is_pre(&L, &o);
    }
    CHECK(n_held > 10 && d_tier(&L, SHIM_TIER_NONE) > 0, "solve failing 0.2 s, then one eye's pupil lost: hold re-armed, pre gaze held");
}

// Pupils far to the side: |yaw| beyond the limit with pitch inside it (the lift only exceeds in pitch)
static void test_side_pupils(void) {
    static Lift L;
    lift_setup(&L, 5);
    int side_ok = 1;
    float side[2][2];
    for (int e = 0; e < 2; e++) {
        int found = 0;
        for (int kx = -30; kx <= 30 && !found; kx++)
            for (int ky = -20; ky <= 20 && !found; ky++) {
                float q[NET_N], xy[2];
                cam_xy(&g_sn.G.e[e], k_base_px[e][0] + 5.0 * kx, k_base_px[e][1] + 5.0 * ky, xy);
                eo_set(q, xy[0], xy[1], 0.75f);
                GmOut mo;
                if (tier_eye_gaze(&g_sn, e, q, &mo) && fabs(mo.yaw) > TIER_GAZE_MAX_DEG && fabs(mo.pitch) <= TIER_GAZE_MAX_DEG) {
                    memcpy(side[e], xy, sizeof xy);
                    found = 1;
                }
            }
        side_ok &= found;
    }
    CHECK(side_ok, "side pupils that solve beyond +-TIER_GAZE_MAX_DEG in yaw only found for both eyes");
    int bad = 0;
    for (int i = 0; i < 10 && side_ok; i++, L.tf += 1.0 / 72) {
        for (int e = 0; e < 2; e++) { L.eo[e][NET_PX] = side[e][0]; L.eo[e][NET_PY] = side[e][1]; }
        tier_frame(L.eop, L.tf, 1);
        TierOut o = {0};
        tier_out_read(&o);
        bad |= tier_publish(g_rec, L.tf, &g_conf) && !(fabs(o.yaw) <= TIER_GAZE_MAX_DEG);
    }
    CHECK(side_ok && !bad && d_eye(&L, 0, SHIM_EYE_LIMIT) == 10 && d_eye(&L, 1, SHIM_EYE_LIMIT) == 10 && d_tier(&L, SHIM_TIER_FRESH) == 0,
          "  yaw beyond the limit, pitch inside: rejected per eye, never published");
}

// Per-eye gaze inside the limit, the re-centre offset taking the combined gaze past it: not fresh, nothing to refuse
static void test_offset_beyond_limit(void) {
    static Lift L;
    lift_setup(&L, 6);
    float edge[2][2];
    int edge_ok = 1;
    for (int e = 0; e < 2; e++) {
        int found = 0;
        for (int kx = -30; kx <= 30 && !found; kx++)
            for (int ky = -20; ky <= 20 && !found; ky++) {
                float q[NET_N], xy[2];
                cam_xy(&g_sn.G.e[e], k_base_px[e][0] + 5.0 * kx, k_base_px[e][1] + 5.0 * ky, xy);
                eo_set(q, xy[0], xy[1], 0.75f);
                GmOut mo;
                if (tier_eye_gaze(&g_sn, e, q, &mo) && mo.yaw > 45 && mo.yaw < TIER_GAZE_MAX_DEG - 3 && fabs(mo.pitch) < 20) {
                    memcpy(edge[e], xy, sizeof xy);
                    found = 1;
                }
            }
        edge_ok &= found;
    }
    CHECK(edge_ok, "pupils that solve to 45-57 deg yaw found for both eyes");
    double off0[2][2];
    memcpy(off0, g_rc.off, sizeof off0);
    g_rc.off[0][0] = g_rc.off[1][0] = -20;   // the published gaze is the eyes' minus the offset: 65 deg and more
    int pub = 0;
    for (int i = 0; i < 10 && edge_ok; i++, L.tf += 1.0 / 72) {
        for (int e = 0; e < 2; e++) { L.eo[e][NET_PX] = edge[e][0]; L.eo[e][NET_PY] = edge[e][1]; }
        tier_frame(L.eop, L.tf, 1);
        pub += tier_publish(g_rec, L.tf, &g_conf);
    }
    memcpy(g_rc.off, off0, sizeof off0);
    CHECK(edge_ok && d_eye(&L, 0, SHIM_EYE_USED) == 10 && d_eye(&L, 1, SHIM_EYE_USED) == 10 && d_tier(&L, SHIM_TIER_FRESH) == 0 &&
              d_pub(&L, SHIM_PUB_LIMIT) == 0,
          "  both eyes used, combined gaze past the limit: no fresh frame, nothing refused as LIMIT (%d published: the last gaze)", pub);
}

static void test_publish_guards(void) {
    tier_reset();
    const TierOut bad[] = {{1700.0, 0, -88, 2.0}, {1700.0, 88, 0, 2.0}, {1700.0, 0, 0, 50.0}}, ok_out = {1700.0, 10, -30, 2.0};
    uint64_t pn0[SHIM_PUB_N];
    memcpy(pn0, g_pub_n, sizeof pn0);
    int refused = 1;
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        seq_write(&g_tier_out.seq, &g_tier_out.v, &bad[i], sizeof bad[i]);
        refused &= !tier_publish(g_rec, 1700.01, &g_conf);
    }
    seq_write(&g_tier_out.seq, &g_tier_out.v, &ok_out, sizeof ok_out);
    CHECK(refused && tier_publish(g_rec, 1700.01, &g_conf), "publish: gaze beyond +-TIER_GAZE_MAX_DEG in pitch or yaw, or 50 m away, refused (Valve's record)");
    CHECK(g_pub_n[SHIM_PUB_LIMIT] - pn0[SHIM_PUB_LIMIT] == 2 && g_pub_n[SHIM_PUB_DIST] - pn0[SHIM_PUB_DIST] == 1 &&
              g_pub_n[SHIM_PUB_OURS] - pn0[SHIM_PUB_OURS] == 1 && g_pub_n[SHIM_PUB_OLD] == pn0[SHIM_PUB_OLD],
          "  counted: 2 beyond the limit, 1 distance, 1 ours");
    const uint32_t q0 = __atomic_load_n(&g_tier_out.seq, __ATOMIC_ACQUIRE);
    tier_reset();
    const uint32_t q1 = __atomic_load_n(&g_tier_out.seq, __ATOMIC_ACQUIRE);
    CHECK(q1 > q0 && !(q1 & 1) && !tier_publish(g_rec, 1400.0, &g_conf), "tier_reset: sequence keeps increasing, nothing published");
    g_conf.tier = k_tier_def;
}

// gm_frame cornea-solve & Ei outlier guards
static void test_gm_frame_guards(void) {
    static GmState st;
    memset(&st, 0, sizeof st);
    GmOut out;
    for (int i = 0; i < 6; i++) gm_frame(&g_sn.G, 0, &st, &k_good_f, 1.0 + 0.1 * i, &out);
    CHECK(st.n == 6 && out.good_glints == 1 && out.ok == 1, "gm_frame accepts valid 2-glint frames into ring");

    // Stray glint (high cornea-solve residual > 2.5 mm): rejected from ring, gaze still solves from window
    GmFeat stray = k_good_f;
    stray.gux += 35.0; stray.guy -= 25.0;
    gm_frame(&g_sn.G, 0, &st, &stray, 2.0, &out);
    CHECK(st.n == 6 && out.good_glints == 0 && out.ok == 1, "gm_frame rejects stray-glint high cornea residual without polluting ring");

    // Non-positive or tiny glint spacing (|c| > 80 mm) and NaN guy: rejected
    GmFeat bad_sp = k_good_f;
    bad_sp.spacing = 0.0;
    gm_frame(&g_sn.G, 0, &st, &bad_sp, 2.1, &out);
    int r0 = st.n == 6 && out.good_glints == 0;
    bad_sp.spacing = 0.5;   // d0 > 600 mm -> |c| > 80 mm
    gm_frame(&g_sn.G, 0, &st, &bad_sp, 2.2, &out);
    int r1 = st.n == 6 && out.good_glints == 0;
    GmFeat bad_nan = k_good_f;
    bad_nan.guy = NAN;
    gm_frame(&g_sn.G, 0, &st, &bad_nan, 2.3, &out);
    int r2 = st.n == 6 && out.good_glints == 0;
    CHECK(r0 && r1 && r2, "gm_frame rejects zero/unphysical spacing and NaN glint y");

    // Non-finite / huge debias producing |Ei| > 120 mm or NaN Ei: rejected
    GmConf Gbad = g_sn.G;
    Gbad.e[0].B[0] = 500.0; Gbad.e[0].mu[0] = 0.0;
    gm_frame(&Gbad, 0, &st, &k_good_f, 2.4, &out);
    int r3 = st.n == 6 && out.good_glints == 0;
    Gbad.e[0].B[0] = NAN;
    gm_frame(&Gbad, 0, &st, &k_good_f, 2.5, &out);
    int r4 = st.n == 6 && out.good_glints == 0;
    CHECK(r3 && r4, "gm_frame rejects huge (|Ei| > 120 mm) and NaN Ei");
}

// One-eye mode: the re-centre runs on the tracked eye alone, and its offsets end with the mode
static void test_one_eye(void) {
    const double depth_shift[3] = {0, 0, 2.0};   // as in test_vergence: past the threshold, offset within RC_MAX_OFF
    for (int e = 0; e < 2; e++) {
        float eo[2][NET_N];
        tier_env(eo, 4, 0.8f);
        g_conf.rc.on = 1;
        g_conf.one_eye = e + 1;
        tier_one_cfg(&g_conf);
        eo_set(eo[1 - e], NAN, NAN, 0);   // the other eye: no pupil, no eye position
        put_E(depth_shift);
        g_sn.have[1 - e] = 0;
        wear();
        tier_snap_write(&g_sn);
        const float *eop[2] = {eo[0], eo[1]};
        double tf = 900.0 + 100.0 * e;
        run(eop, &tf, 72 * 3);
        TierOut pre = {0}, post = {0};
        tier_out_read(&pre);
        CHECK(g_rc.state == SHIM_RC_WANT && fabsf(g_rc.dE - 2) < 1e-4f, "one eye (%s) moved 2 mm, the other missing: a dot is wanted", e ? "left" : "right");
        ShimRcDot d = {2, SHIM_RC_MAGIC, g_rc.req, 1, tf};
        g_rc_dot_map = &d;
        run(eop, &tf, 72 * 4);
        g_rc_dot_map = NULL;
        tier_out_read(&post);
        CHECK(g_rc.state == SHIM_RC_APPLIED && hypot(pre.yaw, pre.pitch) > 0.5 && hypot(post.yaw, post.pitch) < 0.05,
              "  applied: the gaze on the dot goes from (%.2f %.2f) to (%.2f %.2f)", pre.yaw, pre.pitch, post.yaw, post.pitch);
        CHECK(!memcmp(g_rc.off[0], g_rc.off[1], sizeof g_rc.off[0]) && !memcmp(g_rc.saved.E[0], g_rc.saved.E[1], sizeof g_rc.saved.E[0]),
              "  saved for that eye in both slots");
        g_sn.have[1 - e] = 1;
        tier_snap_write(&g_sn);
        eo_base(eo, 4, 0.8f);
        g_conf.one_eye = e ? 0 : 2;   // to both eyes, or to the other one
        run(eop, &tf, 1);
        CHECK(g_rc.state == SHIM_RC_WAIT && g_rc.off[0][0] == 0 && g_rc.off[1][1] == 0, "  another mode: the offsets are gone, a new put-on test");
    }
    save_clear();
    g_conf.one_eye = 0;
}

int main(int argc, char **argv) {
    static char txt[1 << 15];
    if (argc < 2) {
        fprintf(stderr, "usage: rc_test <model conf>\n");
        return 2;
    }
    if (!read_file(argv[1], txt, sizeof txt)) return 2;
    CHECK(gm_parse(&g_sn.G, txt) > 0 && g_sn.G.e[0].have_Ecal && g_sn.G.e[1].have_Ecal, "model conf with Ecal read");
    g_sn.have[0] = g_sn.have[1] = 1;
    g_sn.diam[0] = g_sn.diam[1] = 40;
    for (int e = 0; e < 2; e++) {
        g_mo[e].ok = 1; g_mo[e].yaw = 0.4; g_mo[e].pitch = 0.3;
        g_mo[e].ch[0] = e == 0 ? 32 : -32; g_mo[e].ch[1] = 0; g_mo[e].ch[2] = 0;
    }
    g_conf.rc = (RcCfg){1.0f, 2.0f, 6.0f, 0.5f, 0.0f, 1};

    test_put_on();
    test_want_resolves();
    test_offset_bounds();
    test_save_generation();
    test_capture();

    tier_snap_init();
    test_vergence();
    test_one_eye();
    test_open_min_lv();
    test_single_eye();
    test_early_release();
    test_both_excluded();
    test_long_closure();
    test_lift_replay();
    test_slow_blink();
    test_pupil_flicker();
    test_solve_fail_blink();
    test_solve_fail_flicker();
    test_one_pupil_lost();
    test_side_pupils();
    test_offset_beyond_limit();
    test_publish_guards();
    test_gm_frame_guards();
    return check_done("rc_test");
}
