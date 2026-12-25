// Synthetic shim tests that need no recorded frames (always run). Usage: unit_test <model_sample.conf>
#define FRAME_EYECAL_SHIM_TEST
#define GEO_TEST_BUF
#include "../frame_eyecal_shim.c"
#include "check.h"
#include "fixtures.h"

static char g_conf_txt[1 << 15];
static GmConf *variant(const char *drop, const char *add) { return conf_variant(g_conf_txt, drop, add); }
static float fake_gate(const float *m, const float *v, const float *rm, const float *rv) { (void)m; (void)v; (void)rm; (void)rv; return 0; }
static int accepted(const char *drop, const char *add) {
    GmConf *G = variant(drop, add);
    free(G);
    return G != NULL;
}

// Each record field on its own filter slot (the publish path filters per eye instead)
static void eu_fields(uint8_t *rec, const EuroCfg *c) {
    const double t = eu_begin(rec, c);
    for (int k = 0; k < EU_NF; k++) eu_field(rec, k, c, t);
}
int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: unit_test <model_sample.conf>\n");
        return 2;
    }
    if (!read_file(argv[1], g_conf_txt, sizeof g_conf_txt)) return 2;

    // Only the two exact 20-byte GNU build IDs use this layout.
    {
        const uint8_t stable[] = {
            0x55, 0x20, 0x17, 0x69, 0xd7, 0xc5, 0x05, 0xd9, 0x05, 0x45,
            0xcc, 0x14, 0x56, 0x54, 0x86, 0xa5, 0x43, 0x1f, 0xff, 0x04,
        };
        uint8_t beta[] = {
            0x9e, 0x2e, 0x6d, 0x9d, 0x18, 0xd9, 0x78, 0xc7, 0x35, 0xe8,
            0x1b, 0x1e, 0xbc, 0x0b, 0xd3, 0x58, 0x2f, 0xad, 0x79, 0x4d,
        };
        CHECK(supported_build(stable, sizeof stable), "SteamVR 2.19.5");
        CHECK(supported_build(beta, sizeof beta), "SteamVR 2.19.7");
        CHECK(!supported_build(beta, sizeof beta - 1), "truncated build ID stays passive");
        beta[19] ^= 1;
        CHECK(!supported_build(beta, sizeof beta), "unknown build ID stays passive");
    }

    // dsp_service socket drain
    {
        int sp[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sp);
        send(sp[1], "x", 1, 0);
        int open_ok = geo_drain(sp[0]);
        close(sp[1]);
        CHECK(open_ok && !geo_drain(sp[0]) && geo_drain(-1), "drain: open connection 1, closed by dsp_service 0, no socket 1");
        close(sp[0]);
    }

    // geo / tier / euro / recentre conf lines
    {
        GeoCfg c = {0};
        const char *why;
        geo_parse("geo 2\n", &c);
        CHECK(c.mode == 2 && fabsf(c.rate - 3.6f) < 1e-6f, "geo line: mode 2, default rate 3.6");
        CHECK(geo_load_model(&c, &why) == NULL && strstr(why, "geoconf"), "no geoconf: geo off (%s)", why);
        GeoCfg bad = {0};
        geo_parse("geo 3\n", &bad);
        CHECK(bad.mode == 0, "geo mode 3 refused");
        bad.mode = 2;
        geo_parse("geo 2 3.6 0.2 0.02 6 2 1\n", &bad);
        CHECK(bad.mode == 0, "geo line with 7 values refused");
        // Mode handover: the final mode is settled before the gate hook can see it
        GeoCfg on = {0};
        geo_parse("geo 2\n", &on);
        const int mode = geo_loaded(&on, 1, &why);
        GeoHand *h = __atomic_exchange_n(&g_geo_pending, NULL, __ATOMIC_ACQ_REL);
        CHECK(mode == 0 && h && h->c.mode == 0 && !h->G, "geo 2 without a model: mode 0 for the gate hook and in the one handover to the geo thread");
        geo_hand_free(h);
        CHECK(geo_loaded(&on, 1, &why) == 0 && !__atomic_load_n(&g_geo_pending, __ATOMIC_ACQUIRE), "  the same geo section again: no handover");
        CHECK(geo_loaded(&on, 0, &why) == 0 && !strcmp(why, "no per-frame hook"), "  geo on without the per-frame hook: off (%s)", why);
    }
    {
        TierCfg tc = k_tier_def;
        float om[2] = {0, 0};
        CHECK(tier_parse("blink 0.4 0.05 0.5 0.045 0.1\n", &tc, om) == 1 && fabsf(tc.open_min[0] - 0.4f) < 1e-6f &&
                  fabsf(tc.open_min[1] - 0.4f) < 1e-6f,
              "blink line read");
        CHECK(tier_parse("open_min 0.32 0.48\n", &tc, om) == 1 && fabsf(om[0] - 0.32f) < 1e-6f && fabsf(om[1] - 0.48f) < 1e-6f,
              "open_min per-eye line read");
        CHECK(tier_parse("blink 0.4 0.05 0.5 0.045 0.1\n", &tc, om) == 1, "  a later blink line read");
        CHECK(tier_parse("open_min 0 0.5\n", &tc, om) == -1 && tier_parse("open_min 0.3\n", &tc, om) == -1 && fabsf(om[0] - 0.32f) < 1e-6f,
              "open_min out of range / wrong count refused, kept");
        tier_parse_end(&tc, om);
        CHECK(fabsf(tc.open_min[0] - 0.32f) < 1e-6f && fabsf(tc.open_min[1] - 0.48f) < 1e-6f, "  the per-eye open_min wins over the later blink line");
        CHECK(tier_parse("blink 0.4 0.05 0.5 0.045 0.9\n", &tc, om) == -1 && fabsf(tc.short_s - 0.1f) < 1e-6f, "blink: short_s > max_s refused, value kept");
        CHECK(tier_parse("blink 0.4 0.05 0.5 0.045 0.1 7\n", &tc, om) == -1 && tier_parse("blink foo\n", &tc, om) == -1,
              "blink with a 6th value or no number: refused (not ignored)");
        CHECK(tier_parse("dist 1 0.9 0.25 2 0.15 2\n", &tc, om) == -1, "dist line with 6 values refused");
        CHECK(tier_parse("dist 0.5 6\n", &tc, om) == 1 && fabsf(tc.dmax - 6) < 1e-6f, "dist line read");
        CHECK(tier_parse("ipd 0.2\n", &tc, om) == -1 && tier_parse("ipd 0.064 1\n", &tc, om) == -1 && tier_parse("other 1 2 3\n", &tc, om) == 0,
              "ipd out of range or with 2 values refused; unknown lines are not tier lines");
        CHECK(tier_parse("early 6 30\n", &tc, om) == 1 && tc.early_deg == 6 && tc.early_lid == 30, "early line read");
        CHECK(tier_parse("early 0 40\n", &tc, om) == -1 && tier_parse("early 4 -1\n", &tc, om) == -1 && tier_parse("early 4\n", &tc, om) == -1 &&
                  tier_parse("early 0.01 5 4 0.045 5\n", &tc, om) == -1 && tc.early_deg == 6 && tc.early_lid == 30,
              "early with a limit below 1 deg, a negative lid factor or a wrong count: refused, values kept");
        TierCfg t2 = k_tier_def;
        float om2[2] = {0, 0};
        CHECK(tier_parse("open_min 0.3 0.5\n", &t2, om2) == 1 && tier_parse("blink 0.4 0.05 0.5 0.045 0.1\n", &t2, om2) == 1,
              "open_min, then blink: both read");
        tier_parse_end(&t2, om2);
        CHECK(fabsf(t2.open_min[0] - 0.3f) < 1e-6f, "  open_min still wins");
        // seqlocked conf slot
        ShimCfg w = SHIM_CFG_DEF, cache = SHIM_CFG_DEF;
        w.tier.ipd = 0.07f;
        w.geo_mode = 2;
        conf_set(&w);
        conf_read(&cache);
        CHECK(fabsf(cache.tier.ipd - 0.07f) < 1e-7f && cache.geo_mode == 2 && !(g_conf_seq & 1), "run-time conf handed over whole through the seqlock");
        g_conf = (ShimCfg)SHIM_CFG_DEF;
    }
    {
        EuroCfg e = {0};
        CHECK(eu_parse("euro 1 0.6\n", &e) == 1 && e.on && e.dcut == 1.0f, "euro with 2 values read, dcut 1 by default");
        CHECK(eu_parse("euro 1 0.6 1 9\n", &e) == -1 && eu_parse("euro 1\n", &e) == -1 && eu_parse("euro foo\n", &e) == -1,
              "euro with 4 values, 1 value or no number: refused");
        CHECK(eu_parse("europa 1 2\n", &e) == 0 && eu_parse("geo 2\n", &e) == 0, "other lines are not the euro line");
    }
    {
        RcCfg rc = {0};
        CHECK(rc_parse("recentre 1 12 8\n", &rc) == 1 && rc.on && rc.thr_mm == 1 && rc.eval_s == 12 && rc.cap_s == 8 && rc.lead_s == 0.5f &&
                  rc.dpx == 0,
              "recentre line read (lead_s 0.5, dpx off by default)");
        RcCfg r5 = {0};
        CHECK(rc_parse("recentre 1 30 12 2 6\n", &r5) == 1 && r5.eval_s == 30 && r5.cap_s == 12 && r5.lead_s == 2 && r5.dpx == 6,
              "recentre line with lead_s and dpx read");
        CHECK(rc_parse("recentre 1 30 4 2 6\n", &r5) == -1 && rc_parse("recentre 1 30 12 2 -1\n", &r5) == -1 && r5.lead_s == 2,
              "  lead_s + 3 > cap_s or dpx < 0: refused, kept");
        RcCfg rk = rc;
        CHECK(rc_parse("recentre 0 12 8\n", &rk) == -1 && rc_parse("recentre 1 12\n", &rk) == -1 && rk.thr_mm == 1,
              "recentre thr 0 / 2 values refused, kept");
        CHECK(rc_parse("recentre 1 30 12 2 6 9\n", &rk) == -1, "recentre with 6 values refused");
        CHECK(rc_parse("geo 2\n", &rk) == 0, "other lines are not the recentre line");
    }

    // One-eye mode: conf line, and an output that never depends on the other eye
    {
        int one = 0;
        CHECK(tier_one_parse("one_eye R\n", &one) == 1 && one == 1 && tier_one_parse("one_eye L\n", &one) == 1 && one == 2, "one_eye line read");
        CHECK(tier_one_parse("one_eye B\n", &one) == -1 && tier_one_parse("one_eye L 1\n", &one) == -1 && one == 2 &&
                  tier_one_parse("open_min 0.3 0.4\n", &one) == 0,
              "  another eye or a surplus value refused, kept; other lines are not the one_eye line");
        ShimCfg c = SHIM_CFG_DEF;
        c.rc.on = 1;
        c.tier.open_min[0] = 0.3f; c.tier.open_min[1] = 0.5f;
        ShimCfg c2 = c;
        tier_one_cfg(&c2);
        CHECK(!memcmp(&c, &c2, sizeof c), "  without the line the conf stays as it is");
        c.one_eye = 2;
        tier_one_cfg(&c);
        CHECK(c.rc.on && c.tier.open_min[0] == 0.5f && c.tier.open_min[1] == 0.5f, "  left only: the left eye's openness floor for both, re-centre kept");

        GmConf *G = variant(NULL, NULL);
        for (int e = 0; G && e < 2; e++) {
            TierOut o[3] = {{0}};
            for (int bad = 0; bad < 3; bad++) {   // the other eye: open, closed, missing (no snapshot, NaN pupil)
                tier_reset();
                TierSnap s = {0};
                s.G = *G;
                for (int k = 0; k < 2; k++) {
                    s.have[k] = k == e || bad != 2;
                    s.diam[k] = 42;
                    s.o0[k][2] = -1;
                    s.E[k][0] = k ? 1 : -1; s.E[k][2] = 40;
                }
                tier_snap_write(&s);
                g_conf = (ShimCfg)SHIM_CFG_DEF;
                g_conf.geo_mode = 2;
                g_conf.one_eye = e + 1;
                tier_one_cfg(&g_conf);
                float x[2][NET_N];
                const float *eo[2] = {x[0], x[1]};
                for (int i = 0; i < 100; i++) {
                    eo_set(x[e], 0.05f, 0.02f, 0.8f);
                    eo_set(x[1 - e], bad == 2 ? NAN : -0.2f, 0.1f, bad ? 0.0f : 0.8f);
                    tier_frame(eo, 100 + i / 72.0, 1);
                }
                tier_out_read(&o[bad]);
            }
            CHECK(o[0].t > 101 && isfinite(o[0].yaw) && !memcmp(&o[0], &o[1], sizeof o[0]) && !memcmp(&o[0], &o[2], sizeof o[0]),
                  "one eye (%s): live gaze (%.2f %.2f), the same with the other eye open, closed or missing", e ? "left" : "right", o[0].yaw, o[0].pitch);
            CHECK(o[0].dist == 2, "  fixed distance (%.3f m)", o[0].dist);
        }
        free(G);
        g_conf = (ShimCfg)SHIM_CFG_DEF;
        g_tier_one = 0;
        tier_reset();
        memset(&g_tier_cur, 0, sizeof g_tier_cur);
    }

    // One-Euro filter behaviour
    {
        EuroCfg c = {1.0f, 0.0f, 1.0f, 1};
        EuroField s = {0};
        double x[2] = {5, -3};
        eu_step(&s, &c, 10.0, x);
        CHECK(x[0] == 5 && x[1] == -3, "euro: first sample passes through");
        double y[2] = {5, -3};
        for (int i = 1; i <= 72; i++) { y[0] = 5; y[1] = -3; eu_step(&s, &c, 10.0 + i / 72.0, y); }
        CHECK(fabs(y[0] - 5) < 1e-12 && fabs(y[1] + 3) < 1e-12, "  constant input: unchanged");
        double z[2] = {15, -3};
        eu_step(&s, &c, 11.0 + 1 / 72.0, z);
        CHECK(z[0] > 5 && z[0] < 6, "  a 10 deg step at fmin 1 Hz: smoothed (%.3f)", z[0]);
        EuroCfg cb = {1.0f, 1.0f, 1.0f, 1};
        EuroField sb = {0};
        double q[2] = {5, -3};
        eu_step(&sb, &cb, 10.0, q);
        for (int i = 1; i <= 72; i++) { q[0] = 5; q[1] = -3; eu_step(&sb, &cb, 10.0 + i / 72.0, q); }
        q[0] = 15;
        eu_step(&sb, &cb, 11.0 + 1 / 72.0, q);
        CHECK(q[0] > z[0], "  with beta: a fast move follows more closely (%.3f > %.3f)", q[0], z[0]);
        double r[2] = {30, 0};
        eu_step(&s, &c, 11.5, r);
        CHECK(r[0] == 30, "  a gap > 0.25 s: reset, raw sample");
        // eu_field keeps vector lengths and resets on an invalid field
        static uint8_t rec[REC_SIZE];
        const double t0 = 20;
        float g[3] = {0, 0, -2}, fp[3] = {0, 0, -0.6f};
        g_conf.eu = (EuroCfg){1.0f, 0.0f, 1.0f, 1};
        for (int i = 0; i < 10; i++) {
            double t = t0 + i / 72.0;
            memcpy(rec + REC_T, &t, 8);
            float a = (float)(i % 2 ? 0.1 : -0.1);
            float gg[3] = {a, 0, -2}, ff[3] = {a, 0, -0.6f};
            for (int k = 0; k < 4; k++) memcpy(rec + k_eu_off[k], gg, 12);
            memcpy(rec + REC_FIX, ff, 12);
            eu_fields(rec, &g_conf.eu);
        }
        memcpy(g, rec + REC_L, 12);
        memcpy(fp, rec + REC_FIX, 12);
        const double lg = sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]), lf = sqrt(fp[0] * fp[0] + fp[1] * fp[1] + fp[2] * fp[2]);
        CHECK(fabs(lg - hypot(0.1, 2)) < 1e-5 && fabs(lf - hypot(0.1, 0.6)) < 1e-5 && fabsf(g[0]) < 0.1f,
              "  eu_field: jitter damped, field lengths kept (%.4f, %.4f)", lg, lf);
        float bad[3] = {NAN, 0, -1};
        memcpy(rec + REC_R, bad, 12);
        eu_fields(rec, &g_conf.eu);
        CHECK(!g_eu_st[1].have && g_eu_st[0].have, "  an invalid field resets only its own filter");
        g_conf.eu = (EuroCfg){1.0f, 0.1f, 1.0f, 1};
        eu_fields(rec, &g_conf.eu);
        CHECK(g_eu_st[0].have && !g_eu_st[1].have && g_eu_st[0].t == g_eu_st[2].t && g_eu_cur.beta == 0.1f,
              "  a changed filter conf starts the filters afresh");
        g_conf.eu = (EuroCfg){0};
    }

    CHECK(geo_med3(1, 5, 3) == 3 && geo_med3(9, 2, 4) == 4 && geo_med3(2, 2, 7) == 2, "median of 3 offsets");

    // Re-centre STEADY rule
    {
        static double st_[400], sh_[400], sv_[400], sd_[400];
        static RcScratch w;
        for (int i = 0; i < 400; i++) {
            st_[i] = i / 72.0; sh_[i] = 1.5 + 0.1 * sin(i * 1.3); sv_[i] = -0.7 + 0.1 * cos(i * 0.7); sd_[i] = 50 + 2 * sin(i * 0.37);
        }
        double mh, mv, wh[400], wv[400];   // the 2.5 s window holds 181 samples at 72 Hz
        int k = 0;
        for (int i = 0; i < 400; i++)
            if (st_[i] >= 5.0 - 2.5 && st_[i] <= 5.0) { wh[k] = sh_[i]; wv[k] = sv_[i]; k++; }
        int okst = rc_steady(&w, st_, sh_, sv_, sd_, 0, 400, 5.0, &mh, &mv);
        CHECK(okst && mh == gm_median(wh, k) && mv == gm_median(wv, k), "steady rule: a steady 2.5 s passes, offsets = its medians (%.3f %.3f)", mh, mv);
        CHECK(rc_steady(&w, st_, sh_, sv_, sd_, 6, 400, 5.0, &mh, &mv), "  pupil noise +-2 px with dpx 6: steady");
        for (int i = 0; i < 400; i++) if (st_[i] < 3.6) sd_[i] -= 20;
        CHECK(!rc_steady(&w, st_, sh_, sv_, sd_, 6, 400, 5.0, &mh, &mv) && rc_steady(&w, st_, sh_, sv_, sd_, 0, 400, 5.0, &mh, &mv),
              "  a 20 px pupil step in the window: not steady with dpx 6, steady with dpx off");
        for (int i = 0; i < 400; i++) sd_[i] = NAN;
        CHECK(!rc_steady(&w, st_, sh_, sv_, sd_, 6, 400, 5.0, &mh, &mv), "  no pupil diameter with dpx on: not steady");
        for (int i = 0; i < 400; i++) sd_[i] = 50;
        for (int i = 0; i < 400; i++) if (st_[i] > 4.0) sh_[i] += 1.0;
        CHECK(!rc_steady(&w, st_, sh_, sv_, sd_, 0, 400, 5.0, &mh, &mv), "  a 1 deg step in the window: not steady");
        CHECK(!rc_steady(&w, st_, sh_, sv_, sd_, 0, 3, 5.0, &mh, &mv), "  too few samples: not steady");
    }

    // Vergence, head direction and publish geometry
    {
        GmOut a = {0}, b = {0};
        a.ch[0] = 32; a.ch[2] = -15; b.ch[0] = -32; b.ch[2] = -15;
        a.yaw = atan2(-32, 600 - 15) * GM_DEG; b.yaw = atan2(32, 600 - 15) * GM_DEG;
        double d = tier_diopters(&a, &b);
        CHECK(fabs(d - 1 / 0.6) < 1e-9, "rays meeting at 0.6 m: %.6f diopters", d);
        a.yaw = b.yaw = 3;
        CHECK(tier_diopters(&a, &b) == 0, "parallel rays: 0 diopters (far)");
        a.yaw = 5; b.yaw = -5;
        CHECK(tier_diopters(&a, &b) == 0, "diverging rays: 0 diopters (far)");
    }
    {
        GmOut o = {0};
        o.ch[0] = 32; o.ch[1] = -10; o.ch[2] = -20;
        double y = 10 / GM_DEG, p = -5 / GM_DEG, P[3] = {2000 * cos(p) * sin(y), 2000 * sin(p), -2000 * cos(p) * cos(y)};
        double q[3] = {P[0] - o.ch[0], P[1] - o.ch[1], P[2] - o.ch[2]};
        o.yaw = atan2(q[0], -q[2]) * GM_DEG; o.pitch = atan2(q[1], hypot(q[0], q[2])) * GM_DEG;
        double hy, hp;
        tier_headdir(&o, 2.0, &hy, &hp);
        CHECK(fabs(hy - 10) < 1e-9 && fabs(hp + 5) < 1e-9, "head direction of an eye ray at the dot distance: %.9f %.9f", hy, hp);
    }
    {
        static uint8_t r[REC_SIZE];
        float g[3] = {0, 0, -1}, fp[3] = {0, 0, -25};
        for (int k = 0; k < 4; k++) memcpy(r + (int[]){REC_L, REC_R, REC_L2, REC_R2}[k], g, 12);
        memcpy(r + REC_FIX, fp, 12);
        const TierOut v = {50, 10, -5, 0.8};
        seq_write(&g_tier_out.seq, &g_tier_out.v, &v, sizeof v);
        CHECK(!tier_publish(r, 51, &g_conf), "output 1 s old: record left alone");
        CHECK(tier_publish(r, 50.01, &g_conf), "fresh output: record written");
        float fx[3], L[3];
        memcpy(fx, r + REC_FIX, 12);
        memcpy(L, r + REC_L, 12);
        double len = sqrt(fx[0] * fx[0] + fx[1] * fx[1] + fx[2] * fx[2]), yy = atan2(fx[0], -fx[2]) * GM_DEG;
        double pp = atan2(fx[1], hypot(fx[0], fx[2])) * GM_DEG, lx = fx[0] + g_conf.tier.ipd / 2;
        double ly = atan2(L[0], -L[2]), want = atan2(lx, -fx[2]);
        CHECK(fabs(len - 0.8) < 1e-5 && fabs(yy - 10) < 1e-4 && fabs(pp + 5) < 1e-4 && fabs(ly - want) < 1e-5 &&
                  fabs(sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]) - 1) < 1e-6,
              "fixation point %.3f m at %.3f / %.3f deg; left eye field towards it", len, yy, pp);
        // With the filter: both fields of an eye get its one filtered direction, each keeping its own length
        const float g3[3] = {0, 0, -3};
        memcpy(r + REC_L2, g3, 12);
        g_conf.eu = (EuroCfg){1.0f, 0.0f, 1.0f, 1};
        for (int i = 0; i < 4; i++) {
            const double t = 60 + i / 72.0;
            memcpy(r + REC_T, &t, 8);
            const TierOut w = {t, i % 2 ? 12 : 8, -5, 0.8};
            seq_write(&g_tier_out.seq, &g_tier_out.v, &w, sizeof w);
            tier_publish(r, t + 0.01, &g_conf);
        }
        float L2[3];
        memcpy(fx, r + REC_FIX, 12);
        memcpy(L, r + REC_L, 12);
        memcpy(L2, r + REC_L2, 12);
        const double fy = atan2(fx[0], -fx[2]) * GM_DEG, n1 = sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
        const double n3 = sqrt(L2[0] * L2[0] + L2[1] * L2[1] + L2[2] * L2[2]);
        const double cosang = (L[0] * L2[0] + L[1] * L2[1] + L[2] * L2[2]) / (n1 * n3);
        CHECK(fy > 8.5 && fy < 11.5 && fabs(n1 - 1) < 1e-6 && fabs(n3 - 3) < 1e-6 && cosang > 1 - 1e-12 &&
                  g_eu_st[EU_L].have && g_eu_st[EU_R].have && g_eu_st[EU_FIX].have && !g_eu_st[EU_L2].have,
              "filtered publish: fixation yaw %.2f damped; left fields one direction, lengths %.6f and %.6f", fy, n1, n3);
        g_conf.eu = (EuroCfg){0};
    }

    // Conf file: each section reaches its thread only when it changed (an unrelated edit does not restart the slow
    // tier: no new wear, no new re-centre check); a missing file is the defaults, applied once.
    {
        char cp[] = "/tmp/unit_test_confXXXXXX";
        close(mkstemp(cp));
        g_cfg_path = cp;
        g_gate_tramp = fake_gate;   // the per-frame hook in place
        g_geo_started = 1;          // no geo thread: the test takes the handovers
        GeoHand *h;
        char mp[4096];   // the model conf, absolute (a relative geoconf is relative to the conf file)
        if (!realpath(argv[1], mp)) snprintf(mp, sizeof mp, "%s", argv[1]);
#define CONF(...) do { FILE *w = fopen(cp, "w"); fprintf(w, __VA_ARGS__); fclose(w); struct timespec tv[2] = {{0, UTIME_NOW}, {g_cfile.mtime + 1, 0}}; utimensat(AT_FDCWD, cp, tv, 0); load_cfg(); } while (0)
#define TAKE() (h = __atomic_exchange_n(&g_geo_pending, NULL, __ATOMIC_ACQ_REL))
        CONF("id a\ngeo 2\ngeoconf %s\neuro 1 0.6\nrecentre 2 20 12 3 6\n", mp);
        int ok1 = TAKE() && h->G && h->c.mode == 2 && g_conf.geo_mode == 2 && g_conf.eu.on && g_conf.rc.on && g_st && g_st->cal_on == 1;
        geo_hand_free(h);
        CHECK(ok1, "conf with geo 2, a model, euro and recentre: geo handed over, mode 2");
        RcSaved *ns = __atomic_exchange_n(&g_rc_saved_new, NULL, __ATOMIC_ACQ_REL);
        CHECK(ns != NULL, "  the saved re-centre loaded for the new id");
        free(ns);
        CONF("id a\ngeo 2\ngeoconf %s\neuro 2 0.6\nrecentre 2 20 12 3 6\nipd 0.07\n", mp);
        CHECK(!TAKE() && !__atomic_load_n(&g_rc_saved_new, __ATOMIC_ACQUIRE) && g_conf.eu.fmin == 2 && fabsf(g_conf.tier.ipd - 0.07f) < 1e-7f &&
                  g_conf.geo_mode == 2,
              "  euro and ipd changed: new values, no geo handover (no new wear), saved re-centre not reloaded");
        CONF("id b\ngeo 2 7.2\ngeoconf %s\neuro 2 0.6\n", mp);
        ok1 = TAKE() && h->c.rate == 7.2f && __atomic_load_n(&g_rc_saved_new, __ATOMIC_ACQUIRE) && !g_conf.rc.on;
        geo_hand_free(h);
        CHECK(ok1 && !strcmp(g_st->conf_id, "b"), "  rate and id changed: geo handed over, saved re-centre reloaded");
        free(__atomic_exchange_n(&g_rc_saved_new, NULL, __ATOMIC_ACQ_REL));
        unlink(cp);
        load_cfg();
        ok1 = TAKE() && h->c.mode == 0 && g_conf.geo_mode == 0 && !g_conf.eu.on && g_st->cal_on == 0 && !g_st->conf_id[0];
        geo_hand_free(h);
        const uint32_t sq = g_st->seq;
        load_cfg();
        CHECK(ok1 && !TAKE() && g_st->seq == sq, "conf file gone: everything back to the defaults once (geo off, filter off), not on every poll");
#undef CONF
#undef TAKE
        g_cfg_path = NULL;
        g_gate_tramp = NULL;
        g_conf = (ShimCfg)SHIM_CFG_DEF;
    }

    // Model conf validation (geo_load_model + gm_parse)
    {
        CHECK(accepted(NULL, NULL), "sample model conf accepted");
        GmConf *G = variant(NULL, NULL);
        CHECK(G && G->e[0].have_Ecal && G->e[1].have_Ecal && (G->keys & GM_KEYS_REQUIRED) == GM_KEYS_REQUIRED,
              "  its keys: all required present, Ecal read");
        free(G);
        CHECK(!accepted("R_fy ", "R_fx 276\n"), "a missing R_fy is not made up for by a repeated R_fx");
        CHECK(!accepted(NULL, "rc 7.8\n"), "a repeated global key refused");
        CHECK(!accepted("R_fy ", NULL), "a missing R_fy refused");
        CHECK(!accepted("R_fy ", "R_fy 0\n") && !accepted("L_cx ", "L_cx nan\n") && !accepted("R_D ", "R_D 0 0 nan 0 0\n"),
              "fy 0, cx NaN, a NaN distortion value: refused");
        CHECK(!accepted("kp ", "kp 9\n") && !accepted("kd ", "kd 0\n") && !accepted("vs ", "vs nan\n"), "kp >= rc, kd 0, vs NaN: refused");
        CHECK(!accepted("R_pos ", "R_pos 0 inf 0\n") && !accepted("L_Lu ", "L_Lu nan 0 0\n") && !accepted("R_mu ", "R_mu 1 0 0 0 0 nan\n"),
              "non-finite pos, LED or mu: refused");
        CHECK(accepted("sh_s ", "sh_s\t1.2\n"), "an optional key followed by a tab is read like one followed by a space");
        CHECK(!accepted("sh_s ", "sh_s 0.1\n"), "sh_s 0.1 refused");
        CHECK(!accepted("burst_hz ", "burst_hz 50\n"), "burst_hz 50 refused");
        CHECK(!accepted("R_Ecal ", "R_Ecal 1 2\n"), "R_Ecal with 2 values refused");
        GmConf g;
        CHECK(gm_parse(&g, "rc\n7.8\n") == -1, "a key without values does not take the next line's numbers");
    }

    // Shift detector: a restart reports its jump (the burst trigger) although sh_j is zeroed
    {
        GmConf *G = variant(NULL, NULL);
        G->sh_s = 1.2; G->sh_n = 3; G->sh_mm = 1; G->sh_k = 0; G->sh_kz = 1; G->sh_both = 0;
        static GmState st[2];
        memset(st, 0, sizeof st);
        gm_pair(st);
        GmOut out;
        double t = 1;
        for (int i = 0; i < 80; i++, t += 0.1) gm_frame(G, 0, &st[0], &k_good_f, t, &out);
        CHECK(st[0].n == 80 && out.jump_mm == 0, "shift detector: steady frames, no jump");
        inject_slip(&st[0], t);
        gm_frame(G, 0, &st[0], &k_good_f, t, &out);
        CHECK(st[0].restarts == 1 && st[0].sh_j == 0 && out.jump_mm > 2.5 && out.jump_mm < 3.5,
              "  a 3 mm shift restarts the window and reports %.2f mm (sh_j %.1f)", out.jump_mm, st[0].sh_j);
        free(G);
    }

    // Pupil reader guards
    {
        static GrCtx g;
        double gl[4];
        // At the image edge the ROI is clipped narrow: 249 rows x 125 columns fits GR_GL^2 but not ry[GR_GL + 6]
        CHECK(gr_glints(&g, 0, 200, 100, gl) == -1 && gr_glints(&g, 200, 200, 150, gl) == -1,
              "glint ROI taller or wider than GR_GL: refused (no spots)");
    }

    unlink(SHIM_STATUS_PATH);
    return check_done("unit_test");
}
