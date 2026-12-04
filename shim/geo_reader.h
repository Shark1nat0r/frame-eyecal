// 400x400 8-bit eye-frame reader: pupil ellipse + LED glint pair (no alloc, ~2.4 MB GrCtx).
// flip=1 reads rows bottom-up (left camera). Matches scipy/OpenCV conventions:
// gaussian (truncate 4, reflect), 4-connected raster-order labels, 7x7 grey opening (reflect),
// bilinear nearest-clamp, linear percentile, float32-centred fitEllipseNoDirect, fixed per-frame RANSAC seed.
#ifndef GEO_READER_H
#define GEO_READER_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "geo_model.h"   // GM_SELECT, gm_median

#define GR_SEED 0x9e3779b97f4a7c15ull     // fixed per-frame RANSAC seed
#define GR_RMIN 50                         // min RANSAC draws (adaptive stop)
#define GR_N 400
#define GR_RY0 60
#define GR_RY1 350
#define GR_RX0 70
#define GR_RX1 370
#define GR_RH (GR_RY1 - GR_RY0)
#define GR_RW (GR_RX1 - GR_RX0)
#define GR_NRAYS 72
#define GR_MAXT 1024
#define GR_MAXPTS 128
#define GR_GL 230                          // glint ROI side limit (2*r + 49, r <= 90)
_Static_assert(GR_GL * GR_GL <= GR_NRAYS * GR_MAXT, "GR_GL^2 must fit in prof[] alias");

typedef struct {
    int ok, glints, have_g;                // glints: 2 if valid pair, else spot count
    double px, py, diam;                   // pupil ellipse centre, major axis (px)
    double gux, guy, glx, gly, vx, spacing;   // glints (upper, lower), pupil x - glint midpoint x, glint spacing
} GrOut;

typedef struct {
    float a[GR_N * GR_N];
    float sm[GR_N * GR_N];
    float tmp[GR_N * GR_N];
    float g15[GR_RH * GR_RW];
    uint8_t mask[GR_N * GR_N];             // glint pixels (>= 200) dilated by L1 <= 3
    int lab[GR_N * GR_N]; int lab_base;    // monotonic offset avoids clearing lab[]
    int stack[GR_N * GR_N];
    int pix[GR_N * GR_N];
    uint8_t bin[GR_N * GR_N];
    uint8_t best[GR_RH * GR_RW], hole_out[GR_RH * GR_RW];   // coarse: best component, its outside (hole fill)
    int dist[GR_RH * GR_RW];
    int par[GR_RH * GR_RW], area[GR_RH * GR_RW], bb[GR_RH * GR_RW][4], first[GR_RH * GR_RW];
    uint8_t bin_of[GR_RH * GR_RW]; int order[GR_RH * GR_RW], roots[GR_RH * GR_RW], rpos[GR_RH * GR_RW], cand[GR_RH * GR_RW], evald[GR_RH * GR_RW];
    float vals[GR_N * GR_N];
    float prof[GR_NRAYS * GR_MAXT], d[GR_NRAYS * GR_MAXT];
    double pts[GR_NRAYS * 3], keep[GR_NRAYS * 2];
    double fa[GR_MAXPTS * 5], fb[GR_MAXPTS]; float fp[GR_MAXPTS * 2];   // gr_fit_ellipse work space
    float gsub[GR_GL * GR_GL], gop[GR_GL * GR_GL], ger[GR_GL * GR_GL];
    int bx0, bx1, by0, by1;                // valid box for sm and mask (empty if bx1 <= bx0)
    uint64_t rng;
    struct { int have; double cx, cy, r; } trk[2];   // per eye (flip): previous coarse pupil, searched around first
} GrCtx;

GM_SELECT(float, gr_self)
static double gr_pctf(float *v, int n, double q) {      // linear percentile (reorders v)
    if (n <= 0) return NAN;
    double idx = q / 100.0 * (n - 1); int lo = (int)floor(idx); double t = idx - lo;
    double a = gr_self(v, n, lo), b = a;
    if (lo + 1 < n) { float m = v[lo + 1]; for (int i = lo + 2; i < n; i++) if (v[i] < m) m = v[i]; b = m; }
    double dd = b - a;
    return t >= 0.5 ? b - dd * (1 - t) : a + dd * t;
}
static float gr_medf(float *v, int n) {                 // float32 median
    if (n <= 0) return NAN;
    float hi = gr_self(v, n, n / 2); if (n % 2) return hi;
    float lo = v[0]; for (int i = 1; i < n / 2; i++) if (v[i] > lo) lo = v[i];
    return (float)((lo + hi) / 2.0f);
}
static inline int gr_reflect(int i, int n) {            // scipy 'reflect' (d c b a | a b c d)
    while (i < 0 || i >= n) { if (i < 0) i = -i - 1; if (i >= n) i = 2 * n - i - 1; }
    return i;
}

// Separable Gaussian (axis 0 -> tmp, axis 1 -> dst) over [y0,y1)x[x0,x1) with full-image reflect
static void gr_gauss(GrCtx *g, const float *src, float *dst, int dstride, double sigma, int y0, int y1, int x0, int x1) {
    int r = (int)(4.0 * sigma + 0.5); double w[32], s = 0;
    for (int i = -r; i <= r; i++) { w[i + r] = exp(-0.5 / (sigma * sigma) * i * i); s += w[i + r]; }
    for (int i = 0; i <= 2 * r; i++) w[i] /= s;
    int xa = x0 - r < 0 ? 0 : x0 - r, xb = x1 + r > GR_N ? GR_N : x1 + r;
    for (int y = y0; y < y1; y++) {
        const float *rows[32]; for (int k = -r; k <= r; k++) rows[k + r] = src + gr_reflect(y + k, GR_N) * GR_N;
        for (int x = xa; x < xb; x++) {
            double acc = 0;
            for (int k = 0; k <= 2 * r; k++) acc += rows[k][x] * w[k];
            g->tmp[y * GR_N + x] = (float)acc;
        }
    }
    for (int y = y0; y < y1; y++) {
        const float *row = g->tmp + y * GR_N;
        for (int x = x0; x < x1; x++) {
            double acc = 0;
            if (x - r >= 0 && x + r < GR_N) for (int k = -r; k <= r; k++) acc += row[x + k] * w[k + r];
            else for (int k = -r; k <= r; k++) acc += row[gr_reflect(x + k, GR_N)] * w[k + r];
            dst[(y - y0) * dstride + (x - x0)] = (float)acc;
        }
    }
}

static void gr_lab_check(GrCtx *g) { if (g->lab_base > (1 << 30)) { memset(g->lab, 0, sizeof g->lab); g->lab_base = 0; } }
static inline void gr_nb4(int p, int RH, int RW, int nb[4]) {
    int y = p / RW, x = p % RW;
    nb[0] = y > 0 ? p - RW : -1; nb[1] = y < RH - 1 ? p + RW : -1; nb[2] = x > 0 ? p - 1 : -1; nb[3] = x < RW - 1 ? p + 1 : -1;
}
typedef void (*gr_comp_fn)(GrCtx *g, const int *pix, int n, int w, void *ctx);
static void gr_label(GrCtx *g, const uint8_t *bin, int h, int w, gr_comp_fn fn, void *ctx) {
    int *lab = g->lab;
    gr_lab_check(g);
    const int base = g->lab_base; int nl = base;
    for (int i = 0; i < h * w; i++) {
        if (!bin[i] || lab[i] > base) continue;
        nl++; int sp = 0, np_ = 0; g->stack[sp++] = i; lab[i] = nl;
        while (sp) {
            int p = g->stack[--sp], nb[4]; g->pix[np_++] = p; gr_nb4(p, h, w, nb);
            for (int k = 0; k < 4; k++) { int o = nb[k]; if (o >= 0 && bin[o] && lab[o] <= base) { lab[o] = nl; g->stack[sp++] = o; } }
        }
        fn(g, g->pix, np_, w, ctx);
    }
    g->lab_base = nl;
}

typedef struct { double best_c; int have; int H, W; int bb[4]; } GrCoarse;
static void gr_coarse_comp(GrCtx *g, const int *pix, int n, const int bb[4], GrCoarse *cs) {
    const int RH = cs->H, RW = cs->W;
    const int y0 = bb[0], y1 = bb[1], x0 = bb[2], x1 = bb[3];
    // L1 (city-block) distance transform in bb + 6
    int by0 = y0 - 6 < 0 ? 0 : y0 - 6, by1 = y1 + 6 >= RH ? RH - 1 : y1 + 6;
    int bx0 = x0 - 6 < 0 ? 0 : x0 - 6, bx1 = x1 + 6 >= RW ? RW - 1 : x1 + 6;
    int *D = g->dist; const int INF = 1 << 20;
    for (int y = by0; y <= by1; y++) for (int x = bx0; x <= bx1; x++) D[y * RW + x] = INF;
    for (int i = 0; i < n; i++) D[pix[i]] = 0;
    for (int y = by0; y <= by1; y++) for (int x = bx0; x <= bx1; x++) {
        int *p = &D[y * RW + x];
        if (y > by0 && p[-RW] + 1 < *p) *p = p[-RW] + 1;
        if (x > bx0 && p[-1] + 1 < *p) *p = p[-1] + 1;
    }
    for (int y = by1; y >= by0; y--) for (int x = bx1; x >= bx0; x--) {
        int *p = &D[y * RW + x];
        if (y < by1 && p[RW] + 1 < *p) *p = p[RW] + 1;
        if (x < bx1 && p[1] + 1 < *p) *p = p[1] + 1;
    }
    int nr = 0;
    for (int y = by0; y <= by1; y++) for (int x = bx0; x <= bx1; x++) { int dd = D[y * RW + x]; if (dd >= 3 && dd <= 6) g->vals[nr++] = g->g15[y * RW + x]; }
    double ring = gr_pctf(g->vals, nr, 20);
    for (int i = 0; i < n; i++) g->vals[i] = g->g15[pix[i]];
    double c = ring - (double)gr_medf(g->vals, n);
    if (c > 8 && (!cs->have || c > cs->best_c)) {
        cs->have = 1; cs->best_c = c; memset(g->best, 0, sizeof g->best);
        for (int i = 0; i < n; i++) g->best[pix[i]] = 1;
        cs->bb[0] = y0; cs->bb[1] = y1; cs->bb[2] = x0; cs->bb[3] = x1;
    }
}

static int gr_find(int *par, int p) { while (par[p] != p) { par[p] = par[par[p]]; p = par[p]; } return p; }
// Joins the components of p and o (the larger keeps its root; bounding box and first pixel merged); nroots: live roots
static void gr_uf_union(GrCtx *g, int p, int o, int *nroots) {
    int ra = gr_find(g->par, p), rb = gr_find(g->par, o); if (ra == rb) return;
    if (g->area[ra] < g->area[rb]) { int t = ra; ra = rb; rb = t; }
    g->par[rb] = ra; g->area[ra] += g->area[rb];
    { int i = g->rpos[rb], last = g->roots[--*nroots]; g->roots[i] = last; g->rpos[last] = i; }
    for (int s = 0; s < 4; s += 2) {
        if (g->bb[rb][s] < g->bb[ra][s]) g->bb[ra][s] = g->bb[rb][s];
        if (g->bb[rb][s + 1] > g->bb[ra][s + 1]) g->bb[ra][s + 1] = g->bb[rb][s + 1];
    }
    if (g->first[rb] < g->first[ra]) g->first[ra] = g->first[rb];
}
// g->best with its holes (not 4-connected to the ROI border) filled: centroid and equal-area radius, ROI coordinates
static void gr_fill_holes_centroid(GrCtx *g, int RH, int RW, double *cx, double *cy, double *r) {
    uint8_t *out = g->hole_out; memset(out, 0, (size_t)RH * RW);
    int sp = 0;
    for (int y = 0; y < RH; y++) for (int x = 0; x < RW; x++)
        if ((y == 0 || x == 0 || y == RH - 1 || x == RW - 1) && !g->best[y * RW + x]) { out[y * RW + x] = 1; g->stack[sp++] = y * RW + x; }
    while (sp) {
        int p = g->stack[--sp], nb[4]; gr_nb4(p, RH, RW, nb);
        for (int k = 0; k < 4; k++) if (nb[k] >= 0 && !out[nb[k]] && !g->best[nb[k]]) { out[nb[k]] = 1; g->stack[sp++] = nb[k]; }
    }
    double sy = 0, sx = 0; long n = 0;
    for (int y = 0; y < RH; y++) for (int x = 0; x < RW; x++) if (!out[y * RW + x]) { sy += y; sx += x; n++; }
    *cx = sx / n; *cy = sy / n; *r = sqrt(n / M_PI);
}

// Single-pass union-find over 18 thresholds (16, 19, ..., 67), matching 4-connected threshold sweep
static int gr_coarse_box(GrCtx *g, int Y0, int Y1, int X0, int X1, double *cx, double *cy, double *r, GrCoarse *res) {
    const int RH = Y1 - Y0, RW = X1 - X0;
    gr_gauss(g, g->a, g->g15, RW, 1.5, Y0, Y1, X0, X1);
    GrCoarse cs = {0}; cs.H = RH; cs.W = RW;
    const int NP = RH * RW, NB = 18; int cnt[19] = {0};
    for (int i = 0; i < NP; i++) {
        float v = g->g15[i]; int b = v < 16.0f ? 0 : (int)floor((v - 16.0) / 3.0) + 1;
        if (b > NB) b = NB;
        g->bin_of[i] = (uint8_t)b; cnt[b]++; g->par[i] = -1;
    }
    gr_lab_check(g);
    int start[19]; start[0] = 0; for (int b = 1; b <= NB; b++) start[b] = start[b - 1] + cnt[b - 1];
    { int pos[19]; memcpy(pos, start, sizeof pos); for (int i = 0; i < NP; i++) if (g->bin_of[i] < NB) g->order[pos[g->bin_of[i]]++] = i; }
    int nroots = 0;
    for (int b = 0; b < NB; b++) {
        for (int q = start[b]; q < start[b] + cnt[b]; q++) {
            int p = g->order[q], y = p / RW, x = p % RW;
            g->par[p] = p; g->area[p] = 1; g->bb[p][0] = g->bb[p][1] = y; g->bb[p][2] = g->bb[p][3] = x; g->first[p] = p; g->evald[p] = 0;
            g->rpos[p] = nroots; g->roots[nroots++] = p;
            int nb[4]; gr_nb4(p, RH, RW, nb);
            for (int k = 0; k < 4; k++) {
                int o = nb[k]; if (o < 0 || g->bin_of[o] > b) continue;
                if (g->bin_of[o] == b && g->par[o] < 0) continue;
                gr_uf_union(g, p, o, &nroots);
            }
        }
        int nc = 0;
        for (int i = 0; i < nroots; i++) {
            int p = g->roots[i], n = g->area[p];
            if (g->evald[p] == n) continue;
            int h = g->bb[p][1] - g->bb[p][0] + 1, w = g->bb[p][3] - g->bb[p][2] + 1;
            if (n > 100 && n < 6000 && 0.55 < (double)h / w && (double)h / w < 1.8 && n > 0.6 * h * w) { g->cand[nc++] = p; g->evald[p] = n; }
        }
        for (int i = 1; i < nc; i++) {                     // sort by first raster pixel (scipy label order)
            int v = g->cand[i], j = i - 1; while (j >= 0 && g->first[g->cand[j]] > g->first[v]) { g->cand[j + 1] = g->cand[j]; j--; } g->cand[j + 1] = v;
        }
        for (int c = 0; c < nc; c++) {
            int seed = g->first[g->cand[c]], sp = 0, np_ = 0, base = g->lab_base + 1; g->lab_base = base;
            g->stack[sp++] = seed; g->lab[seed] = base;
            while (sp) {
                int p = g->stack[--sp]; g->pix[np_++] = p;
                int nb[4]; gr_nb4(p, RH, RW, nb);
                for (int k = 0; k < 4; k++) { int o = nb[k]; if (o >= 0 && g->bin_of[o] <= b && g->lab[o] != base) { g->lab[o] = base; g->stack[sp++] = o; } }
            }
            gr_coarse_comp(g, g->pix, np_, g->bb[g->cand[c]], &cs);
        }
    }
    *res = cs;
    if (!cs.have) return 0;
    gr_fill_holes_centroid(g, RH, RW, cx, cy, r);
    *cx += X0; *cy += Y0;
    return 1;
}

static int gr_coarse(GrCtx *g, int eye, double *cx, double *cy, double *r) {
    GrCoarse cs;
    if (g->trk[eye].have) {
        double m = g->trk[eye].r + 40;
        int Y0 = (int)fmax(GR_RY0, floor(g->trk[eye].cy - m)), Y1 = (int)fmin(GR_RY1, ceil(g->trk[eye].cy + m));
        int X0 = (int)fmax(GR_RX0, floor(g->trk[eye].cx - m)), X1 = (int)fmin(GR_RX1, ceil(g->trk[eye].cx + m));
        if (Y1 - Y0 > 40 && X1 - X0 > 40 && gr_coarse_box(g, Y0, Y1, X0, X1, cx, cy, r, &cs) &&
            (cs.bb[0] > 0 || Y0 == GR_RY0) && (cs.bb[1] < Y1 - Y0 - 1 || Y1 == GR_RY1) &&
            (cs.bb[2] > 0 || X0 == GR_RX0) && (cs.bb[3] < X1 - X0 - 1 || X1 == GR_RX1)) {
            g->trk[eye].cx = *cx; g->trk[eye].cy = *cy; g->trk[eye].r = *r; return 1;
        }
    }
    int ok = gr_coarse_box(g, GR_RY0, GR_RY1, GR_RX0, GR_RX1, cx, cy, r, &cs);
    g->trk[eye].have = ok; if (ok) { g->trk[eye].cx = *cx; g->trk[eye].cy = *cy; g->trk[eye].r = *r; }
    return ok;
}

typedef struct { int x0, y0, w; const float *th; int ns; double sp[64][3]; } GrGl;
static void gr_glint_comp(GrCtx *g, const int *pix, int n, int w, void *ctx) {
    (void)g; GrGl *s = (GrGl *)ctx;
    if (n < 2 || n > 150 || s->ns >= 64) return;
    float ws = 0; double sw = 0, sx = 0, sy = 0;
    for (int i = 0; i < n; i++) { float v = s->th[pix[i]]; ws += v; sw += v; sx += (double)v * (pix[i] % w); sy += (double)v * (pix[i] / w); }
    s->sp[s->ns][0] = ws; s->sp[s->ns][1] = sx / sw + s->x0; s->sp[s->ns][2] = sy / sw + s->y0; s->ns++;
}

// Min top-hat weight per glint spot; rejects weak lens-insert reflections when true glints saturate
#define GR_WMIN 1500
// 7-tap grey erosion (max 0) or dilation (max 1) of an h x w image along y (rows at offsets ry[i .. i + 6]) or x
// (columns rx[i .. i + 6]); ry/rx hold the reflected indices
static inline void gr_morph7_y(const float *src, float *dst, int h, int w, const int *ry, int max) {
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        float m = max ? -INFINITY : INFINITY;
        for (int k = 0; k < 7; k++) { float v = src[ry[y + k] + x]; if (max ? v > m : v < m) m = v; }
        dst[y * w + x] = m;
    }
}
static inline void gr_morph7_x(const float *src, float *dst, int h, int w, const int *rx, int max) {
    for (int y = 0; y < h; y++) {
        const float *row = src + y * w;
        for (int x = 0; x < w; x++) {
            float m = max ? -INFINITY : INFINITY;
            for (int k = 0; k < 7; k++) { float v = row[rx[x + k]]; if (max ? v > m : v < m) m = v; }
            dst[y * w + x] = m;
        }
    }
}
static int gr_glints(GrCtx *g, double cx, double cy, double r, double gl[4]) {
    int y0 = (int)fmax(cy - r - 24, 0), y1 = (int)fmin(cy + r + 25, 400), x0 = (int)fmax(cx - r - 24, 0), x1 = (int)fmin(cx + r + 25, 400);
    int h = y1 - y0, w = x1 - x0; if (h <= 0 || w <= 0 || h > GR_GL || w > GR_GL) return -1;   // ry/rx need h, w <= GR_GL
    float *sub = g->gsub, *er = g->ger, *op = g->gop;
    float *th = g->prof;                                      // alias prof[] (GR_GL^2 <= GR_NRAYS * GR_MAXT)
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) sub[y * w + x] = g->a[(y + y0) * GR_N + x + x0];
    // separable 7x7 grey opening (reflect), top-hat = sub - open
    int ry[GR_GL + 6], rx[GR_GL + 6];
    for (int i = 0; i < h + 6; i++) ry[i] = gr_reflect(i - 3, h) * w;
    for (int i = 0; i < w + 6; i++) rx[i] = gr_reflect(i - 3, w);
    gr_morph7_y(sub, op, h, w, ry, 0);
    gr_morph7_x(op, er, h, w, rx, 0);
    gr_morph7_y(er, op, h, w, ry, 1);
    gr_morph7_x(op, er, h, w, rx, 1);   // the opening
    for (int i = 0; i < h * w; i++) th[i] = sub[i] - er[i];
    double rr = (r + 22) * (r + 22);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        double dy = y + y0 - cy, dx = x + x0 - cx;
        g->bin[y * w + x] = th[y * w + x] >= 60 && sub[y * w + x] >= 150 && dy * dy + dx * dx < rr;
    }
    GrGl s = {x0, y0, w, th, 0, {{0}}};
    gr_label(g, g->bin, h, w, gr_glint_comp, &s);
    int bi = -1, bj = -1; double best = 0;
    for (int i = 0; i < s.ns; i++) for (int j = i + 1; j < s.ns; j++) {
        double dx = s.sp[i][1] - s.sp[j][1], dy = s.sp[i][2] - s.sp[j][2], dd = hypot(dx, dy);
        if (dd >= 7 && dd <= 26 && fabs(dy) > fabs(dx) && fmin(s.sp[i][0], s.sp[j][0]) >= GR_WMIN) { double sc = s.sp[i][0] + s.sp[j][0]; if (bi < 0 || sc > best) { best = sc; bi = i; bj = j; } }
    }
    if (bi < 0) return -s.ns - 1;                             // no pair: -(spot_count + 1)
    const int u = s.sp[bi][2] <= s.sp[bj][2] ? bi : bj, l = u == bi ? bj : bi;   // upper first (a tie keeps bi first)
    gl[0] = s.sp[u][1]; gl[1] = s.sp[u][2]; gl[2] = s.sp[l][1]; gl[3] = s.sp[l][2];
    return 2;
}

static inline float gr_bilin(const float *im, double y, double x) {
    y = gm_clamp(y, 0, GR_N - 1); x = gm_clamp(x, 0, GR_N - 1);
    int y0 = (int)floor(y), x0 = (int)floor(x); double ty = y - y0, tx = x - x0;
    int y1 = y0 + 1 < GR_N ? y0 + 1 : GR_N - 1, x1 = x0 + 1 < GR_N ? x0 + 1 : GR_N - 1;
    double v = (1 - ty) * ((1 - tx) * im[y0 * GR_N + x0] + tx * im[y0 * GR_N + x1]) + ty * ((1 - tx) * im[y1 * GR_N + x0] + tx * im[y1 * GR_N + x1]);
    return (float)v;
}

static int gr_edges(GrCtx *g, double cx, double cy, double r, double dark, double bright) {
    double start = 0.4 * r, stop = 1.9 * r; int nt = (int)ceil((stop - start) / 0.25);
    if (nt < 3) return -1;
    if (nt > GR_MAXT) nt = GR_MAXT;
    double delta = (start + 0.25) - start;
    double lim = dark + 0.45 * (bright - dark); int np_ = 0;
    for (int k = 0; k < GR_NRAYS; k++) {
        double ang = (double)(2 * k) * M_PI / 72.0, ca = cos(ang), sa = sin(ang);
        float *pf = g->prof + k * GR_MAXT, *dk = g->d + k * GR_MAXT;
        for (int j = 0; j < nt; j++) { double t = start + j * delta; pf[j] = gr_bilin(g->sm, cy + sa * t, cx + ca * t); }
        dk[0] = pf[1] - pf[0]; dk[nt - 1] = pf[nt - 1] - pf[nt - 2];
        for (int j = 1; j < nt - 1; j++) dk[j] = (pf[j + 1] - pf[j - 1]) / 2.0f;
        float mx = dk[0]; for (int j = 1; j < nt; j++) if (dk[j] > mx) mx = dk[j];
        if (mx <= 0) continue;
        int jj = -1;
        for (int j = 1; j < nt - 1 && jj < 0; j++) {
            if (!(dk[j] >= dk[j - 1] && dk[j] >= dk[j + 1] && dk[j] >= 0.5f * mx)) continue;
            if (j < 8) continue;
            float s0 = 0; for (int q = j - 8; q < j - 3; q++) s0 += pf[q]; float m0 = s0 / 5.0f;
            int a1 = j + 3 < nt - 1 ? j + 3 : nt - 1, b1 = j + 8 < nt ? j + 8 : nt;
            if (b1 <= a1) continue;
            float s1 = 0; for (int q = a1; q < b1; q++) s1 += pf[q]; float m1 = s1 / (float)(b1 - a1);
            if (m0 <= lim && m1 > lim) jj = j;
        }
        if (jj < 0) continue;
        float y0 = dk[jj - 1], y1 = dk[jj], y2 = dk[jj + 1], den = y0 - 2 * y1 + y2;
        float off = den < 0 ? 0.5f * (y0 - y2) / den : 0.0f;
        double tt = start + jj * delta + (double)(off * 0.25f);
        double px = cx + ca * tt, py = cy + sa * tt;
        int iy = (int)nearbyint(py), ix = (int)nearbyint(px);
        if (!(iy >= 0 && iy < GR_N && ix >= 0 && ix < GR_N) || g->mask[iy * GR_N + ix]) continue;
        g->pts[np_ * 3] = px; g->pts[np_ * 3 + 1] = py; g->pts[np_ * 3 + 2] = dk[jj]; np_++;
    }
    if (np_ < 12) return -1;
    double med[GR_NRAYS]; for (int i = 0; i < np_; i++) med[i] = g->pts[i * 3 + 2];
    double thr = 0.35 * gm_median(med, np_); int m = 0;
    for (int i = 0; i < np_; i++) if (g->pts[i * 3 + 2] > thr) { g->pts[m * 3] = g->pts[i * 3]; g->pts[m * 3 + 1] = g->pts[i * 3 + 1]; m++; }
    return m;
}

typedef struct { float cx, cy, w, h, ang; double c, s; } GrBox;   // RotatedRect + cached cos/sin(ang)

// Householder QR least squares (m x k, k <= 5); 0 if rank-deficient
static int gr_lsq(double *A, double *b, int m, int k, double *x) {
    for (int j = 0; j < k; j++) {
        double nrm = 0; for (int i = j; i < m; i++) nrm += A[i * k + j] * A[i * k + j];
        nrm = sqrt(nrm); if (!(nrm >= 1e-300)) return 0;   // also NaN
        double alpha = A[j * k + j] > 0 ? -nrm : nrm, v0 = A[j * k + j] - alpha;
        double vn = v0 * v0; for (int i = j + 1; i < m; i++) vn += A[i * k + j] * A[i * k + j];
        if (vn < 1e-300) { A[j * k + j] = alpha; continue; }
        for (int c = j + 1; c < k; c++) {
            double s = v0 * A[j * k + c]; for (int i = j + 1; i < m; i++) s += A[i * k + j] * A[i * k + c];
            s = 2 * s / vn; A[j * k + c] -= s * v0; for (int i = j + 1; i < m; i++) A[i * k + c] -= s * A[i * k + j];
        }
        double s = v0 * b[j]; for (int i = j + 1; i < m; i++) s += A[i * k + j] * b[i];
        s = 2 * s / vn; b[j] -= s * v0; for (int i = j + 1; i < m; i++) b[i] -= s * A[i * k + j];
        A[j * k + j] = alpha;
    }
    double dmax = 0; for (int j = 0; j < k; j++) if (fabs(A[j * k + j]) > dmax) dmax = fabs(A[j * k + j]);
    for (int j = k - 1; j >= 0; j--) {
        if (!(fabs(A[j * k + j]) >= dmax * 1e-13)) return 0;
        double s = b[j]; for (int c = j + 1; c < k; c++) s -= A[j * k + c] * x[c]; x[j] = s / A[j * k + j];
    }
    return 1;
}

// OpenCV 4.x fitEllipseNoDirect (float32-centred)
static int gr_fit_ellipse(GrCtx *g, const double *pts, int n, int pstride, GrBox *box) {
    double *A = g->fa, *B = g->fb; float *P = g->fp;
    if (n < 5 || n > GR_MAXPTS) return 0;
    float cxf = 0, cyf = 0;
    for (int i = 0; i < n; i++) { P[2 * i] = (float)pts[i * pstride]; P[2 * i + 1] = (float)pts[i * pstride + 1]; cxf += P[2 * i]; cyf += P[2 * i + 1]; }
    cxf /= n; cyf /= n;
    double s = 0; for (int i = 0; i < n; i++) { float dx = P[2 * i] - cxf, dy = P[2 * i + 1] - cyf; s += fabs(dx) + fabs(dy); }
    double scale = 100. / (s > 1.1920929e-07 ? s : 1.1920929e-07);
    for (int i = 0; i < n; i++) {
        float dx = P[2 * i] - cxf, dy = P[2 * i + 1] - cyf; double px = dx * scale, py = dy * scale;
        B[i] = 10000.0; A[i * 5] = -px * px; A[i * 5 + 1] = -py * py; A[i * 5 + 2] = -px * py; A[i * 5 + 3] = px; A[i * 5 + 4] = py;
    }
    double gfp[5], rp[5];
    if (!gr_lsq(A, B, n, 5, gfp)) return 0;
    double A2[4] = {2 * gfp[0], gfp[2], gfp[2], 2 * gfp[1]}, b2[2] = {gfp[3], gfp[4]};
    if (!gr_lsq(A2, b2, 2, 2, rp)) return 0;
    for (int i = 0; i < n; i++) {
        float dx = P[2 * i] - cxf, dy = P[2 * i + 1] - cyf; double px = dx * scale, py = dy * scale;
        B[i] = 1.0; A[i * 3] = (px - rp[0]) * (px - rp[0]); A[i * 3 + 1] = (py - rp[1]) * (py - rp[1]); A[i * 3 + 2] = (px - rp[0]) * (py - rp[1]);
    }
    if (!gr_lsq(A, B, n, 3, gfp)) return 0;
    rp[4] = -0.5 * atan2(gfp[2], gfp[1] - gfp[0]);
    double t = fabs(gfp[2]) > 1e-8 ? gfp[2] / sin(-2.0 * rp[4]) : gfp[1] - gfp[0];
    rp[2] = fabs(gfp[0] + gfp[1] - t); if (rp[2] > 1e-8) rp[2] = sqrt(2.0 / rp[2]);
    rp[3] = fabs(gfp[0] + gfp[1] + t); if (rp[3] > 1e-8) rp[3] = sqrt(2.0 / rp[3]);
    box->cx = (float)(rp[0] / scale) + cxf; box->cy = (float)(rp[1] / scale) + cyf;
    box->w = (float)(rp[2] * 2 / scale); box->h = (float)(rp[3] * 2 / scale);
    box->ang = (float)(rp[4] * 180 / M_PI);
    if (box->w > box->h) { float tmp = box->w; box->w = box->h; box->h = tmp; box->ang = (float)(90 + rp[4] * 180 / M_PI); }
    if (box->ang < -180) box->ang += 360;
    if (box->ang > 360) box->ang -= 360;
    box->c = cos(box->ang * M_PI / 180); box->s = sin(box->ang * M_PI / 180);
    return isfinite(box->cx) && isfinite(box->cy) && isfinite(box->w) && isfinite(box->h) && isfinite(box->ang);
}

static double gr_edist(double x, double y, const GrBox *e) {
    double c = e->c, s = e->s, X = x - e->cx, Y = y - e->cy;
    double u = c * X + s * Y, v = -s * X + c * Y, a = e->w / 2.0, b = e->h / 2.0, rho = sqrt((u / a) * (u / a) + (v / b) * (v / b));
    double r2 = rho * rho > 1e-9 ? rho * rho : 1e-9;
    return fabs(rho - 1) * sqrt((a * a * (u / a) * (u / a) + b * b * (v / b) * (v / b)) / r2);
}

static uint32_t gr_rand(GrCtx *g) { g->rng ^= g->rng << 13; g->rng ^= g->rng >> 7; g->rng ^= g->rng << 17; return (uint32_t)(g->rng >> 11); }

static int gr_box_ok(const GrBox *e) { return 4 < fminf(e->w, e->h) && fmaxf(e->w, e->h) < 120; }   // pupil-sized
static int gr_fit(GrCtx *g, int n, GrBox *out) {
    if (n < 10) return 0;
    int have = 0, bestk = 0; GrBox best = {0};
    double s5[10];
    int nit = 150;
    for (int it = 0; it < nit; it++) {
        int idx[5];
        for (int q = 0; q < 5; q++) { int ok; do { idx[q] = gr_rand(g) % n; ok = 1; for (int p = 0; p < q; p++) if (idx[p] == idx[q]) ok = 0; } while (!ok); }
        for (int q = 0; q < 5; q++) { s5[2 * q] = g->pts[idx[q] * 3]; s5[2 * q + 1] = g->pts[idx[q] * 3 + 1]; }
        GrBox e; if (!gr_fit_ellipse(g, s5, 5, 2, &e)) continue;
        if (!gr_box_ok(&e)) continue;
        int k = 0; for (int i = 0; i < n; i++) k += gr_edist(g->pts[i * 3], g->pts[i * 3 + 1], &e) < 1.0;
        if (!have || k > bestk) {
            have = 1; bestk = k; best = e;
            // 99.99% confidence stop, >= GR_RMIN draws. w5 == 0 (no inliers) gives no bound; compare as double
            // before the cast (no int overflow)
            double w = (double)k / n, w5 = w * w * w * w * w;
            if (w5 > 0) {
                double need = w5 >= 1 ? GR_RMIN : ceil(log(1e-4) / log(1 - w5)); if (need < GR_RMIN) need = GR_RMIN;
                if (need < nit) nit = (int)need;
            }
        }
    }
    if (!have || bestk < 10) return 0;
    GrBox e = best; int m = 0;
    for (int rep = 0; rep < 2; rep++) {
        m = 0;
        for (int i = 0; i < n; i++) if (gr_edist(g->pts[i * 3], g->pts[i * 3 + 1], &e) < 1.0) { g->keep[2 * m] = g->pts[i * 3]; g->keep[2 * m + 1] = g->pts[i * 3 + 1]; m++; }
        if (m < 10) return 0;
        if (!gr_fit_ellipse(g, g->keep, m, 2, &e)) return 0;
        if (!gr_box_ok(&e)) return 0;   // refit keeps the size bounds of the draws
    }
    *out = e; return 1;
}

// Grow cached sm (sigma=1) and mask (L1 <= 3 from >= 200) union box
static void gr_need(GrCtx *g, double cx, double cy, double rad) {
    int x0 = (int)floor(cx - rad) - 3, x1 = (int)ceil(cx + rad) + 4, y0 = (int)floor(cy - rad) - 3, y1 = (int)ceil(cy + rad) + 4;
    x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0; x1 = x1 > GR_N ? GR_N : x1; y1 = y1 > GR_N ? GR_N : y1;
    if (g->bx1 > g->bx0) {
        if (x0 >= g->bx0 && x1 <= g->bx1 && y0 >= g->by0 && y1 <= g->by1) return;
        x0 = g->bx0 < x0 ? g->bx0 : x0; x1 = g->bx1 > x1 ? g->bx1 : x1;
        y0 = g->by0 < y0 ? g->by0 : y0; y1 = g->by1 > y1 ? g->by1 : y1;
    }
    if (x1 <= x0 || y1 <= y0) return;
    gr_gauss(g, g->a, g->sm + y0 * GR_N + x0, GR_N, 1.0, y0, y1, x0, x1);
    for (int y = y0; y < y1; y++) memset(g->mask + y * GR_N + x0, 0, x1 - x0);
    int sy0 = y0 - 3 < 0 ? 0 : y0 - 3, sy1 = y1 + 3 > GR_N ? GR_N : y1 + 3, sx0 = x0 - 3 < 0 ? 0 : x0 - 3, sx1 = x1 + 3 > GR_N ? GR_N : x1 + 3;
    for (int y = sy0; y < sy1; y++) for (int x = sx0; x < sx1; x++) if (g->a[y * GR_N + x] >= 200)
        for (int dy = -3; dy <= 3; dy++) for (int dx = -3 + abs(dy); dx <= 3 - abs(dy); dx++) {
            int yy = y + dy, xx = x + dx; if (yy >= y0 && yy < y1 && xx >= x0 && xx < x1) g->mask[yy * GR_N + xx] = 1;
        }
    g->bx0 = x0; g->bx1 = x1; g->by0 = y0; g->by1 = y1;
}

static int gr_read(GrCtx *g, const uint8_t *img, int stride, int flip, GrOut *o) {
    memset(o, 0, sizeof *o);
    for (int y = 0; y < GR_N; y++) { const uint8_t *row = img + (size_t)(flip ? GR_N - 1 - y : y) * stride; for (int x = 0; x < GR_N; x++) g->a[y * GR_N + x] = row[x]; }
    g->rng = GR_SEED;
    double cx, cy, r;
    if (!gr_coarse(g, flip ? 1 : 0, &cx, &cy, &r)) return 0;
    double gl[4] = {0}; int ng = gr_glints(g, cx, cy, r, gl);
    o->have_g = ng == 2; o->glints = ng == 2 ? 2 : -ng - 1;
    g->bx0 = g->bx1 = g->by0 = g->by1 = 0;
    gr_need(g, cx, cy, 2.2 * r + 1);
    int nd = 0, nb = 0; float *bv = g->tmp;
    double r05 = 0.25 * r * r, r14 = 1.96 * r * r, r22 = 4.84 * r * r;
    for (int y = g->by0; y < g->by1; y++) for (int x = g->bx0; x < g->bx1; x++) {
        if (g->mask[y * GR_N + x]) continue;
        double dx = x - cx, dy = y - cy, q = dx * dx + dy * dy;
        if (q < r05) g->vals[nd++] = g->sm[y * GR_N + x];
        if (q > r14 && q < r22) bv[nb++] = g->sm[y * GR_N + x];
    }
    double dark = gr_medf(g->vals, nd), bright = gr_pctf(bv, nb, 40);
    GrBox e;
    int n = gr_edges(g, cx, cy, r, dark, bright);
    if (n < 0 || !gr_fit(g, n, &e)) return 0;
    gr_need(g, e.cx, e.cy, 1.9 * fmaxf(e.w, e.h) / 2.0 + 1);
    n = gr_edges(g, e.cx, e.cy, fmaxf(e.w, e.h) / 2.0, dark, bright);
    GrBox e2;
    if (n >= 0 && gr_fit(g, n, &e2)) e = e2;
    double c_ = e.c, s_ = e.s; int ni = 0, nr = 0;
    double ext = 0.9 * fmax(e.w, e.h) + 2;
    gr_need(g, e.cx, e.cy, ext);
    int qy0 = (int)fmax(floor(e.cy - ext), 0), qy1 = (int)fmin(ceil(e.cy + ext) + 1, GR_N), qx0 = (int)fmax(floor(e.cx - ext), 0), qx1 = (int)fmin(ceil(e.cx + ext) + 1, GR_N);
    for (int y = qy0; y < qy1; y++) for (int x = qx0; x < qx1; x++) {
        double X = x - e.cx, Y = y - e.cy, u = c_ * X + s_ * Y, v = -s_ * X + c_ * Y, rho = sqrt((u / (e.w / 2.0)) * (u / (e.w / 2.0)) + (v / (e.h / 2.0)) * (v / (e.h / 2.0)));
        if (rho < 0.7) g->vals[ni++] = g->a[y * GR_N + x];
        if (rho > 1.3 && rho < 1.8 && !g->mask[y * GR_N + x]) bv[nr++] = g->a[y * GR_N + x];
    }
    double inside = gr_medf(g->vals, ni), ring = gr_medf(bv, nr);
    double A = e.w, B = e.h, mx = A > B ? A : B, mn = A < B ? A : B;
    if (!(ring - inside >= 25) || !(mn / mx >= 0.55)) return 0;   // NaN (no pixels) fails too
    o->ok = 1; o->px = e.cx; o->py = e.cy; o->diam = mx;
    if (o->have_g) {
        o->gux = gl[0]; o->guy = gl[1]; o->glx = gl[2]; o->gly = gl[3];
        o->vx = e.cx - (gl[0] + gl[2]) / 2; o->spacing = hypot(gl[0] - gl[2], gl[1] - gl[3]);
    }
    return 1;
}
#endif
