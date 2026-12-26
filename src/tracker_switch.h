// Stock vs custom (LD_PRELOAD shim) tracker state. Choice is saved in tracker.json; live state is probed from /proc
// and shim status.
#pragma once

#include <memory>
#include <string>

#include "../shim/shim_proto.h"
#include "proc.h"
#include "tracker_record.h"

// SteamVR versions shipping the supported tracker builds.
inline constexpr char kCustomSteamVR[] = "2.19.5 or 2.19.7";

enum class Tracker { STOCK, CUSTOM };

// Written by the panel only.
struct TrackerChoice {
    Tracker tracker = Tracker::STOCK;
    bool force90 = false; // force eye cameras to 90 fps, with either tracker
    bool recentre = true; // custom only: prompt to re-centre on headset fit change
    bool operator==(const TrackerChoice &o) const {
        return tracker == o.tracker && force90 == o.force90 && recentre == o.recentre;
    }
    bool operator!=(const TrackerChoice &o) const { return !(*this == o); }
};
std::string choice_path();
TrackerChoice load_choice(const std::string &path);
bool save_choice(const std::string &path, const TrackerChoice &c);

// steamvr.eyeTrackingRateMin as it was before the app first forced it, in its own file (rate.json) so that only
// sync_rate_file() writes it, from the panel or from frame-eyecal --sync-rate.
inline constexpr double kRateUntouched = -1; // the app has not changed the setting
inline constexpr double kRateUnset = -2; // the setting did not exist
std::string rate_path();
// Versions before rate.json kept the value in tracker.json (legacy_choice_path): moved over on the first load.
double load_rate_before(const std::string &path, const std::string &legacy_choice_path);
bool save_rate_before(const std::string &path, double before);

enum class RateAction { NONE, FORCE_90, RESTORE };
// FORCE_90 whenever forcing is wanted, even after an earlier force: SteamVR or the user may have changed the setting.
// SteamVR's driver_cv.so picks the camera rate from the setting, so it works the same with either tracker.
RateAction rate_action(const TrackerChoice &c, double before);

std::string custom_unsupported(const std::string &build_id);
std::string custom_unsupported_here();
// Why Custom can't run with the eye tracker that runs now: SteamVR started from outside /opt/steamvr runs a tracker
// this app never checked, so it is left alone like another tool's.
inline constexpr char kElsewhereWhy[] =
    "SteamVR runs from another folder. Custom works only with SteamVR from /opt/steamvr.";
// Why Custom can't run now ("" if it can): an unsupported /opt/steamvr first, then a tracker from elsewhere.
std::string custom_why_now(bool elsewhere);
// True if process pid runs an executable other than bin (both must exist).
bool runs_elsewhere(int pid, const char *bin);

// A process of this user or another whose comm is exactly name (e.g. "vrserver").
bool process_running(const char *name);

enum class Running { NONE, STOCK, CUSTOM, OTHER }; // OTHER = non-app, non-service LD_PRELOAD
// Comma-separated basenames of LD_PRELOAD entries in environ that are not in vrserver_environ (empty vrserver_environ
// means vrserver's environment could not be read, so every entry in environ counts as foreign).
std::string foreign_preloads(const std::string &environ, const std::string &vrserver_environ = {});
// environ and vrserver_environ are NUL-separated /proc/<pid>/environ (empty vrserver_environ = unreadable)
Running classify_tracker(const std::string &maps, const std::string &environ, const std::string &vrserver_environ = {});
// True if pid is Valve's tracker (r == STOCK) run from an executable other than bin; ours or another tool's never is.
bool stock_from_elsewhere(Running r, int pid, const char *bin);

struct LiveTracker {
    Running running = Running::NONE;
    int pid = 0;
    bool status_ok = false; // status file matches this pid
    ShimStatus st{};
    bool elsewhere = false; // Valve's tracker from a SteamVR outside /opt/steamvr (runs_elsewhere)
    std::string other_lib; // foreign LD_PRELOAD basename(s) when running == Running::OTHER
};
LiveTracker read_live_tracker();
// Any field the panel shows differs.
bool live_changed(const LiveTracker &a, const LiveTracker &b);

// What the panel says about the eye tracker; every label maps from this. busy: a switch job runs; failed: the last
// one failed; supported: this SteamVR runs the custom tracker.
enum class TrackerState { STANDARD, OTHER, PAUSED, FAILED, SWITCHING, STARTING, CUSTOM };
TrackerState tracker_state(Tracker chosen, Running running, bool busy, bool failed, bool supported);
// Seqlock read of shim status; false if missing, torn, or bad magic/proto.
// Reads the shim status file through one mapping per process (not thread-safe).
bool read_shim_status(ShimStatus &out);
bool read_shim_status(const ShimStatus *s, ShimStatus &out);

// Background switch via systemd unit + frame-eyecal-tracker.sh; Job::out is script's last line. A failed switch to
// custom leaves the service disabled and the stock tracker running.
std::shared_ptr<Job> switch_tracker(Tracker to);
bool tracker_service_enabled(); // per the default.target.wants link, as uninstall.sh checks
// Copies shipped unit to ~/.config/systemd/user/ if missing (e.g. upgrading from v1.0.1).
bool ensure_tracker_service_file(bool *installed = nullptr);
