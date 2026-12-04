#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "../src/custom_fit.h"

namespace golden_data {
inline nlohmann::json golden() {
    std::ifstream f("tests/data/v3_fit_golden.json");
    return nlohmann::json::parse(f);
}
inline double num(const nlohmann::json &v) { return v.is_null() ? NAN : v.get<double>(); }
inline std::vector<CalRun> golden_runs(const nlohmann::json &d) {
    std::vector<CalRun> runs;
    for (const auto &r : d["runs"]) {
        CalRun run;
        for (const auto &f : r["frames"]) { // t (ns), eye, ok, glints, px py diam gux guy glx gly spacing vx
            CalFrame c;
            c.t = f[0].get<double>() * 1e-9;
            c.eye = f[1];
            c.f.ok = f[2];
            c.f.glints = f[3];
            const auto dst = feat_nums(c.f);
            for (size_t i = 0; i < dst.size(); i++) *dst[i] = num(f[4 + i]);
            run.frames.push_back(c);
        }
        for (const auto &x : r["dots"])
            run.dots.push_back({x[0], x[1], x[2], x[3].get<double>() * 1e-9, x[4].get<double>() * 1e-9});
        runs.push_back(run);
    }
    return runs;
}
inline std::vector<double> conf_vals(const std::string &conf, const std::string &key) {
    std::vector<double> v;
    const size_t at = conf.find(key + " ");
    if (at == std::string::npos) return v;
    const char *s = conf.c_str() + at + key.size();
    for (;;) {
        char *end = nullptr;
        const double x = strtod(s, &end);
        if (end == s) break;
        v.push_back(x);
        s = end;
    }
    return v;
}
inline CamCal golden_cam(const std::string &conf) {
    CamCal c{};
    for (int e = 0; e < 2; e++) {
        const std::string p = e == 0 ? "\nR_" : "\nL_";
        auto vals = [&](const char *k, double *dst) {
            const auto v = conf_vals(conf, p + k);
            std::copy(v.begin(), v.end(), dst);
        };
        CamModel &m = c.cam[e];
        vals("fx", &m.fx);
        vals("fy", &m.fy);
        vals("cx", &m.cx);
        vals("cy", &m.cy);
        vals("D", m.dist);
        vals("pos", m.pos);
        const auto rm = conf_vals(conf, p + "Rm");
        for (size_t i = 0; i < 3 && rm.size() == 9; i++) {
            m.plus_x[i] = rm[3 * i];
            m.plus_z[i] = rm[(3 * i) + 2];
        }
    }
    return c;
}
// Parsed once per test binary; tests that change runs copy them.
struct Golden {
    nlohmann::json doc;
    CamCal cam{};
    std::vector<CalRun> runs;
};
inline const Golden &golden_fixture() {
    static const Golden g = [] {
        Golden x;
        x.doc = golden();
        x.cam = golden_cam(x.doc["conf"]);
        x.runs = golden_runs(x.doc);
        return x;
    }();
    return g;
}
} // namespace golden_data
