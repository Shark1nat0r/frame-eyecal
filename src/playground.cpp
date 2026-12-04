#include "playground.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "common.h"
#include "geometry.h"
#include "targets.h"

bool PlayOptions::set(const std::string &key, int v) {
    if (key == "mode") mode = static_cast<PlayMode>(std::clamp(v, 0, 1));
    else if (key == "trail") trail = v != 0;
    else if (key == "eyes") eyes = v != 0;
    else if (key == "dot") dot = v != 0;
    else if (key == "tiles") tiles = std::clamp(v, 0, 2);
    else if (key == "bg") bg = std::clamp(v, 0, 2);
    else return false;
    return true;
}

std::string PlayOptions::line() const {
    return fmt("play %d %d %d %d %d %d", static_cast<int>(mode), trail, eyes, dot, tiles, bg);
}

bool PlayOptions::parse(const std::string &line) {
    int m = 0, tr = 0, ey = 0, d = 0, ti = 0, b = 0;
    if (sscanf(line.c_str(), "play %d %d %d %d %d %d", &m, &tr, &ey, &d, &ti, &b) != 6) return false;
    set("mode", m);
    set("trail", tr);
    set("eyes", ey);
    set("dot", d);
    set("tiles", ti);
    set("bg", b);
    return true;
}

int tile_at(bool valid, double yaw, double pitch, double half) {
    if (!valid) return -1;
    for (int i = 0; i < 9; i++)
        if (fabs(yaw - kTargets[i].yaw) <= half && fabs(pitch - kTargets[i].pitch) <= half) return i;
    return -1;
}

void GazeHistory::add(double t, V3 dir, int64_t st) {
    if (fresh_sample(st, prev_st)) pts.push_back({t, dir});
    expire(t);
}

void GazeHistory::expire(double t) {
    while (!pts.empty() && t - pts.front().t > kTrailS) pts.pop_front();
}
