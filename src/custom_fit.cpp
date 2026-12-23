#include "custom_fit.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../shim/geo_model.h"
#include "cam_cal_json.h"
#include "common.h"
#include "json_util.h"

using Json = nlohmann::json;

namespace {
// Eye geometry (rc, kp, re, nc, kd), live window/misfit, two-eye shift detector, and post-shift rate burst.
constexpr char kConstants[] = "rc 7.8\nkp 4.2\nre 5.7\nnc 1.3375\nkd 1.2\nvs -100\nwin_s 10\nmax_misfit 0.05\n"
                              "sh_s 1.2\nsh_n 3\nsh_mm 0\nsh_kz 0.5\nsh_both 1\nburst_mm 1\nburst_s 2\nburst_hz 14.4\n";
// Right-eye glint LEDs in head frame (mm); left eye mirrored in x.
constexpr double kLed[2][3] = {{13.1, -8.1, -5.1}, {17.2, -18.4, -3.6}};
constexpr double kFitWinS = 30; // +-15 s centered window (live uses win_s)
constexpr size_t kMinDots = 14; // per eye (of 21)
constexpr size_t kMinGlintFrames = 50; // per eye and run
constexpr size_t kMinOpenFrames = 20; // per eye across dot windows to calibrate open_min
constexpr double kOpenMinScale = 0.6; // matches 0.45 default at ~0.75 normal openness
constexpr double kOpenMinLo = 0.20, kOpenMinHi = 0.55;
constexpr double kDebiasTrimSigma = 3.0 * 1.4826; // 3-sigma equivalent on MAD of |Ei - median|
constexpr double kDebiasTrimFloor = 2.5; // mm, protects legitimate edge-gaze curvature
constexpr size_t kNb = GM_NFO, kNm = GM_NMAP; // debias and map design columns (geo_model.h, as the shim reads them)

using Vec3 = std::array<double, 3>;
using Mat3 = std::array<double, 9>; // row-major

Vec3 median3(const std::vector<Vec3> &v) {
    Vec3 m{};
    for (size_t k = 0; k < 3; k++) {
        std::vector<double> c;
        c.reserve(v.size());
        for (const auto &x : v) c.push_back(x[k]);
        m[k] = median(c);
    }
    return m;
}
Vec3 mul(const double *m, const double *v) {
    Vec3 h{};
    gm_rot(m, v, h.data());
    return h;
}
Vec3 to_head(const double *rm, const double *pos, const double *v) {
    Vec3 h{};
    gm_to_head(rm, pos, v, h.data());
    return h;
}
Mat3 cam_rot(const CamModel &c) { // head = Rm*cam + pos; columns are camera axes (plus_y = z x x)
    const double *x = c.plus_x, *z = c.plus_z;
    double y[3];
    gm_cross(z, x, y);
    return {x[0], y[0], z[0], x[1], y[1], z[1], x[2], y[2], z[2]};
}
// %.17g round-trips IEEE-754 double exactly.
std::string line(char eye, const char *key, const double *v, size_t n) {
    std::string s = std::string(1, eye) + "_" + key;
    for (size_t i = 0; i < n; i++) s += fmt(" %.17g", v[i]);
    return s + "\n";
}

bool solve(std::vector<double> M, std::vector<double> r, size_t k, double *x) {
    auto at = [&](size_t i, size_t j) -> double & { return M[i * k + j]; };
    for (size_t c = 0; c < k; c++) {
        size_t p = c;
        for (size_t i = c + 1; i < k; i++)
            if (std::fabs(at(i, c)) > std::fabs(at(p, c))) p = i;
        if (!(std::fabs(at(p, c)) > 0)) return false; // also catches a NaN pivot
        for (size_t j = 0; j < k; j++) std::swap(at(c, j), at(p, j));
        std::swap(r[c], r[p]);
        for (size_t i = c + 1; i < k; i++) {
            const double f = at(i, c) / at(c, c);
            for (size_t j = c; j < k; j++) at(i, j) -= f * at(c, j);
            r[i] -= f * r[c];
        }
    }
    for (size_t i = k; i-- > 0;) {
        double s = r[i];
        for (size_t j = i + 1; j < k; j++) s -= at(i, j) * x[j];
        x[i] = s / at(i, i);
    }
    return true;
}
// Normal-equation least squares over X (n x k) for each Y[c]; ridge applied to columns 1..k-1.
bool least_squares(const std::vector<double> &X, const std::vector<std::vector<double>> &Y, size_t k, double ridge,
                   std::vector<std::vector<double>> &out) {
    const size_t n = X.size() / k;
    std::vector<double> M(k * k, 0.0);
    for (size_t r = 0; r < n; r++)
        for (size_t i = 0; i < k; i++)
            for (size_t j = 0; j < k; j++) M[i * k + j] += X[r * k + i] * X[r * k + j];
    for (size_t i = 1; i < k; i++) M[i * k + i] += ridge;
    out.assign(Y.size(), std::vector<double>(k));
    for (size_t c = 0; c < Y.size(); c++) {
        std::vector<double> rhs(k, 0.0);
        for (size_t r = 0; r < n; r++)
            for (size_t i = 0; i < k; i++) rhs[i] += X[r * k + i] * Y[c][r];
        if (!solve(M, rhs, k, out[c].data())) return false;
    }
    return true;
}

std::array<double, kNb> fo(const Vec3 &o) {
    std::array<double, kNb> f{};
    gm_fo(o.data(), f.data());
    return f;
}
std::array<double, kNm> map_row(double yaw, double pitch, double diam) {
    std::array<double, kNm> d{};
    gm_map_row(yaw, pitch, diam, d.data());
    return d;
}
// Target direction (yaw, pitch deg) from cornea centre ch (head frame, mm).
std::pair<double, double> target_from(const CalDot &d, const Vec3 &ch) {
    double P[3];
    gm_dir(d.yaw, d.pitch, 1000 * d.dist, P);
    for (size_t k = 0; k < 3; k++) P[k] -= ch[k];
    std::pair<double, double> yp;
    gm_yawpitch(P, &yp.first, &yp.second);
    return yp;
}
bool finite_n(const double *v, size_t n) {
    return std::all_of(v, v + n, [](double x) { return std::isfinite(x); });
}
// EyeFeat stays the app's type (default-initialised, no geo_model.h in the header); the fields are GmFeat's.
GmFeat gm_feat(const EyeFeat &x) {
    return {x.ok, x.glints, x.px, x.py, x.diam, x.gux, x.guy, x.glx, x.gly, x.spacing, x.vx};
}
bool in_dot(double t, const std::vector<CalDot> &dots) {
    return std::any_of(dots.begin(), dots.end(), [&](const CalDot &d) { return t >= d.t0 && t <= d.t1; });
}

struct EyeRun {
    std::vector<double> t;
    std::vector<Vec3> pr;
    std::vector<double> dm;
    std::vector<double> tg;
    std::vector<Vec3> ei, o; // camera frame
};
EyeRun eye_run(const GmConf &G, int e, const std::vector<CalFrame> &frames) {
    const GmEye &ce = G.e[e];
    EyeRun r;
    for (const auto &fr : frames) {
        const EyeFeat &f = fr.f;
        if (fr.eye != e || !f.ok || !std::isfinite(f.px) || !std::isfinite(f.py) || !std::isfinite(f.diam)) continue;
        Vec3 p{};
        gm_ray(&ce, f.px, f.py, p.data());
        r.t.push_back(fr.t);
        r.pr.push_back(p);
        r.dm.push_back(f.diam);
        const GmFeat g = gm_feat(f);
        double c[3];
        Vec3 o{};
        if (!gm_glint_axis(&G, &ce, &g, p.data(), c, o.data())) continue; // vx gate disabled by vs=-100
        const Vec3 ei = {c[0] - (G.re * o[0]), c[1] - (G.re * o[1]), c[2] - (G.re * o[2])};
        if (!finite_n(ei.data(), 3) || gm_dot(ei.data(), ei.data()) > GM_MAX_EI_DIST * GM_MAX_EI_DIST) continue;
        r.tg.push_back(fr.t);
        r.o.push_back(o);
        r.ei.push_back(ei);
    }
    return r;
}

struct Debias { // Ei -= (f(o) - mu) . B
    std::array<double, kNb * 3> B{};
    std::array<double, kNb> mu{};
};
bool fit_debias(const std::vector<EyeRun> &er, Debias &d) {
    std::vector<double> X;
    std::vector<std::vector<double>> Y(3);
    for (const EyeRun &r : er) {
        if (r.ei.empty()) continue;
        const Vec3 m0 = median3(r.ei);
        std::vector<double> dist(r.ei.size());
        for (size_t i = 0; i < r.ei.size(); i++) {
            const double dx = r.ei[i][0] - m0[0], dy = r.ei[i][1] - m0[1], dz = r.ei[i][2] - m0[2];
            dist[i] = std::sqrt((dx * dx) + (dy * dy) + (dz * dz));
        }
        const double thr = std::max(kDebiasTrimSigma * median(dist), kDebiasTrimFloor);
        std::vector<Vec3> kept_ei, kept_o;
        kept_ei.reserve(r.ei.size());
        kept_o.reserve(r.ei.size());
        for (size_t i = 0; i < r.ei.size(); i++) {
            if (!(dist[i] <= thr)) continue;
            kept_ei.push_back(r.ei[i]);
            kept_o.push_back(r.o[i]);
        }
        if (kept_ei.empty()) continue;
        const Vec3 m = median3(kept_ei);
        for (size_t i = 0; i < kept_ei.size(); i++) {
            const auto f = fo(kept_o[i]);
            X.insert(X.end(), f.begin(), f.end());
            for (size_t k = 0; k < 3; k++) Y[k].push_back(kept_ei[i][k] - m[k]);
        }
    }
    const size_t n = X.size() / kNb;
    if (n < kNb) return false;
    for (size_t j = 0; j < kNb; j++) {
        double s = 0;
        for (size_t i = 0; i < n; i++) s += X[i * kNb + j];
        d.mu[j] = s / static_cast<double>(n);
    }
    std::vector<std::vector<double>> c;
    if (!least_squares(X, Y, kNb, 0, c)) return false;
    for (size_t k = 0; k < 3; k++)
        for (size_t j = 0; j < kNb; j++) d.B[j * 3 + k] = c[k][j];
    return true;
}
std::vector<Vec3> debiased(const EyeRun &r, const Debias &d) {
    std::vector<Vec3> ei = r.ei;
    for (size_t i = 0; i < ei.size(); i++) {
        const auto f = fo(r.o[i]);
        for (size_t k = 0; k < 3; k++)
            for (size_t j = 0; j < kNb; j++) ei[i][k] -= (f[j] - d.mu[j]) * d.B[j * 3 + k];
    }
    return ei;
}

struct Cell {
    double yaw, pitch, diam, ty, tp;
};
struct DotFrame { // yaw/pitch deg (head), ch mm (head)
    double t, yaw, pitch, dm, misfit;
    Vec3 ch;
};
std::vector<DotFrame> dot_frames(const GmConf &G, const EyeRun &r, const std::vector<Vec3> &ei,
                                 const std::vector<CalDot> &dots, const GmEye &ce) {
    Vec3 o0 = median3(r.o);
    gm_norm(o0.data());
    const Vec3 e_run = median3(ei);
    std::vector<DotFrame> out;
    for (size_t i = 0; i < r.t.size(); i++) {
        const double t = r.t[i];
        if (!in_dot(t, dots)) continue;
        std::vector<Vec3> w;
        for (size_t j = 0; j < r.tg.size(); j++)
            if (std::fabs(r.tg[j] - t) <= kFitWinS / 2) w.push_back(ei[j]);
        const Vec3 E = w.size() >= 5 ? median3(w) : e_run;
        double o[3], c[3];
        const double mis = gm_solve_o(&G, E.data(), r.pr[i].data(), o0.data(), o, c);
        const Vec3 oh = mul(ce.Rm, o);
        double ay = 0, ap = 0;
        gm_yawpitch(oh.data(), &ay, &ap);
        out.push_back({t, ay, ap, r.dm[i], mis, to_head(ce.Rm, ce.pos, c)});
    }
    return out;
}
void cells(const GmConf &G, int e, const EyeRun &r, const std::vector<CalDot> &dots, const Debias &d,
           std::vector<Cell> &out) {
    if (r.ei.empty()) return;
    const std::vector<DotFrame> fr = dot_frames(G, r, debiased(r, d), dots, G.e[e]);
    for (const auto &dot : dots) {
        std::vector<double> y, p, dm;
        std::vector<Vec3> ch;
        for (const auto &f : fr) {
            if (f.t < dot.t0 || f.t > dot.t1 || !(f.misfit < G.max_misfit)) continue;
            y.push_back(f.yaw);
            p.push_back(f.pitch);
            dm.push_back(f.dm);
            ch.push_back(f.ch);
        }
        if (y.size() < 3) continue;
        const auto tg = target_from(dot, median3(ch));
        out.push_back({median(y), median(p), median(dm), tg.first, tg.second});
    }
}

// Ridge 1e-3*n on non-intercept columns; C is 7x2 row-major.
bool fit_map(const std::vector<Cell> &cl, double *C) {
    std::vector<double> X;
    std::vector<std::vector<double>> Y(2);
    for (const auto &c : cl) {
        const auto a = map_row(c.yaw, c.pitch, c.diam);
        X.insert(X.end(), a.begin(), a.end());
        Y[0].push_back(c.ty);
        Y[1].push_back(c.tp);
    }
    std::vector<std::vector<double>> x;
    if (!least_squares(X, Y, kNm, 1e-3 * static_cast<double>(cl.size()), x)) return false;
    for (size_t i = 0; i < kNm; i++) {
        C[2 * i] = x[0][i];
        C[(2 * i) + 1] = x[1][i];
    }
    return true;
}
double map_loo(const std::vector<Cell> &cl) { // leave-one-out RMS angular error (deg)
    double s = 0;
    int n = 0;
    for (size_t i = 0; i < cl.size(); i++) {
        std::vector<Cell> rest = cl;
        rest.erase(rest.begin() + static_cast<ptrdiff_t>(i));
        double C[2 * kNm];
        if (!fit_map(rest, C)) continue;
        const auto a = map_row(cl[i].yaw, cl[i].pitch, cl[i].diam);
        double y = 0, p = 0;
        for (size_t j = 0; j < kNm; j++) {
            y += a[j] * C[2 * j];
            p += a[j] * C[(2 * j) + 1];
        }
        s += ((y - cl[i].ty) * (y - cl[i].ty)) + ((p - cl[i].tp) * (p - cl[i].tp));
        n++;
    }
    return n ? std::sqrt(s / n) : NAN;
}

bool get_nums(const Json &o, const char *k, double *dst, size_t n) {
    if (n == 1) return json_util::get(o, k, *dst);
    const Json *v = json_util::member(o, k);
    if (!v || !v->is_array() || v->size() != n) return false;
    for (size_t i = 0; i < n; i++) {
        const Json &x = (*v)[i];
        if (!x.is_number() || !std::isfinite(x.get<double>())) return false;
        dst[i] = x.get<double>();
    }
    return true;
}
bool parse_cam(const Json *x, CamModel &m) {
    const Json *hp = x ? json_util::member(*x, "headFromCamera") : nullptr;
    if (!hp) return false;
    const Json &h = *hp;
    return get_nums(*x, "fx", &m.fx, 1) && get_nums(*x, "fy", &m.fy, 1) && get_nums(*x, "cx", &m.cx, 1) &&
           get_nums(*x, "cy", &m.cy, 1) && get_nums(*x, "dist", m.dist, 5) && get_nums(h, "plus_x", m.plus_x, 3) &&
           get_nums(h, "plus_z", m.plus_z, 3) && get_nums(h, "position", m.pos, 3) && m.fx > 0 && m.fy > 0;
}
// Whether the fit covers eye e: eye is one of them or kBothEyes.
bool fits(int eye, int e) { return eye == e || eye == kBothEyes; }
// Median live-model eye position (head frame, mm, [0]=right) over runs, of the eyes fitted.
bool fit_ecal(const std::string &conf, const std::vector<CalRun> &runs, int eye, double out[2][3]) {
    GmConf G{};
    if (gm_parse(&G, conf.c_str()) < 0) return false;
    std::vector<Vec3> eh[2];
    for (const auto &run : runs) { // fresh state per run, matching tracker startup
        GmState S[2];
        std::memset(S, 0, sizeof S);
        gm_pair(S);
        std::vector<const CalFrame *> fr;
        fr.reserve(run.frames.size());
        for (const auto &f : run.frames)
            if ((f.eye == 0 || f.eye == 1) && fits(eye, f.eye)) fr.push_back(&f); // indexes S[]
        std::stable_sort(fr.begin(), fr.end(), [](const CalFrame *a, const CalFrame *b) { return a->t < b->t; });
        for (const CalFrame *f : fr) {
            const GmFeat g = gm_feat(f->f);
            GmOut o;
            if (!gm_frame(&G, f->eye, &S[f->eye], &g, f->t, &o)) continue;
            const GmEye &ce = G.e[f->eye];
            eh[f->eye].push_back(to_head(ce.Rm, ce.pos, o.E));
        }
    }
    for (int e = 0; e < 2; e++) {
        if (!fits(eye, e)) continue;
        if (eh[e].empty()) return false;
        const Vec3 m = median3(eh[e]);
        std::copy(m.begin(), m.end(), out[e]);
    }
    return true;
}
void fit_open_min(const std::vector<CalRun> &runs, double out[2]) {
    std::vector<double> op[2];
    for (const auto &run : runs)
        for (const auto &f : run.frames)
            if ((f.eye == 0 || f.eye == 1) && f.f.ok && std::isfinite(f.open) && f.open > 0.1 && f.open < 1.5 &&
                in_dot(f.t, run.dots))
                op[f.eye].push_back(f.open);
    for (int e = 0; e < 2; e++)
        out[e] = op[e].size() >= kMinOpenFrames ? std::clamp(kOpenMinScale * median(op[e]), kOpenMinLo, kOpenMinHi) : 0;
}
} // namespace

bool parse_cam_cal(const std::string &json_text, CamCal &out, std::string &why) {
    return parse_cam_cal(Json::parse(json_text, nullptr, /*allow_exceptions=*/false), out, why);
}

bool parse_cam_cal(const Json &j, CamCal &out, std::string &why) {
    why = "The eye cameras' factory calibration (" + std::string(kCamCalPath) + ") could not be read.";
    const Json *c = json_util::member(j, "etCamCalib");
    if (!c) return false;
    for (int e = 0; e < 2; e++)
        if (!parse_cam(json_util::member(*c, eye_name(e)), out.cam[e])) return false;
    why.clear();
    return true;
}

std::string base_conf(const CamCal &cal) {
    std::string s = kConstants;
    for (int e = 0; e < 2; e++) {
        const CamModel &c = cal.cam[e];
        const char p = eye_key(e);
        const Mat3 rm = cam_rot(c);
        double led[2][3];
        for (size_t l = 0; l < 2; l++) {
            const double h[3] = {((e == 0 ? 1 : -1) * kLed[l][0]) - c.pos[0], kLed[l][1] - c.pos[1],
                                 kLed[l][2] - c.pos[2]};
            for (size_t j = 0; j < 3; j++)
                led[l][j] = (rm[j] * h[0]) + (rm[3 + j] * h[1]) + (rm[6 + j] * h[2]); // Rm^T h
        }
        s += line(p, "fx", &c.fx, 1) + line(p, "fy", &c.fy, 1) + line(p, "cx", &c.cx, 1) + line(p, "cy", &c.cy, 1);
        s += line(p, "D", c.dist, 5) + line(p, "Rm", rm.data(), 9) + line(p, "pos", c.pos, 3);
        s += line(p, "Lu", led[0], 3) + line(p, "Ll", led[1], 3) + fmt("%c_flip %d\n", p, e);
    }
    return s;
}

CustomFit fit_custom(const CamCal &cal, const std::vector<CalRun> &runs, int eye) {
    CustomFit F;
    std::string conf = base_conf(cal);
    GmConf G{};
    if (gm_parse(&G, conf.c_str()) < 0) { // debias/map are zero here (unused during initial parsing)
        F.why = "Internal error: could not build the eye model.";
        return F;
    }
    for (int e = 0; e < 2; e++) {
        if (!fits(eye, e)) { // the shim wants every key, but never reads this eye
            const double zero[kNb * 3] = {};
            conf += line(eye_key(e), "B", zero, kNb * 3) + line(eye_key(e), "mu", zero, kNb);
            conf += line(eye_key(e), "C", zero, 2 * kNm);
            continue;
        }
        std::vector<EyeRun> er;
        er.reserve(runs.size());
        for (const auto &run : runs) er.push_back(eye_run(G, e, run.frames));
        if (std::any_of(er.begin(), er.end(), [](const EyeRun &r) { return r.ei.size() < kMinGlintFrames; })) {
            F.why = fmt("Could not see enough eye reflections for the %s eye. Adjust the headset fit and try again.",
                        eye_name(e));
            return F;
        }
        Debias d;
        if (!fit_debias(er, d)) {
            F.why = "Eyes didn't move enough across the dots. Follow each dot and try again.";
            return F;
        }
        std::vector<Cell> cl;
        for (size_t r = 0; r < runs.size(); r++) cells(G, e, er[r], runs[r].dots, d, cl);
        F.dots[e] = static_cast<int>(cl.size());
        double C[2 * kNm];
        if (cl.size() < kMinDots || !fit_map(cl, C)) {
            F.why =
                fmt("Too few dots were usable for the %s eye (%d). Look at each dot until it moves on, and try again.",
                    eye_name(e), F.dots[e]);
            return F;
        }
        F.rms[e] = map_loo(cl);
        if (!finite_n(d.B.data(), d.B.size()) || !finite_n(d.mu.data(), d.mu.size()) || !finite_n(C, 2 * kNm)) {
            F.why = fmt("Could not fit the %s eye. Try again.", eye_name(e));
            return F;
        }
        const char p = eye_key(e);
        conf += line(p, "B", d.B.data(), d.B.size()) + line(p, "mu", d.mu.data(), d.mu.size());
        conf += line(p, "C", C, 2 * kNm);
    }
    double ecal[2][3] = {};
    if (!fit_ecal(conf, runs, eye, ecal) || !finite_n(&ecal[0][0], 6)) {
        F.why = "Could not build a usable eye model from the recording. Adjust the headset fit and try again.";
        return F;
    }
    for (int e = 0; e < 2; e++)
        if (fits(eye, e)) conf += line(eye_key(e), "Ecal", ecal[e], 3);
    fit_open_min(runs, F.open_min);
    if (eye == 0 || eye == 1) F.open_min[1 - eye] = F.open_min[eye];
    F.conf = conf;
    F.ok = true;
    return F;
}
