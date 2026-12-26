// [spyro port] spyro_port_test - the PC port's features in the running game, with pictures (DOTD_SPYRO_SHOTS=<folder>;
// needs the game). Run it from a folder with a copy of dotd.ini: PC Settings saves its changes into the dotd.ini it read.
//   1. Boot, START, New game -> Story -> Single player (as newgame_test), the opening video skipped.
//   2. The first fight's tutorial pages (the world frozen): Xbox 360 and PS3 button pictures, bloom and motion blur
//      on / off, the button glyph sheets.
//   3. The fight: R3 locks the camera onto the nearest enemy (marker shown), R3 again lets go; the screen switched to
//      another shape and back while the game runs (spyro_port/screen_switch.h).
//   4. The pause menu -> Options: the "PC Settings" hint, SELECT opens the screen, Right changes the button prompts
//      (Cross does not), Screen shape: Right picks the next shape and Cross switches to it at once, through all three
//      and back; Resolution likewise (the pixels only); Circle closes it and the game's Options screen stays.
// The game is drawn at the dotd.ini's resolution (resolution = 2560x1080: the ultrawide pictures).
// Prints "spyro_port: FAIL ..." per failed check; exit 1 on failures, 77 without the game.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

#include "Spyro2008/hooks/CKHkS08Enemy.h"
#include "Spyro2008/hooks/CKHkS08EnemyShared.h"
#include "Spyro2008/logic/CKMenuBase114c.h"
#include "Spyro2008/logic/CKS08GameManager.h"
#include "../c15/boot_helper.h"
#include "Renderware/rwcore/RwCamera.h"
#include "Renderware/rwcore/RwMatrix.h"
#include "k2000/cameras/CameraContext.h"
#include "k2000/graphical/ui/CManager2d.h"
#include "k2000/misc/CKGameLoop.h"
#include "k2000/misc/CoreSingletons.h"
#include "k2000/misc/Engine.h"
#include "k2000/misc/IKGrpEnemy.h"
#include "platform/cell/pad.h"
#include "platform/config.h"
#include "platform/gfx/device.h"
#include "platform/sdl/app.h"
#include "platform/sdl/freecam.h"
#include "spyro_port/button_prompts.h"
#include "spyro_port/lockon.h"
#include "spyro_port/pc_settings.h"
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
int g_lastKey = -1;

int TopMenu() {
    const uint32_t depth = M()->m_ui32MenuStackDepth;
    return depth == 0 || depth > 8 ? -1 : M()->m_aMenuStack[depth - 1];
}
void Step() {
    c15::RunFrame();
    ++g_frame;
    const int key = g_pCKGameLoop->m_mode * 100000 + M()->m_gameState.m_ui8Current * 1000 + M()->m_interfaceState.m_ui8Current;
    if (key != g_lastKey) {
        std::printf("probe: frame %u mode %d state %d interface 0x%x top menu 0x%x\n", g_frame, g_pCKGameLoop->m_mode,
                    M()->m_gameState.m_ui8Current, M()->m_interfaceState.m_ui8Current, TopMenu());
        g_lastKey = key;
    }
}
void Steps(int n) {
    for (int i = 0; i < n; ++i) Step();
}
// A button held for 4 frames, then `after` frames.
void Press(uint16_t d1, uint16_t d2, int after = 20) {
    g_d1 = d1;
    g_d2 = d2;
    Steps(4);
    g_d1 = g_d2 = 0;
    Steps(after);
}
void Shot(const char* name) {
    if (g_shots == nullptr) return;
    const std::string path = std::string(g_shots) + "/" + name + ".png";
    std::printf("shot: %s (frame %u)\n", path.c_str(), g_frame);
    dotd::gfx::SaveScreenshot(path.c_str());
}
void Check(bool ok, const char* what) {
    std::printf("spyro_port: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
// The dotd.ini's resolution line's value ("" when none).
std::string IniResolution() {
    std::ifstream in(dotd::platform::ConfigIniPath());
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("resolution = ", 0) == 0) return line.substr(13);
    }
    return std::string();
}
// The value a PC Settings row shows ("" when no such row).
std::string RowValue(const char* name) {
    const std::string text = spyro_port::settings::DescribeForTest();
    const std::string key = std::string(name) + ": ";
    const size_t at = text.find(key);
    if (at == std::string::npos) return std::string();
    const size_t end = text.find('\n', at);
    return text.substr(at + key.size(), end - at - key.size());
}

// The dotd.ini's resolution as width and height (none: 0 x 0, the PS3's 1280x720).
void IniSize(int* width, int* height) {
    *width = *height = 0;
    std::sscanf(IniResolution().c_str(), "%dx%d", width, height);
}

// The picture's sizes now: the device's game size and pixels, the camera context's colour raster and aspect (3D), the
// 2D screen's aspect.
struct Sizes {
    int gameW, gameH, pixelW, pixelH, rasterW, rasterH;
    float metric, aspect2d;
};
Sizes Now() {
    Sizes s = {dotd::gfx::InternalWidth(), dotd::gfx::InternalHeight(), dotd::gfx::PixelWidth(), dotd::gfx::PixelHeight(),
               0, 0, 0.0f, g_pEngine->m_manager2d->m_fAspect};
    const CameraContext* context = Engine_GetCameraContext();
    if (context != nullptr && context->m_pFinalColorRaster != nullptr) {
        s.rasterW = context->m_pFinalColorRaster->width;
        s.rasterH = context->m_pFinalColorRaster->height;
        s.metric = context->m_fMetricWidth;
    }
    return s;
}
void PrintSizes(const char* when, const Sizes& s) {
    std::printf("spyro_port_test: %s: game %dx%d, pixels %dx%d, camera raster %dx%d, 3D aspect %.3f, 2D aspect %.3f\n",
                when, s.gameW, s.gameH, s.pixelW, s.pixelH, s.rasterW, s.rasterH, s.metric, s.aspect2d);
}
// The whole game at `want`'s size: the device, the camera context's rasters, the 3D and the 2D aspects.
bool Matches(const Sizes& s, const dotd::gfx::ScreenSize& want) {
    const float aspect = static_cast<float>(want.gameWidth) / static_cast<float>(want.gameHeight);
    return s.gameW == want.gameWidth && s.gameH == want.gameHeight && s.pixelW == want.pixelWidth &&
           s.pixelH == want.pixelHeight && s.rasterW == want.gameWidth && s.rasterH == want.gameHeight &&
           std::fabs(s.metric - aspect) < 0.002f && std::fabs(s.aspect2d - aspect) < 0.002f;
}
// Steps until the 2D screen took the new aspect too (it follows at its next render), at most 10 frames.
void SettleScreen(const dotd::gfx::ScreenSize& want) {
    for (int i = 0; i < 10 && !Matches(Now(), want); ++i) Step();
}

// Where the lock-on marker's point is in the picture: 0..1 across and down (spyro_port.cpp's projection); false when
// there is no marker or it is behind the camera.
bool MarkerOnScreen(float* sx, float* sy) {
    float world[3];
    if (!spyro_port::lockon::MarkerPoint(world)) return false;
    const CameraContext* context = Engine_GetCameraContext();
    if (context == nullptr || context->m_pMainCamera == nullptr) return false;
    const RwV3d point = {world[0], world[1], world[2]};
    RwV3d view;
    RwV3dTransformPoints(&view, &point, 1, &context->m_pMainCamera->viewMatrix);
    if (!(view.z > 0.5f)) return false;
    *sx = view.x / view.z;
    *sy = view.y / view.z;
    return true;
}

void SetPrompts(int which) {
    dotd::platform::MutableConfig().buttonPrompts = which;
    spyro_port::buttons::Apply();
}

// The nearest lockable enemy's distance from the hero (1e9: none).
float NearestEnemy() {
    IKGrpEnemy* group = enemy::EnemyGroup();
    if (group == nullptr) return 1e9f;
    const float* hero = M()->GetFocusedHeroNodePosition();
    float best = 1e9f;
    for (uint32_t i = 0; i < group->m_ui32NbActiveEnemies && i < 50; ++i) {
        const auto* e = static_cast<const CKHkS08Enemy*>(group->m_apActiveEnemies[i]);
        if (e == nullptr || e->m_mainState == 0 || e->m_mainState == 21 || e->m_mainState == 0xff) continue;
        const float dx = e->m_v3Position.x - hero[0], dy = e->m_v3Position.y - hero[1], dz = e->m_v3Position.z - hero[2];
        best = std::fmin(best, std::sqrt(dx * dx + dy * dy + dz * dz));
    }
    return best;
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_shots = std::getenv("DOTD_SPYRO_SHOTS");
    if (g_shots == nullptr) {
        std::printf("spyro_port_test: set DOTD_SPYRO_SHOTS=<folder> (the test draws)\n");
        return 77;
    }
    dotd::platform::SetPadSource(&TestPad);
    dotd::platform::Config& config = dotd::platform::MutableConfig();
    dotd::platform::LoadConfig(0, nullptr, config);
    config.hiddenWindow = true;
    config.vsync = false;
    config.frameRate = 0;
    std::printf("spyro_port_test: dotd.ini %s\n", dotd::platform::ConfigIniPath().c_str());
    // The dotd.ini's resolution, as the game starts (main.cpp): another shape than 16:9 widens the view.
    const dotd::gfx::ScreenSize screen = dotd::gfx::ScreenSizeFor(config.renderWidth, config.renderHeight);
    dotd::gfx::ConfigureScreen(screen);
    std::printf("%s: rendering %dx%d pixels, the game's frame buffer %dx%d\n", "spyro_port_test", screen.pixelWidth,
                screen.pixelHeight, screen.gameWidth, screen.gameHeight);
    if (!(dotd::platform::sdl::Init(config) && dotd::gfx::Init(screen.gameWidth, screen.gameHeight))) {
        std::printf("spyro_port_test: no OpenGL 3.3 device\n");
        return 77;
    }
    if (!c15::BootToFrontEnd()) return 77;
    // The features for the test, after the boot (it reads dotd.ini again): Xbox pictures, the lock-on on.
    config.buttonPrompts = 1;
    config.lockOnCamera = true;
    config.bloom = true;
    config.motionBlur = true;
    config.showFps = true;
    spyro_port::buttons::Apply();
    // 1. To the main menu, then the new game (newgame_test's path), the video skipped.
    for (int i = 0; i < 3000 && M()->m_gameState.m_ui8Current != 5; ++i) Step();
    Steps(60);
    Press(CELL_PAD_CTRL_START, 0, 0);
    for (int i = 0; i < 600 && M()->m_gameState.m_ui8Current != 6; ++i) Step();
    Steps(90);
    Shot("01_main_menu_xbox");
    const bool haveXbox = spyro_port::buttons::HaveXbox360Pictures();
    std::printf("spyro_port_test: Xbox 360 pictures %s\n",
                haveXbox ? ("from " + spyro_port::buttons::Xbox360PicturesPath()).c_str() : "not there (Xbox 360 shows Claude's)");
    Check(spyro_port::buttons::Shown() == (haveXbox ? 1 : 2), "Xbox 360 shows the 360 pictures, or Claude's without them");
    for (int k = 0; k < 6 && g_pCKGameLoop->m_mode == 5; ++k) {
        g_d2 = CELL_PAD_CTRL_CROSS;
        Steps(4);
        g_d2 = 0;
        for (int i = 0; i < 150 && g_pCKGameLoop->m_mode == 5; ++i) Step();
    }
    for (int i = 0; i < 3000 && !(g_pCKGameLoop->m_mode == 5 && M()->m_gameState.m_ui8Current == 7); ++i) Step();
    Check(g_pCKGameLoop->m_mode == 5 && M()->m_gameState.m_ui8Current == 7, "the new game started");
    uint32_t modeEight = 0;
    for (int i = 0; i < 40000; ++i) {
        Step();
        if (g_pCKGameLoop->m_mode == 8 && modeEight == 0) modeEight = g_frame;
        if (modeEight != 0 && g_frame - modeEight == 300) Press(CELL_PAD_CTRL_START, 0, 120);
        if (modeEight != 0 && g_frame - modeEight == 428) {
            Press(CELL_PAD_CTRL_LEFT, 0, 0);
            Press(0, CELL_PAD_CTRL_CROSS, 0);
        }
        if (modeEight != 0 && g_pCKGameLoop->m_mode == 5) break;
    }
    // 2. The in-engine scene, then the first fight's tutorial pages (interface 0x10, the world frozen).
    for (int i = 0; i < 2000 && M()->m_interfaceState.m_ui8Current != 0x10; ++i) Step();
    Steps(60);
    Check(M()->m_interfaceState.m_ui8Current == 0x10, "the tutorial pages are shown");
    Check(config.buttonPrompts == 1 && config.lockOnCamera, "the test's settings held");
    Shot("02_tutorial_xbox");
    spyro_port::buttons::DumpGlyphSheet(std::string(g_shots) + "/glyphs_xbox.png");
    SetPrompts(0);
    Steps(2);
    Shot("03_tutorial_ps3");
    spyro_port::buttons::DumpGlyphSheet(std::string(g_shots) + "/glyphs_ps3.png");
    SetPrompts(1);
    Steps(2);
    Shot("04_tutorial_xbox_again");
    SetPrompts(2);
    Steps(2);
    Check(spyro_port::buttons::Shown() == 2, "Claude shows the look-alikes");
    Shot("04b_tutorial_claude");
    spyro_port::buttons::DumpGlyphSheet(std::string(g_shots) + "/glyphs_claude.png");
    SetPrompts(1);
    Steps(2);
    config.bloom = false;
    config.motionBlur = false;
    Steps(2);
    Shot("05_tutorial_bloom_blur_off");
    config.bloom = true;
    config.motionBlur = true;
    Steps(2);
    // 3. Through the pages (Cross), then the fight: R3 onto the nearest enemy.
    for (int k = 0; k < 12 && M()->m_interfaceState.m_ui8Current == 0x10; ++k) Press(0, CELL_PAD_CTRL_CROSS, 40);
    Check(M()->m_interfaceState.m_ui8Current != 0x10, "the tutorial pages closed");
    float nearest = 1e9f;
    for (int i = 0; i < 1200 && (nearest = NearestEnemy()) > 40.0f; ++i) Step();
    std::printf("spyro_port_test: nearest enemy %.1f away at frame %u\n", nearest, g_frame);
    Check(nearest < 40.0f, "an enemy of the fight is near");
    Shot("06_fight_no_lock");
    Press(CELL_PAD_CTRL_R3, 0, 45);
    Check(spyro_port::lockon::Target() != nullptr, "R3 locked onto an enemy");
    float sx = -1, sy = -1;
    bool marker = MarkerOnScreen(&sx, &sy);
    std::printf("spyro_port_test: 45 frames after R3 the marker is %s at %.2f, %.2f of the picture\n",
                marker ? "drawn" : "not drawn", sx, sy);
    Shot("07_fight_locked");
    Steps(45);
    marker = MarkerOnScreen(&sx, &sy);
    std::printf("spyro_port_test: 90 frames after R3 the marker is %s at %.2f, %.2f of the picture\n",
                marker ? "drawn" : "not drawn", sx, sy);
    Check(marker && sx > 0.0f && sx < 1.0f && sy > 0.0f && sy < 1.0f, "the locked enemy is in the picture 90 frames on");
    Shot("08_fight_locked_later");
    Press(CELL_PAD_CTRL_R3, 0, 45);
    Check(spyro_port::lockon::Target() == nullptr, "R3 again let go");
    Shot("09_fight_unlocked");
    // The screen switched to another shape while the fight runs, then back (as A in PC Settings does, without the menu).
    {
        const dotd::gfx::ScreenSize start = dotd::gfx::ScreenSizeFor(config.renderWidth, config.renderHeight);
        const bool wide = start.gameWidth != 1280;
        const int otherW = wide ? 1920 : 2560, otherH = 1080;
        const dotd::gfx::ScreenSize other = dotd::gfx::ScreenSizeFor(otherW, otherH);
        PrintSizes("before the live switch", Now());
        Check(Matches(Now(), start), "the game is drawn at the dotd.ini's size");
        spyro_port::screen::Request(otherW, otherH);
        const auto t0 = std::chrono::steady_clock::now();
        Step();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        SettleScreen(other);
        PrintSizes("after the live switch", Now());
        std::printf("spyro_port_test: the switch's frame took %.1f ms\n", ms);
        Check(Matches(Now(), other), wide ? "the fight switched to 16:9 at once" : "the fight switched to 21:9 at once");
        Shot("09b_fight_live_other_shape");
        Steps(30);
        Shot("09c_fight_live_other_shape_later");
        spyro_port::screen::Request(config.renderWidth, config.renderHeight);
        Step();
        SettleScreen(start);
        PrintSizes("switched back", Now());
        Check(Matches(Now(), start), "and back to the dotd.ini's size");
        Steps(10);
        Shot("09d_fight_switched_back");
    }
    // Draw distance: the debug camera above the hero, looking two ways, Original then Max (the same frame twice).
    {
        const float* hero = M()->GetFocusedHeroNodePosition();
        const float eye[3] = {hero[0], hero[1] + 12.0f, hero[2]};
        const char* names[2][2] = {{"15_drawdist_original_a", "16_drawdist_max_a"}, {"17_drawdist_original_b", "18_drawdist_max_b"}};
        for (int view = 0; view < 2; ++view) {
            dotd::platform::freecam::SetPose(eye, view * 180.0f, -8.0f);
            dotd::platform::freecam::SetEnabled(true);
            for (int max = 0; max < 2; ++max) {
                config.drawDistanceMax = max != 0;
                Steps(3);
                const CameraContext* context = Engine_GetCameraContext();
                std::printf("spyro_port_test: draw distance %s: main camera far %.1f, scene camera %.3f..%.1f\n",
                            max ? "Max" : "Original", context->m_pMainCamera->farPlane, context->m_pSceneCamera->nearPlane,
                            context->m_pSceneCamera->farPlane);
                Shot(names[view][max]);
            }
        }
        Check(Engine_GetCameraContext()->m_pMainCamera->farPlane >= 20000.0f, "Max pushed the near camera's far plane out");
        config.drawDistanceMax = false;
        dotd::platform::freecam::SetEnabled(false);
        Steps(3);
        Check(Engine_GetCameraContext()->m_pMainCamera->farPlane < 20000.0f, "Original put the far plane back");
    }
    // 4. Pause -> the in-game Options (menu 0x17): the hint, SELECT opens PC Settings.
    Press(CELL_PAD_CTRL_START, 0, 60);
    std::printf("spyro_port_test: pause: state %d top menu 0x%x\n", M()->m_gameState.m_ui8Current, TopMenu());
    MenuGm_RequestMenu(M(), 0x17);
    Steps(60);
    std::printf("spyro_port_test: options: top menu 0x%x interface 0x%x\n", TopMenu(), M()->m_interfaceState.m_ui8Current);
    Check(TopMenu() == 0x17, "the in-game Options screen is shown (menu 0x17)");
    Shot("10_options_hint");
    Press(CELL_PAD_CTRL_SELECT, 0, 20);
    Check(spyro_port::settings::IsOpen(), "SELECT on the Options screen opens PC Settings");
    std::printf("%s", spyro_port::settings::DescribeForTest());
    Shot("11_pc_settings");
    // Button prompts: Right steps Xbox 360 -> Claude -> PS3 -> Xbox 360; without the 360 pictures Xbox 360 is greyed out
    // and Right goes past it (the setting shows Claude: Claude -> PS3 -> Claude -> PS3).
    {
        const int expect[3] = {haveXbox ? 2 : 0, haveXbox ? 0 : 2, haveXbox ? 1 : 0};
        const char* names[3] = {"PS3", "Xbox 360", "Claude"};
        const char* shots[3] = {"12_pc_settings_prompts_1", "12b_pc_settings_prompts_2", "12c_pc_settings_prompts_3"};
        for (int k = 0; k < 3; ++k) {
            Press(CELL_PAD_CTRL_RIGHT, 0, 20);
            std::printf("%s", spyro_port::settings::DescribeForTest());
            Shot(shots[k]);
            char what[128];
            std::snprintf(what, sizeof what, "Right %d on Button prompts picked %s%s", k + 1, names[expect[k]],
                          !haveXbox && k == 1 ? " (past the greyed-out Xbox 360)" : "");
            Check(config.buttonPrompts == expect[k] && spyro_port::buttons::Shown() == expect[k], what);
        }
        Press(0, CELL_PAD_CTRL_CROSS, 20);
        Check(config.buttonPrompts == expect[2] && spyro_port::settings::IsOpen(), "Cross on Button prompts left it as it was");
        SetPrompts(1);  // (the test's own setting back, in the folder's dotd.ini too)
        dotd::platform::SaveIniValues({{"button_prompts", "xbox360"}});
    }
    Press(CELL_PAD_CTRL_DOWN, 0, 10);
    Press(CELL_PAD_CTRL_DOWN, 0, 10);
    Press(CELL_PAD_CTRL_DOWN, 0, 10);
    std::printf("%s", spyro_port::settings::DescribeForTest());
    Shot("13_pc_settings_row4");
    // Screen shape (Up past the top: the last rows): Right picks the next shape (the Resolution row's names follow,
    // nothing switches yet), Cross switches the game to it at once and saves it; three times round to the first shape.
    for (int k = 0; k < 5; ++k) Press(CELL_PAD_CTRL_UP, 0, 10);
    std::printf("%s", spyro_port::settings::DescribeForTest());
    const std::string shape0 = RowValue("Screen shape"), resolution0 = RowValue("Resolution");
    int iniW0 = 0, iniH0 = 0;
    IniSize(&iniW0, &iniH0);
    const dotd::gfx::ScreenSize start = dotd::gfx::ScreenSizeFor(iniW0, iniH0);
    Check(std::string(spyro_port::settings::DescribeForTest()).find("> Screen shape") != std::string::npos,
          "Up five times from Draw distance picks Screen shape");
    const char* shapeShots[3] = {"13b_pc_settings_shape_next", "13c_pc_settings_shape_next", "13d_pc_settings_shape_first"};
    for (int k = 0; k < 3; ++k) {
        const std::string shapeBefore = RowValue("Screen shape"), resolutionBefore = RowValue("Resolution");
        const std::string iniBefore = IniResolution();
        const Sizes before = Now();
        Press(CELL_PAD_CTRL_RIGHT, 0, 20);
        const std::string shape = RowValue("Screen shape"), resolution = RowValue("Resolution");
        std::printf("spyro_port_test: Right: Screen shape %s -> %s, Resolution %s -> %s\n", shapeBefore.c_str(),
                    shape.c_str(), resolutionBefore.c_str(), resolution.c_str());
        Check(shape != shapeBefore && !shape.empty() && resolution != resolutionBefore,
              "Right on Screen shape picked the next shape, the Resolution row shows its sizes");
        const Sizes picked = Now();
        Check(IniResolution() == iniBefore && picked.gameW == before.gameW && picked.pixelW == before.pixelW,
              "nothing switched before Cross");
        Press(0, CELL_PAD_CTRL_CROSS, 0);
        int w = 0, h = 0;
        IniSize(&w, &h);
        const dotd::gfx::ScreenSize want = dotd::gfx::ScreenSizeFor(w, h);
        SettleScreen(want);
        PrintSizes(("Cross on " + shape + " " + resolution + ", dotd.ini " + IniResolution()).c_str(), Now());
        Check(IniResolution() == (resolution == "1280x720 PS3" ? std::string("0x0") : resolution),
              "Cross saved the size shown to dotd.ini");
        Check(Matches(Now(), want), "Cross switched the whole game to it at once");
        Steps(20);
        Shot(shapeShots[k]);
    }
    std::printf("%s", spyro_port::settings::DescribeForTest());
    Check(RowValue("Screen shape") == shape0 && RowValue("Resolution") == resolution0 && Matches(Now(), start),
          "three times round put the first shape back");
    // Resolution (the same shape: mostly only the pixels change): Up, Right, Cross; then Left, Cross back.
    Press(CELL_PAD_CTRL_UP, 0, 10);
    Check(std::string(spyro_port::settings::DescribeForTest()).find("> Resolution") != std::string::npos,
          "Up from Screen shape picks Resolution");
    Press(CELL_PAD_CTRL_RIGHT, 0, 10);
    Press(0, CELL_PAD_CTRL_CROSS, 20);
    {
        int w = 0, h = 0;
        IniSize(&w, &h);
        const Sizes now = Now();
        PrintSizes(("Cross on Resolution " + RowValue("Resolution")).c_str(), now);
        // (16:9 keeps the game's 1280x720; the 21:9 sizes are not all quite the same shape, 2560x1080 and 3440x1440)
        Check(now.pixelH == h && now.pixelH != start.pixelHeight && Matches(now, dotd::gfx::ScreenSizeFor(w, h)),
              "Cross on Resolution switched to it at once");
        Shot("13e_pc_settings_resolution");
    }
    Press(CELL_PAD_CTRL_LEFT, 0, 10);
    Press(0, CELL_PAD_CTRL_CROSS, 20);
    PrintSizes("Left, Cross", Now());
    Check(Matches(Now(), start) && RowValue("Resolution") == resolution0, "Left and Cross put the first resolution back");
    std::printf("spyro_port_test: back to %s, %s, dotd.ini resolution = %s\n", RowValue("Screen shape").c_str(),
                RowValue("Resolution").c_str(), IniResolution().c_str());
    // Circle held over several frames: the screen closes, the game's Options screen stays.
    g_d2 = CELL_PAD_CTRL_CIRCLE;
    Steps(10);
    g_d2 = 0;
    Steps(30);
    Check(!spyro_port::settings::IsOpen(), "Circle closed PC Settings");
    Check(TopMenu() == 0x17, "the game's Options screen stayed after closing PC Settings");
    Shot("14_options_after");
    std::printf("spyro_port_test: %u frames, %d failure(s)\n", g_frame, g_failures);
    std::fflush(stdout);
    std::_Exit(g_failures != 0 ? 1 : 0);  // (the engine's load threads are still running)
}
