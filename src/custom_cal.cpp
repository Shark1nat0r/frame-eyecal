#include "custom_cal.h"

#include <sys/mman.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

#include "../shim/shim_proto.h"
#include "cam_cal_json.h"
#include "common.h"
#include "custom_fit.h"
#include "json_util.h"

using Json = nlohmann::json;
using json_util::envelope_ok;
using json_util::get;
using json_util::member;
using json_util::read_json;
using json_util::write_json;

namespace {
constexpr char kFormat[] = "frame-eyecal custom calibration";
constexpr int kVersion = 1;

Json num(double v) { return std::isfinite(v) ? Json(v) : Json(nullptr); }
bool open_min_ok(double v) { return std::isfinite(v) && v >= 0.15 && v <= 0.75; }
double num_of(const Json &v) { return v.is_number() ? v.get<double>() : NAN; }

// [t, eye, ok, glints, feat_nums..., optional open]; null = NaN
Json frame_json(const CalFrame &f) {
    EyeFeat x = f.f;
    Json j = Json::array({f.t, f.eye, x.ok, x.glints});
    for (const double *v : feat_nums(x)) j.push_back(num(*v));
    if (std::isfinite(f.open)) j.push_back(num(f.open));
    return j;
}
bool frame_from(const Json &j, CalFrame &f) {
    if (!j.is_array() || (j.size() != 13 && j.size() != 14) || !j[0].is_number() || !j[1].is_number_integer() ||
        !j[2].is_number_integer() || !j[3].is_number_integer())
        return false;
    f.t = j[0].get<double>();
    f.eye = j[1].get<int>();
    if (f.eye != 0 && f.eye != 1) return false;
    EyeFeat &x = f.f;
    x.ok = j[2].get<int>();
    x.glints = j[3].get<int>();
    const auto dst = feat_nums(x);
    for (size_t i = 0; i < dst.size(); i++) *dst[i] = num_of(j[4 + i]);
    f.open = j.size() == 14 ? num_of(j[13]) : NAN;
    return true;
}
Json cam_json(const CamModel &c) {
    return {{"fx", c.fx},
            {"fy", c.fy},
            {"cx", c.cx},
            {"cy", c.cy},
            {"dist", std::vector<double>(c.dist, c.dist + 5)},
            {"headFromCamera",
             {{"plus_x", std::vector<double>(c.plus_x, c.plus_x + 3)},
              {"plus_z", std::vector<double>(c.plus_z, c.plus_z + 3)},
              {"position", std::vector<double>(c.pos, c.pos + 3)}}}};
}
} // namespace

std::string custom_dir() { return data_dir() + "/custom"; }
std::string cal_path(bool inserts, int eye) {
    return custom_dir() + (inserts ? "/inserts" : "/bare") + eye_suffix(eye) + ".json";
}
std::string active_conf_path() { return custom_dir() + "/active.conf"; }
std::string active_model_path() { return custom_dir() + "/active-model.conf"; }
std::string recentre_path(int eye) { return custom_dir() + "/recentre" + eye_suffix(eye); }

namespace {
void ensure_custom_dir() { mkdir_p(custom_dir()); }
} // namespace

bool save_cal(const std::string &path, const StoredCal &c) {
    Json runs = Json::array();
    for (const auto &r : c.runs) {
        Json frames = Json::array(), dots = Json::array();
        for (const auto &f : r.frames) frames.push_back(frame_json(f));
        for (const auto &d : r.dots) dots.push_back({d.yaw, d.pitch, d.dist, d.t0, d.t1});
        Json run = Json::object();
        run["frames"] = std::move(frames);
        run["dots"] = std::move(dots);
        runs.push_back(std::move(run));
    }
    // Match /persist/eyetracking.json layout so parse_cam_cal reads it back.
    const Json cam = {{"etCamCalib", {{"right", cam_json(c.cam.cam[0])}, {"left", cam_json(c.cam.cam[1])}}}};
    Json j = {{"format", kFormat},
              {"version", kVersion},
              {"created", static_cast<long long>(c.created)},
              {"app", c.app_version},
              {"fit_version", c.fit_version},
              {"ipd", c.ipd},
              {"camera", cam},
              {"model", c.model}};
    if (open_min_ok(c.open_min[0]) && open_min_ok(c.open_min[1])) j["open_min"] = {c.open_min[0], c.open_min[1]};
    if (c.eye != kBothEyes) j["eye"] = c.eye;
    j["runs"] = std::move(runs); // avoid copying frames via initializer_list
    ensure_custom_dir();
    return write_json(path, j, -1);
}

namespace {
bool run_from(const Json &r, CalRun &run) {
    const Json *fi = member(r, "frames"), *di = member(r, "dots");
    if (!fi || !fi->is_array() || !di || !di->is_array()) return false;
    for (const auto &f : *fi) {
        CalFrame cf;
        if (!frame_from(f, cf)) return false;
        run.frames.push_back(cf);
    }
    for (const auto &d : *di) {
        if (!d.is_array() || d.size() != 5 ||
            !std::all_of(d.begin(), d.end(), [](const Json &v) { return v.is_number(); }))
            return false;
        run.dots.push_back(
            {d[0].get<double>(), d[1].get<double>(), d[2].get<double>(), d[3].get<double>(), d[4].get<double>()});
    }
    return true;
}
bool load_cal_json(const Json &j, StoredCal &c) {
    if (!envelope_ok(j, kFormat, kVersion)) return false;
    StoredCal x;
    long long created = 0;
    if (!get(j, "created", created) || !get(j, "fit_version", x.fit_version)) return false;
    x.created = static_cast<std::time_t>(created);
    get(j, "app", x.app_version);
    if (member(j, "eye") && (!get(j, "eye", x.eye) || (x.eye != 0 && x.eye != 1))) return false;
    get(j, "model", x.model);
    if (double ipd = 0; get(j, "ipd", ipd) && ipd_ok(ipd)) x.ipd = ipd;
    const Json *om = member(j, "open_min");
    if (om && om->is_array() && om->size() == 2 && (*om)[0].is_number() && (*om)[1].is_number()) {
        const double r = (*om)[0].get<double>(), l = (*om)[1].get<double>();
        if (open_min_ok(r) && open_min_ok(l)) {
            x.open_min[0] = r;
            x.open_min[1] = l;
        }
    }
    std::string why;
    const Json *cam = member(j, "camera");
    if (!cam || !parse_cam_cal(*cam, x.cam, why)) return false;
    const Json *runs = member(j, "runs");
    if (!runs || !runs->is_array()) return false;
    for (const auto &r : *runs) {
        CalRun run;
        if (!run_from(r, run)) return false;
        x.runs.push_back(std::move(run));
    }
    if (x.created <= 0 || x.model.empty()) return false;
    c = std::move(x);
    return true;
}
} // namespace

bool load_cal(const std::string &path, StoredCal &c) {
    c = StoredCal{};
    return load_cal_json(read_json<Json>(path), c);
}

StoredCal make_cal(const CustomFit &f, const CamCal &cam, std::vector<CalRun> runs, const std::string &app_version,
                   double ipd, int eye) {
    StoredCal c;
    c.eye = eye;
    c.created = std::time(nullptr);
    c.app_version = app_version;
    c.fit_version = kFitVersion;
    c.cam = cam;
    c.runs = std::move(runs);
    c.model = f.conf;
    c.ipd = ipd;
    c.open_min[0] = f.open_min[0];
    c.open_min[1] = f.open_min[1];
    return c;
}

bool refit_if_needed(StoredCal &c) {
    if (c.created == 0 || c.fit_version == kFitVersion) return false;
    const CustomFit f = fit_custom(c.cam, c.runs, c.eye);
    if (!f.ok) {
        c = StoredCal{};
        return true;
    }
    c.fit_version = kFitVersion;
    c.model = f.conf;
    c.open_min[0] = f.open_min[0];
    c.open_min[1] = f.open_min[1];
    return true;
}

Refit load_and_refit(const std::string &path, StoredCal &c, long long *failed_created) {
    if (!load_cal(path, c)) return Refit::NONE;
    const long long created = c.created;
    if (!refit_if_needed(c)) return Refit::NONE;
    if (c.created != 0) return save_cal(path, c) ? Refit::DONE : Refit::NONE;
    std::rename(path.c_str(), (path + ".old").c_str());
    if (failed_created) *failed_created = created;
    return Refit::FAILED;
}

std::string cal_id(const StoredCal &c, bool inserts, int eye) {
    return fmt("%lld-%s-f%d%s", static_cast<long long>(c.created), inserts ? "inserts" : "bare", c.fit_version,
               eye_suffix(eye).c_str());
}

namespace {
constexpr char kOneEyeKey[] = "\none_eye ";
// The model without the slip detector, which compares the two eyes. The rate burst stays, for each put-on.
std::string one_eye_model(std::string model) {
    std::vector<std::string> lines;
    take_lines(model, lines);
    std::string out;
    for (const std::string &l : lines)
        if (l.rfind("sh_", 0) != 0) out += l + "\n";
    return out;
}
} // namespace

int conf_eye(const std::string &conf) {
    const size_t k = conf.find(kOneEyeKey);
    if (k == std::string::npos) return kBothEyes;
    return conf.compare(k + sizeof kOneEyeKey - 1, 1, "R") == 0 ? 0 : 1;
}

bool conf_follows(int eye) {
    const std::string conf = read_text(active_conf_path());
    return conf.empty() || conf_eye(conf) == eye;
}

void follow_eye(int eye, bool inserts, bool recentre) {
    if (conf_follows(eye)) return;
    StoredCal c;
    if (eye == kBothEyes || !load_cal(cal_path(inserts, eye), c)) load_cal(cal_path(inserts), c);
    write_active_conf(c, inserts, recentre, eye);
}

// geo 2 3.6: 3.6 pairs/s (+ burst on slip); euro: One-Euro filter;
// recentre 2 20 12 3 6: 2mm trigger, 20s settle, 12s timeout, 3s collect start, 6px steady.
bool write_active_conf(const StoredCal &c, bool inserts, bool recentre, int eye) {
    ensure_custom_dir();
    std::string text;
    if (c.created == 0) {
        text = "# Frame-EyeCal custom tracker: no calibration for this lens setting, the stock tracker's output (with "
               "its click calibration)\nid none\n";
    } else {
        const std::string model = eye == kBothEyes ? c.model : one_eye_model(c.model);
        if (read_text(active_model_path()) != model && !write_atomic(active_model_path(), model)) return false;
        text = "# Frame-EyeCal custom tracker (written by the app)\nid " + cal_id(c, inserts, eye) +
               "\ngeo 2 3.6\ngeoconf active-model.conf\neuro 1 0.6 1\n";
        // Shim defaults to 64.5 mm IPD and 0.45 open_min if omitted.
        if (ipd_ok(c.ipd)) text += fmt("ipd %.4f\n", c.ipd);
        if (open_min_ok(c.open_min[0]) && open_min_ok(c.open_min[1]))
            text += fmt("open_min %.3f %.3f\n", c.open_min[0], c.open_min[1]);
        if (recentre) text += "recentre 2 20 12 3 6\nrcsave " + recentre_path(eye) + "\n";
    }
    if (eye != kBothEyes) text += fmt("one_eye %c\n", eye_key(eye)); // also without a calibration, for conf_eye
    // Avoid rewriting unchanged file so shim does not reload.
    if (read_text(active_conf_path()) == text) return true;
    return write_atomic(active_conf_path(), text);
}

bool read_cam_cal(CamCal &out, std::string &why) { return parse_cam_cal(read_text(kCamCalPath), out, why); }

uint64_t request_capture() {
    // Monotonic ns: unique per request until a reboot, which clears /dev/shm
    const auto token = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    return write_atomic(SHIM_CAL_REQ_PATH, std::to_string(token) + "\n") ? token : 0;
}

void end_capture() {
    unlink(SHIM_CAL_REQ_PATH);
    unlink(SHIM_CAL_PATH);
}

namespace {
constexpr size_t kCapSize = sizeof(ShimCalHeader) + static_cast<size_t>(SHIM_CAL_N) * sizeof(ShimCalFrame);

bool capture_ok(const ShimCalHeader *h, uint64_t token) {
    return __atomic_load_n(&h->magic, __ATOMIC_ACQUIRE) == SHIM_CAL_MAGIC && h->frame_size == sizeof(ShimCalFrame) &&
           h->cap == SHIM_CAL_N && h->token == token;
}
} // namespace

bool capture_started(uint64_t token) {
    void *p = map_ro(SHIM_CAL_PATH, kCapSize);
    if (!p) return false;
    const bool ok = capture_ok(static_cast<const ShimCalHeader *>(p), token);
    munmap(p, kCapSize);
    return ok;
}

bool read_capture(uint64_t token, double since, std::vector<CalFrame> &out) {
    out.clear();
    void *p = map_ro(SHIM_CAL_PATH, kCapSize);
    if (!p) return false;
    const auto *h = static_cast<const ShimCalHeader *>(p);
    const auto *frames = reinterpret_cast<const ShimCalFrame *>(h + 1); // NOLINT: the file's layout
    const bool ok = capture_ok(h, token);
    if (ok) {
        const uint64_t n = __atomic_load_n(&h->count, __ATOMIC_ACQUIRE);
        // Skip newest slot (may still be written by shim).
        const uint64_t first = n > SHIM_CAL_N - 1 ? n - (SHIM_CAL_N - 1) : 0;
        for (uint64_t i = first; i + 1 < n; i++) {
            const ShimCalFrame &f = frames[i % SHIM_CAL_N];
            for (int e = 0; e < 2; e++) {
                if (!(f.t[e] >= since)) continue;
                CalFrame c;
                c.t = f.t[e];
                c.eye = e;
                c.f.ok = f.ok[e];
                c.f.glints = f.glints[e];
                const auto dst = feat_nums(c.f);
                for (size_t k = 0; k < dst.size(); k++) *dst[k] = f.f[e][k];
                c.open = f.open[e];
                out.push_back(c);
            }
        }
    }
    munmap(p, kCapSize);
    return ok;
}
