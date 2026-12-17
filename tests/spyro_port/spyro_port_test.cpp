// [spyro port] spyro_port_test - the PC port's features in the running game, with pictures (DOTD_SPYRO_SHOTS=<folder>;
// needs the game). Run it from a folder with a copy of dotd.ini: PC Settings saves its changes into the dotd.ini it read.
//   1. Boot, START, New game -> Story -> Single player (as newgame_test), the opening video skipped.
//   2. The first fight's tutorial pages (the world frozen): Xbox 360 and PS3 button pictures, bloom and motion blur
//      on / off, the button glyph sheets.
//   3. The fight: R3 locks the camera onto the nearest enemy (marker shown), R3 again lets go.
//   4. The pause menu -> Options: the "PC Settings" hint, SELECT opens the screen, Right changes the button prompts,
//      Circle closes it and the game's Options screen stays.
// Prints "spyro_port: FAIL ..." per failed check; exit 1 on failures, 77 without the game.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "Spyro2008/hooks/CKHkS08Enemy.h"
#include "Spyro2008/hooks/CKHkS08EnemyShared.h"
#include "Spyro2008/logic/CKMenuBase114c.h"
#include "Spyro2008/logic/CKS08GameManager.h"
#include "../c15/boot_helper.h"
#include "Renderware/rwcore/RwCamera.h"
#include "k2000/cameras/CameraContext.h"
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
    dotd::gfx::ScreenSize screen;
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
    spyro_port::buttons::Apply();
    // 1. To the main menu, then the new game (newgame_test's path), the video skipped.
    for (int i = 0; i < 3000 && M()->m_gameState.m_ui8Current != 5; ++i) Step();
    Steps(60);
    Press(CELL_PAD_CTRL_START, 0, 0);
    for (int i = 0; i < 600 && M()->m_gameState.m_ui8Current != 6; ++i) Step();
    Steps(90);
    Shot("01_main_menu_xbox");
    std::printf("spyro_port_test: button pictures from the %s\n", spyro_port::buttons::XboxSource());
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
    Shot("07_fight_locked");
    Steps(45);
    Shot("08_fight_locked_later");
    Press(CELL_PAD_CTRL_R3, 0, 45);
    Check(spyro_port::lockon::Target() == nullptr, "R3 again let go");
    Shot("09_fight_unlocked");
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
    Press(CELL_PAD_CTRL_RIGHT, 0, 20);
    Check(config.buttonPrompts == 0, "Right on Button prompts switched to PS3");
    std::printf("%s", spyro_port::settings::DescribeForTest());
    Shot("12_pc_settings_ps3");
    Press(CELL_PAD_CTRL_RIGHT, 0, 20);
    Check(config.buttonPrompts == 1, "Right again switched back to Xbox 360");
    Press(CELL_PAD_CTRL_DOWN, 0, 10);
    Press(CELL_PAD_CTRL_DOWN, 0, 10);
    Press(CELL_PAD_CTRL_DOWN, 0, 10);
    std::printf("%s", spyro_port::settings::DescribeForTest());
    Shot("13_pc_settings_row4");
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
