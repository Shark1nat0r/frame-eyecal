// 3D geometric eye model (per eye, allocation-free). Eye order: [0] right, [1] left.
// Pipeline: undistort -> 2-LED cornea centre -> refracted optical axis -> debiased E (window median) -> axis solve -> head gaze map.
#ifndef GEO_MODEL_H
#define GEO_MODEL_H
// Plain C header also included by C++ calibration fitter.
// NOLINTBEGIN
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define GM_RING 1024                    // 30 s @ 14.4 Hz = 432
#define GM_MAX_CORNEA_RES 2.5           // mm, max 2-LED reflection residual norm
#define GM_MAX_CORNEA_DIST 80.0         // mm, max physical |c| from camera
#define GM_MAX_EI_DIST 120.0            // mm, max physical |Ei| from camera

typedef struct {
    double fx, fy, cx, cy, D[5];        // D: k1 k2 p1 p2 k3
    double Rm[9], pos[3];               // head = Rm * cam + pos (Rm row-major, mm)
    double Lu[3], Ll[3];                // upper/lower LED, cam frame (mm)
    double B[18], mu[6];                // debias: Ei -= (f(o) - mu) * B; f = [1, ox, oy, ox^2, ox*oy, oy^2], B 6x3 row-major
    double C[14];                       // map: [1, x, y, x^2, x*y, y^2, diam/50] * C (7x2 row-major), x,y = axis yaw,pitch / 20
    int flip;                           // 1: upright features, camera rows inverted (left eye)
    double Ecal[3]; int have_Ecal;      // optional calibration wear E, head frame (mm)
} GmEye;

typedef struct { GmEye e[2]; double rc, kp, re, nc, kd, vs, win_s, max_misfit, sh_s, sh_mm, sh_kz, sh_k, sh_floor, sh_both, sh_n, burst_mm, burst_s, burst_hz;
                 unsigned long long keys; } GmConf;   // e[0] R, e[1] L; sh_*: shift detector (0 = off); burst_*: geo_live.h; keys: GM_K_* read by gm_parse

// gm_parse key bits: eye keys at GM_K_EYE(eye) + index in k_gm_eye_keys, globals at GM_K_GLOBAL + index in k_gm_keys
#define GM_EYE_NKEYS 14
#define GM_K_EYE(eye) ((eye) * GM_EYE_NKEYS)
#define GM_K_GLOBAL (2 * GM_EYE_NKEYS)
#define GM_BIT(i) (1ull << (i))
static const char *const k_gm_eye_keys[GM_EYE_NKEYS] = {"fx", "fy", "cx", "cy", "D", "Rm", "pos", "Lu", "Ll", "B", "mu", "C", "flip", "Ecal"};
static const char *const k_gm_keys[] = {"rc", "kp", "re", "nc", "kd", "vs", "win_s", "max_misfit", "sh_s", "sh_mm", "sh_kz", "sh_k",
                                        "sh_floor", "sh_both", "sh_n", "burst_mm", "burst_s", "burst_hz"};
enum { GM_EK_FLIP = 12, GM_EK_ECAL = 13 };   // k_gm_eye_keys indices read specially
#define GM_NGLOB_REQUIRED 8                   // k_gm_keys rc..max_misfit
#define GM_EYE_REQUIRED (GM_BIT(GM_EK_ECAL) - 1)                     // every eye key but Ecal (the last)
#define GM_KEYS_REQUIRED (GM_EYE_REQUIRED | (GM_EYE_REQUIRED << GM_EYE_NKEYS) | ((GM_BIT(GM_NGLOB_REQUIRED) - 1) << GM_K_GLOBAL))

typedef struct GmState {
    double t[GM_RING], Ei[GM_RING][3], o[GM_RING][3]; int head, n;   // ring of good glint frames, oldest at (head - n)
    double t_restart; int restarts;     // window excludes frames <= t_restart
    double sh_j, sh_tj;                 // last shift test: weighted jump (mm), time (sh_j is 0 after a restart: arms sh_both)
    struct GmState *peer;               // other eye for sh_both (link via gm_pair after memset)
    double v[3][GM_RING], w[3][GM_RING], u[3][GM_RING], vs[3][GM_RING];   // gm_frame work space (keeps it reentrant)
} GmState;
static inline void gm_pair(GmState *s) { s[0].peer = &s[1]; s[1].peer = &s[0]; }
static inline int gm_ring_at(const GmState *S, int j) { return (S->head - 1 - j + GM_RING) % GM_RING; }   // j-th newest

typedef struct {
    int ok, have_E, good_glints;
    double yaw, pitch;                  // gaze (deg, head frame, -z forward) from cornea centre ch
    double ch[3], E[3], misfit;         // cornea centre (head, mm), eye centre (cam, mm), misfit (mm)
    double o0[3];                       // window median axis (cam, unit)
    double jump_mm;                     // > 0: this frame restarted the window on a shift of this size (mm)
} GmOut;

// upright reader px
typedef struct { int ok, glints; double px, py, diam, gux, guy, glx, gly, spacing, vx; } GmFeat;

static inline double gm_dot(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static inline void gm_norm(double *a) { double n = sqrt(gm_dot(a, a)); a[0] /= n; a[1] /= n; a[2] /= n; }
#define GM_DEG 57.29577951308232         // degrees per radian
#define GM_NFO 6                        // debias features gm_fo
#define GM_NMAP 7                       // map row gm_map_row
// Debias features of an optical axis o (cam frame): [1, ox, oy, ox^2, ox oy, oy^2]
static inline void gm_fo(const double *o, double f[GM_NFO]) {
    f[0] = 1; f[1] = o[0]; f[2] = o[1]; f[3] = o[0] * o[0]; f[4] = o[0] * o[1]; f[5] = o[1] * o[1];
}
// Gaze map row of an axis direction (deg) and pupil diameter (px): [1, x, y, x^2, x y, y^2, diam / 50], x, y = yaw, pitch / 20
static inline void gm_map_row(double yaw, double pitch, double diam, double d[GM_NMAP]) {
    const double x = yaw / 20, y = pitch / 20;
    d[0] = 1; d[1] = x; d[2] = y; d[3] = x * x; d[4] = x * y; d[5] = y * y; d[6] = diam / 50;
}
// Camera -> head frame: h = Rm v (a direction), h = Rm v + pos (a point); head -> camera: v = Rm^T (h - pos).
// Rm row-major, pos in mm; h and v must not overlap.
static inline void gm_rot(const double *Rm, const double *v, double *h) {
    for (int k = 0; k < 3; k++) h[k] = Rm[3 * k] * v[0] + Rm[3 * k + 1] * v[1] + Rm[3 * k + 2] * v[2];
}
static inline void gm_to_head(const double *Rm, const double *pos, const double *v, double *h) {
    gm_rot(Rm, v, h);
    for (int k = 0; k < 3; k++) h[k] += pos[k];
}
static inline void gm_from_head(const double *Rm, const double *pos, const double *h, double *v) {
    const double d[3] = {h[0] - pos[0], h[1] - pos[1], h[2] - pos[2]};
    for (int j = 0; j < 3; j++) v[j] = Rm[j] * d[0] + Rm[3 + j] * d[1] + Rm[6 + j] * d[2];
}
// Head-frame angles (deg; -z forward, +x right, +y up) <-> a direction of length len
static inline void gm_yawpitch(const double *v, double *yaw, double *pitch) {
    *yaw = atan2(v[0], -v[2]) * GM_DEG;
    *pitch = atan2(v[1], hypot(v[0], v[2])) * GM_DEG;
}
static inline void gm_dir(double yaw, double pitch, double len, double v[3]) {
    double y = yaw / GM_DEG, p = pitch / GM_DEG, cp = cos(p);
    v[0] = len * cp * sin(y); v[1] = len * sin(p); v[2] = -len * cp * cos(y);
}
// 1 if all n values are finite and |v| < lim
static inline double gm_clamp(double x, double lo, double hi) { return x < lo ? lo : x > hi ? hi : x; }   // NaN passes
static inline int gm_fin_lim(const double *v, int n, double lim) { for (int i = 0; i < n; i++) if (!(fabs(v[i]) < lim)) return 0; return 1; }

// OpenCV undistortPoints (5 iterations)
static void gm_ray(const GmEye *e, double x, double y, double *v) {
    if (e->flip) y = 399 - y;
    double x0 = (x - e->cx) / e->fx, y0 = (y - e->cy) / e->fy, xx = x0, yy = y0;
    const double k1 = e->D[0], k2 = e->D[1], p1 = e->D[2], p2 = e->D[3], k3 = e->D[4];
    for (int i = 0; i < 5; i++) {
        double r2 = xx * xx + yy * yy, icdist = 1 / (1 + ((k3 * r2 + k2) * r2 + k1) * r2);
        if (icdist < 0) { xx = x0; yy = y0; break; }
        double dx = 2 * p1 * xx * yy + p2 * (r2 + 2 * xx * xx), dy = p1 * (r2 + 2 * yy * yy) + 2 * p2 * xx * yy;
        xx = (x0 - dx) * icdist; yy = (y0 - dy) * icdist;
    }
    v[0] = xx; v[1] = yy; v[2] = 1; gm_norm(v);
}

// ray u intersects cornea sphere (c, rc) -> hit q, outward unit normal n
static void gm_hit(double rc, const double *u, const double *c, double *q, double *n) {
    double b = gm_dot(u, c), disc = b * b - (gm_dot(c, c) - rc * rc), t = b - sqrt(disc > 0 ? disc : 0);
    for (int k = 0; k < 3; k++) { q[k] = t * u[k]; n[k] = (q[k] - c[k]) / rc; }
    gm_norm(n);
}

static void gm_reflect(double rc, const double *u, const double *c, double *q, double *r) {
    double n[3]; gm_hit(rc, u, c, q, n); double un = gm_dot(u, n);
    for (int k = 0; k < 3; k++) r[k] = u[k] - 2 * un * n[k];
}

static void gm_backproj(const GmConf *G, const double *u, const double *c, double *q, double *tr) {
    double n[3]; gm_hit(G->rc, u, c, q, n);
    double eta = 1 / G->nc, ci = -gm_dot(u, n), k2 = 1 - eta * eta * (1 - ci * ci), f = eta * ci - sqrt(k2 > 0 ? k2 : 0);
    for (int k = 0; k < 3; k++) tr[k] = eta * u[k] + f * n[k];
    gm_norm(tr);
}

static void gm_cornea_res(const GmConf *G, const GmEye *e, const double *uu, const double *ul, const double *c, double *res) {
    const double *Ls[2] = {e->Lu, e->Ll}, *us[2] = {uu, ul};
    for (int j = 0; j < 2; j++) {
        double q[3], r[3], d[3]; gm_reflect(G->rc, us[j], c, q, r);
        for (int k = 0; k < 3; k++) d[k] = Ls[j][k] - q[k];
        double dr = gm_dot(d, r); for (int k = 0; k < 3; k++) res[3 * j + k] = d[k] - dr * r[k];
    }
}

static int gm_solve3(double A[3][3], const double *b, double *x) {
    double M[3][4]; for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) M[i][j] = A[i][j]; M[i][3] = b[i]; }
    for (int c = 0; c < 3; c++) {
        int p = c; for (int i = c + 1; i < 3; i++) if (fabs(M[i][c]) > fabs(M[p][c])) p = i;
        if (!(fabs(M[p][c]) >= 1e-300)) return 0;   // also NaN
        if (p != c) for (int j = 0; j < 4; j++) { double t = M[c][j]; M[c][j] = M[p][j]; M[p][j] = t; }
        for (int i = c + 1; i < 3; i++) { double f = M[i][c] / M[c][c]; for (int j = c; j < 4; j++) M[i][j] -= f * M[c][j]; }
    }
    for (int i = 2; i >= 0; i--) { double s = M[i][3]; for (int j = i + 1; j < 3; j++) s -= M[i][j] * x[j]; x[i] = s / M[i][i]; }
    return 1;
}

// Gauss-Newton for cornea centre c from 2 glint-LED reflections; returns 1 if physical and residual <= GM_MAX_CORNEA_RES
static int gm_cornea(const GmConf *G, const GmEye *e, const double *uu, const double *ul, double *c) {
    for (int it = 0; it < 8; it++) {
        double r0[6], J[6][3], h = 1e-3;
        gm_cornea_res(G, e, uu, ul, c, r0);
        for (int k = 0; k < 3; k++) {
            double cc[3] = {c[0], c[1], c[2]}, r1[6]; cc[k] += h; gm_cornea_res(G, e, uu, ul, cc, r1);
            for (int i = 0; i < 6; i++) J[i][k] = (r1[i] - r0[i]) / h;
        }
        double A[3][3], b[3], s[3];
        for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) { A[i][j] = 0; for (int q = 0; q < 6; q++) A[i][j] += J[q][i] * J[q][j]; } A[i][i] += 1e-6;
                                      b[i] = 0; for (int q = 0; q < 6; q++) b[i] -= J[q][i] * r0[q]; }
        if (!gm_solve3(A, b, s)) return 0;
        for (int k = 0; k < 3; k++) c[k] += gm_clamp(s[k], -2, 2);
    }
    if (!isfinite(c[0]) || !isfinite(c[1]) || !isfinite(c[2]) || c[2] <= 0) return 0;
    if (gm_dot(c, c) > GM_MAX_CORNEA_DIST * GM_MAX_CORNEA_DIST) return 0;
    double r[6], s = 0;
    gm_cornea_res(G, e, uu, ul, c, r);
    for (int i = 0; i < 6; i++) s += r[i] * r[i];
    return isfinite(s) && s <= GM_MAX_CORNEA_RES * GM_MAX_CORNEA_RES;
}

// refracted pupil ray to pupil plane (distance kp from c)
static void gm_axis_through(const GmConf *G, const double *c, const double *pr, double *o) {
    double q[3], tr[3]; gm_backproj(G, pr, c, q, tr);
    double nt = ((q[0] - c[0]) * tr[0] + (q[1] - c[1]) * tr[1] + (q[2] - c[2]) * tr[2]) / G->rc;
    double z = G->rc * G->rc * nt * nt - (G->rc * G->rc - G->kp * G->kp), u = -G->rc * nt - sqrt(z > 0 ? z : 0);
    for (int k = 0; k < 3; k++) o[k] = q[k] + u * tr[k] - c[k];
    gm_norm(o);
}

static void gm_cross(const double *a, const double *b, double *c) { c[0] = a[1] * b[2] - a[2] * b[1]; c[1] = a[2] * b[0] - a[0] * b[2]; c[2] = a[0] * b[1] - a[1] * b[0]; }

static void gm_solve_res(const GmConf *G, const double *E, const double *pr, const double *o0, const double *u1, const double *u2,
                         const double *x, double *r, double *o, double *c) {
    for (int k = 0; k < 3; k++) o[k] = o0[k] + x[0] * u1[k] + x[1] * u2[k];
    gm_norm(o);
    double p0[3], q[3], tr[3], d[3];
    for (int k = 0; k < 3; k++) { c[k] = E[k] + G->re * o[k]; p0[k] = c[k] + G->kp * o[k]; }
    gm_backproj(G, pr, c, q, tr);
    for (int k = 0; k < 3; k++) d[k] = p0[k] - q[k];
    double dt = gm_dot(d, tr); for (int k = 0; k < 3; k++) d[k] -= dt * tr[k];
    r[0] = gm_dot(d, u1); r[1] = gm_dot(d, u2);
}

// 10 Gauss-Newton steps in tangent plane around o0; returns misfit (mm)
static double gm_solve_o(const GmConf *G, const double *E, const double *pr, const double *o0, double *o, double *c) {
    // Tangent basis from the camera axis, or from x when o0 is near it (cross product would vanish)
    double z[3] = {0, 0, 1}, x0[3] = {1, 0, 0}, u1[3], u2[3]; gm_cross(o0, fabs(o0[2]) < 0.9 ? z : x0, u1); gm_norm(u1); gm_cross(o0, u1, u2);
    double x[2] = {0, 0}, r0[2], h = 1e-4;
    for (int it = 0; it < 10; it++) {
        gm_solve_res(G, E, pr, o0, u1, u2, x, r0, o, c);
        double J[2][2];
        for (int k = 0; k < 2; k++) { double xx[2] = {x[0], x[1]}, r1[2], oo[3], cc[3]; xx[k] += h; gm_solve_res(G, E, pr, o0, u1, u2, xx, r1, oo, cc); J[0][k] = (r1[0] - r0[0]) / h; J[1][k] = (r1[1] - r0[1]) / h; }
        double det = J[0][0] * J[1][1] - J[0][1] * J[1][0]; if (det == 0) break;
        double s0 = (-r0[0] * J[1][1] + r0[1] * J[0][1]) / det, s1 = (-r0[1] * J[0][0] + r0[0] * J[1][0]) / det;
        x[0] += gm_clamp(s0, -0.2, 0.2); x[1] += gm_clamp(s1, -0.2, 0.2);
        if (fabs(s0) < 1e-10 && fabs(s1) < 1e-10) break;   // converged (by about the 4th step)
    }
    gm_solve_res(G, E, pr, o0, u1, u2, x, r0, o, c);
    return hypot(r0[0], r0[1]);
}

// Quickselect: the k-th smallest of v[0..n) (reorders v; afterwards v[0..k) <= v[k]). NaN-free input.
#define GM_SELECT(T, NAME) \
static T NAME(T *v, int n, int k) { \
    int lo = 0, hi = n - 1; \
    while (lo < hi) { \
        T piv = v[(lo + hi) / 2]; int i = lo, j = hi; \
        while (i <= j) { while (v[i] < piv) i++; while (v[j] > piv) j--; if (i <= j) { T t = v[i]; v[i] = v[j]; v[j] = t; i++; j--; } } \
        if (k <= j) hi = j; else if (k >= i) lo = i; else break; \
    } \
    return v[k]; \
}
GM_SELECT(double, gm_seld)
// Median (reorders v): the same value as sorting, without the sort
static double gm_median(double *v, int n) {
    double hi = gm_seld(v, n, n / 2); if (n % 2) return hi;
    double lo = v[0]; for (int i = 1; i < n / 2; i++) if (v[i] > lo) lo = v[i];
    return (lo + hi) / 2.0;
}

// Cornea centre c and finite optical axis o (camera frame) from a frame's two glints and pupil ray pr; 0 if none.
// Shared by gm_frame and the app's calibration fitter, which each apply their own Ei correction and gate.
static int gm_glint_axis(const GmConf *G, const GmEye *e, const GmFeat *f, const double *pr, double *c, double *o) {
    if (!(f->glints == 2 && isfinite(f->gux) && isfinite(f->guy) && isfinite(f->glx) && isfinite(f->gly) &&
          isfinite(f->spacing) && f->spacing > 0 && isfinite(f->vx) && f->vx > G->vs - 1)) return 0;
    double uu[3], ul[3], gm[3];
    gm_ray(e, f->gux, f->guy, uu); gm_ray(e, f->glx, f->gly, ul); gm_ray(e, (f->gux + f->glx) / 2, (f->guy + f->gly) / 2, gm);
    double d0 = G->kd * e->fx / f->spacing + G->rc;           // initial depth from glint spacing
    for (int k = 0; k < 3; k++) c[k] = d0 * gm[k];
    if (!gm_cornea(G, e, uu, ul, c)) return 0;
    gm_axis_through(G, c, pr, o);
    return isfinite(o[0]) && isfinite(o[1]) && isfinite(o[2]);
}
static int gm_gaze(const GmConf *G, int eye, const double *E, const double *o0, const GmFeat *f, GmOut *out);
static int gm_frame(const GmConf *G, int eye, GmState *S, const GmFeat *f, double t, GmOut *out) {
    const GmEye *e = &G->e[eye]; memset(out, 0, sizeof *out);
    if (!f->ok || !isfinite(f->px) || !isfinite(f->py)) return 0;
    double pr[3]; gm_ray(e, f->px, f->py, pr);
    double c[3], o[3];
    int good = gm_glint_axis(G, e, f, pr, c, o);
    if (good) {
        double fo[GM_NFO], Ei[3];
        gm_fo(o, fo);
        for (int k = 0; k < 3; k++) { Ei[k] = c[k] - G->re * o[k]; for (int j = 0; j < GM_NFO; j++) Ei[k] -= (fo[j] - e->mu[j]) * e->B[j * 3 + k]; }
        good = isfinite(Ei[0]) && isfinite(Ei[1]) && isfinite(Ei[2]) && gm_dot(Ei, Ei) <= GM_MAX_EI_DIST * GM_MAX_EI_DIST;
        if (good) {
            int i = S->head; S->t[i] = t; memcpy(S->Ei[i], Ei, sizeof Ei); memcpy(S->o[i], o, sizeof o);
            S->head = (S->head + 1) % GM_RING; if (S->n < GM_RING) S->n++;
        }
    }
    out->good_glints = good;
    double (*v)[GM_RING] = S->v, (*w)[GM_RING] = S->w; double E[3], o0[3]; int m;
    for (int pass = 0; pass < 2; pass++) {
        double tlo = t - G->win_s > S->t_restart ? t - G->win_s : S->t_restart; m = 0;
        for (int j = 0; j < S->n; j++) {
            int i = gm_ring_at(S, j); if (S->t[i] <= tlo) break;
            for (int k = 0; k < 3; k++) { v[k][m] = S->Ei[i][k]; w[k][m] = S->o[i][k]; }
            m++;
        }
        if (m < 5) return 0;
        // Shift detector: newest sh_s median vs window median (z weighted by sh_kz; optional Mahalanobis sh_k on
        // inliers within 3 mm + sh_floor^2*I; optional two-eye sh_both)
        double Es[3]; int ms = 0;
        if (pass == 0 && good && G->sh_s > 0) {
            double (*u)[GM_RING] = S->u;
            for (int j = 0; j < m; j++) { int i = gm_ring_at(S, j); if (S->t[i] <= t - G->sh_s) break; for (int k = 0; k < 3; k++) u[k][j] = S->Ei[i][k]; ms++; }
            if (ms >= (G->sh_n > 0 ? G->sh_n : 5) && ms < m) for (int k = 0; k < 3; k++) Es[k] = gm_median(u[k], ms);
            else ms = 0;
        }
        double (*vs)[GM_RING] = S->vs; // sort copies so v stays aligned as triples for covariance
        for (int k = 0; k < 3; k++) { memcpy(vs[k], v[k], sizeof(double) * m); E[k] = gm_median(vs[k], m); o0[k] = gm_median(w[k], m); }
        double Cv[3][3] = {{0}};
        if (ms && G->sh_k > 0) {
            int nc = 0;
            for (int j = 0; j < m; j++) {
                double d[3] = {v[0][j] - E[0], v[1][j] - E[1], v[2][j] - E[2]};
                if (gm_dot(d, d) > 9) continue;
                for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) Cv[a][b] += d[a] * d[b];
                nc++;
            }
            for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) Cv[a][b] = Cv[a][b] / (nc ? nc : 1) + (a == b) * G->sh_floor * G->sh_floor;
        }
        if (ms) {
            double d[3] = {Es[0] - E[0], Es[1] - E[1], Es[2] - E[2]}, dz = d[2] * G->sh_kz, x[3];
            double j = sqrt(d[0] * d[0] + d[1] * d[1] + dz * dz);
            int jump = G->sh_mm > 0 && j > G->sh_mm;
            if (jump && G->sh_k > 0) jump = gm_solve3(Cv, d, x) && sqrt(gm_dot(d, x)) > G->sh_k;   // Mahalanobis
            S->sh_j = j; S->sh_tj = t;
            GmState *P = S->peer;
            if (!jump && G->sh_both > 0 && P && j > G->sh_both && P->sh_tj > t - G->sh_s && P->sh_j > G->sh_both) {
                P->t_restart = t - G->sh_s; P->restarts++; P->sh_j = 0; jump = 1;
            }
            if (jump) { S->t_restart = t - G->sh_s; S->restarts++; S->sh_j = 0; out->jump_mm = j; continue; }
        }
        break;
    }
    gm_norm(o0);
    return gm_gaze(G, eye, E, o0, f, out);
}

// Gaze from fixed E, o0 (called per frame by fast tier); leaves out->good_glints untouched
static int gm_gaze(const GmConf *G, int eye, const double *E, const double *o0, const GmFeat *f, GmOut *out) {
    const GmEye *e = &G->e[eye];
    out->ok = 0;
    if (!isfinite(f->px) || !isfinite(f->py)) return 0;
    double pr[3]; gm_ray(e, f->px, f->py, pr);
    double o[3], c[3]; double mis = gm_solve_o(G, E, pr, o0, o, c);
    memcpy(out->E, E, sizeof out->E); memcpy(out->o0, o0, sizeof out->o0); out->have_E = 1; out->misfit = mis;
    double oh[3], d[GM_NMAP];
    gm_rot(e->Rm, o, oh);
    gm_to_head(e->Rm, e->pos, c, out->ch);
    double ay, ap;   // optical axis (head, deg)
    gm_yawpitch(oh, &ay, &ap);
    gm_map_row(ay, ap, f->diam, d);
    out->yaw = 0; out->pitch = 0;
    for (int j = 0; j < GM_NMAP; j++) { out->yaw += d[j] * e->C[j * 2]; out->pitch += d[j] * e->C[j * 2 + 1]; }
    out->ok = mis < G->max_misfit;
    return out->ok;
}

// Parse "key v1 ..." conf (R_/L_ eye keys + globals). Returns the number of keys (G->keys: which), or -1 on an
// unknown or repeated key or a wrong value count. Required keys: (G->keys & GM_KEYS_REQUIRED) == GM_KEYS_REQUIRED.
static int gm_parse(GmConf *G, const char *text) {
    memset(G, 0, sizeof *G); int nk = 0; const char *p = text;
    while (*p) {
        char key[32]; int used = 0;
        if (sscanf(p, "%31s%n", key, &used) != 1) break;
        p += used; double vals[32]; int nv = 0;
        while (nv < 32) { while (*p == ' ' || *p == '\t') p++; if (*p == '\n' || *p == '\r') break; char *end; double x = strtod(p, &end); if (end == p) break; vals[nv++] = x; p = end; }
        while (*p && *p != '\n') p++;
        if (*p) p++;
        if (key[0] == '#') continue;
        const int eye = (key[0] == 'R' && key[1] == '_') ? 0 : (key[0] == 'L' && key[1] == '_') ? 1 : -1;
        const char *k = eye >= 0 ? key + 2 : key; double *dst = NULL; int want = 1, bit = -1;
        if (eye >= 0) {
            GmEye *e = &G->e[eye];
            double *const eye_dst[GM_EYE_NKEYS] = {&e->fx, &e->fy, &e->cx, &e->cy, e->D, e->Rm, e->pos, e->Lu, e->Ll, e->B, e->mu, e->C, NULL, e->Ecal};
            static const int eye_n[GM_EYE_NKEYS] = {1, 1, 1, 1, 5, 9, 3, 3, 3, 18, 6, 14, 1, 3};
            for (int i = 0; i < GM_EYE_NKEYS; i++) if (!strcmp(k, k_gm_eye_keys[i])) { bit = GM_K_EYE(eye) + i; dst = eye_dst[i]; want = eye_n[i]; }
            if (bit == GM_K_EYE(eye) + GM_EK_FLIP) {
                if (nv != 1 || (G->keys & GM_BIT(bit))) return -1;
                e->flip = (int)vals[0]; G->keys |= GM_BIT(bit); nk++; continue;
            }
            if (bit == GM_K_EYE(eye) + GM_EK_ECAL) e->have_Ecal = nv == 3;
        } else {
            double *const glob_dst[] = {&G->rc, &G->kp, &G->re, &G->nc, &G->kd, &G->vs, &G->win_s, &G->max_misfit, &G->sh_s, &G->sh_mm,
                                        &G->sh_kz, &G->sh_k, &G->sh_floor, &G->sh_both, &G->sh_n, &G->burst_mm, &G->burst_s, &G->burst_hz};
            for (int i = 0; i < (int)(sizeof k_gm_keys / sizeof *k_gm_keys); i++) if (!strcmp(k, k_gm_keys[i])) { bit = GM_K_GLOBAL + i; dst = glob_dst[i]; }
        }
        if (!dst || nv != want || (G->keys & GM_BIT(bit))) return -1;
        memcpy(dst, vals, sizeof(double) * want); G->keys |= GM_BIT(bit); nk++;
    }
    return nk;
}
// NOLINTEND
#endif
