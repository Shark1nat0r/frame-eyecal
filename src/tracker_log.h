// Tail and parse ~/.local/share/Steam/logs/eyetracking.txt.
#pragma once

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

struct TrackerLog {
    std::string path;
    FILE *f = nullptr;
    long pos = 0;
    std::string part;
    TrackerLog() = default;
    explicit TrackerLog(std::string p) : path(std::move(p)) {}
    TrackerLog(const TrackerLog &) = delete;
    TrackerLog &operator=(const TrackerLog &) = delete;
    TrackerLog(TrackerLog &&) = delete;
    TrackerLog &operator=(TrackerLog &&) = delete;
    ~TrackerLog() {
        if (f) fclose(f);
    }
    bool open();
    void skip();
    std::vector<std::string> poll();
};

// Valve's eye tracker keeps the last 7 accepted usercal clicks per eye (SteamVR 2.18.2 / 2.19.5).
inline constexpr int kTrackerKeeps = 7;

// Appends target (-1 = non-target) to kTrackerKeeps ring; returns evicted target or -1.
inline int keep_click(std::vector<int> &kept, int target) {
    kept.push_back(target);
    if (kept.size() <= static_cast<size_t>(kTrackerKeeps)) return -1;
    const int dropped = kept.front();
    kept.erase(kept.begin());
    return dropped;
}

enum class Reject { NONE, SLOW, EYES, POINTER, OTHER };

struct TrackerLine {
    bool startup = false; // tracker restarted (calibration cleared)
    std::string version;
    double fps = -1;
    bool accept = false;
    double lf = 1, rf = 1; // per-eye fixation cosine during click
    Reject reject = Reject::NONE;
    bool drop_l = false, drop_r = false;
};
TrackerLine parse_tracker_line(const std::string &l);
