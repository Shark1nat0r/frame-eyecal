// Read-only access to Valve's private /dev/shm/eye-server.mmap (per-eye rays and fixation distance not exposed
// by OpenXR). Layout is verified per tracker build ID (tracker_record.cpp).
// Tracker writes under its lock then increments u32 count at kRecCount; we never take that lock (would stall
// the tracker) and instead double-copy + check count to reject torn reads.
#pragma once

#include <sys/types.h>

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <utility>

#include "geometry.h"

inline constexpr char kTrackerBin[] = "/opt/steamvr/tools/eyetracking/bin/linuxarm64/eyetracking";
// Verified tracker build ID (SteamVR 2.19.5); matched by shim's k_build_id.
inline constexpr char kTrackerBuild[] = "55201769d7c505d90545cc14565486a5431fff04";
inline constexpr char kTrackerMmap[] = "/dev/shm/eye-server.mmap";
inline constexpr size_t kRecCount = 0x38, kRecStart = 0x157, kRecSize = 97; // through right-eye ray
// Offsets inside the record: fixation point and left/right rays (f32[3] each).
inline constexpr size_t kRecFix = 61, kRecLeft = 73, kRecRight = 85;
inline constexpr size_t kRecMapLen = kRecStart + kRecSize;

struct EyeRecord {
    V3 fix{0, 0, -1}; // fused fixation point, m, head frame (-z forward)
    V3 l{0, 0, -1}, r{0, 0, -1}; // unit per-eye rays, head frame
    [[nodiscard]] double dist() const { return sqrt(dot(fix, fix)); } // capped at 25 m by tracker
};

bool parse_record(const unsigned char *rec, EyeRecord &out);

// Lower-case hex GNU build ID, or "".
std::string elf_build_id(const std::string &path);
// The installed tracker's build ID, read once per process ("" if not found).
const std::string &tracker_build_id();
bool known_tracker_build(const std::string &build_id);
// Returns "" if usable, else error string; does not mmap.
std::string tracker_record_problem();

class TrackerRecord {
  public:
    TrackerRecord() = default;
    TrackerRecord(const TrackerRecord &) = delete;
    TrackerRecord &operator=(const TrackerRecord &) = delete;
    TrackerRecord(TrackerRecord &&) = delete;
    TrackerRecord &operator=(TrackerRecord &&) = delete;
    ~TrackerRecord();
    // Re-maps if tracker recreated shm file; sets why() on failure.
    bool open();
    // Newest non-torn record (also detects shim in-place rewrite under same count).
    bool read(EyeRecord &out);
    // One increment per camera frame pair.
    bool count(unsigned &n) const;
    [[nodiscard]] const std::string &why() const { return reason; }

  private:
    void unmap();
    void *map = nullptr;
    ino_t ino = 0;
    dev_t dev = 0;
    unsigned last = 0;
    unsigned char last_rec[kRecSize]{}; // shim may rewrite record under the same count
    bool have_last = false;
    std::string reason;
};

// Estimates camera FPS from record count (persists across tracker restarts when no "Set framerate" is logged).
class RecordRate {
  public:
    explicit RecordRate(double window_s = 2) : window(window_s) {}
    // Resets on count decrease (tracker restart).
    void feed(double t, unsigned n);
    // Snaps within 5% to standard camera rates; -1 until full window.
    [[nodiscard]] double fps() const;
    void reset() { samples.clear(); }

  private:
    double window;
    std::deque<std::pair<double, unsigned>> samples;
};
