// [spyro port] The PC port's features: the shared parts (spyro_port.h).
#include "spyro_port/spyro_port.h"

#include <atomic>

#include "Renderware/rt2d/Rt2d.h"
#include "Renderware/rwcore/RwCamera.h"
#include "Renderware/rwcore/RwMatrix.h"
#include "k2000/cameras/CameraContext.h"
#include "k2000/graphical/ui/CManager2d.h"
#include "k2000/logic/CDefaultGameManager.h"
#include "k2000/misc/Engine.h"
#include "k2000/render/CRenderer.h"
#include "platform/cell/pad.h"
#include "platform/net/coop_session.h"
#include "platform/sdl/app.h"
#include "spyro_port/lockon.h"
#include "spyro_port/pc_settings.h"

namespace spyro_port {
namespace {

// Who plays on this machine, for the pad layer (sdl::SetOnePlayer): one player, any pad plays; two (the game's 2 Players),
// pad 1 is player 1 and pad 2 player 2. Online co-op has one player here.
void TellPlayers() {
    CDefaultGameManager* manager = g_pEngine != nullptr ? g_pEngine->m_gameManager : nullptr;
    const bool two = manager != nullptr && !dotd::platform::coop::IsActive() && manager->GetPlayerCount() >= 2;
    dotd::platform::sdl::SetOnePlayer(!two);
}

void FilterPad(int port, uint16_t words[24]) {
    if (port == 0) TellPlayers();  // (each frame: the game reads port 0 every frame)
    // The PC Settings screen first: while open it takes the whole pad (no lock-on press either).
    if (settings::FilterPad(port, words)) return;
    lockon::FilterPad(port, words);
}

// The lock-on marker: a small white diamond with a dark edge above the locked enemy.
void DrawMarker(CManager2d* manager) {
    float world[3];
    if (!lockon::MarkerPoint(world)) return;
    CameraContext* context = Engine_GetCameraContext();
    if (context == nullptr || context->m_pMainCamera == nullptr) return;
    // The main camera's view matrix maps a point to the view window: x / z and y / z are 0..1 across the picture, from
    // its top left corner; z is the distance ahead (ProjectWorldPointToScreen).
    const RwV3d point = {world[0], world[1], world[2]};
    RwV3d view;
    RwV3dTransformPoints(&view, &point, 1, &context->m_pMainCamera->viewMatrix);
    if (!(view.z > 0.5f)) return;
    const float sx = view.x / view.z, sy = view.y / view.z;
    if (sx < -0.05f || sx > 1.05f || sy < -0.05f || sy > 1.05f) return;
    const float x = sx * manager->m_fAspect, y = 1.0f - sy;
    static Rt2dPath* s_diamond = [] {
        Rt2dPath* p = Rt2dPathCreate();
        Rt2dPathMoveto(p, 0.0f, 1.0f);
        Rt2dPathLineto(p, 1.0f, 0.0f);
        Rt2dPathLineto(p, 0.0f, -1.0f);
        Rt2dPathLineto(p, -1.0f, 0.0f);
        Rt2dPathClose(p);
        Rt2dPathUnlock(p);
        return p;
    }();
    static Rt2dBrush* s_brush = Rt2dBrushCreate();
    const float sizes[2] = {0.016f, 0.011f};
    RwRGBA colors[2] = {{20, 20, 20, 220}, {255, 255, 255, 245}};
    for (int i = 0; i < 2; ++i) {
        Rt2dBrushSetRGBA(s_brush, &colors[i], &colors[i], &colors[i], &colors[i]);
        Rt2dCTMPush();
        Rt2dCTMTranslate(x, y);
        Rt2dCTMScale(sizes[i], sizes[i]);
        Rt2dPathFill(s_diamond, s_brush);
        Rt2dCTMPop();
    }
}

}  // namespace

void EnsureInit() {
    static std::atomic<bool> s_done{false};
    if (s_done.exchange(true)) return;
    dotd::platform::SetPadFilter(&FilterPad);
}

void DrawOverlay(CManager2d* manager) {
    EnsureInit();
    PushRenderStates(g_pRenderStateRenderer);
    SetUIOverlayRenderStates();
    DrawMarker(manager);
    settings::Draw(manager);
    PopRenderStates(g_pRenderStateRenderer);
}

}  // namespace spyro_port
