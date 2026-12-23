// Stored custom calibrations (one per lens-inserts state, and per eye for one-eye tracking) with raw frames for
// auto-refit on kFitVersion bump. Writes active.conf + active-model.conf for the shim; without a calibration,
// active.conf has only "id none" (stock passthrough).
#pragma once

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

#include "custom_fit.h"

struct StoredCal {
    std::time_t created = 0; // 0 = none
    int eye = kBothEyes; // the only eye fitted, or both
    std::string app_version;
    int fit_version = 0;
    CamCal cam{};
    std::vector<CalRun> runs; // raw frames for a refit; the UI drops them once the file is current
    std::string model;
    double ipd = 0; // m (0 = unknown, shim uses default)
    double open_min[2] = {0, 0}; // per-eye blink floor [R, L] (0 = unknown, shim default 0.45)
};

// m, range accepted by shim
inline bool ipd_ok(double m) { return m >= 0.05 && m <= 0.08; }

std::string custom_dir();
std::string cal_path(bool inserts, int eye = kBothEyes);
std::string active_conf_path();
std::string active_model_path();
std::string recentre_path(int eye = kBothEyes);

bool save_cal(const std::string &path, const StoredCal &c);
bool load_cal(const std::string &path, StoredCal &c);
StoredCal make_cal(const CustomFit &f, const CamCal &cam, std::vector<CalRun> runs, const std::string &app_version,
                   double ipd, int eye = kBothEyes);
// Refits if fit_version != kFitVersion; drops calibration (created=0) if refit fails. Returns true if c changed.
bool refit_if_needed(StoredCal &c);
enum class Refit { NONE, DONE, FAILED };
// Loads the calibration at path, refits it if needed and saves it. FAILED: the stored runs no longer fit, so the file
// moves to path + ".old" (raw frames included, for a later version to fit again), c is left empty and
// *failed_created gets its creation time.
Refit load_and_refit(const std::string &path, StoredCal &c, long long *failed_created = nullptr);
// ID includes timestamp, lens state, and fit_version so refit triggers shim reload and invalidates old re-centre.
// eye: the eyes tracked with it, which can be one eye of a two-eye calibration.
std::string cal_id(const StoredCal &c, bool inserts, int eye = kBothEyes);
// Writes active.conf + model (or "id none" if empty). eye: track only this eye of c (no slip detection:
// it compares the two eyes).
bool write_active_conf(const StoredCal &c, bool inserts, bool recentre, int eye = kBothEyes);
// The eyes an active.conf text tracks.
int conf_eye(const std::string &conf);
// Whether active.conf already tracks these eyes (or there is none to change).
bool conf_follows(int eye);
// Brings active.conf in line with SteamVR's setting while the panel is closed; does nothing if it already is.
void follow_eye(int eye, bool inserts, bool recentre);
bool read_cam_cal(CamCal &out, std::string &why);

// Writes the request file with a new token and returns it (0: failed). Within ~0.5 s the shim starts a capture
// that carries the token, restarting one that answers an older request.
uint64_t request_capture();
void end_capture();
// True once the shim's capture answers the request with this token.
bool capture_started(uint64_t token);
// Reads the frames with t >= since from the capture for token, oldest first.
bool read_capture(uint64_t token, double since, std::vector<CalFrame> &out);
