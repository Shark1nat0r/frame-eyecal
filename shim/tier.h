// Fast tier (gate hook, per camera frame): network pupil -> distorted px + slow-tier poff -> gm_gaze ->
// head-origin ray at vergence fixation distance -> blink hold -> seqlocked TierOut for publish.
// Publish writes REC_FIX (fixation pt, m), REC_L/REC_L2 and REC_R/REC_R2 (dirs) from +/-ipd/2, keeping vector lengths.
// Conf: `blink open_min drop max_s after_s short_s`, `open_min R L` (wins over blink's open_min), `dist tau dmax`, `ipd m`,
// `early deg lid_deg` (tier_early; 180 deg: off).
// The run-time conf (ShimCfg: tier, re-centre, filter, geo mode) is one seqlocked slot; each thread copies it whole.
#ifndef TIER_H
#define TIER_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "geo_model.h"
#include "euro.h"

typedef struct {
    float open_min[2], drop, max_s, after_s, short_s, dist_tau, dmax, ipd;
    float early_deg, early_lid;
} TierCfg;
#define TIER_DEF {{0.45f, 0.45f}, 0.05f, 0.5f, 0.045f, 0.1f, 0.2f, 4.0f, 0.0645f, 4.0f, 40.0f}
// Longest a held gaze (blink hold or both eyes excluded) is stamped after the last fresh one; then Valve's record.
#define TIER_CLOSED_MAX_S 1.0
#define TIER_GAZE_MAX_DEG 60.0   // per-eye solved yaw/pitch beyond this: rejected (extrapolation, not an eye)
static const TierCfg k_tier_def = TIER_DEF;

// Returns 1 stored, -1 refused, 0 not a tier line. Each sscanf reads one value more than the line takes, so
// surplus values refuse it. An `open_min` line goes to om (0: none) and wins over blink's in tier_parse_end.
static int tier_parse(const char *line, TierCfg *c, float om[2]) {
    float x = 0;
    if (!strncmp(line, "blink ", 6)) {
        float open_min = 0, drop = 0, max_s = 0, after_s = 0, short_s = 0;
        const int k = sscanf(line, "blink %f %f %f %f %f %f", &open_min, &drop, &max_s, &after_s, &short_s, &x);
        if (k != 5 || !(open_min > 0 && open_min < 1 && drop > 0 && drop < 0.5f && max_s > 0 && max_s <= 2 && after_s >= 0 &&
                        after_s <= 0.5f && short_s >= 0 && short_s <= max_s))
            return -1;
        c->open_min[0] = c->open_min[1] = open_min;
        c->drop = drop; c->max_s = max_s; c->after_s = after_s; c->short_s = short_s;
        return 1;
    }
    if (!strncmp(line, "open_min ", 9)) {
        float r = 0, l = 0;
        const int k = sscanf(line, "open_min %f %f %f", &r, &l, &x);
        if (k != 2 || !(r > 0 && r < 1 && l > 0 && l < 1)) return -1;
        om[0] = r; om[1] = l;
        return 1;
    }
    if (!strncmp(line, "dist ", 5)) {
        float tau = 0, dmax = 0;
        const int k = sscanf(line, "dist %f %f %f", &tau, &dmax, &x);
        if (k != 2 || !(tau >= 0 && tau <= 5 && dmax >= 0.5f && dmax <= 25)) return -1;
        c->dist_tau = tau; c->dmax = dmax;
        return 1;
    }
    if (!strncmp(line, "early ", 6)) {
        float deg = 0, lid = 0;
        if (sscanf(line, "early %f %f %f", &deg, &lid, &x) != 2 || !(deg >= 1 && deg <= 180 && lid >= 0 && lid <= 400)) return -1;
        c->early_deg = deg; c->early_lid = lid;
        return 1;
    }
    if (!strncmp(line, "ipd ", 4)) {
        float ipd = 0;
        if (sscanf(line, "ipd %f %f", &ipd, &x) != 1 || !(ipd >= 0.05f && ipd <= 0.08f)) return -1;
        c->ipd = ipd;
        return 1;
    }
    return 0;
}
// After the last line: a per-eye `open_min` line wins over blink's open_min, in any line order
static void tier_parse_end(TierCfg *c, const float om[2]) {
    if (om[0] > 0) { c->open_min[0] = om[0]; c->open_min[1] = om[1]; }
}

// Seqlocked slots (shim_proto.h): one writer copies a whole value in, readers copy it out (0: busy or never written)
static void seq_write(uint32_t *seq, void *dst, const void *src, size_t n) {
    shim_seq_begin(seq);
    memcpy(dst, src, n);
    shim_seq_end(seq);
}
static uint32_t seq_read(const uint32_t *seq, void *dst, const void *src, size_t n) { return shim_seq_read(seq, dst, src, n, 4); }

// Valve's network output per eye (11 floats): pupil x, y (undistorted normalised camera coordinates), openness
enum { NET_PX = 6, NET_PY = 7, NET_OPEN = 10, NET_N = 11 };
static int tier_open(const TierCfg *c, int e, float open, float px, float py) {
    return open >= c->open_min[e] && isfinite(px) && isfinite(py);
}

// Network output ring (gate hook -> geo thread), model eye order [0] R, [1] L.
// ft (RAW clock, s) lags camera timestamp by 8.85 ms across rates; adjacent frames >= 6.9 ms away (<= 144 fps).
#define TIER_NET_RING 64
typedef struct { uint32_t seq; double ft; float px[2], py[2], open[2]; } TierNet;
static TierNet g_tier_net[TIER_NET_RING];
static uint32_t g_tier_net_n;
static void tier_net_put(double ft, const float *eo[2]) {
    uint32_t n = g_tier_net_n;
    TierNet *r = &g_tier_net[n % TIER_NET_RING];
    __atomic_store_n(&r->seq, 2 * n + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    r->ft = ft;
    for (int e = 0; e < 2; e++) { r->px[e] = eo[e][NET_PX]; r->py[e] = eo[e][NET_PY]; r->open[e] = eo[e][NET_OPEN]; }
    __atomic_store_n(&r->seq, 2 * n + 2, __ATOMIC_RELEASE);
    __atomic_store_n(&g_tier_net_n, n + 1, __ATOMIC_RELEASE);
}
#define TIER_NET_LAG 0.00885
static int tier_net_at(double tc, TierNet *out) {
    uint32_t n = __atomic_load_n(&g_tier_net_n, __ATOMIC_ACQUIRE);
    for (uint32_t k = 0; k < 16 && k < n; k++) {
        uint32_t i = n - 1 - k;
        const TierNet *r = &g_tier_net[i % TIER_NET_RING];
        uint32_t s = __atomic_load_n(&r->seq, __ATOMIC_ACQUIRE);
        if (s != 2 * i + 2) continue;
        TierNet c = *r;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&r->seq, __ATOMIC_RELAXED) != s) continue;
        if (fabs(c.ft - (tc - TIER_NET_LAG)) < 0.002) { *out = c; return 1; }
        if (c.ft < tc - TIER_NET_LAG - 0.002) break;
    }
    return 0;
}

// Undistorted normalised cam coords -> upright reader px (left rows flipped; gm_ray flips back)
static void tier_project(const GmEye *e, double x, double y, double *u, double *v) {
    const double k1 = e->D[0], k2 = e->D[1], p1 = e->D[2], p2 = e->D[3], k3 = e->D[4], r2 = x * x + y * y;
    const double rad = 1 + r2 * (k1 + r2 * (k2 + r2 * k3));
    *u = e->fx * (x * rad + 2 * p1 * x * y + p2 * (r2 + 2 * x * x)) + e->cx;
    *v = e->fy * (y * rad + p1 * (r2 + 2 * y * y) + 2 * p2 * x * y) + e->cy;
    if (e->flip) *v = 399 - *v;
}

typedef struct {
    GmConf G;
    double E[2][3], o0[2][3], poff[2][2], diam[2];   // [0] R, [1] L
    int have[2];
    uint32_t wear;                                   // put-on counter (recentre.h)
} TierSnap;
static TierSnap g_tier_snap;
static uint32_t g_tier_snap_seq;
static void tier_snap_write(const TierSnap *s) { seq_write(&g_tier_snap_seq, &g_tier_snap, s, sizeof *s); }
// Leaves *s untouched on torn read
static uint32_t tier_snap_read(TierSnap *s) {
    TierSnap c;
    uint32_t q = seq_read(&g_tier_snap_seq, &c, &g_tier_snap, sizeof c);
    if (q) *s = c;
    return q;
}

// x: one eye's network output (NET_*)
static int tier_eye_gaze(const TierSnap *s, int e, const float *x, GmOut *o) {
    GmFeat f = {1, 0, 0, 0, s->diam[e], NAN, NAN, NAN, NAN, NAN, NAN};
    tier_project(&s->G.e[e], x[NET_PX], x[NET_PY], &f.px, &f.py);
    f.px += s->poff[e][0];
    f.py += s->poff[e][1];
    return gm_gaze(&s->G, e, s->E[e], s->o0[e], &f, o);
}

// Gaze from cornea centre ch (mm) -> head-origin yaw/pitch to ray intersection at radius D (m)
static void tier_headdir(const GmOut *o, double D, double *yaw, double *pitch) {
    double d[3];
    gm_dir(o->yaw, o->pitch, 1, d);
    double b = gm_dot(o->ch, d), R = 1000 * D;
    double disc = b * b - gm_dot(o->ch, o->ch) + R * R, s = -b + sqrt(disc > 0 ? disc : 0);
    double P[3] = {o->ch[0] + s * d[0], o->ch[1] + s * d[1], o->ch[2] + s * d[2]};
    gm_yawpitch(P, yaw, pitch);
}
// Horizontal-plane ray intersection in diopters (1/m); 0 if parallel/diverging
static double tier_diopters(const GmOut *a, const GmOut *b) {
    double ya = a->yaw / GM_DEG, yb = b->yaw / GM_DEG;
    double ua[2] = {sin(ya), -cos(ya)}, ub[2] = {sin(yb), -cos(yb)};
    double det = -ua[0] * ub[1] + ub[0] * ua[1];
    if (fabs(det) < 1e-9) return 0;
    double rx = b->ch[0] - a->ch[0], rz = b->ch[2] - a->ch[2], s = (-rx * ub[1] + ub[0] * rz) / det;
    double z = a->ch[2] + s * ua[1];
    return s > 0 && z < -1 ? 1000.0 / -z : 0;
}

#include "recentre.h"

// Run-time conf, written by the conf thread with conf_set; the gate hook, publish and geo threads each copy the whole
// at the top of a frame (conf_read). Tests (single thread) may assign g_conf directly: g_conf_seq starts even.
typedef struct {
    TierCfg tier;
    RcCfg rc;
    EuroCfg eu;
    int geo_mode;   // 0 off, 1 measure, 2 on; final (0 without a model or the per-frame hook)
    int one_eye;    // 0 both eyes; 1 right, 2 left only (SteamVR's "Track Dominant Eye Only"): tier_one_*
} ShimCfg;
#define SHIM_CFG_DEF {TIER_DEF, {0, 0, 0, 0, 0, 0}, {0, 0, 0, 0}, 0, 0}
static ShimCfg g_conf = SHIM_CFG_DEF;
static uint32_t g_conf_seq = 2;
static void conf_set(const ShimCfg *c) { seq_write(&g_conf_seq, &g_conf, c, sizeof *c); }
// Refreshes a thread's copy (kept as it was if the writer was busy) and returns it
static const ShimCfg *conf_read(ShimCfg *copy) {
    ShimCfg c;
    if (seq_read(&g_conf_seq, &c, &g_conf, sizeof c)) *copy = c;
    return copy;
}
static ShimCfg g_conf_gate = SHIM_CFG_DEF, g_conf_pub = SHIM_CFG_DEF, g_conf_geo = SHIM_CFG_DEF;   // per-thread copies

typedef struct {
    double last_bad, hold_start, open_since;
    int closed, holding, hold_seen;
} EyeGate;

typedef struct {
    double t, lv[2], out[2], dio, dio_t;
    double fresh_t;    // last fresh gaze
    int have_lv[2], holding, have_out, have_dio, used[2];   // holding: either eye in a blink hold; used: model order
    int early;         // the current blink hold ended early (tier_early)
    int hold_dead;     // since the last fresh gaze, a frame was neither fresh nor held and no lid closed after it
    EyeGate eg[2];
} TierState;
static TierState g_ts;
static struct { TierSnap s; uint32_t seq; } g_tier_cur;
#define TIER_CPU_EVERY 64   // fast tier thread CPU: one frame in this many is timed (the clock is a syscall)
static uint64_t g_tier_cpu_ns, g_tier_cpu_n;   // timed frames and their CPU time (relaxed atomics)
static uint64_t g_tier_n[SHIM_TIER_N], g_eye_n[2][SHIM_EYE_N], g_pub_n[SHIM_PUB_N];   // ShimStatus counters (relaxed atomics); g_eye_n model order
typedef struct { double t, yaw, pitch, dist; } TierOut;   // t: CLOCK_MONOTONIC
static struct { uint32_t seq; TierOut v; } g_tier_out;
static void tier_reset(void) {
    memset(&g_ts, 0, sizeof g_ts);
    const TierOut none = {0, NAN, NAN, 0};   // t = 0: too old to publish; seq keeps increasing (no reuse)
    seq_write(&g_tier_out.seq, &g_tier_out.v, &none, sizeof none);
}
static double tier_ema_a(double dt, double tau) { return dt > 0 && tau > 0 ? 1.0 - exp(-dt / tau) : 1.0; }
static double tier_dist(void) { return g_ts.have_dio ? 1.0 / g_ts.dio : 2.0; }

// Per-eye openness and blink/wink gate: keeps a closed eye excluded across lid flickers (hysteresis + reopen
// settle) and gives the open eye its own independent blink hold during single-eye tracking.
typedef struct { int raw_open, hold, excl; } EyeGateOut;
static EyeGateOut tier_eye_gate(const TierCfg *c, TierState *S, int e, const float *x, double t) {
    const float o = x[NET_OPEN];
    EyeGate *eg = &S->eg[e];
    const double squint_s = c->short_s > 0 ? c->short_s : c->max_s;
    EyeGateOut g;
    g.raw_open = tier_open(c, e, o, x[NET_PX], x[NET_PY]);
    double reopen_min = c->open_min[e] + c->drop;
    if (S->have_lv[e] && S->lv[e] - 0.5 * c->drop < reopen_min)
        reopen_min = fmax(c->open_min[e], S->lv[e] - 0.5 * c->drop);
    if (!g.raw_open) {
        eg->closed = 1;
        eg->open_since = 0;
    } else if (o < reopen_min) {
        eg->open_since = 0;
    } else {
        eg->closed = 0;
        if (eg->open_since == 0) eg->open_since = t;
        // Reopening into a sustained squint (>= reopen_min for > squint_s) clears closed-eye exclusion.
        if (eg->hold_seen && t - eg->open_since > squint_s) eg->hold_seen = 0;
    }
    const double lv_prev = S->have_lv[e] ? S->lv[e] : (g.raw_open ? o : NAN);
    const int eye_bad = !g.raw_open || eg->closed || (isfinite(lv_prev) && o < lv_prev - c->drop);
    if (eye_bad) eg->last_bad = t;
    int eh = eye_bad || (eg->last_bad > 0 && t - eg->last_bad <= c->after_s);
    if (eh) {
        if (!eg->holding) {
            eg->holding = 1; eg->hold_start = t; eg->hold_seen = 0;
        }
        if (!g.raw_open) eg->hold_seen = 1;
        if (t - eg->hold_start > (eg->hold_seen ? c->max_s : squint_s)) eh = 0;
    } else {
        eg->holding = 0; eg->hold_seen = 0;
    }
    g.hold = eh;
    g.excl = !g.raw_open || eg->closed || eg->hold_seen;
    return g;
}
// One eye's gaze; returns its SHIM_EYE_* outcome
static int tier_solve_eye(const TierSnap *sn, int have_snap, int e, const float *x, int excl, GmOut *mo) {
    if (excl) return isfinite(x[NET_PX]) && isfinite(x[NET_PY]) ? SHIM_EYE_EXCL : SHIM_EYE_NOPUPIL;
    if (!have_snap || !sn->have[e]) return SHIM_EYE_NOSNAP;
    if (!tier_eye_gaze(sn, e, x, mo)) return SHIM_EYE_SOLVE;
    return fabs(mo->yaw) <= TIER_GAZE_MAX_DEG && fabs(mo->pitch) <= TIER_GAZE_MAX_DEG ? SHIM_EYE_USED : SHIM_EYE_LIMIT;
}
// Fixation distance from both eyes' horizontal gaze (re-centre offsets applied), EMA in diopters
static void tier_vergence(const TierCfg *c, TierState *S, const GmOut mo[2], double t) {
    GmOut ra = mo[0], rb = mo[1];
    ra.yaw -= g_rc.off[0][0]; rb.yaw -= g_rc.off[1][0];
    double d = tier_diopters(&ra, &rb), lo = 1.0 / c->dmax;
    d = gm_clamp(d, lo, 5);
    if (!S->have_dio || t - S->dio_t > 1.0) S->dio = d;
    else S->dio += tier_ema_a(t - S->dio_t, c->dist_tau) * (d - S->dio);
    S->have_dio = 1; S->dio_t = t;
}
// Both eyes' mean head-origin yaw/pitch (re-centre offsets applied) at distance D; 0 if no eye is ok or it is past the limit
static int tier_fuse(const GmOut mo[2], const int ok[2], double D, double out[2]) {
    const int n = ok[0] + ok[1];
    double sy = 0, sp = 0;
    for (int e = 0; e < 2; e++) if (ok[e]) { double y, p; tier_headdir(&mo[e], D, &y, &p); sy += y - g_rc.off[e][0]; sp += p - g_rc.off[e][1]; }
    if (!n) return 0;
    out[0] = sy / n; out[1] = sp / n;
    return fabs(out[0]) <= TIER_GAZE_MAX_DEG && fabs(out[1]) <= TIER_GAZE_MAX_DEG;   // the re-centre offsets can take it past (publish refuses)
}
// Ends a blink hold early if the eyes moved during the blink; 1: out is the live gaze. A low lid pulls the measured gaze
// down, half as much sideways and never up: that pull does not count as a move.
static int tier_early(const TierCfg *c, TierState *S, const TierSnap *sn, const float *eo[2], const EyeGateOut g[2], double t, double out[2]) {
    const int both_excl = g[0].excl && g[1].excl, seen = S->eg[0].hold_seen || S->eg[1].hold_seen;
    int both = (S->holding || both_excl) && S->have_out && !S->hold_dead && t - S->fresh_t <= TIER_CLOSED_MAX_S;
    for (int e = 0; e < 2; e++) {
        const EyeGate *eg = &S->eg[e];
        both &= g[e].raw_open && (seen || (!eg->closed && eg->open_since > 0));
        if (!both_excl && eg->hold_seen && t - eg->hold_start > c->max_s) both = 0;
    }
    if (!both) { S->early = 0; return 0; }
    GmOut mo[2];
    const int ok[2] = {tier_solve_eye(sn, g_tier_cur.seq != 0, 0, eo[0], 0, &mo[0]) == SHIM_EYE_USED,
                       tier_solve_eye(sn, g_tier_cur.seq != 0, 1, eo[1], 0, &mo[1]) == SHIM_EYE_USED};
    if (!ok[0] || !ok[1] || !tier_fuse(mo, ok, tier_dist(), out)) return 0;
    const double lid = 0.5 * (fmax(0, S->lv[0] - eo[0][NET_OPEN]) + fmax(0, S->lv[1] - eo[1][NET_OPEN]));
    const double pull = c->early_lid * lid, dy = out[0] - S->out[0], dp = out[1] - S->out[1];
    if (hypot(fmax(0, fabs(dy) - 0.5 * pull), dp < 0 ? fmin(0, dp + pull) : dp) > c->early_deg) S->early = 1;
    return S->early;
}
static int tier_kind(const TierState *S, int on, int fresh, int held, int held_ok) {
    if (!S->have_out || !on) return SHIM_TIER_OFF;
    if (fresh) return SHIM_TIER_FRESH;
    if (!held) return SHIM_TIER_NONE;
    if (S->hold_dead) return SHIM_TIER_DEAD;
    return held_ok ? SHIM_TIER_HELD : SHIM_TIER_CAP;
}

// One-eye mode (conf `one_eye`): the tracked eye stands in for both, so every two-eye rule below sees the same eye twice
// and the other eye is never read. Nothing here runs in two-eye mode.
// Returns 1 stored, -1 refused, 0 another line
static int tier_one_parse(const char *line, int *one_eye) {
    if (strncmp(line, "one_eye ", 8)) return 0;
    char c = 0, x = 0;
    if (sscanf(line, "one_eye %c %c", &c, &x) != 1 || (c != 'R' && c != 'L')) return -1;
    *one_eye = c == 'R' ? 1 : 2;
    return 1;
}
// After the last conf line: the tracked eye's openness floor for both, a fixed 2 m
static void tier_one_cfg(ShimCfg *c) {
    if (!c->one_eye) return;
    const int e = c->one_eye - 1;
    c->tier.open_min[1 - e] = c->tier.open_min[e];
    c->tier.dmax = 2;   // one eye cannot tell the distance: the same ray twice always gives dmax
}
static const TierSnap *tier_one_snap(const TierSnap *s, int e) {
    static TierSnap m;   // gate thread
    m = *s;
    const int x = 1 - e;
    m.G.e[x] = s->G.e[e];
    m.have[x] = s->have[e];
    m.diam[x] = s->diam[e];
    memcpy(m.E[x], s->E[e], sizeof m.E[x]);
    memcpy(m.o0[x], s->o0[e], sizeof m.o0[x]);
    memcpy(m.poff[x], s->poff[e], sizeof m.poff[x]);
    return &m;
}
static int g_tier_one;   // gate thread: the one_eye the tier state belongs to

// eo: network output (NET_*), model order [0] R, [1] L; t: CLOCK_MONOTONIC (s); on: geo mode 2
static void tier_frame(const float *eo[2], double t, int on) {
    const ShimCfg *cf = conf_read(&g_conf_gate);
    const TierCfg *c = &cf->tier;
    TierState *S = &g_ts;
    static unsigned k_cpu;   // gate thread
    const int timed = k_cpu++ % TIER_CPU_EVERY == 0;
    const double c0 = timed ? clock_s(CLOCK_THREAD_CPUTIME_ID) : 0;
    if (cf->one_eye != g_tier_one) {   // the re-centre offsets belong to the old mode too: a new put-on test
        tier_reset();
        rc_off(t);
        g_tier_one = cf->one_eye;
    }
    const float *one[2];
    if (cf->one_eye) { one[0] = one[1] = eo[cf->one_eye - 1]; eo = one; }
    double dt = S->t > 0 ? t - S->t : 0;
    if (dt < 0 || dt > 2.0) { tier_reset(); dt = 0; }
    S->t = t;
    if (__atomic_load_n(&g_tier_snap_seq, __ATOMIC_RELAXED) != g_tier_cur.seq) {
        uint32_t q = tier_snap_read(&g_tier_cur.s);
        if (q) g_tier_cur.seq = q;
    }
    const TierSnap *sn = cf->one_eye ? tier_one_snap(&g_tier_cur.s, cf->one_eye - 1) : &g_tier_cur.s;
    EyeGateOut g[2];
    GmOut mo[2];
    int ok[2];
    for (int e = 0; e < 2; e++) {
        g[e] = tier_eye_gate(c, S, e, eo[e], t);
        const int why = tier_solve_eye(sn, g_tier_cur.seq != 0, e, eo[e], g[e].excl, &mo[e]);
        S->used[e] = ok[e] = why == SHIM_EYE_USED;
        __atomic_add_fetch(&g_eye_n[e][why], 1, __ATOMIC_RELAXED);
    }
    // S->out is the gaze a hold keeps
    const int hold = S->holding = g[0].hold || g[1].hold;
    // Track baseline openness per eye only when open and outside a hold/closure so blinks and
    // closed-eye flickers don't drag lv down, while sustained squints still adapt after short_s.
    const double a_lv = tier_ema_a(dt, 1.0);
    for (int e = 0; e < 2; e++) {
        const float o = eo[e][NET_OPEN];
        if (!g[e].hold && !g[e].excl) {   // excl covers !raw_open
            if (!S->have_lv[e]) { S->lv[e] = o; S->have_lv[e] = 1; }
            else S->lv[e] += a_lv * (o - S->lv[e]);
        }
    }
    rc_frame(t, &cf->rc, sn, mo, ok);
    if (ok[0] && ok[1] && !hold) tier_vergence(c, S, mo, t);
    const double D = tier_dist();
    double yp[2];
    const int early = tier_early(c, S, sn, eo, g, t, yp);
    const int fresh = early || (!hold && tier_fuse(mo, ok, D, yp));
    // Lid dip, or not yet past reopen_min: the live gaze goes out but is not kept, as it may be a closing lid's pull or a
    // closed lid's flicker
    const int dip = early && ((!S->eg[0].hold_seen && !S->eg[1].hold_seen) || S->eg[0].closed || S->eg[1].closed);
    if (fresh && !dip) { S->out[0] = yp[0]; S->out[1] = yp[1]; S->have_out = 1; S->fresh_t = t; S->hold_dead = 0; }
    // The held value replaces Valve's closed-lid fallback for at most TIER_CLOSED_MAX_S after the last fresh gaze
    // (published until 0.25 s later). After a frame that is neither fresh nor held, only a closing lid (an eye
    // holding without raw openness) re-arms it: a lifted headset flickers openness across lv - drop and would
    // otherwise re-stamp the held value on each flicker.
    const int held = S->holding || (g[0].excl && g[1].excl);
    if (!fresh && !held) S->hold_dead = 1;
    else if ((g[0].hold && !g[0].raw_open) || (g[1].hold && !g[1].raw_open)) S->hold_dead = 0;
    const int held_ok = held && !S->hold_dead && t - S->fresh_t <= TIER_CLOSED_MAX_S;
    if (S->have_out && on && (fresh || held_ok)) {
        TierOut v = {t, dip ? yp[0] : S->out[0], dip ? yp[1] : S->out[1], D};
        seq_write(&g_tier_out.seq, &g_tier_out.v, &v, sizeof v);
    }
    __atomic_add_fetch(&g_tier_n[tier_kind(S, on, fresh, held, held_ok)], 1, __ATOMIC_RELAXED);
    if (timed) {
        __atomic_add_fetch(&g_tier_cpu_ns, (uint64_t)(1e9 * (clock_s(CLOCK_THREAD_CPUTIME_ID) - c0)), __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_tier_cpu_n, 1, __ATOMIC_RELAXED);
    }
}
static int tier_out_read(TierOut *o) { return seq_read(&g_tier_out.seq, o, &g_tier_out.v, sizeof *o) != 0; }

// Publish (S2C mutex held): writes record from TierOut; returns 1 if written
// SHIM_PUB_* for the last TierOut (have: one was read)
static int tier_pub_why(int have, const TierOut *o, double now) {
    if (!have || !(now - o->t < 0.25 && now - o->t > -0.05)) return SHIM_PUB_OLD;
    if (!(fabs(o->yaw) <= TIER_GAZE_MAX_DEG) || !(fabs(o->pitch) <= TIER_GAZE_MAX_DEG)) return SHIM_PUB_LIMIT;
    return !(o->dist > 0.1 && o->dist < 30) ? SHIM_PUB_DIST : SHIM_PUB_OURS;
}
// Both direction fields of an eye (REC_L/REC_L2, REC_R/REC_R2) get its one direction, each keeping its own length.
// cf->eu.on: the direction and the fixation point go through the filter first.
static int tier_publish(uint8_t *rec, double now, const ShimCfg *cf) {
    TierOut o;
    const int have = tier_out_read(&o), why = tier_pub_why(have, &o, now);
    __atomic_add_fetch(&g_pub_n[why], 1, __ATOMIC_RELAXED);
    if (why != SHIM_PUB_OURS) return 0;
    const EuroCfg *eu = cf->eu.on ? &cf->eu : NULL;
    const double t = eu ? eu_begin(rec, eu) : 0;
    double P[3];
    gm_dir(o.yaw, o.pitch, o.dist, P);
    float out[3] = {(float)P[0], (float)P[1], (float)P[2]};
    memcpy(rec + REC_FIX, out, 12);
    if (eu) eu_field(rec, EU_FIX, eu, t);
    for (int e = 0; e < 2; e++) {   // 0: left eye (-ipd/2), 1: right
        const double ex = e ? cf->tier.ipd / 2.0 : -cf->tier.ipd / 2.0, d[3] = {P[0] - ex, P[1], P[2]};
        const double dl = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        double u[3] = {d[0] / dl, d[1] / dl, d[2] / dl};
        if (eu) eu_dir(&g_eu_st[e ? EU_R : EU_L], eu, t, u);
        const int offs[2] = {e ? REC_R : REC_L, e ? REC_R2 : REC_L2};
        for (int f = 0; f < 2; f++) {
            float g[3];
            memcpy(g, rec + offs[f], 12);
            float len = sqrtf(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
            if (!isfinite(len) || !(len > 1e-3f)) len = 1.0f;
            const float w[3] = {(float)(u[0] * len), (float)(u[1] * len), (float)(u[2] * len)};
            memcpy(rec + offs[f], w, 12);
        }
    }
    return 1;
}
#endif
