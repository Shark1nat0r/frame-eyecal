// Calibration capture (geo thread): while the app's request file exists, each reader pair goes to SHIM_CAL_PATH.
#ifndef CAPTURE_H
#define CAPTURE_H
#include "geo_model.h"

#define CAP_SHM_SIZE (sizeof(ShimCalHeader) + (size_t)SHIM_CAL_N * sizeof(ShimCalFrame))

static ShimCalHeader *g_cap;
static int g_cap_on; // atomic flag read by gate hook to feed network openness during capture
static double g_cap_check;
static int g_cap_expired; // stays set until the request changes so a finished capture isn't truncated
static uint64_t g_cap_token; // token of the request being (or last) captured
static void cap_status(int on) {
    if (!g_st) return;
    st_begin();
    g_st->capturing = on;
    st_end();
}
static void cap_stop(void) {
    if (!g_cap) return;
    __atomic_store_n(&g_cap_on, 0, __ATOMIC_RELEASE);
    munmap(g_cap, CAP_SHM_SIZE);
    g_cap = NULL;
    cap_status(0);
    fprintf(stderr, "frame-eyecal shim: capture stopped\n");
}
static void cap_start(double now, uint64_t token) {
    unlink(SHIM_CAL_PATH); // a new file: never shrink one the app may have mapped (SIGBUS)
    ShimCalHeader *p = shm_map_rw(SHIM_CAL_PATH, CAP_SHM_SIZE, O_TRUNC);
    if (!p) return;
    g_cap = p;
    g_cap_token = token;
    g_cap->frame_size = sizeof(ShimCalFrame);
    g_cap->cap = SHIM_CAL_N;
    g_cap->started = now;
    g_cap->token = token;
    __atomic_store_n(&g_cap->count, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_cap->magic, SHIM_CAL_MAGIC, __ATOMIC_RELEASE);
    __atomic_store_n(&g_cap_on, 1, __ATOMIC_RELEASE);
    cap_status(1);
    fprintf(stderr, "frame-eyecal shim: capture started\n");
}
// The app's request: our own regular file, not a link, holding a decimal token (0 if none). 0: no request.
static int cap_request(uint64_t *token) {
    *token = 0;
    const int fd = open(SHIM_CAL_REQ_PATH, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    char buf[32];
    const int own = fstat(fd, &st) == 0 && own_reg(&st);
    const ssize_t n = own ? read(fd, buf, sizeof buf - 1) : -1;
    close(fd);
    if (n > 0) {
        buf[n] = 0;
        *token = strtoull(buf, NULL, 10);
    }
    return own;
}
static int cap_poll(double now) {
    if (now - g_cap_check >= 0.5) {
        g_cap_check = now;
        uint64_t token;
        const int want = cap_request(&token);
        if (!want || token != g_cap_token) {
            g_cap_expired = 0;
            cap_stop(); // a new request starts a new capture
        }
        if (want && !g_cap && !g_cap_expired) cap_start(now, token);
        if (g_cap && now - g_cap->started > SHIM_CAL_MAX_S) {
            cap_stop();
            g_cap_expired = 1;
        }
    }
    return g_cap != NULL;
}
// f, tc, open in model order [R, L]; tc in CLOCK_MONOTONIC_RAW (s); raw_to_mono converts to CLOCK_MONOTONIC.
static void cap_pair(const GmFeat f[2], const double tc[2], double raw_to_mono, const float open[2]) {
    if (!g_cap) return;
    uint64_t n = __atomic_load_n(&g_cap->count, __ATOMIC_RELAXED);
    ShimCalFrame *c = (ShimCalFrame *)(g_cap + 1) + n % SHIM_CAL_N;
    for (int e = 0; e < 2; e++) {
        c->t[e] = tc[e] + raw_to_mono;
        c->ok[e] = f[e].ok;
        c->glints[e] = f[e].glints;
        const double v[9] = {f[e].px, f[e].py, f[e].diam, f[e].gux, f[e].guy, f[e].glx, f[e].gly, f[e].spacing, f[e].vx};
        memcpy(c->f[e], v, sizeof v);
        c->open[e] = open ? open[e] : NAN;
    }
    __atomic_store_n(&g_cap->count, n + 1, __ATOMIC_RELEASE);
}
#endif
