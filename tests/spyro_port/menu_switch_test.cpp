// [spyro port] menu_switch_test - the menus after the screen shape is switched while the game runs (PC Settings'
// Resolution / Screen shape, spyro_port/screen_switch.h), with pictures (DOTD_SPYRO_SHOTS=<folder>; needs the game).
// Run it from a folder with a copy of dotd.ini (it starts at its resolution).
//   1. The title screen and the main menu, each shape in turn (16:9, 21:9, 32:9), then back to the first.
//   2. The main menu's Options at another shape, back to the main menu.
//   3. A new game: the loading screen, then the pause menu and its Options at another shape.
// Prints "menu_switch: FAIL ..." per failed check; exit 1 on failures, 77 without the game.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "Spyro2008/logic/CKMenuBase114c.h"
#include "Spyro2008/logic/CKS08GameManager.h"
#include "../c15/boot_helper.h"
#include "Renderware/rwcore/RwRaster.h"
#include "k2000/cameras/CameraContext.h"
#include "k2000/graphical/ui/CManager2d.h"
#include "k2000/misc/CKGameLoop.h"
#include "k2000/misc/CoreSingletons.h"
#include "k2000/misc/Engine.h"
#include "platform/cell/pad.h"
#include "platform/config.h"
#include "platform/gfx/device.h"
#include "platform/sdl/app.h"
#include "spyro_port/screen_switch.h"

namespace {
uint16_t g_d1 = 0, g_d2 = 0;
bool TestPad(int port, uint16_t words[24]) {
    if (port != 0) return false;
    std::memset(words, 0, 24 * sizeof(uint16_t));
    words[CELL_PAD_BTN_OFFSET_DIGITAL1] = g_d1;
    words[CELL_PAD_BTN_OFFSET_DIGITAL2] = g_d2;
    for (int i = CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X; i <= CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y; ++i) words[i] = 0x80;
    return true;
}
CKS08GameManager* M() { return static_cast<CKS08GameManager*>(g_pEngine->m_gameManager); }
const char* g_shots = nullptr;
uint32_t g_frame = 0;
int g_failures = 0;

int TopMenu() {
    const uint32_t depth = M()->m_ui32MenuStackDepth;
    return depth == 0 || depth > 8 ? -1 : M()->m_aMenuStack[depth - 1];
}
void Step() {
    c15::RunFrame();
    ++g_frame;
}
void Steps(int n) {
    for (int i = 0; i < n; ++i) Step();
}
void Press(uint16_t d1, uint16_t d2, int after = 20) {
    g_d1 = d1;
    g_d2 = d2;
    Steps(4);
    g_d1 = g_d2 = 0;
    Steps(after);
}
void Shot(const std::string& name) {
    const std::string path = std::string(g_shots) + "/" + name + ".png";
    std::printf("shot: %s (frame %u, game %dx%d, pixels %dx%d, mode %d state %d top menu 0x%x)\n", path.c_str(), g_frame,
                dotd::gfx::InternalWidth(), dotd::gfx::InternalHeight(), dotd::gfx::PixelWidth(), dotd::gfx::PixelHeight(),
                g_pCKGameLoop->m_mode, M()->m_gameState.m_ui8Current, TopMenu());
    dotd::gfx::SaveScreenshot(path.c_str());
}
void Check(bool ok, const char* what) {
    std::printf("menu_switch: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
// The whole game at this pixel size (the device, the camera raster, the 2D aspect), after the switch and its settling.
bool g_noSwitch = false;  // DOTD_MENU_NO_SWITCH=1: the same pictures without any switch (the start's size throughout)
bool SwitchTo(int width, int height) {
    if (g_noSwitch) {
        Step();
        return true;
    }
    spyro_port::screen::Request(width, height);
    const dotd::gfx::ScreenSize want = dotd::gfx::ScreenSizeFor(width, height);
    const float aspect = static_cast<float>(want.gameWidth) / static_cast<float>(want.gameHeight);
    for (int i = 0; i < 12; ++i) {
        Step();
        const CameraContext* c = Engine_GetCameraContext();
        if (dotd::gfx::InternalWidth() == want.gameWidth && c->m_pFinalColorRaster != nullptr &&
            c->m_pFinalColorRaster->width == want.gameWidth && std::fabs(g_pEngine->m_manager2d->m_fAspect - aspect) < 0.002f) {
            return true;
        }
    }
    return false;
}
struct Shape {
    int w, h;
    const char* name;
};
const Shape kShapes[3] = {{1920, 1080, "169"}, {2560, 1080, "219"}, {3840, 1080, "329"}};
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_shots = std::getenv("DOTD_SPYRO_SHOTS");
    if (g_shots == nullptr) {
        std::printf("menu_switch_test: set DOTD_SPYRO_SHOTS=<folder> (the test draws)\n");
        return 77;
    }
    g_noSwitch = std::getenv("DOTD_MENU_NO_SWITCH") != nullptr;
    dotd::platform::SetPadSource(&TestPad);
    dotd::platform::Config& config = dotd::platform::MutableConfig();
    dotd::platform::LoadConfig(0, nullptr, config);
    config.hiddenWindow = true;
    config.vsync = false;
    config.frameRate = 0;
    const dotd::gfx::ScreenSize screen = dotd::gfx::ScreenSizeFor(config.renderWidth, config.renderHeight);
    dotd::gfx::ConfigureScreen(screen);
    if (!(dotd::platform::sdl::Init(config) && dotd::gfx::Init(screen.gameWidth, screen.gameHeight))) {
        std::printf("menu_switch_test: no OpenGL 3.3 device\n");
        return 77;
    }
    if (!c15::BootToFrontEnd()) return 77;
    config.showFps = true;
    // 1. The title screen ("press start", state 5), then the main menu (state 6), each shape in turn.
    for (int i = 0; i < 3000 && M()->m_gameState.m_ui8Current != 5; ++i) Step();
    Steps(60);
    Shot("a0_title_start");
    for (const Shape& s : kShapes) {
        Check(SwitchTo(s.w, s.h), "the title screen switched");
        Steps(20);
        Shot(std::string("a1_title_") + s.name);
    }
    Press(CELL_PAD_CTRL_START, 0, 0);
    for (int i = 0; i < 600 && M()->m_gameState.m_ui8Current != 6; ++i) Step();
    Steps(90);
    Shot("b0_main_menu_329");
    for (const Shape& s : kShapes) {
        Check(SwitchTo(s.w, s.h), "the main menu switched");
        Steps(30);
        Shot(std::string("b1_main_menu_") + s.name);
    }
    // 2. Options from the main menu at 21:9, back to the main menu.
    Check(SwitchTo(2560, 1080), "21:9 for the Options");
    MenuGm_RequestMenu(M(), 0x19);
    Steps(60);
    Shot("c0_main_options_219");
    Check(SwitchTo(3840, 1080), "the main menu's Options switched");
    Steps(30);
    Shot("c1_main_options_329");
    Press(0, CELL_PAD_CTRL_CIRCLE, 60);
    Shot("c2_main_menu_after_options_329");
    // 3. A new game at 32:9: the loading screen and the opening video, switched to 21:9 while it plays.
    Steps(60);
    for (int k = 0; k < 8 && g_pCKGameLoop->m_mode == 5; ++k) {
        g_d2 = CELL_PAD_CTRL_CROSS;
        Steps(4);
        g_d2 = 0;
        for (int i = 0; i < 150 && g_pCKGameLoop->m_mode == 5; ++i) Step();
    }
    for (int i = 0; i < 600 && g_pCKGameLoop->m_mode != 1; ++i) Step();
    Steps(20);
    Shot("d0_loading_329");
    uint32_t video = 0;
    for (int i = 0; i < 20000 && video == 0; ++i) {
        Step();
        if (g_pCKGameLoop->m_mode == 8) video = g_frame;
    }
    Check(video != 0, "the opening video started");
    Steps(200);
    Shot("d1_opening_video_329");
    Check(SwitchTo(2560, 1080), "the opening video switched");
    Steps(20);
    Shot("d2_opening_video_219");
    Steps(100);
    Shot("d3_opening_video_219_later");
    Steps(200);
    Shot("d4_opening_video_219_later");
    Check(SwitchTo(3840, 1080), "the opening video switched back to 32:9");
    Steps(20);
    Shot("d5_opening_video_329_again");
    Check(SwitchTo(1920, 1080), "the opening video switched to 16:9");
    Steps(20);
    Shot("d6_opening_video_169");
    std::printf("menu_switch_test: %u frames, %d failure(s)\n", g_frame, g_failures);
    std::fflush(stdout);
    std::_Exit(g_failures != 0 ? 1 : 0);
}
