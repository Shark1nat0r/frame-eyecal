// Vectors in OpenXR's view space: x right, y up, -z forward.
#pragma once

#include <cmath>

#include "targets.h"

struct V3 {
    double x, y, z;
};
struct Quat {
    double x, y, z, w;
};

inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline V3 normalized(V3 a) {
    const double n = sqrt(dot(a, a));
    return {a.x / n, a.y / n, a.z / n};
}

inline V3 qrot(Quat q, V3 v) {
    V3 u{q.x, q.y, q.z};
    double s = q.w, duv = dot(u, v), duu = dot(u, u);
    V3 c = cross(u, v);
    return {2 * duv * u.x + (s * s - duu) * v.x + 2 * s * c.x, 2 * duv * u.y + (s * s - duu) * v.y + 2 * s * c.y,
            2 * duv * u.z + (s * s - duu) * v.z + 2 * s * c.z};
}
inline Quat conj(Quat q) { return {-q.x, -q.y, -q.z, q.w}; }
inline V3 target_point(const Target &t, double d) {
    return {d * sin(t.yaw * kDeg) * cos(t.pitch * kDeg), d * sin(t.pitch * kDeg),
            -d * cos(t.yaw * kDeg) * cos(t.pitch * kDeg)};
}
inline double yaw_of(V3 d) { return atan2(d.x, -d.z) / kDeg; }
inline double pitch_of(V3 d) { return atan2(d.y, sqrt(d.x * d.x + d.z * d.z)) / kDeg; }

// Gaze angular error (deg) vs target at distance d: h > 0 right, v > 0 above.
inline void gaze_error(V3 g, V3 origin, const Target &t, double d, double &h, double &v) {
    const V3 to = target_point(t, d) - origin;
    h = yaw_of(g) - yaw_of(to);
    v = pitch_of(g) - pitch_of(to);
}
