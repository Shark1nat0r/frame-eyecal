// Slow tier thread: reads both eye cameras from dsp_service (PROT_READ), runs gr_read + gm_frame at `rate` Hz
// (burst_hz for burst_s after slip > burst_mm), and publishes TierSnap (E, o0, diam, reader-minus-network poff).
// Conf: `geo mode [rate]` (0 off, 1 measure, 2 on; default 3.6 Hz), `geoconf <path>` (relative to tracker conf), `geolog 0|1`.
// Clocks: camera/network/log times use CLOCK_MONOTONIC_RAW (XrTime); fast tier & publish age checks use CLOCK_MONOTONIC.
#ifndef GEO_LIVE_H
#define GEO_LIVE_H
#include <errno.h>
#include <signal.h>
#include <stddef.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include "geo_reader.h"
#include "tier.h"

typedef struct {
    int mode, log;
    float rate;
    char path[200];
} GeoCfg;

static GeoCfg g_geo;                          // conf thread: the geo section last handed to the geo thread
static GmConf *g_geo_G;                       // conf thread: a copy of its model (NULL: none)
static int g_geo_handed;                      // conf thread: a geo section was handed over
// Conf thread -> geo thread: one atomic pointer carries both the conf and its model (G NULL: no model), so the
// geo thread never sees one without the other and resets once per load.
typedef struct { GeoCfg c; GmConf *G; } GeoHand;
static GeoHand *g_geo_pending;
static void geo_hand_free(GeoHand *h) {
    if (h) free(h->G);
    free(h);
}
static double raw_now(void) { return clock_s(CLOCK_MONOTONIC_RAW); }
static void geo_sleep(long ns) {
    struct timespec q = {ns / 1000000000L, ns % 1000000000L};
    nanosleep(&q, NULL);
}

static int geo_parse(const char *line, GeoCfg *c) {
    float v[3];
    int k;
    if (conf_str(line, "geoconf ", c->path, sizeof c->path)) return 1;
    if (sscanf(line, "geolog %f", v) == 1) { c->log = v[0] == 1; return 1; }
    if (!strncmp(line, "geo ", 4)) {
        k = sscanf(line, "geo %f %f %f", v, v + 1, v + 2);
        float rate = k >= 2 ? v[1] : 3.6f;
        if (k < 1 || k > 2 || !(v[0] == 0 || v[0] == 1 || v[0] == 2) || !(rate >= 0.5f && rate <= 30)) {
            fprintf(stderr, "frame-eyecal shim: geo line refused (count or range), off: %s", line);
            c->mode = 0;
            return 1;
        }
        c->mode = (int)v[0];
        c->rate = rate;
        return 1;
    }
    return 0;
}

// Model conf values in physical ranges (a bad conf is refused, not run)
static int geo_model_ok(const GmConf *G) {
    if ((G->keys & GM_KEYS_REQUIRED) != GM_KEYS_REQUIRED) return 0;
    if (!(G->rc > 5 && G->rc < 10 && G->kp > 2 && G->kp < G->rc && G->re > 3 && G->re < 9 && G->nc > 1.2 && G->nc < 1.5 && G->kd > 0 &&
          G->kd < 5 && isfinite(G->vs) && fabs(G->vs) <= 400 && G->win_s >= 5 && G->win_s <= 300 && G->max_misfit > 0 && G->max_misfit < 1))
        return 0;
    if (G->sh_s != 0 &&   // shift detector on
        !(G->sh_s >= 0.3 && G->sh_s <= 5 && G->sh_s < G->win_s && G->sh_mm >= 0 && G->sh_kz >= 0 && G->sh_kz <= 2 && G->sh_k >= 0 &&
          G->sh_k <= 100 && (G->sh_k == 0 || G->sh_floor > 0.01) && G->sh_floor < 5 && G->sh_both >= 0 && G->sh_both <= 10 &&
          (G->sh_mm > 0 || G->sh_both > 0) && (G->sh_n == 0 || (G->sh_n >= 3 && G->sh_n <= 50 && G->sh_n == (int)G->sh_n))))
        return 0;
    if (G->burst_mm != 0 &&
        !(G->burst_mm >= 0.3 && G->burst_mm <= 10 && G->burst_s >= 0.5 && G->burst_s <= 10 && G->burst_hz >= 1 && G->burst_hz <= 30))
        return 0;
    for (int e = 0; e < 2; e++) {
        const GmEye *E = &G->e[e];
        const double *R = E->Rm;
        const double det = R[0] * (R[4] * R[8] - R[5] * R[7]) - R[1] * (R[3] * R[8] - R[5] * R[6]) + R[2] * (R[3] * R[7] - R[4] * R[6]);
        if (!(fabs(fabs(det) - 1) < 0.01 && E->fx > 100 && E->fx < 600 && E->fy > 100 && E->fy < 600 && E->cx >= 0 && E->cx <= GR_N &&
              E->cy >= 0 && E->cy <= GR_N && E->flip == e))   // e[0] R (flip=0), e[1] L (flip=1)
            return 0;
        if (!gm_fin_lim(E->D, 5, 100) || !gm_fin_lim(E->pos, 3, 200) || !gm_fin_lim(E->Lu, 3, 200) || !gm_fin_lim(E->Ll, 3, 200) ||
            !gm_fin_lim(E->mu, 6, 10) || !gm_fin_lim(E->C, 14, 200) || !gm_fin_lim(E->B, 18, 200) || (E->have_Ecal && !gm_fin_lim(E->Ecal, 3, 200)))
            return 0;
    }
    return 1;
}
static GmConf *geo_load_model(const GeoCfg *c, const char **why) {
    *why = "";
    if (!c->mode) return NULL;
    if (!c->path[0]) { *why = "geo: no geoconf line"; return NULL; }
    char full[512];
    const char *sl = c->path[0] != '/' && g_cfg_path ? strrchr(g_cfg_path, '/') : NULL;
    if (sl) snprintf(full, sizeof full, "%.*s/%s", (int)(sl - g_cfg_path), g_cfg_path, c->path);
    else snprintf(full, sizeof full, "%s", c->path);
    FILE *f = fopen(full, "re");
    if (!f) { *why = "geo: geoconf not readable"; return NULL; }
    static char txt[1 << 15];                                         // conf thread only
    size_t n = fread(txt, 1, sizeof txt - 1, f);
    fclose(f);
    txt[n] = 0;
    GmConf *G = calloc(1, sizeof *G);
    if (!G) return NULL;
    const int nk = gm_parse(G, txt);                                  // -1 on an unknown or repeated key
    if (nk <= 0 || !geo_model_ok(G)) {
        fprintf(stderr, "frame-eyecal shim: geoconf refused (%d keys or out of range), geo off\n", nk);
        *why = "geo: geoconf refused";
        free(G);
        return NULL;
    }
    return G;
}
static void geo_start(void);
// conf thread: hands the geo section to the geo thread (which resets on it: a new wear) only if it changed, in mode,
// rate, log or the model's values (the model file keeps its name when the app rewrites it). hooked: the gate hook
// that feeds the fast tier is in place. Returns the final mode (0 without a model or the hook); *why: why off.
static int geo_loaded(const GeoCfg *c, int hooked, const char **why) {
    GmConf *G = NULL;
    *why = "";
    if (c->mode && !hooked) {
        fprintf(stderr, "frame-eyecal shim: geo on but the gate is not hooked, Valve's output\n");
        *why = "no per-frame hook";
    } else
        G = geo_load_model(c, why);
    GeoCfg n = *c;
    if (!G) n.mode = 0;
    // gm_parse zeroes the whole GmConf first, so equal confs compare equal byte for byte
    if (g_geo_handed && n.mode == g_geo.mode && n.rate == g_geo.rate && n.log == g_geo.log && !G == !g_geo_G &&
        (!G || !memcmp(G, g_geo_G, sizeof *G))) {
        free(G);
        return n.mode;
    }
    GeoHand *h = calloc(1, sizeof *h);
    GmConf *copy = G ? malloc(sizeof *G) : NULL;
    if (!h || (G && !copy)) {
        free(h);
        free(G);
        free(copy);
        *why = "geo: out of memory";
        return 0;
    }
    if (G) memcpy(copy, G, sizeof *G);
    free(g_geo_G);
    g_geo_G = copy;
    g_geo = n;
    g_geo_handed = 1;
    h->c = n;
    h->G = G;
    geo_hand_free(__atomic_exchange_n(&g_geo_pending, h, __ATOMIC_ACQ_REL));
    if (n.mode) geo_start();
    fprintf(stderr, "frame-eyecal shim: geo mode %d (rate %.1f, log %d)\n", n.mode, n.rate, n.log);
    return n.mode;
}

// dsp_service camera buffer: abstract unix socket, "ADSP" + SCM_RIGHTS fd, request 0, PROT_READ
#define GEO_BUF_LEN (16u << 20)
#define GEO_STRIDE 512
#define GEO_HDR 64
#define GEO_SLOT (GEO_HDR + GEO_STRIDE * GR_N)   // header, then GR_N rows of GR_N pixels and GEO_PAD zero bytes
#define GEO_PAD (GEO_STRIDE - GR_N)
// DMA writes bypass CPU caches: geo_inval the ranges to read, then one geo_inval_done before reading them
#ifdef GEO_TEST_BUF
static void geo_inval(const uint8_t *p, size_t len) { (void)p; (void)len; }
static void geo_inval_done(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
#else
static void geo_inval(const uint8_t *p, size_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = 4u << ((ctr >> 16) & 0xf);
    // "memory" clobbers: buffer loads must not move above the invalidate, nor merge across geo_inval_done
    for (uintptr_t a = (uintptr_t)p & ~(line - 1); a < (uintptr_t)p + len; a += line) __asm__ volatile("dc civac, %0" : : "r"(a) : "memory");
}
static void geo_inval_done(void) { __asm__ volatile("dsb ish" ::: "memory"); }
#endif
static void geo_fresh(const uint8_t *p, size_t len) {
    geo_inval(p, len);
    geo_inval_done();
}
static const uint8_t *geo_open_buffer(int *sock) {
    *sock = -1;
#ifdef GEO_TEST_BUF
    const char *bp = getenv("EYECAM_BUF");
    int bfd = bp ? open(bp, O_RDONLY | O_CLOEXEC) : -1;
    if (bfd < 0) return NULL;
    const uint8_t *bm = mmap(NULL, GEO_BUF_LEN, PROT_READ, MAP_SHARED, bfd, 0);
    close(bfd);
    return bm == MAP_FAILED ? NULL : bm;
#else
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return NULL;
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    memcpy(a.sun_path + 1, "dsp_service", 11);
    struct ucred cr;
    socklen_t cl = sizeof cr;
    if (connect(s, (struct sockaddr *)&a, offsetof(struct sockaddr_un, sun_path) + 12) != 0 ||
        getsockopt(s, SOL_SOCKET, SO_PEERCRED, &cr, &cl) != 0 || cr.uid != 0) {
        close(s);
        return NULL;
    }
    struct timeval tv = {5, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char data[64], ctl[CMSG_SPACE(8 * sizeof(int))];
    struct iovec iov = {data, sizeof data};
    struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = ctl, .msg_controllen = sizeof ctl};
    ssize_t n = recvmsg(s, &msg, MSG_CMSG_CLOEXEC);
    int fd = -1;
    const int want = n == 4 && !memcmp(data, "ADSP", 4) && !(msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC));
    for (struct cmsghdr *c = n > 0 ? CMSG_FIRSTHDR(&msg) : NULL; c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS || c->cmsg_len < CMSG_LEN(0)) continue;
        int cnt = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int)), fds[8];
        if (cnt > 8) cnt = 8;
        memcpy(fds, CMSG_DATA(c), (size_t)cnt * sizeof(int));
        for (int i = 0; i < cnt; i++) {
            struct stat st;
            if (want && fd < 0 && fstat(fds[i], &st) == 0 && st.st_size == GEO_BUF_LEN) fd = fds[i];
            else close(fds[i]);
        }
    }
    uint32_t req = 0;
    if (fd < 0 || send(s, &req, 4, MSG_NOSIGNAL) != 4) {
        if (fd >= 0) close(fd);
        close(s);
        return NULL;
    }
    const uint8_t *m = mmap(NULL, GEO_BUF_LEN, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) {
        close(s);
        return NULL;
    }
    *sock = s;
    return m;
#endif
}
static int geo_drain(int s) {   // 0 if dsp_service closed socket (gone/restarted)
    if (s < 0) return 1;
    char junk[256];
    ssize_t n;
    while ((n = recv(s, junk, sizeof junk, MSG_DONTWAIT)) > 0) {}
    return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
}
static int geo_is_header(const uint8_t *m, size_t o) {
    if (o + GEO_SLOT + GEO_PAD > GEO_BUF_LEN) return 0;
    uint64_t ts;
    memcpy(&ts, m + o, 8);
    if (ts < 10000000000ull || ts > 100000000000000000ull) return 0;   // 10 s .. 1e17 ns (~3.2 years awake)
    for (int i = 8; i < GEO_HDR; i++) if (m[o + i]) return 0;
    int nz = 0;
    for (int i = 0; i < GR_N; i++) nz += m[o + GEO_HDR + i] != 0;
    if (nz * 100 < 95 * GR_N) return 0;
    for (int i = GR_N; i < GEO_STRIDE; i++) if (m[o + GEO_HDR + i]) return 0;
    return 1;
}
static int geo_find_slots(const uint8_t *m, size_t *off) {           // 8 slots: [0..3] right eye, [4..7] left eye
    geo_fresh(m, GEO_BUF_LEN);
    int n = 0;
    for (size_t o = 0; o + GEO_SLOT <= GEO_BUF_LEN && n < 9; o += 8)
        if (geo_is_header(m, o)) {
            if (n < 8) off[n] = o;
            n++;
            o += GEO_SLOT - 8;
        }
    return n == 8;
}
static int geo_check_slots(const uint8_t *m, const size_t *off) {
    for (int i = 0; i < 8; i++) {
        geo_fresh(m + off[i], GEO_HDR + GEO_STRIDE);
        if (!geo_is_header(m, off[i])) return 0;
    }
    return 1;
}
static uint64_t geo_ts(const uint8_t *m, size_t o) {
    uint64_t ts;
    geo_fresh(m + o, 8);
    memcpy(&ts, m + o, 8);
    return ts;
}
static int geo_pick(const uint8_t *m, const size_t *off, int eye, uint64_t near, uint64_t *ts_out) {  // near == 0: newest
    int best = -1;
    uint64_t bd = 0, bt = 0;
    const uint64_t to = near ? near : UINT64_MAX;   // newest: the one nearest the end of time
    for (int i = eye * 4; i < eye * 4 + 4; i++) {
        uint64_t ts = geo_ts(m, off[i]);
        uint64_t d = ts > to ? ts - to : to - ts;
        if (best < 0 || d < bd) { best = i; bd = d; bt = ts; }
    }
    *ts_out = bt;
    return best;
}
static int geo_copy(const uint8_t *m, size_t o, uint64_t ts, uint8_t *dst) {   // 0 if timestamp changed mid-copy (torn)
    for (int r = 0; r < GR_N; r++) {
        const uint8_t *row = m + o + GEO_HDR + (size_t)r * GEO_STRIDE;
        geo_inval(row, GR_N);   // the row's pixels, not its padding
    }
    geo_inval_done();
    for (int r = 0; r < GR_N; r++) memcpy(dst + (size_t)r * GR_N, m + o + GEO_HDR + (size_t)r * GEO_STRIDE, GR_N);
    return geo_ts(m, o) == ts;
}

enum { GEO_HAVE_E = 1, GEO_HAVE_POFF = 2 };
#define GEO_GAP_S 1.0                         // camera pause beyond one sample period: SteamVR standby (headset off)
typedef struct {
    GmConf G;
    GmState st[2];
    TierSnap snap;
    int have[2];                              // GEO_HAVE_* per eye
    double poh[2][3][2]; int pon[2];          // last 3 pupil offsets per eye (ring)
    double last_tc;                           // right camera time of the last new frame, torn or not (0: none this run)
    double last_susp;                         // geo_susp() at that frame
    double period;                            // longest sample period, 1 / conf rate
    int idle;                                 // a tick since that frame found no new frame or lost the buffer
    int resume;                               // cameras resumed after a pause: the next pair starts a new wear
    long standby;
    FILE *log;
    long pairs, torn, nofresh, nomatch, bursts;
    double cpu_read, cpu_model;
    double burst_until;                       // CLOCK_MONOTONIC
    GmOut last_mo[2];
    GrOut last_ro[2];
} GeoRun;
static GrCtx g_geo_gr;
static uint32_t g_geo_wear;                   // persists across run resets
static uint8_t g_geo_img[2][GR_N * GR_N];
static double thread_cpu(void) { return clock_s(CLOCK_THREAD_CPUTIME_ID); }
static double geo_med3(double a, double b, double c) { return a > b ? (b > c ? b : a > c ? c : a) : (a > c ? a : b > c ? c : b); }
static GmFeat geo_feat(const GrOut *r) {
    GmFeat f = {r->ok, r->glints, r->px, r->py, r->diam, r->gux, r->guy, r->glx, r->gly, r->spacing, r->have_g ? r->vx : NAN};
    return f;
}
static void geo_read(const double tc[2], const TierNet *net[2], GrOut ro[2], GmFeat fs[2]) {
    for (int e = 0; e < 2; e++) { gr_read(&g_geo_gr, g_geo_img[e], GR_N, e, &ro[e]); fs[e] = geo_feat(&ro[e]); }
    const float open[2] = {net && net[0] ? net[0]->open[0] : NAN, net && net[1] ? net[1]->open[1] : NAN};
    cap_pair(fs, tc, mono_now() - raw_now(), open);
}
// Pupil offset: the median of the last 3 (the mean of 1 or 2 at first) rejects single-frame outliers without
// smearing the gaze-dependent offset
static void geo_poff_push(GeoRun *R, int e, const double p[2]) {
    double (*h)[2] = R->poh[e];
    memmove(h[1], h[0], 2 * sizeof h[0]);
    h[0][0] = p[0]; h[0][1] = p[1];
    if (R->pon[e] < 3) R->pon[e]++;
    for (int k = 0; k < 2; k++) {
        if (R->pon[e] == 1) R->snap.poff[e][k] = h[0][k];
        else if (R->pon[e] == 2) R->snap.poff[e][k] = (h[0][k] + h[1][k]) / 2;
        else R->snap.poff[e][k] = geo_med3(h[0][k], h[1][k], h[2][k]);
    }
}
static void geo_log_pair(const GeoRun *R, const double tc[2], const TierNet *net[2], const GrOut ro[2], const GmOut mo[2],
                         const double poff[2][2], double ms_read, double ms_model) {
    fprintf(R->log, "%.6f\t%.6f\t%.6f", tc[0], tc[1], raw_now());
    for (int e = 0; e < 2; e++)
        fprintf(R->log, "\t%d\t%d\t%.3f\t%.3f\t%.3f\t%d\t%d\t%.4f\t%.4f\t%.4f\t%.4f\t%.3f\t%.3f\t%d", ro[e].ok, ro[e].glints, ro[e].px,
                ro[e].py, ro[e].diam, mo[e].ok, mo[e].have_E, mo[e].yaw, mo[e].pitch, mo[e].misfit,
                net[e] ? 1e3 * (net[e]->ft - tc[e]) : NAN, poff[e][0], poff[e][1], R->snap.have[e]);
    fprintf(R->log, "\t%.3f\t%.3f\t%d\t%d\t%d\n", ms_read, ms_model, R->st[0].restarts, R->st[1].restarts, mono_now() < R->burst_until);
}
// A calibration made with one eye leaves the other eye's map at zero: that eye would always look straight ahead
static int geo_fitted(const GmEye *g) {
    for (size_t i = 0; i < sizeof g->C / sizeof g->C[0]; i++) if (g->C[i] != 0) return 1;
    return 0;
}
// tc: camera RAW times (s); net: model order [R, L] (NULL if unmatched)
static void geo_pair(GeoRun *R, const double tc[2], const TierNet *net[2]) {
    const TierCfg *tcf = &conf_read(&g_conf_geo)->tier;
    double c0 = thread_cpu();
    GrOut ro[2];
    GmFeat fs[2];
    geo_read(tc, net, ro, fs);
    double c1 = thread_cpu();
    GmOut mo[2];
    double poff[2][2] = {{NAN, NAN}, {NAN, NAN}};
    if (R->resume) {
        R->resume = 0;
        for (int e = 0; e < 2; e++) {
            R->st[e].t_restart = tc[e] - 1e-6;
            R->have[e] = 0;                                               // E and poff: both belong to the last wear
            R->snap.poff[e][0] = R->snap.poff[e][1] = NAN;
            R->pon[e] = 0;
        }
        R->snap.wear = ++g_geo_wear;
        R->standby++;
        if (R->G.burst_mm > 0) R->burst_until = mono_now() + R->G.burst_s;
    }
    for (int e = 0; e < 2; e++) {
        GmFeat f = fs[e];
        gm_frame(&R->G, e, &R->st[e], &f, tc[e], &mo[e]);
        // A restart reports its jump in mo (st.sh_j is zeroed then); a shift below sh_mm only in st.sh_j
        if (R->G.burst_mm > 0 && (mo[e].jump_mm > R->G.burst_mm || (R->st[e].sh_tj == tc[e] && R->st[e].sh_j > R->G.burst_mm))) {
            double nw = mono_now();
            if (nw >= R->burst_until) R->bursts++;
            R->burst_until = nw + R->G.burst_s;
        }
        TierSnap *s = &R->snap;
        if (mo[e].have_E) { memcpy(s->E[e], mo[e].E, sizeof s->E[e]); memcpy(s->o0[e], mo[e].o0, sizeof s->o0[e]); }
        if (ro[e].ok && isfinite(ro[e].diam)) s->diam[e] = ro[e].diam;
        const TierNet *n = net[e];
        if (ro[e].ok && isfinite(ro[e].px) && isfinite(ro[e].py) && n && tier_open(tcf, e, n->open[e], n->px[e], n->py[e])) {
            double u, v;
            tier_project(&R->G.e[e], n->px[e], n->py[e], &u, &v);
            poff[e][0] = ro[e].px - u; poff[e][1] = ro[e].py - v;
            geo_poff_push(R, e, poff[e]);
            R->have[e] |= GEO_HAVE_POFF;
        }
        if (mo[e].have_E) R->have[e] |= GEO_HAVE_E;
        s->have[e] = R->have[e] == (GEO_HAVE_E | GEO_HAVE_POFF) && isfinite(s->diam[e]) && geo_fitted(&R->G.e[e]);
    }
    tier_snap_write(&R->snap);
    double c2 = thread_cpu();
    R->cpu_read += c1 - c0;
    R->cpu_model += c2 - c1;
    R->pairs++;
    memcpy(R->last_mo, mo, sizeof mo);
    memcpy(R->last_ro, ro, sizeof ro);
    if (R->log) geo_log_pair(R, tc, net, ro, mo, poff, 1e3 * (c1 - c0), 1e3 * (c2 - c1));
}
static const char k_geo_log_head[] =
    "cam_r\tcam_l\tdone\tR_ok\tR_gl\tR_px\tR_py\tR_diam\tR_mok\tR_hasE\tR_yaw\tR_pitch\tR_misfit\tR_net_ms\tR_poffx\tR_poffy\tR_snap"
    "\tL_ok\tL_gl\tL_px\tL_py\tL_diam\tL_mok\tL_hasE\tL_yaw\tL_pitch\tL_misfit\tL_net_ms\tL_poffx\tL_poffy\tL_snap"
    "\tms_read\tms_model\tR_rs\tL_rs\tburst\n";

static void geo_run_reset(GeoRun *R) {
    memset(R->st, 0, sizeof R->st);
    gm_pair(R->st);                                                         // link eyes for sh_both
    memset(g_geo_gr.trk, 0, sizeof g_geo_gr.trk);
    R->burst_until = 0;
    memset(&R->snap, 0, sizeof R->snap);
    R->snap.wear = ++g_geo_wear;                                            // reset counts as put-on
    R->have[0] = R->have[1] = 0;
    R->pon[0] = R->pon[1] = 0;
    R->last_tc = R->last_susp = 0;
    R->idle = R->resume = 0;
    R->snap.G = R->G;
    R->snap.diam[0] = R->snap.diam[1] = NAN;
    tier_snap_write(&R->snap);
}
static void geo_log_open(GeoRun *R, int want) {
    if (!want && R->log) { fclose(R->log); R->log = NULL; }
    if (!want || R->log) return;
    const char *home = getenv("HOME");
    char p[512], ts[32] = "unknown";
    time_t now = time(NULL);
    struct tm tmv;
    if (localtime_r(&now, &tmv)) strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", &tmv);
    snprintf(p, sizeof p, "%s/.local/share/frame-eyecal/geo-%s.tsv", home ? home : "/tmp", ts);
    R->log = fopen_w644(p);
    if (R->log) fputs(k_geo_log_head, R->log);
    fprintf(stderr, "frame-eyecal shim: geo log %s%s\n", p, R->log ? "" : " NOT opened");
}
static void geo_summary(GeoRun *R, double secs) {
    const uint64_t ns = __atomic_exchange_n(&g_tier_cpu_ns, 0, __ATOMIC_RELAXED), nt = __atomic_exchange_n(&g_tier_cpu_n, 0, __ATOMIC_RELAXED);
    static uint64_t po0, pv0, fr0;   // the publish and gate threads count concurrently: read each counter once
    uint64_t frames = 0;
    for (int k = 0; k < SHIM_TIER_N; k++) frames += __atomic_load_n(&g_tier_n[k], __ATOMIC_RELAXED);
    const uint64_t fr = frames - fr0;
    fr0 = frames;
    const uint64_t ours = __atomic_load_n(&g_pub_n[SHIM_PUB_OURS], __ATOMIC_RELAXED);
    const uint64_t valve = __atomic_load_n(&g_pub_n[SHIM_PUB_OLD], __ATOMIC_RELAXED) + __atomic_load_n(&g_pub_n[SHIM_PUB_LIMIT], __ATOMIC_RELAXED) +
                           __atomic_load_n(&g_pub_n[SHIM_PUB_DIST], __ATOMIC_RELAXED);
    const uint64_t po = ours - po0, pv = valve - pv0;
    po0 = ours; pv0 = valve;
    fprintf(stderr, "frame-eyecal shim: geo %.0f s: pairs %ld (%.2f /s), torn %ld, no new frame %ld, no network frame %ld, bursts %ld, camera pauses (standby) %ld; "
                    "published ours %lu, Valve's %lu; reader %.2f ms, model %.3f ms per pair (thread CPU); fast tier %lu frames, %.1f us per frame\n",
            secs, R->pairs, R->pairs / secs, R->torn, R->nofresh, R->nomatch, R->bursts, R->standby, (unsigned long)po, (unsigned long)pv, R->pairs ? 1e3 * R->cpu_read / R->pairs : 0,
            R->pairs ? 1e3 * R->cpu_model / R->pairs : 0, (unsigned long)fr, nt ? 1e-3 * (double)ns / (double)nt : 0);
    R->pairs = R->torn = R->nofresh = R->nomatch = R->bursts = R->standby = 0;
    R->cpu_read = R->cpu_model = 0;
}

static double geo_susp(void) { return clock_s(CLOCK_BOOTTIME) - raw_now(); }   // grows by the time spent suspended
// New wear only after a camera pause: SteamVR stops the cameras in standby, which Valve enters from the proximity
// sensor with a per-unit EEPROM threshold (proxfar). Lids closed for any time keep the cameras running. A gap between
// sampled frames counts only if a tick inside it found no new frame (a stalled geo thread finds the newest frame at
// once), or if the system suspended (RAW camera time stops then). Not a new wear: a reseat faster than standby, or a
// headset lifted onto the forehead with the proximity sensor still covered; gm_frame's shift detector handles those.
static int geo_paused(GeoRun *R, double t, double susp) {
    const int p = R->last_tc > 0 && ((R->idle && t - R->last_tc > GEO_GAP_S + R->period) || susp - R->last_susp > GEO_GAP_S);
    R->last_tc = t;
    R->last_susp = susp;
    R->idle = 0;
    return p;
}
// Returns -2 socket closed, -1 invalid slots, 0 no fresh/torn pair, 1 ok. model=0: capture only.
static int geo_tick(GeoRun *R, const uint8_t *m, const size_t *off, int sock, uint64_t *last_r, int model) {
    if (!geo_drain(sock)) { R->idle = 1; return -2; }
    if (!geo_check_slots(m, off)) { R->idle = 1; return -1; }
    uint64_t tr, tl;
    int ir = geo_pick(m, off, 0, 0, &tr);
    if (tr == *last_r) { R->nofresh++; R->idle = 1; return 0; }
    *last_r = tr;
    if (geo_paused(R, tr * 1e-9, geo_susp())) R->resume = 1;   // before the copy: a torn frame still ends the pause
    int il = geo_pick(m, off, 1, tr, &tl);
    for (int w = 0; w < 25 && tl + 2000000ull < tr; w++) {                      // wait <= 5 ms for matching left frame
        geo_sleep(200000);
        il = geo_pick(m, off, 1, tr, &tl);
    }
    if (!geo_copy(m, off[ir], tr, g_geo_img[0]) || !geo_copy(m, off[il], tl, g_geo_img[1])) { R->torn++; return 0; }
    double tc[2] = {tr * 1e-9, tl * 1e-9};
    TierNet nb[2];
    const TierNet *net[2] = {NULL, NULL};
    if (model || __atomic_load_n(&g_tier_net_n, __ATOMIC_ACQUIRE) > 0) {
        for (int w = 0; w < 30; w++) {
            for (int e = 0; e < 2; e++) if (!net[e] && tier_net_at(tc[e], &nb[e])) net[e] = &nb[e];
            if ((net[0] && net[1]) || raw_now() > tc[0] + 0.06) break;
            geo_sleep(2000000);
        }
    }
    if (!model) {
        GrOut ro[2];
        GmFeat fs[2];
        geo_read(tc, net, ro, fs);
        R->pairs++;
        return 1;
    }
    R->nomatch += !net[0] + !net[1];
    geo_pair(R, tc, net);
    return 1;
}

static GeoRun g_geo_run;
// Drops the buffer and the connection; the next tick reopens at once and finds the slots again.
static void geo_close_buffer(const uint8_t **m, int *sock, int *have_slots, double *retry) {
    munmap((void *)*m, GEO_BUF_LEN);
    close(*sock);
    *m = NULL;
    *sock = -1;
    *have_slots = 0;
    *retry = 0;
}
static void *geo_thread(void *arg) {
    (void)arg;
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, NULL);
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);             // nice 10: below tracker priority
    GeoRun *R = &g_geo_run;
    GeoCfg c = {0};
    int sock = -1, have_slots = 0, have_G = 0;
    const uint8_t *m = NULL;
    size_t off[8];
    double next = mono_now(), retry = 0, sum_t0 = mono_now();
    uint64_t last_r = 0;
    geo_run_reset(R);                                                       // before any conf: no eyes, eyes linked
    for (;;) {
        GeoHand *h = __atomic_exchange_n(&g_geo_pending, NULL, __ATOMIC_ACQ_REL);
        if (h) {                                                            // one reset per conf load
            c = h->c;
            have_G = c.mode && h->G;
            if (h->G) R->G = *h->G;
            R->period = c.rate > 0 ? 1.0 / c.rate : 0;
            geo_hand_free(h);
            geo_run_reset(R);
            geo_log_open(R, c.mode && c.log);
        }
        const int cap = cap_poll(mono_now()), model = c.mode && have_G;
        if (!model && !cap) {
            // Drain socket while idle so messages don't back up and dead connections are detected
            if (sock >= 0 && !geo_drain(sock)) geo_close_buffer(&m, &sock, &have_slots, &retry);
            geo_sleep(500000000);
            next = mono_now();
            continue;
        }
        double now = mono_now();
        rc_poll_map(now);
        if (now - sum_t0 >= 60) { geo_summary(R, now - sum_t0); sum_t0 = now; if (R->log) fflush(R->log); }
        if (!m || !have_slots) {
            // Drain here too: messages must not pile up, and a dsp_service restart must be noticed
            if (m && !geo_drain(sock)) geo_close_buffer(&m, &sock, &have_slots, &retry);
            if (now < retry) { geo_sleep(200000000); continue; }
            retry = now + 5;
            if (!m) m = geo_open_buffer(&sock);
            if (!m) { fprintf(stderr, "frame-eyecal shim: geo: camera buffer not available, retry in 5 s\n"); continue; }
            have_slots = geo_find_slots(m, off);
            if (!have_slots) { fprintf(stderr, "frame-eyecal shim: geo: frame slots not found (cameras off?), retry in 5 s\n"); continue; }
            fprintf(stderr, "frame-eyecal shim: geo: camera buffer open, slots found\n");
            next = now;
        }
        double hz = 0;
        if (model) hz = R->G.burst_mm > 0 && now < R->burst_until ? R->G.burst_hz : c.rate;
        if (cap && hz < SHIM_CAL_HZ) hz = SHIM_CAL_HZ;
        next += 1.0 / hz;
        if (next < now - 1) next = now;                                        // clamp after suspend to avoid catch-up burst
        struct timespec ts = {(time_t)next, (long)((next - (double)(time_t)next) * 1e9)};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        int t = geo_tick(R, m, off, sock, &last_r, model);
        if (t == -2) {
            fprintf(stderr, "frame-eyecal shim: geo: dsp_service closed the connection, reopening\n");
            geo_close_buffer(&m, &sock, &have_slots, &retry);
        } else if (t < 0) have_slots = 0;
    }
    return NULL;
}
static int g_geo_started;   // conf thread (tests set it to keep the thread from starting)
static void geo_start(void) {
    if (g_geo_started) return;
    g_geo_started = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, geo_thread, NULL)) {
        g_geo_started = 0;
        fprintf(stderr, "frame-eyecal shim: geo thread not started\n");
    } else pthread_detach(th);
}
#endif
