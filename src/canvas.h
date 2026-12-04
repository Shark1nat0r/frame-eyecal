#pragma once

#include <string>
#include <vector>

inline constexpr int kTex = 1024;

struct Col {
    unsigned char r, g, b;
};
inline constexpr Col kText{225, 225, 225}, kDim{150, 150, 150}, kGood{120, 200, 130}, kWarn{225, 185, 90},
    kBad{225, 120, 110}, kYellow{230, 205, 30}, kButton{70, 70, 74}, kHover{95, 95, 102}, kPanel{40, 40, 43};

enum class Kind { NORMAL, PRIMARY, QUIET, SELECTED, ACTIVE, DANGER, DISABLED };
struct Button {
    int x0, y0, x1, y1;
    std::string id, label;
    Kind kind;
};
inline bool clickable(Kind k) { return k != Kind::DISABLED && k != Kind::ACTIVE; }
// Half-open hit test in panel pixels (y down).
inline bool hit(const Button &b, int x, int y) { return x >= b.x0 && x < b.x1 && y >= b.y0 && y < b.y1; }

bool font_init();

// Text size s: cap height 7*s px, line step 13*s px.
struct Canvas {
    std::vector<unsigned char> px = std::vector<unsigned char>(static_cast<size_t>(kTex) * kTex * 4);
    void fill(int x0, int y0, int x1, int y1, Col c, unsigned char a = 255);
    void fill_round(int x0, int y0, int x1, int y1, int r, Col c, unsigned char a = 255);
    void outline_round(int x0, int y0, int x1, int y1, int r, int t, Col edge, Col inner);
    static int width(const std::string &t, int s);
    void text(const std::string &t, int x, int y, int s, Col c, bool centre = true);
    // Word-wrapped [x0 (default margin), kTex - margin]; returns next y.
    int para(const std::string &t, int y, int s, Col c, int margin = 70, int x0 = -1);
    void button(const Button &b, bool hover);
};

// Writes opaque PNG; returns "" on success, else error.
std::string write_png(Canvas &c, const std::string &path);
