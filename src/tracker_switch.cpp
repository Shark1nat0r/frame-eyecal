#include "tracker_switch.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../shim/shim_proto.h"
#include "common.h"
#include "json_util.h"
#include "proc.h"
#include "tracker_record.h"
#include "update.h"

using Json = nlohmann::json;

namespace {
constexpr char kChoiceFormat[] = "frame-eyecal tracker";
constexpr int kChoiceVersion = 1;
constexpr char kRateFormat[] = "frame-eyecal rate";
constexpr int kRateVersion = 1;
constexpr char kService[] = "frame-eyecal-tracker.service";
} // namespace

std::string choice_path() { return data_dir() + "/tracker.json"; }

TrackerChoice load_choice(const std::string &path) {
    TrackerChoice c;
    const Json j = json_util::read_json<Json>(path);
    if (!json_util::envelope_ok(j, kChoiceFormat, kChoiceVersion)) return c;
    std::string tracker;
    json_util::get(j, "tracker", tracker);
    c.tracker = tracker == "custom" ? Tracker::CUSTOM : Tracker::STOCK;
    json_util::get(j, "force90", c.force90);
    json_util::get(j, "recentre", c.recentre);
    return c;
}

bool save_choice(const std::string &path, const TrackerChoice &c) {
    const Json j = {{"format", kChoiceFormat},
                    {"version", kChoiceVersion},
                    {"tracker", c.tracker == Tracker::CUSTOM ? "custom" : "stock"},
                    {"force90", c.force90},
                    {"recentre", c.recentre}};
    return json_util::write_json(path, j, 2);
}

std::string rate_path() { return data_dir() + "/rate.json"; }

double load_rate_before(const std::string &path, const std::string &legacy_choice_path) {
    double before = kRateUntouched;
    const Json j = json_util::read_json<Json>(path);
    if (!j.is_discarded()) { // missing or not JSON: look for the value where older versions kept it
        if (json_util::envelope_ok(j, kRateFormat, kRateVersion)) json_util::get(j, "rate_min_before", before);
        return before;
    }
    const Json legacy = json_util::read_json<Json>(legacy_choice_path);
    if (json_util::envelope_ok(legacy, kChoiceFormat, kChoiceVersion) &&
        json_util::get(legacy, "rate_min_before", before) && before != kRateUntouched)
        save_rate_before(path, before);
    return before;
}

bool save_rate_before(const std::string &path, double before) {
    const Json j = {{"format", kRateFormat}, {"version", kRateVersion}, {"rate_min_before", before}};
    return json_util::write_json(path, j, 2);
}

RateAction rate_action(const TrackerChoice &c, double before) {
    if (c.force90) return RateAction::FORCE_90;
    if (before != kRateUntouched) return RateAction::RESTORE;
    return RateAction::NONE;
}

std::string custom_unsupported(const std::string &build_id) {
    if (custom_tracker_build(build_id)) return "";
    if (build_id.empty()) return "The eye tracker was not found.";
    return fmt("Needs SteamVR %s. An app update will add newer versions.", kCustomSteamVR);
}

std::string custom_unsupported_here() { return custom_unsupported(tracker_build_id()); }

std::string custom_why_now(bool elsewhere) {
    std::string why = custom_unsupported_here();
    if (why.empty() && elsewhere) why = kElsewhereWhy;
    return why;
}

bool runs_elsewhere(int pid, const char *bin) {
    struct stat a{}, b{};
    if (stat(fmt("/proc/%d/exe", pid).c_str(), &a) != 0 || stat(bin, &b) != 0) return false;
    return a.st_dev != b.st_dev || a.st_ino != b.st_ino;
}

bool stock_from_elsewhere(Running r, int pid, const char *bin) {
    return r == Running::STOCK && runs_elsewhere(pid, bin);
}

bool live_changed(const LiveTracker &a, const LiveTracker &b) {
    return a.running != b.running || a.elsewhere != b.elsewhere || a.other_lib != b.other_lib || a.pid != b.pid ||
           a.status_ok != b.status_ok || a.st.cal_on != b.st.cal_on || a.st.state != b.st.state ||
           strcmp(a.st.conf_id, b.st.conf_id) != 0 || strcmp(a.st.why, b.st.why) != 0;
}

TrackerState tracker_state(Tracker chosen, Running running, bool busy, bool failed, bool supported) {
    const bool want_custom = chosen == Tracker::CUSTOM, custom = running == Running::CUSTOM;
    if (running == Running::OTHER) return TrackerState::OTHER;
    if (want_custom && !supported) return TrackerState::PAUSED;
    if (!busy && failed && want_custom != custom) return TrackerState::FAILED;
    if (busy || (!want_custom && custom)) return TrackerState::SWITCHING;
    if (want_custom && !custom) return TrackerState::STARTING;
    return custom ? TrackerState::CUSTOM : TrackerState::STANDARD;
}

namespace {
std::string env_value(const std::string &environ, const char *key) {
    const size_t klen = strlen(key);
    size_t pos = 0;
    while (pos < environ.size()) {
        const size_t end = environ.find('\0', pos);
        const size_t len = (end == std::string::npos ? environ.size() : end) - pos;
        if (len > klen && environ.compare(pos, klen, key) == 0 && environ[pos + klen] == '=')
            return environ.substr(pos + klen + 1, len - klen - 1);
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return {};
}

bool preload_sep(char c) { return c == ':' || c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

std::vector<std::string> split_preload(const std::string &val) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < val.size()) {
        while (i < val.size() && preload_sep(val[i])) i++;
        const size_t j = i;
        while (i < val.size() && !preload_sep(val[i])) i++;
        if (i > j) out.push_back(val.substr(j, i - j));
    }
    return out;
}

std::string lib_basename(const std::string &path) {
    size_t end = path.size();
    while (end > 0 && path[end - 1] == '/') end--;
    if (end == 0) return path;
    const size_t slash = path.rfind('/', end - 1);
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    return path.substr(start, end - start);
}
} // namespace

std::string foreign_preloads(const std::string &environ, const std::string &vrserver_environ) {
    const std::vector<std::string> et = split_preload(env_value(environ, "LD_PRELOAD"));
    if (et.empty()) return {};
    const std::vector<std::string> vr = split_preload(env_value(vrserver_environ, "LD_PRELOAD"));
    std::vector<std::string> names;
    std::string out;
    for (const std::string &lib : et) {
        if (std::find(vr.begin(), vr.end(), lib) != vr.end()) continue;
        const std::string name = lib_basename(lib);
        if (std::find(names.begin(), names.end(), name) != names.end()) continue;
        names.push_back(name);
        if (!out.empty()) out += ", ";
        out += name;
    }
    return out;
}

Running classify_tracker(const std::string &maps, const std::string &environ, const std::string &vrserver_environ) {
    if (maps.find("frame_eyecal_shim") != std::string::npos) return Running::CUSTOM;
    if (!foreign_preloads(environ, vrserver_environ).empty()) return Running::OTHER;
    return Running::STOCK;
}

namespace {
// Start time (field 22 of /proc/<pid>/stat) if comm is name, else 0.
unsigned long long proc_start(int pid, const char *name) {
    const std::string s = read_text(fmt("/proc/%d/stat", pid));
    const size_t lp = s.find('('), rp = s.rfind(')');
    if (lp == std::string::npos || rp == std::string::npos || rp < lp) return 0;
    if (s.compare(lp + 1, rp - lp - 1, name) != 0) return 0;
    const char *p = s.c_str() + rp + 1;
    for (int field = 3; field <= 22; field++) {
        while (*p == ' ') p++;
        if (field == 22) return strtoull(p, nullptr, 10);
        while (*p && *p != ' ') p++;
    }
    return 0;
}

// pid + start time detects PID reuse
struct TrackerProc {
    int pid = 0;
    unsigned long long start = 0;
};
// First process named name, or pid 0.
TrackerProc find_proc(const char *name) {
    TrackerProc t;
    DIR *d = opendir("/proc");
    if (!d) return t;
    while (const dirent *e = readdir(d)) {
        const int p = atoi(e->d_name);
        if (p <= 0) continue;
        if (const unsigned long long s = proc_start(p, name)) {
            t = {p, s};
            break;
        }
    }
    closedir(d);
    return t;
}
TrackerProc find_tracker(const TrackerProc &last) {
    if (last.pid && proc_start(last.pid, "eyetracking") == last.start) return last;
    return find_proc("eyetracking");
}
} // namespace

bool process_running(const char *name) { return find_proc(name).pid != 0; }

bool read_shim_status(const ShimStatus *s, ShimStatus &out) {
    const bool ok = shim_seq_read(&s->seq, &out, s, sizeof out, 8) != 0;
    out.conf_id[sizeof out.conf_id - 1] = 0;
    out.why[sizeof out.why - 1] = 0;
    return ok && out.magic == SHIM_STATUS_MAGIC && out.proto == SHIM_PROTO_VERSION;
}

bool read_shim_status(ShimStatus &out) {
    static SharedMap m(SHIM_STATUS_PATH, sizeof(ShimStatus)); // shim creates the file empty before sizing it
    const void *p = m.get();
    return p && read_shim_status(static_cast<const ShimStatus *>(p), out);
}

LiveTracker read_live_tracker() {
    // Cache classification once libc is mapped (LD_PRELOADs are already mapped before libc), unless vrserver's
    // environment could not be read to vet LD_PRELOAD (retry next poll).
    static TrackerProc proc;
    static Running running = Running::NONE;
    static bool elsewhere = false;
    static std::string other_lib;
    const TrackerProc now = find_tracker(proc);
    if (now.pid != proc.pid || now.start != proc.start) {
        proc = {};
        running = Running::NONE;
        elsewhere = false;
        other_lib.clear();
        if (now.pid) {
            const std::string maps = read_text(fmt("/proc/%d/maps", now.pid));
            const std::string env = read_text(fmt("/proc/%d/environ", now.pid));
            std::string vr_env;
            running = classify_tracker(maps, env);
            if (running == Running::OTHER) {
                if (const TrackerProc vr = find_proc("vrserver"); vr.pid)
                    vr_env = read_text(fmt("/proc/%d/environ", vr.pid));
                other_lib = foreign_preloads(env, vr_env);
                if (other_lib.empty()) running = Running::STOCK;
            }
            elsewhere = stock_from_elsewhere(running, now.pid, kTrackerBin);
            const bool uncertain = running == Running::OTHER && vr_env.empty();
            if (!uncertain && maps.find("/libc.so") != std::string::npos) proc = now;
        }
    }
    LiveTracker l;
    l.pid = now.pid;
    if (!l.pid) return l;
    l.running = running;
    l.elsewhere = elsewhere;
    l.other_lib = other_lib;
    l.status_ok = l.running == Running::CUSTOM && read_shim_status(l.st) && l.st.pid == l.pid;
    return l;
}

namespace {
std::string tracker_script() { return home() + "/.local/lib/frame-eyecal/frame-eyecal-tracker.sh"; }
std::string service_unit_path() { return home() + "/.config/systemd/user/" + kService; }
} // namespace

bool ensure_tracker_service_file(bool *installed) {
    if (installed) *installed = false;
    const std::string dst = service_unit_path();
    if (access(dst.c_str(), F_OK) == 0) return true;
    const std::string unit = read_text(home() + "/.local/lib/frame-eyecal/" + kService);
    if (unit.empty()) return false;
    mkdir_p(home() + "/.config/systemd/user");
    if (!write_atomic(dst, unit)) return false;
    if (installed) *installed = true;
    return true;
}

std::shared_ptr<Job> switch_tracker(Tracker to) {
    return in_background([to](Job &j) {
        std::string out, ignored;
        auto disable = [&] {
            return run_cmd({"systemctl", "--user", "disable", "--now", "--quiet", kService}, ignored);
        };
        if (to == Tracker::STOCK) {
            // Disable the service first so its watch loop won't swap custom back in.
            int s = 0;
            if (access(service_unit_path().c_str(), F_OK) == 0 || tracker_service_enabled()) s = disable();
            const int r = run_cmd({tracker_script(), "stop"}, out);
            j.out = last_line(out);
            j.ok = r == 0 && s == 0;
            if (s != 0 && (r == 0 || j.out.empty())) j.out = "The tracker service could not be changed.";
            return;
        }
        bool installed = false;
        if (!ensure_tracker_service_file(&installed)) {
            j.ok = false;
            j.out = "The tracker service file is missing. Try reinstalling Frame-EyeCal.";
            return;
        }
        if (installed) run_cmd({"systemctl", "--user", "daemon-reload"}, ignored);
        // Enable and start the service only after the swap worked: its watch loop would spawn a second tracker during
        // the gap, and after a failed swap it would keep failing at every login.
        const int r = run_cmd({tracker_script(), "start"}, out);
        j.out = last_line(out);
        if (r == 0 && run_cmd({"systemctl", "--user", "enable", "--now", "--quiet", kService}, ignored) == 0) {
            j.ok = true;
            return;
        }
        j.ok = false;
        if (r == 0) { // without the service, custom won't come back after a SteamVR restart: go back to stock
            j.out = "The tracker service could not be enabled.";
            out.clear();
            run_cmd({tracker_script(), "stop"}, out);
        }
        disable(); // in case an earlier version left it enabled
    });
}

bool tracker_service_enabled() {
    // The link `systemctl --user enable` makes for WantedBy=default.target; no fork on the UI thread.
    struct stat st{};
    return lstat((home() + "/.config/systemd/user/default.target.wants/" + kService).c_str(), &st) == 0;
}
