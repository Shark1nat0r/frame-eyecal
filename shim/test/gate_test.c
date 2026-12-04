// Arm64 test for eye-gate trampoline (0xf0958 prologue), gate ring capture, and eye-loss counting.
#define FRAME_EYECAL_SHIM_TEST
#include "../frame_eyecal_shim.c"
#include "check.h"
float fake_kl(const float *m, const float *v, const float *rm, const float *rv);
float call_site(const float *m, const float *v, const float *rm, const float *rv);
extern char call_ret[];
// returns m[0] + v[0]*10 + rv[0]*100 (rv via copied ldr s12,[x3])
__asm__(".text\n.p2align 12\n.globl fake_kl\nfake_kl:\n"
        "stp x29, x30, [sp, #-112]!\nmov x29, sp\nstp d12, d13, [sp, #80]\nldr s12, [x3]\n"
        "ldr s0, [x0]\nldr s1, [x1]\nfmov s2, #10.0\nfmadd s0, s1, s2, s0\nmov w9, #100\nscvtf s2, w9\nfmadd s0, s12, s2, s0\n"
        "ldp d12, d13, [sp, #80]\nldp x29, x30, [sp], #112\nret\n"
        ".globl call_site\ncall_site:\nstp x29, x30, [sp, #-16]!\n"
        "bl fake_kl\n.globl call_ret\ncall_ret:\nldp x29, x30, [sp], #16\nret\n");
int main(void) {
    CHECK(!memcmp((void *)fake_kl, k_gate_orig, 16), "stand-in prologue matches the tracker's");
    float obj[25]; for (int i = 0; i < 25; i++) obj[i] = (float)i;     // R var at +0x44 = obj[17]
    float rm[3] = {0}, rv[3] = {2, 0, 0};
    float before = call_site(obj + 14, obj + 17, rm, rv);
    uintptr_t base = (uintptr_t)call_ret - 0x10f4e4;                    // fake R call site 0x10f4e4
    CHECK(gate_patch((uint32_t *)(void *)fake_kl, base), "gate hooked");
    CHECK(call_site(obj + 14, obj + 17, rm, rv) == before && before == 14 + 170 + 200, "hooked gate returns the original value");
    double ft = 1234.5;
    memcpy(obj, &ft, 8);
    g_conf.geo_mode = 1;
    uint32_t n0 = g_tier_net_n;
    call_site(obj + 14, obj + 17, rm, rv);
    TierNet nb;
    CHECK(g_tier_net_n == n0 + 1 && tier_net_at(1234.5 + TIER_NET_LAG, &nb) && nb.ft == 1234.5 && nb.px[0] == obj[14 + 6] && nb.px[1] == obj[3 + 6] &&
              nb.open[0] == obj[14 + 10],
          "geo on: frame time and network pupil / openness in the gate ring");
    g_conf.geo_mode = 0;
    g_rc.state = SHIM_RC_WANT; g_rc.have_wear = 1;
    g_rc.off[0][0] = 1;
    if (g_st) g_st->rc_state = SHIM_RC_WANT;
    call_site(obj + 14, obj + 17, rm, rv);
    CHECK(g_tier_net_n == n0 + 1 && g_st && g_st->last_frame > 0, "geo off: nothing in the ring, heartbeat set");
    CHECK(g_rc.state == SHIM_RC_OFF && !g_rc.have_wear && g_rc.off[0][0] == 0 && g_st && g_st->rc_state == SHIM_RC_OFF,
          "geo off with a dot wanted: re-centre off in the status file (the overlay stops asking)");
    __atomic_store_n(&g_cap_on, 1, __ATOMIC_RELEASE);
    call_site(obj + 14, obj + 17, rm, rv);
    __atomic_store_n(&g_cap_on, 0, __ATOMIC_RELEASE);
    CHECK(g_tier_net_n == n0 + 2 && tier_net_at(1234.5 + TIER_NET_LAG, &nb) && nb.open[0] == obj[14 + 10],
          "geo off during capture: network openness fed to ring");
    // Eye losses, as the gate hook counts and writes them in geo mode 2 (g_ts.used: model order, [0] R)
    double t0 = 1000;
    g_cnt_t = 1e9;   // counters not due: this part checks the losses only
#define LOSS_FRAME(t) do { loss_frame(t); gate_status(t, 2); } while (0)
    g_ts.used[0] = g_ts.used[1] = 1;
    LOSS_FRAME(t0);
    g_ts.used[0] = 0;
    LOSS_FRAME(t0 + 0.1);
    g_ts.used[0] = 1;
    LOSS_FRAME(t0 + 0.3);
    g_ts.used[0] = 0;
    LOSS_FRAME(t0 + 0.5);
    g_ts.used[0] = 1;
    LOSS_FRAME(t0 + 0.9);
    LOSS_FRAME(t0 + 4);
    CHECK(g_st && g_st->loss_n[0] == 0 && g_st->loss_n[1] == 1,
          "a right-eye loss of 0.6 s counted (status order [1] R), the blink and the gap without frames not");
    // Status lock held by another thread: the gate hook does not wait, keeps the count and writes it later
    __atomic_test_and_set(&g_st_lock, __ATOMIC_ACQUIRE);
    g_ts.used[0] = 1;
    LOSS_FRAME(t0 + 10);
    g_ts.used[0] = 0;
    LOSS_FRAME(t0 + 10.1);
    g_ts.used[0] = 1;
    loss_frame(t0 + 10.7);
    g_rc.dirty = 1;
    gate_status(t0 + 10.7, 2);
    const uint32_t held = g_st ? g_st->loss_n[1] : 99;
    const int rc_kept = g_rc.dirty == 1;
    __atomic_clear(&g_st_lock, __ATOMIC_RELEASE);
    LOSS_FRAME(t0 + 10.8);
    CHECK(held == 1 && rc_kept && g_st->loss_n[1] == 2 && g_rc.dirty == 0,
          "status lock busy: gate hook skips the write without waiting, writes the loss and re-centre state on a later frame");
#undef LOSS_FRAME
    g_cnt_t = 0;
    g_tier_n[SHIM_TIER_HELD] = 7; g_eye_n[0][SHIM_EYE_SOLVE] = 5; g_pub_n[SHIM_PUB_LIMIT] = 3;
    gate_status(t0 + 20, 1);
    const uint64_t first = g_st->tier_n[SHIM_TIER_HELD];
    g_tier_n[SHIM_TIER_HELD] = 8;
    gate_status(t0 + 20.1, 1);
    CHECK(first == 7 && g_st->tier_n[SHIM_TIER_HELD] == 7 && g_st->eye_n[1][SHIM_EYE_SOLVE] == 5 && g_st->eye_n[0][SHIM_EYE_SOLVE] == 0 &&
              g_st->pub_n[SHIM_PUB_LIMIT] == 3,
          "counters copied to the status file (eyes in status order [0] L), at most every 0.25 s");
    __atomic_test_and_set(&g_st_lock, __ATOMIC_ACQUIRE);
    gate_status(t0 + 20.4, 1);
    const uint64_t busy = g_st->tier_n[SHIM_TIER_HELD];
    __atomic_clear(&g_st_lock, __ATOMIC_RELEASE);
    gate_status(t0 + 20.41, 1);
    CHECK(busy == 7 && g_st->tier_n[SHIM_TIER_HELD] == 8, "status lock busy: counters not copied, copied on the next frame");
    g_cnt_t = 0;
    g_tier_n[SHIM_TIER_HELD] = 9;
    gate_status(t0 + 30, 0);
    CHECK(g_st->tier_n[SHIM_TIER_HELD] == 8 && g_st->last_frame == t0 + 30, "geo off: counters not copied, heartbeat set");
    unlink(SHIM_STATUS_PATH);
    return check_done("gate test");
}
