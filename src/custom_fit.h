// Fits custom tracker model conf (shim/geo_model.h) from shim-captured features and calibration dots.
// Per eye in camera frame (factory /persist/eyetracking.json + 2 fixed LEDs):
//  1. 2-glint frames -> cornea centre + optical axis -> Ei = cornea - RE*axis; fit quadratic debias (B, mu).
//  2. Dot-window pupil frames -> axis through median debiased Ei (+-15s) -> per-dot medians.
//  3. Map C: target direction from cornea = quadratic(axis) + pupil diameter term.
//  4. Ecal: median live-model eye position (head frame) for put-on re-centre.
#pragma once

#include <array>
#include <cmath>
#include <string>
#include <vector>

// Bump when fit output changes; stored calibrations re-fit from saved frames.
inline constexpr int kFitVersion = 5;

// Which eyes to track: both, or one (model order: 0 right, 1 left) with SteamVR's "Track Dominant Eye Only".
inline constexpr int kBothEyes = -1;
inline const char *eye_name(int e) { return e == 0 ? "right" : "left"; }
inline char eye_key(int e) { return e == 0 ? 'R' : 'L'; }
// File name and id suffix: "" for both eyes, "-right", "-left".
inline std::string eye_suffix(int eye) { return eye == kBothEyes ? "" : std::string("-") + eye_name(eye); }

// Upright pixel coords (matches geo_model.h GmFeat); NaN = not seen.
struct EyeFeat {
    int ok = 0, glints = 0;
    double px = 0, py = 0, diam = 0, gux = 0, guy = 0, glx = 0, gly = 0, spacing = 0, vx = 0;
};
// Canonical 9-field order matching ShimCalFrame.f, JSON frames, and GmFeat.
inline std::array<double *, 9> feat_nums(EyeFeat &x) {
    return {&x.px, &x.py, &x.diam, &x.gux, &x.guy, &x.glx, &x.gly, &x.spacing, &x.vx};
}
struct CalFrame { // eye: 0=right, 1=left (model order); t in seconds
    double t = 0;
    int eye = 0;
    EyeFeat f;
    double open = NAN; // network openness meas[10] (NaN if unavailable)
};
struct CalDot { // yaw/pitch deg, dist m (head-locked), recording window [t0, t1] s
    double yaw, pitch, dist, t0, t1;
};
struct CalRun { // current calibrations have 1 run; older stored files may have 2
    std::vector<CalFrame> frames;
    std::vector<CalDot> dots;
};

struct CamModel {
    double fx, fy, cx, cy, dist[5], plus_x[3], plus_z[3], pos[3];
};
struct CamCal {
    CamModel cam[2]; // [0]=right, [1]=left
};
inline constexpr char kCamCalPath[] = "/persist/eyetracking.json";
bool parse_cam_cal(const std::string &json_text, CamCal &out, std::string &why);
// Model conf header (constants, cameras, LEDs) without fitted params.
std::string base_conf(const CamCal &cal);

struct CustomFit {
    bool ok = false;
    std::string why;
    std::string conf; // base_conf + debias, map, Ecal (no id line)
    int dots[2] = {0, 0}; // fitted dot count per eye
    double rms[2] = {0, 0}; // leave-one-out error per eye (deg)
    double open_min[2] = {0, 0}; // calibrated per-eye blink floor [R, L] (0 = unset, shim default 0.45)
};

// eye: fit only this one (the other's debias and map are zero, and it has no Ecal).
CustomFit fit_custom(const CamCal &cal, const std::vector<CalRun> &runs, int eye = kBothEyes);
