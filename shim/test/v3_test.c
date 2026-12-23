// Two-tier shim tests (geo_live.h, tier.h, recentre.h) on recorded frames via synthetic dsp_service mmap buffer.
// Synthetic tests that need no recorded frames are in unit_test.c (always run).
// Usage: EYECAM_BUF=<16 MiB file> v3_test <pairs.bin> <model.conf> [sh.conf] [both.conf] [live36.conf] [burst.conf]
#define FRAME_EYECAL_SHIM_TEST
#define GEO_TEST_BUF
#include "../frame_eyecal_shim.c"
#include "check.h"
#include "fixtures.h"
static const size_t k_off[8] = {0x2340c0, 0x274100, 0x2b4140, 0x2f4180, 0x334200, 0x374240, 0x3b4280, 0x3f42c0};
static uint8_t *g_buf;
static void put(int slot, const uint8_t *img, uint64_t ts) {    // write rows before timestamp (matches camera)
    uint8_t *o = g_buf + k_off[slot];
    for (int r = 0; r < GR_N; r++) {
        memcpy(o + GEO_HDR + r * GEO_STRIDE, img + r * GR_N, GR_N);
        memset(o + GEO_HDR + r * GEO_STRIDE + GR_N, 0, GEO_PAD);
    }
    memset(o + 8, 0, GEO_HDR - 8);
    memcpy(o, &ts, 8);
}
// g_eo: network order [0] L, [1] R; g_eop: model order [0] R, [1] L
static float g_eo[2][NET_N];
static const float *g_eop[2] = {g_eo[1], g_eo[0]};
// Run n frames @ 72 fps; returns first frame index reaching state `want` (-1 if none)
static int run_frames(int n, double *t, const float base[2][2], float open, int want) {
    int at = -1;
    for (int i = 0; i < n; i++, *t += 1 / 72.0) {
        for (int e = 0; e < 2; e++) eo_set(g_eo[1 - e], base[e][0], base[e][1], open);
        tier_frame(g_eop, *t, 1);
        if (at < 0 && g_rc.state == want) at = i;
    }
    return at;
}
static GmConf *load_variant(const char *src, const char *drop, const char *add) {
    static char txt[1 << 15];
    return read_file(src, txt, sizeof txt) ? conf_variant(txt, drop, add) : NULL;
}
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    int bfd = open(getenv("EYECAM_BUF"), O_RDWR);
    g_buf = bfd >= 0 ? mmap(NULL, GEO_BUF_LEN, PROT_READ | PROT_WRITE, MAP_SHARED, bfd, 0) : MAP_FAILED;
    if (g_buf == MAP_FAILED) { perror("EYECAM_BUF"); return 2; }
    FILE *pf = fopen(argv[1], "rb");
    if (!pf) { perror(argv[1]); return 2; }
    static uint8_t rec[16 + 2 * GR_N * GR_N];
    static uint8_t img[2][GR_N * GR_N];
    GmConf *G = load_conf(argv[2]);
    CHECK(G != NULL, "model conf accepted (%s)", argv[2]);
    if (!G) return 1;
    g_conf.tier = k_tier_def;
    GeoRun *R = &g_geo_run;
    R->G = *G;
    free(G);
    geo_run_reset(R);
    TierSnap snap0;
    CHECK(tier_snap_read(&snap0) && !snap0.have[0] && !snap0.have[1], "reset: a snapshot without eyes (no output until the first pair)");
    static GmConf G2;
    G2 = R->G;
    static GmState ref_st[2];
    gm_pair(ref_st);
    CHECK(R->st[0].peer == &R->st[1] && R->st[1].peer == &R->st[0], "reset links the eyes (sh_both)");
    static GrCtx ref_gr;
    int np = 0, have_slots = 0, n_pairs = 0, n_ok = 0, same_flags = 1, n_off = 0, n_fast = 0, nomatch0 = 0;
    uint64_t last_r = 0;
    double maxdiff = 0, maxoff = 0, maxfast = 0;
    const double OX = 3.0, OY = -2.0;                // reader - network pupil offset (px)
    size_t off[8];
    while (fread(rec, 1, sizeof rec, pf) == sizeof rec) {
        uint64_t t[2];
        memcpy(t, rec, 16);
        for (int e = 0; e < 2; e++) {
            memcpy(img[e], rec + 16 + e * GR_N * GR_N, GR_N * GR_N);
            for (int i = 0; i < GR_N; i++) if (!img[e][i]) img[e][i] = 1;   // non-zero first row satisfies slot header check
            put(e * 4 + np % 4, img[e], t[e]);
        }
        np++;
        if (np < 4) continue;
        if (!have_slots) {
            have_slots = geo_find_slots(g_buf, off);
            CHECK(have_slots && !memcmp(off, k_off, sizeof off), "slots found at the headset's offsets");
            if (!have_slots) return 1;
        }
        GmOut ref[2];
        GrOut rro[2];
        for (int e = 0; e < 2; e++) {
            gr_read(&ref_gr, img[e], GR_N, e, &rro[e]);
            GmFeat f = geo_feat(&rro[e]);
            gm_frame(&G2, e, &ref_st[e], &f, t[e] * 1e-9, &ref[e]);
        }
        // decoy prev/next frames at 144 fps period
        double tc = t[0] * 1e-9;
        for (int k = 0; k < 2; k++) eo_set(g_eo[k], 0.3f, 0.3f, 0.8f);
        tier_net_put(tc - TIER_NET_LAG - 0.00694, g_eop);
        for (int e = 0; e < 2; e++) {
            if (rro[e].ok) cam_xy(&G2.e[e], rro[e].px - OX, rro[e].py - OY, &g_eo[1 - e][NET_PX]);
            else g_eo[1 - e][NET_PX] = g_eo[1 - e][NET_PY] = NAN;
        }
        float keep[2][NET_N];
        memcpy(keep, g_eo, sizeof keep);
        tier_net_put(tc - TIER_NET_LAG, g_eop);
        for (int k = 0; k < 2; k++) eo_set(g_eo[k], -0.3f, -0.3f, 0.8f);
        tier_net_put(tc - TIER_NET_LAG + 0.00694, g_eop);
        long nm = R->nomatch;
        int k = geo_tick(R, g_buf, off, -1, &last_r, 1);
        n_pairs += k == 1;
        nomatch0 += R->nomatch != nm;
        for (int e = 0; e < 2; e++) {
            same_flags &= R->last_mo[e].ok == ref[e].ok && R->last_mo[e].have_E == ref[e].have_E;
            if (ref[e].ok) {
                double d = fmax(fabs(R->last_mo[e].yaw - ref[e].yaw), fabs(R->last_mo[e].pitch - ref[e].pitch));
                if (d > maxdiff) maxdiff = d;
                n_ok++;
            }
            if (rro[e].ok) {
                double d = hypot(R->snap.poff[e][0] - OX, R->snap.poff[e][1] - OY);
                if (d > maxoff) maxoff = d;
                n_off++;
            }
        }
        memcpy(g_eo, keep, sizeof keep);
        TierSnap sn;
        tier_snap_read(&sn);
        for (int e = 0; e < 2; e++) {
            GmOut o;
            if (!sn.have[e] || !ref[e].ok || !rro[e].ok || !tier_eye_gaze(&sn, e, g_eop[e], &o)) continue;
            double d = fmax(fabs(o.yaw - ref[e].yaw), fabs(o.pitch - ref[e].pitch));
            if (d > maxfast) maxfast = d;
            n_fast++;
        }
    }
    fclose(pf);
    CHECK(n_pairs == np - 3, "every new pair read once (%d of %d)", n_pairs, np - 3);
    CHECK(same_flags && n_ok > 100 && maxdiff == 0, "slow tier = direct chain: %d eye frames with gaze, max |d| %.3g deg, same flags",
          n_ok, maxdiff);
    CHECK(nomatch0 == 0 && n_off > 100 && maxoff < 0.02, "network frame matched (not the previous / next), offset = reader - network to %.4f px (%d eye frames)",
          maxoff, n_off);
    CHECK(n_fast > 100 && maxfast < 2e-3, "fast tier on the network pupil + offset = the model's gaze of the reader frame to %.2g deg (%d)", maxfast, n_fast);
    CHECK(R->standby == 0, "no put-on during the replay (the first frame after a reset is no pause)");
    CHECK(geo_tick(R, g_buf, off, -1, &last_r, 1) == 0 && R->nofresh == 1, "no new frame: nothing read");
    printf("on this machine: reader %.2f ms, model %.3f ms per pair (both eyes)\n", 1e3 * R->cpu_read / R->pairs, 1e3 * R->cpu_model / R->pairs);
    {
        TierSnap a;
        tier_snap_read(&a);
        double tcn = 1e6;
        TierNet nb;
        CHECK(!tier_net_at(tcn, &nb), "no network frame for an unknown camera time");
        const TierNet *none[2] = {NULL, NULL};
        double tcs[2] = {R->st[0].t[gm_ring_at(&R->st[0], 0)] + 0.05, R->st[1].t[gm_ring_at(&R->st[1], 0)] + 0.05};
        geo_pair(R, tcs, none);
        TierSnap b;
        tier_snap_read(&b);
        CHECK(b.poff[0][0] == a.poff[0][0] && b.poff[1][1] == a.poff[1][1] && b.have[0] == a.have[0], "pair without network frames: offset kept");
    }
    {
        const TierNet *none[2] = {NULL, NULL};
        static GeoRun U;   // a copy: the replayed run stays for the checks below
        U = *R; U.log = NULL; U.G.burst_mm = 1; U.G.burst_s = 2; U.burst_until = 0; U.period = 1 / 3.6;
        GeoRun *Ru = &U;
        gm_pair(Ru->st);
        static uint8_t shut[160000];
        memset(shut, 90, sizeof shut);                                // lids closed: no pupil, no glints
        uint64_t lr = last_r, ts = last_r;
        int slot = np;
        const uint32_t w0 = g_geo_wear;
        const long s0 = Ru->standby;
        int shut_ok = 0;
        for (int i = 0; i < 36; i++) {                               // 10 s of closed lids, a frame every sample period
            ts += (uint64_t)(Ru->period * 1e9);
            for (int e = 0; e < 2; e++) put(e * 4 + slot % 4, shut, ts);
            slot++;
            geo_tick(Ru, g_buf, off, -1, &lr, 1);
            shut_ok += !Ru->last_ro[0].ok && !Ru->last_ro[1].ok;
        }
        TierSnap a;
        tier_snap_read(&a);
        CHECK(shut_ok == 36 && g_geo_wear == w0 && Ru->standby == s0 && a.have[0] && a.have[1] && !isnan(a.poff[0][0]),
              "lids closed 10 s, cameras running: no put-on, eye positions and offsets kept (%d/36 without pupils, wear +%u)", shut_ok, g_geo_wear - w0);
#define NEXT(dt, im) do { ts += (uint64_t)((dt) * 1e9); for (int e = 0; e < 2; e++) put(e * 4 + slot % 4, (im)[e], ts); slot++; geo_tick(Ru, g_buf, off, -1, &lr, 1); } while (0)
        const uint8_t *eyes[2] = {img[0], img[1]};
        NEXT(5.0, eyes);
        CHECK(g_geo_wear == w0 && Ru->standby == s0, "geo thread stalled 5 s, cameras running (no tick in between): no put-on");
        geo_tick(Ru, g_buf, off, -1, &lr, 1);                         // a tick in the pause finds no new frame
        NEXT(GEO_GAP_S + Ru->period - 0.05, eyes);
        CHECK(g_geo_wear == w0 && Ru->standby == s0, "  a camera pause just below GEO_GAP_S + period: no put-on");
        geo_tick(Ru, g_buf, off, -1, &lr, 1);
        NEXT(GEO_GAP_S + Ru->period + 0.05, eyes);
        tier_snap_read(&a);
        const double t0[2] = {ts * 1e-9, ts * 1e-9};
        CHECK(g_geo_wear == w0 + 1 && Ru->standby == s0 + 1 && !Ru->resume, "cameras back after a pause just above GEO_GAP_S + period (standby): one put-on (wear +%u)", g_geo_wear - w0);
        CHECK(!a.have[0] && !a.have[1] && Ru->burst_until > mono_now(), "  eye positions dropped, burst");
        CHECK(!(Ru->have[0] & GEO_HAVE_POFF) && !(Ru->have[1] & GEO_HAVE_POFF) && isnan(a.poff[0][0]) && isnan(a.poff[1][1]),
              "  the pupil offsets of the last wear dropped too");
        static GeoRun V;   // same state, no network frames: the old wear's offset must not come back
        V = *Ru;
        gm_pair(V.st);     // the copy links its own eyes, not U's
        int back = 0;
        for (int i = 1; i <= 6; i++) {
            geo_pair(&V, (double[2]){t0[0] + 0.1 * i, t0[1] + 0.1 * i}, none);
            tier_snap_read(&a);
            back |= a.have[0] || a.have[1];
        }
        CHECK(!back && (V.have[0] & GEO_HAVE_E) && (V.have[1] & GEO_HAVE_E), "  eye positions back but no network frame yet: no eye usable (old offset not reused)");
        TierNet nn = {0};
        for (int e = 0; e < 2; e++) { nn.px[e] = nn.py[e] = 0; nn.open[e] = 0.8f; }
        const TierNet *nets[2] = {&nn, &nn};
        back = 0;
        for (int i = 1; i <= 6 && !back; i++) {
            double ti[2] = {t0[0] + 0.1 * i, t0[1] + 0.1 * i};
            geo_pair(Ru, ti, nets);
            tier_snap_read(&a);
            back = a.have[0] && a.have[1] ? i : 0;
        }
        CHECK(back == 4, "  both eyes back on the 5th good frame after the gap (pair %d after it)", back);
        for (int e = 0; e < 2; e++) {
            static GeoRun W;   // the same state with a calibration made with the other eye only
            W = *Ru;
            gm_pair(W.st);
            memset(W.G.e[e].C, 0, sizeof W.G.e[e].C);
            geo_pair(&W, (double[2]){t0[0] + 0.7, t0[1] + 0.7}, nets);
            tier_snap_read(&a);
            CHECK(!a.have[e] && a.have[1 - e], "  an eye without a calibration (%s) is never used", e ? "left" : "right");
        }
        Ru->last_susp -= 2.0;                                          // 2 s suspended: RAW camera time stood still
        NEXT(Ru->period, eyes);
        CHECK(g_geo_wear == w0 + 2 && Ru->standby == s0 + 2, "system suspended 2 s, cameras back at once in RAW time: one put-on");
#undef NEXT
        Ru->resume = Ru->idle = 1;
        geo_run_reset(Ru);
        CHECK(!Ru->resume && !Ru->idle && Ru->last_tc == 0, "a run reset clears the pause state");
        Ru->idle = 1;
        CHECK(!geo_paused(Ru, 1e3, 1e3) && Ru->last_tc == 1e3, "  the first frame after it is no pause, whatever the clocks");
        tier_snap_write(&g_geo_run.snap);
    }
    TierSnap sn;
    tier_snap_read(&sn);
    CHECK(sn.have[0] && sn.have[1], "snapshot has both eyes after the replay");
    {
        tier_reset();
        double t = 100;
        float base[2][2];
        for (int e = 0; e < 2; e++) cam_xy(&sn.G.e[e], R->last_ro[e].px - sn.poff[e][0], R->last_ro[e].py - sn.poff[e][1], base[e]);
        int frames_ok = 1;
        for (int i = 0; i < 72; i++, t += 1 / 72.0) {
            for (int e = 0; e < 2; e++) eo_set(g_eo[1 - e], base[e][0], base[e][1], 0.8f);
            tier_frame(g_eop, t, 1);
            frames_ok &= g_ts.used[0] && g_ts.used[1];
        }
        printf("fast tier on this machine: %.1f us per frame (both eyes)\n", 1e-3 * (double)g_tier_cpu_ns / (double)g_tier_cpu_n);
        TierOut o0, o1;
        int r = tier_out_read(&o0);
        double y0 = o0.yaw, p0 = o0.pitch;
        CHECK(r && frames_ok && fabs(o0.t - (t - 1 / 72.0)) < 1e-9 && isfinite(y0) && o0.dist >= 0.2 && o0.dist <= 4.0001,
              "1 s of open eyes: output every frame (yaw %.2f pitch %.2f, distance %.2f m)", y0, p0, o0.dist);
        g_conf.tier.early_deg = 180;   // off: the plain hold is checked here
        // cameras are mirrored: move one eye so mean doesn't cancel
        eo_set(g_eo[1], base[0][0] + 0.05f, base[0][1], 0.8f);
        eo_set(g_eo[0], base[1][0], base[1][1], 0.3f);
        tier_frame(g_eop, t, 1);
        tier_out_read(&o1);
        CHECK(o1.yaw == y0 && o1.pitch == p0 && g_ts.used[1] == 0 && g_ts.used[0] == 1, "an eye below open_min: output held, that eye not used");
        t += 1 / 72.0;
        eo_set(g_eo[1], base[0][0] + 0.05f, base[0][1], 0.8f);
        eo_set(g_eo[0], base[1][0], base[1][1], 0.8f);
        tier_frame(g_eop, t, 1);
        tier_out_read(&o1);
        CHECK(o1.yaw == y0, "reopened within after_s (%.3f s): still held", g_conf.tier.after_s);
        t += 0.06;
        tier_frame(g_eop, t, 1);
        tier_out_read(&o1);
        CHECK(hypot(o1.yaw - y0, o1.pitch - p0) > 1, "after after_s: the new gaze (moved %.2f deg)", hypot(o1.yaw - y0, o1.pitch - p0));
        double ts0 = t, yh = o1.yaw;
        int held_ok = 1, after_ok = 1;
        for (int i = 0; i < 72; i++) {
            t += 1 / 72.0;
            eo_set(g_eo[1], base[0][0] + (i > 10 ? 0.1f : 0.05f), base[0][1], 0.1f);
            eo_set(g_eo[0], base[1][0] + (i > 10 ? 0.1f : 0.05f), base[1][1], 0.8f);
            tier_frame(g_eop, t, 1);
            tier_out_read(&o1);
            if (t - ts0 <= g_conf.tier.max_s - 0.02) held_ok &= o1.yaw == yh;
            if (t - ts0 >= g_conf.tier.max_s + 0.03) after_ok &= o1.yaw != yh && g_ts.used[1] == 1 && g_ts.used[0] == 0;
        }
        CHECK(held_ok && after_ok, "one eye closed 1 s: held for max_s %.2f s, then the open eye alone", g_conf.tier.max_s);
        run_frames(72, &t, base, 0.8f, -1);
        tier_out_read(&o1);
        yh = o1.yaw;
        ts0 = t;
        int dip_ok = 0;
        for (int i = 0; i < 20; i++, t += 1 / 72.0) {
            for (int e = 0; e < 2; e++) eo_set(g_eo[1 - e], base[e][0] + 0.05f, base[e][1], i < 3 ? 0.7f - 0.1f * (float)i : 0.5f);
            tier_frame(g_eop, t, 1);
            tier_out_read(&o1);
            if (o1.yaw != yh && !dip_ok) dip_ok = t - ts0 > g_conf.tier.short_s - 0.02 && t - ts0 < g_conf.tier.short_s + 0.1 ? 1 : -1;
        }
        CHECK(dip_ok == 1, "a lid dip with both eyes usable: released after short_s %.2f s", g_conf.tier.short_s);
        uint32_t sq = g_tier_out.seq;
        tier_frame(g_eop, t + 0.01, 0);
        CHECK(g_tier_out.seq == sq, "mode 1 (measure only): no output published");
    }
    {
        static ShimRcDot dot;
        g_rc_dot_map = &dot;
        TierSnap s2 = sn;
        double hE[2][3];
        for (int e = 0; e < 2; e++) gm_to_head(s2.G.e[e].Rm, s2.G.e[e].pos, s2.E[e], hE[e]);
        float base[2][2];
        for (int e = 0; e < 2; e++) cam_xy(&sn.G.e[e], R->last_ro[e].px - sn.poff[e][0], R->last_ro[e].py - sn.poff[e][1], base[e]);
        double want_h[2], want_v[2];
        for (int e = 0; e < 2; e++) { eo_set(g_eo[1 - e], base[e][0], base[e][1], 0.8f); }
        for (int e = 0; e < 2; e++) { GmOut o; tier_eye_gaze(&sn, e, g_eop[e], &o); tier_headdir(&o, 2.0, &want_h[e], &want_v[e]); }
        double t = 500;
        g_conf.rc = (RcCfg){1.0f, 2.0f, 6.0f, 0.5f, 6.0f, 1};
        tier_reset();
        for (int e = 0; e < 2; e++) { for (int i = 0; i < 3; i++) s2.G.e[e].Ecal[i] = hE[e][i] + (i == 0 ? 2.0 : 0); s2.G.e[e].have_Ecal = 1; }
        s2.wear = sn.wear + 1;
        tier_snap_write(&s2);
        uint32_t req0 = g_rc.req;
        int want_at = run_frames(72 * 3, &t, base, 0.8f, SHIM_RC_WANT);
        CHECK(g_rc.req == req0 + 1 && want_at >= 143 && want_at <= 145 && fabs(g_rc.dE - 2) < 1e-6, "put-on, eye 2 mm off: a dot wanted after eval_s (frame %d, |dE| %.3f mm)", want_at, g_rc.dE);
        CHECK(g_rc.off[0][0] == 0 && g_rc.off[1][1] == 0, "  no offset before the dot");
        dot = (ShimRcDot){2, SHIM_RC_MAGIC, g_rc.req, 1, t};
        int app_at = run_frames(72 * 5, &t, base, 0.8f, SHIM_RC_APPLIED);
        double dt_app = app_at / 72.0;
        CHECK(app_at > 0 && dt_app >= 3.0 && dt_app < 3.3 && fabs(g_rc.off[0][0] - want_h[0]) < 1e-9 && fabs(g_rc.off[1][1] - want_v[1]) < 1e-9,
              "dot shown, steady gaze: applied %.2f s after the dot, offsets R %+.3f %+.3f L %+.3f %+.3f deg", dt_app, g_rc.off[0][0], g_rc.off[0][1], g_rc.off[1][0], g_rc.off[1][1]);
        {
            RcState keep = g_rc; RcCfg kc = g_conf.rc;
            g_conf.rc.lead_s = 2.0f; g_rc.state = SHIM_RC_WANT; g_rc.dirty = 1;
            dot = (ShimRcDot){4, SHIM_RC_MAGIC, g_rc.req, 1, t};
            int a2 = run_frames(72 * 6, &t, base, 0.8f, SHIM_RC_APPLIED);
            CHECK(a2 > 0 && a2 / 72.0 >= 4.5 && a2 / 72.0 < 4.8, "lead_s 2: applied %.2f s after the dot (>= 2 + 2.5)", a2 / 72.0);
            g_rc = keep; g_conf.rc = kc;
        }
        {
            TierOut o;
            tier_out_read(&o);
            double sy = 0, sp = 0;
            for (int e = 0; e < 2; e++) { GmOut m; tier_eye_gaze(&sn, e, g_eop[e], &m); double y, p; tier_headdir(&m, o.dist, &y, &p); sy += y - g_rc.off[e][0]; sp += p - g_rc.off[e][1]; }
            CHECK(fabs(o.yaw - sy / 2) < 1e-9 && fabs(o.pitch - sp / 2) < 1e-9 && hypot(o.yaw, o.pitch) < 0.2,
                  "  output minus the offsets: the dot's own gaze now reads %.3f %.3f deg", o.yaw, o.pitch);
        }
        for (int e = 0; e < 2; e++) for (int i = 0; i < 3; i++) s2.G.e[e].Ecal[i] = hE[e][i];
        s2.wear++;
        tier_snap_write(&s2);
        run_frames(72 * 3, &t, base, 0.8f, -1);
        CHECK(g_rc.state == SHIM_RC_NOTNEEDED && g_rc.off[0][0] == 0 && g_rc.off[1][1] == 0 && g_rc.dE < 1e-6, "next put-on, eye where calibrated: not needed, offsets dropped");
        CHECK(g_rc.saved.have && rc_save_pending(), "the applied re-centre is kept with its fit (saved re-centre)");
        g_rc.saved.have = 0; g_rc_save_done = g_rc_save_seq;
        for (int e = 0; e < 2; e++) s2.G.e[e].Ecal[0] = hE[e][0] + 3;
        s2.wear++;
        tier_snap_write(&s2);
        run_frames(72 * 3, &t, base, 0.8f, -1);
        dot = (ShimRcDot){2, SHIM_RC_MAGIC, g_rc.req, 1, t};
        run_frames(72, &t, base, 0.8f, -1);
        int was_dot = g_rc.state == SHIM_RC_DOT;
        dot.shown = 0; dot.seq = 4;
        tier_frame(g_eop, t, 1); t += 1 / 72.0;
        CHECK(was_dot && g_rc.state == SHIM_RC_WANT, "dot hidden before steady: wanted again");
        dot = (ShimRcDot){6, SHIM_RC_MAGIC, g_rc.req, 1, t};
        int fail_at = -1;
        for (int i = 0; i < 72 * 8; i++, t += 1 / 72.0) {
            float d = (i / 29) % 2 ? 0.01f : 0.0f;
            for (int e = 0; e < 2; e++) eo_set(g_eo[1 - e], base[e][0] + d, base[e][1], 0.8f);
            tier_frame(g_eop, t, 1);
            if (fail_at < 0 && g_rc.state == SHIM_RC_FAILED) fail_at = i;
        }
        CHECK(fail_at > 0 && fabs(fail_at / 72.0 - 6.0) < 0.05 && g_rc.off[0][0] == 0, "unsteady gaze on the dot: failed after cap_s (%.2f s), no offset", fail_at / 72.0);
        s2.wear++;
        tier_snap_write(&s2);
        run_frames(72 * 4, &t, base, 0.8f, -1);
        CHECK(g_rc.state == SHIM_RC_WANT, "a dot shown before this put-on is not taken");
        g_conf.rc.on = 0;
        tier_frame(g_eop, t, 1);
        CHECK(g_rc.state == SHIM_RC_OFF && g_rc.off[0][0] == 0, "recentre off: state off");
        g_conf.rc.on = 1;
        s2.wear++; s2.have[0] = s2.have[1] = 0;
        tier_snap_write(&s2);
        for (int i = 0; i < 72 * 5; i++, t += 1 / 72.0) tier_frame(g_eop, t, 1);
        CHECK(g_rc.state == SHIM_RC_WAIT, "wear without eyes for 5 s (> eval_s): still waiting");
        s2.have[0] = s2.have[1] = 1;
        tier_snap_write(&s2);
        int w6 = run_frames(72 * 3, &t, base, 0.8f, SHIM_RC_WANT);
        CHECK(w6 >= 143 && w6 <= 145, "  eyes seen: a dot wanted eval_s after that (frame %d)", w6);
        s2.wear++;
        tier_snap_write(&s2);
        run_frames(72, &t, base, 0.8f, -1);
        t += 20;
        int w7 = run_frames(72 * 3, &t, base, 0.8f, SHIM_RC_WANT);
        CHECK(w7 >= 143 && w7 <= 145, "eyes back after a 20 s gap in the same wear: a dot wanted eval_s after the return (frame %d)", w7);
        // eval_s=6 ensures eyes are gone > RC_GAP_S when eval_s elapses
        g_conf.rc.eval_s = 6.0f;
        s2.wear++;
        tier_snap_write(&s2);
        run_frames(72, &t, base, 0.8f, -1);
        run_frames(72 * 7, &t, base, 0.0f, -1);
        CHECK(g_rc.state == SHIM_RC_WAIT, "headset off 1 s after the put-on, 7 s without open eyes (eval_s 6 passed): no test, still waiting");
        int w8 = run_frames(72 * 7, &t, base, 0.8f, SHIM_RC_WANT);
        CHECK(w8 >= 431 && w8 <= 437, "  eyes back: a dot wanted eval_s (+ after_s settle) after the return (frame %d)", w8);
        g_conf.rc.eval_s = 2.0f;
        g_conf.rc.on = 0; tier_frame(g_eop, t, 1);
        g_rc_dot_map = NULL;
        tier_snap_write(&sn);
    }
    if (argc > 3) {
        GmConf *Q = load_conf(argv[3]);
        CHECK(Q && Q->sh_s == 1 && Q->sh_mm == 1 && Q->sh_kz == 1 && Q->sh_k == 12 && Q->sh_floor == 0.2,
              "shift detector conf accepted (%s)", argv[3]);
        free(Q);
    }
    if (argc > 4) {
        GmConf *Q = load_conf(argv[4]);
        CHECK(Q && Q->sh_s == 1 && Q->sh_mm == 0 && Q->sh_kz == 0.5 && Q->sh_k == 0 && Q->sh_both == 1, "two-eye shift detector conf accepted (%s)", argv[4]);
        free(Q);
        CHECK((Q = load_variant(argv[4], "sh_both ", NULL)) == NULL, "sh_s on with sh_mm 0 and no sh_both refused");
    }
    if (argc > 5) {
        GmConf *Q = load_conf(argv[5]);
        CHECK(Q && Q->sh_s == 1.2 && Q->sh_n == 3 && Q->sh_both == 1, "3.6 Hz conf accepted, sh_n 3 (%s)", argv[5]);
        free(Q);
    }
    if (argc > 6) {
        GmConf *B = load_variant(argv[6], "burst_hz ", "burst_hz 50\n");
        CHECK(B == NULL, "burst_hz 50 refused");
        free(B);
        GmConf *Q = load_conf(argv[6]);
        CHECK(Q && Q->burst_mm == 1 && Q->burst_s == 2 && Q->burst_hz == 14.4 && Q->sh_both == 1, "burst conf accepted (%s)", argv[6]);
        if (Q) {
            static GeoRun S;
            S = *R; S.log = NULL; S.G = *Q; S.burst_until = 0; S.bursts = 0;
            GmState *st = &S.st[0];
            double tl = st->t[gm_ring_at(st, 0)];
            inject_slip(st, tl);
            const TierNet *none[2] = {NULL, NULL};
            double tcs[2] = {tl + 0.07, tl + 0.07}, m0 = mono_now();
            geo_pair(&S, tcs, none);
            CHECK(S.bursts == 1 && S.burst_until >= m0 + 2 && S.burst_until < mono_now() + 2.01 && st->sh_tj == tcs[0] && st->sh_j > 1,
                  "a 3 mm jump on the right eye starts a 2 s burst (jump %.2f mm, bursts %ld)", st->sh_j, S.bursts);
            S = *R; S.log = NULL; S.burst_until = 0; S.bursts = 0;
            inject_slip(&S.st[0], tl);
            geo_pair(&S, tcs, none);
            CHECK(S.bursts == 0 && S.burst_until == 0, "without burst keys: no burst");
            // A one-eye model has the burst without the shift detector
            S = *R; S.log = NULL; S.G = *Q; S.G.sh_s = S.G.sh_mm = S.G.sh_both = 0; S.burst_until = 0; S.bursts = 0;
            gm_pair(S.st);
            CHECK(geo_model_ok(&S.G), "burst keys without a shift detector accepted");
            inject_slip(&S.st[0], tl);
            geo_pair(&S, tcs, none);
            CHECK(S.bursts == 0 && S.burst_until == 0, "  no burst for a jump");
            S.resume = 1;
            geo_pair(&S, tcs, none);
            CHECK(S.burst_until > mono_now() + 1.5, "  a burst for a put-on");
            // A shift above sh_mm restarts the window (sh_j zeroed): the burst must still start
            S = *R; S.log = NULL; S.G = *Q; S.G.sh_mm = 1; S.G.sh_k = 0; S.burst_until = 0; S.bursts = 0;
            const int rs0 = S.st[0].restarts;
            inject_slip(&S.st[0], tl);
            m0 = mono_now();
            geo_pair(&S, tcs, none);
            CHECK(S.st[0].restarts == rs0 + 1 && S.st[0].sh_j == 0 && S.bursts == 1 && S.burst_until >= m0 + 2,
                  "a 3 mm jump that restarts the window (sh_mm 1) starts a burst too (bursts %ld)", S.bursts);
        }
        free(Q);
    }
    return check_done("v3_test");
}
