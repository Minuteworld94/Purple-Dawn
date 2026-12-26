// [spyro port] The PC Settings screen (pc_settings.h).
#include "spyro_port/pc_settings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "Renderware/rt2d/Rt2d.h"
#include "Renderware/rt2d/Rt2dTypes.h"
#include "Spyro2008/logic/CKS08GameManager.h"
#include "k2000/graphical/ui/CManager2d.h"
#include "k2000/misc/Engine.h"
#include "k2000/render/CRenderer.h"
#include "platform/cell/pad.h"
#include "platform/config.h"
#include "platform/frame_loop.h"
#include "platform/gfx/device.h"
#include "platform/log.h"
#include "platform/net/coop_session.h"
#include "platform/sdl/app.h"
#include "spyro_port/button_prompts.h"
#include "spyro_port/screen_switch.h"

namespace spyro_port::settings {
namespace {

using dotd::platform::Config;
using dotd::platform::MutableConfig;

void Save(const char* key, const std::string& value) {
    if (!dotd::platform::SaveIniValues({{key, value}})) DOTD_LOG("[spyro port] PC Settings: could not save %s", key);
}

struct Row {
    const char* name;
    const char* help;
    std::vector<std::string> values;
    std::function<int()> get;
    std::function<void(int)> set;
    // Cross / A: what the row does with its value (null: nothing; Left / Right change such a row at once).
    std::function<void()> apply = nullptr;
    // Whether a value can be picked now (null: all can): Left / Right go past the others, shown greyed out.
    std::function<bool(int)> available = nullptr;
    bool showAll = false;  // every value shown side by side, the one in use bright
};

const int kFpsChoices[] = {30, 60, 120, 144, 165, 240, 0};

// The Resolution row's heights, and their widths for each Screen shape: 16:9, 21:9 (the ultrawide monitors' 2560x1080,
// 3440x1440 and 5120x2160) and 32:9. A shape other than 16:9 widens the game's view (platform/gfx/device.h
// ScreenSizeFor, the --resolution path). Both rows save `resolution` (16:9 at 720 as 0x0, the PS3's) and apply it at
// once (screen_switch.h).
const int kHeights[] = {720, 900, 1080, 1440, 2160};
const int kWidths[3][5] = {{1280, 1600, 1920, 2560, 3840}, {1720, 2150, 2560, 3440, 5120}, {2560, 3200, 3840, 5120, 7680}};
// A choice picked with Left / Right and not applied yet (-1: none): A applies it; a row other than these two or
// closing the screen drops it (going between the two keeps it: a shape, then its size, then A). The rows show it, else what is in use.
int g_pendingResolution = -1;
int g_pendingShape = -1;

std::vector<Row>& Rows();

int ShapeOf(int width, int height) {
    if (width <= 0 || height <= 0) return 0;
    const double aspect = static_cast<double>(width) / height;
    return aspect < 2.0 ? 0 : aspect < 3.0 ? 1 : 2;
}
int ResolutionIndex() {
    if (g_pendingResolution >= 0) return g_pendingResolution;
    const int height = MutableConfig().renderHeight;
    int best = 0;
    for (int i = 1; height > 0 && i < 5; ++i) {
        if (std::abs(kHeights[i] - height) < std::abs(kHeights[best] - height)) best = i;
    }
    return best;
}
int ShapeIndex() {
    const Config& c = MutableConfig();
    return g_pendingShape >= 0 ? g_pendingShape : ShapeOf(c.renderWidth, c.renderHeight);
}
std::vector<std::string> ResolutionNames(int shape) {
    std::vector<std::string> names;
    for (int i = 0; i < 5; ++i) {
        names.push_back(shape == 0 && i == 0 ? std::string("1280x720 PS3")
                                             : std::to_string(kWidths[shape][i]) + "x" + std::to_string(kHeights[i]));
    }
    return names;
}
// The Resolution row's names for the shape shown.
void RefreshResolutionNames() {
    for (Row& row : Rows()) {
        if (std::strcmp(row.name, "Resolution") == 0) row.values = ResolutionNames(ShapeIndex());
    }
}
void DropPending() {
    if (g_pendingResolution < 0 && g_pendingShape < 0) return;
    g_pendingResolution = g_pendingShape = -1;
    RefreshResolutionNames();
}
// A on Resolution or Screen shape: the size shown saved and switched to now.
void ApplyScreen() {
    const int index = ResolutionIndex(), shape = ShapeIndex();
    g_pendingResolution = g_pendingShape = -1;
    const bool ps3 = shape == 0 && index == 0;
    const int width = ps3 ? 0 : kWidths[shape][index], height = ps3 ? 0 : kHeights[index];
    Config& c = MutableConfig();
    if (c.renderWidth != width || c.renderHeight != height) {
        Save("resolution", ps3 ? std::string("0x0") : std::to_string(width) + "x" + std::to_string(height));
        c.renderWidth = width;
        c.renderHeight = height;
        screen::Request(width, height);
        DOTD_LOG("[spyro port] PC Settings: switching to %dx%d", ps3 ? 1280 : width, ps3 ? 720 : height);
    }
    RefreshResolutionNames();  // (after the config: the shape in use is the config's)
}

std::vector<Row> MakeRows() {
    std::vector<Row> rows;
    // Xbox 360: the 360 game's own pictures, there once the launcher has read them from the player's 360 game; Claude:
    // look-alikes drawn by the port (button_prompts.h).
    rows.push_back({"Button prompts", "The button pictures of the menus, the tutorials and the QTEs.",
                    {"PS3", "Xbox 360", "Claude"}, [] { return buttons::Shown(); },
                    [](int v) {
                        MutableConfig().buttonPrompts = v;
                        buttons::Apply();
                        Save("button_prompts", v == 1 ? "xbox360" : v == 2 ? "claude" : "ps3");
                    }});
    rows.back().available = [](int v) { return v != 1 || buttons::HaveXbox360Pictures(); };
    rows.back().showAll = true;
    rows.push_back({"Save screen",
                    "PS3 saves at once (its system screen is not on PC). Xbox 360: the 360's five save slots.",
                    {"PS3", "Xbox 360"}, [] { return MutableConfig().saveScreen == 1 ? 1 : 0; },
                    [](int v) {
                        MutableConfig().saveScreen = v;
                        Save("save_screen", v == 1 ? "xbox360" : "ps3");
                    }});
    rows.push_back({"Lock-on camera", "R3 in a fight locks the camera onto the nearest enemy. R3 again lets go.",
                    {"Off", "On"}, [] { return MutableConfig().lockOnCamera ? 1 : 0; },
                    [](int v) {
                        MutableConfig().lockOnCamera = v != 0;
                        Save("lockon_camera", v ? "1" : "0");
                    }});
    rows.push_back({"Draw distance", "Max keeps far away things drawn instead of hiding them at the game's distances.",
                    {"Original", "Max"}, [] { return MutableConfig().drawDistanceMax ? 1 : 0; },
                    [](int v) {
                        MutableConfig().drawDistanceMax = v != 0;
                        Save("draw_distance", v ? "max" : "original");
                    }});
    rows.push_back({"Bloom", "The glow around bright things.", {"Original", "Off"},
                    [] { return MutableConfig().bloom ? 0 : 1; },
                    [](int v) {
                        MutableConfig().bloom = v == 0;
                        Save("bloom", v == 0 ? "1" : "0");
                    }});
    rows.push_back({"Motion blur", "The blur of fast moves and hits.", {"Original", "Off"},
                    [] { return MutableConfig().motionBlur ? 0 : 1; },
                    [](int v) {
                        MutableConfig().motionBlur = v == 0;
                        Save("motion_blur", v == 0 ? "1" : "0");
                    }});
    rows.push_back({"Display mode", "F11 switches it too.", {"Window", "Full screen"},
                    [] { return dotd::platform::sdl::IsFullscreenWindow() ? 1 : 0; },
                    [](int v) {
                        dotd::platform::sdl::SetFullscreenWindow(v != 0);
                        MutableConfig().fullscreen = v != 0;
                        Save("fullscreen", v ? "1" : "0");
                    }});
    rows.push_back({"VSync", "Waits for the display between frames (no tearing).", {"Off", "On"},
                    [] { return MutableConfig().vsync ? 1 : 0; },
                    [](int v) {
                        MutableConfig().vsync = v != 0;
                        dotd::platform::sdl::SetVsync(v != 0);
                        Save("vsync", v ? "1" : "0");
                    }});
    {
        std::vector<std::string> names;
        for (int f : kFpsChoices) names.push_back(f == 0 ? "No cap" : std::to_string(f) + " fps");
        rows.push_back({"Frame rate", "60 is the PS3 rate. No cap with VSync on follows the display.", names,
                        [] {
                            const int fps = MutableConfig().fps;
                            for (int i = 0; i < static_cast<int>(std::size(kFpsChoices)); ++i) {
                                if (kFpsChoices[i] == fps) return i;
                            }
                            return 1;
                        },
                        [](int v) {
                            const int fps = kFpsChoices[v];
                            MutableConfig().fps = fps;
                            if (!dotd::platform::coop::IsActive()) dotd::platform::SetFps(fps);
                            Save("fps", std::to_string(fps));
                        }});
    }
    rows.push_back({"Anti-aliasing", "Smooths the edges of the 3D picture.",
                    {"Off", "FXAA", "MSAA 2x", "MSAA 4x", "MSAA 8x"},
                    [] {
                        const int msaa = dotd::gfx::MsaaSamples();
                        if (msaa >= 8) return 4;
                        if (msaa >= 4) return 3;
                        if (msaa >= 2) return 2;
                        return dotd::gfx::FxaaEnabled() ? 1 : 0;
                    },
                    [](int v) {
                        const int samples = v >= 2 ? (1 << (v - 1)) : 0;
                        const bool fxaa = v == 1;
                        const int got = dotd::gfx::SetAntialiasing(samples, fxaa);
                        MutableConfig().msaa = got;
                        MutableConfig().fxaa = fxaa;
                        Save("msaa", std::to_string(got));
                        Save("fxaa", fxaa ? "1" : "0");
                    }});
    // Left / Right pick, A switches to it (Draw adds that to the help).
    rows.push_back({"Resolution", "The pixels the game is drawn at.", ResolutionNames(ShapeIndex()),
                    [] { return ResolutionIndex(); }, [](int v) { g_pendingResolution = v; }, [] { ApplyScreen(); }});
    // Ultrawide: the Resolution row's sizes made wider (its names follow).
    rows.push_back({"Screen shape", "Ultrawide 21 by 9, super ultrawide 32 by 9.", {"Standard", "Ultrawide", "Super ultrawide"},
                    [] { return ShapeIndex(); },
                    [](int v) {
                        g_pendingShape = v;
                        RefreshResolutionNames();
                    },
                    [] { ApplyScreen(); }});
    rows.push_back({"FPS counter", "The frame rate in the top right corner.", {"Off", "On"},
                    [] { return MutableConfig().showFps ? 1 : 0; },
                    [](int v) {
                        MutableConfig().showFps = v != 0;
                        Save("show_fps", v ? "1" : "0");
                    }});
    return rows;
}

// State (main thread).
bool g_open = false;
int g_row = 0;
uint16_t g_prev1 = 0, g_prev2 = 0;
uint16_t g_swallow1 = 0, g_swallow2 = 0;
int g_repeatDir = 0, g_repeatFrames = 0;
int g_openedFrames = 0;
std::vector<Row>& Rows() {
    static std::vector<Row> rows = MakeRows();
    return rows;
}

// The menu the game shows (the top of its menu stack; -1 when none or not in the front end / pause).
int TopMenu() {
    if (g_pEngine == nullptr || g_pEngine->m_gameManager == nullptr) return -1;
    const auto* manager = static_cast<const CKS08GameManager*>(g_pEngine->m_gameManager);
    const uint32_t depth = manager->m_ui32MenuStackDepth;
    if (depth == 0 || depth > 8) return -1;
    return manager->m_aMenuStack[depth - 1];
}
bool OnOptionsScreen() {
    const int menu = TopMenu();
    return menu == 0x19 || menu == 0x17;
}

void Change(int delta) {
    Row& row = Rows()[g_row];
    const int count = static_cast<int>(row.values.size());
    const int now = std::clamp(row.get(), 0, count - 1);
    int next = now;
    for (int k = 0; k < count; ++k) {  // (past the values that cannot be picked now)
        next = (next + delta + count) % count;
        if (!row.available || row.available(next)) break;
    }
    if (next == now) return;
    row.set(next);
    DOTD_LOG("[spyro port] PC Settings: %s = %s", row.name, row.values[next].c_str());
}

}  // namespace

bool IsOpen() { return g_open; }

bool FilterPad(int port, uint16_t words[24]) {
    if (port != 0) return false;
    uint16_t& d1 = words[CELL_PAD_BTN_OFFSET_DIGITAL1];
    uint16_t& d2 = words[CELL_PAD_BTN_OFFSET_DIGITAL2];
    const uint16_t press1 = d1 & ~g_prev1, press2 = d2 & ~g_prev2;
    g_prev1 = d1;
    g_prev2 = d2;
    if (!g_open) {
        // The buttons still held from closing the screen stay hidden until let go (Circle would else reach the game's
        // Options screen as a new press and leave it too).
        g_swallow1 &= d1;
        g_swallow2 &= d2;
        d1 &= static_cast<uint16_t>(~g_swallow1);
        d2 &= static_cast<uint16_t>(~g_swallow2);
        if ((press1 & CELL_PAD_CTRL_SELECT) != 0 && OnOptionsScreen() && !dotd::platform::coop::IsActive()) {
            g_open = true;
            g_openedFrames = 0;
            buttons::RecheckXbox360Pictures();  // (the launcher may have read them since the game started)
            DOTD_LOG("[spyro port] PC Settings: open");
        } else {
            return false;
        }
    }
    ++g_openedFrames;
    // Up / down: the d-pad or the left stick, repeating while held.
    const int stickY = static_cast<int>(words[CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y] & 0xff) - 0x80;
    const int stickX = static_cast<int>(words[CELL_PAD_BTN_OFFSET_ANALOG_LEFT_X] & 0xff) - 0x80;
    int dir = 0;  // 1 up, 2 down, 3 left, 4 right
    if ((d1 & CELL_PAD_CTRL_UP) != 0 || stickY < -0x50) dir = 1;
    else if ((d1 & CELL_PAD_CTRL_DOWN) != 0 || stickY > 0x50) dir = 2;
    else if ((d1 & CELL_PAD_CTRL_LEFT) != 0 || stickX < -0x50) dir = 3;
    else if ((d1 & CELL_PAD_CTRL_RIGHT) != 0 || stickX > 0x50) dir = 4;
    bool fire = false;
    if (dir != g_repeatDir) {
        g_repeatDir = dir;
        g_repeatFrames = 0;
        fire = dir != 0;
    } else if (dir != 0 && ++g_repeatFrames >= 24 && (g_repeatFrames - 24) % 6 == 0) {
        fire = true;
    }
    const int rowCount = static_cast<int>(Rows().size());
    if (fire && g_openedFrames > 1) {
        if (dir == 1 || dir == 2) {
            g_row = (g_row + (dir == 1 ? rowCount - 1 : 1)) % rowCount;
            if (!Rows()[g_row].apply) DropPending();
        }
        if (dir == 3) Change(-1);
        if (dir == 4) Change(+1);
    }
    if (g_openedFrames > 1) {
        // Cross / A applies the row's value where it has to be applied (Resolution, Screen shape); it no longer steps it.
        if ((press2 & CELL_PAD_CTRL_CROSS) != 0 && Rows()[g_row].apply) Rows()[g_row].apply();
        if ((press2 & CELL_PAD_CTRL_CIRCLE) != 0 || (press1 & (CELL_PAD_CTRL_SELECT | CELL_PAD_CTRL_START)) != 0) {
            DropPending();
            g_open = false;
            g_swallow1 = d1;
            g_swallow2 = d2;
            DOTD_LOG("[spyro port] PC Settings: closed");
        }
    }
    // The game sees an idle pad while the screen is open (and in the frame it closes).
    d1 = 0;
    d2 = 0;
    for (int i = CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X; i <= CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y; ++i) words[i] = 0x80;
    for (int i = CELL_PAD_BTN_OFFSET_PRESS_RIGHT; i < 20; ++i) words[i] = 0;
    return true;
}

// ---- drawing --------------------------------------------------------------------------------------------------------
namespace {

// A unit square path (0,0)-(1,1), placed with the CTM.
Rt2dPath* UnitRect() {
    static Rt2dPath* path = [] {
        Rt2dPath* p = Rt2dPathCreate();
        Rt2dPathRect(p, 0.0f, 0.0f, 1.0f, 1.0f);
        Rt2dPathUnlock(p);
        return p;
    }();
    return path;
}
Rt2dBrush* Brush() {
    static Rt2dBrush* brush = Rt2dBrushCreate();
    return brush;
}
void SetColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    RwRGBA c = {r, g, b, a};
    Rt2dBrushSetRGBA(Brush(), &c, &c, &c, &c);
}
// A rectangle; y is the bottom edge (the 2D device's y grows upward).
void FillRect(float x, float y, float w, float h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    SetColor(r, g, b, a);
    Rt2dCTMPush();
    Rt2dCTMTranslate(x, y);
    Rt2dCTMScale(w, h);
    Rt2dPathFill(UnitRect(), Brush());
    Rt2dCTMPop();
}

// A small arrow head pointing left (dir -1) or right (1), its middle at (x, y).
void FillTriangle(float x, float y, float dir, float size, RwRGBA color) {
    static Rt2dPath* s_tri = [] {
        Rt2dPath* p = Rt2dPathCreate();
        Rt2dPathMoveto(p, 1.0f, 0.0f);
        Rt2dPathLineto(p, -0.6f, 0.9f);
        Rt2dPathLineto(p, -0.6f, -0.9f);
        Rt2dPathClose(p);
        Rt2dPathUnlock(p);
        return p;
    }();
    Rt2dBrushSetRGBA(Brush(), &color, &color, &color, &color);
    Rt2dCTMPush();
    Rt2dCTMTranslate(x, y);
    Rt2dCTMScale(dir * size, size);
    Rt2dPathFill(s_tri, Brush());
    Rt2dCTMPop();
}

// Text in the font's encoding (16-bit characters when the font's flag 2 is set).
struct FontText {
    std::vector<uint16_t> wide;
    std::string narrow;
    const RwChar* Get(const Rt2dFont* font) const {
        return (font->flag & 2) != 0 ? reinterpret_cast<const RwChar*>(wide.data()) : narrow.c_str();
    }
};
FontText Encode(const std::string& s) {
    FontText t;
    t.narrow = s;
    for (unsigned char c : s) t.wide.push_back(c);
    t.wide.push_back(0);
    return t;
}
FontText EncodeGlyph(int code) {
    FontText t;
    t.wide = {static_cast<uint16_t>(code), 0};
    t.narrow = std::string(1, '?');
    return t;
}
float TextWidth(Rt2dFont* font, const FontText& t, float height) {
    return Rt2dFontGetStringWidth(font, t.Get(font), height);
}
// Text with a dark shadow; align 0 left, 1 centre, 2 right of x. y = the text's bottom.
float DrawText(Rt2dFont* font, const std::string& s, float x, float y, float height, RwRGBA color, int align = 0) {
    if (font == nullptr) return 0.0f;
    const FontText t = Encode(s);
    const float w = TextWidth(font, t, height);
    if (align == 1) x -= w / 2;
    if (align == 2) x -= w;
    const float shadow = height * 0.06f;
    RwRGBA black = {0, 0, 0, static_cast<uint8_t>(color.alpha * 3 / 4)};
    const struct {
        float x, y;
        RwRGBA* c;
    } passes[] = {{x + shadow, y - shadow, &black}, {x, y, &color}};
    for (const auto& pass : passes) {
        Rt2dBrushSetRGBA(Brush(), pass.c, pass.c, pass.c, pass.c);
        Rt2dCTMPush();
        Rt2dCTMTranslate(pass.x, pass.y);
        RwV2d anchor = {0.0f, 0.0f};
        Rt2dFontShow(font, t.Get(font), height, &anchor, Brush());
        Rt2dCTMPop();
    }
    return w;
}
// A button glyph (0xe800 + 2 x button) from the font that has it; its width (0 when no font has it).
float DrawButton(int button, float x, float y, float height) {
    const buttons::Glyph glyph = buttons::FindGlyphFont(0xe800 + 2 * button);
    if (glyph.font == nullptr) return 0.0f;
    Rt2dFont* font = static_cast<Rt2dFont*>(const_cast<void*>(glyph.font));
    const FontText t = EncodeGlyph(glyph.code);
    if ((font->flag & 2) == 0) return 0.0f;  // (8-bit fonts cannot hold the code)
    RwRGBA white = {255, 255, 255, 255};
    Rt2dBrushSetRGBA(Brush(), &white, &white, &white, &white);
    Rt2dCTMPush();
    Rt2dCTMTranslate(x, y);
    RwV2d anchor = {0.0f, 0.0f};
    Rt2dFontShow(font, t.Get(font), height, &anchor, Brush());
    Rt2dCTMPop();
    return TextWidth(font, t, height);
}
constexpr int kButtonCross = 0xc, kButtonCircle = 0xe, kButtonSelect = 0x15;

// The loaded font with the most of the letters this screen writes (the localised one has no '/', some level fonts
// only capitals).
Rt2dFont* PickFont(CManager2d* manager) {
    static const char kWanted[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:().<>";
    Rt2dFont* best = nullptr;
    int bestCount = 0;
    const uint32_t ids[] = {0x29a, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    for (uint32_t id : ids) {
        Rt2dFont* font = manager->GetFont(id);
        if (font == nullptr) continue;
        int count = 0;
        for (const char* c = kWanted; *c != 0; ++c) count += _rt2dFontCharIndex(font, static_cast<unsigned char>(*c)) >= 0;
        if (count > bestCount) best = font, bestCount = count;
    }
    return best;
}

}  // namespace

void Draw(CManager2d* manager) {
    Rt2dFont* font = PickFont(manager);
    if (font == nullptr) return;
    const float aspect = manager->m_fAspect;
    const RwRGBA white = {245, 240, 225, 255}, gold = {255, 214, 120, 255}, grey = {190, 185, 170, 255};
    const RwRGBA dim = {130, 125, 115, 255}, greyedOut = {72, 68, 64, 255};
    if (!g_open) {
        // The hint on the game's Options screens.
        if (!OnOptionsScreen() || dotd::platform::coop::IsActive()) return;
        const float h = 0.038f, y = 0.035f;
        const std::string label = "PC Settings";
        const float labelW = TextWidth(font, Encode(label), h);
        float x = aspect - 0.04f - labelW - h * 1.6f;
        const float bw = DrawButton(kButtonSelect, x, y - h * 0.15f, h * 1.3f);
        if (bw <= 0.0f) x += DrawText(font, "SELECT:", x, y, h, gold) + h * 0.3f;
        else x += bw + h * 0.3f;
        DrawText(font, label, x, y, h, white);
        return;
    }
    std::vector<Row>& rows = Rows();
    // The screen: the game dimmed, a dark panel with a gold frame.
    FillRect(0.0f, 0.0f, aspect, 1.0f, 0, 0, 0, 150);
    const float panelW = std::min(aspect - 0.1f, 1.25f), panelX = (aspect - panelW) / 2;
    const float panelY = 0.07f, panelH = 0.86f;
    FillRect(panelX - 0.004f, panelY - 0.004f, panelW + 0.008f, panelH + 0.008f, 200, 160, 80, 255);
    FillRect(panelX, panelY, panelW, panelH, 18, 14, 22, 240);
    DrawText(font, "PC SETTINGS", aspect / 2, panelY + panelH - 0.085f, 0.06f, gold, 1);
    const float rowH = 0.047f, top = panelY + panelH - 0.15f, textH = 0.036f;
    const float nameX = panelX + 0.06f, valueX = panelX + panelW - 0.06f;
    for (size_t i = 0; i < rows.size(); ++i) {
        const float y = top - static_cast<float>(i) * rowH;
        const bool picked = static_cast<int>(i) == g_row;
        if (picked) FillRect(panelX + 0.02f, y - 0.008f, panelW - 0.04f, rowH - 0.004f, 200, 160, 80, 70);
        DrawText(font, rows[i].name, nameX, y, textH, picked ? gold : white);
        const int value = std::clamp(rows[i].get(), 0, static_cast<int>(rows[i].values.size()) - 1);
        float w = 0.0f;
        if (rows[i].showAll) {
            // Every value from the right, the one in use bright, the others dim, one that cannot be picked dark.
            const float gap = textH * 0.9f;
            float right = valueX;
            for (int k = static_cast<int>(rows[i].values.size()) - 1; k >= 0; --k) {
                const bool can = !rows[i].available || rows[i].available(k);
                const RwRGBA color = k == value ? (picked ? gold : grey) : can ? dim : greyedOut;
                const float vw = DrawText(font, rows[i].values[k], right, y, textH, color, 2);
                right -= vw + gap;
                w += vw + (k > 0 ? gap : 0.0f);
            }
        } else {
            w = DrawText(font, rows[i].values[value], valueX, y, textH, picked ? gold : grey, 2);
        }
        if (picked) {
            // Arrows either side of the value (the game's fonts have no < >).
            const float s = textH * 0.32f, cy = y + textH * 0.36f;
            FillTriangle(valueX - w - 0.018f, cy, -1.0f, s, gold);
            FillTriangle(valueX + 0.018f, cy, 1.0f, s, gold);
        }
    }
    // The picked row's help, then the buttons.
    // (The game's fonts have no brackets, colons or slashes: the texts keep to letters, digits, - . and commas.)
    std::string help = rows[g_row].help;
    if (std::strcmp(rows[g_row].name, "Button prompts") == 0 && !buttons::HaveXbox360Pictures()) {
        help = "Xbox 360 needs your own Xbox 360 copy of the game, picked in the launcher.";
    }
    const bool applies = static_cast<bool>(rows[g_row].apply);
    if (applies) {
        const Config& c = MutableConfig();
        help += std::string(" Press ") + (buttons::Shown() != 0 ? "A" : "Cross") + " to switch to the one shown. In use now " +
                (c.renderWidth == 0 ? std::string("1280x720") : std::to_string(c.renderWidth) + "x" + std::to_string(c.renderHeight)) + ".";
    }
    DrawText(font, help, aspect / 2, panelY + 0.095f, 0.03f, grey, 1);
    float x = panelX + 0.06f;
    const float by = panelY + 0.03f, bh = 0.04f;
    // Left / Right change the row (two arrow heads: the fonts have no < >), A applies on Resolution and Screen shape.
    const float s = bh * 0.32f, cy = by + bh * 0.36f;
    FillTriangle(x + s * 0.6f, cy, -1.0f, s, gold);
    FillTriangle(x + s * 2.6f, cy, 1.0f, s, gold);
    x += s * 3.6f + 0.012f;
    x += DrawText(font, "Change", x, by, bh, white) + 0.05f;
    float w = 0.0f;
    if (applies) {
        w = DrawButton(kButtonCross, x, by - bh * 0.2f, bh * 1.3f);
        x += (w > 0 ? w + 0.01f : DrawText(font, "Cross", x, by, bh, gold) + 0.01f);
        x += DrawText(font, "Apply", x, by, bh, white) + 0.05f;
    }
    w = DrawButton(kButtonCircle, x, by - bh * 0.2f, bh * 1.3f);
    x += (w > 0 ? w + 0.01f : DrawText(font, "Circle", x, by, bh, gold) + 0.01f);
    DrawText(font, "Back", x, by, bh, white);
}

// ---- tests ----------------------------------------------------------------------------------------------------------
void OpenForTest() {
    g_open = true;
    g_openedFrames = 2;
}
void CloseForTest() { g_open = false; }
const char* DescribeForTest() {
    static std::string text;
    text.clear();
    const std::vector<Row>& rows = Rows();
    for (size_t i = 0; i < rows.size(); ++i) {
        const int v = std::clamp(rows[i].get(), 0, static_cast<int>(rows[i].values.size()) - 1);
        text += (static_cast<int>(i) == g_row ? "> " : "  ") + std::string(rows[i].name) + ": " + rows[i].values[v] + "\n";
    }
    return text.c_str();
}

}  // namespace spyro_port::settings
