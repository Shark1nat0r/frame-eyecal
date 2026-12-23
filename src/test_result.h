#pragma once

#include <array>
#include <string>

#include "custom_fit.h"

// 3x3 directions, row-major (top-left to bottom-right)
inline constexpr int kGrid = 9;

struct TestResult {
    double when = 0, acc = 0, prec = 0, bh = 0, bv = 0;
    double grid[kGrid] = {-1, -1, -1, -1, -1, -1, -1, -1, -1}; // deg per direction, -1 = no data
    double dark = -1, bright = -1; // deg at 5 key points, -1 = no data
    double delay = -1; // ms gaze pursuit lag, -1 = no data
    int forced = 0; // dots recorded by timeout without gaze at rest (excluded from acc)
    int drop_l = 0, drop_r = 0; // per-eye tracker dropouts
    std::string app_ver, et_ver;
};

// Space-separated key=value IPC format; read_measures ignores unknown keys and requires acc.
std::string measures_str(const TestResult &x);
bool read_measures(const char *s, TestResult &x);

inline constexpr int kStockTracker = 0, kCustomTracker = 1;
// Newest calibrated test per [tracker][inserts]
using Results = std::array<std::array<TestResult, 2>, 2>;

// tests.json v1: omits "tracker" for stock (back-compat), skips old "calibrated":false entries, null = no data.
std::string results_path(int eye = kBothEyes);
void load_results(const std::string &path, Results &res, bool &inserts);
bool save_results(const std::string &path, const Results &res, bool inserts);
// Migrates lens inserts flag from legacy <=v1.0.1 results.txt; rest of file is incompatible.
void load_old_inserts(const std::string &path, bool &inserts);

std::string acc_str(double acc);

// Improvement (deg, >0 better) from 0.1°-rounded display values so diff matches displayed numbers.
double shown_change(double before, double after);

// Why a test doesn't count (NONE: it does). Decided once when a test ends and shown with that test.
enum class NotCounted {
    NONE,
    OTHER, // another app's eye tracker
    NO_LOG,
    PARTIAL,
    STALE_BARE, // calibrated without inserts, now set to inserts
    STALE_INSERTS, // calibrated with inserts, now set to none
    CUSTOM_LOADING,
    CUSTOM_UNCAL,
    CUSTOM_FAILED,
    CUSTOM_CAL_LOADING
};
// Stock tracker auto-calibrates in background, so a test only counts after a full calibration (kTrackerKeeps
// clicks) with current lenses. inserts: the current lens setting.
NotCounted stock_not_counted(bool log_seen, int accepts_since_start, bool cal_stale, bool inserts);
inline bool fixed_by_calibrating(NotCounted r) {
    return r == NotCounted::PARTIAL || r == NotCounted::STALE_BARE || r == NotCounted::STALE_INSERTS;
}
// Before a test: "This test won't be saved because ...". After it (after=true): "Not saved: ...". "" for NONE.
std::string not_counted_text(NotCounted r, bool after);
