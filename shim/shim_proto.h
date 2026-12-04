// Shared /dev/shm IPC layouts between shim, app, and re-centre overlay. All timestamps: CLOCK_MONOTONIC (s).
#ifndef FRAME_EYECAL_SHIM_PROTO_H
#define FRAME_EYECAL_SHIM_PROTO_H
// Shared C/C++ header.
// NOLINTBEGIN(cppcoreguidelines-macro-usage,modernize-deprecated-headers,cppcoreguidelines-use-enum-class,modernize-use-using,performance-enum-size,cppcoreguidelines-macro-to-enum,modernize-macro-to-enum)

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SHIM_STATUS_PATH "/dev/shm/frame-eyecal-shim"
#define SHIM_CAL_REQ_PATH "/dev/shm/frame-eyecal-cal.req" /* holds a decimal token; a new one restarts capture */
#define SHIM_CAL_PATH "/dev/shm/frame-eyecal-cal.bin"
#define SHIM_RC_PATH "/dev/shm/frame-eyecal-recentre"
#define SHIM_STATUS_MAGIC 0x31534546u /* "FES1" */
#define SHIM_CAL_MAGIC 0x34434546u /* "FEC4" */
#define SHIM_RC_MAGIC 0x31435245u /* "ERC1" */
#define SHIM_PROTO_VERSION 4u
#define SHIM_CAL_MAX_S 300.0
#define SHIM_CAL_HZ 14.4f
#define SHIM_CAL_N 8192u /* > SHIM_CAL_MAX_S * SHIM_CAL_HZ */
#define SHIM_LOSS_MIN_S 0.4 /* matches Valve "Large dt" loss threshold */
#define SHIM_RC_CAP_MAX_S 30 /* overlay backstop is +2 s */
#ifdef __cplusplus
#define SHIM_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define SHIM_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* Single-writer seqlock on a uint32_t count (odd while writing; 0: never written), for the shared layouts below and
   the shim's own slots. GCC/Clang __atomic builtins, C and C++. */
// NOLINTBEGIN(misc-const-correctness,readability-non-const-parameter): clang-tidy misses the __atomic writes
static inline void shim_seq_begin(uint32_t *seq) {
    __atomic_add_fetch(seq, 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
}
static inline void shim_seq_end(uint32_t *seq) { __atomic_add_fetch(seq, 1, __ATOMIC_RELEASE); }
/* A writer that died mid-write left the count odd: even it out before writing */
static inline void shim_seq_recover(uint32_t *seq) {
    if (__atomic_load_n(seq, __ATOMIC_RELAXED) & 1) __atomic_add_fetch(seq, 1, __ATOMIC_RELAXED);
}
// NOLINTEND(misc-const-correctness,readability-non-const-parameter)
/* Copies n bytes of src into dst unless a write was in progress or happened meanwhile, in up to tries attempts.
   Returns the count the copy belongs to; 0 if none succeeded (or the slot was never written). */
static inline uint32_t shim_seq_read(const uint32_t *seq, void *dst, const void *src, size_t n, int tries) {
    for (int k = 0; k < tries; k++) {
        const uint32_t a = __atomic_load_n(seq, __ATOMIC_ACQUIRE);
        if (a & 1) continue;
        memcpy(dst, src, n);
        __atomic_thread_fence(__ATOMIC_ACQUIRE); /* the copy completes before the count is read again */
        if (__atomic_load_n(seq, __ATOMIC_RELAXED) == a) return a;
    }
    return 0;
}

enum { SHIM_PASSIVE = 0, SHIM_ACTIVE = 1 }; /* passive: unknown build/layout */

enum { SHIM_TIER_FRESH, /* new gaze stamped */
       SHIM_TIER_HELD, /* held gaze stamped (blink, closure) */
       SHIM_TIER_DEAD, /* hold not re-armed: a frame without gaze or hold came after the last fresh gaze */
       SHIM_TIER_CAP, /* hold past TIER_CLOSED_MAX_S after the last fresh gaze */
       SHIM_TIER_NONE, /* no gaze (or beyond TIER_GAZE_MAX_DEG after the re-centre offsets) and no hold */
       SHIM_TIER_OFF, /* geo mode not 2, or no gaze yet since the tracker started or a reset (camera gap > 2 s) */
       SHIM_TIER_N };
enum { SHIM_EYE_USED, /* solved within TIER_GAZE_MAX_DEG */
       SHIM_EYE_EXCL, /* excluded with a pupil: openness below open_min, closed-lid hysteresis or reopen settle */
       SHIM_EYE_NOPUPIL, /* network pupil not finite */
       SHIM_EYE_NOSNAP, /* no slow-tier eye position for this eye */
       SHIM_EYE_SOLVE, /* solve rejected (misfit) */
       SHIM_EYE_LIMIT, /* solved beyond TIER_GAZE_MAX_DEG */
       SHIM_EYE_N };
enum { SHIM_PUB_OURS, SHIM_PUB_OLD /* nothing stamped in the last 0.25 s */, SHIM_PUB_LIMIT, SHIM_PUB_DIST, SHIM_PUB_N };

typedef struct {
    uint32_t magic, proto;
    uint32_t seq; /* seqlock: odd while writing */
    int32_t pid;
    int32_t state;
    int32_t cal_on;
    int32_t capturing;
    int32_t pad0;
    double last_frame; /* CLOCK_MONOTONIC s, 0 = none */
    char conf_id[48];
    char why[64];
    uint32_t loss_n[2]; /* [0] left, [1] right */
    uint32_t rc_req; /* put-on counter matched by ShimRcDot.req */
    int32_t rc_state;
    float rc_dE; /* max |E - Ecal| (mm), -1 = untested */
    float rc_off[2][2]; /* deg, [0] left, [1] right; {h, v} */
    float pad1;
    double rc_t;
    /* Appended after proto 4's layout (readers mapping the shorter one are unaffected). Cumulative since the
       tracker started, copied about every 0.25 s while camera frames arrive. */
    uint64_t tier_n[SHIM_TIER_N]; /* fast-tier frames, SHIM_TIER_* */
    uint64_t eye_n[2][SHIM_EYE_N]; /* [0] left, [1] right; per frame, SHIM_EYE_* */
    uint64_t pub_n[SHIM_PUB_N]; /* records published, SHIM_PUB_* */
} ShimStatus;
SHIM_STATIC_ASSERT(offsetof(ShimStatus, tier_n) == 200 && sizeof(ShimStatus) <= 4096, "ShimStatus: counters appended after proto 4");
enum { SHIM_RC_OFF = 0,
       SHIM_RC_WAIT = 1, /* settling E */
       SHIM_RC_WANT = 2, /* requesting dot */
       SHIM_RC_DOT = 3, /* collecting on dot */
       SHIM_RC_APPLIED = 4,
       SHIM_RC_NOTNEEDED = 5,
       SHIM_RC_FAILED = 6,
       SHIM_RC_REUSED = 7 }; /* saved fit applied without dot */

/* [0] right, [1] left (model order) */
typedef struct {
    double t[2]; /* CLOCK_MONOTONIC s */
    int32_t ok[2], glints[2];
    double f[2][9]; /* px py diam gux guy glx gly spacing vx (upright px; NaN = missing) */
    float open[2]; /* network eye openness meas[10] (NaN = unavailable) */
} ShimCalFrame;

typedef struct {
    uint32_t magic, frame_size, cap, pad;
    uint64_t count; /* monotonic pair count; newest at (count - 1) % cap */
    double started;
    uint64_t token; /* the request file's number: which request this capture answers */
    uint8_t reserved[24];
} ShimCalHeader; /* followed by cap * ShimCalFrame */

typedef struct {
    uint32_t seq; /* seqlock: odd while writing (must be first field for seq_read) */
    uint32_t magic;
    uint32_t req; /* matches ShimStatus.rc_req */
    int32_t shown;
    double t_on;
} ShimRcDot;

SHIM_STATIC_ASSERT(sizeof(ShimCalFrame) == 184, "ShimCalFrame layout");
SHIM_STATIC_ASSERT(sizeof(ShimCalHeader) == 64, "ShimCalHeader layout");
SHIM_STATIC_ASSERT(sizeof(ShimRcDot) == 24 && sizeof(ShimStatus) <= 4096, "re-centre layouts");

// NOLINTEND(cppcoreguidelines-macro-usage,modernize-deprecated-headers,cppcoreguidelines-use-enum-class,modernize-use-using,performance-enum-size,cppcoreguidelines-macro-to-enum,modernize-macro-to-enum)
#endif
