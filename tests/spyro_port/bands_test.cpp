// [spyro port] bands_test - the cinema bands (CKSrvCinematic's two black billboards, placed by CKCinematicScene) at the
// wide screen shapes, with pictures (DOTD_SPYRO_SHOTS=<folder>; needs the game). Run it from a folder with a copy of
// dotd.ini; it starts at 32:9 (3840x1080).
//   1. A new game: the opening video skipped, then the opening in-engine cut scene (bands framed at 2.35:1). While its
//      bands show: switched 32:9 -> 21:9 -> 16:9; taken away and brought back as a CKBlackBandBloc does (the level's
//      tutorial scenes), at each shape and with switches in the middle of the slides; at last, at 32:9, the scene
//      stopped while its bands are away (it must end).
//   2. The tutorial pages, then the first area played at 21:9.
// The bands' places are logged at every change ("bands:" lines). A check fails when a band shown covers more than its
// share of the picture: each band must stay within the top or bottom 15 % (the PS3's own bands at 16:9: 12 %), and the
// two must not overlap; and at rest the bands must have the PS3's height for the shape (none where the picture is
// already as wide as the framing: 21:9, 32:9).
// Prints "bands: FAIL ..." per failed check; exit 1 on failures, 77 without the game.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../c15/boot_helper.h"
#include "Renderware/rwcore/RwRaster.h"
#include "Spyro2008/logic/CKS08GameManager.h"
#include "k2000/cameras/CameraContext.h"
#include "k2000/graphical/fx/CBillboard2d.h"
#include "k2000/graphical/ui/CManager2d.h"
#include "k2000/logic/CKCinematicScene.h"
#include "k2000/misc/CKGameLoop.h"
#include "k2000/misc/CoreSingletons.h"
#include "k2000/misc/Engine.h"
#include "k2000/services/CKSrvCinematic.h"
#include "platform/cell/pad.h"
#include "platform/config.h"
#include "platform/gfx/device.h"
#include "platform/sdl/app.h"
#include "spyro_port/screen_switch.h"

namespace {
uint16_t g_d1 = 0, g_d2 = 0;
uint8_t g_ly = 0x80;
bool TestPad(int port, uint16_t words[24]) {
    if (port != 0) return false;
    std::memset(words, 0, 24 * sizeof(uint16_t));
    words[CELL_PAD_BTN_OFFSET_DIGITAL1] = g_d1;
    words[CELL_PAD_BTN_OFFSET_DIGITAL2] = g_d2;
    for (int i = CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X; i <= CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y; ++i) words[i] = 0x80;
    words[CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y] = g_ly;
    return true;
}
CKS08GameManager* M() { return static_cast<CKS08GameManager*>(g_pEngine->m_gameManager); }
const char* g_shots = nullptr;
uint32_t g_frame = 0;
int g_failures = 0;
int g_shotCount = 0;
constexpr int kMaxShots = 120;

void Shot(const std::string& name) {
    if (g_shotCount >= kMaxShots) return;
    ++g_shotCount;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%03d_", g_shotCount);
    const std::string path = std::string(g_shots) + "/" + buf + name + ".png";
    std::printf("shot: %s (frame %u, game %dx%d)\n", path.c_str(), g_frame, dotd::gfx::InternalWidth(),
                dotd::gfx::InternalHeight());
    dotd::gfx::SaveScreenshot(path.c_str());
}
void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("bands: FAIL frame %u: %s\n", g_frame, what);
        ++g_failures;
    }
}

CKSrvCinematic* Service() { return static_cast<CKSrvCinematic*>(g_pEngine->m_srvCinematic); }
CBillboard2d* Bar(int i) {
    CKSrvCinematic* s = Service();
    return s != nullptr ? static_cast<CBillboard2d*>(s->m_pBlackBandBillBoard[i]) : nullptr;
}
bool BandsShown() {
    CKSrvCinematic* s = Service();
    return s != nullptr && (s->m_baData & 1) != 0 && Bar(0) != nullptr && Bar(1) != nullptr;
}
// A scene with bands whose transition runs (entry bit 5, exit bit 6).
bool Transition() {
    CKSrvCinematic* s = Service();
    if (s == nullptr) return false;
    uint32_t count = 0;
    IKSerializable** scenes = s->GetScenes(&count);
    for (uint32_t i = 0; i < count; ++i) {
        const CKCinematicScene* scene = static_cast<const CKCinematicScene*>(scenes[i]);
        if ((scene->m_baData & 1) != 0 && (scene->m_baBlackBandData & 0x60) != 0) return true;
    }
    return false;
}

// The bands' places, logged when they change; the checks on what shows.
struct Last {
    bool shown = false;
    float v[4] = {};
} g_last;
void WatchBands(const char* where) {
    const bool shown = BandsShown();
    float v[4] = {};
    if (shown) {
        v[0] = Bar(0)->m_vPosition.m_fY;
        v[1] = Bar(0)->m_vBillboardSize.m_fY;
        v[2] = Bar(1)->m_vPosition.m_fY;
        v[3] = Bar(1)->m_vBillboardSize.m_fY;
    }
    bool changed = shown != g_last.shown;
    for (int i = 0; i < 4 && !changed; ++i) changed = std::fabs(v[i] - g_last.v[i]) > 1e-5f;
    if (!changed) return;
    g_last.shown = shown;
    std::memcpy(g_last.v, v, sizeof(v));
    const float how = Engine_GetCameraContext()->m_fHeightOverWidth;
    if (!shown) {
        std::printf("bands: frame %u (%s) off\n", g_frame, where);
        return;
    }
    std::printf("bands: frame %u (%s) h/w %.4f  top y %.4f h %.4f  bottom y %.4f h %.4f  align %d/%d stretch %d",
                g_frame, where, how, v[0], v[1], v[2], v[3], Bar(0)->m_ui8CenterWAlign, Bar(0)->m_ui8CenterHAlign,
                Bar(0)->m_bStretchToAspectRatio);
    uint32_t count = 0;
    IKSerializable** scenes = Service()->GetScenes(&count);
    for (uint32_t i = 0; i < count; ++i) {
        const CKCinematicScene* scene = static_cast<const CKCinematicScene*>(scenes[i]);
        if ((scene->m_baData & 1) == 0 || (scene->m_baBlackBandData & 1) == 0) continue;
        std::printf("  [scene %u bands 0x%02x height %.4f centre %.4f speed %.4f]", i, scene->m_baBlackBandData,
                    scene->m_fBandHeight, scene->m_fCurCenterPos, scene->m_fAlphaSpeed);
    }
    std::printf("\n");
    // Each band is a box of its height around its y (0 at the bottom of the picture, 1 at the top).
    float lo[2], hi[2];
    for (int b = 0; b < 2; ++b) {
        const float y = v[b * 2], h = std::fabs(v[b * 2 + 1]);
        lo[b] = std::max(0.0f, y - h * 0.5f);
        hi[b] = std::min(1.0f, y + h * 0.5f);
    }
    for (int b = 0; b < 2; ++b) {
        if (hi[b] <= lo[b]) continue;  // off the picture
        const bool atTop = hi[b] >= 0.999f && lo[b] >= 0.85f;
        const bool atBottom = lo[b] <= 0.001f && hi[b] <= 0.15f;
        Check(atTop || atBottom, b == 0 ? "the first band is not a band at the top or bottom edge"
                                        : "the second band is not a band at the top or bottom edge");
    }
    if (hi[0] > lo[0] && hi[1] > lo[1]) Check(hi[0] <= lo[1] || hi[1] <= lo[0], "the two bands overlap");
}

int g_transitionShots = 0;
void Step(const char* where = "") {
    c15::RunFrame();
    ++g_frame;
    const bool wasShown = g_last.shown;
    WatchBands(where);
    // Pictures: when the bands come or go, and every 6th frame of a band transition (at most 12 a transition).
    if (BandsShown() != wasShown) {
        Shot(std::string(BandsShown() ? "bands_on_" : "bands_off_") + where);
        g_transitionShots = 0;
    } else if (BandsShown() && Transition() && g_frame % 6 == 0 && g_transitionShots < 12) {
        ++g_transitionShots;
        Shot(std::string("bands_moving_") + where);
    } else if (!Transition()) {
        g_transitionShots = 0;
    }
}
void Steps(int n, const char* where = "") {
    for (int i = 0; i < n; ++i) Step(where);
}
void Press(uint16_t d1, uint16_t d2, int after = 20, const char* where = "") {
    g_d1 = d1;
    g_d2 = d2;
    Steps(4, where);
    g_d1 = g_d2 = 0;
    Steps(after, where);
}
bool InGame() { return g_pCKGameLoop->m_mode == 5 && M()->m_gameState.m_ui8Current == 7; }

// The whole game at this size (the device, the camera raster, the 2D aspect), after the switch and its settling.
bool SwitchTo(int width, int height, const char* where) {
    spyro_port::screen::Request(width, height);
    const dotd::gfx::ScreenSize want = dotd::gfx::ScreenSizeFor(width, height);
    const float aspect = static_cast<float>(want.gameWidth) / static_cast<float>(want.gameHeight);
    for (int i = 0; i < 12; ++i) {
        Step(where);
        const CameraContext* c = Engine_GetCameraContext();
        if (dotd::gfx::InternalWidth() == want.gameWidth && c->m_pFinalColorRaster != nullptr &&
            c->m_pFinalColorRaster->width == want.gameWidth &&
            std::fabs(g_pEngine->m_manager2d->m_fAspect - aspect) < 0.002f) {
            return true;
        }
    }
    return false;
}

// The playing scene with bands (the one whose transition runs first).
CKCinematicScene* BandScene() {
    CKSrvCinematic* s = Service();
    CKCinematicScene* found = nullptr;
    uint32_t count = 0;
    IKSerializable** scenes = s->GetScenes(&count);
    for (uint32_t i = 0; i < count; ++i) {
        CKCinematicScene* scene = static_cast<CKCinematicScene*>(scenes[i]);
        if ((scene->m_baData & 1) == 0 || (scene->m_baBlackBandData & 1) == 0) continue;
        if (found == nullptr || (scene->m_baBlackBandData & 0x60) != 0) found = scene;
    }
    return found;
}
// A CKBlackBandBloc's Start (CKBlackBandBloc.cpp): mode 2 takes the bands away (the service's bit 5, every playing
// scene's exit transition), mode 1 brings them back (the entry transitions, the service's bit 4).
void BlocAway() {
    CKSrvCinematic* s = Service();
    s->m_baData = static_cast<uint8_t>((s->m_baData & ~0x30u) | 0x20u);
    uint32_t count = 0;
    IKSerializable** scenes = s->GetScenes(&count);
    for (uint32_t i = count; i != 0; --i) {
        CKCinematicScene* scene = static_cast<CKCinematicScene*>(scenes[i - 1]);
        if ((scene->m_baData & 1u) == 0) continue;
        if ((scene->m_baBlackBandData & 0x40u) != 0 && scene->m_unk40 == 0) continue;
        scene->StartExitTransition(0);
    }
    std::printf("bands: frame %u the bands taken away\n", g_frame);
}
void BlocBack() {
    CKSrvCinematic* s = Service();
    s->m_baData = static_cast<uint8_t>(s->m_baData & ~0x30u);
    uint32_t count = 0;
    IKSerializable** scenes = s->GetScenes(&count);
    for (uint32_t i = count; i != 0; --i) {
        CKCinematicScene* scene = static_cast<CKCinematicScene*>(scenes[i - 1]);
        if ((scene->m_baData & 1u) != 0 && scene->m_unk40 == 0) scene->StartEntryTransition();
    }
    s->m_baData = static_cast<uint8_t>((s->m_baData & ~0x10u) | 0x10u);
    std::printf("bands: frame %u the bands brought back\n", g_frame);
}
// The bands of a scene at rest, at the picture's shape: the PS3's height (none where the picture is already as wide as
// the scene's framing), shown when they have a height.
void CheckFit(const char* where) {
    CKCinematicScene* scene = BandScene();
    if (scene == nullptr || Transition()) {
        std::printf("bands: FAIL frame %u (%s): no scene at rest with bands\n", g_frame, where);
        ++g_failures;
        return;
    }
    const float how = Engine_GetCameraContext()->m_fHeightOverWidth;
    float want = 0.5f - 0.5f / (how * scene->m_fBandHeight);
    if (want < 0.0f && how < 0.5624f) want = 0.0f;
    const bool shown = BandsShown();
    const float size = Bar(0) != nullptr ? Bar(0)->m_vBillboardSize.m_fY : -1.0f;
    std::printf("bands: frame %u (%s) at rest: want height %.4f, have %.4f, shown %d\n", g_frame, where, want, size,
                shown ? 1 : 0);
    Check(std::fabs(size - want) < 0.002f, "the bands' height fits the picture's shape");
    if (want > 0.0f) Check(shown, "the bands show");
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_shots = std::getenv("DOTD_SPYRO_SHOTS");
    if (g_shots == nullptr) {
        std::printf("bands_test: set DOTD_SPYRO_SHOTS=<folder> (the test draws)\n");
        return 77;
    }
    dotd::platform::SetPadSource(&TestPad);
    dotd::platform::Config& config = dotd::platform::MutableConfig();
    dotd::platform::LoadConfig(0, nullptr, config);
    config.hiddenWindow = true;
    config.vsync = false;
    config.frameRate = 0;
    config.renderWidth = 3840;
    config.renderHeight = 1080;
    const dotd::gfx::ScreenSize screen = dotd::gfx::ScreenSizeFor(config.renderWidth, config.renderHeight);
    dotd::gfx::ConfigureScreen(screen);
    if (!(dotd::platform::sdl::Init(config) && dotd::gfx::Init(screen.gameWidth, screen.gameHeight))) {
        std::printf("bands_test: no OpenGL 3.3 device\n");
        return 77;
    }
    if (!c15::BootToFrontEnd()) return 77;

    // 1. A new game (save_screen_test's path): the main menu, the new game's loading, the opening video skipped.
    for (int i = 0; i < 3000 && M()->m_gameState.m_ui8Current != 5; ++i) Step("title");
    Steps(60, "title");
    Press(CELL_PAD_CTRL_START, 0, 0, "title");
    for (int i = 0; i < 600 && M()->m_gameState.m_ui8Current != 6; ++i) Step("menu");
    Steps(240, "menu");
    for (int k = 0; k < 6 && g_pCKGameLoop->m_mode == 5; ++k) {
        Press(0, CELL_PAD_CTRL_CROSS, 0, "menu");
        for (int i = 0; i < 150 && g_pCKGameLoop->m_mode == 5; ++i) Step("menu");
    }
    for (int i = 0; i < 3000 && !InGame(); ++i) Step("load");
    uint32_t video = 0;
    for (int i = 0; i < 40000; ++i) {
        Step("video");
        if (g_pCKGameLoop->m_mode == 8 && video == 0) video = g_frame;
        if (video != 0 && g_frame - video == 300) Press(CELL_PAD_CTRL_START, 0, 120, "video");
        if (video != 0 && g_frame - video == 428) {
            Press(CELL_PAD_CTRL_LEFT, 0, 0, "video");
            Press(0, CELL_PAD_CTRL_CROSS, 0, "video");
        }
        if (video != 0 && g_pCKGameLoop->m_mode == 5) break;
    }
    std::printf("bands_test: the opening video ended at frame %u\n", g_frame);
    // The opening cut scene: its bands at 32:9, then switched while they show, taken away and brought back as a band
    // bloc does, at each shape and with switches in the middle of the slides, and at last the scene stopped while they
    // are away (the end of a level's tutorial scene).
    bool switched = false;
    for (int i = 0; i < 3000 && M()->m_interfaceState.m_ui8Current != 0x10; ++i) {
        Step("cutscene_329");
        if (!switched && BandsShown() && !Transition()) {
            switched = true;
            Steps(30, "cutscene_329");
            Shot("cutscene_329");
            CheckFit("32:9");
            Check(SwitchTo(2560, 1080, "cutscene_to_219"), "the cut scene switched to 21:9");
            Steps(8, "cutscene_219");
            Shot("cutscene_219_after_switch");
            CheckFit("21:9 after the switch");
            Check(SwitchTo(1920, 1080, "cutscene_to_169"), "the cut scene switched to 16:9");
            Steps(8, "cutscene_169");
            Shot("cutscene_169_after_switch");
            CheckFit("16:9 after the switch");
            // At 16:9 (the PS3's shape): away, switched to 32:9 in the middle of the slide out, back at 32:9.
            BlocAway();
            Steps(10, "away_169");
            Check(SwitchTo(3840, 1080, "away_to_329"), "switched to 32:9 while the bands slide away");
            Steps(40, "away_329");
            BlocBack();
            Steps(40, "back_329");
            CheckFit("32:9 after a slide");
            // At 16:9: away and back, switched to 21:9 in the middle of the slide in.
            Check(SwitchTo(1920, 1080, "to_169"), "switched to 16:9");
            Steps(8, "169");
            CheckFit("16:9 again");
            BlocAway();
            Steps(40, "away_169");
            BlocBack();
            Steps(6, "back_169");
            Check(SwitchTo(2560, 1080, "back_to_219"), "switched to 21:9 while the bands slide in");
            Steps(40, "back_219");
            CheckFit("21:9 after a slide");
            // At 21:9 and at 32:9: away and back.
            BlocAway();
            Steps(40, "away_219");
            BlocBack();
            Steps(40, "back_219");
            CheckFit("21:9 after away and back");
            Check(SwitchTo(3840, 1080, "to_329"), "switched to 32:9");
            BlocAway();
            Steps(40, "away_329");
            BlocBack();
            Steps(40, "back_329");
            CheckFit("32:9 after away and back");
            // At 32:9: away, then the scene stopped: it must end, its bands gone.
            CKCinematicScene* scene = BandScene();
            BlocAway();
            Steps(40, "away_329_stop");
            if (scene != nullptr) {
                scene->Stop(0);
                bool ended = false;
                for (int k = 0; k < 180 && !ended; ++k) {
                    Step("stopped_329");
                    ended = (scene->m_baData & 1) == 0;
                }
                Check(ended, "the scene stopped while its bands were away ended");
                Shot("stopped_329");
            }
        }
    }
    Check(switched, "the opening cut scene showed bands");
    // 2. The tutorial pages (at 32:9), then the first area played at 21:9.
    Steps(60, "pages");
    Shot("tutorial_page_329");
    for (int k = 0; k < 12 && M()->m_interfaceState.m_ui8Current == 0x10; ++k) {
        Press(0, CELL_PAD_CTRL_CROSS, 40, "pages");
        Shot("tutorial_page_329");
    }
    Check(SwitchTo(2560, 1080, "play_219"), "the first area switched to 21:9");
    // Forward, with a jump now and then; boxes closed with Cross.
    for (int i = 0; i < 1200; ++i) {
        g_ly = (i % 400) < 300 ? 0x00 : 0x80;
        g_d2 = (i % 120) < 4 ? CELL_PAD_CTRL_CROSS : 0;
        Step("play_219");
        if (i % 400 == 0) Shot("play_219");
    }
    g_ly = 0x80;
    g_d2 = 0;
    std::printf("bands_test: %u frames, %d failure(s)\n", g_frame, g_failures);
    std::fflush(stdout);
    std::_Exit(g_failures != 0 ? 1 : 0);
}
