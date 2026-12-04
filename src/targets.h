#pragma once

#include <cmath>

inline constexpr double kDeg = M_PI / 180.0;

// Degrees: yaw + right, pitch + up.
struct Target {
    double yaw, pitch;
};
inline constexpr Target kTargets[9] = {{0, 0},  {-15, 10}, {15, 10}, {15, -10}, {-15, -10},
                                       {0, 10}, {15, 0},   {0, -10}, {-15, 0}};
// 7 positions matching kTrackerKeeps (checked in ui.cpp) so calibration fills the tracker's click ring.
inline constexpr int kCalOrder[] = {1, 2, 6, 3, 4, 8, 0};
inline constexpr int kCalPositions = sizeof kCalOrder / sizeof kCalOrder[0];
