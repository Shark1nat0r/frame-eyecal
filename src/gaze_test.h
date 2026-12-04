// Accuracy test (~45s): dark -> medium -> pursuit -> bright so pupil only constricts (fast) rather than dilates.
// Recording starts once gaze settles on dot, or on timeout (marked forced).
#pragma once

#include <cstdint>
#include <deque>
#include <vector>

#include "geometry.h"
#include "test_result.h"

enum class DotKind { FIX, PURSUIT };
struct Dot {
    double yaw, pitch; // deg (+right, +up)
    float bg; // grey 0..1
    double dist; // m
    DotKind kind;
    double settle_min; // s, min wait for pupil adaptation (0 = default)
    int cell; // 0..8 3x3 grid row-major, -1 = none
};

inline constexpr float kDark = 0.02F, kMedium = 0.25F, kBright = 0.85F;
inline constexpr double kDotDist = 2.0; // m
inline constexpr double kLeadS = 0.5; // s, initial centre lead-in
inline constexpr double kDotDeg = 0.8, kDotMinDeg = 0.5, kDotMaxDeg = 4.0; // deg at 2 m (scales nearer)
inline constexpr double kAimDeg = 0.25; // deg, constant-size centre dot

const std::vector<Dot> &quick_dots();

struct RunTiming {
    double lead = kLeadS, settle_min = 0.35, settle_max = 1.2, record = 0.7;
};
inline constexpr RunTiming kQuickTiming{};
// Custom calibration: 21 dots at 2 m (5 dark, 11 medium, 5 bright; dark->medium->bright), yaw +-15, pitch -15..+12.
inline constexpr RunTiming kCalTiming{kLeadS, kQuickTiming.settle_min, kQuickTiming.settle_max, 0.8};
const std::vector<Dot> &custom_cal_dots();

// Times in seconds (frame display time); gaze vectors are unit vectors in view space.
class QuickRun {
  public:
    // dots kept by reference (must outlive run)
    void start(double t, const std::vector<Dot> &dots = quick_dots(), RunTiming timing = kQuickTiming);
    struct Step {
        int left = -1; // dot just finished (-1 = none)
        bool rec_started = false; // recording began on dot()
    };
    // Call once per frame before gaze().
    Step step(double t);
    // st: eye sample timestamp (0 = unknown)
    void gaze(double t, bool valid, V3 g, int64_t st);
    // Focus lost: restarts current dot (caller must drop its samples).
    void restart_dot();
    [[nodiscard]] bool done() const { return cur >= static_cast<int>(dots_->size()); }
    [[nodiscard]] bool on_dot() const { return cur >= 0 && !done(); }
    [[nodiscard]] int dot() const { return cur; } // -1 during lead-in
    [[nodiscard]] int phase() const; // 0 settling, 1 fix recording, 2 pursuit recording
    [[nodiscard]] bool recording() const { return rec; }
    [[nodiscard]] bool forced() const { return was_forced; }
    // Current dot position at t (lead-in returns centre at 2 m).
    [[nodiscard]] Dot now(double t) const;
    [[nodiscard]] double pursuit_angle(double t) const; // rad, NaN if not on pursuit dot
    [[nodiscard]] float bg() const;
    [[nodiscard]] const std::vector<Dot> &dots() const { return *dots_; }

  private:
    const std::vector<Dot> *dots_ = &quick_dots();
    RunTiming tm;
    void advance(double t);
    void next(double t);
    void reset_dot(double t);
    int cur = -1;
    double shown = 0, rec_start = 0; // shown < 0 means set on next step()
    bool rec = false, rest = false, moved = false, have_onset = false, was_forced = false;
    bool need_move = false; // per dot: must the gaze move away from where it was when the dot appeared?
    V3 onset{0, 0, -1};
    int64_t prev_st = 0;
    struct Hist {
        V3 g;
        double t;
    };
    std::deque<Hist> hist;
};

struct Sample {
    int dot = -1;
    int phase = 0;
    bool forced = false;
    int64_t st = 0; // eye sample time (0 = unknown); deduplicates repeated frames
    bool valid = false;
    double eh = 0, ev = 0; // gaze - dot, deg (+right, +up)
    double ang = NAN; // pursuit circle angle (rad), NaN on fixed dots
};

// Scores fixations (median offset, RMS spread excluding >3° blink outliers) and pursuit lag; acc averages
// non-forced medium-grey dots. Returns false if no scored dot has enough samples.
bool evaluate(const std::vector<Sample> &samples, TestResult &r);
