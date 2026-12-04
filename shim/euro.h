// One-Euro filter (Casiez et al. 2012) on the record's direction fields and fixation point (REC_*, time REC_T), preserving length.
// Conf: `euro fmin beta [dcut]` (deg/s angular speed; resets on invalid field or dt <= 0 / > 0.25 s).
// The publish path (tier_publish) filters one direction per eye for both of its fields (filter slots EU_L, EU_R,
// EU_FIX); eu_field filters one record field on its own slot.
#ifndef FRAME_EYECAL_EURO_H
#define FRAME_EYECAL_EURO_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "geo_model.h"

enum { EU_L, EU_R, EU_L2, EU_R2, EU_FIX, EU_NF };   // filter slots
static const int k_eu_off[EU_NF] = {REC_L, REC_R, REC_L2, REC_R2, REC_FIX};

typedef struct { float fmin, beta, dcut; int on; } EuroCfg;
typedef struct { double y[2], dx[2], t; int have; } EuroField;

static EuroField g_eu_st[EU_NF];   // publish thread
static EuroCfg g_eu_cur;            // publish thread: the conf the filter state belongs to

// Returns 1 stored, -1 refused (count or range), 0 not a euro line
static int eu_parse(const char *line, EuroCfg *c) {
    if (strncmp(line, "euro ", 5)) return 0;
    float fmin = 0, beta = 0, dcut = 1.0f, x = 0;
    int n = sscanf(line, "euro %f %f %f %f", &fmin, &beta, &dcut, &x);
    if (n < 2 || n > 3 || !(fmin >= 0.1f && fmin <= 30 && beta >= 0 && beta <= 10 && dcut >= 0.1f && dcut <= 30)) return -1;
    c->fmin = fmin; c->beta = beta; c->dcut = dcut; c->on = 1;
    return 1;
}

static double eu_alpha(double dt, double fc) { return 1.0 / (1.0 + 1.0 / (2.0 * M_PI * fc * dt)); }

// x: {yaw, pitch} in deg
static void eu_step(EuroField *s, const EuroCfg *c, double t, double x[2]) {
    double dt = t - s->t;
    if (!s->have || !(dt > 0) || dt > 0.25) {
        s->y[0] = x[0]; s->y[1] = x[1]; s->dx[0] = s->dx[1] = 0; s->t = t; s->have = 1;
        return;
    }
    double ad = eu_alpha(dt, c->dcut);
    for (int i = 0; i < 2; i++) s->dx[i] += ad * ((x[i] - s->y[i]) / dt - s->dx[i]);
    double a = eu_alpha(dt, c->fmin + c->beta * hypot(s->dx[0], s->dx[1]));
    for (int i = 0; i < 2; i++) { s->y[i] += a * (x[i] - s->y[i]); x[i] = s->y[i]; }
    s->t = t;
}

static void eu_reset(void) { memset(g_eu_st, 0, sizeof g_eu_st); }
// Publish thread, before filtering a record; a changed conf (or the filter turned on) starts from fresh state.
// Returns the record's time.
static double eu_begin(const uint8_t *rec, const EuroCfg *c) {
    if (memcmp(c, &g_eu_cur, sizeof *c)) {
        eu_reset();
        g_eu_cur = *c;
    }
    double t;
    memcpy(&t, rec + REC_T, 8);
    return t;
}
// Filters direction v in place, keeping its length. An invalid time or a direction that is not forward resets the
// filter and leaves v as it is.
static void eu_dir(EuroField *s, const EuroCfg *c, double t, double v[3]) {
    const double len = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!isfinite(t) || !isfinite(len) || !(len > 1e-3) || !(v[2] < -0.3 * len)) { s->have = 0; return; }
    double x[2];
    gm_yawpitch(v, &x[0], &x[1]);
    eu_step(s, c, t, x);
    gm_dir(x[0], x[1], len, v);
}
static void eu_field(uint8_t *rec, int k, const EuroCfg *c, double t) {
    float g[3];
    memcpy(g, rec + k_eu_off[k], 12);
    double v[3] = {g[0], g[1], g[2]};
    eu_dir(&g_eu_st[k], c, t, v);
    g[0] = (float)v[0]; g[1] = (float)v[1]; g[2] = (float)v[2];
    memcpy(rec + k_eu_off[k], g, 12);
}
#endif
