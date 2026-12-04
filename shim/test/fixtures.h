// Fixtures shared by unit_test, rc_test and v3_test (include after the shim).
#ifndef SHIM_TEST_FIXTURES_H
#define SHIM_TEST_FIXTURES_H

// A valid right-eye 2-glint frame from model_sample.conf's geometry
static const GmFeat k_good_f = {1, 2, 235.6, 193.8, 42.0, 244.5, 189.2, 244.3, 201.1, 11.9, -20.0};

// Whole file into buf (NUL-terminated); 0 if unreadable
static int read_file(const char *path, char *buf, size_t n) {
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        return 0;
    }
    buf[fread(buf, 1, n - 1, f)] = 0;
    fclose(f);
    return 1;
}

// geo_load_model on a model conf file; NULL if refused
static GmConf *load_conf(const char *path) {
    GeoCfg c = {0};
    const char *why;
    geo_parse("geo 2\n", &c);
    snprintf(c.path, sizeof c.path, "%s", path);
    return geo_load_model(&c, &why);
}
// Model conf text with the lines starting `drop` removed and `add` appended, through geo_load_model; NULL if refused
static GmConf *conf_variant(const char *text, const char *drop, const char *add) {
    char tmp[] = "/tmp/shim_testXXXXXX";
    FILE *out = fdopen(mkstemp(tmp), "w");
    for (const char *p = text; *p;) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p + 1) : strlen(p);
        if (!drop || strncmp(p, drop, strlen(drop))) fwrite(p, 1, n, out);
        p += n;
    }
    if (add) fputs(add, out);
    fclose(out);
    GmConf *G = load_conf(tmp);
    unlink(tmp);
    return G;
}

// Shifts the eye positions of frames older than tl - 1.5 s by +3 mm in x (a headset slip)
static void inject_slip(GmState *st, double tl) {
    for (int j = 0; j < st->n; j++) {
        int i = (st->head - 1 - j + GM_RING) % GM_RING;
        if (st->t[i] < tl - 1.5) st->Ei[i][0] += 3;
    }
}

// Upright reader px -> network pupil xy[0], xy[1] (undistorted normalised camera coordinates)
_Static_assert(NET_PY == NET_PX + 1, "cam_xy writes x and y next to each other");
static void cam_xy(const GmEye *e, double px, double py, float xy[2]) {
    double v[3];
    gm_ray(e, px, py, v);
    xy[0] = (float)(v[0] / v[2]);
    xy[1] = (float)(v[1] / v[2]);
}
// One eye's network output with only the fields the shim reads
static void eo_set(float x[NET_N], float px, float py, float open) {
    memset(x, 0, sizeof(float) * NET_N);
    x[2] = -1;
    x[NET_PX] = px;
    x[NET_PY] = py;
    x[NET_OPEN] = open;
}
#endif
