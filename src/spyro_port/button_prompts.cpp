// [spyro port] Button prompts (button_prompts.h).
#include "spyro_port/button_prompts.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <tuple>
#include <vector>

#include <SDL3/SDL_filesystem.h>

#include "Renderware/rt2d/Rt2d.h"
#include "Renderware/rt2d/Rt2dTypes.h"
#include "Renderware/rwcore/RwRaster.h"
#include "Renderware/rwcore/RwSList.h"
#include "Renderware/rwcore/RwTexture.h"
#include "k2000/graphical/ui/CManager2d.h"
#include "k2000/misc/Engine.h"
#include "platform/config.h"
#include "platform/gfx/png.h"
#include "platform/log.h"

namespace spyro_port::buttons {
namespace {

constexpr int kFirstCode = 0xe800;
constexpr int kButtons = 0x18;  // 0..0x17: the sticks, the d-pad, the face buttons, the shoulders, start, select, L3, R3

// The Xbox pictures, in the order of the recomp's icons.bin.
enum Icon {
    kA, kB, kX, kY, kLB, kRB, kLT, kRT, kStart, kBack, kLS, kRS,
    kDUp, kDDown, kDLeft, kDRight, kLUp, kLDown, kLLeft, kLRight, kRUp, kRDown, kRLeft, kRRight, kIconCount
};
// PS3PadDevice's button number -> the Xbox picture (cross = A, square = X, circle = B, triangle = Y, L1 = LB, L2 = LT,
// R1 = RB, R2 = RT, start = Start, select = Back, L3 / R3 = the sticks pressed).
constexpr Icon kIconOfButton[kButtons] = {kLUp, kLDown, kLLeft, kLRight, kDUp, kDDown, kDLeft, kDRight,
                                          kRUp, kRDown, kRLeft, kRRight, kA,     kX,     kB,     kY,
                                          kLB,  kLT,    kRB,    kRT,    kStart, kBack,  kLS,    kRS};

// A picture: straight alpha, 0..1 floats, rows top first.
struct Picture {
    int w = 0, h = 0;
    std::vector<float> px;  // RGBA
    float* At(int x, int y) { return &px[(static_cast<size_t>(y) * w + x) * 4]; }
    const float* At(int x, int y) const { return &px[(static_cast<size_t>(y) * w + x) * 4]; }
};
Picture MakePicture(int w, int h) {
    Picture p;
    p.w = w;
    p.h = h;
    p.px.assign(static_cast<size_t>(w) * h * 4, 0.0f);
    return p;
}

// A kept font page: its pixels as loaded, and what the GPU copy shows now.
struct Page {
    int w = 0, h = 0;
    std::vector<uint8_t> original;  // RGBA
    std::vector<uint8_t> current;
    int shown = 0;  // what its button glyphs show: 0 the PS3's own, 1 the 360's pictures, 2 the look-alikes
};
// A button glyph on a page (pixels, x1 / y1 excluded).
struct GlyphRect {
    RwRaster* raster;
    int x0, y0, x1, y1;
    int button;
    bool pressed;
    bool operator<(const GlyphRect& o) const {
        return std::tie(raster, x0, y0, x1, y1) < std::tie(o.raster, o.x0, o.y0, o.x1, o.y1);
    }
};

std::mutex g_mutex;
std::map<RwRaster*, Page> g_pages;
// The Xbox-style pictures: the 360's own (the file made from the player's 360 game; with the pressed ones when it has
// them, g_xboxCells: whole font cells, drawn without a margin) and the look-alikes drawn here ("Claude").
bool g_xboxTried = false, g_haveXbox = false, g_xboxCells = false;
std::array<Picture, kIconCount> g_xbox, g_xboxPressed;
bool g_claudeReady = false;
std::array<Picture, kIconCount> g_claude;
const char* const kShownNames[3] = {"PS3", "Xbox 360", "Claude"};

// ---- the look-alikes ------------------------------------------------------------------------------------------------
struct Color {
    float r, g, b, a;
};
Color Mix(const Color& a, const Color& b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}
Color Scale(const Color& c, float k) {
    return {std::min(1.0f, c.r * k), std::min(1.0f, c.g * k), std::min(1.0f, c.b * k), c.a};
}
struct V2 {
    float x, y;
};
float Length(float x, float y) { return std::sqrt(x * x + y * y); }
float SdCircle(V2 p, V2 c, float r) { return Length(p.x - c.x, p.y - c.y) - r; }
float SdEllipse(V2 p, V2 c, float rx, float ry) {  // (approximate: scaled circle)
    const float k = std::min(rx, ry);
    return Length((p.x - c.x) / rx, (p.y - c.y) / ry) * k - k;
}
float SdRoundRect(V2 p, V2 c, float hx, float hy, float r) {
    const float qx = std::fabs(p.x - c.x) - hx + r, qy = std::fabs(p.y - c.y) - hy + r;
    return Length(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
}
float SdSegment(V2 p, V2 a, V2 b) {
    const float px = p.x - a.x, py = p.y - a.y, bx = b.x - a.x, by = b.y - a.y;
    const float h = std::clamp((px * bx + py * by) / std::max(1e-6f, bx * bx + by * by), 0.0f, 1.0f);
    return Length(px - bx * h, py - by * h);
}
// A convex polygon (clockwise or not): the largest signed distance to its edges' lines.
float SdConvex(V2 p, const std::vector<V2>& poly) {
    float area = 0.0f;
    for (size_t i = 0; i < poly.size(); ++i) {
        const V2 a = poly[i], b = poly[(i + 1) % poly.size()];
        area += a.x * b.y - b.x * a.y;
    }
    const float s = area > 0 ? 1.0f : -1.0f;
    float d = -1e9f;
    for (size_t i = 0; i < poly.size(); ++i) {
        const V2 a = poly[i], b = poly[(i + 1) % poly.size()];
        const float ex = b.x - a.x, ey = b.y - a.y, l = std::max(1e-6f, Length(ex, ey));
        d = std::max(d, s * ((p.x - a.x) * ey - (p.y - a.y) * ex) / l);
    }
    return d;
}

// Paints `color(x, y)` where sdf(x, y) < 0, anti-aliased over one pixel, over what is there.
template <class Sdf, class Paint>
void Fill(Picture& pic, Sdf sdf, Paint paint) {
    for (int y = 0; y < pic.h; ++y) {
        for (int x = 0; x < pic.w; ++x) {
            const V2 p{x + 0.5f, y + 0.5f};
            const float cover = std::clamp(0.5f - sdf(p), 0.0f, 1.0f);
            if (cover <= 0.0f) continue;
            const Color c = paint(p);
            const float sa = c.a * cover;
            float* d = pic.At(x, y);
            const float oa = sa + d[3] * (1.0f - sa);
            if (oa <= 0.0f) continue;
            d[0] = (c.r * sa + d[0] * d[3] * (1.0f - sa)) / oa;
            d[1] = (c.g * sa + d[1] * d[3] * (1.0f - sa)) / oa;
            d[2] = (c.b * sa + d[2] * d[3] * (1.0f - sa)) / oa;
            d[3] = oa;
        }
    }
}
template <class Sdf>
void FillSolid(Picture& pic, Sdf sdf, Color c) {
    Fill(pic, sdf, [c](V2) { return c; });
}
// A vertical gradient from `top` at y0 to `bottom` at y1.
template <class Sdf>
void FillGradient(Picture& pic, Sdf sdf, Color top, Color bottom, float y0, float y1) {
    Fill(pic, sdf, [=](V2 p) { return Mix(top, bottom, std::clamp((p.y - y0) / (y1 - y0), 0.0f, 1.0f)); });
}

// The letters the pictures need, as strokes in a box (x 0..1, y 0..1 top to bottom).
using Stroke = std::vector<V2>;
const std::vector<Stroke>& Letter(char c) {
    static const std::map<char, std::vector<Stroke>> kLetters = {
        {'A', {{{0, 1}, {0.5f, 0}, {1, 1}}, {{0.2f, 0.64f}, {0.8f, 0.64f}}}},
        {'B',
         {{{0.08f, 0}, {0.08f, 1}},
          {{0.08f, 0}, {0.6f, 0}, {0.8f, 0.09f}, {0.86f, 0.24f}, {0.8f, 0.39f}, {0.6f, 0.48f}, {0.08f, 0.48f}},
          {{0.6f, 0.48f}, {0.84f, 0.57f}, {0.92f, 0.74f}, {0.84f, 0.91f}, {0.62f, 1}, {0.08f, 1}}}},
        {'X', {{{0, 0}, {1, 1}}, {{1, 0}, {0, 1}}}},
        {'Y', {{{0, 0}, {0.5f, 0.5f}, {1, 0}}, {{0.5f, 0.5f}, {0.5f, 1}}}},
        {'L', {{{0.1f, 0}, {0.1f, 1}, {0.9f, 1}}}},
        {'R',
         {{{0.08f, 1}, {0.08f, 0}, {0.6f, 0}, {0.84f, 0.1f}, {0.9f, 0.26f}, {0.84f, 0.42f}, {0.6f, 0.52f}, {0.08f, 0.52f}},
          {{0.5f, 0.52f}, {0.92f, 1}}}},
        {'S',
         {{{0.9f, 0.14f}, {0.72f, 0.01f}, {0.3f, 0.01f}, {0.1f, 0.12f}, {0.08f, 0.3f}, {0.22f, 0.44f}, {0.78f, 0.56f},
           {0.92f, 0.7f}, {0.9f, 0.88f}, {0.7f, 0.99f}, {0.28f, 0.99f}, {0.08f, 0.86f}}}},
        {'T', {{{0, 0}, {1, 0}}, {{0.5f, 0}, {0.5f, 1}}}},
    };
    static const std::vector<Stroke> kNone;
    const auto it = kLetters.find(c);
    return it == kLetters.end() ? kNone : it->second;
}
// Text centred on (cx, cy), `height` tall: an outline `outline` wide in `edge` first, then the strokes in `color`.
void Text(Picture& pic, const char* s, float cx, float cy, float height, Color color, Color edge, float outline) {
    const float lw = 0.68f * height, gap = 0.2f * height, thick = 0.17f * height;
    const int n = static_cast<int>(std::strlen(s));
    const float total = n * lw + (n - 1) * gap;
    std::vector<std::pair<V2, V2>> segments;
    for (int i = 0; i < n; ++i) {
        const float x0 = cx - total / 2 + i * (lw + gap), y0 = cy - height / 2;
        for (const Stroke& stroke : Letter(s[i])) {
            for (size_t k = 0; k + 1 < stroke.size(); ++k) {
                segments.push_back({{x0 + stroke[k].x * lw, y0 + stroke[k].y * height},
                                    {x0 + stroke[k + 1].x * lw, y0 + stroke[k + 1].y * height}});
            }
        }
    }
    auto distance = [&segments](V2 p) {
        float d = 1e9f;
        for (const auto& seg : segments) d = std::min(d, SdSegment(p, seg.first, seg.second));
        return d;
    };
    if (outline > 0) FillSolid(pic, [&](V2 p) { return distance(p) - thick / 2 - outline; }, edge);
    FillSolid(pic, [&](V2 p) { return distance(p) - thick / 2; }, color);
}
// A filled arrow head (a triangle) pointing along (dx, dy) with its centre at c.
std::vector<V2> Arrow(V2 c, float dx, float dy, float size) {
    const float px = -dy, py = dx;
    return {{c.x + dx * size * 0.6f, c.y + dy * size * 0.6f},
            {c.x - dx * size * 0.4f + px * size * 0.55f, c.y - dy * size * 0.4f + py * size * 0.55f},
            {c.x - dx * size * 0.4f - px * size * 0.55f, c.y - dy * size * 0.4f - py * size * 0.55f}};
}

const Color kBlack{0.05f, 0.05f, 0.06f, 1};
const Color kWhite{0.97f, 0.97f, 0.97f, 1};
const Color kLightTop{0.92f, 0.94f, 0.97f, 1}, kLightBottom{0.62f, 0.67f, 0.75f, 1}, kLightRim{0.28f, 0.31f, 0.36f, 1};
const Color kDarkText{0.22f, 0.27f, 0.36f, 1};

Picture FaceButton(char letter, Color body) {
    Picture pic = MakePicture(192, 192);
    const V2 c{96, 96};
    FillSolid(pic, [&](V2 p) { return SdCircle(p, c, 88); }, kBlack);
    Fill(pic, [&](V2 p) { return SdCircle(p, c, 80); }, [&](V2 p) {
        const float t = std::clamp((p.y - 16) / 160, 0.0f, 1.0f);
        const float edge = std::clamp(Length(p.x - c.x, p.y - c.y) / 80, 0.0f, 1.0f);
        return Scale(Mix(Scale(body, 1.35f), Scale(body, 0.62f), t), 1.0f - 0.25f * edge * edge);
    });
    Fill(pic, [&](V2 p) { return SdEllipse(p, {96, 58}, 58, 34); },
         [&](V2 p) { return Color{1, 1, 1, 0.5f * std::clamp(1.0f - (p.y - 26) / 64, 0.0f, 1.0f)}; });
    Text(pic, std::string(1, letter).c_str(), 96, 100, 84, Mix(kWhite, Scale(body, 1.4f), 0.18f), {0, 0, 0, 0.45f}, 6);
    return pic;
}
Picture Bumper(const char* text) {
    Picture pic = MakePicture(240, 120);
    FillSolid(pic, [](V2 p) { return SdRoundRect(p, {120, 60}, 114, 52, 34); }, kLightRim);
    FillGradient(pic, [](V2 p) { return SdRoundRect(p, {120, 60}, 108, 46, 30); }, kLightTop, kLightBottom, 14, 106);
    Fill(pic, [](V2 p) { return SdRoundRect(p, {120, 38}, 96, 18, 16); },
         [](V2) { return Color{1, 1, 1, 0.35f}; });
    Text(pic, text, 120, 62, 50, kDarkText, {0, 0, 0, 0}, 0);
    return pic;
}
Picture Trigger(const char* text) {
    Picture pic = MakePicture(144, 160);
    auto shape = [](V2 p, float grow) {
        // A rounded block, wider and rounder at the top (the trigger's front).
        const float top = SdEllipse(p, {72, 52}, 60 + grow, 44 + grow);
        const float body = SdRoundRect(p, {72, 96}, 54 + grow, 56 + grow, 16 + grow);
        return std::min(top, body);
    };
    FillSolid(pic, [&](V2 p) { return shape(p, 6); }, kLightRim);
    FillGradient(pic, [&](V2 p) { return shape(p, 0); }, kLightTop, kLightBottom, 10, 150);
    Fill(pic, [](V2 p) { return SdEllipse(p, {72, 44}, 44, 22); }, [](V2) { return Color{1, 1, 1, 0.35f}; });
    Text(pic, text, 72, 92, 44, kDarkText, {0, 0, 0, 0}, 0);
    return pic;
}
Picture StartBack(bool start) {
    Picture pic = MakePicture(176, 124);
    FillSolid(pic, [](V2 p) { return SdRoundRect(p, {88, 62}, 84, 58, 58); }, kLightRim);
    FillGradient(pic, [](V2 p) { return SdRoundRect(p, {88, 62}, 78, 52, 52); }, kLightTop, kLightBottom, 10, 114);
    const std::vector<V2> tri = Arrow({88, 62}, start ? 1.0f : -1.0f, 0.0f, 64);
    FillSolid(pic, [&](V2 p) { return SdConvex(p, tri); }, {0.34f, 0.38f, 0.46f, 1});
    return pic;
}
// A thumbstick seen from the front-top: its cap with the text, `arrow` (0: none; else the direction) in yellow.
Picture Stick(const char* text, float ax, float ay, bool pressed) {
    Picture pic = MakePicture(192, 192);
    const V2 cap{96, pressed ? 92.0f : 84.0f};
    FillSolid(pic, [](V2 p) { return SdEllipse(p, {96, 150}, 64, 26); }, {0, 0, 0, 0.45f});
    FillSolid(pic, [](V2 p) { return SdRoundRect(p, {96, 128}, 26, 30, 10); }, {0.12f, 0.12f, 0.13f, 1});
    FillSolid(pic, [&](V2 p) { return SdCircle(p, cap, 70); }, kBlack);
    FillGradient(pic, [&](V2 p) { return SdCircle(p, cap, 64); }, {0.42f, 0.43f, 0.46f, 1}, {0.10f, 0.10f, 0.11f, 1},
                 cap.y - 64, cap.y + 64);
    FillSolid(pic, [&](V2 p) { return std::fabs(SdCircle(p, cap, 50)) - 3; }, {1, 1, 1, 0.16f});
    Text(pic, text, cap.x, cap.y + 2, 46, kWhite, {0, 0, 0, 0.5f}, 4);
    if (ax != 0.0f || ay != 0.0f) {
        const std::vector<V2> tri = Arrow({cap.x + ax * 70, cap.y + ay * 70}, ax, ay, 46);
        FillSolid(pic, [&](V2 p) { return SdConvex(p, tri) - 5; }, kBlack);
        FillSolid(pic, [&](V2 p) { return SdConvex(p, tri); }, {1.0f, 0.84f, 0.18f, 1});
    }
    return pic;
}
Picture DPad(float ax, float ay) {
    Picture pic = MakePicture(176, 176);
    const V2 c{88, 88};
    auto cross = [&](V2 p, float grow) {
        return std::min(SdRoundRect(p, c, 26 + grow, 76 + grow, 10 + grow), SdRoundRect(p, c, 76 + grow, 26 + grow, 10 + grow));
    };
    FillSolid(pic, [&](V2 p) { return cross(p, 6); }, kBlack);
    FillGradient(pic, [&](V2 p) { return cross(p, 0); }, {0.46f, 0.47f, 0.50f, 1}, {0.14f, 0.14f, 0.15f, 1}, 12, 164);
    FillSolid(pic, [&](V2 p) { return SdCircle(p, c, 14); }, {0, 0, 0, 0.35f});
    const std::vector<V2> tri = Arrow({c.x + ax * 52, c.y + ay * 52}, ax, ay, 34);
    FillSolid(pic, [&](V2 p) { return SdConvex(p, tri); }, kWhite);
    return pic;
}

// The picture without its empty border (a margin of 2 pixels kept).
Picture Trim(const Picture& in) {
    int x0 = in.w, y0 = in.h, x1 = -1, y1 = -1;
    for (int y = 0; y < in.h; ++y) {
        for (int x = 0; x < in.w; ++x) {
            if (in.At(x, y)[3] <= 0.004f) continue;
            x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
        }
    }
    if (x1 < 0) return in;
    x0 = std::max(0, x0 - 2), y0 = std::max(0, y0 - 2), x1 = std::min(in.w - 1, x1 + 2), y1 = std::min(in.h - 1, y1 + 2);
    Picture out = MakePicture(x1 - x0 + 1, y1 - y0 + 1);
    for (int y = 0; y < out.h; ++y) std::memcpy(out.At(0, y), in.At(x0, y0 + y), sizeof(float) * 4 * out.w);
    return out;
}

Picture LookAlike(int icon) {
    const Color green{0.26f, 0.72f, 0.18f, 1}, red{0.86f, 0.14f, 0.12f, 1}, blue{0.14f, 0.40f, 0.92f, 1},
        yellow{0.96f, 0.74f, 0.08f, 1};
    switch (icon) {
        case kA: return FaceButton('A', green);
        case kB: return FaceButton('B', red);
        case kX: return FaceButton('X', blue);
        case kY: return FaceButton('Y', yellow);
        case kLB: return Bumper("LB");
        case kRB: return Bumper("RB");
        case kLT: return Trigger("LT");
        case kRT: return Trigger("RT");
        case kStart: return StartBack(true);
        case kBack: return StartBack(false);
        case kLS: return Stick("LS", 0, 0, true);
        case kRS: return Stick("RS", 0, 0, true);
        case kDUp: return DPad(0, -1);
        case kDDown: return DPad(0, 1);
        case kDLeft: return DPad(-1, 0);
        case kDRight: return DPad(1, 0);
        case kLUp: return Stick("LS", 0, -1, false);
        case kLDown: return Stick("LS", 0, 1, false);
        case kLLeft: return Stick("LS", -1, 0, false);
        case kLRight: return Stick("LS", 1, 0, false);
        case kRUp: return Stick("RS", 0, -1, false);
        case kRDown: return Stick("RS", 0, 1, false);
        case kRLeft: return Stick("RS", -1, 0, false);
        default: return Stick("RS", 1, 0, false);
    }
}

// ---- the 360's own pictures (the player's file) ---------------------------------------------------------------------
// env DOTD_XBOX_ICONS, else xbox360_icons.bin next to dotd.ini (without one, next to dotd.exe).
std::string IconsFilePath() {
    if (const char* env = std::getenv("DOTD_XBOX_ICONS"); env != nullptr && *env != 0) return env;
    const std::string& ini = dotd::platform::ConfigIniPath();
    std::filesystem::path dir;  // (paths in the command line's code page, as the rest of dotd's; SDL's are UTF-8)
    if (!ini.empty()) dir = std::filesystem::path(ini).parent_path();
    else if (const char* base = SDL_GetBasePath(); base != nullptr) dir = std::filesystem::u8path(base);
    try {
        return (dir / "xbox360_icons.bin").string();
    } catch (const std::exception&) {  // (a folder name the code page cannot write)
        return "xbox360_icons.bin";
    }
}

// The 360 game's button numbers in its fonts (xbox360_icons.cpp) -> the picture each one is.
constexpr Icon kIconOf360Button[kIconCount] = {kLUp,   kLDown, kLLeft, kLRight, kDUp, kDDown, kDLeft, kDRight,
                                               kRUp,   kRDown, kRLeft, kRRight, kStart, kBack, kLS,  kRS,
                                               kA,     kB,     kX,     kY,      kLT,    kRT,   kLB,  kRB};

// The 360's pictures: "SIC2" (made from the player's 360 game by the launcher, xbox360_icons.cpp: the font's 48 button
// cells, the pressed ones included) or "SICN" (the 360 recomp's ui_cache/icons.bin: width, height, 24 rectangles in
// Icon order, the atlas). Both: u32 little-endian words, u16 x, y, w, h rectangles, an RGBA atlas.
bool LoadIconsFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    uint32_t head[3] = {};
    in.read(reinterpret_cast<char*>(head), sizeof head);
    const bool cells = head[0] == 0x32434953u;
    if (!in || (!cells && head[0] != 0x4E434953u) || head[1] == 0 || head[2] == 0 || head[1] > 4096 || head[2] > 4096) {
        DOTD_LOG("[spyro port] button prompts: %s is not an icons file", path.c_str());
        return false;
    }
    uint32_t count = kIconCount;
    if (cells) in.read(reinterpret_cast<char*>(&count), sizeof count);
    if (!in || count != (cells ? 2u : 1u) * kIconCount) {
        DOTD_LOG("[spyro port] button prompts: %s has %u pictures", path.c_str(), count);
        return false;
    }
    std::vector<uint16_t> rects(static_cast<size_t>(count) * 4);
    in.read(reinterpret_cast<char*>(rects.data()), static_cast<std::streamsize>(rects.size() * 2));
    std::vector<uint8_t> atlas(static_cast<size_t>(head[1]) * head[2] * 4);
    in.read(reinterpret_cast<char*>(atlas.data()), static_cast<std::streamsize>(atlas.size()));
    if (!in) {
        DOTD_LOG("[spyro port] button prompts: %s is short", path.c_str());
        return false;
    }
    std::array<Picture, kIconCount> normal, pressed;
    for (uint32_t i = 0; i < count; ++i) {
        const int x = rects[i * 4], y = rects[i * 4 + 1], w = rects[i * 4 + 2], h = rects[i * 4 + 3];
        if (w == 0 || h == 0 || x + w > static_cast<int>(head[1]) || y + h > static_cast<int>(head[2])) return false;
        Picture pic = MakePicture(w, h);
        for (int py = 0; py < h; ++py) {
            for (int pxl = 0; pxl < w; ++pxl) {
                const uint8_t* s = &atlas[(static_cast<size_t>(y + py) * head[1] + x + pxl) * 4];
                float* d = pic.At(pxl, py);
                for (int k = 0; k < 4; ++k) d[k] = s[k] / 255.0f;
            }
        }
        if (!cells) normal[i] = std::move(pic);
        else ((i & 1) != 0 ? pressed : normal)[kIconOf360Button[i / 2]] = std::move(pic);
    }
    g_xbox = std::move(normal);
    g_xboxPressed = std::move(pressed);
    g_xboxCells = cells;
    return true;
}

void EnsureXbox() {
    if (g_xboxTried) return;
    g_xboxTried = true;
    const std::string path = IconsFilePath();
    g_haveXbox = LoadIconsFile(path);
    if (g_haveXbox) DOTD_LOG("[spyro port] button prompts: Xbox 360 pictures from %s", path.c_str());
    else DOTD_LOG("[spyro port] button prompts: no Xbox 360 pictures (%s); Xbox 360 shows the Claude ones", path.c_str());
}

void EnsureClaude() {
    if (g_claudeReady) return;
    g_claudeReady = true;
    for (int i = 0; i < kIconCount; ++i) g_claude[i] = Trim(LookAlike(i));
}

// What the button glyphs show (g_mutex held): 0 PS3, 1 Xbox 360, 2 Claude (Xbox 360 without its pictures: Claude).
int ShownLocked() {
    const int setting = dotd::platform::GetConfig().buttonPrompts;
    if (setting == 1) {
        EnsureXbox();
        return g_haveXbox ? 1 : 2;
    }
    return setting == 2 ? 2 : 0;
}

// ---- the pages ------------------------------------------------------------------------------------------------------
// A bilinear sample (premultiplied) of the picture at (x, y) in its pixels.
void Sample(const Picture& pic, float x, float y, float out[4]) {
    x -= 0.5f, y -= 0.5f;
    const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
    const float fx = x - x0, fy = y - y0;
    out[0] = out[1] = out[2] = out[3] = 0;
    for (int k = 0; k < 4; ++k) {
        const int sx = x0 + (k & 1), sy = y0 + (k >> 1);
        if (sx < 0 || sy < 0 || sx >= pic.w || sy >= pic.h) continue;
        const float w = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
        const float* s = pic.At(sx, sy);
        out[0] += s[0] * s[3] * w, out[1] += s[1] * s[3] * w, out[2] += s[2] * s[3] * w, out[3] += s[3] * w;
    }
}

// The glyph's rectangle cleared and the picture drawn in it, fitted and centred (pressedLook: smaller, lower, darker,
// for the pressed glyph of a picture that has no pressed one of its own).
void DrawInto(std::vector<uint8_t>& page, int pageW, const GlyphRect& g, const Picture& pic, bool pressedLook, float margin) {
    const int cw = g.x1 - g.x0, ch = g.y1 - g.y0;
    if (cw <= 2 || ch <= 2 || pic.w == 0) return;
    float scale = std::min(cw * (1 - 2 * margin) / pic.w, ch * (1 - 2 * margin) / pic.h);
    float shiftY = 0.0f, shade = 1.0f;
    if (pressedLook) {
        scale *= 0.9f;
        shiftY = ch * 0.04f;
        shade = 0.82f;
    }
    const float ox = g.x0 + (cw - pic.w * scale) / 2, oy = g.y0 + (ch - pic.h * scale) / 2 + shiftY;
    std::vector<float> cell(static_cast<size_t>(cw) * ch * 4, 0.0f);  // premultiplied
    constexpr int kSub = 4;
    for (int y = 0; y < ch; ++y) {
        for (int x = 0; x < cw; ++x) {
            float acc[4] = {0, 0, 0, 0};
            for (int sy = 0; sy < kSub; ++sy) {
                for (int sx = 0; sx < kSub; ++sx) {
                    const float px = (g.x0 + x + (sx + 0.5f) / kSub - ox) / scale;
                    const float py = (g.y0 + y + (sy + 0.5f) / kSub - oy) / scale;
                    float s[4];
                    Sample(pic, px, py, s);
                    for (int k = 0; k < 4; ++k) acc[k] += s[k];
                }
            }
            float* d = &cell[(static_cast<size_t>(y) * cw + x) * 4];
            for (int k = 0; k < 4; ++k) d[k] = acc[k] / (kSub * kSub);
        }
    }
    // Straight alpha back; the empty pixels take the colour of a covered neighbour (two passes), so the filtering and
    // the GPU compression bring no dark fringe in.
    std::vector<float> rgb(static_cast<size_t>(cw) * ch * 3, 0.0f);
    std::vector<uint8_t> known(static_cast<size_t>(cw) * ch, 0);
    for (int i = 0; i < cw * ch; ++i) {
        const float a = cell[i * 4 + 3];
        if (a > 0.002f) {
            for (int k = 0; k < 3; ++k) rgb[i * 3 + k] = std::min(1.0f, cell[i * 4 + k] / a * shade);
            known[i] = 1;
        }
    }
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<uint8_t> next = known;
        for (int y = 0; y < ch; ++y) {
            for (int x = 0; x < cw; ++x) {
                const int i = y * cw + x;
                if (known[i]) continue;
                float sum[3] = {0, 0, 0};
                int n = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx, ny = y + dy;
                        if (nx < 0 || ny < 0 || nx >= cw || ny >= ch || !known[ny * cw + nx]) continue;
                        for (int k = 0; k < 3; ++k) sum[k] += rgb[(ny * cw + nx) * 3 + k];
                        ++n;
                    }
                }
                if (n == 0) continue;
                for (int k = 0; k < 3; ++k) rgb[i * 3 + k] = sum[k] / n;
                next[i] = 1;
            }
        }
        known.swap(next);
    }
    for (int y = 0; y < ch; ++y) {
        for (int x = 0; x < cw; ++x) {
            const int i = y * cw + x;
            uint8_t* d = &page[(static_cast<size_t>(g.y0 + y) * pageW + g.x0 + x) * 4];
            for (int k = 0; k < 3; ++k) d[k] = static_cast<uint8_t>(std::lround(rgb[i * 3 + k] * 255.0f));
            d[3] = static_cast<uint8_t>(std::lround(std::clamp(cell[i * 4 + 3], 0.0f, 1.0f) * 255.0f));
        }
    }
}

// The fonts the manager has now (the ten level fonts and the localised one).
std::vector<Rt2dFont*> Fonts(CManager2d* manager) {
    std::vector<Rt2dFont*> fonts;
    if (manager == nullptr) return fonts;
    for (Rt2dFont* f : manager->m_apFonts) {
        if (f != nullptr) fonts.push_back(f);
    }
    if (manager->m_pLocalizedFont != nullptr) fonts.push_back(manager->m_pLocalizedFont);
    return fonts;
}

// The button glyphs of those fonts that are on kept pages (g_mutex held).
std::vector<GlyphRect> Collect(CManager2d* manager) {
    std::set<GlyphRect> found;
    for (Rt2dFont* font : Fonts(manager)) {
        if (font->charMap == nullptr) continue;
        const auto* rects = static_cast<const rt2dCharRect*>(_rwSListGetArray(font->charMap));
        if (rects == nullptr) continue;
        for (int code = kFirstCode; code < kFirstCode + 2 * kButtons; ++code) {
            const RwInt32 index = _rt2dFontCharIndex(font, code);
            if (index < 0 || index >= font->charCount) continue;
            const rt2dCharRect& r = rects[index];
            if (r.tex == nullptr || r.tex->raster == nullptr) continue;
            const auto page = g_pages.find(r.tex->raster);
            if (page == g_pages.end()) continue;
            const int w = page->second.w, h = page->second.h;
            int x0 = static_cast<int>(std::lround(std::min(r.uv[0].x, r.uv[1].x) * w));
            int x1 = static_cast<int>(std::lround(std::max(r.uv[0].x, r.uv[1].x) * w));
            int y0 = static_cast<int>(std::lround(std::min(r.uv[0].y, r.uv[1].y) * h));
            int y1 = static_cast<int>(std::lround(std::max(r.uv[0].y, r.uv[1].y) * h));
            x0 = std::clamp(x0, 0, w), x1 = std::clamp(x1, 0, w), y0 = std::clamp(y0, 0, h), y1 = std::clamp(y1, 0, h);
            if (x1 - x0 < 4 || y1 - y0 < 4) continue;
            found.insert({r.tex->raster, x0, y0, x1, y1, (code - kFirstCode) / 2, ((code - kFirstCode) & 1) != 0});
        }
    }
    return {found.begin(), found.end()};
}

// Every kept page with button glyphs shown with the pictures of the setting (g_mutex held). force: send it again even
// when it already shows them (a page just loaded).
void ApplyLocked(CManager2d* manager, bool force) {
    const int shown = ShownLocked();
    if (shown == 2) EnsureClaude();
    const std::vector<GlyphRect> glyphs = Collect(manager);
    std::set<RwRaster*> rasters;
    for (const GlyphRect& g : glyphs) rasters.insert(g.raster);
    int sent = 0;
    for (RwRaster* raster : rasters) {
        Page& page = g_pages[raster];
        if (!force && page.shown == shown) continue;
        page.current = page.original;
        for (const GlyphRect& g : glyphs) {
            if (g.raster != raster || shown == 0) continue;
            const Icon icon = kIconOfButton[g.button];
            if (shown == 2) DrawInto(page.current, page.w, g, g_claude[icon], g.pressed, 0.04f);
            else if (g.pressed && g_xboxPressed[icon].w > 0) DrawInto(page.current, page.w, g, g_xboxPressed[icon], false, 0.0f);
            else DrawInto(page.current, page.w, g, g_xbox[icon], g.pressed, g_xboxCells ? 0.0f : 0.04f);
        }
        if (shown != 0 || !force) {  // (a fresh page already shows its own pixels)
            RwImage* image = RwImageCreate(page.w, page.h, 32);
            if (image != nullptr && RwImageAllocatePixels(image) != nullptr) {
                for (int y = 0; y < page.h; ++y) {
                    std::memcpy(image->cpPixels + static_cast<size_t>(y) * image->stride,
                                &page.current[static_cast<size_t>(y) * page.w * 4], static_cast<size_t>(page.w) * 4);
                }
                RwRasterSetFromImage(raster, image);
                ++sent;
            }
            if (image != nullptr) RwImageDestroy(image);
        }
        page.shown = shown;
    }
    if (sent > 0) {
        DOTD_LOG("[spyro port] button prompts: %s on %d font page(s), %zu glyphs", kShownNames[shown], sent, glyphs.size());
    }
}

}  // namespace

void KeepFontPage(RwRaster* raster, const RwImage* image) {
    if (raster == nullptr || image == nullptr || image->cpPixels == nullptr) return;
    if (image->depth != 32 && image->depth != 8 && image->depth != 4) return;
    Page page;
    page.w = image->width;
    page.h = image->height;
    page.original.resize(static_cast<size_t>(page.w) * page.h * 4);
    for (int y = 0; y < page.h; ++y) {
        const uint8_t* row = image->cpPixels + static_cast<size_t>(y) * image->stride;
        for (int x = 0; x < page.w; ++x) {
            const uint8_t* s = image->depth == 32 ? row + x * 4 : reinterpret_cast<const uint8_t*>(&image->palette[row[x]]);
            std::memcpy(&page.original[(static_cast<size_t>(y) * page.w + x) * 4], s, 4);
        }
    }
    page.current = page.original;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_pages[raster] = std::move(page);  // (a raster made at a freed one's address replaces it)
}

void OnFontsLoaded(CManager2d* manager) {
    std::lock_guard<std::mutex> lock(g_mutex);
    // Only the pages with button glyphs are kept; the rest (letters) let go. Pages of fonts no longer loaded go too.
    const std::vector<GlyphRect> glyphs = Collect(manager);
    std::set<RwRaster*> used;
    for (const GlyphRect& g : glyphs) used.insert(g.raster);
    for (auto it = g_pages.begin(); it != g_pages.end();) {
        it = used.count(it->first) != 0 ? std::next(it) : g_pages.erase(it);
    }
    for (auto& [raster, page] : g_pages) page.shown = 0;  // the fresh pages show the PS3 glyphs
    ApplyLocked(manager, true);
}

void Apply() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_pEngine == nullptr) return;
    ApplyLocked(g_pEngine->m_manager2d, false);
}

int Shown() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return ShownLocked();
}

bool HaveXbox360Pictures() {
    std::lock_guard<std::mutex> lock(g_mutex);
    EnsureXbox();
    return g_haveXbox;
}

void RecheckXbox360Pictures() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_haveXbox) return;
    g_xboxTried = false;
    EnsureXbox();
    if (g_haveXbox && g_pEngine != nullptr) ApplyLocked(g_pEngine->m_manager2d, false);
}

std::string Xbox360PicturesPath() { return IconsFilePath(); }

Glyph FindGlyphFont(int code) {
    Glyph glyph;
    if (g_pEngine == nullptr) return glyph;
    for (Rt2dFont* font : Fonts(g_pEngine->m_manager2d)) {
        if (font->charMap != nullptr && _rt2dFontCharIndex(font, code) >= 0) {
            glyph.font = font;
            glyph.code = code;
            return glyph;
        }
    }
    return glyph;
}

bool DumpGlyphSheet(const std::string& path) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_pEngine == nullptr) return false;
    // Every glyph 0xe800..0xe8ff of every font, from the page as it is shown now (kept pages) - one 96 x 96 cell each.
    struct Cell {
        const Page* page;
        int x0, y0, x1, y1, code, font;
    };
    std::vector<Cell> cells;
    std::string list;
    int fontIndex = 0;
    for (Rt2dFont* font : Fonts(g_pEngine->m_manager2d)) {
        ++fontIndex;
        if (font->charMap == nullptr) continue;
        const auto* rects = static_cast<const rt2dCharRect*>(_rwSListGetArray(font->charMap));
        for (int code = 0xe800; code < 0xe900; ++code) {
            const RwInt32 index = _rt2dFontCharIndex(font, code);
            if (index < 0 || rects == nullptr) continue;
            const rt2dCharRect& r = rects[index];
            const RwRaster* raster = r.tex != nullptr ? r.tex->raster : nullptr;
            const auto it = g_pages.find(const_cast<RwRaster*>(raster));
            char line[160];
            std::snprintf(line, sizeof line, "cell %zu: font %d code 0x%04x texture %s uv %.4f,%.4f - %.4f,%.4f%s\n",
                          cells.size(), fontIndex, code, r.tex != nullptr ? r.tex->name : "-", r.uv[0].x, r.uv[0].y,
                          r.uv[1].x, r.uv[1].y, it == g_pages.end() ? " (page not kept)" : "");
            list += line;
            if (it == g_pages.end()) {
                cells.push_back({nullptr, 0, 0, 0, 0, code, fontIndex});
                continue;
            }
            const Page& page = it->second;
            cells.push_back({&page, static_cast<int>(std::min(r.uv[0].x, r.uv[1].x) * page.w),
                             static_cast<int>(std::min(r.uv[0].y, r.uv[1].y) * page.h),
                             static_cast<int>(std::max(r.uv[0].x, r.uv[1].x) * page.w),
                             static_cast<int>(std::max(r.uv[0].y, r.uv[1].y) * page.h), code, fontIndex});
        }
    }
    if (cells.empty()) return false;
    constexpr int kCell = 96, kCols = 12;
    const int rows = static_cast<int>((cells.size() + kCols - 1) / kCols);
    const int w = kCols * kCell, h = rows * kCell;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t v = ((x / 8 + y / 8) & 1) ? 150 : 110;  // a checker board behind
            uint8_t* d = &rgb[(static_cast<size_t>(y) * w + x) * 3];
            d[0] = d[1] = d[2] = v;
            if (x % kCell == 0 || y % kCell == 0) d[0] = 0, d[1] = 200, d[2] = 0;
        }
    }
    for (size_t i = 0; i < cells.size(); ++i) {
        const Cell& c = cells[i];
        if (c.page == nullptr) continue;
        const int cw = c.x1 - c.x0, ch = c.y1 - c.y0;
        if (cw <= 0 || ch <= 0) continue;
        const float s = std::min(1.0f, std::min((kCell - 4.0f) / cw, (kCell - 4.0f) / ch));
        const int bx = static_cast<int>(i % kCols) * kCell + 2, by = static_cast<int>(i / kCols) * kCell + 2;
        for (int y = 0; y < static_cast<int>(ch * s); ++y) {
            for (int x = 0; x < static_cast<int>(cw * s); ++x) {
                const int sx = c.x0 + static_cast<int>(x / s), sy = c.y0 + static_cast<int>(y / s);
                const uint8_t* p = &c.page->current[(static_cast<size_t>(sy) * c.page->w + sx) * 4];
                uint8_t* d = &rgb[(static_cast<size_t>(by + y) * w + bx + x) * 3];
                for (int k = 0; k < 3; ++k) d[k] = static_cast<uint8_t>((p[k] * p[3] + d[k] * (255 - p[3])) / 255);
            }
        }
    }
    std::ofstream(path + ".txt") << list;
    return dotd::gfx::WritePngRgb(path.c_str(), w, h, rgb.data());
}

}  // namespace spyro_port::buttons
