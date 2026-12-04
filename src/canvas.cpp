#include "canvas.h"

#include <cstddef>
#include <ft2build.h>
#include <string>
#include FT_FREETYPE_H
#include <png.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "common.h"

static FT_Face g_face;
bool font_init() {
    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib)) return false;
    for (const char *p : {"/usr/share/fonts/noto/NotoSans-Medium.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                          "/usr/share/fonts/TTF/DejaVuSans.ttf"})
        if (!FT_New_Face(lib, p, 0, &g_face)) return true;
    return false;
}
static void font_size(int s) { // FT_Set_Pixel_Sizes re-runs setup even if unchanged
    static int cur = 0;
    if (s != cur) {
        FT_Set_Pixel_Sizes(g_face, 0, 10 * s);
        cur = s;
    }
}
static int advance(uint32_t cp, int s) {
    static std::unordered_map<uint64_t, int> cache;
    auto [it, fresh] = cache.try_emplace(static_cast<uint64_t>(s) << 32 | cp, 0);
    if (fresh) {
        font_size(s);
        if (!FT_Load_Char(g_face, cp, FT_LOAD_DEFAULT)) it->second = static_cast<int>(g_face->glyph->advance.x >> 6);
    }
    return it->second;
}

void Canvas::fill(int x0, int y0, int x1, int y1, Col c, unsigned char a) {
    for (int y = std::max(y0, 0); y < std::min(y1, kTex); y++)
        for (int x = std::max(x0, 0); x < std::min(x1, kTex); x++) {
            unsigned char *p = &px[(static_cast<size_t>(y) * kTex + x) * 4];
            p[0] = c.r;
            p[1] = c.g;
            p[2] = c.b;
            p[3] = a;
        }
}

static double corner_dist(int p, int p0, int p1, double r) {
    const double mid = p + 0.5;
    if (mid < p0 + r) return p0 + r - mid;
    if (mid > p1 - r) return mid - (p1 - r);
    return 0.0;
}

static void blend_px(unsigned char *p, Col c, unsigned char a, double cov) {
    const int al = static_cast<int>(std::lround(cov * 255.0));
    const auto ca = static_cast<unsigned char>(std::lround(cov * a));
    if (p[3] == 0) {
        p[0] = c.r;
        p[1] = c.g;
        p[2] = c.b;
        p[3] = ca;
        return;
    }
    p[0] = static_cast<unsigned char>((p[0] * (255 - al) + c.r * al) / 255);
    p[1] = static_cast<unsigned char>((p[1] * (255 - al) + c.g * al) / 255);
    p[2] = static_cast<unsigned char>((p[2] * (255 - al) + c.b * al) / 255);
    p[3] = std::max(p[3], ca);
}

// Clamped as fill_round uses it.
static int round_radius(int x0, int y0, int x1, int y1, int r) {
    return std::clamp(r, 0, std::min(x1 - x0, y1 - y0) / 2);
}

// The four r x r corner squares of a rounded rect, anti-aliased; outside them corner_dist is 0 on one axis.
static void round_corners(std::vector<unsigned char> &px, int x0, int y0, int x1, int y1, int r, Col c,
                          unsigned char a) {
    const double rf = r;
    for (const int cy : {y0, y1 - r})
        for (int y = std::max(cy, 0); y < std::min(cy + r, kTex); y++) {
            const double dy = corner_dist(y, y0, y1, rf);
            for (const int cx : {x0, x1 - r})
                for (int x = std::max(cx, 0); x < std::min(cx + r, kTex); x++) {
                    const double d = std::hypot(corner_dist(x, x0, x1, rf), dy) - rf;
                    if (d < 0.5)
                        blend_px(&px[(static_cast<size_t>(y) * kTex + x) * 4], c, a, std::clamp(0.5 - d, 0.0, 1.0));
                }
        }
}

void Canvas::fill_round(int x0, int y0, int x1, int y1, int r, Col c, unsigned char a) {
    if (x0 >= x1 || y0 >= y1) return;
    r = round_radius(x0, y0, x1, y1, r);
    fill(x0, y0 + r, x1, y1 - r, c, a);
    fill(x0 + r, y0, x1 - r, y0 + r, c, a);
    fill(x0 + r, y1 - r, x1 - r, y1, c, a);
    if (r > 0) round_corners(px, x0, y0, x1, y1, r, c, a);
}

void Canvas::outline_round(int x0, int y0, int x1, int y1, int r, int t, Col edge, Col inner) {
    const int ix0 = x0 + t, iy0 = y0 + t, ix1 = x1 - t, iy1 = y1 - t, ir = std::max(0, r - t);
    const int ro = x0 < x1 && y0 < y1 ? round_radius(x0, y0, x1, y1, r) : 0;
    // The edge ring alone, when the inner shape covers the rest: its straight part is the outer one moved in by t.
    if (t > 0 && ix0 < ix1 && iy0 < iy1 && round_radius(ix0, iy0, ix1, iy1, ir) == std::max(0, ro - t)) {
        fill(x0 + ro, y0, x1 - ro, iy0, edge);
        fill(x0 + ro, iy1, x1 - ro, y1, edge);
        fill(x0, y0 + ro, ix0, y1 - ro, edge);
        fill(ix1, y0 + ro, x1, y1 - ro, edge);
        if (ro > 0) round_corners(px, x0, y0, x1, y1, ro, edge, 255);
    } else {
        fill_round(x0, y0, x1, y1, r, edge);
    }
    fill_round(ix0, iy0, ix1, iy1, ir, inner);
}

int Canvas::width(const std::string &t, int s) {
    int w = 0;
    for (size_t i = 0; i < t.size();) w += advance(next_cp(t, i), s);
    return w;
}

void Canvas::text(const std::string &t, int x, int y, int s, Col c, bool centre) {
    if (centre) x -= width(t, s) / 2;
    font_size(s);
    for (size_t i = 0; i < t.size();) {
        if (FT_Load_Char(g_face, next_cp(t, i), FT_LOAD_RENDER)) continue;
        FT_GlyphSlot g = g_face->glyph;
        for (int r = 0; r < static_cast<int>(g->bitmap.rows); r++)
            for (int k = 0; k < static_cast<int>(g->bitmap.width); k++) {
                int px_ = x + g->bitmap_left + k, py = y + 7 * s - g->bitmap_top + r,
                    a = g->bitmap.buffer[r * g->bitmap.pitch + k];
                if (!a || px_ < 0 || py < 0 || px_ >= kTex || py >= kTex) continue;
                unsigned char *p = &px[(static_cast<size_t>(py) * kTex + px_) * 4];
                p[0] = static_cast<unsigned char>((p[0] * (255 - a) + c.r * a) / 255);
                p[1] = static_cast<unsigned char>((p[1] * (255 - a) + c.g * a) / 255);
                p[2] = static_cast<unsigned char>((p[2] * (255 - a) + c.b * a) / 255);
                p[3] = std::max(p[3], static_cast<unsigned char>(a));
            }
        x += static_cast<int>(g->advance.x >> 6);
    }
}

int Canvas::para(const std::string &t, int y, int s, Col c, int margin, int x0) {
    if (x0 < 0) x0 = margin;
    std::string line, word;
    int lw = 0;
    auto flush = [&] {
        text(line, x0, y, s, c, false);
        y += 13 * s;
        line.clear();
        lw = 0;
    };
    for (size_t i = 0; i <= t.size(); i++) {
        if (i < t.size() && t[i] != ' ' && t[i] != '\n') {
            word += t[i];
            continue;
        }
        int ww = width(word, s), sp = line.empty() ? 0 : width(" ", s);
        if (!line.empty() && lw + sp + ww > kTex - margin - x0) {
            flush();
            sp = 0;
        }
        if (!word.empty()) {
            line += (line.empty() ? "" : " ") + word;
            lw += sp + ww;
        }
        word.clear();
        if (i < t.size() && t[i] == '\n') flush();
    }
    if (!line.empty()) flush();
    return y;
}

void Canvas::button(const Button &b, bool hover) {
    const Col dark{26, 26, 28};
    const int w = b.x1 - b.x0, h = b.y1 - b.y0;
    const int r = (w == h && w <= 56) ? w / 2 : 12;
    Col tc = kText;
    switch (b.kind) {
    case Kind::PRIMARY:
        fill_round(b.x0, b.y0, b.x1, b.y1, r, hover ? Col{250, 228, 80} : kYellow);
        tc = dark;
        break;
    case Kind::SELECTED:
        fill_round(b.x0, b.y0, b.x1, b.y1, r, {212, 214, 220});
        tc = dark;
        break;
    case Kind::NORMAL: fill_round(b.x0, b.y0, b.x1, b.y1, r, hover ? kHover : kButton); break;
    case Kind::ACTIVE:
        outline_round(b.x0, b.y0, b.x1, b.y1, r, 2, kGood, {44, 72, 50});
        tc = kGood;
        break;
    case Kind::QUIET:
        if (hover) fill_round(b.x0, b.y0, b.x1, b.y1, r, {80, 82, 90});
        else outline_round(b.x0, b.y0, b.x1, b.y1, r, 2, {76, 78, 86}, {48, 49, 54});
        break;
    case Kind::DANGER:
        if (hover) {
            fill_round(b.x0, b.y0, b.x1, b.y1, r, {140, 62, 58});
        } else {
            outline_round(b.x0, b.y0, b.x1, b.y1, r, 2, kBad, {58, 40, 40});
            tc = kBad;
        }
        break;
    case Kind::DISABLED:
        outline_round(b.x0, b.y0, b.x1, b.y1, r, 2, {58, 58, 62}, {44, 44, 48});
        tc = {100, 100, 106};
        break;
    }
    text(b.label, (b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2 - 11, 3, tc);
}

std::string write_png(Canvas &c, const std::string &path) {
    for (size_t i = 3; i < c.px.size(); i += 4) c.px[i] = 255;
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    img.width = img.height = kTex;
    img.format = PNG_FORMAT_RGBA;
    if (png_image_write_to_file(&img, path.c_str(), 0, c.px.data(), kTex * 4, nullptr)) return "";
    return img.message[0] ? img.message : "unknown error";
}
