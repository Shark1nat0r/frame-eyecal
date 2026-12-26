// LD_PRELOAD custom eye tracker shim for Valve's `eyetracking` server (passive on unknown build/layout).
// Shared layout for SteamVR 2.19.5 and 2.19.7 (exact IDs in tracker_builds.h):
//   publish (0xf1770): lock(base+0x08); memcpy(base+0x157, rec, 0xebc); ++*(u32*)(base+0x38); unlock(base+0x08)
//   record: +5 f64 time, +13/+25 L/R gaze (3xf32, -z fwd), +73/+85 2nd L/R pair, +61 fused fixation pt (m, reaches OpenXR)
//   eye gate (0xf0958): float kl(mean, var, ref_mean, ref_var); call sites L=0x10f4c8, R=0x10f4e4.
//     At 0x10f4e4, `var` = frame_struct + 0x44: +0 f64 RAW camera time, +0x0c/+0x38 L/R 11-float network outputs.
// Config ($FRAME_EYECAL_CONF, polled 1 Hz): id, geo, geoconf, geolog, blink, open_min, dist, ipd, euro, recentre, rcsave,
// one_eye.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "shim_proto.h"
#include "tracker_builds.h"

#define MMAP_VERSION 5u
#define OFF_S2C_MUTEX 0x08
#define OFF_S2C_COUNT 0x38
#define OFF_REC 0x157
#define REC_SIZE 0xebc
// Record fields (byte offsets): f64 time; 3 x f32 gaze directions (-z forward) and fixation point (m)
#define REC_T 5
#define REC_L 13
#define REC_R 25
#define REC_FIX 61
#define REC_L2 73
#define REC_R2 85

// Threads: any thread may call pthread_mutex_unlock. Shared state below is atomic or owned as noted.
static int (*real_unlock)(pthread_mutex_t *); // atomic; resolved lazily, so unlocks before shim_ctor are forwarded
static int g_ok = -1;         // atomic: -1 unknown, 0 passive, 1 verified (set once, by init)
static int g_ctor_done;       // atomic: shim_ctor ran (g_build_match is final); init waits for it
static int g_init_claim;      // atomic run-once for init
static uint8_t *g_base;       // atomic (release/acquire): eye-server.mmap
static char g_scan_busy;      // one thread scans /proc/self/maps at a time; it owns g_scan_*
static double g_scan_check;
static double g_last_pub;     // atomic (__atomic_load/store): CLOCK_MONOTONIC of the last new record
static uint32_t g_last_count; // S2C mutex holder
static double g_cfg_check;    // S2C mutex holder
static char g_cfg_busy;       // one load_cfg at a time
static const char *g_cfg_path;
static uintptr_t g_exe;
static int g_build_match;

static double clock_s(clockid_t c) {
    struct timespec ts;
    clock_gettime(c, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}
static double mono_now(void) { return clock_s(CLOCK_MONOTONIC); }
// Conf line `key value`: copies value (to the end of the line, at most n - 1 chars) to dst; 0 if another key
static int conf_str(const char *line, const char *key, char *dst, size_t n) {
    const size_t k = strlen(key);
    if (strncmp(line, key, k)) return 0;
    size_t len = strcspn(line + k, "\r\n");
    if (len >= n) len = n - 1;
    memcpy(dst, line + k, len);
    dst[len] = 0;
    return 1;
}

// Spinlock serialises seqlock writers across gate hook (losses/rc) and conf/geo threads. The gate hook (tracker
// thread) only ever tries it and retries on a later frame; the others spin briefly, then yield.
static ShimStatus *g_st;
static char g_st_lock;
static void st_begin(void) {
    if (!g_st) return;
    for (int n = 0; __atomic_test_and_set(&g_st_lock, __ATOMIC_ACQUIRE); n++)
        if (n >= 64) sched_yield();
    shim_seq_begin(&g_st->seq);
}
// Gate hook: 1 if the lock was taken (call st_end), 0 if busy or no status file
static int st_try_begin(void) {
    if (!g_st || __atomic_test_and_set(&g_st_lock, __ATOMIC_ACQUIRE)) return 0;
    shim_seq_begin(&g_st->seq);
    return 1;
}
static void st_end(void) {
    if (!g_st) return;
    shim_seq_end(&g_st->seq);
    __atomic_clear(&g_st_lock, __ATOMIC_RELEASE);
}
// The app's and overlay's files: our own regular files (they run as the same user)
static int own_reg(const struct stat *st) { return S_ISREG(st->st_mode) && st->st_uid == geteuid(); }
// Our own regular file in /dev/shm, not a link, mode 0600; closes fd if not
static int shm_own(int fd) {
    struct stat st;
    if (fd < 0) return 0;
    if (fstat(fd, &st) == 0 && own_reg(&st) && fchmod(fd, 0600) == 0) return 1;
    close(fd);
    return 0;
}
// Opens path for writing as mode 0644 (Valve's tracker runs with umask 0, so fopen would make it 0666); NULL on failure
static FILE *fopen_w644(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    FILE *f = fchmod(fd, 0644) == 0 ? fdopen(fd, "w") : NULL;
    if (!f) close(fd);
    return f;
}
// Maps our own /dev/shm file read-write, sized to size (oflags: extra open flags such as O_TRUNC); NULL on failure
static void *shm_map_rw(const char *path, size_t size, int oflags) {
    int fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | oflags, 0600);
    if (!shm_own(fd)) return NULL;
    void *p = ftruncate(fd, (off_t)size) == 0 ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}
_Static_assert(SHIM_PASSIVE == 0 && SHIM_RC_OFF == 0, "st_open zeroes state and rc_state");
static void st_open(void) {
    if (g_st) return;
    ShimStatus *p = shm_map_rw(SHIM_STATUS_PATH, 4096, 0);
    if (!p) return;
    g_st = p;
    shim_seq_recover(&g_st->seq); // the previous tracker may have died mid-write
    st_begin();
    g_st->magic = SHIM_STATUS_MAGIC;
    g_st->proto = SHIM_PROTO_VERSION;
    memset(&g_st->pid, 0, sizeof *g_st - offsetof(ShimStatus, pid)); // every field after seq
    g_st->pid = (int32_t)getpid();
    g_st->rc_dE = -1;
    st_end();
}
static void st_set(int state, const char *why) {
    if (!g_st) return;
    st_begin();
    g_st->state = state;
    snprintf(g_st->why, sizeof g_st->why, "%.63s", why ? why : "");
    st_end();
}

#include "capture.h"
#include "euro.h"
#include "geo_live.h"

// Gate hook thread. Eyes in model order [R, L], as everywhere in the shim; gate_status flips them to the status
// file's [L, R].
static double g_used_at[2], g_loss_prev;
static uint32_t g_loss_n[2];
static int g_loss_dirty;
static void loss_frame(double now) {
    if (now - g_loss_prev > 2.0) g_used_at[0] = g_used_at[1] = 0; // > 2 s gap (headset off): reset, not a loss
    g_loss_prev = now;
    for (int e = 0; e < 2; e++) {
        if (!g_ts.used[e]) continue;
        double gap = g_used_at[e] > 0 ? now - g_used_at[e] : 0;
        g_used_at[e] = now;
        if (gap <= SHIM_LOSS_MIN_S) continue;
        g_loss_n[e]++;
        g_loss_dirty = 1;
    }
}

static void rc_log(void) {
    static const char *const nm[] = {"off", "wait", "want a dot", "dot shown", "applied", "not needed", "failed", "reused"};
    const int n = (int)(sizeof nm / sizeof *nm);
    fprintf(stderr, "frame-eyecal shim: recentre %u: %s (max |dE| %.2f mm, offsets R %+.2f %+.2f L %+.2f %+.2f deg)\n", g_rc.req,
            g_rc.state >= 0 && g_rc.state < n ? nm[g_rc.state] : "?", g_rc.dE, g_rc.off[0][0], g_rc.off[0][1], g_rc.off[1][0], g_rc.off[1][1]);
}
// Gate hook thread: tries the status lock once per frame and never waits. Whatever is due stays due while the lock
// is busy: losses, the counters about every 0.25 s (geo on), re-centre changes (any mode, so rc_off reaches the overlay).
static double g_cnt_t;
static void gate_status(double now, int mode) {
    const int cnt = mode && now - g_cnt_t >= 0.25, rc = g_rc.dirty;
    if (!g_st) {
        if (rc) {
            g_rc.dirty = 0;
            rc_log();
        }
        return;
    }
    if ((g_loss_dirty || cnt || rc) && st_try_begin()) {
        for (int s = 0; s < 2; s++) { // status order: [0] L, [1] R
            const int e = 1 - s;
            if (g_loss_dirty) g_st->loss_n[s] = g_loss_n[e];
            for (int k = 0; cnt && k < SHIM_EYE_N; k++) g_st->eye_n[s][k] = __atomic_load_n(&g_eye_n[e][k], __ATOMIC_RELAXED);
            for (int k = 0; rc && k < 2; k++) g_st->rc_off[s][k] = (float)g_rc.off[e][k];
        }
        if (cnt) {
            for (int k = 0; k < SHIM_TIER_N; k++) g_st->tier_n[k] = __atomic_load_n(&g_tier_n[k], __ATOMIC_RELAXED);
            for (int k = 0; k < SHIM_PUB_N; k++) g_st->pub_n[k] = __atomic_load_n(&g_pub_n[k], __ATOMIC_RELAXED);
            g_cnt_t = now;
        }
        if (rc) {
            g_st->rc_req = g_rc.req;
            g_st->rc_state = g_rc.state;
            g_st->rc_dE = g_rc.dE;
            g_st->rc_t = g_rc.t_state;
        }
        st_end();
        g_loss_dirty = 0;
        if (rc) {
            g_rc.dirty = 0;
            rc_log();
        }
    }
    g_st->last_frame = now; // heartbeat only
}

#define GATE_FN 0xf0958
static const uint32_t k_gate_orig[4] = {0xa9b97bfd, 0x910003fd, 0x6d0537ec, 0xbd40006c};
// stp x29,x30,[sp,#-112]! / mov x29,sp / stp d12,d13,[sp,#80] / ldr s12,[x3] (PC-independent)
typedef float (*gate_fn)(const float *, const float *, const float *, const float *);
static gate_fn g_gate_tramp;
static uintptr_t g_gate_base;
__attribute__((noinline)) static float gate_hook(const float *m, const float *v, const float *rm, const float *rv) {
    uintptr_t ra = (uintptr_t)__builtin_extract_return_addr(__builtin_return_address(0));
    float kl = g_gate_tramp(m, v, rm, rv);
    const uintptr_t site = ra - g_gate_base;
    if (v && site == 0x10f4e4) { // R call site: both eyes populated in obj
        const float *obj = (const float *)((const uint8_t *)v - 0x44);
        const float *eo[2] = {obj + 14, obj + 3}; // model order: [0] R (+0x38), [1] L (+0x0c)
        double now = mono_now(), ft;
        memcpy(&ft, obj, 8); // RAW clock
        const int mode = conf_read(&g_conf_gate)->geo_mode;
        if (mode || __atomic_load_n(&g_cap_on, __ATOMIC_RELAXED)) tier_net_put(ft, eo);
        if (mode) {
            tier_frame(eo, now, mode == 2);
            if (mode == 2) loss_frame(now);
        } else
            rc_off(now);
        gate_status(now, mode);
    }
    return kl;
}

static void put_jump(uint32_t *at, const void *to) { // ldr x16, #8; br x16; .quad to
    uint32_t j[4] = {0x58000050, 0xd61f0200, 0, 0};
    uint64_t a = (uint64_t)(uintptr_t)to;
    memcpy(j + 2, &a, 8);
    memcpy(at, j, sizeof j);
}
static int gate_patch(uint32_t *fn, uintptr_t base) {
    if (memcmp(fn, k_gate_orig, sizeof k_gate_orig)) {
        fprintf(stderr, "frame-eyecal shim: eye gate: unexpected code, not hooked\n");
        return 0;
    }
    const long ps = sysconf(_SC_PAGESIZE);
    uint32_t *tr = mmap(NULL, (size_t)ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tr == MAP_FAILED) return 0;
    memcpy(tr, k_gate_orig, sizeof k_gate_orig);
    put_jump(tr + 4, fn + 4);
    if (mprotect(tr, (size_t)ps, PROT_READ | PROT_EXEC)) {
        fprintf(stderr, "frame-eyecal shim: eye gate: trampoline mprotect failed, not hooked\n");
        munmap(tr, (size_t)ps);
        return 0;
    }
    __builtin___clear_cache((char *)tr, (char *)(tr + 8));
    g_gate_tramp = (gate_fn)(void *)tr;
    g_gate_base = base;
    uintptr_t page = (uintptr_t)fn & ~(uintptr_t)(ps - 1);
    size_t len = ((uintptr_t)fn + 16 > page + (uintptr_t)ps) ? 2 * (size_t)ps : (size_t)ps;
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        fprintf(stderr, "frame-eyecal shim: eye gate: mprotect failed\n");
        g_gate_tramp = NULL;
        munmap(tr, (size_t)ps);
        return 0;
    }
    put_jump(fn, (const void *)gate_hook);
    mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)fn, (char *)(fn + 4));
    fprintf(stderr, "frame-eyecal shim: eye gate hooked\n");
    return 1;
}

static int supported_build(const uint8_t *id, size_t len) {
    static const char hex[] = "0123456789abcdef";
    char text[41];
    if (len != 20) return 0;
    for (size_t i = 0; i < len; i++) {
        text[2 * i] = hex[id[i] >> 4];
        text[2 * i + 1] = hex[id[i] & 15];
    }
    text[40] = 0;
    for (size_t i = 0; i < sizeof kCustomTrackerBuilds / sizeof kCustomTrackerBuilds[0]; i++)
        if (!strcmp(text, kCustomTrackerBuilds[i])) return 1;
    return 0;
}

static int note_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    if (info->dlpi_name && info->dlpi_name[0]) return 0; // main executable only
    g_exe = info->dlpi_addr;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_NOTE) continue;
        const uint8_t *p = (const uint8_t *)(info->dlpi_addr + ph->p_vaddr), *end = p + ph->p_memsz;
        while (p + 12 <= end) {
            uint32_t namesz, descsz, type;
            memcpy(&namesz, p, 4);
            memcpy(&descsz, p + 4, 4);
            memcpy(&type, p + 8, 4);
            const uint8_t *desc = p + 12 + ((namesz + 3) & ~3u);
            if (type == NT_GNU_BUILD_ID && namesz == 4 && desc + descsz <= end &&
                !memcmp(p + 12, "GNU", 4) && supported_build(desc, descsz)) *(int *)data = 1;
            p = desc + ((descsz + 3) & ~3u);
        }
    }
    return 1;
}

// Verify build, clear LD_PRELOAD so child helpers don't inherit shim, and hook gate before threads start.
__attribute__((constructor)) static void shim_ctor(void) {
#ifdef FRAME_EYECAL_SHIM_TEST
    g_build_match = 1;
    st_open();
#else
    dl_iterate_phdr(note_cb, &g_build_match);
    if (g_build_match) {
        unsetenv("LD_PRELOAD");
        st_open();
        if (g_exe) gate_patch((uint32_t *)(g_exe + GATE_FN), g_exe);
    }
#endif
    __atomic_store_n(&g_ctor_done, 1, __ATOMIC_RELEASE); // also on an unknown build: init then goes passive
}

static void load_cfg_locked(void);
// Conf thread: whichever thread finds the conf due (at most one at a time; a busy load skips this round)
static void load_cfg(void) {
    if (__atomic_test_and_set(&g_cfg_busy, __ATOMIC_ACQUIRE)) return;
    load_cfg_locked();
    __atomic_clear(&g_cfg_busy, __ATOMIC_RELEASE);
}
// A conf file's contents; missing lines keep the defaults, and a missing file is all defaults (Valve's output)
typedef struct {
    char id[48], rcsave[512];
    GeoCfg geo;
    ShimCfg run;   // run.geo_mode: set by conf_apply from geo_loaded
} ConfFile;
static void cfg_parse(FILE *f, ConfFile *c) {
    *c = (ConfFile){.run = SHIM_CFG_DEF};
    float om[2] = {0, 0};
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
        int n;
        if (geo_parse(line, &c->geo)) continue;
        if ((n = tier_parse(line, &c->run.tier, om))) {
            if (n < 0) fprintf(stderr, "frame-eyecal shim: line refused (count or range), default kept: %s", line);
            continue;
        }
        if ((n = rc_parse(line, &c->run.rc))) {
            if (n < 0) fprintf(stderr, "frame-eyecal shim: recentre line refused (count or range), off: %s", line);
            continue;
        }
        if ((n = eu_parse(line, &c->run.eu))) {
            if (n < 0) fprintf(stderr, "frame-eyecal shim: euro line refused (out of range): %s", line);
            continue;
        }
        if ((n = tier_one_parse(line, &c->run.one_eye))) {
            if (n < 0) fprintf(stderr, "frame-eyecal shim: one_eye line refused, both eyes: %s", line);
            continue;
        }
        if (conf_str(line, "rcsave ", c->rcsave, sizeof c->rcsave)) continue;
        conf_str(line, "id ", c->id, sizeof c->id);
    }
    tier_parse_end(&c->run.tier, om);
    tier_one_cfg(&c->run);
}

// Conf thread state
static struct {
    int state;   // 0 nothing applied yet, 1 the file applied, 2 no file: the defaults applied (once, on the edge)
    time_t mtime;
    long mtime_ns;
    ConfFile cur;   // last applied
} g_cfile;
static void st_set_cfg(int cal_on, const char *id, const char *why) {
    if (!g_st) return;
    st_begin();
    g_st->cal_on = cal_on;
    snprintf(g_st->conf_id, sizeof g_st->conf_id, "%.47s", id);
    snprintf(g_st->why, sizeof g_st->why, "%.63s", why);
    st_end();
}
// Applies a parsed conf. Each section reaches its thread only when it changed, so an unrelated edit (say the filter)
// neither restarts the slow tier (a new wear, a new re-centre check) nor reloads the saved re-centre.
static int conf_apply(ConfFile *c) {
    const ConfFile *o = &g_cfile.cur;
    const char *why;
    c->run.geo_mode = geo_loaded(&c->geo, g_gate_tramp != NULL, &why);   // hands over the geo section if it changed
    const int new_id = g_cfile.state == 0 || strcmp(c->id, o->id);
    if (new_id || strcmp(c->rcsave, o->rcsave)) {
        // Another calibration: an APPLIED posted since this poll's flush belongs to the old one, not to this id
        if (new_id) __atomic_store_n(&g_rc_save_done, __atomic_load_n(&g_rc_save_seq, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
        rc_saved_load(c->rcsave, c->id);
    }
    conf_set(&c->run);   // after geo_loaded: the gate hook and publish see the final mode
    st_set_cfg(c->run.geo_mode == 2, c->id, why);
    g_cfile.cur = *c;
    return c->run.geo_mode;
}
static void load_cfg_locked(void) {
    static ConfFile c;   // conf thread
    rc_save_flush(g_cfile.cur.rcsave, g_cfile.cur.id);
    struct stat st;
    if (!g_cfg_path || stat(g_cfg_path, &st) != 0) {
        if (g_cfile.state == 2) return;
        if (g_cfile.state == 1) fprintf(stderr, "frame-eyecal shim: config gone, Valve's output\n");
        cfg_parse(NULL, &c);
        conf_apply(&c);
        g_cfile.state = 2;
        return;
    }
    if (g_cfile.state == 1 && st.st_mtime == g_cfile.mtime && st.st_mtim.tv_nsec == g_cfile.mtime_ns) return;
    FILE *f = fopen(g_cfg_path, "re");
    if (!f) return;
    cfg_parse(f, &c);
    fclose(f);
    g_cfile.mtime = st.st_mtime;
    g_cfile.mtime_ns = st.st_mtim.tv_nsec;
    const int mode = conf_apply(&c);
    g_cfile.state = 1;
    static const char *const k_mode[] = {"off", "measure only", "on"};
    static const char *const k_eyes[] = {"", ", right eye only", ", left eye only"};   // by one_eye
    const char *filter = !c.run.eu.on ? "off" : mode == 2 ? "on" : "off (needs geo 2)";   // tier_publish filters our records only
    fprintf(stderr, "frame-eyecal shim: config loaded (id '%s'): tracker %s, filter %s%s\n", c.id, k_mode[mode], filter,
            k_eyes[c.run.one_eye]);
}

// rescan 0: first search (every 256th unlock of a thread, at most every 0.5 s); 1: check for a remap after a long
// time without a new record (at most every RESCAN_S). One thread at a time; others return at once.
#define RESCAN_S 10.0
static int g_base_lost; // g_scan_busy holder: a rescan found no eye-server.mmap (status says so)
static void find_base(int rescan) {
    if (__atomic_load_n(&g_scan_busy, __ATOMIC_RELAXED) || __atomic_test_and_set(&g_scan_busy, __ATOMIC_ACQUIRE)) return;
    const double now = mono_now();
    if (now - g_scan_check < (rescan ? RESCAN_S : 0.5)) goto out;
    g_scan_check = now;
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f) goto out;
    char line[512];
    uint8_t *const old = __atomic_load_n(&g_base, __ATOMIC_ACQUIRE);
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long a, b;
        if (!strstr(line, "/dev/shm/eye-server.mmap") || sscanf(line, "%lx-%lx", &a, &b) != 2) continue;
        found = 1;
        if (b - a >= OFF_REC + REC_SIZE && *(uint32_t *)a == MMAP_VERSION) {
            if ((uint8_t *)a == old && !g_base_lost) break;
            __atomic_store_n(&g_base, (uint8_t *)a, __ATOMIC_RELEASE);
            g_base_lost = 0;
            st_set(SHIM_ACTIVE, "");
            fprintf(stderr, "frame-eyecal shim: eye-server.mmap at %p%s, active\n", (void *)a, old ? " (remapped)" : "");
        } else {
            st_set(SHIM_PASSIVE, "unexpected eye-server.mmap");
            fprintf(stderr, "frame-eyecal shim: unexpected eye-server.mmap (size %lu, version %u), passive\n", b - a,
                    *(uint32_t *)a);
            __atomic_store_n(&g_ok, 0, __ATOMIC_RELEASE);
        }
        break;
    }
    fclose(f);
    if (rescan && !found && !g_base_lost) {
        g_base_lost = 1;
        st_set(SHIM_PASSIVE, "eye-server.mmap no longer mapped");
        fprintf(stderr, "frame-eyecal shim: eye-server.mmap no longer mapped, Valve's output until it is back\n");
    }
out:
    __atomic_clear(&g_scan_busy, __ATOMIC_RELEASE);
}

static void init(void) {
    const int ok = g_build_match; // final: shim_ctor ran
    g_cfg_path = getenv("FRAME_EYECAL_CONF");
    fprintf(stderr, "frame-eyecal shim: %s\n", ok ? "eyetracking build verified" : "unknown build, passive");
    if (ok) {
        load_cfg();
        geo_start(); // start even without calibration for capture
    }
    __atomic_store_n(&g_ok, ok, __ATOMIC_RELEASE); // after the first conf: the publish path needs it
}

static int (*unlock_fn(void))(pthread_mutex_t *) {
    int (*f)(pthread_mutex_t *) = __atomic_load_n(&real_unlock, __ATOMIC_ACQUIRE);
    if (!f) {
        f = (int (*)(pthread_mutex_t *))dlsym(RTLD_NEXT, "pthread_mutex_unlock");
        __atomic_store_n(&real_unlock, f, __ATOMIC_RELEASE);
    }
    return f;
}

// Slow work an unlock found due, done after the unlock so threads waiting on the mutex don't stall (one at most)
enum { AFTER_NONE, AFTER_INIT, AFTER_SCAN, AFTER_CFG, AFTER_RESCAN };
// The S2C mutex is being unlocked (still held): if Valve copied a new record, publish ours over it
static int on_s2c_unlock(uint8_t *base) {
    uint32_t count;
    memcpy(&count, base + OFF_S2C_COUNT, 4);
    if (count == g_last_count) return AFTER_NONE;
    g_last_count = count;
    const double now = mono_now();
    __atomic_store(&g_last_pub, &now, __ATOMIC_RELAXED);
    const ShimCfg *cf = conf_read(&g_conf_pub);
    if (cf->geo_mode == 2) tier_publish(base + OFF_REC, now, cf);
    if (now - g_cfg_check < 1.0) return AFTER_NONE;
    g_cfg_check = now;
    return AFTER_CFG;
}
// Unlocks of this thread: until the mmap is found, every 256th looks for it; then every 4096th that is not the S2C
// mutex checks for a remap
static __thread unsigned t_unmatched __attribute__((tls_model("initial-exec")));
int pthread_mutex_unlock(pthread_mutex_t *m) {
    int (*const ru)(pthread_mutex_t *) = unlock_fn();
    const int ok = __atomic_load_n(&g_ok, __ATOMIC_ACQUIRE);
    if (ok == 0) return ru(m);
    int after = AFTER_NONE;
    if (ok < 0) {
        if (__atomic_load_n(&g_ctor_done, __ATOMIC_ACQUIRE) && !__atomic_load_n(&g_init_claim, __ATOMIC_RELAXED) &&
            !__atomic_exchange_n(&g_init_claim, 1, __ATOMIC_ACQ_REL))
            after = AFTER_INIT;
    } else {
        uint8_t *const base = __atomic_load_n(&g_base, __ATOMIC_ACQUIRE);
        if (!base) { if (t_unmatched++ % 256 == 0) after = AFTER_SCAN; }
        else if ((uint8_t *)m == base + OFF_S2C_MUTEX) after = on_s2c_unlock(base);
        else if (++t_unmatched >= 4096) { // rarely: has the file been remapped? (no new record for RESCAN_S)
            t_unmatched = 0;
            double last;
            __atomic_load(&g_last_pub, &last, __ATOMIC_RELAXED);
            if (mono_now() - last > RESCAN_S) after = AFTER_RESCAN;
        }
    }
    const int ret = ru(m);
    if (after != AFTER_NONE) {
        const int err = errno;
        switch (after) {
        case AFTER_INIT: init(); break;
        case AFTER_SCAN: find_base(0); break;
        case AFTER_CFG: load_cfg(); break;
        default: find_base(1); break;
        }
        errno = err;
    }
    return ret;
}
