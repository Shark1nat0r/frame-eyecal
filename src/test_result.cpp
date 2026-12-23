#include "test_result.h"

#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>

#include <nlohmann/json.hpp>

#include "common.h"
#include "custom_fit.h"
#include "json_util.h"
#include "tracker_log.h"

namespace {
const char *const kGridKey[kGrid] = {"g0", "g1", "g2", "g3", "g4", "g5", "g6", "g7", "g8"};
const char kFormat[] = "frame-eyecal tests";
constexpr int kVersion = 1;

struct Measure {
    const char *key;
    double TestResult::*m;
    double none; // "no data" value, stored as JSON null (NaN: any NaN)
    [[nodiscard]] bool is_none(double v) const { return std::isnan(none) ? std::isnan(v) : v == none; }
};
constexpr Measure kMeasures[] = {{"acc", &TestResult::acc, NAN},     {"prec", &TestResult::prec, NAN},
                                 {"bh", &TestResult::bh, NAN},       {"bv", &TestResult::bv, NAN},
                                 {"delay", &TestResult::delay, -1},  {"dark", &TestResult::dark, -1},
                                 {"bright", &TestResult::bright, -1}};

double *number_field(const std::string &key, TestResult &x) {
    for (const auto &[k, m, none] : kMeasures)
        if (key == k) return &(x.*m);
    for (int g = 0; g < kGrid; g++)
        if (key == kGridKey[g]) return &x.grid[g];
    return nullptr;
}

bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
} // namespace

std::string measures_str(const TestResult &x) {
    std::string s;
    for (const auto &[k, m, none] : kMeasures) s += fmt("%s=%.3f ", k, x.*m);
    for (int g = 0; g < kGrid; g++) s += fmt("%s=%.3f ", kGridKey[g], x.grid[g]);
    return s + fmt("forced=%d", x.forced);
}

bool read_measures(const char *s, TestResult &x) {
    bool has_acc = false;
    while (*s) {
        while (space(*s)) s++;
        const char *e = s;
        while (*e && !space(*e)) e++;
        const std::string tok(s, e);
        s = e;
        const size_t eq = tok.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string key = tok.substr(0, eq), val = tok.substr(eq + 1);
        char *end = nullptr;
        const double v = strtod(val.c_str(), &end);
        if (val.empty() || *end) continue;
        if (double *d = number_field(key, x)) *d = v;
        else if (key == "forced" && v >= INT_MIN && v <= INT_MAX) x.forced = static_cast<int>(v);
        has_acc |= key == "acc";
    }
    return has_acc;
}

namespace {
using Json = nlohmann::ordered_json;

using json_util::get;
using json_util::member;

double rounded(double v) { return std::round(v * 1000) / 1000; }

Json test_json(const TestResult &x, bool custom, bool inserts) {
    Json t = {{"inserts", inserts}, {"calibrated", true}, {"when", std::llround(x.when)}};
    if (custom) t["tracker"] = "custom";
    for (const Measure &d : kMeasures) {
        const double v = x.*d.m;
        t[d.key] = d.is_none(v) ? Json(nullptr) : Json(rounded(v));
    }
    Json grid = Json::array();
    for (double v : x.grid) grid.push_back(v < 0 ? Json(nullptr) : Json(rounded(v)));
    t["grid"] = grid;
    t["forced"] = x.forced;
    t["drop_l"] = x.drop_l;
    t["drop_r"] = x.drop_r;
    if (!x.app_ver.empty()) t["app"] = x.app_ver;
    if (!x.et_ver.empty()) t["et"] = x.et_ver;
    return t;
}

bool read_test(const Json &t, TestResult &x, bool &custom, bool &inserts) {
    std::string tracker;
    custom = get(t, "tracker", tracker) && tracker == "custom";
    if (!tracker.empty() && tracker != "custom") return false;
    if (const Json *cm = member(t, "calibrated"); cm && (!cm->is_boolean() || !cm->get<bool>())) return false;
    if (!get(t, "inserts", inserts) || !get(t, "when", x.when) || x.when <= 0 || !get(t, "acc", x.acc)) return false;
    for (const auto &[k, m, none] : kMeasures) {
        if (const Json *v = member(t, k); v && v->is_null()) x.*m = none;
        else get(t, k, x.*m); // older files wrote delay's -1 as a number
    }
    if (const Json *grid = member(t, "grid"); grid && grid->is_array()) {
        for (size_t g = 0; g < kGrid && g < grid->size(); g++) {
            const Json &v = (*grid)[g];
            if (v.is_number() && std::isfinite(v.get<double>())) x.grid[g] = v.get<double>();
        }
    }
    get(t, "forced", x.forced);
    get(t, "drop_l", x.drop_l);
    get(t, "drop_r", x.drop_r);
    get(t, "app", x.app_ver);
    get(t, "et", x.et_ver);
    return true;
}
} // namespace

std::string results_path(int eye) { return data_dir() + "/tests" + eye_suffix(eye) + ".json"; }

void load_results(const std::string &path, Results &res, bool &inserts) {
    const Json j = json_util::read_json<Json>(path);
    if (!json_util::envelope_ok(j, kFormat, kVersion)) return;
    get(j, "inserts", inserts);
    const Json *tests = member(j, "tests");
    if (!tests || !tests->is_array()) return;
    for (const Json &t : *tests) {
        TestResult x;
        bool k = false, i = false;
        if (read_test(t, x, k, i)) res[k][i] = x;
    }
}

bool save_results(const std::string &path, const Results &res, bool inserts) {
    Json tests = Json::array();
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 2; i++)
            if (res[k][i].when != 0) tests.push_back(test_json(res[k][i], k == 1, i == 1));
    const Json j = {{"format", kFormat}, {"version", kVersion}, {"inserts", inserts}, {"tests", tests}};
    return json_util::write_json(path, j, 2);
}

void load_old_inserts(const std::string &path, bool &inserts) {
    int ins = 0;
    if (sscanf(read_text(path).c_str(), "inserts %d", &ins) == 1) inserts = ins == 1;
}

std::string acc_str(double acc) { return fmt("%.1f", acc); }

double shown_change(double before, double after) {
    auto shown = [](double v) { return std::lround(atof(acc_str(v).c_str()) * 10); };
    return static_cast<double>(shown(before) - shown(after)) / 10;
}

NotCounted stock_not_counted(bool log_seen, int accepts_since_start, bool cal_stale, bool inserts) {
    if (!log_seen) return NotCounted::NO_LOG;
    if (accepts_since_start < kTrackerKeeps) return NotCounted::PARTIAL;
    if (cal_stale) return inserts ? NotCounted::STALE_BARE : NotCounted::STALE_INSERTS;
    return NotCounted::NONE;
}

namespace {
struct NotCountedText {
    const char *before, *after; // after: following "Not saved: "
};
const NotCountedText kNotCounted[] = {
    {"", ""},
    {"This test won't be saved because another app's eye tracker is running.", "another app's eye tracker is running"},
    {"This test won't be saved because the eye tracker log can't be found.", "can't find the eye tracker log"},
    {"This test won't be saved yet because the standard tracker is only partly calibrated. Calibrate first.",
     "only partly calibrated"},
    {"This test won't be saved because the calibration was made without inserts. Calibrate again with inserts.",
     "calibrated without inserts"},
    {"This test won't be saved because the calibration was made with inserts. Calibrate again without inserts.",
     "calibrated with inserts"},
    {"This test won't be saved because the custom tracker is still loading.", "custom tracker is still loading"},
    {"This test won't be saved because the custom tracker isn't calibrated for these lenses.",
     "custom tracker isn't calibrated for these lenses"},
    {"This test won't be saved because the custom calibration could not be loaded.",
     "custom calibration could not be loaded"},
    {"This test won't be saved because the custom tracker is still loading its calibration.",
     "custom tracker is still loading its calibration"},
};
static_assert(std::size(kNotCounted) == static_cast<size_t>(NotCounted::CUSTOM_CAL_LOADING) + 1);
} // namespace

std::string not_counted_text(NotCounted r, bool after) {
    if (r == NotCounted::NONE) return "";
    const NotCountedText &t = kNotCounted[static_cast<size_t>(r)];
    return after ? std::string("Not saved: ") + t.after + "." : t.before;
}
