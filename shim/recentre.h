// Put-on re-centre (fast tier, gate hook thread):
// On new wear, drops offsets, waits eval_s of presence, then tests max_e |E_head - Ecal| vs thr_mm:
// <= thr -> NOTNEEDED; <= thr from saved fit -> REUSED; else -> WANT.
// Overlay shows a 2 m centre dot (SHIM_RC_PATH); after lead_s, checks 2.5 s STEADY window (four 1 s medians
// span <= 0.5 deg h/v; pupil diam <= dpx if > 0; |h|, |v| <= 8 deg, |vR - vL| <= 5 deg) -> APPLIED (saved
// with live head-frame E) or FAILED after cap_s. While WANT waits, settling back within thr_mm for eval_s
// resolves to NOTNEEDED / REUSED.
// Conf: `recentre thr_mm eval_s cap_s [lead_s [dpx]]`, `rcsave <path>` (file I/O on conf thread, keyed by conf id).
#ifndef RECENTRE_H
#define RECENTRE_H

#define RC_MAX_OFF 8.0                   // max accepted |h| or |v| re-centre offset (deg)
#define RC_MAX_VDIFF 5.0                 // max accepted |vR - vL| vertical disagreement (deg)

typedef struct { float thr_mm, eval_s, cap_s, lead_s, dpx; int on; } RcCfg;

// head-frame E (mm) and offsets (deg), model order [R, L]
typedef struct { int have; double E[2][3], off[2][2]; } RcSaved;
static RcSaved *g_rc_saved_new;            // conf thread -> gate hook (atomic exchange)
// Gate hook -> conf thread: the re-centre to save. The seqlock count doubles as a generation, so an APPLIED
// that lands while the conf thread is still writing the previous one is saved on its next poll, not lost.
static RcSaved g_rc_save_slot;
static uint32_t g_rc_save_seq, g_rc_save_done;   // done: conf thread, the seq last written to rcsave
static void rc_save_post(const RcSaved *s) { seq_write(&g_rc_save_seq, &g_rc_save_slot, s, sizeof *s); }
static int rc_save_pending(void) {
    return __atomic_load_n(&g_rc_save_seq, __ATOMIC_ACQUIRE) != __atomic_load_n(&g_rc_save_done, __ATOMIC_ACQUIRE);
}

static int rc_sane(const double o[2][2]) {
    for (int e = 0; e < 2; e++)
        for (int k = 0; k < 2; k++)
            if (!isfinite(o[e][k]) || fabs(o[e][k]) > RC_MAX_OFF) return 0;
    return fabs(o[0][1] - o[1][1]) <= RC_MAX_VDIFF;
}

// conf thread
static void rc_saved_load(const char *path, const char *id) {
    RcSaved *s = calloc(1, sizeof *s);
    if (!s) return;
    FILE *f = path[0] ? fopen(path, "re") : NULL;
    if (f) {
        char line[160], fid[48] = "";
        int got = 0;
        while (fgets(line, sizeof line, f)) {
            double a, b, c;
            if (conf_str(line, "id ", fid, sizeof fid)) continue;
            if (sscanf(line, "E R %lf %lf %lf", &a, &b, &c) == 3) { s->E[0][0] = a; s->E[0][1] = b; s->E[0][2] = c; got |= 1; }
            else if (sscanf(line, "E L %lf %lf %lf", &a, &b, &c) == 3) { s->E[1][0] = a; s->E[1][1] = b; s->E[1][2] = c; got |= 2; }
            else if (sscanf(line, "off R %lf %lf", &a, &b) == 2) { s->off[0][0] = a; s->off[0][1] = b; got |= 4; }
            else if (sscanf(line, "off L %lf %lf", &a, &b) == 2) { s->off[1][0] = a; s->off[1][1] = b; got |= 8; }
        }
        fclose(f);
        s->have = got == 15 && rc_sane(s->off) && gm_fin_lim(s->E[0], 3, 200) && gm_fin_lim(s->E[1], 3, 200) && id[0] && !strcmp(fid, id);
    }
    free(__atomic_exchange_n(&g_rc_saved_new, s, __ATOMIC_ACQ_REL));
}
// conf thread
static void rc_saved_write(const char *path, const RcSaved *s, const char *id) {
    if (!path[0]) return;
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen_w644(tmp);
    if (!f) { fprintf(stderr, "frame-eyecal shim: re-centre not saved (%s)\n", tmp); return; }
    fprintf(f, "# Frame-EyeCal: the last put-on re-centre for this calibration (written by the custom tracker)\nid %s\n", id);
    fprintf(f, "E R %.6f %.6f %.6f\nE L %.6f %.6f %.6f\n", s->E[0][0], s->E[0][1], s->E[0][2], s->E[1][0], s->E[1][1], s->E[1][2]);
    fprintf(f, "off R %.6f %.6f\noff L %.6f %.6f\n", s->off[0][0], s->off[0][1], s->off[1][0], s->off[1][1]);
    if (fclose(f) != 0 || rename(tmp, path) != 0) { fprintf(stderr, "frame-eyecal shim: re-centre not saved (%s)\n", path); unlink(tmp); }
}
// conf thread: write the newest posted re-centre if it was not written yet
static void rc_save_flush(const char *path, const char *id) {
    if (!rc_save_pending()) return;
    RcSaved s;
    const uint32_t q = seq_read(&g_rc_save_seq, &s, &g_rc_save_slot, sizeof s);
    if (!q) return; // gate hook mid-write: next poll
    rc_saved_write(path, &s, id);
    __atomic_store_n(&g_rc_save_done, q, __ATOMIC_RELEASE);
}

// Returns 1 stored, -1 refused, 0 other
static int rc_parse(const char *line, RcCfg *c) {
    if (strncmp(line, "recentre ", 9)) return 0;
    float thr_mm = 0, eval_s = 0, cap_s = 0, lead_s = 0.5f, dpx = 0, x = 0;
    int k = sscanf(line, "recentre %f %f %f %f %f %f", &thr_mm, &eval_s, &cap_s, &lead_s, &dpx, &x);
    if (k < 3 || k > 5 || !(thr_mm > 0 && thr_mm <= 10 && eval_s >= 2 && eval_s <= 60 && cap_s >= 3 && cap_s <= SHIM_RC_CAP_MAX_S && lead_s >= 0 &&
                            lead_s <= 5 && lead_s + 3 <= cap_s && dpx >= 0 && dpx <= 50))
        return -1;
    c->thr_mm = thr_mm; c->eval_s = eval_s; c->cap_s = cap_s; c->lead_s = lead_s; c->dpx = dpx; c->on = 1;
    return 1;
}

// Overlay SHIM_RC_PATH seqlock: mapped by geo thread, read by gate hook
static ShimRcDot *g_rc_dot_map;   // __atomic: the geo thread maps it, the gate hook reads it
static double g_rc_map_try;
static void rc_poll_map(double now) {
    if (__atomic_load_n(&g_rc_dot_map, __ATOMIC_RELAXED) || now - g_rc_map_try < 1.0) return;
    g_rc_map_try = now;
    int fd = open(SHIM_RC_PATH, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;   // the overlay's file: ours, regular
    if (fstat(fd, &st) != 0 || !own_reg(&st) || st.st_size < (off_t)sizeof(ShimRcDot)) {
        close(fd);
        return;
    }
    void *p = mmap(NULL, sizeof(ShimRcDot), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p != MAP_FAILED) __atomic_store_n(&g_rc_dot_map, (ShimRcDot *)p, __ATOMIC_RELEASE);
}
static int rc_dot_read(ShimRcDot *d) {
    ShimRcDot *m = __atomic_load_n(&g_rc_dot_map, __ATOMIC_ACQUIRE);
    if (!m) return 0;
    if (!seq_read(&m->seq, d, m, sizeof *d)) return 0;
    return d->magic == SHIM_RC_MAGIC;
}

#define RC_GAP_S 3.0                     // fast-tier eyes-gone gap restarting eval_s
#define RC_N 4608                        // 30 s @ <= 153 fps
_Static_assert(RC_N >= SHIM_RC_CAP_MAX_S * 153, "RC_N too small for SHIM_RC_CAP_MAX_S");
typedef struct { double bh[RC_N], bv[RC_N], ch[RC_N / 4], cv[RC_N / 4], cd[RC_N / 4]; } RcScratch;
typedef struct {
    uint32_t wear, req;
    int state, have_wear, have_back, dirty;
    double t_wear, t_seen, t_dot, next_check, t_state;   // t_seen: first frame with both eyes in snapshot (-1 before)
    double t_both, t_back;
    float dE;
    double off[2][2];                      // model order [R, L]; {h, v} deg
    double Eh[2][3];                       // head frame (mm)
    RcSaved saved;
    int n[2];
    double st[2][RC_N], sh[2][RC_N], sv[2][RC_N], sd[2][RC_N];   // t, h, v (deg), pupil diam (px)
    RcScratch scr;                                               // rc_steady work space
} RcState;
static RcState g_rc;

static int rc_first(const double *t, int n, double a) {
    int lo = 0, hi = n;
    while (lo < hi) { int m = (lo + hi) / 2; if (t[m] < a) lo = m + 1; else hi = m; }
    return lo;
}
// STEADY check on [end - 2.5, end]; returns 1 and medians if stable
static int rc_steady(RcScratch *w, const double *t, const double *h, const double *v, const double *dm, double dpx, int n,
                     double end, double *mh, double *mv) {
    double *bh = w->bh, *bv = w->bv;
    int k = 0;
    for (int i = rc_first(t, n, end - 2.5); i < n && t[i] <= end; i++) { bh[k] = h[i]; bv[k] = v[i]; k++; }
    if (k < 5) return 0;
    double hmin = INFINITY, hmax = -INFINITY, vmin = INFINITY, vmax = -INFINITY, dmin = INFINITY, dmax = -INFINITY;
    int nm = 0;
    for (int j = 0; j < 4; j++) {
        double *ch = w->ch, *cv = w->cv, *cd = w->cd;
        double a = end - 2.5 + 0.5 * j;
        int m = 0, dbad = 0;
        for (int i = rc_first(t, n, a); i < n && m < RC_N / 4 && t[i] < a + 1; i++) {
            ch[m] = h[i]; cv[m] = v[i]; cd[m] = dm[i]; dbad |= !isfinite(dm[i]); m++;
        }
        if (m < 3) continue;
        double x = gm_median(ch, m), y = gm_median(cv, m);
        if (dpx > 0) {   // a window with a missing diameter fails the stability check (fmin/fmax would skip a NaN)
            if (dbad) dmin = NAN;
            else if (!isnan(dmin)) { const double z = gm_median(cd, m); dmin = fmin(dmin, z); dmax = fmax(dmax, z); }
        }
        hmin = fmin(hmin, x); hmax = fmax(hmax, x); vmin = fmin(vmin, y); vmax = fmax(vmax, y); nm++;
    }
    if (nm < 3 || hmax - hmin > 0.5 || vmax - vmin > 0.5) return 0;
    if (dpx > 0 && !(dmax - dmin <= dpx)) return 0;
    *mh = gm_median(bh, k); *mv = gm_median(bv, k);
    return 1;
}
static void rc_set(int state, double t) { g_rc.state = state; g_rc.t_state = t; g_rc.dirty = 1; }
// Also called when geo turns off so a stale WANT doesn't keep overlay prompting
static void rc_off(double t) {
    if (g_rc.state != SHIM_RC_OFF) { rc_set(SHIM_RC_OFF, t); memset(g_rc.off, 0, sizeof g_rc.off); }
    g_rc.have_wear = 0;
}

static int rc_eval_eh(const TierSnap *sn, const RcSaved *saved, double Eh[2][3], double *dE, double *dS) {
    double m = 0, ms = 0;
    for (int e = 0; e < 2; e++) {
        const GmEye *g = &sn->G.e[e];
        double q = 0, qs = 0;
        gm_to_head(g->Rm, g->pos, sn->E[e], Eh[e]);
        if (!gm_fin_lim(Eh[e], 3, 200)) return 0;
        for (int i = 0; i < 3; i++) {
            double h = Eh[e][i] - g->Ecal[i], hs = Eh[e][i] - saved->E[e][i];
            q += h * h; qs += hs * hs;
        }
        m = fmax(m, sqrt(q)); ms = fmax(ms, sqrt(qs));
    }
    *dE = m; *dS = ms;
    return 1;
}

static void rc_store_eh(RcState *R, const double Eh[2][3], double dE) {
    memcpy(R->Eh, Eh, sizeof R->Eh);
    R->dE = (float)dE;
}
// The put-on test on this wear's eye positions: 1 within thr_mm of the calibration's, 2 of the saved re-centre's,
// 0 neither, -1 not usable. Eh: head-frame E; dE: max |E - Ecal|.
static int rc_match(const RcState *R, const RcCfg *cf, const TierSnap *sn, double Eh[2][3], double *dE) {
    double dS;
    if (!rc_eval_eh(sn, &R->saved, Eh, dE, &dS)) return -1;
    return *dE <= cf->thr_mm ? 1 : R->saved.have && dS <= cf->thr_mm ? 2 : 0;
}
// Ends a put-on test: 1 not needed, 2 the saved re-centre reused, 0 a dot wanted
static void rc_resolve(RcState *R, int match, const double Eh[2][3], double dE, double t) {
    rc_store_eh(R, Eh, dE);
    R->have_back = 0;
    if (match == 1) rc_set(SHIM_RC_NOTNEEDED, t);
    else if (match == 2) {
        memcpy(R->off, R->saved.off, sizeof R->off);
        rc_set(SHIM_RC_REUSED, t);
    } else rc_set(SHIM_RC_WANT, t);
}
// cf: the gate hook's copy of the re-centre conf
static void rc_frame(double t, const RcCfg *cf, const TierSnap *sn, const GmOut mo[2], const int ok[2]) {
    RcState *R = &g_rc;
    RcSaved *ns = __atomic_exchange_n(&g_rc_saved_new, NULL, __ATOMIC_ACQ_REL);
    if (ns) { if (!rc_save_pending()) R->saved = *ns; free(ns); }   // an unsaved APPLIED is newer than the file
    if (!cf->on || !sn->G.e[0].have_Ecal || !sn->G.e[1].have_Ecal) {
        rc_off(t);
        return;
    }
    if (!R->have_wear || sn->wear != R->wear) {
        R->wear = sn->wear; R->have_wear = 1; R->have_back = 0; R->req++; R->t_wear = t; R->t_seen = -1; R->n[0] = R->n[1] = 0; R->dE = -1;
        memset(R->off, 0, sizeof R->off);
        rc_set(SHIM_RC_WAIT, t);
    }
    ShimRcDot d;
    double Eh[2][3], dE;
    const int both_ok = ok[0] && ok[1], both_have = sn->have[0] && sn->have[1];
    const int gap = t - R->t_both > RC_GAP_S;   // eyes gone > RC_GAP_S within the wear (before a new wear is seen)
    if (both_ok) R->t_both = t;
    switch (R->state) {
    case SHIM_RC_WAIT:
        if (gap) R->t_seen = -1;   // restart eval_s: do not test a stale E
        if (R->t_seen < 0 && both_have && both_ok) R->t_seen = t;
        if (R->t_seen >= 0 && t - R->t_seen >= cf->eval_s && both_have) {
            const int m = rc_match(R, cf, sn, Eh, &dE);
            if (m >= 0) rc_resolve(R, m, Eh, dE, t);
        }
        break;
    case SHIM_RC_WANT: {
        if (rc_dot_read(&d) && d.req == R->req && d.shown && d.t_on > R->t_wear && t - d.t_on < 2.0) {
            R->t_dot = d.t_on; R->n[0] = R->n[1] = 0; R->next_check = d.t_on + cf->lead_s + 2.5;
            rc_set(SHIM_RC_DOT, t);
            break;
        }
        // While WANT waits (e.g. behind a game), the fit settling back to the calibrated or saved E for eval_s
        // resolves it without a dot.
        if (gap) R->have_back = 0;
        const int m = both_have ? rc_match(R, cf, sn, Eh, &dE) : -1;
        if (m <= 0) R->have_back = 0;
        else if (!R->have_back) {
            if (both_ok) { R->have_back = 1; R->t_back = t; }
        } else if (t - R->t_back >= cf->eval_s) rc_resolve(R, m, Eh, dE, t);
        break;
    }
    case SHIM_RC_DOT:
        if (!rc_dot_read(&d) || d.req != R->req || !d.shown) { R->have_back = 0; rc_set(SHIM_RC_WANT, t); break; }
        for (int e = 0; e < 2; e++)
            if (ok[e] && t >= R->t_dot + cf->lead_s && R->n[e] < RC_N) {
                double y, p;
                tier_headdir(&mo[e], 2.0, &y, &p);
                R->st[e][R->n[e]] = t; R->sh[e][R->n[e]] = y; R->sv[e][R->n[e]] = p; R->sd[e][R->n[e]] = sn->diam[e]; R->n[e]++;
            }
        if (t >= R->next_check) {
            R->next_check = t + 0.25;   // not += : no catch-up burst after a stall
            double o[2][2];
            if (rc_steady(&R->scr, R->st[0], R->sh[0], R->sv[0], R->sd[0], cf->dpx, R->n[0], t, &o[0][0], &o[0][1]) &&
                rc_steady(&R->scr, R->st[1], R->sh[1], R->sv[1], R->sd[1], cf->dpx, R->n[1], t, &o[1][0], &o[1][1]) &&
                rc_sane(o)) {
                double dS;
                if (both_have && rc_eval_eh(sn, &R->saved, Eh, &dE, &dS)) rc_store_eh(R, Eh, dE);
                memcpy(R->off, o, sizeof o);
                R->saved.have = 1;
                memcpy(R->saved.E, R->Eh, sizeof R->Eh);
                memcpy(R->saved.off, o, sizeof o);
                rc_save_post(&R->saved);
                rc_set(SHIM_RC_APPLIED, t);
                break;
            }
        }
        if (t - R->t_dot > cf->cap_s) rc_set(SHIM_RC_FAILED, t);
        break;
    default: break;
    }
}
#endif
