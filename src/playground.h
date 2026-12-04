// Interactive gaze playground (panel hidden so scene holds OpenXR focus). Angles in deg (+right, +up), times in s.
#pragma once

#include <cstdint>
#include <deque>
#include <string>

#include "geometry.h"

enum class PlayMode { CURSOR, DEPTH };

struct PlayOptions {
    PlayMode mode = PlayMode::CURSOR;
    bool trail = true, eyes = false, dot = true;
    int tiles = 0; // 0=off, 1=small, 2=big
    int bg = 1; // 0=dark, 1=grey, 2=bright
    bool set(const std::string &key, int v);
    [[nodiscard]] std::string line() const;
    bool parse(const std::string &line);
};

inline constexpr double kPlayDist = 2.0; // m
inline constexpr double kTileBig = 8.0, kTileSmall = 3.0; // deg (tiles 15° / 10° apart)
inline constexpr double kTrailS = 2.0; // s

// Depth mode: tracker reliably separates near (< ~1 m) from far, not 2 m vs 25 m.
inline constexpr double kNearM = 0.4, kFarM = 3.0, kNearFarSplitM = 1.0;
inline constexpr double kNearDeg = 8.0, kFarDeg = 2.5; // deg
// 0 near, 1 far, -1 invalid
inline int depth_pick(bool valid, double dist) {
    if (!valid || dist <= 0) return -1;
    return dist < kNearFarSplitM ? 0 : 1;
}

// kTargets index at (yaw, pitch) within +-half deg, or -1
int tile_at(bool valid, double yaw, double pitch, double half);

struct GazePoint {
    double t;
    V3 dir; // unit, view space
};

class GazeHistory {
  public:
    // st: eye sample timestamp (0 = unknown), deduplicates repeated frames
    void add(double t, V3 dir, int64_t st);
    void expire(double t);
    [[nodiscard]] const std::deque<GazePoint> &trail() const { return pts; }
    void clear() { pts.clear(); }

  private:
    std::deque<GazePoint> pts;
    int64_t prev_st = 0;
};
